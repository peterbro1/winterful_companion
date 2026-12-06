#include "net.h"
#include <WiFi.h>
#include <HTTPClient.h>
#include <HTTPUpdate.h>
#include <NetworkClientSecure.h>
#include <time.h>

// ---- shared with the UI (guarded by `lock`) ------------------------------------------------
static SemaphoreHandle_t lock;
static NetConfig sharedCfg;
static bool      cfgChanged = false;
static NetStatus sharedSt;
static Page      inbox[4];
static int       inboxCount = 0;
static char      outKind[8] = "";
static volatile bool otaAllowed = false;

static char fwVersion[16] = "";
static char deviceId[24]  = "";

struct Guard {
  Guard()  { xSemaphoreTake(lock, portMAX_DELAY); }
  ~Guard() { xSemaphoreGive(lock); }
};

// ---- small helpers -------------------------------------------------------------------------
static int versionCmp(const char* a, const char* b) {
  int x[3] = {0, 0, 0}, y[3] = {0, 0, 0};
  sscanf(a, "%d.%d.%d", &x[0], &x[1], &x[2]);
  sscanf(b, "%d.%d.%d", &y[0], &y[1], &y[2]);
  for (int i = 0; i < 3; i++) if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
  return 0;
}

// Copies the JSON string value of "key" found at or after `from` into out (ASCII; anything else
// becomes '?'). Returns the index just past the value, or -1.
static int jsonStr(const String& s, const char* key, int from, char* out, size_t outSize) {
  String pat = String("\"") + key + "\"";
  int i = s.indexOf(pat, from);
  if (i < 0) return -1;
  i += pat.length();  // then optional spaces, ':', optional spaces, the opening quote
  while (i < (int)s.length() && s[i] == ' ') i++;
  if (i >= (int)s.length() || s[i] != ':') return -1;
  i++;
  while (i < (int)s.length() && s[i] == ' ') i++;
  if (i >= (int)s.length() || s[i] != '"') return -1;
  size_t n = 0;
  for (i++; i < (int)s.length() && s[i] != '"'; i++) {
    char c = s[i];
    if (c == '\\' && i + 1 < (int)s.length()) {
      c = s[++i];
      if (c == 'u') { i += 4; c = '?'; }
      else if (c == 'n' || c == 't' || c == 'r') c = ' ';
    }
    if ((uint8_t)c >= 0x80) { if (((uint8_t)c & 0xC0) == 0x80) continue; c = '?'; }
    if (n + 1 < outSize) out[n++] = c;
  }
  out[n] = 0;
  return i + 1;
}

static bool jsonNum(const String& s, const char* key, int from, float& out) {
  String pat = String("\"") + key + "\":";
  int i = s.indexOf(pat, from);
  if (i < 0) return false;
  const char* p = s.c_str() + i + pat.length();
  while (*p == ' ') p++;
  if (*p == 'n' || *p == '"') return false;
  out = atof(p);
  return true;
}

static void jsonEscapeInto(String& dst, const char* src) {
  for (; *src; src++) {
    if (*src == '"' || *src == '\\') dst += '\\';
    if ((uint8_t)*src >= ' ') dst += *src;
  }
}

const char* weatherText(int c) {
  if (c == 0) return "clear";
  if (c <= 2) return "p.cloudy";
  if (c == 3) return "cloudy";
  if (c == 45 || c == 48) return "fog";
  if (c >= 51 && c <= 57) return "drizzle";
  if (c >= 61 && c <= 67) return "rain";
  if (c >= 71 && c <= 77) return "snow";
  if (c >= 80 && c <= 82) return "showers";
  if (c == 85 || c == 86) return "snow shwr";
  if (c >= 95) return "storm";
  return "";
}

// ---- requests (all on the net task) --------------------------------------------------------
static NetworkClientSecure* tls;  // one TLS client, reused: there's only RAM for one session
static NetworkClient plain;        // for http:// (a pager server on the home network)

static int httpRequest(const String& url, const char* postBody, String& body, uint32_t timeoutMs) {
  HTTPClient http;
  http.setConnectTimeout(8000);
  http.setTimeout(timeoutMs);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);  // GitHub release downloads redirect
  http.setUserAgent(String("M5Dial/") + fwVersion);
  NetworkClient& client = url.startsWith("http://") ? plain : *tls;
  if (!http.begin(client, url)) return -1;
  int code;
  if (postBody) {
    http.addHeader("Content-Type", "application/json");
    code = http.POST((uint8_t*)postBody, strlen(postBody));
  } else {
    code = http.GET();
  }
  body = code > 0 ? http.getString() : String();
  http.end();
  return code;
}

static bool fetchWeather(const NetConfig& c) {
  char url[220];
  snprintf(url, sizeof(url),
           "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
           "&current=temperature_2m,weather_code&timezone=auto%s",
           c.lat, c.lon, c.fahrenheit ? "&temperature_unit=fahrenheit" : "");
  String body;
  if (httpRequest(url, nullptr, body, 10000) != 200) return false;
  int cur = body.indexOf("\"current\":{");  // "current_units" has the same keys as strings
  float t, code, off;
  if (cur < 0 || !jsonNum(body, "temperature_2m", cur, t) || !jsonNum(body, "weather_code", cur, code)) return false;
  Guard g;
  sharedSt.haveWeather = true;
  sharedSt.tempNow = (int)lroundf(t);
  sharedSt.weatherCode = (int)code;
  if (jsonNum(body, "utc_offset_seconds", 0, off)) { sharedSt.utcOffsetSec = (int)off; sharedSt.haveOffset = true; }
  return true;
}

// Manifest: {"version":"1.4.1","url":"https://.../firmware.bin"}
static char otaBinUrl[200] = "";
static char otaFailed[16]  = "";  // don't retry a version that failed to install until reboot

static bool checkOta(const NetConfig& c) {
  String body;
  if (httpRequest(c.otaUrl, nullptr, body, 15000) != 200) return false;
  char ver[16], url[200];
  if (jsonStr(body, "version", 0, ver, sizeof(ver)) < 0 || jsonStr(body, "url", 0, url, sizeof(url)) < 0) return false;
  if (versionCmp(ver, fwVersion) > 0 && strcmp(ver, otaFailed) != 0) {
    strlcpy(otaBinUrl, url, sizeof(otaBinUrl));
    Guard g;
    strlcpy(sharedSt.otaVersion, ver, sizeof(sharedSt.otaVersion));
  }
  return true;
}

static void installOta() {
  { Guard g; sharedSt.otaProgress = 0; }
  httpUpdate.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  httpUpdate.rebootOnUpdate(false);
  httpUpdate.onProgress([](int cur, int total) {
    Guard g;
    sharedSt.otaProgress = total > 0 ? (int)((int64_t)cur * 100 / total) : 0;
  });
  t_httpUpdate_return r = httpUpdate.update(*tls, otaBinUrl);
  if (r == HTTP_UPDATE_OK) {
    delay(300);
    ESP.restart();
  }
  Guard g;  // failed: keep running the current firmware and don't try this version again
  strlcpy(otaFailed, sharedSt.otaVersion, sizeof(otaFailed));
  sharedSt.otaVersion[0] = 0;
  sharedSt.otaProgress = -1;
}

// One pager round: send a queued page, then wait (up to ~8 s, server-side) for new ones.
static int pagerSince = -1;

static void pagerRound(const NetConfig& c) {
  char kind[8];
  { Guard g; strlcpy(kind, outKind, sizeof(kind)); outKind[0] = 0; }
  String body;
  if (kind[0]) {
    String post = "{\"group\":\"";
    jsonEscapeInto(post, c.group);
    post += "\",\"from\":\"";
    jsonEscapeInto(post, c.name[0] ? c.name : "A friend");  // a Dial nobody has named yet
    post += "\",\"dev\":\"";
    post += deviceId;
    post += "\",\"kind\":\"";
    post += kind;
    post += "\"}";
    httpRequest(String(c.pagerUrl) + "/api/page", post.c_str(), body, 8000);
  }

  String url = String(c.pagerUrl) + "/api/poll?group=" + c.group + "&since=" + pagerSince +
               "&dev=" + deviceId + "&wait=8";
  int code = httpRequest(url, nullptr, body, 15000);
  { Guard g; sharedSt.pagerUp = code == 200; }
  if (code != 200) { vTaskDelay(pdMS_TO_TICKS(10000)); return; }

  float last;
  if (jsonNum(body, "last", 0, last)) pagerSince = (int)last;
  for (int i = body.indexOf("\"pages\""); i >= 0;) {
    Page p;
    int at = jsonStr(body, "from", i, p.from, sizeof(p.from));
    if (at < 0) break;
    if (jsonStr(body, "kind", i, p.kind, sizeof(p.kind)) < 0) break;
    float age;
    p.age = jsonNum(body, "age", at, age) ? (int)age : 0;  // "age" follows "from" within the same page
    i = at;
    Guard g;
    if (inboxCount == 4) { memmove(inbox, inbox + 1, sizeof(Page) * 3); inboxCount = 3; }
    inbox[inboxCount++] = p;
  }
}

// ---- the task ------------------------------------------------------------------------------
static void setWifi(WifiState s) {
  Guard g;
  sharedSt.wifi = s;
  if (s == WIFI_ST_CONNECTED) strlcpy(sharedSt.ip, WiFi.localIP().toString().c_str(), sizeof(sharedSt.ip));
  else sharedSt.ip[0] = 0;
}

static void netTask(void*) {
  NetConfig c;
  bool radioOn = false, ntpStarted = false;
  uint32_t connectStart = 0, retryAt = 0, nextWeather = 0, nextOta = 0;
  WifiState state = WIFI_ST_OFF;

  for (;;) {
    bool changed = false;
    {
      Guard g;
      if (cfgChanged) {
        if (strcmp(c.ssid, sharedCfg.ssid) || strcmp(c.pass, sharedCfg.pass)) changed = true;
        if (strcmp(c.group, sharedCfg.group) || strcmp(c.pagerUrl, sharedCfg.pagerUrl)) pagerSince = -1;
        if (c.lat != sharedCfg.lat || c.lon != sharedCfg.lon || c.fahrenheit != sharedCfg.fahrenheit ||
            c.weatherOn != sharedCfg.weatherOn) nextWeather = millis();
        if (strcmp(c.otaUrl, sharedCfg.otaUrl)) nextOta = millis() + 30000;
        c = sharedCfg;
        cfgChanged = false;
      }
    }

    if (!c.ssid[0]) {  // no Wi-Fi configured: keep the radio off (it costs ~60 KB of RAM)
      if (radioOn) { WiFi.disconnect(true); WiFi.mode(WIFI_OFF); radioOn = false; }
      if (state != WIFI_ST_OFF) setWifi(state = WIFI_ST_OFF);
      vTaskDelay(pdMS_TO_TICKS(500));
      continue;
    }
    if (changed && radioOn) { WiFi.disconnect(); state = WIFI_ST_OFF; }

    if (WiFi.status() != WL_CONNECTED) {
      uint32_t now = millis();
      if (state == WIFI_ST_CONNECTED) state = WIFI_ST_OFF;  // dropped: reconnect
      if (state == WIFI_ST_OFF || (state == WIFI_ST_FAILED && (int32_t)(now - retryAt) >= 0)) {
        if (!radioOn) { WiFi.mode(WIFI_STA); radioOn = true; }
        WiFi.begin(c.ssid, c.pass);
        connectStart = now;
        setWifi(state = WIFI_ST_CONNECTING);
      } else if (state == WIFI_ST_CONNECTING && now - connectStart > 20000) {
        WiFi.disconnect();
        retryAt = now + 30000;
        setWifi(state = WIFI_ST_FAILED);
      }
      vTaskDelay(pdMS_TO_TICKS(250));
      continue;
    }

    if (state != WIFI_ST_CONNECTED) {
      setWifi(state = WIFI_ST_CONNECTED);
      if (!ntpStarted) { configTime(0, 0, "pool.ntp.org", "time.google.com"); ntpStarted = true; }
      if ((int32_t)(nextOta - millis()) < 30000) nextOta = millis() + 30000;  // settle first
    }

    uint32_t now = millis();
    if (c.weatherOn && (int32_t)(now - nextWeather) >= 0)
      nextWeather = now + (fetchWeather(c) ? 30UL : 5UL) * 60 * 1000;
    if (c.otaUrl[0] && (int32_t)(now - nextOta) >= 0)
      nextOta = now + (checkOta(c) ? 6UL * 60 : 30UL) * 60 * 1000;

    bool otaReady;
    { Guard g; otaReady = sharedSt.otaVersion[0] != 0; }
    if (otaReady && otaAllowed) installOta();

    if (c.pagerOn && c.pagerUrl[0] && c.group[0]) pagerRound(c);
    else vTaskDelay(pdMS_TO_TICKS(500));
  }
}

// ---- API -----------------------------------------------------------------------------------
void netBegin(const char* fw, const char* id) {
  strlcpy(fwVersion, fw, sizeof(fwVersion));
  strlcpy(deviceId, id, sizeof(deviceId));
  lock = xSemaphoreCreateMutex();
  tls = new NetworkClientSecure();
  tls->useBuiltinCACertBundle();
  // TLS handshakes need a deep stack; core 0 keeps the network off the UI's core.
  xTaskCreatePinnedToCore(netTask, "net", 12288, nullptr, 1, nullptr, 0);
}

void netSetConfig(const NetConfig& c) { Guard g; sharedCfg = c; cfgChanged = true; }
void netGetStatus(NetStatus& out)     { Guard g; out = sharedSt; }
void netSendPage(const char* kind)    { Guard g; strlcpy(outKind, kind, sizeof(outKind)); }
void netAllowOta(bool allow)          { otaAllowed = allow; }

bool netPopPage(Page& out) {
  Guard g;
  if (inboxCount == 0) return false;
  out = inbox[0];
  memmove(inbox, inbox + 1, sizeof(Page) * (--inboxCount));
  return true;
}

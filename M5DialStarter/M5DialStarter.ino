// M5Stack Dial - Pixel-dog desk pet + desktop-companion link
//
// A pixel-art retriever (the original art in ../DogPixel/art, animated by DogPixel/tools/animate_art.py)
// lives on the dial and reacts to your PC and to you. On top, the dial shows what the desktop
// companion app sends (a link dot, and the current menu's value on the ring and in the pill), and
// it sends the knob / button / tap to the PC as companion input, tagged with the menu so the app
// can map it per menu. With Wi-Fi set up in the app it also keeps working with the PC off.
//
//   Menus (swipe left / right to switch; the dots under the link dot show which one):
//     CLOCK    time + weather (Wi-Fi)                              ring: minutes past the hour
//     VOLUME   knob: PC volume          press: mute / unmute        pill: CPU / RAM
//     MIC      knob: mic level          press: mute / unmute mic    "MIC OFF" shows in every menu
//     MEDIA    knob: next / prev track  press: play / pause         pill: what's playing
//     LAUNCH   knob: pick a shortcut    press: open it on the PC    (shortcuts set in the app's Settings)
//     FRIENDS  knob: scroll who's online / server status            press: page your group "wanna play?"
//     DOG      knob: next / prev pose   press: pet the dog          ring: how happy the dog is
//   Long press (any menu): open the companion's Settings.   Tap: pet the dog.
//   Each menu can be switched off in the app's Settings (Dog & Dial > Screens).
//   With the PC app closed, Volume and Media drive any paired Bluetooth device instead ("M5 Dial").
//
//   The pet: after an hour of PC use without a break the dog paces and asks you to stand up; every
//   90 minutes it asks for water. Press when done; taking breaks and petting it keep it happy.
//   A page from a friend takes over the whole screen, whatever menu is up; press to answer
//   "I'm in", swipe or tap to dismiss it.
//
// Boards:     the M5Stack Dial and the Elecrow CrowPanel 1.28" rotary display, from one build: it
//             works out which board it's on at startup (board.h). Tools > Board > "ESP32S3 Dev
//             Module", Flash Size "8MB", Partition Scheme "8M with spiffs" (two app slots, for
//             updates), PSRAM disabled. FQBN:
//             esp32:esp32:esp32s3:FlashSize=8M,PartitionScheme=default_8MB,CDCOnBoot=cdc,USBMode=hwcdc
// Libraries:  "M5Dial" by M5Stack (pulls in M5Unified + M5GFX); the core's WiFi/BLE/Update
// USB:        Tools > USB CDC On Boot > Enabled  (so Serial is the USB port the app opens)

#include "board.h"
#include <Preferences.h>
#include <Update.h>
#include <sys/time.h>
#include "art_sprites.h"
#include "net.h"
#include "blehid.h"

#define FW_VERSION "1.4.3"

constexpr int W = 240, H = 240, CX = 120, CY = 120;

// The 64x64 art drawn at 2x is 128x128: centred, with the paws on the grass line just above the
// stats pill. (3x would push the trotting pose's tail outside the round screen.)
constexpr int SCALE = 2;
constexpr int DOG_X = (W - SPRITE_W * SCALE) / 2;  // 56
constexpr int DOG_Y = 52;
constexpr int DOG_W = SPRITE_W * SCALE, DOG_H = SPRITE_H * SCALE;
constexpr int GROUND_Y = DOG_Y + (SPRITE_GROUND + 1) * SCALE;  // first screen row below the paws
// Only this box changes between dog frames (dog + the grass tufts under it), so only it is pushed.
constexpr int BOX_Y = DOG_Y, BOX_H = GROUND_Y + 4 * SCALE - DOG_Y;
constexpr int PILL_X = CX - 52, PILL_Y = 186, PILL_W = 104, PILL_H = 42;

// Off-screen buffer for the pill. (A whole-screen buffer would take 115 KB, which Wi-Fi + Bluetooth +
// HTTPS need; the dog box is composed in small strips and everything else is drawn straight to the
// panel.)
M5Canvas pillSpr;

// ---- companion protocol (matches docs/PROTOCOL.md + FrameCodec.cs) --------------------------
static const uint8_t SOF0 = 0xA5, SOF1 = 0x5A, PROTO_VERSION = 1;
enum MsgType : uint8_t {
  MSG_HELLO = 0x01, MSG_INPUT = 0x02, MSG_ACK = 0x03, MSG_LOG = 0x04, MSG_STATUS = 0x05,
  MSG_PROBE = 0x80, MSG_HELLOACK = 0x81, MSG_STATS = 0x82,
  MSG_MEDIA = 0x83, MSG_DISPLAY = 0x85, MSG_PING = 0x86, MSG_MENU = 0x87,
  MSG_SETTINGS = 0x88, MSG_FRIENDS = 0x89, MSG_FW_BEGIN = 0x8A, MSG_FW_CHUNK = 0x8B, MSG_FW_END = 0x8C
};

// ---- live state ----------------------------------------------------------------------------
long     lastEnc   = 0;
uint32_t btnDownMs = 0;
int      tStartX = 0, tStartY = 0;
bool     dirty = true;          // overlay changed since the last full push
bool     helloSent = false;
char     deviceId[24] = "";

float    stCpuLoad = 0, stGpuLoad = 0, stRamLoad = 0;
bool     haveStats = false;
uint32_t lastPcMs  = 0;         // last time we heard anything from the PC

// PC master volume (sent inside MSG_STATS). The ring shows it; the pill pops it up on a change.
int      stVolume  = -1;        // 0-100, -1 = unknown
bool     stMuted   = false;
uint32_t volShowUntil = 0;      // show "VOL nn%" in the pill until this time
constexpr uint32_t VOL_POPUP_MS = 1500;

// PC microphone and activity (MSG_STATS).
int      stMicVolume = -1;      // -1 = no microphone
bool     stMicMuted  = false;
int      stIdleSec   = -1;      // seconds since the last keyboard / mouse input on the PC

// ---- menus ---------------------------------------------------------------------------------
// Swipe left/right to switch. Each menu gives the knob and the press its own job: the input sent
// to the PC carries the menu name and the app maps it per menu; Clock, Launch, Friends and Dog also
// act here. The ring and the pill show the current menu's value.
enum MenuId : uint8_t { MENU_CLOCK, MENU_VOLUME, MENU_MIC, MENU_MEDIA, MENU_LAUNCH, MENU_FRIENDS, MENU_DOG, MENU_COUNT };
const char* const MENU_NAMES[MENU_COUNT]  = {"clock", "volume", "mic", "media", "launch", "friends", "dog"};  // on the wire
const char* const MENU_TITLES[MENU_COUNT] = {"Clock", "Volume", "Mic", "Media", "Launch", "Friends", "Dog"};
// Which menus are on (bit n = MenuId n), from the app's Settings; kept in flash under "menus".
constexpr uint8_t ALL_MENUS = (1 << MENU_COUNT) - 1;
uint8_t  menuMask = ALL_MENUS;
uint8_t  menu = MENU_VOLUME;
uint32_t menuShowUntil = 0;     // show the menu's title in the pill until this time
constexpr uint32_t MENU_POPUP_MS = 1200;

// Launch menu: shortcut names from the PC (MSG_MENU); the press reports the selected index.
constexpr int MAX_SHORTCUTS = 8;
char     shortcuts[MAX_SHORTCUTS][20];
int      shortcutCount = 0;
int      shortcutSel   = 0;

uint32_t launchFlashUntil = 0;  // "opening" in the pill after a Launch press

// Media menu: what's playing (MSG_MEDIA).
char     mediaTitle[40] = "";
bool     mediaPlaying   = false;

// Friends menu: who's online and game servers (MSG_FRIENDS), friends first.
constexpr int MAX_FRIENDS = 8;
char     friendNames[MAX_FRIENDS][17];
char     friendInfo[MAX_FRIENDS][14];
int      friendCount = 0, friendsOnline = 0, friendSel = 0;

// One short message over the pill: someone coming online, an NFC tag, "Paged!"...
struct Popup {
  char      big[24] = "", small[24] = "";
  uint16_t  col = 0;
  uint32_t  until = 0;
};
Popup popup;

// Pages: one on screen waits for an answer; one nobody answered is remembered until the Dial is next
// touched. Pages older than this (the Dial was offline when it was sent) are dropped, not shown as new.
constexpr int PAGE_MAX_AGE_S = 600;
char pendingPage[24] = "";
struct MissedPages { char from[24] = ""; char when[12] = ""; int count = 0; };
MissedPages missed;

// A page from a friend takes over the whole screen, whichever menu is up (see updatePageScreen):
// "wanna play?" for 30 s (press = "I'm in"), or a friend's "I'm in" answer for a few seconds.
struct PageAlert {
  bool     on = false;
  bool     play = true;             // false = someone answered "I'm in"
  char     from[24] = "";
  uint32_t since = 0, until = 0;
  bool     drawn = false;           // the static parts are on the panel
  int      ringShown = 100;         // countdown ring, % left as drawn
  uint8_t  frame = 0;
  uint32_t nextFrame = 0;
};
PageAlert pageAlert;

// Settings kept in flash (the network ones live in NetConfig, see net.h).
struct DialPrefs {
  bool     petOn = true;
  uint16_t standMin = 60, waterMin = 90;
  bool     bleOn = true;
  int16_t  utcOffsetMin = 0;    // the PC's, for the clock before the weather service reports one
  uint8_t  happiness = 70;
  int8_t   quietFrom = 23, quietTo = 7;  // no beeps between these hours (-1 = off)
};
DialPrefs prefsData;
NetConfig netCfg;
NetStatus netSt;
Preferences prefs;

// The pet's reminders (see petUpdate). Times are of PC activity, not wall time.
enum PetAlert : uint8_t { ALERT_NONE, ALERT_STAND, ALERT_WATER };
PetAlert petAlert = ALERT_NONE;
uint32_t petActiveMs = 0, petWaterMs = 0, petLastTick = 0;
uint32_t petAlertSince = 0, petLastNag = 0, petLastPenalty = 0, petLastPetted = 0, petLastSaved = 0;
bool     petOnBreak = false, petWelcome = false;

// Firmware update over USB (MSG_FW_*).
bool     fwActive = false;
uint32_t fwSize = 0, fwNext = 0, fwLastMs = 0;

// The CrowPanel's LEDs (see updateLeds), from the app's Settings; kept in flash under "ledOn" and
// "ledBright" (not in DialPrefs, so its size, and everyone's saved prefs, stay as they are).
bool     ledOn = true;
uint8_t  ledBright = 40;        // 1-100 %
constexpr uint32_t LED_GREEN = 0x00FF30, LED_GOLD = 0xFFB000, LED_AMBER = 0xFF5A00,
                   LED_BLUE = 0x0050FF, LED_TAP = 0xFFD0A0;

// What the screen's overlay currently shows (see updateOverlay). Defined up here, before any
// function, because the Arduino build inserts auto-generated prototypes above the first function.
struct OverlayState {
  bool     valid = false;
  bool     alive = false;
  bool     micOff = false;
  uint8_t  menu = 0;
  uint8_t  menuMask = 0;
  int      ringVal = -1;        // 0-100 fill of the gauge, -1 = empty
  uint16_t ringCol = 0;
  uint8_t  pillLines = 1;       // 1 = one centred line, 2 = value over a label
  uint16_t bigCol = 0;
  uint16_t edgeCol = 0;
  char     big[24] = "", small[24] = "";
};
OverlayState shown;

static uint8_t  rxBuf[1024];
static uint16_t rxLen = 0;
static char     jsonBuf[1024];   // null-terminated copy of the current payload, for scanning

// ---- dog behaviour -------------------------------------------------------------------------
constexpr float    RUN_ENTER = 60, RUN_EXIT = 50;    // CPU % (hysteresis, so it doesn't flap)
constexpr float    WALK_ENTER = 25, WALK_EXIT = 18;
constexpr uint32_t IDLE_SLEEP_MS = 3UL * 60 * 1000;  // doze after this long with no input
constexpr uint32_t MIN_DWELL_MS  = 1500;             // shortest time in one pose

DogAnimId curAnim   = ANIM_SLEEP;
int       frame     = 0;
uint32_t  nextFrame = 0;
uint32_t  animSince = 0;
DogAnimId reactAnim  = ANIM_WAG;   // short reaction to an input, overrides the mood
uint32_t  reactUntil = 0;
uint32_t  lastInputMs = 0;

// Each knob click steps through these poses; the pick holds a while, then the mood takes over.
const DogAnimId POSE_CYCLE[] = {ANIM_SIT, ANIM_WAG, ANIM_WALK, ANIM_RUN, ANIM_SLEEP};
constexpr int      POSE_COUNT   = sizeof(POSE_CYCLE) / sizeof(POSE_CYCLE[0]);
constexpr uint32_t POSE_HOLD_MS = 60000;   // after the last click
int       poseIdx     = 0;
uint32_t  poseUntil   = 0;
bool      forceSwitch = false;             // a click shows its pose at once (skips the dwell)
int       grassScroll = 0;         // screen px, advances while walking / running

constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) {
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}
static bool pcAlive() { return lastPcMs != 0 && (millis() - lastPcMs) < 4000; }

// ---- frame TX ------------------------------------------------------------------------------
// Sending must never stall the loop. On core 3.3.x, HWCDC::write() retries a full TX ring up to
// 20 x the TX timeout (~1 s at 50 ms) per call when the host stops reading while USB stays up
// (app closed or reconnecting, host busy), and `Serial` stays true in that state. So each frame
// is built whole and written in one call, and only if it fits in the TX ring right now;
// otherwise it is dropped (never half-sent, so the PC's parser never sees a torn frame).
constexpr uint16_t TX_MAX_PAYLOAD = 256;  // largest payload we send is a Log (< 240 bytes)

static void sendFrame(uint8_t type, const uint8_t* payload, uint16_t len) {
  if (!Serial) return;  // no host connected -> don't attempt a write
  if (len > TX_MAX_PAYLOAD) return;
  uint8_t buf[6 + TX_MAX_PAYLOAD + 1];
  buf[0] = SOF0; buf[1] = SOF1; buf[2] = PROTO_VERSION; buf[3] = type;
  buf[4] = (uint8_t)(len & 0xFF); buf[5] = (uint8_t)(len >> 8);
  uint8_t chk = PROTO_VERSION ^ type ^ buf[4] ^ buf[5];
  for (uint16_t i = 0; i < len; i++) { buf[6 + i] = payload[i]; chk ^= payload[i]; }
  buf[6 + len] = chk;
  size_t n = 6 + len + 1;
  // Only the USB ISR takes bytes out of the ring, so if the frame fits now, write() can't block.
  if (Serial.availableForWrite() < (int)n) return;  // host isn't draining: drop, don't wait
  Serial.write(buf, n);
}
static void sendStr(uint8_t type, const char* s) { sendFrame(type, (const uint8_t*)s, strlen(s)); }

static void sendHello() {
  char p[128];
  snprintf(p, sizeof(p), "{\"proto\":1,\"fw\":\"" FW_VERSION "\",\"dev\":\"%s\",\"board\":\"%s\",\"id\":\"%s\"}",
           hw::boardDev(), hw::boardId(), deviceId);
  sendStr(MSG_HELLO, p);
}
static void sendLog(const char* level, const char* msg) {
  // msg can hold names from the PC: escape quotes / backslashes and always close the JSON.
  char p[240]; int n = snprintf(p, sizeof(p), "{\"level\":\"%s\",\"msg\":\"", level);
  for (const char* c = msg; *c && n < (int)sizeof(p) - 4; c++) {
    if (*c == '"' || *c == '\\') p[n++] = '\\';
    p[n++] = *c;
  }
  strcpy(p + n, "\"}");
  sendStr(MSG_LOG, p);
}
static void sendAck(uint8_t re, bool ok, const char* err = nullptr) {
  char p[96];
  if (ok) snprintf(p, sizeof(p), "{\"ok\":true,\"re\":%d}", re);
  else    snprintf(p, sizeof(p), "{\"ok\":false,\"re\":%d,\"err\":\"%s\"}", re, err ? err : "error");
  sendStr(MSG_ACK, p);
}
// Every input carries the current menu, so the PC can map it per menu. Swipes switch menus here and
// are not sent.
static void sendRotary(int delta, long pos) {
  char p[96];
  snprintf(p, sizeof(p), "{\"src\":\"rotary\",\"delta\":%d,\"pos\":%ld,\"menu\":\"%s\"}", delta, pos, MENU_NAMES[menu]);
  sendStr(MSG_INPUT, p);
}
static void sendButton(const char* action) {
  char p[96];
  if (menu == MENU_LAUNCH)  // the PC opens shortcut #item
    snprintf(p, sizeof(p), "{\"src\":\"button\",\"action\":\"%s\",\"menu\":\"%s\",\"item\":%d}", action, MENU_NAMES[menu], shortcutSel);
  else
    snprintf(p, sizeof(p), "{\"src\":\"button\",\"action\":\"%s\",\"menu\":\"%s\"}", action, MENU_NAMES[menu]);
  sendStr(MSG_INPUT, p);
}
static void sendTouchTap(int x, int y) {
  char p[96];
  snprintf(p, sizeof(p), "{\"src\":\"touch\",\"action\":\"tap\",\"x\":%d,\"y\":%d,\"menu\":\"%s\"}", x, y, MENU_NAMES[menu]);
  sendStr(MSG_INPUT, p);
}
static void sendNfc(const char* uid) {
  char p[96];
  snprintf(p, sizeof(p), "{\"src\":\"nfc\",\"uid\":\"%s\",\"menu\":\"%s\"}", uid, MENU_NAMES[menu]);
  sendStr(MSG_INPUT, p);
}

// ---- tiny JSON number scanner (payloads are small, fixed-key JSON from the app) -------------
static bool jGetNum(const char* key, float& out) {
  char pat[32]; snprintf(pat, sizeof(pat), "\"%s\"", key);
  char* p = strstr(jsonBuf, pat);
  if (!p) return false;
  p = strchr(p, ':');
  if (!p) return false;
  while (*++p == ' ') {}
  if (*p == 'n') return false;  // null
  out = (float)atof(p);
  return true;
}

static bool jGetBool(const char* key) {
  char pat[32]; snprintf(pat, sizeof(pat), "\"%s\"", key);
  char* p = strstr(jsonBuf, pat);
  if (!p || !(p = strchr(p, ':'))) return false;
  while (*++p == ' ') {}
  return *p == 't';
}

// Reads a JSON bool: "key":true / "key":false (defaults to the "true" spelling only).
static bool jGetBool(const char* key, bool& out) {
  char pat[32]; snprintf(pat, sizeof(pat), "\"%s\"", key);
  char* p = strstr(jsonBuf, pat);
  if (!p) return false;
  p = strchr(p, ':');
  if (!p) return false;
  p++; while (*p == ' ') p++;
  out = (strncmp(p, "true", 4) == 0);
  return true;
}

static int hexDigit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// Reads the JSON string whose opening quote is at p into out (truncated to fit) and returns the
// position after its closing quote, or nullptr if it doesn't end. The screen fonts are ASCII, so
// \uXXXX becomes its ASCII character, a plain stand-in for common punctuation, or '?'.
static const char* jReadStr(const char* p, char* out, size_t outSize) {
  size_t n = 0;
  for (p++; *p && *p != '"'; p++) {
    char c = *p;
    if (c == '\\') {
      c = *++p;
      if (c == 'u') {
        int cp = 0;
        for (int i = 1; i <= 4; i++) { int d = hexDigit(p[i]); if (d < 0) return nullptr; cp = cp * 16 + d; }
        p += 4;
        c = cp < 0x80 ? (char)cp
          : (cp == 0x2018 || cp == 0x2019) ? '\''
          : (cp == 0x201C || cp == 0x201D) ? '"'
          : (cp == 0x2013 || cp == 0x2014) ? '-'
          : '?';
      } else if (c == 'n' || c == 't' || c == 'r') c = ' ';
      else if (!c) return nullptr;
    }
    if ((uint8_t)c >= 0x80) {             // raw UTF-8: one '?' per character
      if (((uint8_t)c & 0xC0) == 0x80) continue;
      c = '?';
    } else if (c < ' ') c = ' ';
    if (n + 1 < outSize) out[n++] = c;
  }
  out[n] = 0;
  return *p == '"' ? p + 1 : nullptr;
}

// Reads a JSON "key":"text" value. False if the key is missing or null.
static bool jGetStr(const char* key, char* out, size_t outSize) {
  char pat[32]; snprintf(pat, sizeof(pat), "\"%s\"", key);
  const char* p = strstr(jsonBuf, pat);
  if (!p || !(p = strchr(p + strlen(pat), ':'))) return false;
  while (*++p == ' ') {}
  if (*p != '"') return false;
  return jReadStr(p, out, outSize) != nullptr;
}

// Reads a JSON array of strings ("key":["a","b"]) into rows of `width` chars. Returns the count.
static int jGetStrArray(const char* key, char* rows, int maxRows, size_t width) {
  char pat[32]; snprintf(pat, sizeof(pat), "\"%s\"", key);
  const char* p = strstr(jsonBuf, pat);
  if (!p || !(p = strchr(p, '['))) return 0;
  int count = 0;
  for (p++; *p && *p != ']' && count < maxRows; ) {
    if (*p == '"') {
      p = jReadStr(p, rows + count * width, width);
      if (!p) break;
      count++;
    } else p++;
  }
  return count;
}

// MSG_MENU: {"shortcuts":["Chrome","Explorer",...]} -> the Launch menu's list.
static void parseShortcuts() {
  shortcutCount = jGetStrArray("shortcuts", &shortcuts[0][0], MAX_SHORTCUTS, sizeof(shortcuts[0]));
  if (shortcutSel >= shortcutCount) shortcutSel = 0;

  char msg[200]; int m = snprintf(msg, sizeof(msg), "shortcuts: %d", shortcutCount);
  for (int i = 0; i < shortcutCount && m < (int)sizeof(msg); i++)
    m += snprintf(msg + m, sizeof(msg) - m, "%s%s", i ? " | " : " = ", shortcuts[i]);
  sendLog("info", msg);
}

// ---- popups & sounds -----------------------------------------------------------------------
static void showPopup(const char* big, const char* small, uint16_t col, uint32_t forMs) {
  strlcpy(popup.big, big, sizeof(popup.big));
  strlcpy(popup.small, small, sizeof(popup.small));
  popup.col = col;
  popup.until = millis() + forMs;
  menuShowUntil = 0;
  dirty = true;
}
static bool popupShowing() { return millis() < popup.until; }

// Pages take over the screen until answered, dismissed or timed out; closing one redraws the menu.
static void showPage(const char* from, bool play) {
  strlcpy(pageAlert.from, from, sizeof(pageAlert.from));
  pageAlert.play = play;
  pageAlert.since = millis();
  pageAlert.until = pageAlert.since + (play ? 30000 : 6000);
  pageAlert.on = true;
  pageAlert.drawn = false;
  if (!play) hw::ledsFlash(LED_GOLD, 1500, 3, 255);  // a friend's "I'm in": a short gold flash
}
static void closePage() {
  if (!pageAlert.on) return;
  pageAlert.on = false;
  shown.valid = false;  // repaint the whole menu screen
  dirty = true;
}

// Menus that are switched on, in order. Never empty: an all-off mask means all on.
static bool menuOn(uint8_t m) { return menuMask & (1 << m); }
static uint8_t nextMenu(uint8_t from, int dir) {
  for (int i = 1; i <= MENU_COUNT; i++) {
    uint8_t m = (uint8_t)((from + dir * i + MENU_COUNT * 2) % MENU_COUNT);
    if (menuOn(m)) return m;
  }
  return from;
}

// ---- clock ---------------------------------------------------------------------------------
// System time is UTC (set by the PC's Settings or by NTP over Wi-Fi). The local offset comes from
// the weather service when there is one (it follows daylight saving), else from the PC.
static bool localTime(struct tm& out) {
  time_t t = time(nullptr);
  if (t < 1700000000) return false;
  t += netSt.haveOffset ? netSt.utcOffsetSec : prefsData.utcOffsetMin * 60;
  gmtime_r(&t, &out);
  return true;
}

// Quiet hours (from the app; default 11 pm to 7 am): no beeps for pages and reminders.
// The knob's own clicks still sound, since someone is using it.
static bool quietNow() {
  struct tm t;
  int from = prefsData.quietFrom, to = prefsData.quietTo;
  if (from < 0 || to < 0 || from == to || !localTime(t)) return false;
  return from < to ? (t.tm_hour >= from && t.tm_hour < to) : (t.tm_hour >= from || t.tm_hour < to);
}
static void notifyTone(uint16_t freq, uint32_t ms) { if (!quietNow()) hw::tone(freq, ms); }

// A page left the screen unanswered: keep who and when for the "missed" note.
static void pageMissed() {
  strlcpy(missed.from, pendingPage, sizeof(missed.from));
  struct tm t;
  if (!localTime(t)) strlcpy(missed.when, "while away", sizeof(missed.when));
  else if (netCfg.fahrenheit) snprintf(missed.when, sizeof(missed.when), "at %d:%02d", t.tm_hour % 12 ? t.tm_hour % 12 : 12, t.tm_min);
  else snprintf(missed.when, sizeof(missed.when), "at %02d:%02d", t.tm_hour, t.tm_min);
  missed.count++;
  char msg[64];
  snprintf(msg, sizeof(msg), "pager: missed page from %s (%d missed)", pendingPage, missed.count);
  sendLog("info", msg);
  pendingPage[0] = 0;
  dirty = true;
}
static void clearMissed() {
  if (missed.count) { missed.count = 0; dirty = true; }
}

// ---- CrowPanel LEDs ------------------------------------------------------------------------
// Notification lights only, off when nothing is happening (no-ops on the Dial, which has none).
// Quiet hours keep them, dimmed, in place of the beeps.
static void ledsApplyLevel() {
  const int pct = !ledOn ? 0 : quietNow() ? min<int>(ledBright, 8) : ledBright;
  hw::ledsLevel(pct ? (uint8_t)max(1, pct * 255 / 100) : 0);
}
// Most important first: an update installing (blue progress), a "wanna play?" page on screen (green
// chase), a page nobody answered (slow dim amber breathing until the Dial is next touched). A knob
// press gives a brief dim blink over whatever is showing (not over an update's progress).
static void updateLeds() {
  if (!hw::hasLeds()) return;
  if (hw::btnPressed()) hw::ledsFlash(LED_TAP, 180, 1, 60);
  const int updating = fwActive ? (int)(fwNext * 100 / max<uint32_t>(fwSize, 1)) : netSt.otaProgress;
  if (updating >= 0)                       hw::ledsEffect(hw::LEDS_FILL, LED_BLUE, (uint8_t)min(updating, 100));
  else if (pageAlert.on && pageAlert.play) hw::ledsEffect(hw::LEDS_CHASE, LED_GREEN);
  else if (missed.count)                   hw::ledsEffect(hw::LEDS_BREATHE, LED_AMBER, 110);
  else                                     hw::ledsEffect(hw::LEDS_OFF);
  hw::ledsUpdate();
}

// ---- settings in flash ---------------------------------------------------------------------
static void loadPrefs() {
  prefs.begin("dial", false);
  memset(&netCfg, 0, sizeof(netCfg));  // zeroed so whole-struct compares see only real changes
  if (prefs.getBytesLength("net") == sizeof(NetConfig)) prefs.getBytes("net", &netCfg, sizeof(NetConfig));
  if (prefs.getBytesLength("prefs") == sizeof(DialPrefs)) prefs.getBytes("prefs", &prefsData, sizeof(DialPrefs));
  menuMask = prefs.getUChar("menus", ALL_MENUS) & ALL_MENUS;
  if (!menuMask) menuMask = ALL_MENUS;
  if (!menuOn(menu)) menu = nextMenu(menu, 1);
  ledOn = prefs.getBool("ledOn", true);
  ledBright = constrain(prefs.getUChar("ledBright", 40), 1, 100);
}
static void savePrefs() { prefs.putBytes("prefs", &prefsData, sizeof(DialPrefs)); }

// MSG_SETTINGS: flat JSON (see PROTOCOL.md). Only written to flash when something changed, since
// the PC re-sends it every hour for the clock.
static void applySettings() {
  float v;
  if (jGetNum("epoch", v)) {
    struct timeval tv = {(time_t)atoll(strstr(jsonBuf, "\"epoch\"") + 8), 0};
    settimeofday(&tv, nullptr);
  }

  DialPrefs p;
  memcpy(&p, &prefsData, sizeof(p));  // byte copies, so the memcmp below never sees stray padding
  if (jGetNum("utcOffset", v)) p.utcOffsetMin = (int16_t)v;
  jGetBool("petOn", p.petOn);
  if (jGetNum("stand", v)) p.standMin = (uint16_t)constrain((int)v, 10, 600);
  if (jGetNum("water", v)) p.waterMin = (uint16_t)constrain((int)v, 10, 600);
  jGetBool("bleOn", p.bleOn);
  if (jGetNum("quietFrom", v)) p.quietFrom = (int8_t)constrain((int)v, -1, 23);
  if (jGetNum("quietTo", v)) p.quietTo = (int8_t)constrain((int)v, -1, 23);
  if (memcmp(&p, &prefsData, sizeof(p)) != 0) { memcpy(&prefsData, &p, sizeof(p)); savePrefs(); }

  if (jGetNum("menus", v)) {  // bit n = MenuId n is shown
    uint8_t m = (uint8_t)((int)v & ALL_MENUS);
    if (!m) m = ALL_MENUS;
    if (m != menuMask) {
      menuMask = m;
      prefs.putUChar("menus", m);
      if (!menuOn(menu)) { menu = nextMenu(menu, 1); menuShowUntil = 0; }
    }
  }

  bool lOn = ledOn;
  jGetBool("ledOn", lOn);
  if (lOn != ledOn) { ledOn = lOn; prefs.putBool("ledOn", lOn); }
  if (jGetNum("ledBright", v)) {
    uint8_t b = (uint8_t)constrain((int)v, 1, 100);
    if (b != ledBright) { ledBright = b; prefs.putUChar("ledBright", b); }
  }
  ledsApplyLevel();

  NetConfig n;
  memcpy(&n, &netCfg, sizeof(n));
  jGetStr("ssid", n.ssid, sizeof(n.ssid));
  if (!n.ssid[0]) n.pass[0] = 0;
  else jGetStr("pass", n.pass, sizeof(n.pass));  // absent = keep the stored password
  jGetBool("weatherOn", n.weatherOn);
  if (jGetNum("lat", v)) n.lat = v;
  if (jGetNum("lon", v)) n.lon = v;
  jGetBool("fahrenheit", n.fahrenheit);
  jGetBool("pagerOn", n.pagerOn);
  jGetStr("group", n.group, sizeof(n.group));
  jGetStr("name", n.name, sizeof(n.name));
  jGetStr("pagerUrl", n.pagerUrl, sizeof(n.pagerUrl));
  size_t u = strlen(n.pagerUrl);
  while (u && n.pagerUrl[u - 1] == '/') n.pagerUrl[--u] = 0;
  jGetStr("otaUrl", n.otaUrl, sizeof(n.otaUrl));
  if (memcmp(&n, &netCfg, sizeof(n)) != 0) {
    memcpy(&netCfg, &n, sizeof(n));
    prefs.putBytes("net", &netCfg, sizeof(NetConfig));
    netSetConfig(netCfg);
    sendLog("info", "settings: saved");
  }

  if (prefsData.bleOn && !bleStarted()) bleBegin(hw::btName());
  dirty = true;
}

// MSG_FRIENDS: {"names":[...],"info":[...],"online":2,"joined":"Alex"}
static void applyFriends() {
  friendCount = jGetStrArray("names", &friendNames[0][0], MAX_FRIENDS, sizeof(friendNames[0]));
  int infos = jGetStrArray("info", &friendInfo[0][0], MAX_FRIENDS, sizeof(friendInfo[0]));
  for (int i = infos; i < friendCount; i++) friendInfo[i][0] = 0;
  float v;
  friendsOnline = jGetNum("online", v) ? (int)v : 0;
  if (friendSel >= friendCount) friendSel = 0;
  char joined[24];
  if (jGetStr("joined", joined, sizeof(joined)) && joined[0]) {
    showPopup(joined, "is online", rgb(120, 230, 120), 6000);
    notifyTone(2600, 60);
  }
  dirty = true;
}

// ---- the pet -------------------------------------------------------------------------------
// Driven by the PC's idle time (Stats.idleSec): minutes of use without a 5-minute break call for a
// stretch, and use time since the last drink calls for water. Breaks, answered reminders and
// petting make it happier; ignored reminders make it sadder.
static void petHappy(int delta) {
  prefsData.happiness = (uint8_t)constrain((int)prefsData.happiness + delta, 0, 100);
  if (millis() - petLastSaved > 10UL * 60 * 1000 || delta >= 5) { savePrefs(); petLastSaved = millis(); }
  if (menu == MENU_DOG) dirty = true;
}

static void petRaise(PetAlert a) {
  petAlert = a;
  petAlertSince = petLastNag = petLastPenalty = millis();
  notifyTone(2200, 120);
  if (!quietNow()) react(ANIM_WAG, 2500);
  sendLog("info", a == ALERT_STAND ? "pet: time to stand up" : "pet: time for water");
  dirty = true;
}

static void petClear() {
  petAlert = ALERT_NONE;
  dirty = true;
}

static void petUpdate(int idleSec) {
  if (!prefsData.petOn || idleSec < 0) return;
  uint32_t now = millis();
  uint32_t dt = petLastTick ? min<uint32_t>(now - petLastTick, 5000) : 0;
  petLastTick = now;

  if (idleSec < 60) {  // using the PC
    if (petOnBreak) {
      petOnBreak = false;
      if (petWelcome) { react(ANIM_WAG, 4000); showPopup("Hi!", "welcome back", rgb(120, 230, 120), 4000); }
      petWelcome = false;
    }
    petActiveMs += dt;
    petWaterMs += dt;
  }
  if (idleSec >= 300 && !petOnBreak) {  // a real break
    petOnBreak = true;
    petWelcome = petActiveMs >= 20UL * 60 * 1000;
    if (petWelcome) petHappy(+10);
    petActiveMs = 0;
    if (petAlert == ALERT_STAND) petClear();
  }
  if (idleSec >= 120 && petAlert == ALERT_STAND) {  // stood up
    petClear();
    petActiveMs = 0;
    petHappy(+5);
  }
  if (petAlert == ALERT_NONE) {
    if (petActiveMs >= prefsData.standMin * 60000UL) petRaise(ALERT_STAND);
    else if (petWaterMs >= prefsData.waterMin * 60000UL) petRaise(ALERT_WATER);
  }
}

// Nag every 5 minutes while a reminder is up; every 15 minutes ignored costs some happiness.
static void petTick() {
  if (petAlert == ALERT_NONE) return;
  uint32_t now = millis();
  if (!pcAlive()) { petClear(); return; }
  if (now - petLastNag > 5UL * 60 * 1000) {
    petLastNag = now;
    notifyTone(2200, 120);
    if (!quietNow()) react(ANIM_WAG, 2000);
  }
  if (now - petLastPenalty > 15UL * 60 * 1000) { petLastPenalty = now; petHappy(-5); }
}

static void petAcknowledge() {
  if (petAlert == ALERT_STAND) petActiveMs = 0;
  else petWaterMs = 0;
  petClear();
  petHappy(+5);
  react(ANIM_WAG, 3000);
  showPopup("Thanks!", "good human", rgb(120, 230, 120), 2500);
}

// ---- firmware update over USB ----------------------------------------------------------------
// FwBegin {size, md5} -> FwChunk (binary: LE32 offset + data, acked with the next offset) -> FwEnd.
// The image goes to the other OTA slot; the running firmware is untouched until it verifies.
static void fwFail(uint8_t re, const char* why) {
  if (Update.isRunning()) Update.abort();
  fwActive = false;
  sendAck(re, false, why);
  dirty = true;
}

static void handleFwBegin() {
  float size;
  char md5[40] = "";
  if (!jGetNum("size", size) || size <= 0) { fwFail(MSG_FW_BEGIN, "no size"); return; }
  jGetStr("md5", md5, sizeof(md5));
  if (Update.isRunning()) Update.abort();
  if (!Update.begin((size_t)size, U_FLASH)) { fwFail(MSG_FW_BEGIN, Update.errorString()); return; }
  if (md5[0]) Update.setMD5(md5);
  fwActive = true;
  fwSize = (uint32_t)size;
  fwNext = 0;
  fwLastMs = millis();
  sendAck(MSG_FW_BEGIN, true);
  dirty = true;
}

static void handleFwChunk(const uint8_t* payload, uint16_t len) {
  if (!fwActive || len < 4) { fwFail(MSG_FW_CHUNK, "no update"); return; }
  uint32_t off = payload[0] | (payload[1] << 8) | (payload[2] << 16) | ((uint32_t)payload[3] << 24);
  uint16_t n = len - 4;
  if (off == fwNext) {  // a resend of an earlier chunk is just acked again
    if (Update.write((uint8_t*)payload + 4, n) != n) { fwFail(MSG_FW_CHUNK, Update.errorString()); return; }
    uint32_t before = fwNext * 100 / fwSize;
    fwNext += n;
    if (fwNext * 100 / fwSize != before) dirty = true;
  }
  fwLastMs = millis();
  char p[64];
  snprintf(p, sizeof(p), "{\"ok\":true,\"re\":%d,\"off\":%lu}", MSG_FW_CHUNK, (unsigned long)fwNext);
  sendStr(MSG_ACK, p);
}

static void handleFwEnd() {
  if (!fwActive) { fwFail(MSG_FW_END, "no update"); return; }
  if (fwNext != fwSize) { fwFail(MSG_FW_END, "incomplete"); return; }
  if (!Update.end()) { fwFail(MSG_FW_END, Update.errorString()); return; }  // checks the MD5
  sendAck(MSG_FW_END, true);
  Serial.flush();
  delay(300);
  ESP.restart();
}

// ---- frame RX ------------------------------------------------------------------------------
static void handleMessage(uint8_t type, const uint8_t* payload, uint16_t len) {
  if (type == MSG_FW_CHUNK) { handleFwChunk(payload, len); lastPcMs = millis(); return; }  // binary

  uint16_t n = len < sizeof(jsonBuf) - 1 ? len : sizeof(jsonBuf) - 1;
  memcpy(jsonBuf, payload, n);
  jsonBuf[n] = 0;

  switch (type) {
    case MSG_PROBE:    sendHello(); break;
    case MSG_HELLOACK: lastPcMs = millis(); dirty = true; break;
    case MSG_PING:     sendStr(MSG_ACK, "{\"ok\":true,\"re\":134}"); lastPcMs = millis(); break;
    case MSG_STATS: {
      float v;
      if (jGetNum("cpuLoad", v)) stCpuLoad = v;
      if (jGetNum("gpuLoad", v)) stGpuLoad = v;
      if (jGetNum("ramLoad", v)) stRamLoad = v;
      bool muted = jGetBool("muted");
      int  vol = jGetNum("volume", v) ? constrain((int)v, 0, 100) : -1;
      if (vol >= 0 && (vol != stVolume || muted != stMuted) && stVolume >= 0)
        volShowUntil = millis() + VOL_POPUP_MS;  // changed (knob or Windows): pop it up
      stVolume = vol; stMuted = muted;
      stMicVolume = jGetNum("micVolume", v) ? constrain((int)v, 0, 100) : -1;
      stMicMuted = jGetBool("micMuted");
      stIdleSec = jGetNum("idleSec", v) ? (int)v : -1;
      petUpdate(stIdleSec);
      haveStats = true; lastPcMs = millis(); dirty = true;
    } break;
    case MSG_DISPLAY: {
      float b;
      if (jGetNum("brightness", b)) {
        int bb = constrain((int)b, 0, 100);
        LCD.setBrightness(map(bb, 0, 100, 10, 255));
      }
      lastPcMs = millis();
    } break;
    case MSG_MEDIA: {
      if (!jGetStr("title", mediaTitle, sizeof(mediaTitle))) mediaTitle[0] = 0;
      bool playing; mediaPlaying = jGetBool("playing", playing) && playing;
      lastPcMs = millis(); dirty = true;
    } break;
    case MSG_MENU:
      parseShortcuts();
      lastPcMs = millis(); dirty = true;
      break;
    case MSG_SETTINGS: applySettings(); lastPcMs = millis(); break;
    case MSG_FRIENDS:  applyFriends();  lastPcMs = millis(); break;
    case MSG_FW_BEGIN: handleFwBegin(); lastPcMs = millis(); break;
    case MSG_FW_END:   handleFwEnd();   break;
  }
}

// Handle every complete frame at the front of rxBuf and drop the consumed bytes.
static void parseRx() {
  uint16_t i = 0;
  while (true) {
    while (i + 1 < rxLen && !(rxBuf[i] == SOF0 && rxBuf[i + 1] == SOF1)) i++;
    if (i + 6 > rxLen) break;
    uint16_t len = rxBuf[i + 4] | (rxBuf[i + 5] << 8);
    if (6 + len + 1 > sizeof(rxBuf)) { i += 2; continue; }  // can never fit: not a real header
    uint16_t total = 6 + len + 1;
    if (i + total > rxLen) break;

    uint8_t ver = rxBuf[i + 2], type = rxBuf[i + 3];
    uint8_t chk = ver ^ type ^ rxBuf[i + 4] ^ rxBuf[i + 5];
    for (uint16_t k = 0; k < len; k++) chk ^= rxBuf[i + 6 + k];
    if (chk == rxBuf[i + total - 1] && ver == PROTO_VERSION)
      handleMessage(type, &rxBuf[i + 6], len);
    i += total;
  }

  if (i > 0) { memmove(rxBuf, rxBuf + i, rxLen - i); rxLen -= i; }
}

static void pumpRx() {
  // available() can return -1 on HWCDC (no RX queue); a bare `while (Serial.available())` treats
  // that as true and spins forever. Only read while bytes are really there, and stop if read() fails.
  // Read in rxBuf-sized slices and parse after each, so a backlog bigger than rxBuf (several
  // frames queued while a frame was rendering) is handled in full instead of tripping the guard.
  while (true) {
    bool got = false;
    while (rxLen < sizeof(rxBuf) && Serial.available() > 0) {
      int c = Serial.read();
      if (c < 0) break;
      rxBuf[rxLen++] = (uint8_t)c;
      got = true;
    }
    parseRx();
    if (!got) break;
    if (rxLen >= sizeof(rxBuf)) rxLen = 0;  // overflow guard: a full buffer holds no whole frame
  }
}

// Tell the app what the Dial's own connections are doing (shown in its tray menu); on change only.
static void sendStatus(bool force) {
  static char last[160] = "";
  const char* wifi = netSt.wifi == WIFI_ST_CONNECTED ? "connected" : netSt.wifi == WIFI_ST_CONNECTING ? "connecting"
                   : netSt.wifi == WIFI_ST_FAILED ? "failed" : "off";
  const char* ble = !bleStarted() ? "off" : bleConnected() ? "connected" : "ready";
  bool pagerSet = netCfg.pagerOn && netCfg.pagerUrl[0] && netCfg.group[0] && netCfg.ssid[0];
  const char* pager = !pagerSet ? "off" : netSt.pagerUp ? "connected" : "connecting";
  char p[160];
  int n = snprintf(p, sizeof(p), "{\"wifi\":\"%s\",\"ip\":\"%s\",\"ble\":\"%s\",\"pager\":\"%s\"", wifi, netSt.ip, ble, pager);
  if (netSt.otaVersion[0]) n += snprintf(p + n, sizeof(p) - n, ",\"ota\":\"%s\"", netSt.otaVersion);
  snprintf(p + n, sizeof(p) - n, "}");
  if (!force && strcmp(p, last) == 0) return;
  strlcpy(last, p, sizeof(last));
  sendStr(MSG_STATUS, p);
}

// ---- dog behaviour -------------------------------------------------------------------------
// The dog's mood follows the PC; a pose picked with the knob overrides it for a while, and a tap or
// press gives a short reaction on top of either.
static DogAnimId chooseAnim(uint32_t now) {
  if (now < reactUntil) return reactAnim;
  if (now < poseUntil) return POSE_CYCLE[poseIdx];
  if (petAlert == ALERT_STAND) return ANIM_WALK;  // pacing: time to get up
  if (now - lastInputMs > IDLE_SLEEP_MS && !pcAlive()) return ANIM_SLEEP;
  if (!pcAlive()) {
    struct tm t;
    bool night = localTime(t) ? (t.tm_hour >= 23 || t.tm_hour < 7) : true;
    return night ? ANIM_SLEEP : ANIM_SIT;  // with the PC off it naps, and sleeps at night
  }

  float cpu = haveStats ? stCpuLoad : 0;
  bool moving = curAnim == ANIM_RUN || curAnim == ANIM_WALK;
  if (cpu >= (curAnim == ANIM_RUN ? RUN_EXIT : RUN_ENTER)) return ANIM_RUN;
  if (cpu >= (moving ? WALK_EXIT : WALK_ENTER)) return ANIM_WALK;

  if (now - lastInputMs > IDLE_SLEEP_MS && stIdleSec > 180) return ANIM_SLEEP;
  // The sit loop already breathes, blinks and sweeps its tail. Wag uses the standing art, so it is
  // kept for reactions (knob / tap) rather than scheduled, or the dog would hop up every few seconds.
  return ANIM_SIT;
}

static void react(DogAnimId anim, uint32_t forMs) {
  uint32_t now = millis();
  reactAnim   = anim;
  reactUntil  = now + forMs;
  lastInputMs = now;
}

// Knob click(s): step to the next (or previous) pose in POSE_CYCLE and hold it.
static void stepPose(long steps) {
  uint32_t now = millis();
  int base = poseIdx;
  if (now >= poseUntil) {  // not holding a pick yet: start from whatever the dog is doing now
    for (int i = 0; i < POSE_COUNT; i++) if (POSE_CYCLE[i] == curAnim) base = i;
  }
  poseIdx     = (int)(((base + steps) % POSE_COUNT + POSE_COUNT) % POSE_COUNT);
  poseUntil   = now + POSE_HOLD_MS;
  reactUntil  = 0;  // a click replaces any reaction in progress
  lastInputMs = now;
  forceSwitch = true;
}

static void updateAnim(uint32_t now) {
  DogAnimId want = chooseAnim(now);
  bool reacting = now < reactUntil;
  bool forced = forceSwitch;
  forceSwitch = false;
  if (want == curAnim || (!reacting && !forced && now - animSince < MIN_DWELL_MS)) return;
  curAnim   = want;
  frame     = 0;
  nextFrame = now;
  animSince = now;
  char msg[32]; snprintf(msg, sizeof(msg), "dog: %s", DOG_ANIMS[curAnim].name);
  sendLog("info", msg);
  if (menu == MENU_DOG) dirty = true;  // the Dog menu's pill names the pose
}

// ---- scene ---------------------------------------------------------------------------------
const uint16_t SKY       = rgb(24, 30, 58);
const uint16_t STAR      = rgb(150, 160, 205);
const uint16_t GROUND    = rgb(38, 62, 46);
const uint16_t GRASS     = rgb(66, 104, 70);
const uint16_t GRASS_TOP = rgb(84, 132, 86);

// ---- rendering -----------------------------------------------------------------------------
// Nothing is redrawn unless it changed, and only the changed area is sent to the panel:
//   * every animation frame: just the dog box (sky/ground fill, grass tufts, sprite), composed and
//     pushed a strip of rows at a time;
//   * the link dot, the menu dots, a slice of the ring or the pill: only when the value it shows
//     changes (see updateOverlay). The pill is composed in `pillSpr`; the dots and the ring are
//     opaque shapes drawn straight onto the panel over the static background.
// The dog box lies inside the ring's inner edge and above the pill, so nothing overlaps it.

static_assert(SCALE == 2, "drawDogBox writes 2x2 blocks");
static_assert(BOX_Y + BOX_H <= PILL_Y, "dog box must stay above the stats pill");
static_assert(DOG_Y == BOX_Y, "drawDogBox assumes the sprite starts at the top of the box");

constexpr float    RING_START = 135.0f, RING_SWEEP = 270.0f;
constexpr int      RING_OUT = 118, RING_IN = 109;
const uint16_t     RING_TRACK = rgb(18, 18, 22);
const uint16_t     RING_VALUE = rgb(0, 210, 255);
const uint16_t     RING_MUTED = rgb(110, 110, 122);
const uint16_t     RING_LAUNCH = rgb(255, 170, 0);
const uint16_t     RING_GOOD  = rgb(90, 220, 110);
const uint16_t     RING_WARN  = rgb(240, 200, 60);
const uint16_t     RING_BAD   = rgb(235, 70, 70);
const uint16_t     RING_CLOCK = rgb(150, 160, 205);
const uint16_t     PILL_EDGE  = rgb(0, 210, 255);
const uint16_t     PILL_EDGE_IDLE = rgb(80, 80, 88);
const uint16_t     PILL_ALERT = rgb(255, 150, 40);
const uint16_t     PILL_TEXT  = rgb(205, 205, 215);
const uint16_t     PILL_LABEL = rgb(170, 200, 255);
const uint16_t     PILL_DIM   = rgb(170, 170, 180);
constexpr int      MENU_DOTS_Y = 34;  // in the sky between the link dot and the dog box
constexpr int      MIC_LABEL_Y = 45;  // "MIC OFF", just above the dog box

static uint16_t swap16(uint16_t c) { return (uint16_t)((c >> 8) | (c << 8)); }
static uint16_t dogPal[256];  // DOG_PALETTE in the panel's byte order (big-endian RGB565)

static float volAngle(int v) { return RING_START + RING_SWEEP * v / 100.0f; }

// Static background, drawn only for a full redraw.
void drawScene() {
  auto& lcd = LCD;
  lcd.startWrite();
  lcd.fillRect(0, 0, W, GROUND_Y, SKY);
  static const uint8_t stars[][2] = {{62, 40}, {168, 30}, {196, 70}, {44, 96}, {120, 22}, {206, 118}};
  for (auto& s : stars) lcd.fillRect(s[0], s[1], SCALE, SCALE, STAR);
  lcd.fillRect(0, GROUND_Y, W, H - GROUND_Y, GROUND);
  lcd.fillRect(0, GROUND_Y, W, SCALE, GRASS_TOP);
  lcd.endWrite();
}

// The per-frame part, composed in strips of rows and pushed strip by strip: each row gets its
// sky / grass / ground fill, the scrolling tufts and the 2x sprite pixels, so every screen pixel is
// written once with its final colour (no clear-then-draw, so no flicker) and only a 4 KB strip is
// needed instead of a 34 KB box buffer.
constexpr int STRIP_H = 16;
static uint16_t strip[DOG_W * STRIP_H];  // big-endian RGB565, the panel's byte order

void drawDogBox() {
  const uint16_t sky = swap16(SKY), top = swap16(GRASS_TOP), gnd = swap16(GROUND), grass = swap16(GRASS);
  const int g = GROUND_Y - BOX_Y;  // grass line in box rows
  const uint8_t* art = DOG_ANIMS[curAnim].frames + frame * SPRITE_W * SPRITE_H;
  auto& lcd = LCD;
  lcd.startWrite();
  for (int y0 = 0; y0 < BOX_H; y0 += STRIP_H) {
    const int rows = min(STRIP_H, BOX_H - y0);
    for (int r = 0; r < rows; r++) {
      const int y = y0 + r, sy = BOX_Y + y;
      const uint16_t bg = sy < GROUND_Y ? sky : (sy < GROUND_Y + SCALE ? top : gnd);
      uint16_t* row = strip + r * DOG_W;
      for (int x = 0; x < DOG_W; x++) row[x] = bg;

      // Tufts every 27 px: a 4x2 blade on rows g+2..g+3, a 2x2 one on rows g+4..g+5.
      if (y >= g + SCALE && y < g + SCALE * 3) {
        const bool blade = y < g + SCALE * 2;
        for (int x = -(grassScroll % 27); x < DOG_W; x += 27) {
          const int x0 = blade ? x : x + SCALE * 4, x1 = x0 + (blade ? SCALE * 2 : SCALE);
          for (int i = max(x0, 0); i < min(x1, DOG_W); i++) row[i] = grass;
        }
      }

      const int ay = y / SCALE;  // art row (the sprite starts at the top of the box)
      if (ay < SPRITE_H) {
        const uint8_t* px = art + ay * SPRITE_W;
        for (int x = 0; x < SPRITE_W; x++) {
          const uint8_t i = px[x];
          if (i) row[2 * x] = row[2 * x + 1] = dogPal[i];
        }
      }
    }
    lcd.pushImage(DOG_X, BOX_Y + y0, DOG_W, rows, (const lgfx::swap565_t*)strip);
  }
  lcd.endWrite();
}

// The dog at 1x (64x64) on a plain background, for the page screen; two 32-row strips.
static void drawDogSmall(int x, int y, DogAnimId anim, int f, uint16_t bg) {
  const uint8_t* art = DOG_ANIMS[anim].frames + f * SPRITE_W * SPRITE_H;
  const uint16_t b = swap16(bg);
  constexpr int ROWS = (int)(sizeof(strip) / sizeof(strip[0])) / SPRITE_W;
  auto& lcd = LCD;
  lcd.startWrite();
  for (int y0 = 0; y0 < SPRITE_H; y0 += ROWS) {
    const int rows = min(ROWS, SPRITE_H - y0);
    for (int r = 0; r < rows; r++) {
      const uint8_t* px = art + (y0 + r) * SPRITE_W;
      uint16_t* row = strip + r * SPRITE_W;
      for (int i = 0; i < SPRITE_W; i++) row[i] = px[i] ? dogPal[px[i]] : b;
    }
    lcd.pushImage(x, y + y0, SPRITE_W, rows, (const lgfx::swap565_t*)strip);
  }
  lcd.endWrite();
}

// ---- page screen -----------------------------------------------------------------------------
// The whole screen while a page is up: the wagging dog, who it's from in big type, what to do, and
// the ring running down the time left. Drawn straight to the panel: the text once, the dog on its
// frame clock, the ring a slice at a time.
const uint16_t PAGE_BG = rgb(16, 22, 44);
constexpr int PAGE_DOG_Y = 30;

static void updatePageScreen() {
  auto& lcd = LCD;
  const uint32_t now = millis();
  const uint16_t accent = pageAlert.play ? RING_GOOD : RING_LAUNCH;
  if (!pageAlert.drawn) {
    pageAlert.drawn = true;
    pageAlert.ringShown = 100;
    pageAlert.frame = 0;
    pageAlert.nextFrame = 0;
    lcd.startWrite();
    lcd.fillScreen(PAGE_BG);
    lcd.fillArc(CX, CY, RING_OUT, RING_IN, RING_START, RING_START + RING_SWEEP, accent);
    lcd.setTextDatum(middle_center);
    static const lgfx::IFont* const NAME_FONTS[] = {&fonts::FreeSansBold18pt7b, &fonts::FreeSansBold12pt7b, &fonts::DejaVu18};
    lcd.setTextColor(TFT_WHITE, PAGE_BG);
    drawFitted(lcd, pageAlert.from, CX, 122, 180, NAME_FONTS, 3);
    lcd.setTextColor(accent, PAGE_BG);
    lcd.setFont(&fonts::DejaVu18);
    lcd.drawString(pageAlert.play ? "wants to play!" : "is in!", CX, 154);
    lcd.setFont(&fonts::DejaVu12);
    if (pageAlert.play) {
      lcd.setTextColor(PILL_LABEL, PAGE_BG);
      lcd.drawString("press: I'm in", CX, 184);
      lcd.setTextColor(PILL_DIM, PAGE_BG);
      lcd.drawString("swipe: not now", CX, 202);
    } else {
      lcd.setTextColor(PILL_DIM, PAGE_BG);
      lcd.drawString("tap to close", CX, 190);
    }
    lcd.endWrite();
  }
  // The ring empties from its end as the time runs out.
  const uint32_t total = pageAlert.until - pageAlert.since;
  const uint32_t left = pageAlert.until > now ? pageAlert.until - now : 0;
  const int pct = (int)((uint64_t)left * 100 / max<uint32_t>(total, 1));
  if (pct < pageAlert.ringShown) {
    lcd.fillArc(CX, CY, RING_OUT, RING_IN, volAngle(pct), volAngle(pageAlert.ringShown), RING_TRACK);
    pageAlert.ringShown = pct;
  }
  if ((int32_t)(now - pageAlert.nextFrame) >= 0) {
    const DogAnim& a = DOG_ANIMS[ANIM_WAG];
    drawDogSmall(CX - SPRITE_W / 2, PAGE_DOG_Y, ANIM_WAG, pageAlert.frame, PAGE_BG);
    pageAlert.frame = (pageAlert.frame + 1) % a.count;
    pageAlert.nextFrame = now + a.frameMs;
  }
}

// ---- overlay -------------------------------------------------------------------------------
// `shown` (declared with the other state, above) is what the overlay currently displays;
// updateOverlay compares against it and redraws only the parts whose value changed. Every element
// is drawn opaquely over its own area.
// Pill helpers: one centred status line, or a value over a label. Long values (shortcut and track
// names) drop to the smaller font and are cut to what fits the pill.
static void pillStatus(OverlayState& s, const char* text) {
  s.pillLines = 1;
  snprintf(s.small, sizeof(s.small), "%s", text);
}
static void pillValue(OverlayState& s, const char* big, const char* small, uint16_t col = TFT_WHITE) {
  s.pillLines = 2;
  s.bigCol = col;
  strlcpy(s.big, big, sizeof(s.big));
  strlcpy(s.small, small, sizeof(s.small));
}

// The time over the weather (or the date); the fallback for menus that need the PC when it's off.
static void pillClock(OverlayState& s, const char* label = nullptr) {
  struct tm t;
  if (!localTime(t)) {
    pillStatus(s, netCfg.ssid[0] ? "getting time..." : (s.alive ? "connected" : "waiting for PC app"));
    return;
  }
  char big[8], small[24];
  if (netCfg.fahrenheit) snprintf(big, sizeof(big), "%d:%02d", t.tm_hour % 12 ? t.tm_hour % 12 : 12, t.tm_min);
  else                   snprintf(big, sizeof(big), "%02d:%02d", t.tm_hour, t.tm_min);
  if (label) strlcpy(small, label, sizeof(small));
  else if (netSt.haveWeather && netCfg.weatherOn)
    snprintf(small, sizeof(small), "%d%c %s", netSt.tempNow, netCfg.fahrenheit ? 'F' : 'C', weatherText(netSt.weatherCode));
  else strftime(small, sizeof(small), "%a %b %d", &t);
  pillValue(s, big, small);
}

static OverlayState currentOverlay() {
  const uint32_t now = millis();
  OverlayState s;
  s.valid = true;
  s.alive = pcAlive();
  s.menu = menu;
  s.menuMask = menuMask;
  s.micOff = s.alive && stMicMuted && stMicVolume >= 0;
  s.edgeCol = s.alive ? PILL_EDGE : PILL_EDGE_IDLE;
  const char* waiting = s.alive ? "connected" : "waiting for PC app";
  const bool bt = !s.alive && bleConnected() && prefsData.bleOn;  // knob drives Bluetooth instead
  char buf[24];

  // Ring: the menu's gauge.
  s.ringVal = -1;
  s.ringCol = RING_VALUE;
  switch (menu) {
    case MENU_CLOCK: {
      struct tm t;
      if (localTime(t)) { s.ringVal = t.tm_min * 100 / 60; s.ringCol = RING_CLOCK; }
    } break;
    case MENU_VOLUME:
      s.ringVal = (haveStats && stVolume >= 0) ? stVolume : -1;
      s.ringCol = stMuted ? RING_MUTED : RING_VALUE;
      break;
    case MENU_MIC:
      s.ringVal = (haveStats && stMicVolume >= 0) ? stMicVolume : -1;
      s.ringCol = stMicMuted ? RING_BAD : RING_GOOD;
      break;
    case MENU_LAUNCH:
      s.ringVal = shortcutCount > 0 ? (shortcutSel + 1) * 100 / shortcutCount : -1;
      s.ringCol = RING_LAUNCH;
      break;
    case MENU_FRIENDS:
      s.ringVal = friendCount > 0 ? (friendSel + 1) * 100 / friendCount : -1;
      s.ringCol = friendsOnline > 0 ? RING_GOOD : RING_MUTED;
      break;
    case MENU_DOG:
      if (prefsData.petOn) {
        s.ringVal = prefsData.happiness;
        s.ringCol = prefsData.happiness >= 60 ? RING_GOOD : prefsData.happiness >= 30 ? RING_WARN : RING_BAD;
      }
      break;
  }

  // Pill, most urgent first: an update in progress, the menu's name right after a swipe, a popup,
  // a pet reminder, then the menu's own value.
  int updating = fwActive ? (int)(fwNext * 100 / max<uint32_t>(fwSize, 1)) : netSt.otaProgress;
  if (updating >= 0) {
    snprintf(buf, sizeof(buf), "%d%%", updating);
    pillValue(s, buf, "updating", PILL_ALERT);
    s.edgeCol = PILL_ALERT;
    return s;
  }
  if (now < menuShowUntil) {
    static const char* const HINTS[MENU_COUNT] = {"& weather", "turn: volume", "press: mute", "turn: track",
                                                  "press: open", "press: page", "turn: pose"};
    pillValue(s, MENU_TITLES[menu], HINTS[menu], PILL_EDGE);
    return s;
  }
  if (popupShowing()) {
    pillValue(s, popup.big, popup.small, popup.col);
    return s;
  }
  if (petAlert != ALERT_NONE) {
    pillValue(s, petAlert == ALERT_STAND ? "Stand up" : "Water!", "press when done", PILL_ALERT);
    s.edgeCol = PILL_ALERT;
    return s;
  }
  if (missed.count) {  // until the Dial is next touched
    char who[24], when[24];
    if (missed.count > 1) snprintf(who, sizeof(who), "%.9s +%d", missed.from, missed.count - 1);
    else strlcpy(who, missed.from, sizeof(who));
    snprintf(when, sizeof(when), "paged %s", missed.when);
    pillValue(s, who, when, PILL_ALERT);
    s.edgeCol = PILL_ALERT;
    return s;
  }
  switch (menu) {
    case MENU_CLOCK:
      pillClock(s);
      break;
    case MENU_VOLUME:
      if (haveStats && stVolume >= 0 && now < volShowUntil) {
        // volume pop-up while the knob is turning (or Windows changed it)
        if (stMuted) pillValue(s, "Muted", "volume", PILL_DIM);
        else { snprintf(buf, sizeof(buf), "%d%%", stVolume); pillValue(s, buf, "volume"); }
      } else if (haveStats) {
        char small[24];
        snprintf(buf, sizeof(buf), "%d%%", (int)constrain(stCpuLoad, 0.0f, 100.0f));
        snprintf(small, sizeof(small), "CPU   RAM %d%%", (int)stRamLoad);
        pillValue(s, buf, small);
      } else pillClock(s, bt ? "BT volume" : nullptr);
      break;
    case MENU_MIC:
      if (!s.alive) pillClock(s);
      else if (!haveStats) pillStatus(s, waiting);
      else if (stMicVolume < 0) pillStatus(s, "no PC mic");
      else {
        snprintf(buf, sizeof(buf), "mic %d%%", stMicVolume);
        pillValue(s, stMicMuted ? "Muted" : "Live", buf, stMicMuted ? RING_BAD : TFT_WHITE);
      }
      break;
    case MENU_MEDIA:
      if (!s.alive) pillClock(s, bt ? "BT media" : nullptr);
      else if (!mediaTitle[0]) pillStatus(s, "nothing playing");
      else pillValue(s, mediaTitle, mediaPlaying ? "playing" : "paused", mediaPlaying ? TFT_WHITE : PILL_DIM);
      break;
    case MENU_LAUNCH:
      if (shortcutCount == 0) pillStatus(s, s.alive ? "no shortcuts" : waiting);
      else {
        char small[24];
        if (now < launchFlashUntil) snprintf(small, sizeof(small), "opening...");
        else snprintf(small, sizeof(small), "%d / %d", shortcutSel + 1, shortcutCount);
        pillValue(s, shortcuts[shortcutSel], small, now < launchFlashUntil ? RING_LAUNCH : TFT_WHITE);
      }
      break;
    case MENU_FRIENDS:
      if (friendCount > 0) pillValue(s, friendNames[friendSel], friendInfo[friendSel]);
      else if (netCfg.pagerOn && netCfg.pagerUrl[0]) pillValue(s, "Friends", "press: page");
      else pillStatus(s, "set up in app");
      break;
    case MENU_DOG:
      if (prefsData.petOn) snprintf(buf, sizeof(buf), "happy %d%%", prefsData.happiness);
      else strlcpy(buf, "dog", sizeof(buf));
      pillValue(s, DOG_ANIMS[curAnim].name, buf);
      break;
  }
  return s;
}

static void drawDot(const OverlayState& s) {
  LCD.fillCircle(CX, 16, 5, s.alive ? rgb(0, 220, 90) : rgb(220, 60, 60));
}

// One small dot per menu under the link dot; the current one is lit.
static void drawMenuDots(const OverlayState& s) {
  auto& lcd = LCD;
  const int xAll = CX - (MENU_COUNT - 1) * 5;
  int n = 0;
  for (int i = 0; i < MENU_COUNT; i++) if (s.menuMask & (1 << i)) n++;
  const int x0 = CX - (n - 1) * 5;
  lcd.startWrite();
  lcd.fillRect(xAll - 4, MENU_DOTS_Y - 4, (MENU_COUNT - 1) * 10 + 9, 9, SKY);
  if (n > 1) {  // a single menu needs no dots
    for (int i = 0, k = 0; i < MENU_COUNT; i++) {
      if (!(s.menuMask & (1 << i))) continue;
      if (i == s.menu) lcd.fillCircle(x0 + k * 10, MENU_DOTS_Y, 3, PILL_EDGE);
      else             lcd.fillCircle(x0 + k * 10, MENU_DOTS_Y, 2, rgb(90, 96, 130));
      k++;
    }
  }
  lcd.endWrite();
}

static void drawMicLabel(const OverlayState& s) {
  auto& lcd = LCD;
  lcd.fillRect(CX - 30, MIC_LABEL_Y - 6, 60, 12, SKY);
  if (!s.micOff) return;
  lcd.setFont(&fonts::DejaVu9);
  lcd.setTextDatum(middle_center);
  lcd.setTextColor(RING_BAD, SKY);
  lcd.drawString("MIC OFF", CX, MIC_LABEL_Y);
}

// Whole ring: the value arc and the rest of the track, side by side so nothing is drawn twice.
static void drawRing(const OverlayState& s) {
  auto& lcd = LCD;
  lcd.startWrite();
  if (s.ringVal > 0) {
    lcd.fillArc(CX, CY, RING_OUT, RING_IN, RING_START, volAngle(s.ringVal), s.ringCol);
    if (s.ringVal < 100) lcd.fillArc(CX, CY, RING_OUT, RING_IN, volAngle(s.ringVal), RING_START + RING_SWEEP, RING_TRACK);
  } else {
    lcd.fillArc(CX, CY, RING_OUT, RING_IN, RING_START, RING_START + RING_SWEEP, RING_TRACK);
  }
  lcd.endWrite();
}

// Value changed (same colour): repaint only the slice between the old and new level.
static void drawRingDelta(int from, int to, uint16_t col) {
  from = max(from, 0); to = max(to, 0);
  if (from == to) return;
  if (to > from) LCD.fillArc(CX, CY, RING_OUT, RING_IN, volAngle(from), volAngle(to), col);
  else           LCD.fillArc(CX, CY, RING_OUT, RING_IN, volAngle(to), volAngle(from), RING_TRACK);
}

// Text in the largest of `fonts` (largest first) that fits maxW; in the last one, cut with "..".
static void drawFitted(LovyanGFX& g, const char* text, int x, int y, int maxW,
                       const lgfx::IFont* const* fonts, int nFonts) {
  for (int i = 0; i < nFonts; i++) {
    g.setFont(fonts[i]);
    if (g.textWidth(text) <= maxW || i == nFonts - 1) break;
  }
  char buf[32];
  strlcpy(buf, text, sizeof(buf));
  if (g.textWidth(buf) > maxW) {
    size_t n = strlen(buf);
    while (n > 1) {
      buf[--n] = 0;
      while (n && buf[n - 1] == ' ') buf[--n] = 0;
      char t[36];
      snprintf(t, sizeof(t), "%s..", buf);
      if (g.textWidth(t) <= maxW) { strlcpy(buf, t, sizeof(buf)); break; }
    }
  }
  g.drawString(buf, x, y);
}
static const lgfx::IFont* const FONTS_BIG[]   = {&fonts::DejaVu24, &fonts::DejaVu18, &fonts::DejaVu12};
static const lgfx::IFont* const FONTS_LINE[]  = {&fonts::DejaVu18, &fonts::DejaVu12};
static const lgfx::IFont* const FONTS_SMALL[] = {&fonts::DejaVu12, &fonts::DejaVu9};

static void drawPill(const OverlayState& s) {
  pillSpr.fillSprite(GROUND);
  pillSpr.fillRoundRect(0, 0, PILL_W, PILL_H, 12, rgb(8, 10, 16));
  pillSpr.drawRoundRect(0, 0, PILL_W, PILL_H, 12, s.edgeCol);
  pillSpr.setTextDatum(middle_center);
  const int cx = PILL_W / 2, inner = PILL_W - 14;
  if (s.pillLines == 1) {
    pillSpr.setTextColor(PILL_TEXT);
    drawFitted(pillSpr, s.small, cx, PILL_H / 2, inner, FONTS_LINE, 2);
  } else {
    pillSpr.setTextColor(s.bigCol);
    drawFitted(pillSpr, s.big, cx, 16, inner, FONTS_BIG, 3);
    pillSpr.setTextColor(PILL_LABEL);
    drawFitted(pillSpr, s.small, cx, 33, inner, FONTS_SMALL, 2);
  }
  pillSpr.pushSprite(&LCD, PILL_X, PILL_Y);
}

// Bring the overlay up to date, redrawing only what changed. The first call (or a forced one)
// draws the whole screen once.
void updateOverlay(bool full) {
  OverlayState s = currentOverlay();
  if (full || !shown.valid) {
    drawScene();
    drawDogBox();
    drawDot(s);
    drawMenuDots(s);
    drawMicLabel(s);
    drawRing(s);
    drawPill(s);
    shown = s;
    return;
  }
  if (s.alive != shown.alive) drawDot(s);
  if (s.menu != shown.menu || s.menuMask != shown.menuMask) drawMenuDots(s);
  if (s.micOff != shown.micOff) drawMicLabel(s);
  if (s.ringCol != shown.ringCol) drawRing(s);
  else if (s.ringVal != shown.ringVal) drawRingDelta(shown.ringVal, s.ringVal, s.ringCol);
  if (s.edgeCol != shown.edgeCol || s.pillLines != shown.pillLines ||
      s.bigCol != shown.bigCol || strcmp(s.big, shown.big) != 0 || strcmp(s.small, shown.small) != 0)
    drawPill(s);
  shown = s;
}

// ---- NFC -----------------------------------------------------------------------------------
// The Dial's built-in 13.56 MHz reader: a tapped tag's UID goes to the app, which opens whatever
// that tag is set to (new tags appear in its Settings). Polled a few times a second.
static void pollNfc() {
  static uint32_t nextPoll = 0, lastSeenMs = 0;
  static char lastUid[24] = "";
  uint32_t now = millis();
  if (!hw::hasNfc() || (int32_t)(now - nextPoll) < 0) return;
  nextPoll = now + 300;
  auto& rfid = M5Dial.Rfid;
  if (!rfid.PICC_IsNewCardPresent() || !rfid.PICC_ReadCardSerial()) return;
  char uid[24] = "";
  for (byte i = 0; i < rfid.uid.size && i < 10; i++) snprintf(uid + i * 2, 3, "%02X", rfid.uid.uidByte[i]);
  rfid.PICC_HaltA();
  if (strcmp(uid, lastUid) == 0 && now - lastSeenMs < 3000) { lastSeenMs = now; return; }  // same tap
  strlcpy(lastUid, uid, sizeof(lastUid));
  lastSeenMs = now;
  hw::tone(3800, 40);
  if (pcAlive()) { sendNfc(uid); showPopup("TAG", uid, PILL_EDGE, 2000); }
  else showPopup("TAG", "needs the PC app", PILL_DIM, 2000);
  lastInputMs = now;
}

void setup() {
  // HWCDC (USB Serial/JTAG) is NOT started automatically on this core: without begin() its
  // queues don't exist, available() returns -1 and every write is silently dropped.
  // Room for a burst of PC frames (Stats + Media + a knob reply, or one firmware chunk) that
  // arrives while a frame is being rendered; the 256-byte default overflows and silently drops the
  // tail. Must be set before begin(), which only creates the queue if it doesn't exist yet.
  Serial.setRxBufferSize(1024);
  Serial.begin(115200);
  // Bounds each USB-serial wait (the core retries a full ring up to 20x this per write() call);
  // sendFrame() additionally only writes when the frame fits, so it never waits at all.
  Serial.setTxTimeoutMs(50);

  hw::begin();  // which board this is, then its screen, knob, button, touch (+ speaker, NFC on the Dial)
  LCD.setBrightness(160);

  // The pill buffer first, while the heap is still in one piece.
  pillSpr.setColorDepth(16);
  pillSpr.createSprite(PILL_W, PILL_H);
  for (size_t i = 0; i < sizeof(DOG_PALETTE) / sizeof(DOG_PALETTE[0]) && i < 256; i++)
    dogPal[i] = swap16(DOG_PALETTE[i]);

  snprintf(deviceId, sizeof(deviceId), "%s-%012llx", hw::boardId(), ESP.getEfuseMac());
  loadPrefs();
  if (prefsData.bleOn) bleBegin(hw::btName());
  netBegin(FW_VERSION, deviceId);
  netSetConfig(netCfg);

  lastEnc = hw::encoderRead();
  lastInputMs = animSince = millis();
  // Hello is sent from loop() once a host connects, and in reply to the app's Probe.
}

void loop() {
  hw::update();
  pumpRx();

  // Announce to the PC once a host is connected (sendFrame no-ops until then, so this never blocks).
  if (!helloSent && Serial && millis() > 300) { sendHello(); helloSent = true; }

  // A USB firmware update that stalls (app closed mid-way) is abandoned; the old firmware stays.
  if (fwActive && millis() - fwLastMs > 15000) { Update.abort(); fwActive = false; dirty = true; }

  // Knob -> rotary event (net detents since last report).
  long enc = hw::encoderRead();
  long steps = (enc - lastEnc) / 4;  // one detent = 4 counts
  if (steps != 0 && pageAlert.on) {  // turning the knob over a page dismisses it (seen, not missed)
    lastEnc += steps * 4;
    steps = 0;
    pendingPage[0] = 0;
    closePage();
  }
  if (steps != 0) {
    lastEnc += steps * 4;
    clearMissed();
    const bool viaBt = !pcAlive() && prefsData.bleOn && bleConnected();
    // Local feedback first; the PC report never holds up the change on screen.
    switch (menu) {
      case MENU_DOG:
        stepPose(steps);
        break;
      case MENU_LAUNCH:
        if (shortcutCount > 0)
          shortcutSel = (int)(((shortcutSel + steps) % shortcutCount + shortcutCount) % shortcutCount);
        launchFlashUntil = 0;
        break;
      case MENU_FRIENDS:
        if (friendCount > 0)
          friendSel = (int)(((friendSel + steps) % friendCount + friendCount) % friendCount);
        break;
      case MENU_VOLUME:
      case MENU_MEDIA:
        if (viaBt)
          for (long i = 0; i < labs(steps) && i < 10; i++)
            bleTap(menu == MENU_VOLUME ? (steps > 0 ? KEY_VOL_UP : KEY_VOL_DOWN) : (steps > 0 ? KEY_NEXT : KEY_PREV));
        react(ANIM_WAG, 1200);
        break;
      default:
        react(ANIM_WAG, 1200);
        break;
    }
    sendRotary((int)steps, enc / 4);
    hw::tone(6000, 6);
    if (menu == MENU_VOLUME) volShowUntil = millis() + VOL_POPUP_MS;  // show the level now; the PC's update follows
    menuShowUntil = 0;  // turning means you've found the menu: show its value
    dirty = true;
  }

  // Button -> short / long. Long press opens the companion's settings from any menu. A short
  // press answers whatever is asking first: a friend's page, then a pet reminder.
  if (hw::btnPressed()) btnDownMs = millis();
  if (hw::btnReleased()) {
    clearMissed();
    bool isLong = (millis() - btnDownMs) >= 600;
    hw::tone(3200, 20);
    if (pageAlert.on) {  // press answers a "wanna play?" page; a long press just dismisses it
      if (pageAlert.play && !isLong) {
        netSendPage("ok");
        sendLog("info", "pager: answered I'm in");
        showPopup("Sent", "you're in!", RING_GOOD, 2500);
        react(ANIM_WAG, 2500);
      }
      pendingPage[0] = 0;
      closePage();
    } else if (!isLong && petAlert != ALERT_NONE) {
      petAcknowledge();
    } else {
      sendButton(isLong ? "long" : "short");
      react(ANIM_WAG, 1600);
      if (!isLong && menu == MENU_DOG && prefsData.petOn && millis() - petLastPetted > 30000) {
        petLastPetted = millis();  // pressing on the Dog menu pets it, like a tap
        petHappy(+1);
      }
      if (!isLong) {
        const bool viaBt = !pcAlive() && prefsData.bleOn && bleConnected();
        if (menu == MENU_LAUNCH && shortcutCount > 0) { launchFlashUntil = millis() + 1000; menuShowUntil = 0; dirty = true; }
        if (menu == MENU_VOLUME && viaBt) bleTap(KEY_MUTE);
        if (menu == MENU_MEDIA && viaBt) bleTap(KEY_PLAY_PAUSE);
        if (menu == MENU_FRIENDS) {
          if (netCfg.pagerOn && netCfg.pagerUrl[0] && netCfg.group[0] && netCfg.ssid[0]) {
            netSendPage("play");
            sendLog("info", "pager: sent wanna play");
            showPopup("Paged!", "wanna play?", RING_GOOD, 2500);
          } else showPopup("Pager", "set up in app", PILL_DIM, 2500);
        }
      }
    }
  }

  // Touch -> tap (pet the dog) or a left/right swipe (next / previous menu).
  auto tp = hw::touch();
  if (tp.wasPressed()) { tStartX = tp.x; tStartY = tp.y; }
  if (tp.wasReleased() && pageAlert.on) {  // a tap or swipe over a page dismisses it (seen, not missed)
    pendingPage[0] = 0;
    closePage();
  } else if (tp.wasReleased()) {
    clearMissed();
    int dx = tp.x - tStartX, dy = tp.y - tStartY;
    if (abs(dx) > 40 || abs(dy) > 40) {
      if (abs(dx) > abs(dy)) {
        menu = nextMenu(menu, dx < 0 ? 1 : -1);
        menuShowUntil = millis() + MENU_POPUP_MS;
        launchFlashUntil = 0;
        popup.until = 0;
        hw::tone(4500, 12);
        char msg[24]; snprintf(msg, sizeof(msg), "menu: %s", MENU_NAMES[menu]);
        sendLog("info", msg);
        lastInputMs = millis();
        dirty = true;
      }
    } else {
      sendTouchTap(tp.x, tp.y);
      react(ANIM_WAG, 2000);
      if (prefsData.petOn && millis() - petLastPetted > 30000) { petLastPetted = millis(); petHappy(+1); }
    }
  }

  pollNfc();
  petTick();

  // Pages from friends (over Wi-Fi): full screen, whatever menu is up.
  Page page;
  if (netPopPage(page)) {
    char msg[80];
    const bool stale = page.age > PAGE_MAX_AGE_S, quiet = quietNow();
    snprintf(msg, sizeof(msg), "pager: %s from %s, %d s old%s", page.kind, page.from, page.age,
             stale ? " (too old, ignored)" : quiet ? " (quiet hours)" : "");
    sendLog("info", msg);
    const bool play = strcmp(page.kind, "ok") != 0;
    if (!stale && !play && pageAlert.on && pageAlert.play) {
      // Someone answered while an invite is still up here: leave the invite on screen.
    } else if (!stale) {
      if (play) {
        if (pendingPage[0]) pageMissed();  // a second page replaces the first on screen
        strlcpy(pendingPage, page.from, sizeof(pendingPage));
      }
      showPage(page.from, play);
      notifyTone(play ? 1800 : 2600, 250);
      lastInputMs = millis();
    }
  }
  // The page's 30 s on screen ran out (or something replaced it) without an answer.
  if (pageAlert.on && (int32_t)(millis() - pageAlert.until) >= 0) closePage();
  if (pendingPage[0] && !(pageAlert.on && pageAlert.play)) pageMissed();

  // Twice a second: refresh the network snapshot, report status changes, let a Wi-Fi update install
  // only when nobody is using the Dial and the PC app isn't there to update it over USB, and
  // re-check the overlay (the clock, weather and Bluetooth state change on their own).
  static uint32_t nextSlow = 0;
  if ((int32_t)(millis() - nextSlow) >= 0) {
    nextSlow = millis() + 500;
    netGetStatus(netSt);
    sendStatus(false);
    netAllowOta(!pcAlive() && !fwActive && millis() - lastInputMs > 5UL * 60 * 1000);
    ledsApplyLevel();  // quiet hours dim the LEDs
    dirty = true;

    static uint32_t nextHeapLog = 10000;  // memory headroom, for the app's log (HTTPS needs ~40 KB)
    if ((int32_t)(millis() - nextHeapLog) >= 0) {
      nextHeapLog = millis() + 60000;
      char msg[80];
      snprintf(msg, sizeof(msg), "heap: free %u, largest %u, min %u", (unsigned)ESP.getFreeHeap(),
               (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT), (unsigned)ESP.getMinFreeHeap());
      sendLog("info", msg);
    }
  }

  // Drop the link indicator back to red if the PC goes quiet, and forget the last stats so stale
  // numbers aren't shown as if they were live (the overlay falls back to the clock).
  static bool wasAlive = false;
  bool alive = pcAlive();
  if (alive != wasAlive) {
    wasAlive = alive;
    if (!alive) { haveStats = false; stIdleSec = -1; petLastTick = 0; }
    else sendStatus(true);
    dirty = true;
  }

  // When the volume pop-up times out, redraw so the pill goes back to the PC stats.
  // Same for the menu-name pop-up and the Launch "opening" flash.
  static bool wasShowingVol = false, wasShowingMenu = false, wasFlashing = false, wasPopup = false;
  bool showingVol = millis() < volShowUntil;
  if (showingVol != wasShowingVol) { wasShowingVol = showingVol; dirty = true; }
  bool showingMenu = millis() < menuShowUntil;
  if (showingMenu != wasShowingMenu) { wasShowingMenu = showingMenu; dirty = true; }
  bool flashing = millis() < launchFlashUntil;
  if (flashing != wasFlashing) { wasFlashing = flashing; dirty = true; }
  bool popping = popupShowing();
  if (popping != wasPopup) { wasPopup = popping; dirty = true; }

  // Pick the pose, then advance the animation on its own frame clock.
  uint32_t now = millis();
  updateAnim(now);
  bool newFrame = false;
  if (now >= nextFrame) {
    const DogAnim& a = DOG_ANIMS[curAnim];
    frame = (frame + 1) % a.count;
    nextFrame = now + a.frameMs;
    if (curAnim == ANIM_RUN)  grassScroll += SCALE * 3;
    if (curAnim == ANIM_WALK) grassScroll += SCALE;
    newFrame = true;
  }
  updateLeds();

  // A page owns the whole screen while it's up. Otherwise: the overlay only when something it shows
  // may have changed, the dog box only on its own frames.
  if (pageAlert.on) { updatePageScreen(); return; }
  if (dirty) { updateOverlay(false); dirty = false; }
  if (newFrame) drawDogBox();
}

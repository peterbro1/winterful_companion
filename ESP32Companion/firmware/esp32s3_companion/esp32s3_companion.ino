/*
 * ESP32 Companion — REFERENCE firmware sketch (device side of the protocol)
 * ---------------------------------------------------------------------------
 * Target: Elecrow 1.28" ESP32-S3 round display (rotary encoder + push button + touch).
 *
 * THIS IS A STARTING POINT, NOT A FINISHED FIRMWARE. It implements the full wire protocol
 * (docs/PROTOCOL.md): it sends Hello on boot and on Probe, emits rotary/button/touch Input
 * events, and decodes the Stats/Media/Display/Menu frames from the PC. The display
 * rendering and the exact encoder/touch pins are left as clearly-marked TODOs because they
 * depend on your board variant and chosen graphics stack (TFT_eSPI / LVGL / Arduino_GFX).
 *
 * Dependencies (Library Manager):
 *   - ArduinoJson (v6.x)
 * Board: "ESP32S3 Dev Module" (or the Elecrow board package), with "USB CDC On Boot: Enabled".
 *
 * Build/flash from the Arduino IDE you already have set up. See README.md.
 */

#include <Arduino.h>
#include <ArduinoJson.h>

// ----- protocol constants (keep in sync with FrameCodec.cs) -----
static const uint8_t SOF0 = 0xA5;
static const uint8_t SOF1 = 0x5A;
static const uint8_t PROTO_VERSION = 1;

enum MsgType : uint8_t {
  MSG_HELLO = 0x01, MSG_INPUT = 0x02, MSG_ACK = 0x03, MSG_LOG = 0x04,
  MSG_PROBE = 0x80, MSG_HELLOACK = 0x81, MSG_STATS = 0x82,
  MSG_MEDIA = 0x83, MSG_DISPLAY = 0x85, MSG_PING = 0x86, MSG_MENU = 0x87
};

static const char* FW_VERSION = "1.0.0";
static const char* DEV_MODEL  = "Elecrow-CrowPanel-1.28";

// ----- TODO: set these to your board's actual pins -----
static const int PIN_ENC_A  = 1;   // rotary encoder channel A
static const int PIN_ENC_B  = 2;   // rotary encoder channel B
static const int PIN_BUTTON = 0;   // encoder push button (active low)

// ===========================================================================
// Frame TX
// ===========================================================================
static void sendFrame(uint8_t type, const uint8_t* payload, uint16_t len) {
  uint8_t chk = PROTO_VERSION ^ type ^ (uint8_t)(len & 0xFF) ^ (uint8_t)(len >> 8);
  for (uint16_t i = 0; i < len; i++) chk ^= payload[i];
  Serial.write(SOF0); Serial.write(SOF1);
  Serial.write(PROTO_VERSION); Serial.write(type);
  Serial.write((uint8_t)(len & 0xFF)); Serial.write((uint8_t)(len >> 8));
  if (len) Serial.write(payload, len);
  Serial.write(chk);
}

static void sendJson(uint8_t type, const JsonDocument& doc) {
  uint8_t buf[256];
  size_t n = serializeJson(doc, buf, sizeof(buf));
  sendFrame(type, buf, (uint16_t)n);
}

static void sendHello() {
  StaticJsonDocument<128> d;
  d["proto"] = PROTO_VERSION; d["fw"] = FW_VERSION; d["dev"] = DEV_MODEL; d["id"] = "crowpanel-0001";
  sendJson(MSG_HELLO, d);
}

static void sendRotary(int delta, long pos) {
  StaticJsonDocument<96> d;
  d["src"] = "rotary"; d["delta"] = delta; d["pos"] = pos;
  sendJson(MSG_INPUT, d);
}

static void sendButton(const char* action) {
  StaticJsonDocument<64> d;
  d["src"] = "button"; d["action"] = action;
  sendJson(MSG_INPUT, d);
}

static void sendTouchSwipe(const char* dir) {
  StaticJsonDocument<64> d;
  d["src"] = "touch"; d["action"] = "swipe"; d["dir"] = dir;
  sendJson(MSG_INPUT, d);
}

// ===========================================================================
// Frame RX (incremental parser, mirrors FrameParser.cs)
// ===========================================================================
static uint8_t  rxBuf[512];
static uint16_t rxLen = 0;

static void handleMessage(uint8_t type, const uint8_t* payload, uint16_t len) {
  StaticJsonDocument<512> doc;
  if (len) { if (deserializeJson(doc, payload, len)) return; }

  switch (type) {
    case MSG_PROBE:    sendHello(); break;
    case MSG_HELLOACK: /* handshake complete; doc["time"] has PC clock */ break;
    case MSG_PING:     { StaticJsonDocument<48> a; a["ok"]=true; a["re"]=MSG_PING; sendJson(MSG_ACK, a); } break;
    case MSG_STATS:
      // TODO: render gauges. Available: cpuLoad, cpuTemp, gpuLoad, gpuTemp, ramUsedGb, ramTotalGb, ramLoad.
      // Example: float cpu = doc["cpuLoad"] | 0.0f;
      break;
    case MSG_MEDIA:
      // TODO: show now-playing. doc["title"], doc["artist"], doc["playing"].
      break;
    case MSG_DISPLAY:
      // TODO: apply doc["brightness"] (0-100), doc["theme"], doc["screen"].
      break;
    case MSG_MENU:
      // TODO: Launch-menu names, doc["shortcuts"] (array of strings); send the chosen index as
      // "item" on the button Input (see docs/PROTOCOL.md, Menus).
      break;
  }
}

static void pumpRx() {
  while (Serial.available()) {
    if (rxLen < sizeof(rxBuf)) rxBuf[rxLen++] = (uint8_t)Serial.read();
    else { rxLen = 0; }  // overflow guard: drop and resync
  }

  // Extract any complete frames.
  uint16_t i = 0;
  while (true) {
    // find SOF
    while (i + 1 < rxLen && !(rxBuf[i] == SOF0 && rxBuf[i+1] == SOF1)) i++;
    if (i + 6 > rxLen) break;                          // header not fully present
    uint16_t len = rxBuf[i+4] | (rxBuf[i+5] << 8);
    if (len > sizeof(rxBuf)) { i += 2; continue; }      // implausible; skip this SOF
    uint16_t total = 6 + len + 1;
    if (i + total > rxLen) break;                       // whole frame not here yet

    uint8_t ver = rxBuf[i+2], type = rxBuf[i+3];
    uint8_t chk = ver ^ type ^ rxBuf[i+4] ^ rxBuf[i+5];
    for (uint16_t k = 0; k < len; k++) chk ^= rxBuf[i+6+k];
    if (chk == rxBuf[i+total-1] && ver == PROTO_VERSION) {
      handleMessage(type, &rxBuf[i+6], len);
    }
    i += total;
  }

  // Shift any unconsumed tail to the front.
  if (i > 0) {
    memmove(rxBuf, rxBuf + i, rxLen - i);
    rxLen -= i;
  }
}

// ===========================================================================
// Inputs
// ===========================================================================
static volatile long encoderPos = 0;
static long lastReportedPos = 0;
static int lastButton = HIGH;
static uint32_t btnDownMs = 0;

static void IRAM_ATTR onEncoder() {
  // Minimal quadrature decode; replace with your encoder library for debouncing.
  static uint8_t prev = 0;
  uint8_t a = digitalRead(PIN_ENC_A), b = digitalRead(PIN_ENC_B);
  uint8_t cur = (a << 1) | b;
  if ((prev == 0b00 && cur == 0b01) || (prev == 0b11 && cur == 0b10)) encoderPos++;
  else if ((prev == 0b00 && cur == 0b10) || (prev == 0b11 && cur == 0b01)) encoderPos--;
  prev = cur;
}

static void pollInputs() {
  // Rotary: report net detents since last send.
  long pos = encoderPos;
  if (pos != lastReportedPos) {
    sendRotary((int)(pos - lastReportedPos), pos);
    lastReportedPos = pos;
  }

  // Button: short vs long press.
  int b = digitalRead(PIN_BUTTON);
  if (b == LOW && lastButton == HIGH) btnDownMs = millis();
  if (b == HIGH && lastButton == LOW) {
    uint32_t held = millis() - btnDownMs;
    sendButton(held >= 600 ? "long" : "short");
  }
  lastButton = b;

  // TODO: touch — read the capacitive touch controller (e.g. CST816) and call
  // sendTouchSwipe("left"/"right"/"up"/"down") or send a tap Input frame.
}

// ===========================================================================
void setup() {
  Serial.begin(115200);
  pinMode(PIN_ENC_A, INPUT_PULLUP);
  pinMode(PIN_ENC_B, INPUT_PULLUP);
  pinMode(PIN_BUTTON, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(PIN_ENC_A), onEncoder, CHANGE);
  attachInterrupt(digitalPinToInterrupt(PIN_ENC_B), onEncoder, CHANGE);

  // TODO: init the TFT panel + touch here (TFT_eSPI / LVGL / Arduino_GFX).

  delay(50);
  // Human-readable boot line: lets you confirm the firmware is alive on this COM port from the
  // Arduino Serial Monitor. The PC app discards any bytes before a frame's A5 5A marker, so this
  // text does not disturb the binary protocol.
  Serial.printf("ESP32 Companion firmware %s (%s) ready\r\n", FW_VERSION, DEV_MODEL);
  sendHello();   // announce on boot so the PC pairs immediately
}

void loop() {
  pumpRx();
  pollInputs();
  delay(5);
}

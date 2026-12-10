// M5Stack Dial - Pixel-dog desk buddy + desktop-companion link
//
// Winter, a pixel-art retriever (the original art in ../DogPixel/art, animated by DogPixel/tools/animate_art.py)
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
//     PAGE     knob: Winter wags                                    press: page your group "wanna play?"
//     WINTER   knob: next / prev pose   press: Winter wags (and the press goes to the PC; "dog" on the wire)
//   Long press (any menu): open the companion's Settings.   Tap: the dog wags.
//   Each menu can be switched off in the app's Settings (Dog & Dial > Screens).
//
//   The dog sits, walks, runs and sleeps with the PC's CPU load, idle time and the time of night.
//   A page from a friend takes over the whole screen, whatever menu is up; press to answer
//   "I'm in", swipe or tap to dismiss it.
//
// Boards:     the M5Stack Dial and the Elecrow CrowPanel 1.28" rotary display, from one build: it
//             works out which board it's on at startup (board.h). Tools > Board > "ESP32S3 Dev
//             Module", Flash Size "8MB", Partition Scheme "8M with spiffs" (two app slots, for
//             updates), PSRAM disabled. FQBN:
//             esp32:esp32:esp32s3:FlashSize=8M,PartitionScheme=default_8MB,CDCOnBoot=cdc,USBMode=hwcdc
// Libraries:  "M5Dial" by M5Stack (pulls in M5Unified + M5GFX); the core's WiFi/Update
// USB:        Tools > USB CDC On Boot > Enabled  (so Serial is the USB port the app opens)

#include "board.h"
#include <Preferences.h>
#include <Update.h>
#include <sys/time.h>
#include "art_sprites.h"
#include "net.h"
#include "ui_fonts.h"

#define FW_VERSION "1.4.8"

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
// The info card under the dog: a capsule that sits in the ring's gap at the bottom.
constexpr int PILL_W = 120, PILL_H = 40, PILL_X = CX - PILL_W / 2, PILL_Y = 186;

// Off-screen buffer for the pill. (A whole-screen buffer would take 115 KB, which Wi-Fi +
// HTTPS need; the dog box is composed in small strips and everything else is drawn straight to the
// panel.)
M5Canvas pillSpr;
M5Canvas dotsSpr;  // the menu dots row, so the sliding indicator never flickers
M5Canvas rowSpr;   // one row of the Page screen's roster

// ---- companion protocol (matches docs/PROTOCOL.md + FrameCodec.cs) --------------------------
static const uint8_t SOF0 = 0xA5, SOF1 = 0x5A, PROTO_VERSION = 1;
enum MsgType : uint8_t {
  MSG_HELLO = 0x01, MSG_INPUT = 0x02, MSG_ACK = 0x03, MSG_LOG = 0x04, MSG_STATUS = 0x05,
  MSG_PROBE = 0x80, MSG_HELLOACK = 0x81, MSG_STATS = 0x82,
  MSG_MEDIA = 0x83, MSG_DISPLAY = 0x85, MSG_PING = 0x86, MSG_MENU = 0x87,
  MSG_SETTINGS = 0x88, MSG_FW_BEGIN = 0x8A, MSG_FW_CHUNK = 0x8B, MSG_FW_END = 0x8C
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
// to the PC carries the menu name and the app maps it per menu; Clock, Launch, Page and Winter also
// act here. The ring and the pill show the current menu's value.
// MENU_FRIENDS is the Page screen and MENU_DOG is Winter's; their wire names stay "friends" / "dog".
// A MenuId is also the menu's bit in the app's "menus" mask, so new menus go on the end; the
// swipe order is MENU_ORDER.
enum MenuId : uint8_t { MENU_CLOCK, MENU_VOLUME, MENU_MIC, MENU_MEDIA, MENU_LAUNCH, MENU_FRIENDS, MENU_DOG, MENU_SCORE, MENU_COUNT };
const char* const MENU_NAMES[MENU_COUNT]  = {"clock", "volume", "mic", "media", "launch", "friends", "dog", "score"};  // on the wire
const char* const MENU_TITLES[MENU_COUNT] = {"Clock", "Volume", "Mic", "Media", "Launch", "Page", "Winter", "Score"};
const uint8_t MENU_ORDER[MENU_COUNT] = {MENU_CLOCK, MENU_VOLUME, MENU_MIC, MENU_MEDIA, MENU_LAUNCH, MENU_FRIENDS, MENU_SCORE, MENU_DOG};
// Which menus are on (bit n = MenuId n), from the app's Settings; kept in flash under "menus".
constexpr uint8_t ALL_MENUS = (uint8_t)((1u << MENU_COUNT) - 1);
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

// Score menu: tonight's wins and losses, kept on the Dial (flash key "score") until reset by hand.
// The knob picks what a press does: one detent right = log a win, left = a loss; two right = undo
// the last one, two left = reset (asks twice). It drifts back to neutral when left alone.
struct ScoreTally {
  uint16_t wins = 0, losses = 0;
  uint32_t hist = 0;     // the latest results, newest in bit 0 (1 = win), for undo and streaks
  uint8_t  histLen = 0;  // how many bits of hist are real (at most 32)
};
ScoreTally score;
int8_t   scoreSel = 0;          // -2 reset, -1 loss, 0 neutral, +1 win, +2 undo
uint32_t scoreSelMs = 0;        // last turn or press on the Score menu
bool     resetArmed = false;    // "Sure?" - the next press clears the tally
constexpr uint32_t SCORE_IDLE_MS = 4000;

// A logged game takes over the screen for a moment (see updateCelebration).
struct Celebration {
  bool     on = false;
  bool     win = true;
  uint32_t since = 0, until = 0;
  bool     drawn = false;
  int      ringShown = 0;
  uint8_t  frame = 0;
  uint32_t nextFrame = 0, nextFx = 0;
  uint8_t  note = 0;            // the Dial's little tune
  const char* quip = "";
};
Celebration celeb;

// Media menu: what's playing (MSG_MEDIA).
char     mediaTitle[40] = "";
bool     mediaPlaying   = false;

// One short message over the card: "Paged!", "Sent"...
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
uint32_t lastPagedMs = 0;       // when this Dial last sent "wanna play?" (answers to it pop up)

// The Page screen's roster (see net.h): who's online and what they did with the latest page. The
// knob scrolls it. It replaces Winter on that screen, in a panel over the dog box.
Roster   roster;
bool     rosterShown = false;   // the panel is on the panel (the LCD)
uint32_t rosterRevShown = 0;
float    rosterPx = 0;          // scroll offset as drawn
int      rosterTarget = 0;      // scroll offset to ease to
bool     rosterDirty = false;
struct RosterCount { int in = 0, out = 0, got = 0, online = 0; bool hostMe = false; };

// Settings kept in flash (the network ones live in NetConfig, see net.h). Saved as one blob and only
// read back when the stored size matches, so the layout stays byte-identical to older firmware: the
// reserved fields once held settings that are gone and are never read.
struct DialPrefs {
  bool     reserved0 = true;
  uint16_t reserved1 = 60, reserved2 = 90;
  bool     reserved4 = true;
  int16_t  utcOffsetMin = 0;    // the PC's, for the clock before the weather service reports one
  uint8_t  reserved3 = 70;
  int8_t   quietFrom = 23, quietTo = 7;  // no beeps between these hours (-1 = off)
};
DialPrefs prefsData;
NetConfig netCfg;
NetStatus netSt;
Preferences prefs;

// Firmware update over USB (MSG_FW_*).
bool     fwActive = false;
uint32_t fwSize = 0, fwNext = 0, fwLastMs = 0;

// The CrowPanel's LEDs (see updateLeds), from the app's Settings; kept in flash under "ledOn" and
// "ledBright" (not in DialPrefs, so its size, and everyone's saved prefs, stay as they are).
bool     ledOn = true;
uint8_t  ledBright = 40;        // 1-100 %
constexpr uint32_t LED_GREEN = 0x00FF30, LED_GOLD = 0xFFB000, LED_AMBER = 0xFF5A00,
                   LED_BLUE = 0x0050FF, LED_TAP = 0xFFD0A0, LED_RED = 0xFF1808;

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
  uint16_t ringTrack = 0;       // the unfilled part (the Score ring's losses are red)
  uint8_t  pillLines = 1;       // 1 = one centred line, 2 = value over a label
  uint8_t  pillKind = 0;        // what the card is showing (see PillKind); a new kind slides in
  uint16_t bigCol = 0;
  uint16_t fillCol = 0;         // the card's colour (tinted for alerts)
  char     big[24] = "", small[24] = "";
};
OverlayState shown;
enum PillKind : uint8_t { PK_UPDATE = 1, PK_TITLE, PK_POPUP, PK_MISSED, PK_VALUE, PK_VALUE_ALT, PK_VALUE_FLASH, PK_SCORE_PICK };

// ---- animation state -----------------------------------------------------------------------
// Everything moves on its own ~60 fps clock and only repaints its own small area, so nothing ever
// needs a whole-screen buffer:
//   * the info card slides: sideways to the next menu's card on a swipe, up when its content
//     changes kind (a popup arriving, the menu's name giving way to its value);
//   * the ring eases to each new value, and on a swipe drains and refills in the new menu's colour;
//   * the lit menu dot glides (and stretches) to its new place;
//   * on a swipe Winter hops and the grass scrolls the way you swiped.
constexpr uint32_t ANIM_FRAME_MS = 16;
struct PillAnim {
  bool         on = false;
  int8_t       dx = 0, dy = 0;     // where the new card comes in from (+1 = right / below)
  uint32_t     start = 0;
  OverlayState from;               // the card sliding out
};
PillAnim pillAnim;
constexpr uint32_t PILL_SLIDE_MS = 260;

struct RingAnim {
  bool     drawn = false;          // the ring is on the panel at `val` / `col`
  int      val = 0;                // 0-100 as drawn
  uint16_t col = 0;
  uint16_t track = 0;              // the unfilled part's colour as drawn
  uint8_t  menu = 255;             // the menu whose gauge is drawn
  int      target = 0;
  uint16_t targetCol = 0, targetTrack = 0;
  uint8_t  targetMenu = 255;
  uint32_t next = 0;
};
RingAnim ringAnim;

struct DotsAnim {
  float    pos = -1;               // the lit dot's place, in dots (-1 = not drawn yet)
  int      target = 0;
  uint32_t next = 0;
  bool     dirty = true;
};
DotsAnim dotsAnim;

struct SwipeAnim {
  bool     on = false;
  int8_t   dir = 1;                // +1 = swiped left (to the next menu)
  uint32_t start = 0, next = 0;
};
SwipeAnim swipeAnim;
constexpr uint32_t SWIPE_HOP_MS = 320;
int dogLift = 0;                   // px Winter is lifted off the grass (the swipe hop)

// Smooth (anti-aliased) Montserrat, from ui_fonts.h; loaded once in setup.
enum UiFontId { F_LABEL, F_LINE, F_MID, F_VALUE, F_HUGE, F_COUNT };
struct UiFont { lgfx::PointerWrapper data; lgfx::VLWfont font; };
UiFont uiFonts[F_COUNT];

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
// A page arrived (kind "play") or a friend answered "I'm in" ("ok"): the app plays a chime on the
// PC, so it's heard from the next room too.
static void sendPagerEvent(const char* kind, const char* from) {
  char p[96], who[24];
  size_t n = 0;
  for (const char* c = from; *c && n + 1 < sizeof(who); c++) if (*c != '"' && *c != '\\') who[n++] = *c;
  who[n] = 0;
  snprintf(p, sizeof(p), "{\"src\":\"pager\",\"kind\":\"%s\",\"from\":\"%s\",\"menu\":\"%s\"}", kind, who, MENU_NAMES[menu]);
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

static bool pagerReady() { return netCfg.pagerOn && netCfg.pagerUrl[0] && netCfg.group[0] && netCfg.ssid[0]; }

// Menus that are switched on, in order. Never empty: an all-off mask means all on.
static bool menuOn(uint8_t m) { return menuMask & (1 << m); }
static int orderPos(uint8_t m) {
  for (int i = 0; i < MENU_COUNT; i++) if (MENU_ORDER[i] == m) return i;
  return 0;
}
static uint8_t nextMenu(uint8_t from, int dir) {
  const int p = orderPos(from);
  for (int i = 1; i <= MENU_COUNT; i++) {
    const uint8_t m = MENU_ORDER[(p + dir * i + MENU_COUNT * 2) % MENU_COUNT];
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

// Quiet hours (from the app; default 11 pm to 7 am): no beeps for pages.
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
// chase), a win (rainbow) or loss (dim red) being shown, a page nobody answered (slow dim amber breathing until the Dial is next touched). A knob
// press gives a brief dim blink over whatever is showing (not over an update's progress).
static void updateLeds() {
  if (!hw::hasLeds()) return;
  if (hw::btnPressed()) hw::ledsFlash(LED_TAP, 180, 1, 60);
  const int updating = fwActive ? (int)(fwNext * 100 / max<uint32_t>(fwSize, 1)) : netSt.otaProgress;
  if (updating >= 0)                       hw::ledsEffect(hw::LEDS_FILL, LED_BLUE, (uint8_t)min(updating, 100));
  else if (pageAlert.on && pageAlert.play) hw::ledsEffect(hw::LEDS_CHASE, LED_GREEN);
  else if (celeb.on && celeb.win)          hw::ledsEffect(hw::LEDS_PARTY, 0, 255);
  else if (celeb.on)                       hw::ledsEffect(hw::LEDS_BREATHE, LED_RED, 150);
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
  // A mask saved before the Score menu existed has no bit for it: show it (the app can hide it).
  if (prefs.getUChar("menuBits", 7) < MENU_COUNT) {
    if (prefs.isKey("menus")) { menuMask |= 1 << MENU_SCORE; prefs.putUChar("menus", menuMask); }
    prefs.putUChar("menuBits", MENU_COUNT);
  }
  if (!menuMask) menuMask = ALL_MENUS;
  if (prefs.getBytesLength("score") == sizeof(ScoreTally)) prefs.getBytes("score", &score, sizeof(ScoreTally));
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

  dirty = true;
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
  bool pagerSet = netCfg.pagerOn && netCfg.pagerUrl[0] && netCfg.group[0] && netCfg.ssid[0];
  const char* pager = !pagerSet ? "off" : netSt.pagerUp ? "connected" : "connecting";
  char p[160];
  int n = snprintf(p, sizeof(p), "{\"wifi\":\"%s\",\"ip\":\"%s\",\"pager\":\"%s\"", wifi, netSt.ip, pager);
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
const uint16_t STAR_DIM  = rgb(64, 72, 112);
const uint16_t GROUND    = rgb(38, 62, 46);
const uint16_t GRASS     = rgb(66, 104, 70);
const uint16_t GRASS_TOP = rgb(84, 132, 86);
static const uint8_t STARS[][2] = {{62, 40}, {170, 36}, {196, 70}, {44, 96}, {150, 18}, {206, 118}, {30, 140}, {88, 22}};
constexpr int STAR_COUNT = sizeof(STARS) / sizeof(STARS[0]);

// ---- rendering -----------------------------------------------------------------------------
// Nothing is redrawn unless it changed, and only the changed area is sent to the panel:
//   * every animation frame: just the dog box (sky/ground fill, grass tufts, sprite), composed and
//     pushed a strip of rows at a time;
//   * the link dot, the menu dots, a slice of the ring or the info card: only when what it shows
//     changes or while it animates (see updateOverlay and the *Step functions). The card and the
//     dots are composed in small sprites; the ring is drawn straight onto the panel a slice at a time.
// The dog box lies inside the ring's inner edge and above the card, so nothing overlaps it.

static_assert(SCALE == 2, "drawDogBox writes 2x2 blocks");
static_assert(BOX_Y + BOX_H <= PILL_Y, "dog box must stay above the info card");
static_assert(DOG_Y == BOX_Y, "drawDogBox assumes the sprite starts at the top of the box");

constexpr float    RING_START = 135.0f, RING_SWEEP = 270.0f;
// The ring is a stroke 8 px wide with round ends along a circle of radius RING_MID, drawn
// anti-aliased by ringRender (see there).
constexpr float    RING_MID = 113.5f, RING_HALF = 4.0f;
constexpr int      RING_OUT = 117;                         // outer edge, for layout checks
const uint16_t     RING_TRACK = rgb(14, 18, 36);
const uint16_t     RING_VALUE = rgb(0, 200, 255);
const uint16_t     RING_MUTED = rgb(110, 110, 122);
const uint16_t     RING_LAUNCH = rgb(255, 170, 0);
const uint16_t     RING_GOOD  = rgb(80, 220, 120);
const uint16_t     RING_WARN  = rgb(240, 200, 60);
const uint16_t     RING_BAD   = rgb(240, 80, 80);
const uint16_t     RING_CLOCK = rgb(160, 168, 220);
const uint16_t     RING_LOSSES = rgb(120, 36, 46);         // the Score ring's unfilled part
const uint16_t     WIN_GOLD   = rgb(255, 200, 60);
const uint16_t     PILL_EDGE  = rgb(0, 200, 255);          // the accent: menu names, tags
const uint16_t     CARD       = rgb(18, 30, 24);           // the info card on the grass
const uint16_t     CARD_ALERT = rgb(74, 40, 10);
const uint16_t     PILL_ALERT = rgb(255, 170, 70);
const uint16_t     PILL_TEXT  = rgb(225, 232, 228);
const uint16_t     PILL_LABEL = rgb(150, 184, 166);
const uint16_t     PILL_DIM   = rgb(150, 156, 162);
const uint16_t     LINK_ON    = rgb(70, 220, 130);
const uint16_t     LINK_OFF   = rgb(84, 90, 118);
const uint16_t     DOT_IDLE   = rgb(70, 78, 118);
constexpr int      LINK_Y = 16;
constexpr int      MENU_DOTS_Y = 27;   // in the sky between the link dot and the dog box
constexpr int      MIC_LABEL_Y = 39;   // "MIC OFF", just above the dog box
constexpr int      DOT_GAP = 11;
constexpr int      DOTS_W = 100, DOTS_H = 8;
// Winter hops this high on a swipe; the dog box always covers these rows of sky above the sprite
// too, so the ears never get clipped.
constexpr int      HOP_MAX = 6;
constexpr int      BOX_TOP = BOX_Y - HOP_MAX, BOX_ROWS = BOX_H + HOP_MAX;
static_assert(BOX_TOP > MIC_LABEL_Y + 4, "the hop must stay clear of the MIC OFF label");

static uint16_t swap16(uint16_t c) { return (uint16_t)((c >> 8) | (c << 8)); }
static uint16_t dogPal[256];  // DOG_PALETTE in the panel's byte order (big-endian RGB565)

static float volAngle(int v) { return RING_START + RING_SWEEP * v / 100.0f; }
static float easeOut(float t) { t = 1.0f - constrain(t, 0.0f, 1.0f); return 1.0f - t * t * t; }

// ---- fonts ---------------------------------------------------------------------------------
static const lgfx::IFont* uiFont(int id) { return &uiFonts[id].font; }
static void fontsBegin() {
  static const uint8_t* const SRC[F_COUNT] = {VLW_LABEL, VLW_LINE, VLW_MID, VLW_VALUE, VLW_HUGE};
  static const size_t LEN[F_COUNT] = {sizeof(VLW_LABEL), sizeof(VLW_LINE), sizeof(VLW_MID),
                                      sizeof(VLW_VALUE), sizeof(VLW_HUGE)};
  for (int i = 0; i < F_COUNT; i++) {
    uiFonts[i].data.set(SRC[i], LEN[i]);
    uiFonts[i].font.loadFont(&uiFonts[i].data);
  }
}
static const lgfx::IFont* const FONTS_BIG[]   = {&uiFonts[F_VALUE].font, &uiFonts[F_MID].font, &uiFonts[F_LINE].font, &uiFonts[F_LABEL].font};
static const lgfx::IFont* const FONTS_LINE[]  = {&uiFonts[F_LINE].font, &uiFonts[F_LABEL].font};
static const lgfx::IFont* const FONTS_SMALL[] = {&uiFonts[F_LABEL].font};
static const lgfx::IFont* const FONTS_NAME[]  = {&uiFonts[F_HUGE].font, &uiFonts[F_VALUE].font, &uiFonts[F_MID].font};

// Text in the largest of `fonts` (largest first) that fits maxW; in the last one, cut with an ellipsis.
static void drawFitted(LovyanGFX& g, const char* text, int x, int y, int maxW,
                       const lgfx::IFont* const* fonts, int nFonts) {
  for (int i = 0; i < nFonts; i++) {
    g.setFont(fonts[i]);
    if (g.textWidth(text) <= maxW || i == nFonts - 1) break;
  }
  char buf[40];
  strlcpy(buf, text, sizeof(buf));
  if (g.textWidth(buf) > maxW) {
    size_t n = strlen(buf);
    while (n > 1) {
      buf[--n] = 0;
      // Never cut a UTF-8 character in half.
      size_t k = n;
      while (k && ((uint8_t)buf[k - 1] & 0xC0) == 0x80) k--;
      if (k) {
        const uint8_t lead = buf[k - 1];
        const size_t len = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
        if (n - (k - 1) < len) { n = k - 1; buf[n] = 0; }
      }
      while (n && buf[n - 1] == ' ') buf[--n] = 0;
      char t[44];
      snprintf(t, sizeof(t), "%s\xE2\x80\xA6", buf);
      if (g.textWidth(t) <= maxW) { strlcpy(buf, t, sizeof(buf)); break; }
    }
  }
  g.drawString(buf, x, y);
}

// ---- ring ----------------------------------------------------------------------------------
// The ring is rendered pixel by pixel rather than with the library's arcs: every pixel it touches
// gets its exact final colour (background, then the track, then the value, each blended by how
// much of the pixel it covers), so repainting any part of it any number of times can never leave
// stray pixels, and the edges and round ends come out smooth. A change only renders the pixels
// near the levels that changed.
int32_t ringBg = -1;  // what's behind the ring: -1 = the scene (sky, grass), else a flat colour
uint16_t ringTrack = RING_TRACK;  // the unfilled part

static uint16_t mix565(uint16_t a, uint16_t b, int k) {  // k = 0..256 of b over a
  const int ar = a >> 11, ag = (a >> 5) & 63, ab = a & 31;
  const int br = b >> 11, bg = (b >> 5) & 63, bb = b & 31;
  return (uint16_t)(((ar + (((br - ar) * k) >> 8)) << 11) | ((ag + (((bg - ag) * k) >> 8)) << 5) |
                    (ab + (((bb - ab) * k) >> 8)));
}

// How much of a pixel the stroke along [t0, t1] (degrees from RING_START) covers, 0..256.
// (dx, dy) is the pixel from the centre, d its distance, t its angle; e0 / e1 are the end points.
static int strokeCover(float dx, float dy, float d, float t, float t0, float t1,
                       float e0x, float e0y, float e1x, float e1y) {
  float dist;
  if (t >= t0 && t <= t1) dist = fabsf(d - RING_MID);
  else {
    const float d0 = hypotf(dx - e0x, dy - e0y), d1 = hypotf(dx - e1x, dy - e1y);
    dist = min(d0, d1);
  }
  const float c = RING_HALF + 0.5f - dist;
  return c <= 0 ? 0 : c >= 1 ? 256 : (int)(c * 256);
}

static uint16_t ringRow[240];

// Render the ring showing level v in col, but only the pixels whose angle lies in [lo, hi]
// (degrees from RING_START; the gap at the bottom is -45..0 and 270..315).
static void ringRender(int v, uint16_t col, float lo, float hi) {
  v = constrain(v, 0, 100);
  lo = max(lo, -45.0f);
  hi = min(hi, 315.0f);
  if (hi <= lo) return;
  const float ccx = 119.5f, ccy = 119.5f;        // the panel's true centre
  const float rIn = RING_MID - RING_HALF - 1.5f, rOut = RING_MID + RING_HALF + 1.5f;
  const float tv = RING_SWEEP * v / 100.0f;
  auto endPt = [](float t, float& x, float& y) {
    const float a = (RING_START + t) * DEG_TO_RAD;
    x = RING_MID * cosf(a);
    y = RING_MID * sinf(a);
  };
  float tsx, tsy, tex, tey, vex, vey;
  endPt(0, tsx, tsy);
  endPt(RING_SWEEP, tex, tey);
  endPt(tv, vex, vey);

  // Rows to scan: the bounding box of the angular range, at the outer radius.
  float ymin = 1e9f, ymax = -1e9f, xmin = 1e9f, xmax = -1e9f;
  auto grow = [&](float t, float r) {
    const float a = (RING_START + t) * DEG_TO_RAD;
    const float x = r * cosf(a), y = r * sinf(a);
    ymin = min(ymin, y); ymax = max(ymax, y); xmin = min(xmin, x); xmax = max(xmax, x);
  };
  grow(lo, rOut); grow(hi, rOut); grow(lo, rIn); grow(hi, rIn);
  for (float q = -RING_START; q < 360.0f + RING_SWEEP; q += 90.0f)  // the axes the range crosses
    for (int w = -1; w <= 1; w++) {
      const float t = q + w * 360.0f;
      if (t > lo && t < hi) grow(t, rOut);
    }
  const int y0 = max(0, (int)floorf(ccy + ymin) - 1), y1 = min(H - 1, (int)ceilf(ccy + ymax) + 1);
  const int xl = max(0, (int)floorf(ccx + xmin) - 1), xr = min(W - 1, (int)ceilf(ccx + xmax) + 1);

  auto& lcd = LCD;
  lcd.startWrite();
  for (int y = y0; y <= y1; y++) {
    const float dy = y - ccy;
    if (fabsf(dy) > rOut) continue;
    const uint16_t bg = ringBg >= 0 ? (uint16_t)ringBg
                      : y < GROUND_Y ? SKY : (y < GROUND_Y + SCALE ? GRASS_TOP : GROUND);
    const float xo = sqrtf(rOut * rOut - dy * dy);
    const float xi = fabsf(dy) < rIn ? sqrtf(rIn * rIn - dy * dy) : 0.0f;
    // Two spans per row (left and right of the hole), or one across the top and bottom.
    const int spans[2][2] = {{(int)floorf(ccx - xo), (int)ceilf(ccx - xi)},
                             {(int)floorf(ccx + xi), (int)ceilf(ccx + xo)}};
    for (int sp = 0; sp < 2; sp++) {
      int runX = -1, runN = 0;
      const int a = max(spans[sp][0], xl), b = min(spans[sp][1], xr);
      for (int x = a; x <= b + 1; x++) {
        bool put = false;
        if (x <= b) {
          const float dx = x - ccx;
          const float d = sqrtf(dx * dx + dy * dy);
          if (d >= rIn && d <= rOut) {
            float t = atan2f(dy, dx) * RAD_TO_DEG - RING_START;
            while (t < -45.0f) t += 360.0f;
            while (t >= 315.0f) t -= 360.0f;
            if (t >= lo && t <= hi) {
              uint16_t c = bg;
              const int kt = strokeCover(dx, dy, d, t, 0, RING_SWEEP, tsx, tsy, tex, tey);
              if (kt) c = mix565(c, ringTrack, kt);
              if (v > 0) {
                const int kv = strokeCover(dx, dy, d, t, 0, tv, tsx, tsy, vex, vey);
                if (kv) c = mix565(c, col, kv);
              }
              if (runN == 0) runX = x;
              ringRow[runN++] = swap16(c);
              put = true;
            }
          }
        }
        if (!put && runN) {
          lcd.pushImage(runX, y, runN, 1, (const lgfx::swap565_t*)ringRow);
          runN = 0;
        }
      }
    }
  }
  lcd.endWrite();
}

// The whole ring at level v.
static void ringDraw(int v, uint16_t col) { ringRender(v, col, -45.0f, 315.0f); }

// From one level to another in the same colour: only the pixels around the part that changed.
static void ringPaint(int from, int to, uint16_t col) {
  from = constrain(from, 0, 100);
  to = constrain(to, 0, 100);
  if (from == to) return;
  constexpr float END_DEG = (RING_HALF + 2.0f) / RING_MID * RAD_TO_DEG;  // a round end's reach
  const float a = RING_SWEEP * min(from, to) / 100.0f, b = RING_SWEEP * max(from, to) / 100.0f;
  ringRender(to, col, a - END_DEG, b + END_DEG);
}

// The menu ring eases toward its target; switching menus drains it, then fills the new gauge.
static void ringStep(uint32_t now) {
  RingAnim& r = ringAnim;
  if (!r.drawn || (int32_t)(now - r.next) < 0) return;
  if (r.menu == r.targetMenu && (r.col != r.targetCol || r.track != r.targetTrack)) {
    r.col = r.targetCol;  // same gauge, new colours (muted, or the first game logged): at once
    r.track = ringTrack = r.targetTrack;
    ringDraw(r.val, r.col);
  }
  if (r.menu != r.targetMenu) {
    if (r.val > 0) {
      const int nv = max(0, r.val - max(5, r.val / 3));
      ringPaint(r.val, nv, r.col);
      r.val = nv;
      r.next = now + ANIM_FRAME_MS;
      return;
    }
    r.menu = r.targetMenu;
    r.col = r.targetCol;
    if (r.track != r.targetTrack) { r.track = ringTrack = r.targetTrack; ringDraw(0, r.col); }
  }
  if (r.val == r.target) return;
  const int d = r.target - r.val;
  const int step = d > 0 ? max(1, (d + 2) / 4) : min(-1, (d - 2) / 4);  // ease out
  ringPaint(r.val, r.val + step, r.col);
  r.val += step;
  r.next = now + ANIM_FRAME_MS;
}

// ---- dog -----------------------------------------------------------------------------------
// Static background, drawn only for a full redraw.
void drawScene() {
  auto& lcd = LCD;
  lcd.startWrite();
  lcd.fillRect(0, 0, W, GROUND_Y, SKY);
  for (auto& s : STARS) lcd.fillRect(s[0], s[1], SCALE, SCALE, STAR);
  lcd.fillRect(0, GROUND_Y, W, H - GROUND_Y, GROUND);
  lcd.fillRect(0, GROUND_Y, W, SCALE, GRASS_TOP);
  lcd.endWrite();
}

// Now and then one star dims and comes back.
static void twinkle(uint32_t now) {
  static uint32_t next = 0;
  static int dimStar = -1;
  if ((int32_t)(now - next) < 0) return;
  auto& lcd = LCD;
  if (dimStar >= 0) {
    lcd.fillRect(STARS[dimStar][0], STARS[dimStar][1], SCALE, SCALE, STAR);
    dimStar = -1;
    next = now + 900 + esp_random() % 2200;
  } else {
    dimStar = esp_random() % STAR_COUNT;
    if (rosterShown && inRosterPanel(STARS[dimStar][0], STARS[dimStar][1])) { dimStar = -1; return; }
    lcd.fillRect(STARS[dimStar][0], STARS[dimStar][1], SCALE, SCALE, STAR_DIM);
    next = now + 250 + esp_random() % 350;
  }
}

// The per-frame part, composed in strips of rows and pushed strip by strip: each row gets its
// sky / grass / ground fill, the scrolling tufts and the 2x sprite pixels, so every screen pixel is
// written once with its final colour (no clear-then-draw, so no flicker) and only a 4 KB strip is
// needed instead of a 34 KB box buffer.
constexpr int STRIP_H = 16;
static uint16_t strip[DOG_W * STRIP_H];  // big-endian RGB565, the panel's byte order

void drawDogBox() {
  const uint16_t sky = swap16(SKY), top = swap16(GRASS_TOP), gnd = swap16(GROUND), grass = swap16(GRASS);
  const uint8_t* art = DOG_ANIMS[curAnim].frames + frame * SPRITE_W * SPRITE_H;
  const int artTop = DOG_Y - dogLift;               // screen row of the sprite's first row
  const int scroll = ((grassScroll % 27) + 27) % 27;
  auto& lcd = LCD;
  lcd.startWrite();
  for (int y0 = 0; y0 < BOX_ROWS; y0 += STRIP_H) {
    const int rows = min(STRIP_H, BOX_ROWS - y0);
    for (int r = 0; r < rows; r++) {
      const int sy = BOX_TOP + y0 + r;
      const uint16_t bg = sy < GROUND_Y ? sky : (sy < GROUND_Y + SCALE ? top : gnd);
      uint16_t* row = strip + r * DOG_W;
      for (int x = 0; x < DOG_W; x++) row[x] = bg;

      // Tufts every 27 px: a 4x2 blade two rows under the grass line, a 2x2 one under that.
      const int gy = sy - GROUND_Y;
      if (gy >= SCALE && gy < SCALE * 3) {
        const bool blade = gy < SCALE * 2;
        for (int x = -scroll; x < DOG_W; x += 27) {
          const int x0 = blade ? x : x + SCALE * 4, x1 = x0 + (blade ? SCALE * 2 : SCALE);
          for (int i = max(x0, 0); i < min(x1, DOG_W); i++) row[i] = grass;
        }
      }

      const int dy = sy - artTop;
      if (dy >= 0 && dy < SPRITE_H * SCALE) {
        const uint8_t* px = art + (dy / SCALE) * SPRITE_W;
        for (int x = 0; x < SPRITE_W; x++) {
          const uint8_t i = px[x];
          if (i) row[2 * x] = row[2 * x + 1] = dogPal[i];
        }
      }
    }
    lcd.pushImage(DOG_X, BOX_TOP + y0, DOG_W, rows, (const lgfx::swap565_t*)strip);
  }
  lcd.endWrite();
}

// The dog at 1x (64x64) on a plain background, for the page screen and the splash.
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

// On a swipe Winter hops and the grass scrolls the way you swiped. True when the dog box needs
// repainting.
static bool swipeStep(uint32_t now) {
  if (!swipeAnim.on || (int32_t)(now - swipeAnim.next) < 0) return false;
  swipeAnim.next = now + ANIM_FRAME_MS;
  const float t = (now - swipeAnim.start) / (float)SWIPE_HOP_MS;
  if (t >= 1.0f) {
    swipeAnim.on = false;
    dogLift = 0;
    return true;
  }
  dogLift = (int)lroundf(sinf(t * PI) * HOP_MAX);
  grassScroll += swipeAnim.dir * 4;
  return true;
}

// ---- the Page screen's roster ------------------------------------------------------------------
// A panel over the dog box listing who's online in the group and, for the latest "wanna play?",
// who sent it, who's in, who's out (not now) and whose Dial it reached. One row per person, composed
// in a row sprite and pushed clipped to the list area, so scrolling is smooth and flicker-free.
constexpr int PANEL_X = 40, PANEL_Y = BOX_TOP, PANEL_W = 160, PANEL_H = 136, PANEL_R = 16;
constexpr int ROSTER_X = 46, ROSTER_Y = 54, ROSTER_W = 148, ROSTER_ROW = 24;
constexpr int ROSTER_H = 5 * ROSTER_ROW;  // whole rows, so none ever shows cut off at the bottom
static_assert(PANEL_X <= DOG_X && PANEL_X + PANEL_W >= DOG_X + DOG_W, "the panel must cover the dog");
static_assert(ROSTER_Y + ROSTER_H <= PANEL_Y + PANEL_H - 4, "the list must stay inside the panel");

// The scene (sky, stars, grass line, ground) inside a rectangle, as drawScene paints it.
static void drawSceneRect(int x, int y, int w, int h) {
  auto& lcd = LCD;
  lcd.startWrite();
  const int y1 = y + h;
  auto band = [&](int a, int b, uint16_t c) {
    a = max(a, y); b = min(b, y1);
    if (b > a) lcd.fillRect(x, a, w, b - a, c);
  };
  band(0, GROUND_Y, SKY);
  band(GROUND_Y, GROUND_Y + SCALE, GRASS_TOP);
  band(GROUND_Y + SCALE, H, GROUND);
  for (auto& st : STARS)
    if (st[0] >= x && st[0] < x + w && st[1] >= y && st[1] < y1) lcd.fillRect(st[0], st[1], SCALE, SCALE, STAR);
  lcd.endWrite();
}

static bool inRosterPanel(int x, int y) {
  return x >= PANEL_X && x < PANEL_X + PANEL_W && y >= PANEL_Y && y < PANEL_Y + PANEL_H;
}

static int rosterMaxScroll() { return max(0, roster.count * ROSTER_ROW - ROSTER_H); }

static void composeRosterRow(const RosterPerson& p) {
  const uint16_t bg = CARD;
  rowSpr.fillSprite(bg);
  const int cy = ROSTER_ROW / 2;
  // The dot: gold = sent the page, green = in, red = not now, a cyan ring = got it, small = no part
  // in it (green if online).
  switch (p.state) {
    case RS_HOST: rowSpr.fillSmoothCircle(10, cy, 5, WIN_GOLD); break;
    case RS_IN:   rowSpr.fillSmoothCircle(10, cy, 5, RING_GOOD); break;
    case RS_OUT:  rowSpr.fillSmoothCircle(10, cy, 5, RING_BAD); break;
    case RS_GOT:  rowSpr.fillSmoothCircle(10, cy, 5, PILL_EDGE); rowSpr.fillSmoothCircle(10, cy, 3, bg); break;
    default:      rowSpr.fillSmoothCircle(10, cy, 3, p.online ? LINK_ON : LINK_OFF); break;
  }
  const char* what;
  uint16_t whatCol;
  switch (p.state) {
    case RS_HOST: what = p.me ? "you paged" : "paged"; whatCol = WIN_GOLD; break;
    case RS_IN:   what = "in!";      whatCol = RING_GOOD; break;
    case RS_OUT:  what = "not now";  whatCol = RING_BAD; break;
    case RS_GOT:  what = "got it";   whatCol = PILL_EDGE; break;
    default:      what = p.online ? "online" : "away"; whatCol = PILL_DIM; break;
  }
  rowSpr.setFont(uiFont(F_LABEL));
  rowSpr.setTextDatum(middle_right);
  rowSpr.setTextColor(whatCol);
  rowSpr.drawString(what, ROSTER_W - 8, cy);
  const int nameMax = ROSTER_W - 8 - rowSpr.textWidth(what) - 8 - 22;
  rowSpr.setTextDatum(middle_left);
  rowSpr.setTextColor(p.online || p.state != RS_NONE ? PILL_TEXT : PILL_DIM);
  drawFitted(rowSpr, p.me ? "You" : p.name, 22, cy, nameMax, FONTS_LINE, 2);
}

static void drawRosterRows() {
  auto& lcd = LCD;
  const int off = (int)lroundf(rosterPx);
  lcd.startWrite();
  lcd.setClipRect(ROSTER_X, ROSTER_Y, ROSTER_W, ROSTER_H);
  int filledTo = ROSTER_Y;
  const char* msg = !pagerReady() ? "Pager not set up" : !netSt.pagerUp ? "connecting\xE2\x80\xA6"
                  : !roster.known ? "pager server too old" : nullptr;
  if (!msg) {
    for (int i = 0; i < roster.count; i++) {
      const int y = ROSTER_Y + i * ROSTER_ROW - off;
      if (y + ROSTER_ROW <= ROSTER_Y || y >= ROSTER_Y + ROSTER_H) continue;
      composeRosterRow(roster.people[i]);
      rowSpr.pushSprite(&lcd, ROSTER_X, y);
      lcd.waitDMA();  // the push runs in the background: let it finish before the next row reuses the buffer
      filledTo = y + ROSTER_ROW;
    }
  }
  if (filledTo < ROSTER_Y + ROSTER_H) lcd.fillRect(ROSTER_X, filledTo, ROSTER_W, ROSTER_Y + ROSTER_H - filledTo, CARD);
  if (msg) {
    lcd.setFont(uiFont(F_LABEL));
    lcd.setTextDatum(middle_center);
    lcd.setTextColor(PILL_DIM, CARD);
    lcd.drawString(msg, CX, ROSTER_Y + ROSTER_H / 2);
  }
  lcd.clearClipRect();
  // A thin scroll bar on the right when the list is longer than the panel.
  constexpr int BAR_X = PANEL_X + PANEL_W - 5, BAR_Y = ROSTER_Y + 6, BAR_H = ROSTER_H - 12;
  lcd.fillRect(BAR_X, BAR_Y, 2, BAR_H, CARD);
  const int total = roster.count * ROSTER_ROW;
  if (!msg && total > ROSTER_H) {
    const int th = max(10, BAR_H * ROSTER_H / total);
    const int ty = BAR_Y + (BAR_H - th) * off / max(1, rosterMaxScroll());
    lcd.fillRect(BAR_X, BAR_Y, 2, BAR_H, rgb(40, 58, 48));
    lcd.fillRect(BAR_X, ty, 2, th, PILL_LABEL);
  }
  lcd.endWrite();
}

static void showRosterPanel() {
  LCD.fillSmoothRoundRect(PANEL_X, PANEL_Y, PANEL_W, PANEL_H, PANEL_R, CARD);
  rosterShown = true;
  rosterRevShown = roster.rev;
  rosterTarget = min(rosterTarget, rosterMaxScroll());
  rosterPx = rosterTarget;
  drawRosterRows();
}
static void hideRosterPanel() {
  if (!rosterShown) return;
  rosterShown = false;
  drawSceneRect(PANEL_X, PANEL_Y, PANEL_W, PANEL_H);
  drawDogBox();
}
static void rosterScroll(long steps) {
  rosterTarget = constrain(rosterTarget + (int)steps * ROSTER_ROW, 0, rosterMaxScroll());
}
// Every loop on the Page screen: redraw when the roster changed, ease the scroll.
static void rosterStep(uint32_t now) {
  static uint32_t next = 0;
  if (!rosterShown || (int32_t)(now - next) < 0) return;
  next = now + ANIM_FRAME_MS;
  rosterTarget = min(rosterTarget, rosterMaxScroll());
  bool redraw = rosterDirty || roster.rev != rosterRevShown;
  if (fabsf(rosterPx - rosterTarget) > 0.5f) {
    rosterPx += (rosterTarget - rosterPx) * 0.35f;
    redraw = true;
  } else if (rosterPx != rosterTarget) {
    rosterPx = rosterTarget;
    redraw = true;
  }
  if (!redraw) return;
  rosterDirty = false;
  rosterRevShown = roster.rev;
  drawRosterRows();
}

// Boot: Winter wags while the ring sweeps round, then the menu screen takes over.
static void splash() {
  auto& lcd = LCD;
  ringBg = SKY;
  ringTrack = RING_TRACK;
  lcd.fillScreen(SKY);
  lcd.setTextDatum(middle_center);
  lcd.setFont(uiFont(F_HUGE));
  lcd.setTextColor(TFT_WHITE, SKY);
  lcd.drawString("Winter", CX, 146);
  lcd.setFont(uiFont(F_LABEL));
  lcd.setTextColor(PILL_DIM, SKY);
  lcd.drawString("v" FW_VERSION, CX, 176);
  ringDraw(0, RING_VALUE);
  const DogAnim& a = DOG_ANIMS[ANIM_WAG];
  const uint32_t t0 = millis();
  uint32_t nextFrame = 0;
  int shownPct = 0, f = 0;
  while (millis() - t0 < 1300) {
    const uint32_t now = millis();
    const int pct = (int)(easeOut((now - t0) / 800.0f) * 100);
    ringPaint(shownPct, pct, RING_VALUE);
    shownPct = pct;
    if ((int32_t)(now - nextFrame) >= 0) {
      drawDogSmall(CX - SPRITE_W / 2, 52, ANIM_WAG, f, SKY);
      f = (f + 1) % a.count;
      nextFrame = now + a.frameMs;
    }
    delay(ANIM_FRAME_MS);
  }
}

// ---- page screen -----------------------------------------------------------------------------
// The whole screen while a page is up: the wagging dog, who it's from in big type, what to do, and
// the ring running down the time left. It opens with a circle growing from the middle and the
// ring sweeping round. Drawn straight to the panel: the text once, the dog on its frame clock, the
// ring a slice at a time.
const uint16_t PAGE_BG = rgb(16, 22, 44);
constexpr int PAGE_DOG_Y = 30;
constexpr uint32_t PAGE_RING_IN_MS = 500;

static void updatePageScreen() {
  auto& lcd = LCD;
  const uint32_t now = millis();
  const uint16_t accent = pageAlert.play ? RING_GOOD : RING_LAUNCH;
  if (!pageAlert.drawn) {
    pageAlert.drawn = true;
    pageAlert.ringShown = 0;
    pageAlert.frame = 0;
    pageAlert.nextFrame = 0;
    for (int r = 20; r < 170; r += 25) {  // the circle opening out
      lcd.fillCircle(CX, CY, r, PAGE_BG);
      delay(10);
    }
    lcd.fillScreen(PAGE_BG);
    ringBg = PAGE_BG;
    ringTrack = RING_TRACK;
    ringDraw(0, accent);
    lcd.startWrite();
    lcd.setTextDatum(middle_center);
    lcd.setTextColor(TFT_WHITE, PAGE_BG);
    drawFitted(lcd, pageAlert.from, CX, 124, 176, FONTS_NAME, 3);
    lcd.setTextColor(accent, PAGE_BG);
    lcd.setFont(uiFont(F_LINE));
    lcd.drawString(pageAlert.play ? "wants to play!" : "is in!", CX, 154);
    lcd.setFont(uiFont(F_LABEL));
    if (pageAlert.play) {
      lcd.setTextColor(PILL_TEXT, PAGE_BG);
      lcd.drawString("press: I'm in", CX, 182);
      lcd.setTextColor(PILL_DIM, PAGE_BG);
      lcd.drawString("swipe: not now", CX, 200);
    } else {
      lcd.setTextColor(PILL_DIM, PAGE_BG);
      lcd.drawString("tap to close", CX, 190);
    }
    lcd.endWrite();
  }
  // The ring sweeps in, then empties from its end as the time runs out.
  const uint32_t total = pageAlert.until - pageAlert.since;
  const uint32_t left = pageAlert.until > now ? pageAlert.until - now : 0;
  int pct = (int)((uint64_t)left * 100 / max<uint32_t>(total, 1));
  const uint32_t age = now - pageAlert.since;
  if (age < PAGE_RING_IN_MS) pct = min(pct, (int)(easeOut(age / (float)PAGE_RING_IN_MS) * 100));
  if (pct != pageAlert.ringShown) {
    ringPaint(pageAlert.ringShown, pct, accent);
    pageAlert.ringShown = pct;
  }
  if ((int32_t)(now - pageAlert.nextFrame) >= 0) {
    const DogAnim& a = DOG_ANIMS[ANIM_WAG];
    drawDogSmall(CX - SPRITE_W / 2, PAGE_DOG_Y, ANIM_WAG, pageAlert.frame, PAGE_BG);
    pageAlert.frame = (pageAlert.frame + 1) % a.count;
    pageAlert.nextFrame = now + a.frameMs;
  }
}

// ---- win / loss celebrations -------------------------------------------------------------------
// Logging a game on the Score menu takes over the screen for a few seconds (any input ends it early):
//   * a win: "VICTORY!" in gold, Winter wagging, the ring sweeping round in gold and confetti
//     bursting out from behind the words, then drifting down; the LEDs party;
//   * a loss: "DEFEAT", Winter napping under a rain cloud, the ring showing the night so far; the
//     LEDs glow a dim red.
// Like the page screen it's drawn straight to the panel: the words once, the confetti as small rects
// that never touch the words or the dog, the dog (and the rain behind it) composed in strips.
const uint16_t WIN_BG  = rgb(22, 16, 50);
const uint16_t LOSS_BG = rgb(20, 22, 30);
const uint16_t CLOUD   = rgb(96, 102, 122);
const uint16_t RAIN    = rgb(110, 150, 215);
const uint16_t DEFEAT_RED = rgb(230, 100, 100);
constexpr uint32_t WIN_SHOW_MS = 3800, LOSS_SHOW_MS = 3200, CELEB_RING_MS = 700, CELEB_FX_MS = 30;
constexpr int WIN_DOG_Y = 26;
constexpr int RAIN_X = CX - SPRITE_W / 2, RAIN_Y = 48, RAIN_H = 68, LOSS_DOG_Y = 52;  // rain behind the dog

const char* const WIN_QUIPS[]  = {"gg ez", "Winter approves!", "play of the game", "team diff",
                                  "who's the carry?", "Winter called it", "too easy", "good dog energy"};
const char* const LOSS_QUIPS[] = {"next one's ours", "Winter still loves you", "shake it off",
                                  "blame the healers", "deep breath. queue?", "it happens", "we go again",
                                  "they got lucky"};

struct Confetti {
  int16_t x, y, vx, vy;         // 1/16 px, and 1/16 px per frame
  uint8_t col;
  bool    alive, drawn;
  int16_t dx, dy;               // where it was last drawn
  uint8_t dw, dh;
};
constexpr int CONFETTI_N = 30;
Confetti confetti[CONFETTI_N];
const uint16_t CONFETTI_COLS[] = {WIN_GOLD, RING_GOOD, PILL_EDGE, rgb(255, 110, 180), rgb(250, 250, 250), rgb(180, 130, 255)};
struct Drop { int16_t x, y; uint8_t v; };
constexpr int DROP_N = 9;
Drop drops[DROP_N];
struct KeepOut { int16_t x, y, w, h; };
KeepOut keepOut[4];
int keepN = 0;
uint16_t celebFrames = 0;

static int rnd(int lo, int hi) { return lo + (int)(esp_random() % (uint32_t)(hi - lo + 1)); }

// The confetti stays off the words, the dog and the ring.
static bool keptOut(int x, int y, int w, int h) {
  for (int i = 0; i < keepN; i++) {
    const KeepOut& r = keepOut[i];
    if (x < r.x + r.w && x + w > r.x && y < r.y + r.h && y + h > r.y) return true;
  }
  const int dx = x + w / 2 - CX, dy = y + h / 2 - CY;
  return dx * dx + dy * dy > 100 * 100;
}
static void keepRect(int x, int y, int w, int h) {
  if (keepN < 4) keepOut[keepN++] = {(int16_t)x, (int16_t)y, (int16_t)w, (int16_t)h};
}
// Centred text, kept clear of the confetti.
static void celebText(const char* t, int cy, int font, uint16_t col, uint16_t bg) {
  auto& lcd = LCD;
  lcd.setFont(uiFont(font));
  lcd.setTextColor(col, bg);
  lcd.drawString(t, CX, cy);
  const int w = lcd.textWidth(t) + 8, h = lcd.fontHeight() + 6;
  keepRect(CX - w / 2, cy - h / 2, w, h);
}

static void confettiSpawnTop(int i) {
  Confetti& p = confetti[i];
  const int x = rnd(CX - 70, CX + 70);
  const int top = CY - (int)sqrtf(100.0f * 100.0f - (float)(x - CX) * (x - CX)) + 3;
  p.x = x * 16; p.y = top * 16;
  p.vx = rnd(-10, 10); p.vy = rnd(10, 26);
}

static void startCelebration(bool win) {
  celeb.on = true;
  celeb.win = win;
  celeb.since = millis();
  celeb.until = celeb.since + (win ? WIN_SHOW_MS : LOSS_SHOW_MS);
  celeb.drawn = false;
  celeb.note = 0;
  celeb.quip = win ? WIN_QUIPS[rnd(0, sizeof(WIN_QUIPS) / sizeof(WIN_QUIPS[0]) - 1)]
                   : LOSS_QUIPS[rnd(0, sizeof(LOSS_QUIPS) / sizeof(LOSS_QUIPS[0]) - 1)];
  popup.until = 0;
}
static void endCelebration() {
  if (!celeb.on) return;
  celeb.on = false;
  shown.valid = false;  // repaint the whole menu screen
  dirty = true;
}

// Winter asleep with the rain falling behind, composed a strip at a time.
static void drawRainBox(int f) {
  const uint8_t* art = DOG_ANIMS[ANIM_SLEEP].frames + f * SPRITE_W * SPRITE_H;
  const uint16_t bg = swap16(LOSS_BG), rain = swap16(RAIN);
  constexpr int ROWS = (int)(sizeof(strip) / sizeof(strip[0])) / SPRITE_W;
  auto& lcd = LCD;
  lcd.startWrite();
  for (int y0 = 0; y0 < RAIN_H; y0 += ROWS) {
    const int rows = min(ROWS, RAIN_H - y0);
    for (int r = 0; r < rows; r++) {
      const int sy = RAIN_Y + y0 + r;
      uint16_t* row = strip + r * SPRITE_W;
      for (int i = 0; i < SPRITE_W; i++) row[i] = bg;
      for (const Drop& d : drops)
        if (sy >= d.y && sy < d.y + 6 && d.x >= RAIN_X && d.x < RAIN_X + SPRITE_W) row[d.x - RAIN_X] = rain;
      const int dy = sy - LOSS_DOG_Y;
      if (dy >= 0 && dy < SPRITE_H) {
        const uint8_t* px = art + dy * SPRITE_W;
        for (int x = 0; x < SPRITE_W; x++) if (px[x]) row[x] = dogPal[px[x]];
      }
    }
    lcd.pushImage(RAIN_X, RAIN_Y + y0, SPRITE_W, rows, (const lgfx::swap565_t*)strip);
  }
  lcd.endWrite();
}

static void updateCelebration() {
  auto& lcd = LCD;
  const uint32_t now = millis();
  const bool win = celeb.win;
  const uint16_t bg = win ? WIN_BG : LOSS_BG;
  const int games = score.wins + score.losses;
  const int share = games ? score.wins * 100 / games : 0;
  if (!celeb.drawn) {
    celeb.drawn = true;
    celeb.ringShown = 0;
    celeb.frame = 0;
    celeb.nextFrame = celeb.nextFx = 0;
    celebFrames = 0;
    keepN = 0;
    for (int r = 20; r < 170; r += 25) {  // the circle opening out, as for a page
      lcd.fillCircle(CX, CY, r, bg);
      delay(10);
    }
    lcd.fillScreen(bg);
    ringBg = bg;
    ringTrack = win ? RING_TRACK : RING_LOSSES;
    ringDraw(0, win ? WIN_GOLD : RING_GOOD);
    char line[24];
    snprintf(line, sizeof(line), "%u \xE2\x80\x93 %u", score.wins, score.losses);
    lcd.startWrite();
    lcd.setTextDatum(middle_center);
    if (win) {
      keepRect(CX - SPRITE_W / 2, WIN_DOG_Y, SPRITE_W, SPRITE_H);
      celebText("VICTORY!", 114, F_HUGE, WIN_GOLD, bg);
      celebText(line, 146, F_VALUE, TFT_WHITE, bg);
      celebText(celeb.quip, 172, F_LABEL, PILL_TEXT, bg);
    } else {
      lcd.fillSmoothCircle(CX - 16, 36, 11, CLOUD);
      lcd.fillSmoothCircle(CX + 3, 30, 14, CLOUD);
      lcd.fillSmoothCircle(CX + 20, 37, 10, CLOUD);
      lcd.fillSmoothRoundRect(CX - 28, 36, 56, 11, 5, CLOUD);
      celebText("DEFEAT", 140, F_HUGE, DEFEAT_RED, bg);
      celebText(line, 168, F_VALUE, PILL_TEXT, bg);
      celebText(celeb.quip, 192, F_LABEL, PILL_DIM, bg);
    }
    lcd.endWrite();
    for (Confetti& p : confetti) {  // a burst from behind the words
      p.x = CX * 16; p.y = 118 * 16;
      p.vx = rnd(-46, 46); p.vy = rnd(-78, -30);
      p.col = rnd(0, sizeof(CONFETTI_COLS) / sizeof(CONFETTI_COLS[0]) - 1);
      p.alive = win; p.drawn = false;
    }
    for (Drop& d : drops) { d.x = rnd(RAIN_X + 6, RAIN_X + SPRITE_W - 7); d.y = RAIN_Y - rnd(0, RAIN_H); d.v = rnd(3, 5); }
  }

  // The Dial's little tune: up for a win, down for a loss.
  static const uint16_t WIN_NOTES[] = {1047, 1319, 1568, 2093}, LOSS_NOTES[] = {784, 659, 523};
  const uint16_t* notes = win ? WIN_NOTES : LOSS_NOTES;
  const uint8_t nNotes = win ? 4 : 3;
  const uint32_t step = win ? 120 : 260;
  if (celeb.note < nNotes && now - celeb.since >= celeb.note * step) {
    hw::tone(notes[celeb.note], win ? (celeb.note == nNotes - 1 ? 260 : 100) : 220);
    celeb.note++;
  }

  // The ring sweeps in: all gold for a win, the night's share of wins for a loss.
  const int target = win ? 100 : share;
  const int pct = (int)(easeOut((now - celeb.since) / (float)CELEB_RING_MS) * target);
  if (pct != celeb.ringShown) {
    ringPaint(celeb.ringShown, pct, win ? WIN_GOLD : RING_GOOD);
    celeb.ringShown = pct;
  }

  // Winter.
  if ((int32_t)(now - celeb.nextFrame) >= 0) {
    const DogAnim& a = DOG_ANIMS[win ? ANIM_WAG : ANIM_SLEEP];
    celeb.frame = (celeb.frame + 1) % a.count;
    celeb.nextFrame = now + a.frameMs;
    if (win) drawDogSmall(CX - SPRITE_W / 2, WIN_DOG_Y, ANIM_WAG, celeb.frame, bg);
  }

  if ((int32_t)(now - celeb.nextFx) < 0) return;
  celeb.nextFx = now + CELEB_FX_MS;
  celebFrames++;
  if (!win) {  // the rain
    for (Drop& d : drops) {
      d.y += d.v;
      if (d.y >= RAIN_Y + RAIN_H) { d.x = rnd(RAIN_X + 6, RAIN_X + SPRITE_W - 7); d.y = RAIN_Y - rnd(0, 12); d.v = rnd(3, 5); }
    }
    drawRainBox(celeb.frame);
    return;
  }
  // The confetti: rubbed out where it was, moved, drawn where it's allowed. Pieces that fall out
  // of the circle come back in at the top until near the end.
  const bool respawn = celeb.until - now > 900;
  lcd.startWrite();
  for (Confetti& p : confetti)
    if (p.drawn) { lcd.fillRect(p.dx, p.dy, p.dw, p.dh, bg); p.drawn = false; }
  for (int i = 0; i < CONFETTI_N; i++) {
    Confetti& p = confetti[i];
    if (!p.alive) continue;
    p.vy = min<int16_t>(p.vy + 3, 34);
    p.vx += (int16_t)rnd(-2, 2);
    p.x += p.vx;
    p.y += p.vy;
    const int x = p.x / 16, y = p.y / 16;
    const int ddx = x - CX, ddy = y - CY;
    if (ddy > 0 && ddx * ddx + ddy * ddy > 104 * 104) {  // fell out of the bottom
      if (respawn) confettiSpawnTop(i); else p.alive = false;
      continue;
    }
    const bool flip = ((celebFrames >> 2) + i) & 1;  // flutters
    const int w = flip ? 4 : 3, h = flip ? 3 : 4;
    if (keptOut(x, y, w, h)) continue;
    lcd.fillRect(x, y, w, h, CONFETTI_COLS[p.col]);
    p.drawn = true; p.dx = x; p.dy = y; p.dw = w; p.dh = h;
  }
  lcd.endWrite();
}

// Turning the knob, swiping, tapping or a long press over a "wanna play?" page answers "not now"
// (the sender's roster shows it); over an "I'm in" it just closes it.
static void dismissPage() {
  if (pageAlert.on && pageAlert.play) {
    netSendPage("no");
    sendLog("info", "pager: answered not now");
    showPopup("Not now", "they'll know", PILL_DIM, 2000);
  }
  pendingPage[0] = 0;
  closePage();
}

// ---- score -----------------------------------------------------------------------------------
static void saveScore() { prefs.putBytes("score", &score, sizeof(ScoreTally)); }
static void scoreLog(const char* what) {
  char msg[48];
  snprintf(msg, sizeof(msg), "score: %s (%u-%u)", what, score.wins, score.losses);
  sendLog("info", msg);
}
static void logGame(bool win) {
  uint16_t& n = win ? score.wins : score.losses;
  if (n < 9999) n++;
  score.hist = (score.hist << 1) | (win ? 1u : 0u);
  if (score.histLen < 32) score.histLen++;
  saveScore();
  scoreLog(win ? "win" : "loss");
  startCelebration(win);
}
static void undoGame() {
  if (!score.histLen) { showPopup("Undo", "nothing yet", PILL_DIM, 1800); return; }
  const bool win = score.hist & 1;
  uint16_t& n = win ? score.wins : score.losses;
  if (n) n--;
  score.hist >>= 1;
  score.histLen--;
  saveScore();
  scoreLog(win ? "undid a win" : "undid a loss");
  showPopup("Undone", win ? "was a win" : "was a loss", PILL_EDGE, 2000);
}
static void resetScore() {
  score = ScoreTally();
  saveScore();
  scoreLog("reset");
  showPopup("Cleared", "fresh start!", RING_WARN, 2000);
}
// A press on the Score menu does what the knob picked.
static void scorePress() {
  scoreSelMs = millis();
  const int sel = scoreSel;
  if (sel != -2) resetArmed = false;
  if (sel == 1 || sel == -1) { scoreSel = 0; logGame(sel > 0); }
  else if (sel == 2) { scoreSel = 0; undoGame(); }
  else if (sel == -2) {
    if (resetArmed) { resetArmed = false; scoreSel = 0; resetScore(); }
    else resetArmed = true;
  } else showPopup("Turn first", "then press", PILL_EDGE, 2000);
  dirty = true;
}

// ---- overlay -------------------------------------------------------------------------------
// `shown` (declared with the other state, above) is what the overlay currently displays;
// updateOverlay compares against it and redraws only the parts whose value changed. Every element
// is drawn opaquely over its own area.
// Card helpers: one centred status line, or a value over a label. Long values (shortcut and track
// names) drop to a smaller font and are cut to what fits the card.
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
    pillStatus(s, netCfg.ssid[0] ? "getting time\xE2\x80\xA6" : (s.alive ? "connected" : "no PC app"));
    return;
  }
  char big[8], small[24];
  if (netCfg.fahrenheit) snprintf(big, sizeof(big), "%d:%02d", t.tm_hour % 12 ? t.tm_hour % 12 : 12, t.tm_min);
  else                   snprintf(big, sizeof(big), "%02d:%02d", t.tm_hour, t.tm_min);
  if (label) strlcpy(small, label, sizeof(small));
  else if (netSt.haveWeather && netCfg.weatherOn)
    snprintf(small, sizeof(small), "%d\xC2\xB0" "%c %s", netSt.tempNow, netCfg.fahrenheit ? 'F' : 'C', weatherText(netSt.weatherCode));
  else strftime(small, sizeof(small), "%a %b %d", &t);
  pillValue(s, big, small);
}

static const char* poseLabel(DogAnimId a) {
  switch (a) {
    case ANIM_RUN:   return "running";
    case ANIM_WALK:  return "walking";
    case ANIM_WAG:   return "wagging";
    case ANIM_SLEEP: return "napping";
    default:         return "sitting";
  }
}

// The roster, counted (not counting this Dial): answered in / out, reached by the page, online.
static RosterCount rosterCount() {
  RosterCount k;
  for (int i = 0; i < roster.count; i++) {
    const RosterPerson& p = roster.people[i];
    if (p.me) { k.hostMe = p.state == RS_HOST; continue; }
    if (p.state == RS_IN) k.in++;
    if (p.state == RS_OUT) k.out++;
    if (p.state == RS_IN || p.state == RS_OUT || p.state == RS_GOT) k.got++;
    if (p.online) k.online++;
  }
  return k;
}

// The Score card's second line: a streak, the share won, or how to start.
static int scoreStreak(bool& won) {
  won = score.hist & 1;
  int n = 0;
  while (n < score.histLen && (((score.hist >> n) & 1) != 0) == won) n++;
  return n;
}
static void scoreLine(char* out, size_t n) {
  const int games = score.wins + score.losses;
  bool won;
  const int streak = scoreStreak(won);
  if (!games) strlcpy(out, "turn: win/loss", n);
  else if (streak >= 3) snprintf(out, n, won ? "%d-win streak!" : "%d-loss streak", streak);
  else snprintf(out, n, "won %d%%", score.wins * 100 / games);
}

static OverlayState currentOverlay() {
  const uint32_t now = millis();
  OverlayState s;
  s.valid = true;
  s.alive = pcAlive();
  s.menu = menu;
  s.menuMask = menuMask;
  s.micOff = s.alive && stMicMuted && stMicVolume >= 0;
  s.fillCol = CARD;
  s.pillKind = PK_VALUE;
  const char* waiting = s.alive ? "connected" : "no PC app";
  char buf[24];

  // Ring: the menu's gauge.
  s.ringVal = -1;
  s.ringCol = RING_VALUE;
  s.ringTrack = RING_TRACK;
  switch (menu) {
    case MENU_CLOCK: {
      struct tm t;
      if (localTime(t)) { s.ringVal = t.tm_min * 100 / 60; }
      s.ringCol = RING_CLOCK;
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
    case MENU_FRIENDS:  // of those the latest page reached, the share that's in
      if (pagerReady() && roster.known && roster.page) {
        const RosterCount k = rosterCount();
        s.ringVal = k.got ? k.in * 100 / k.got : 0;
        s.ringCol = RING_GOOD;
      }
      break;
    case MENU_SCORE:  // the share of games won, green, over the losses in red
      if (score.wins + score.losses) {
        s.ringVal = score.wins * 100 / (score.wins + score.losses);
        s.ringCol = RING_GOOD;
        s.ringTrack = RING_LOSSES;
      }
      break;
    default:  // Media, Page and Winter have no gauge
      break;
  }

  // Card, most urgent first: an update in progress, the menu's name right after a swipe, a popup,
  // a missed page, then the menu's own value.
  int updating = fwActive ? (int)(fwNext * 100 / max<uint32_t>(fwSize, 1)) : netSt.otaProgress;
  if (updating >= 0) {
    snprintf(buf, sizeof(buf), "%d%%", updating);
    pillValue(s, buf, "updating", PILL_ALERT);
    s.fillCol = CARD_ALERT;
    s.pillKind = PK_UPDATE;
    return s;
  }
  if (now < menuShowUntil) {
    static const char* const HINTS[MENU_COUNT] = {"& weather", "turn: volume", "press: mute", "turn: track",
                                                  "press: open", "press: page", "turn: pose", "turn: win/loss"};
    pillValue(s, MENU_TITLES[menu], HINTS[menu], PILL_EDGE);
    s.pillKind = PK_TITLE;
    return s;
  }
  if (popupShowing()) {
    pillValue(s, popup.big, popup.small, popup.col);
    s.pillKind = PK_POPUP;
    return s;
  }
  if (missed.count) {  // until the Dial is next touched
    char who[24], when[24];
    if (missed.count > 1) snprintf(who, sizeof(who), "%.9s +%d", missed.from, missed.count - 1);
    else strlcpy(who, missed.from, sizeof(who));
    snprintf(when, sizeof(when), "paged %s", missed.when);
    pillValue(s, who, when, PILL_ALERT);
    s.fillCol = CARD_ALERT;
    s.pillKind = PK_MISSED;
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
        s.pillKind = PK_VALUE_ALT;
      } else if (haveStats) {
        char small[24];
        snprintf(buf, sizeof(buf), "CPU %d%%", (int)constrain(stCpuLoad, 0.0f, 100.0f));
        snprintf(small, sizeof(small), "RAM %d%%", (int)stRamLoad);
        pillValue(s, buf, small);
      } else pillClock(s);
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
      if (!s.alive) pillClock(s);
      else if (!mediaTitle[0]) pillStatus(s, "nothing playing");
      else pillValue(s, mediaTitle, mediaPlaying ? "playing" : "paused", mediaPlaying ? TFT_WHITE : PILL_DIM);
      break;
    case MENU_LAUNCH:
      if (shortcutCount == 0) pillStatus(s, s.alive ? "no shortcuts" : waiting);
      else {
        char small[24];
        if (now < launchFlashUntil) { snprintf(small, sizeof(small), "opening\xE2\x80\xA6"); s.pillKind = PK_VALUE_FLASH; }
        else snprintf(small, sizeof(small), "%d of %d", shortcutSel + 1, shortcutCount);
        pillValue(s, shortcuts[shortcutSel], small, now < launchFlashUntil ? RING_LAUNCH : TFT_WHITE);
      }
      break;
    case MENU_FRIENDS:
      if (!pagerReady()) pillStatus(s, "set up in app");
      else if (!netSt.pagerUp || !roster.known) pillValue(s, "Page", netSt.pagerUp ? "press: wanna play?" : "connecting\xE2\x80\xA6");
      else {
        RosterCount k = rosterCount();
        char big[24], small[24];
        if (roster.page) {
          if (k.out) snprintf(big, sizeof(big), "%d in \xC2\xB7 %d out", k.in, k.out);
          else if (k.in) snprintf(big, sizeof(big), "%d in", k.in);
          else strlcpy(big, k.hostMe ? "Paged" : "Page", sizeof(big));
          const int age = roster.age + (int)((millis() - roster.at) / 1000);
          if (age < 60) snprintf(small, sizeof(small), "%d got it \xC2\xB7 just now", k.got);
          else snprintf(small, sizeof(small), "%d got it \xC2\xB7 %dm ago", k.got, age / 60);
        } else {
          strlcpy(big, "Page", sizeof(big));
          if (k.online) snprintf(small, sizeof(small), "%d online", k.online);
          else strlcpy(small, "nobody else on", sizeof(small));
        }
        pillValue(s, big, small);
      }
      break;
    case MENU_DOG:
      pillValue(s, "Winter", poseLabel(curAnim));
      break;
    case MENU_SCORE:
      if (scoreSel == 0) {
        char big[24], small[24];
        snprintf(big, sizeof(big), "%u \xE2\x80\x93 %u", score.wins, score.losses);  // en dash
        scoreLine(small, sizeof(small));
        pillValue(s, big, small);
        break;
      }
      s.pillKind = PK_SCORE_PICK;
      if (scoreSel == 1)       pillValue(s, "Win?", "press to log", RING_GOOD);
      else if (scoreSel == -1) pillValue(s, "Loss?", "press to log", RING_BAD);
      else if (scoreSel == 2)  pillValue(s, "Undo", !score.histLen ? "nothing yet" : (score.hist & 1) ? "last: win" : "last: loss", PILL_EDGE);
      else                     pillValue(s, resetArmed ? "Sure?" : "Reset?", resetArmed ? "press again" : "press to clear", RING_WARN);
      break;
  }
  return s;
}

static void drawDot(const OverlayState& s) {
  auto& lcd = LCD;
  lcd.startWrite();
  lcd.fillCircle(CX, LINK_Y, 4, SKY);
  lcd.fillCircle(CX, LINK_Y, 3, s.alive ? LINK_ON : LINK_OFF);
  lcd.endWrite();
}

static int dotCount(uint8_t mask) {
  int n = 0;
  for (int i = 0; i < MENU_COUNT; i++) if (mask & (1 << i)) n++;
  return n;
}
static int dotIndex(uint8_t mask, uint8_t m) {  // m's place among the menus that are on, in swipe order
  int k = 0;
  for (int i = 0; i < orderPos(m); i++) if (mask & (1 << MENU_ORDER[i])) k++;
  return k;
}

// One small dot per menu under the link dot; the lit one is a short bar that glides (and stretches
// while it moves) to the current menu.
static void drawMenuDots() {
  const int n = dotCount(shown.menuMask);
  dotsSpr.fillSprite(SKY);
  if (n > 1) {  // a single menu needs no dots
    const int x0 = DOTS_W / 2 - (n - 1) * DOT_GAP / 2;
    for (int k = 0; k < n; k++) dotsSpr.fillSmoothCircle(x0 + k * DOT_GAP, DOTS_H / 2, 2, DOT_IDLE);
    const float lag = fabsf(dotsAnim.target - dotsAnim.pos);
    const int len = 11 + (int)min(lag * DOT_GAP, 14.0f);
    const int cx = x0 + (int)lroundf(dotsAnim.pos * DOT_GAP);
    dotsSpr.fillSmoothRoundRect(cx - len / 2, 1, len, DOTS_H - 2, (DOTS_H - 2) / 2, PILL_EDGE);
  }
  dotsSpr.pushSprite(&LCD, CX - DOTS_W / 2, MENU_DOTS_Y - DOTS_H / 2);
}

static void dotsStep(uint32_t now) {
  DotsAnim& d = dotsAnim;
  const int target = dotIndex(shown.menuMask, shown.menu);
  if (target != d.target) { d.target = target; d.dirty = true; }
  if (d.pos < 0) d.pos = target;
  if (!d.dirty && d.pos == d.target) return;
  if ((int32_t)(now - d.next) < 0) return;
  d.next = now + ANIM_FRAME_MS;
  const float diff = d.target - d.pos;
  d.pos = fabsf(diff) < 0.04f ? d.target : d.pos + diff * 0.3f;
  d.dirty = false;
  drawMenuDots();
}

static void drawMicLabel(const OverlayState& s) {
  auto& lcd = LCD;
  lcd.fillRect(CX - 36, MIC_LABEL_Y - 8, 72, 15, SKY);
  if (!s.micOff) return;
  lcd.setFont(uiFont(F_LABEL));
  lcd.setTextDatum(middle_center);
  lcd.setTextColor(RING_BAD, SKY);
  lcd.drawString("MIC OFF", CX, MIC_LABEL_Y);
}

// One card's text, offset by (ox, oy) while it slides.
static void pillText(const OverlayState& s, int ox, int oy) {
  pillSpr.setTextDatum(middle_center);
  const int cx = PILL_W / 2 + ox, inner = PILL_W - 18;
  if (s.pillLines == 1) {
    pillSpr.setTextColor(PILL_TEXT);
    drawFitted(pillSpr, s.small, cx, PILL_H / 2 + oy, inner, FONTS_LINE, 2);
  } else {
    pillSpr.setTextColor(s.bigCol);
    drawFitted(pillSpr, s.big, cx, 15 + oy, inner, FONTS_BIG, 4);
    pillSpr.setTextColor(PILL_LABEL);
    drawFitted(pillSpr, s.small, cx, 31 + oy, inner, FONTS_SMALL, 1);
  }
}

// The card: a capsule with smooth edges; while a slide runs, the old text goes out as the new
// text comes in.
static void drawPill(const OverlayState& s) {
  pillSpr.fillSprite(GROUND);
  pillSpr.fillSmoothRoundRect(0, 0, PILL_W, PILL_H, PILL_H / 2, s.fillCol);
  if (!pillAnim.on) {
    pillText(s, 0, 0);
  } else {
    const float t = easeOut((millis() - pillAnim.start) / (float)PILL_SLIDE_MS);
    pillSpr.setClipRect(10, 3, PILL_W - 20, PILL_H - 6);
    pillText(pillAnim.from, -(int)lroundf(pillAnim.dx * t * PILL_W), -(int)lroundf(pillAnim.dy * t * PILL_H));
    pillText(s, (int)lroundf(pillAnim.dx * (1 - t) * PILL_W), (int)lroundf(pillAnim.dy * (1 - t) * PILL_H));
    pillSpr.clearClipRect();
    if (t >= 1.0f) pillAnim.on = false;
  }
  pillSpr.pushSprite(&LCD, PILL_X, PILL_Y);
}

static void pillStep(uint32_t now) {
  static uint32_t next = 0;
  if (!pillAnim.on || (int32_t)(now - next) < 0) return;
  next = now + ANIM_FRAME_MS;
  drawPill(shown);
}

static void startSlide(const OverlayState& from, int dx, int dy) {
  pillAnim.on = true;
  pillAnim.dx = dx;
  pillAnim.dy = dy;
  pillAnim.start = millis();
  pillAnim.from = from;
}

// Bring the overlay up to date, redrawing only what changed. The first call (or a forced one)
// draws the whole screen once. The animations then run on their own (see animateOverlay).
void updateOverlay(bool full) {
  OverlayState s = currentOverlay();
  ringAnim.target = constrain(s.ringVal, 0, 100);
  ringAnim.targetCol = s.ringCol;
  ringAnim.targetTrack = s.ringTrack;
  ringAnim.targetMenu = s.menu;
  if (full || !shown.valid) {
    pillAnim.on = false;
    shown = s;
    drawScene();
    drawDogBox();
    rosterShown = false;
    if (s.menu == MENU_FRIENDS) showRosterPanel();  // in place of Winter
    drawDot(s);
    dotsAnim.target = dotIndex(s.menuMask, s.menu);
    dotsAnim.pos = dotsAnim.target;
    drawMenuDots();
    drawMicLabel(s);
    ringBg = -1;
    if (!ringAnim.drawn) {  // first time: the ring sweeps in from empty
      ringAnim.val = 0;
      ringAnim.col = s.ringCol;
      ringAnim.track = s.ringTrack;
      ringAnim.menu = s.menu;
      ringAnim.drawn = true;
    }
    ringTrack = ringAnim.track;
    ringDraw(ringAnim.val, ringAnim.col);
    drawPill(s);
    return;
  }
  if (s.alive != shown.alive) drawDot(s);
  if (s.micOff != shown.micOff) drawMicLabel(s);
  if (s.menuMask != shown.menuMask) dotsAnim.dirty = true;
  const bool cardChanged = s.fillCol != shown.fillCol || s.pillLines != shown.pillLines ||
                           s.bigCol != shown.bigCol || s.pillKind != shown.pillKind ||
                           strcmp(s.big, shown.big) != 0 || strcmp(s.small, shown.small) != 0;
  if (s.menu != shown.menu) {
    if (s.menu == MENU_FRIENDS) showRosterPanel();
    else hideRosterPanel();
  }
  if (s.menu != shown.menu) startSlide(shown, swipeAnim.dir, 0);       // to the next menu's card
  else if (s.pillKind != shown.pillKind) startSlide(shown, 0, 1);      // new content rises in
  shown = s;
  if (cardChanged && !pillAnim.on) drawPill(s);
}

// Every loop: let whatever is moving take its next step.
static void animateOverlay(uint32_t now) {
  ringStep(now);
  dotsStep(now);
  pillStep(now);
  rosterStep(now);
  twinkle(now);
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

  hw::begin();  // which board this is, then its screen, knob, button, touch (+ the speaker on the Dial)
  LCD.setBrightness(160);

  // The card and dots buffers first, while the heap is still in one piece.
  pillSpr.setColorDepth(16);
  pillSpr.createSprite(PILL_W, PILL_H);
  dotsSpr.setColorDepth(16);
  dotsSpr.createSprite(DOTS_W, DOTS_H);
  rowSpr.setColorDepth(16);
  rowSpr.createSprite(ROSTER_W, ROSTER_ROW);
  for (size_t i = 0; i < sizeof(DOG_PALETTE) / sizeof(DOG_PALETTE[0]) && i < 256; i++)
    dogPal[i] = swap16(DOG_PALETTE[i]);
  fontsBegin();
  splash();

  snprintf(deviceId, sizeof(deviceId), "%s-%012llx", hw::boardId(), ESP.getEfuseMac());
  loadPrefs();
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
  if (steps != 0 && pageAlert.on) {  // turning the knob over a page: "not now"
    lastEnc += steps * 4;
    steps = 0;
    dismissPage();
  }
  if (steps != 0 && celeb.on) {  // or a win / loss being shown
    lastEnc += steps * 4;
    steps = 0;
    endCelebration();
  }
  if (steps != 0) {
    lastEnc += steps * 4;
    clearMissed();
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
      case MENU_FRIENDS:  // scrolls the roster; stays on the Dial
        rosterScroll(steps);
        break;
      case MENU_SCORE:  // picks what the press will do; stays on the Dial
        scoreSel = (int8_t)constrain(scoreSel + steps, -2, 2);
        scoreSelMs = millis();
        resetArmed = false;
        popup.until = 0;  // show the pick, not "Undone" or "Turn first"
        react(ANIM_WAG, 1200);
        break;
      default:
        react(ANIM_WAG, 1200);
        break;
    }
    if (menu != MENU_SCORE && menu != MENU_FRIENDS) sendRotary((int)steps, enc / 4);
    hw::tone(6000, 6);
    // No click or buzzer on the CrowPanel: each detent steps a light along its LEDs instead, in
    // the colour of the menu's ring (Winter's, Media's and Page's, which have none, in the accent).
    {
      uint16_t c = (menu == MENU_DOG || menu == MENU_MEDIA || menu == MENU_FRIENDS) ? PILL_EDGE : ringAnim.targetCol;
      if (menu == MENU_SCORE)  // the colour of what the press will do
        c = scoreSel == 1 ? RING_GOOD : scoreSel == -1 ? RING_BAD : scoreSel == 2 ? PILL_EDGE : scoreSel == -2 ? RING_WARN : PILL_TEXT;
      const uint32_t rgb = ((uint32_t)((c >> 11) << 3) << 16) | ((uint32_t)(((c >> 5) & 63) << 2) << 8) | ((c & 31) << 3);
      for (long i = 0; i < labs(steps) && i < 5; i++) hw::ledsTick(steps > 0 ? 1 : -1, rgb, 255);
    }
    if (menu == MENU_VOLUME) volShowUntil = millis() + VOL_POPUP_MS;  // show the level now; the PC's update follows
    menuShowUntil = 0;  // turning means you've found the menu: show its value
    dirty = true;
  }

  // Button -> short / long. Long press opens the companion's settings from any menu. A short
  // press answers a friend's page if one is up; otherwise it goes to the PC and the current menu.
  if (hw::btnPressed()) btnDownMs = millis();
  if (hw::btnReleased()) {
    clearMissed();
    bool isLong = (millis() - btnDownMs) >= 600;
    hw::tone(3200, 20);
    if (pageAlert.on) {  // press answers a "wanna play?" page "I'm in"; a long press, "not now"
      if (pageAlert.play && !isLong) {
        netSendPage("ok");
        sendLog("info", "pager: answered I'm in");
        showPopup("Sent", "you're in!", RING_GOOD, 2500);
        react(ANIM_WAG, 2500);
        pendingPage[0] = 0;
        closePage();
      } else dismissPage();
    } else if (celeb.on) {
      endCelebration();
    } else {
      if (isLong || menu != MENU_SCORE) sendButton(isLong ? "long" : "short");  // Score's presses stay here
      react(ANIM_WAG, 1600);
      if (!isLong) {
        if (menu == MENU_LAUNCH && shortcutCount > 0) { launchFlashUntil = millis() + 1000; menuShowUntil = 0; dirty = true; }
        if (menu == MENU_FRIENDS) {
          if (pagerReady()) {
            netSendPage("play");
            lastPagedMs = millis();
            rosterTarget = 0;  // back to the top, where the answers will come in
            sendLog("info", "pager: sent wanna play");
            showPopup("Paged!", "wanna play?", RING_GOOD, 2500);
          } else showPopup("Pager", "set up in app", PILL_DIM, 2500);
        }
        if (menu == MENU_SCORE) scorePress();
      }
    }
  }

  // Touch -> tap (the dog wags; the tap goes to the PC) or a left/right swipe (next / previous menu).
  auto tp = hw::touch();
  if (tp.wasPressed()) { tStartX = tp.x; tStartY = tp.y; }
  if (tp.wasReleased() && pageAlert.on) {  // a tap or swipe over a page: "not now"
    dismissPage();
  } else if (tp.wasReleased() && celeb.on) {
    endCelebration();
  } else if (tp.wasReleased()) {
    clearMissed();
    int dx = tp.x - tStartX, dy = tp.y - tStartY;
    if (abs(dx) > 40 || abs(dy) > 40) {
      if (abs(dx) > abs(dy)) {
        menu = nextMenu(menu, dx < 0 ? 1 : -1);
        swipeAnim.on = true;  // Winter hops; the card, ring and dots follow in updateOverlay
        swipeAnim.dir = dx < 0 ? 1 : -1;
        swipeAnim.start = swipeAnim.next = millis();
        menuShowUntil = millis() + MENU_POPUP_MS;
        launchFlashUntil = 0;
        popup.until = 0;
        scoreSel = 0;
        resetArmed = false;
        hw::tone(4500, 12);
        char msg[24]; snprintf(msg, sizeof(msg), "menu: %s", MENU_NAMES[menu]);
        sendLog("info", msg);
        lastInputMs = millis();
        dirty = true;
      }
    } else {
      sendTouchTap(tp.x, tp.y);
      react(ANIM_WAG, 2000);
    }
  }

  // Pages from friends (over Wi-Fi): full screen, whatever menu is up.
  Page page;
  if (netPopPage(page)) {
    char msg[80];
    const bool stale = page.age > PAGE_MAX_AGE_S, quiet = quietNow();
    snprintf(msg, sizeof(msg), "pager: %s from %s, %d s old%s", page.kind, page.from, page.age,
             stale ? " (too old, ignored)" : quiet ? " (quiet hours)" : "");
    sendLog("info", msg);
    const bool play = strcmp(page.kind, "play") == 0, no = strcmp(page.kind, "no") == 0;
    if (no) {
      // "Not now" only pops up for whoever sent the page; everyone's roster shows it.
      if (!stale && lastPagedMs && millis() - lastPagedMs < 15UL * 60 * 1000) showPopup(page.from, "not now", RING_BAD, 2500);
    } else if (!stale && !play && pageAlert.on && pageAlert.play) {
      // Someone answered while an invite is still up here: leave the invite on screen.
    } else if (!stale) {
      if (play) {
        if (pendingPage[0]) pageMissed();  // a second page replaces the first on screen
        strlcpy(pendingPage, page.from, sizeof(pendingPage));
      }
      showPage(page.from, play);
      notifyTone(play ? 1800 : 2600, 250);
      sendPagerEvent(play ? "play" : "ok", page.from);  // the PC chimes too
      lastInputMs = millis();
    }
  }
  // The roster, from the network side, ten times a second.
  static uint32_t nextRoster = 0;
  if ((int32_t)(millis() - nextRoster) >= 0) {
    nextRoster = millis() + 100;
    const uint32_t was = roster.rev;
    netGetRoster(roster);
    if (roster.rev != was) {
      dirty = true;
      const RosterCount k = rosterCount();
      char msg[96];
      snprintf(msg, sizeof(msg), "pager: roster %d people, page %d: %d in, %d out, %d got it, %d online",
               roster.count, roster.page, k.in, k.out, k.got, k.online);
      sendLog("info", msg);
    }
  }

  // The page's 30 s on screen ran out (or something replaced it) without an answer.
  if (pageAlert.on && (int32_t)(millis() - pageAlert.until) >= 0) closePage();
  if (pendingPage[0] && !(pageAlert.on && pageAlert.play)) pageMissed();

  // Twice a second: refresh the network snapshot, report status changes, let a Wi-Fi update install
  // only when nobody is using the Dial and the PC app isn't there to update it over USB, and
  // re-check the overlay (the clock and weather change on their own).
  static uint32_t nextSlow = 0;
  if ((int32_t)(millis() - nextSlow) >= 0) {
    nextSlow = millis() + 500;
    const bool wasUp = netSt.pagerUp;
    netGetStatus(netSt);
    if (netSt.pagerUp != wasUp) rosterDirty = true;  // the roster panel's "connecting..."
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
    if (!alive) { haveStats = false; stIdleSec = -1; }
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
  if (scoreSel && millis() - scoreSelMs > SCORE_IDLE_MS) { scoreSel = 0; resetArmed = false; dirty = true; }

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
  // may have changed (then its animations step on their own clocks), the dog box on its own frames
  // and while it hops.
  if (pageAlert.on) { celeb.on = false; updatePageScreen(); return; }
  if (celeb.on) {
    if ((int32_t)(now - celeb.until) < 0) { updateCelebration(); return; }
    endCelebration();
  }
  if (dirty) { updateOverlay(false); dirty = false; }
  animateOverlay(now);
  if (swipeStep(now)) newFrame = true;
  if (newFrame && !rosterShown) drawDogBox();
}

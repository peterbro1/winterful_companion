// The hardware the firmware runs on. One build runs on both boards and works out which one it's on
// at startup, so every feature lands on both:
//
//   M5Stack Dial                     8 MB flash, no PSRAM   speaker
//   Elecrow CrowPanel 1.28" rotary  16 MB flash, 8 MB PSRAM  no speaker, 5 RGB LEDs
//
// Both are an ESP32-S3 with the same 240x240 round GC9A01 screen, a capacitive touch panel and a
// knob you can press; only the pins differ. The Dial runs on M5Unified (as before). The CrowPanel
// gets its own small LovyanGFX setup here, and M5Unified is never started on it (its auto-detect
// would probe pins that mean something else on that board).
//
// Build (both boards): esp32:esp32:esp32s3:FlashSize=8M,PartitionScheme=default_8MB,CDCOnBoot=cdc,USBMode=hwcdc
// (PSRAM left off, so both boards have the same memory to work with.)
//
// The rest of the firmware only uses namespace hw and LCD (the screen).
#pragma once
#include <M5Dial.h>
#include <lgfx/v1/panel/Panel_GC9A01.hpp>
#include <lgfx/v1/touch/Touch_CSTxxx.hpp>
#include <soc/gpio_reg.h>
#include <esp_flash.h>
#include <esp_efuse.h>
#include <esp_efuse_table.h>
#include <nvs.h>
#include <esp32-hal-rmt.h>
#include <esp_system.h>

namespace hw {
enum Board : uint8_t { M5DIAL, CROWPANEL };
inline Board board = M5DIAL;

inline const char* boardId()  { return board == CROWPANEL ? "crowpanel" : "m5dial"; }
inline const char* boardDev() { return board == CROWPANEL ? "CrowPanel-DogCompanion" : "M5Dial-DogCompanion"; }

// The CrowPanel's chip has PSRAM in the package and 16 MB of flash; the Dial's (in its StampS3) has
// neither. Either one is enough to tell them apart.
inline Board detect() {
  uint32_t flash = 0;
  esp_flash_get_physical_size(esp_flash_default_chip, &flash);
  uint8_t psramCap = 0;
  esp_efuse_read_field_blob(ESP_EFUSE_PSRAM_CAP, &psramCap, esp_efuse_get_field_size(ESP_EFUSE_PSRAM_CAP));
  return (psramCap != 0 || flash >= 16u * 1024 * 1024) ? CROWPANEL : M5DIAL;
}

// ---- CrowPanel hardware ----------------------------------------------------------------------
constexpr int CROW_LCD_POWER = 1;  // MOSFET for the LCD + touch panel, high = on
constexpr int CROW_ENC_A = 45, CROW_ENC_B = 42, CROW_BTN = 41;  // the knob, and pressing it (active low)

class CrowLcd : public lgfx::LGFX_Device {
  lgfx::Panel_GC9A01  panel_;
  lgfx::Bus_SPI       bus_;
  lgfx::Light_PWM     light_;
  lgfx::Touch_CST816S touch_;
 public:
  CrowLcd() {
    {
      auto c = bus_.config();
      c.spi_host = SPI2_HOST; c.spi_mode = 0;
      c.freq_write = 80000000; c.freq_read = 20000000;
      c.spi_3wire = true; c.use_lock = true; c.dma_channel = SPI_DMA_CH_AUTO;
      c.pin_sclk = 10; c.pin_mosi = 11; c.pin_miso = -1; c.pin_dc = 3;
      bus_.config(c);
      panel_.setBus(&bus_);
    }
    {
      auto c = panel_.config();
      c.pin_cs = 9; c.pin_rst = 14; c.pin_busy = -1;
      c.memory_width = c.panel_width = 240;
      c.memory_height = c.panel_height = 240;
      c.offset_x = c.offset_y = 0; c.offset_rotation = 0;
      c.readable = false; c.invert = true; c.rgb_order = false;
      c.dlen_16bit = false; c.bus_shared = false;
      panel_.config(c);
    }
    {
      auto c = light_.config();
      c.pin_bl = 46; c.invert = false; c.freq = 44100; c.pwm_channel = 7;
      light_.config(c);
      panel_.setLight(&light_);
    }
    {
      auto c = touch_.config();
      c.x_min = 0; c.x_max = 239; c.y_min = 0; c.y_max = 239;
      c.pin_int = 5; c.pin_rst = 13;
      c.bus_shared = false; c.offset_rotation = 0;
      c.i2c_port = 1; c.i2c_addr = 0x15;
      c.pin_sda = 6; c.pin_scl = 7; c.freq = 400000;
      touch_.config(c);
      panel_.setTouch(&touch_);
    }
    setPanel(&panel_);
  }
};
inline CrowLcd crowLcd;

// ---- CrowPanel LEDs ----------------------------------------------------------------------------
// Five WS2812-type RGB LEDs along the bottom edge, chained from GPIO48 through a 3.3 -> 5 V level
// shifter, colour order GRB (Elecrow's schematic and their RotaryScreen example: LED_PIN 48,
// LED_NUM 5, NEO_GRB + NEO_KHZ800). They run straight off the board's 5 V rail, so there is no
// power-enable pin (GPIO2 only switches the 5 V on the UART / I2C connectors). Driven with the
// core's RMT API, no library. The Dial has none: every call here is a no-op there and GPIO48 is
// never touched.
//
// They are notification lights: one base effect at a time (picked by the sketch every loop), and a
// short flash that plays over it. Nothing lit means nothing to see.
constexpr int CROW_LED_PIN = 48, CROW_LED_COUNT = 5;
enum LedFx : uint8_t {
  LEDS_OFF,
  LEDS_CHASE,    // a comet sweeping back and forth over a faint glow; param = peak (0-255)
  LEDS_BREATHE,  // all LEDs slowly fading in and out; param = peak (0-255)
  LEDS_FILL,     // a progress bar across the LEDs; param = 0-100 %. Flashes don't interrupt it.
  LEDS_PARTY,    // a rainbow racing round, with sparkles (the colour is ignored); param = peak
};
inline bool     ledReady = false;
inline uint8_t  ledLevel = 0;          // brightness cap 0-255, 0 = all off
inline LedFx    ledFx = LEDS_OFF;
inline uint32_t ledCol = 0, ledSince = 0, ledNextMs = 0;
inline uint8_t  ledParam = 0;
inline uint32_t ledFlashCol = 0, ledFlashStart = 0;
inline uint16_t ledFlashMs = 0;
inline uint8_t  ledFlashBlinks = 1, ledFlashPeak = 0;
inline uint8_t  ledShown[CROW_LED_COUNT * 3];  // R, G, B per LED, as last sent
inline int8_t   ledTickPos = 2;                // the LED the knob tick is on
inline uint32_t ledTickCol = 0, ledTickStart = 0;
inline uint8_t  ledTickPeak = 0;
constexpr uint16_t LED_TICK_MS = 260;
inline rmt_data_t ledBits[CROW_LED_COUNT * 24];

// rgb (R, G, B per LED) -> WS2812 bits, G R B, MSB first. RMT ticks are 100 ns: a 0 is 0.4 us high
// then 0.8 us low, a 1 is 0.8 + 0.4 (the core's own rgbLedWrite timings).
inline void ledsEncode(rmt_data_t* out, const uint8_t* rgb) {
  for (int i = 0; i < CROW_LED_COUNT; i++) {
    const uint8_t grb[3] = {rgb[i * 3 + 1], rgb[i * 3], rgb[i * 3 + 2]};
    for (int b = 0; b < 24; b++) {
      const bool one = grb[b >> 3] & (0x80 >> (b & 7));
      rmt_data_t& s = out[i * 24 + b];
      s.level0 = 1; s.duration0 = one ? 8 : 4;
      s.level1 = 0; s.duration1 = one ? 4 : 8;
    }
  }
}
// Sends one frame (~150 us on the wire; waits for it, never more than 10 ms).
inline void ledsSend(const uint8_t* rgb) {
  memcpy(ledShown, rgb, sizeof(ledShown));
  ledsEncode(ledBits, rgb);
  rmtWrite(CROW_LED_PIN, ledBits, CROW_LED_COUNT * 24, 10);
}
// On a restart (an update installing, say) the LEDs would keep their last colour until something
// writes them again, so they're switched off first. Own buffer: this can run on the network task.
inline void ledsShutdown() {
  if (!ledReady) return;
  ledReady = false;
  const uint8_t off[CROW_LED_COUNT * 3] = {};
  rmt_data_t bits[CROW_LED_COUNT * 24];
  ledsEncode(bits, off);
  rmtWrite(CROW_LED_PIN, bits, CROW_LED_COUNT * 24, 10);
}
inline void ledsBegin() {
  // 3 memory blocks (144 symbols) hold a whole 120-bit frame, so a frame never needs refilling from
  // an interrupt (which flash writes, e.g. during an update, can hold off). 1 block as a fallback.
  if (!rmtInit(CROW_LED_PIN, RMT_TX_MODE, RMT_MEM_NUM_BLOCKS_3, 10000000) &&
      !rmtInit(CROW_LED_PIN, RMT_TX_MODE, RMT_MEM_NUM_BLOCKS_1, 10000000)) return;
  ledReady = true;
  const uint8_t off[CROW_LED_COUNT * 3] = {};
  ledsSend(off);  // they keep whatever they showed before a restart
  esp_register_shutdown_handler(ledsShutdown);
}

inline bool hasLeds() { return board == CROWPANEL; }
// Brightness cap, 0-255 (0 = off). Applies to every effect.
inline void ledsLevel(uint8_t level) { ledLevel = level; }
// The base effect. Calling it again with the same effect and colour keeps it running smoothly.
inline void ledsEffect(LedFx fx, uint32_t rgb = 0, uint8_t param = 255) {
  if (fx != ledFx || rgb != ledCol) { ledFx = fx; ledCol = rgb; ledSince = millis(); }
  ledParam = param;
}
// A short flash of all LEDs over the base effect: `blinks` soft pulses in `ms`, at `peak` (0-255).
inline void ledsFlash(uint32_t rgb, uint16_t ms, uint8_t blinks, uint8_t peak) {
  if (!ledReady || ledFx == LEDS_FILL) return;
  ledFlashCol = rgb; ledFlashMs = ms; ledFlashBlinks = blinks ? blinks : 1; ledFlashPeak = peak;
  ledFlashStart = millis();
}
// A knob click, since the board can't click or buzz: a soft spot of light steps one LED along
// (wrapping round) per detent, `dir` +1 / -1, and fades out. Drawn over the base effect.
inline void ledsTick(int dir, uint32_t rgb, uint8_t peak) {
  if (!ledReady || ledFx == LEDS_FILL) return;
  ledTickPos = (int8_t)(((ledTickPos + dir) % CROW_LED_COUNT + CROW_LED_COUNT) % CROW_LED_COUNT);
  ledTickCol = rgb; ledTickPeak = peak;
  ledTickStart = millis();
  ledNextMs = ledTickStart;  // show it now, not on the next 25 ms frame
}
// Call from loop(): renders at most every 25 ms (sooner for a tick) and only sends a frame when
// it changed.
inline void ledsUpdate() {
  if (!ledReady) return;
  const uint32_t now = millis();
  if ((int32_t)(now - ledNextMs) < 0) return;
  ledNextMs = now + (now - ledTickStart < LED_TICK_MS ? 15 : 25);

  float k[CROW_LED_COUNT] = {};  // intensity per LED, 0-1
  uint32_t col = ledCol;
  uint32_t cols[CROW_LED_COUNT] = {};  // a colour per LED (LEDS_PARTY), else 0 = `col`
  if (ledFlashMs && now - ledFlashStart < ledFlashMs && ledFx != LEDS_FILL) {
    const float per = (float)ledFlashMs / ledFlashBlinks;
    const float s = sinf((float)M_PI * fmodf((float)(now - ledFlashStart), per) / per);
    for (float& v : k) v = s * s * ledFlashPeak / 255.0f;
    col = ledFlashCol;
  } else {
    ledFlashMs = 0;
    const uint32_t t = now - ledSince;
    switch (ledFx) {
      case LEDS_CHASE: {
        const float ph = (t % 1400) / 1400.0f;
        const float pos = (ph < 0.5f ? ph * 2 : 2 - ph * 2) * (CROW_LED_COUNT - 1);
        for (int i = 0; i < CROW_LED_COUNT; i++) {
          float d = 1 - fabsf(i - pos) / 1.5f;
          d = d > 0 ? d * d : 0;
          k[i] = (0.12f + 0.88f * d) * ledParam / 255.0f;
        }
        break;
      }
      case LEDS_BREATHE: {
        const float s = (1 - cosf(2 * (float)M_PI * (t % 4000) / 4000.0f)) / 2;
        for (float& v : k) v = s * s * ledParam / 255.0f;
        break;
      }
      case LEDS_FILL: {
        const float lit = ledParam * CROW_LED_COUNT / 100.0f;
        for (int i = 0; i < CROW_LED_COUNT; i++) {
          const float f = constrain(lit - i, 0.0f, 1.0f);
          k[i] = 0.08f + 0.92f * f * f;
        }
        break;
      }
      case LEDS_PARTY: {
        for (int i = 0; i < CROW_LED_COUNT; i++) {
          const float h = fmodf(t / 4.0f + i * 72.0f, 360.0f) / 60.0f;  // hue, 0-6
          const float x = 1 - fabsf(fmodf(h, 2.0f) - 1);
          const int s = (int)h;
          const float r = (s == 0 || s == 5) ? 1 : (s == 1 || s == 4) ? x : 0;
          const float g = (s == 1 || s == 2) ? 1 : (s == 0 || s == 3) ? x : 0;
          const float b = (s == 3 || s == 4) ? 1 : (s == 2 || s == 5) ? x : 0;
          cols[i] = ((uint32_t)(r * 255) << 16) | ((uint32_t)(g * 255) << 8) | (uint32_t)(b * 255);
          const float spark = ((t / 90 + i * 7) % 11 == 0) ? 1.0f : 0.55f;  // now and then one flares
          k[i] = spark * ledParam / 255.0f;
        }
        break;
      }
      default: break;
    }
  }
  // The knob tick: full on its LED, a glow on its neighbours, fading out (ease-out).
  float kt[CROW_LED_COUNT] = {};
  if (ledTickPeak && now - ledTickStart < LED_TICK_MS && ledFx != LEDS_FILL) {
    float f = 1 - (float)(now - ledTickStart) / LED_TICK_MS;
    f = f * f * ledTickPeak / 255.0f;
    for (int i = 0; i < CROW_LED_COUNT; i++) {
      const int d = abs(i - ledTickPos);
      kt[i] = f * (d == 0 ? 1.0f : d == 1 ? 0.18f : 0.0f);
    }
  }
  uint8_t out[CROW_LED_COUNT * 3];
  const uint8_t ct[3] = {(uint8_t)(ledTickCol >> 16), (uint8_t)(ledTickCol >> 8), (uint8_t)ledTickCol};
  for (int i = 0; i < CROW_LED_COUNT; i++) {
    const uint32_t ci = cols[i] ? cols[i] : col;
    const uint8_t c[3] = {(uint8_t)(ci >> 16), (uint8_t)(ci >> 8), (uint8_t)ci};
    for (int j = 0; j < 3; j++)
      out[i * 3 + j] = (uint8_t)min(255.0f, (c[j] * k[i] + ct[j] * kt[i]) * ledLevel / 255.0f + 0.5f);
  }
  if (memcmp(out, ledShown, sizeof(out)) != 0) ledsSend(out);
}

// The screen of whichever board this is (set in begin()).
inline lgfx::LGFX_Device* lcd = &M5Dial.Display;

// CrowPanel knob: quadrature decoding in an interrupt, 4 counts per detent like the Dial's library.
inline volatile int32_t encCount = 0;
inline volatile uint8_t encState = 0;
static inline uint8_t IRAM_ATTR encPins() {  // both pins are >= 32: GPIO_IN1_REG bit (pin - 32)
  uint32_t in = REG_READ(GPIO_IN1_REG);
  return (((in >> (CROW_ENC_A - 32)) & 1) << 1) | ((in >> (CROW_ENC_B - 32)) & 1);
}
static void IRAM_ATTR encIsr() {
  static const int8_t step[16] = {0, -1, 1, 0, 1, 0, 0, -1, -1, 0, 0, 1, 0, 1, -1, 0};
  uint8_t s = (encState << 2) | encPins();
  encCount += step[s & 15];
  encState = s & 3;
}

struct TouchEvent {
  bool pressed = false, released = false;
  int x = 0, y = 0;
  bool wasPressed() const { return pressed; }
  bool wasReleased() const { return released; }
};
inline TouchEvent touchEv;
inline bool touchDown = false;
inline bool btnDown = false, btnWasPressed = false, btnWasReleased = false;
inline uint32_t btnChangeMs = 0, touchPollMs = 0;

// ---- the same calls on both boards -------------------------------------------------------------
inline void begin() {
  board = detect();
  if (board == M5DIAL) {
    // Tell M5GFX it's a Dial, so its auto-detect checks for that first instead of probing for
    // other M5Stack boards (it keeps its guess in NVS under these names).
    nvs_handle_t h;
    if (nvs_open("M5GFX", NVS_READWRITE, &h) == ESP_OK) {
      nvs_set_u32(h, "AUTODETECT", (uint32_t)m5gfx::board_t::board_M5Dial);
      nvs_commit(h);
      nvs_close(h);
    }
    auto cfg = M5.config();
    cfg.fallback_board = m5gfx::board_t::board_M5Dial;
    M5Dial.begin(cfg, true, false);  // encoder on, NFC reader off (unused)
    lcd = &M5Dial.Display;
    return;
  }
  pinMode(CROW_LCD_POWER, OUTPUT);
  digitalWrite(CROW_LCD_POWER, HIGH);
  delay(20);
  crowLcd.init();
  crowLcd.fillScreen(TFT_BLACK);
  lcd = &crowLcd;

  pinMode(CROW_ENC_A, INPUT_PULLUP);
  pinMode(CROW_ENC_B, INPUT_PULLUP);
  pinMode(CROW_BTN, INPUT_PULLUP);
  encState = encPins();
  attachInterrupt(CROW_ENC_A, encIsr, CHANGE);
  attachInterrupt(CROW_ENC_B, encIsr, CHANGE);

  ledsBegin();
}

inline void update() {
  touchEv.pressed = touchEv.released = false;
  if (board == M5DIAL) {
    M5Dial.update();
    auto tp = M5Dial.Touch.getDetail();
    touchEv.pressed = tp.wasPressed();
    touchEv.released = tp.wasReleased();
    touchEv.x = tp.x; touchEv.y = tp.y;
    return;
  }
  uint32_t now = millis();
  // Button, debounced: a change counts once it has held for 15 ms.
  btnWasPressed = btnWasReleased = false;
  bool raw = digitalRead(CROW_BTN) == LOW;
  if (raw == btnDown) btnChangeMs = now;
  else if (now - btnChangeMs >= 15) {
    btnDown = raw;
    (raw ? btnWasPressed : btnWasReleased) = true;
  }
  // Touch, polled every 15 ms (the controller sleeps between touches and wakes when touched).
  if (now - touchPollMs >= 15) {
    touchPollMs = now;
    lgfx::touch_point_t tp;
    bool down = crowLcd.getTouch(&tp, 1) > 0;
    if (down) { touchEv.x = tp.x; touchEv.y = tp.y; }
    if (down != touchDown) { (down ? touchEv.pressed : touchEv.released) = true; touchDown = down; }
  }
}

inline int32_t encoderRead() {  // 4 counts per detent on both
  if (board == M5DIAL) return M5Dial.Encoder.read();
  noInterrupts(); int32_t c = encCount; interrupts();
  return c;
}
inline bool btnPressed()  { return board == M5DIAL ? M5Dial.BtnA.wasPressed() : btnWasPressed; }
inline bool btnReleased() { return board == M5DIAL ? M5Dial.BtnA.wasReleased() : btnWasReleased; }
inline const TouchEvent& touch() { return touchEv; }
inline void tone(uint16_t freq, uint32_t ms) { if (board == M5DIAL) M5Dial.Speaker.tone(freq, ms); }  // the CrowPanel has no speaker
}  // namespace hw

#define LCD (*hw::lcd)

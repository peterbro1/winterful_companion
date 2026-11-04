// The hardware the firmware runs on. One build runs on both boards and works out which one it's on
// at startup, so every feature lands on both:
//
//   M5Stack Dial                     8 MB flash, no PSRAM   speaker, NFC reader
//   Elecrow CrowPanel 1.28" rotary  16 MB flash, 8 MB PSRAM  no speaker, no NFC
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

namespace hw {
enum Board : uint8_t { M5DIAL, CROWPANEL };
inline Board board = M5DIAL;

inline const char* boardId()  { return board == CROWPANEL ? "crowpanel" : "m5dial"; }
inline const char* boardDev() { return board == CROWPANEL ? "CrowPanel-DogCompanion" : "M5Dial-DogCompanion"; }
inline const char* btName()   { return board == CROWPANEL ? "Dog Dial" : "M5 Dial"; }
inline bool hasNfc()          { return board == M5DIAL; }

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
    M5Dial.begin(cfg, true, true);  // encoder on, NFC reader on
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

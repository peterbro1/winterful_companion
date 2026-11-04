// Bluetooth LE media remote: when the companion app isn't connected, the Dial can still drive a
// paired PC, Mac, phone or tablet as a standard HID "consumer control" (volume / mute / media
// keys). Any OS pairs with it without drivers; it shows up as "M5 Dial".
#pragma once
#include <Arduino.h>

enum MediaKey : uint8_t {
  KEY_NEXT = 0x01, KEY_PREV = 0x02, KEY_STOP = 0x04, KEY_PLAY_PAUSE = 0x08,
  KEY_MUTE = 0x10, KEY_VOL_UP = 0x20, KEY_VOL_DOWN = 0x40,
};

void bleBegin(const char* name);   // safe to call once; later calls do nothing
bool bleStarted();
bool bleConnected();
void bleTap(MediaKey key);          // press + release

#include "blehid.h"
#include <BLEDevice.h>
#include <BLEHIDDevice.h>
#include <BLESecurity.h>

// One 8-bit input report (id 1): a bit per consumer-page usage, matching MediaKey.
static const uint8_t REPORT_MAP[] = {
  0x05, 0x0C,        // Usage Page (Consumer)
  0x09, 0x01,        // Usage (Consumer Control)
  0xA1, 0x01,        // Collection (Application)
  0x85, 0x01,        //   Report ID (1)
  0x15, 0x00,        //   Logical Minimum (0)
  0x25, 0x01,        //   Logical Maximum (1)
  0x75, 0x01,        //   Report Size (1)
  0x95, 0x07,        //   Report Count (7)
  0x09, 0xB5,        //   Usage (Scan Next Track)
  0x09, 0xB6,        //   Usage (Scan Previous Track)
  0x09, 0xB7,        //   Usage (Stop)
  0x09, 0xCD,        //   Usage (Play/Pause)
  0x09, 0xE2,        //   Usage (Mute)
  0x09, 0xE9,        //   Usage (Volume Increment)
  0x09, 0xEA,        //   Usage (Volume Decrement)
  0x81, 0x02,        //   Input (Data, Variable, Absolute)
  0x95, 0x01,        //   Report Count (1)
  0x81, 0x01,        //   Input (Constant) - pad to a byte
  0xC0,              // End Collection
};

static BLEHIDDevice*      hid = nullptr;
static BLECharacteristic* input = nullptr;
static volatile bool      connected = false;

class ServerCallbacks : public BLEServerCallbacks {
  void onConnect(BLEServer*) override { connected = true; }
  void onDisconnect(BLEServer* server) override {
    connected = false;
    server->getAdvertising()->start();  // be pairable / reconnectable again
  }
};

void bleBegin(const char* name) {
  if (hid) return;
  BLEDevice::init(name);
  BLEServer* server = BLEDevice::createServer();
  server->setCallbacks(new ServerCallbacks());

  hid = new BLEHIDDevice(server);
  input = hid->inputReport(1);
  hid->manufacturer()->setValue("M5Stack");  // manufacturer(String) alone crashes: it doesn't create the characteristic
  hid->pnp(0x02, 0x303A, 0x8001, 0x0100);  // USB-IF vendor source, Espressif VID
  hid->hidInfo(0x00, 0x01);
  hid->reportMap((uint8_t*)REPORT_MAP, sizeof(REPORT_MAP));
  hid->startServices();
  hid->setBatteryLevel(100);

  BLESecurity::setAuthenticationMode(true, false, true);  // bond, no PIN (no keypad), secure connections

  BLEAdvertising* adv = server->getAdvertising();
  adv->setAppearance(0x0180);  // generic remote control
  adv->addServiceUUID(hid->hidService()->getUUID());
  adv->start();
}

bool bleStarted() { return hid != nullptr; }
bool bleConnected() { return connected; }

void bleTap(MediaKey key) {
  if (!hid || !connected) return;
  uint8_t v = key;
  input->setValue(&v, 1);
  input->notify();
  v = 0;
  input->setValue(&v, 1);
  input->notify();
}

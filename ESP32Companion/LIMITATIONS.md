# Limitations & assumptions

The app was first built on a Windows 11 machine with no board attached, using the mock transport.
It has since been run against a real **M5Stack Dial** (firmware in `../M5DialStarter`) over USB
serial: handshake, stats/volume/media push, menu-tagged input and the Launch menu all work there.
The notes below cover what is still unverified or limited.

## Verified

- `dotnet build -c Release` and `dotnet publish` succeed: one self-contained
  `publish\ESP32Companion.exe`.
- The app targets `net8.0-windows10.0.19041.0` so the WinRT media-session API, WinForms, serial,
  and LibreHardwareMonitor all resolve in a self-contained win-x64 publish.
- Serial link, auto-detect and reconnect against the M5Stack Dial.

## Not verified

- **Other boards.** The reference sketch in `firmware/` (Elecrow) is a starting point, not a tested
  binary. The default VID filter list covers Espressif `303A`, CH340 `1A86`, CP210x `10C4` and
  FTDI `0403`; adjust in Settings if your board uses something else.
- **Temperatures.** CPU temperature needs a kernel driver and admin rights; it read 0 here, so the
  app no longer samples or sends it. Load, RAM and most GPU readings work without it. The
  `PerformanceCounter` fallback has **no temperature or GPU** data.
- **Steam friends** need a free Steam Web API key and your Steam ID, and your **friends list must be
  public** (Steam refuses it otherwise; the app logs that once). Tested only without a key.
- **Pager**: pages go through your own pager relay server; the **group code is the shared secret** —
  anyone who has it can read and send your group's pages.
- **Microphone** mute goes to the default and the default communications capture devices. Apps that
  record from some other mic keep hearing you.
- **Firmware update over USB** needs firmware 1.4+ on the Dial; flash 1.4 once by USB (Arduino IDE)
  the first time. A failed update leaves the running firmware in place.
- **Self-update** replaces the exe in place (the old one is kept as `.old` until the next start), so
  the exe's folder must be writable.

## Per-feature caveats

- **Media info** uses the Windows media session; apps that don't integrate with it won't appear.
- **Firmware USB flash** shells out to `esptool` (from `pip install esptool` or the Arduino ESP32
  core). If it isn't on `PATH`, the updater returns a clear message instead of flashing. **OTA
  (Wi-Fi) update is a firmware-side feature** and is not implemented in the app.
- **Integrations**: Windows notifications (tray balloons) and Open-Meteo weather work. **Spotify**
  and **calendar** are inert stubs with TODOs; weather is fetched and logged but not yet rendered
  on the device (no weather frame in protocol v1 — add a message type to extend).
- **Notifications** use tray balloon tips rather than toast XML, so a portable/uninstalled exe needs
  no AppUserModelID registration.
- **Single instance**: a second launch exits immediately (named mutex).

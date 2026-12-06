# ESP32 Companion

A lightweight Windows 10/11 tray app for a round ESP32-S3 smart knob: the **M5Stack Dial**
(firmware in `../M5DialStarter`) or the Elecrow 1.28" board (rotary encoder + push button +
touchscreen).

It talks to the board over USB serial: it **receives** rotary/button/touch input and maps it
to PC actions (volume, media keys, launch apps, run macros), and **sends** live
CPU/GPU/RAM/temperature and now-playing media back to the device for its display.

> No device is required to build or run the app — it ships with a **mock device** mode so the
> whole serial stack works without hardware. See `LIMITATIONS.md`.

## Features

- **Tray app** (WinForms `NotifyIcon`), no main window, low CPU/RAM.
- **USB CDC serial** link: configurable COM port + baud, or **auto-detect** by USB VID/PID
  (Espressif `303A`) with a handshake. **Auto-reconnects** on unplug/replug.
- **Versioned, length-prefixed framed protocol** (`docs/PROTOCOL.md`), JSON payloads, checksum +
  resync. Transport is behind an interface with a **loopback/mock** implementation.
- **System monitoring** via LibreHardwareMonitor (CPU/GPU/RAM load + temps), `PerformanceCounter`
  + Win32 fallback.
- **Now-playing media** via the Windows media session (works for Spotify, browsers, etc.).
- **Windows controls**: Core Audio volume up/down/mute, media keys, launch apps, a small macro
  DSL, and arbitrary key sequences (system shortcuts).
- **Dial menus**: the device switches menus itself (Volume, Launch, Media, Winter) and tags each
  input with the menu, so each menu can map the knob and press differently. The **Launch** menu
  opens your own shortcuts (programs, folders, URLs), edited in Settings.
- **Microphone**: the Dial's Mic menu mutes/unmutes the default microphone (and the default
  communications one) and sets its level; the Dial shows when you're muted.
- **Clock, weather, pager and a Bluetooth media remote** run on the Dial itself
  (with its own Wi-Fi), so they keep working with the PC off. The app hands the Dial its
  settings (Wi-Fi, city, pager server and group, quiet hours) over USB.
- **Friends**: Steam friends online (and what they're playing) and Minecraft / Source game-server
  status on the Dial's Friends menu; the Dial pops up a friend who just came online.
- **NFC tags**: tap a tag on the Dial to open a program, folder or URL.
- **Updates**: the app updates the Dial's firmware over USB (no Arduino IDE) and updates itself
  and the Dial from the latest GitHub release; the Dial also updates itself over Wi-Fi.
- **Config UI**: a settings window (PropertyGrid) to map inputs→actions, edit shortcuts, and tune
  display/monitoring/integrations. Settings persist to `%AppData%\ESP32Companion\config.json`.
- **Integrations** behind a plugin interface: **Windows notifications** and **Open-Meteo weather**
  work; Spotify and calendar are scaffolded stubs with TODOs.
- **Start with Windows** (per-user Run key), toggleable from the tray.

## Build

Requires the .NET 8 SDK (built with 8.0.204).

```bash
dotnet build -c Release
```

## Publish (self-contained single-file exe)

```bash
dotnet publish -c Release -o publish
```

This produces one file, `publish\ESP32Companion.exe` (self-contained, no install). Send that file;
the recipient double-clicks it.

## Run

Double-click `ESP32Companion.exe`. It starts in the system tray (look for the tray icon):

- **Double-click the icon** or **right-click → Settings…** to open the config window.
- Right-click for status, Settings, "Start with Windows", and Exit.

### Pair with the device

1. Flash the firmware (`../M5DialStarter` for the M5Stack Dial, or the reference sketch in
   `firmware/`) so the board speaks the protocol and sends `Hello` on boot.
2. Plug the board in. With **auto-detect** on (default), the app probes Espressif COM ports and
   connects automatically; or set a fixed COM port in Settings → Serial.
3. The tray tooltip shows the connection status; turning the knob/pressing now drives the mapped
   PC actions, and the device receives stats/media.

### Dial menus

Swipe left/right on the Dial to switch menus. Out of the box:

| Menu    | Knob                  | Press                   |
|---------|-----------------------|-------------------------|
| Clock   | —                     | —  (time + weather)     |
| Volume  | volume up/down        | mute / unmute           |
| Mic     | mic level             | mute / unmute the mic   |
| Media   | next / previous track | play / pause            |
| Launch  | pick a shortcut       | open it on the PC       |
| Friends | scroll who's online   | page your group         |
| Winter  | change Winter's pose  | Winter wags             |

A long press in any menu opens Settings. Edit the Launch list under **Shortcuts** (Name shown on
the Dial, Target = program name, full path, folder or URL; the first eight are sent).

### Setting up the Dial's extras

All in Settings; the app sends them to the Dial when it connects (and whenever you save):

- **Wifi** — the network the Dial joins (needed for the clock/weather with the PC off, the pager
  and online updates).
- **Integrations → Weather → City** — e.g. "Seattle"; looked up once for its coordinates.
- **Pager** — **ServerUrl** of your pager relay server (see `../PagerServer`, run behind a
  Cloudflare tunnel), a **Group** code (share the same code with your friends; it's the group's
  secret) and the **Name** they see.
- **QuietHours** — hours when the Dial doesn't beep for pages (they still show on screen).
- **Bluetooth** — the Dial pairs as a Bluetooth media remote whenever this app isn't connected.
- **Leds** (Winter & Dial → LEDs) — the CrowPanel's five RGB LEDs on/off and their brightness
  (1-100 %); sent as `ledOn` / `ledBright`. The M5 Dial has no LEDs and ignores them.
- **Friends** — a free Steam Web API key + your 64-bit Steam ID, and any game **Servers**
  (`minecraft` or `source`, host, port).
- **NfcTags** — tap an unknown tag on the Dial and it appears here as "New tag"; set its Target.
- **Updates** — release builds already know the repository they came from; **GitHubRepo**
  ("owner/name") overrides it (local builds have none, so updates stay off until you set it). The tray's **Update Dial firmware** installs the newest firmware right away.

### No hardware? Use mock mode

In Settings, set **UseMockDevice = true** and Save. The app connects to an in-memory mock device
so you can watch the handshake, stats push, and reconnection behavior without a board.

## Configure

Everything is in the Settings window (saved to `%AppData%\ESP32Companion\config.json`):

- **Serial** — port, baud, auto-detect, VID/PID filters, timeouts.
- **Bindings** — map each input event (`RotaryClockwise`, `ButtonShort`, `TouchTap`, …) to an
  action (`VolumeUp`, `MediaPlayPause`, `LaunchApp`, `RunMacro`, `LaunchShortcut`, …). Set
  **Menu** to scope a binding to one Dial menu; a binding without one is the fallback.
- **Shortcuts** — the Dial's Launch menu.
- **Wifi / Pager / QuietHours / Bluetooth / Friends / NfcTags / Updates** — see above.
- **Monitoring / Display / Integrations / Firmware** — poll interval, panel theme/brightness,
  weather lat/lon, notification toggle, firmware manifest URL.

## Project layout

```
ESP32Companion/
  ESP32Companion.csproj      self-contained net8.0-windows single-file publish
  Program.cs                 tray entry point (single instance)
  src/
    Models/                  config + protocol message DTOs + control model
    Transport/               framing, serial + loopback/mock, auto-detect, DeviceLink
    Monitoring/              LibreHardwareMonitor + fallback, media session
    Controls/                volume, media keys, launcher, macros, action router
    Integrations/            plugin interface + weather/notifications + stubs
    Firmware/                USB firmware push + GitHub release updates
    Startup/                 start-with-Windows (Run key)
    App/                     CompanionService orchestrator + tray context
    UI/                      settings window
  docs/PROTOCOL.md           USB serial protocol specification
  firmware/                  reference ESP32-S3 Arduino sketch (device side)
```

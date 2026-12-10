# ESP32 Companion — USB Serial Protocol Specification

Version **1** (the `version` byte in every frame). This document is the contract between the
Windows app (`DeviceLink`, `FrameCodec`) and the ESP32-S3 firmware.

## Physical / link layer

- **Transport:** USB CDC ACM (the ESP32-S3 "USB CDC On Boot" serial port). The board enumerates
  as a standard Windows COM port.
- **Baud:** nominally `115200` (configurable). USB CDC ignores the rate, but it is honored by any
  intermediate UART bridge.
- **Flow control:** none. The app asserts **DTR** and **RTS** on open (some ESP32-S3 CDC stacks only
  mark the host "connected" once DTR is set).
- **Byte order:** little-endian throughout.

## Frame format

Every message is a self-delimiting frame:

```
Offset  Size  Field
0       1     SOF0 = 0xA5
1       1     SOF1 = 0x5A
2       1     version        (currently 1)
3       1     type           (message type, see below)
4       2     payloadLen     (uint16, little-endian)
6       N     payload        (UTF-8 JSON, N = payloadLen, may be 0)
6+N     1     checksum       (XOR of bytes [2 .. 6+N-1]: version, type, len, payload)
```

- The two **sync bytes** (`A5 5A`) let either side resynchronize after a hot-plug or line noise:
  a receiver scans for the marker and discards anything before it.
- **checksum** is a simple XOR over everything except the SOF bytes and the checksum itself.
  A frame with a bad checksum, or an implausible `payloadLen` (> 8192), is dropped and the
  parser resyncs on the next `A5 5A`.
- `version` mismatch ⇒ the frame is ignored (forward/backward compatibility hook).

## Message types

`type` < `0x80` are **inbound** (device → PC); `type` ≥ `0x80` are **outbound** (PC → device).

| Dir | Name      | type   | Payload (JSON)                                                              |
|-----|-----------|--------|----------------------------------------------------------------------------|
| →PC | `Hello`   | `0x01` | `{ "proto":1, "fw":"1.0.0", "dev":"Elecrow-CrowPanel-1.28", "id":"..." }`   |
| →PC | `Input`   | `0x02` | see **Input** below                                                        |
| →PC | `Ack`     | `0x03` | `{ "ok":true, "re":134 }`                                                   |
| →PC | `Log`     | `0x04` | `{ "level":"info", "msg":"..." }`                                           |
| PC→ | `Probe`   | `0x80` | `{}` — handshake probe sent to an unidentified port                        |
| PC→ | `HelloAck`| `0x81` | `{ "proto":1, "name":"ESP32Companion", "time":"2026-01-01T12:00:00..." }`  |
| PC→ | `Stats`   | `0x82` | `{ "cpuLoad":42.0,"cpuTemp":55.0,"gpuLoad":10.0,"gpuTemp":48.0,"ramUsedGb":8.1,"ramTotalGb":16.0,"ramLoad":51.0 }` |
| PC→ | `Media`   | `0x83` | `{ "playing":true, "title":"...", "artist":"...", "app":"..." }`           |
| PC→ | —         | `0x84` | retired (was `RgbState`, RGB lighting; removed). Not reused.               |
| PC→ | `Display` | `0x85` | `{ "brightness":80, "theme":"dark", "screen":"stats" }`                     |
| PC→ | `Ping`    | `0x86` | `{}`                                                                        |
| PC→ | `Menu`    | `0x87` | `{ "shortcuts":["Overwatch","Discord","Chrome"] }` — Launch-menu names, max 8, in order |

Unknown/absent JSON fields are tolerated (missing values decode to null/0).

### Input payloads (device → PC)

```jsonc
// rotary encoder step(s); delta sign = direction, magnitude = detents since last report
{ "src":"rotary", "delta":1, "pos":42, "menu":"volume" }

// push button; "item" (Launch menu only) = index of the selected shortcut
{ "src":"button", "action":"short", "menu":"launch", "item":0 }   // "short" | "long" | "double" | "down" | "up"

// touchscreen
{ "src":"touch", "action":"tap", "x":120, "y":64, "menu":"dog" }
{ "src":"touch", "action":"swipe", "dir":"left" }   // "left" | "right" | "up" | "down" (fw < 1.2 only)
{ "src":"pager", "kind":"play", "from":"Alex", "menu":"clock" }  // fw ≥ 1.4.8: a page reached the Dial ("play") or a friend answered "I'm in" ("ok"); the app chimes
```

The app maps these to canonical events (`RotaryClockwise`, `ButtonShort`, `TouchSwipeLeft`, …)
and then to user-configured actions. `button.down/up` are reserved and currently unbound.

**Menus (fw ≥ 1.2).** The Dial has on-device menus — `volume`, `launch`, `media`, `dog` (fw 1.2
also had `lights`, removed in 1.3) —
switched by swiping left/right on the screen; swipes are handled on the device and no longer sent.
Every input carries the current `menu`. The app first looks for a binding scoped to that menu
(`ControlBinding.Menu`), then falls back to the unscoped one, so older firmware (no `menu`) keeps
the unscoped bindings. In `launch` the device scrolls the shortcut list itself (names from `Menu`)
and the press sends `item`; the `LaunchShortcut` action opens `Shortcuts[item]`. The device uses
`Media.title`/`playing` for the Media menu. The `score` menu (fw ≥ 1.4.7, a win/loss tally kept on
the device) sends no knob turns or short presses; a long press is still sent. From fw 1.4.8 the
`friends` (Page) menu's knob scrolls the roster on the device and isn't sent either. Strings are ASCII on screen: `\uXXXX` outside ASCII shows as a close stand-in or `?`.

## Firmware 1.4 additions

All additive; older firmware ignores the new types and fields.

| Dir | Name       | type   | Payload |
|-----|------------|--------|---------|
| →PC | `Status`   | `0x05` | `{ "wifi":"off\|connecting\|connected\|failed", "ip":"192.168.1.20", "pager":"off\|connected", "ota":"1.4.1" }` — sent on change; `ota` = newer version found online, absent if none |
| PC→ | `Settings` | `0x88` | flat JSON, see below; device keeps it in flash so Wi-Fi, clock, weather and pager work with the PC off |
| PC→ | `Friends`  | `0x89` | retired in fw 1.4.6 (was the Steam friends list); the Dial ignores it |
| PC→ | `FwBegin`  | `0x8A` | `{ "size":714896, "md5":"<32 hex>", "version":"1.4.0" }` |
| PC→ | `FwChunk`  | `0x8B` | **binary**: 4-byte little-endian offset, then up to 1000 bytes of image |
| PC→ | `FwEnd`    | `0x8C` | `{}` |

**Stats** drops `cpuTemp` (unreliable without admin) and adds `"micMuted":bool`,
`"micVolume":0-100` (null/absent if there is no microphone) and `"idleSec":n` (seconds since the
last keyboard/mouse input on the PC; the dog dozes off when you've been away a while).

**Settings** (sent after `HelloAck`, after any settings change, and hourly for the clock):

```jsonc
{ "epoch":1762300000, "utcOffset":-480,          // PC clock (unix seconds) + local offset, minutes
  "ssid":"Home", "pass":"secret",                 // empty ssid = no Wi-Fi; "pass" omitted = keep stored
  "weatherOn":true, "lat":47.61, "lon":-122.33, "fahrenheit":true,
  "pagerOn":true, "group":"k3x9q2ab7m4p", "name":"Sam", "pagerUrl":"https://pager.example.com",  // each omitted unless set in the app: the Dial keeps its own (app 1.4.6+)
  "quietFrom":23, "quietTo":7,                    // quiet hours: no beeps for pages (-1 = off)
  "menus":255,                                    // screens shown: bit n = clock, volume, mic, media, launch, friends (the Page screen), dog (Winter), score (fw ≥ 1.4.7)
  "ledOn":true, "ledBright":40,                   // CrowPanel LEDs on/off + brightness 1-100 % (fw 1.4.4+; M5 Dial ignores)
  "otaUrl":"https://.../manifest.json" }          // empty = no online update check
```

Keys are unique across the object so the device can scan it flat. Older apps also sent `petOn`,
`stand`, `water` and `bleOn`; current firmware ignores them.
The OTA manifest is `{ "version":"1.4.1", "url":"https://.../firmware.bin" }`; with a GitHub repo set in the app,
`otaUrl` is `https://github.com/<owner>/<repo>/releases/latest/download/manifest.json`.

`ledOn` / `ledBright` drive the CrowPanel's five RGB LEDs, which are notification lights only (off
when nothing is happening): a green chase while a "wanna play?" page is on screen, a short gold
flash for a friend's "I'm in", a slow dim amber breathe while a missed page is waiting, a blue
progress fill while a firmware update installs, a light stepping one LED along per knob click, and a
brief dim blink on a knob press. Quiet hours
cap them at 8 %. The Dial stores them in flash under its own keys (not inside the `prefs` blob).

**Pager relay** (`server/pager_server.py`, run on your own server behind a Cloudflare tunnel; all
HTTPS, JSON bodies, the group code is the shared secret):

- `POST /api/page` `{ "group":"…", "from":"Sam", "dev":"<device id>", "kind":"play"|"ok" }` → `{ "id":17 }`
- `GET /api/poll?group=…&since=<id>&dev=<device id>` → waits up to 25 s for pages newer than
  `since` from other devices: `{ "last":18, "pages":[{ "id":18, "from":"Alex", "kind":"play", "age":2 }] }`.
  `since=-1` returns only `last` (start from now). A `since` above `last` (the relay restarted) also resyncs.
  The Dial shows a page full screen whatever menu is up (press = answer "ok", swipe/tap/turn =
  dismiss), drops pages older than 10 minutes, stays silent in quiet hours, and keeps an unanswered
  page as "paged at ..." until it is next touched. "play" pages are limited to one per
  5 s per device; "ok" answers aren't limited.

Menus are now `clock`, `volume`, `mic`, `media`, `launch`, `friends`, `dog` (`friends` is the Page
screen and `dog` is Winter; the names stay for compatibility). Firmware before 1.4.6 also sent
`{ "src":"nfc", ... }` inputs and accepted the `Friends` list; both are gone.

**Firmware update over USB** (fw ≥ 1.4): `FwBegin` → Ack `{ok, re:138}` (or `ok:false, err`).
Then each `FwChunk` → Ack `{ok, re:139, off:<next offset expected>}`; the PC sends the next chunk
only after its ack (resend from `off` on a mismatch). `FwEnd` → the device checks the MD5, Acks
`{ok, re:140}` and reboots into the new image. Any error Acks `ok:false` with `err` and leaves
the running firmware untouched. Firmware older than 1.4 never Acks `FwBegin`; give up after 5 s.

## Handshake

1. The PC opens the port (asserting DTR/RTS).
2. Device announces itself with **`Hello`** — on boot *and* in reply to a **`Probe`**.
3. PC replies with **`HelloAck`** (carrying local time so the device can show a clock).
4. Link is "connected". The PC then sends an initial `Display` and `Menu`, and begins the
   periodic `Stats`/`Media` push.

**Auto-detect:** when no COM port is configured, the PC lists ports (VID/PID-filtered, Espressif
`303A` first), opens each, sends `Probe`, and keeps the first that answers with a valid `Hello`
within the handshake timeout (default 1500 ms). A port that never sends `Hello` is skipped.

## Reconnect

On any write/read error or an unplug, the PC drops the link and retries the connect/auto-detect
sequence every `ReconnectIntervalMs` (default 2000 ms) until the device reappears, then repeats
the handshake. Firmware should send `Hello` on every USB-connect so re-plugging re-pairs cleanly.

## Versioning policy

- The `version` byte is the **major** protocol version; a receiver ignores frames whose major
  version it does not implement.
- Add new **message types** (new `type` bytes) and new **optional JSON fields** without bumping
  the version. Bump `version` only for a breaking frame/semantic change.
- `Hello.proto` lets each side learn the other's version for capability decisions.

## Cadence & sizing

- `Stats`/`Media` are pushed on the monitoring interval (default 1000 ms).
- Keep payloads well under the 8192-byte `MaxPayload` ceiling (they are tens of bytes in practice).
  The M5 Dial firmware drops any frame larger than its 1024-byte receive buffer.
- All numbers are plain JSON; the firmware can parse with ArduinoJson.

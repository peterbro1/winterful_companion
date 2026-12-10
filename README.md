# M5 Dial dog companion

Winter, a pixel-art dog, lives on an [M5Stack Dial](https://docs.m5stack.com/en/core/M5Dial) (or an
Elecrow CrowPanel 1.28" rotary display) and doubles as a desk controller for Windows: volume and
mic knob, media keys, app launcher, a clock with weather and a "wanna play?" pager. Winter sits, walks,
runs and naps along with what your PC is doing.

The same firmware runs on both boards and works out at startup which one it's on
([`board.h`](M5DialStarter/board.h)), so every feature lands on both. The CrowPanel has no speaker,
so it uses its LEDs for feedback instead.

| Folder | What it is |
|---|---|
| [`M5DialStarter/`](M5DialStarter) | The Dial firmware (Arduino, ESP32-S3) |
| [`ESP32Companion/`](ESP32Companion) | The Windows tray app the Dial talks to over USB ([protocol](ESP32Companion/docs/PROTOCOL.md)) |
| [`PagerServer/`](PagerServer) | The tiny relay that passes "wanna play?" pages between friends' Dials |
| [`DogPixel/`](DogPixel) | The dog art and the script that turns it into animation frames |
| [`web/`](web) | The browser installer for first-time flashing |

## For friends: getting one running

1. Open the web installer (this repository's GitHub Pages site) in Chrome or Edge, plug in the
   Dial and press **Install**.
2. Download `ESP32Companion.exe` from the latest release and run it. It lives in the system tray.
3. Right-click the tray icon → **Settings** to add your Wi-Fi, city (for weather) and your
   Launch-menu shortcuts (Overwatch, Discord and Chrome to start with).

After that both the app and the Dial keep themselves up to date from the releases here.

### Giving a Dial away ready to page

The pager's server, group code and name are saved on the Dial itself, and an app with those
fields empty leaves them alone. So set a Dial up on your own PC before you give it away: plug it
in, open Settings → Pager, fill in the server and group code (they're probably there already),
set **This dial's name** to your friend's name, and Save. Their own copy of the app (with nothing
in those fields) keeps what you set, and the codes never have to go into this public repository.

## The Dial

Swipe left or right to switch menus; turn the knob and press it to use one.

| Menu | Knob | Press |
|---|---|---|
| Clock | — | — (time and weather; works with the PC off) |
| Volume | PC volume | mute |
| Mic | mic level | mute the mic ("MIC OFF" shows in every menu) |
| Media | next / previous track | play / pause |
| Launch | pick a shortcut | open it |
| Page | scroll who's online | page your group "wanna play?" |
| Score | pick win / loss | log it |
| Winter | change pose | Winter wags |

Hold the button to open the app's Settings; tap the screen and the dog wags. Switch screens you
don't use off in Settings → Winter & Dial. A page from a friend takes over the whole screen whatever
menu is up: press to answer "I'm in"; swipe, tap or turn the knob for "not now". The PC chimes
too (Settings → Pager), so you hear it from the next room.

The **Page** screen lists your group instead of showing Winter: everyone online, and for the
latest page (15 minutes) who sent it (gold), who's in (green), who said not now (red) and whose
dial it reached but who hasn't answered (a cyan ring). Turn the knob to scroll. The card sums it
up ("2 in · 1 out", "4 got it · 2m ago"). The list needs the pager server from 1.4.8 or later.

**Score** keeps tonight's wins and losses on the dial itself: turn one click right and press to log
a win, one click left for a loss. A win gets a "VICTORY!" screen with confetti (and a rainbow on the
CrowPanel's LEDs), a loss gets Winter napping under a rain cloud. The ring shows the share you've
won, the card your streak. Two clicks right is undo, two clicks left is reset (press twice). The
tally stays until you reset it, through restarts and updates.

The CrowPanel's five RGB LEDs (along its bottom edge) are its notification lights, since it has no
speaker; they stay off unless something needs you. Green chasing while a friend's "wanna play?"
page is up, a short gold flash when a friend answers "I'm in", a rainbow for a logged win and a
dim red glow for a loss, a slow dim amber breathe for a page
you missed (until you next touch the dial), and a blue bar filling up while an update installs.
Since the board can't click or buzz, turning the knob steps a soft light one LED along per click, in the current screen's colour, and pressing it gives a brief dim blink. Switch them off or set their brightness in Settings →
Winter & Dial → LEDs (sent as `ledOn` / `ledBright`); in quiet hours they're dimmed. The M5 Dial has
no LEDs.

## Releasing

Bump `FW_VERSION` in `M5DialStarter/M5DialStarter.ino` and `<Version>` in
`ESP32Companion/ESP32Companion.csproj` to the same number, commit, and push a tag `vX.Y.Z`. The
[release workflow](.github/workflows/release.yml) builds both, publishes the release, and updates
the web installer. Auto-update and the web installer need the repository to be public, and
GitHub Pages set to deploy from GitHub Actions.

## Building locally

- Firmware: Arduino IDE or `arduino-cli` with the esp32 core 3.3.12 and the M5Dial library, board
  **ESP32S3 Dev Module** with **Flash Size 8MB**, **Partition Scheme "8M with spiffs"** (two app
  slots, needed for updates), **USB CDC On Boot: Enabled** and PSRAM disabled — one build for both
  boards: `esp32:esp32:esp32s3:FlashSize=8M,PartitionScheme=default_8MB,CDCOnBoot=cdc,USBMode=hwcdc`.
- App: .NET 8 SDK, `dotnet publish ESP32Companion -c Release -o publish`.

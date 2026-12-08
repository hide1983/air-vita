# AirVita

[Français](README.md) · **English**

[☕ Support the project](https://buymeacoffee.com/hide1983)

PS Vita homebrew (firmware 3.60, HENkaku / Enso, taiHEN) that:

- shows up on the Mac as an **AirPlay display** (Control Center → Screen Mirroring), with sound;
- sends the Vita's buttons to the Mac as a **controller**, over Wi-Fi to the **AirVita Pad** adapter (ESP32-S3 plugged into the Mac, seen as a wired PS4 controller);
- drives the Mac through the **Mac agent**: start mirroring, choose the mirrored screen, open / quit applications and put them full screen on the Vita;
- plays the Mac's games **remotely** with a built-in Moonlight client (Sunshine on the Mac), *experimental*.

The AirPlay part is a port of the UxPlay library (`uxplay_lib/`, with fixes for the Vita). H.264 video is decoded by the console's hardware decoder.

## Screenshots

| | |
|---|---|
| ![Menu (mirroring, controller, sound)](docs/screenshots/vita-menu.jpg) | ![Mac screen to mirror](docs/screenshots/vita-screens.jpg) |
| Menu (mirroring, controller, sound) | Mac screen to mirror |
| ![Move the mirroring to another AirPlay screen](docs/screenshots/vita-airplay.jpg) | ![Favorite Mac apps](docs/screenshots/vita-apps.jpg) |
| Move the mirroring to another AirPlay screen | Favorite Mac apps |
| ![Open apps: show full screen on the Vita](docs/screenshots/vita-apps-open.jpg) | ![Open apps: quit](docs/screenshots/vita-apps-quit.jpg) |
| Open apps: show full screen on the Vita | Open apps: quit |
| ![Remote play (Sunshine + built-in Moonlight)](docs/screenshots/vita-remote-play.jpg) | ![A Mac game streamed to the Vita](docs/screenshots/vita-remote-play-menu.jpg) |
| Remote play (Sunshine + built-in Moonlight) | A Mac game streamed to the Vita |

## Minimum requirements

| For | You need |
|---|---|
| **PS Vita** | a PS Vita (1000 or 2000 model) on firmware **3.60 to 3.74** with **HENkaku / Ensō or h-encore**, **taiHEN** and **VitaShell** (its FTP server is used for the installation) |
| **Mac** | **macOS 13 Ventura** or later, Apple Silicon or Intel, on the **same network** as the Vita |
| **Mac agent** | the **Accessibility** permission (System Settings > Privacy & Security), given once |
| **Controller** | the **AirVita Pad** adapter: an **ESP32-S3 board with native USB** (DevKitC-1, ESP32-S3-Zero, XIAO ESP32S3…, for example [this ESP32-S3 Mini](https://amzn.eu/d/0eFrbOGb)) and a **2.4 GHz** Wi-Fi (Wi-Fi 7 router: turn 802.11be off) |
| **Remote play** (optional, experimental) | [Sunshine](https://github.com/LizardByte/Sunshine) on the Mac; away from home, a router that forwards the ports (or UPnP) |
| **Building it yourself** | [VitaSDK](https://vitasdk.org), Apple developer tools, cmake, about 2 GB free (ESP32 firmware included): `make_release.sh` installs what is missing |

## Language

AirVita, the Mac agent and the installer are available in **French** and **English**, and the language can be changed at any time:

- **on the Vita**: **FR | EN** button at the top of the menu (next to the title). The choice is kept in `config.txt` (`lang=fr` or `lang=en`) and sent to the agent: its answers (messages shown on the Vita) follow the Vita's language;
- **in the installer**: **Français | English** picker at the bottom of the left column. It also sets the Vita's language (sent with the settings) and the language of the agent's windows on the Mac (`lang.txt` in `~/Library/Application Support/AirVita`);
- **scripts** (`install.sh`, `make_release.sh`): macOS language, or `AIRVITA_LANG=fr` / `AIRVITA_LANG=en`.

## What works

- Video: up to 1920×1088 and 60 fps announced to the Mac (960×544 and 60 fps by default).
- Sound: AAC-ELD while mirroring, ALAC in audio-only AirPlay, decoded by ffmpeg. On the Mac, pick the Vita's screen as the sound output if needed.
- Controller: buttons, D-pad, sticks, L/R, Select/Start. The rear touchpad is ZL/ZR (top) and L3/R3 (bottom). HOME and CAPTURE are in the touch menu.
- No Bluetooth: on the Vita, Wi-Fi and Bluetooth share one 2.4 GHz radio, and the mirroring's Wi-Fi takes it away from Bluetooth for seconds at a time (buttons lost, link cut). The Bluetooth controller of versions 1.03 and earlier was removed in 1.04; the installer takes its plugin off the Vita.

## Installation

The easiest way: the **AirVita Installer** (see [installer/README.en.md](installer/README.en.md)), which installs everything without the Terminal.

### Building (on the Mac)

[VitaSDK](https://vitasdk.org) and these packages are needed (`make_release.sh` installs them by itself when missing, and even offers to install VitaSDK):

```sh
vdpm install taihen zlib libpng libvita2d openssl-1.1.1 curl expat   # not the "openssl" package (1.0.2, conflicts)
vdpm install lame mpg123 ffmpeg                               # sound and Moonlight client
```

Everything at once (plugin, AirVita, Moonlight plugin, ESP32-S3 firmware, agent, installer):

```sh
cd ~/airplayvita/AirVita/installer
bash make_release.sh
```

Or one by one:

```sh
# the application
cd ~/airplayvita/AirVita && cmake -S . -B build && cmake --build build
# the Mac agent
cd ~/airplayvita/AirVita/mac-agent && ./install.sh
```

The VPK `build/airvita.vpk` is installed with VitaShell. The adapter's firmware: see [esp32-pad/README.en.md](esp32-pad/README.en.md).

## Use

1. Start AirVita: the menu shows the AirPlay name, the IP address, the controller and sound status.
2. Mirroring: touch **START MIRRORING** (the Mac agent starts it), or on the Mac: Control Center → **Screen Mirroring** → "PS Vita".
3. Controller: plug the AirVita Pad adapter into the Mac; AirVita finds it by itself, on the router as on the board's Wi-Fi (touch the **Wi-Fi adapter** tile to search again).
4. No router: on the Vita, join the board's Wi-Fi (chosen in the installer). Mirroring then goes through the board, plugged into the Mac.
4. Touch the front screen to show or hide the menu.
5. Hold **SELECT + START** for 2 seconds to quit.

Menu tiles: Home / PS, Capture, L / ZL and R / ZR (swap), Wi-Fi adapter, Mac apps, Remote play, Start mirroring / Hide. At the top: **FR | EN**; under the title, the **Wi-Fi bar** (the Vita's network and address; touching it opens the Wi-Fi Settings to move between the router and the board's Wi-Fi) and the **"Fast · 60" / "Sharp · 30"** button (frames per second asked from the Mac: at 30, twice as much data per picture, sharper when the bitrate is low, a little more delay). In the status card: **Mac screen**.

## Settings: `ux0:data/AirVita/config.txt`

```
name=PS Vita          # name of the AirPlay display
width=960             # size announced to the Mac (up to 1920×1088)
height=544
fps=60                # 60 or 30 ("Fast · 60 / Sharp · 30" button)
pull=1
audio=1               # 0: sound stays on the Mac
audio_buffer=120      # audio buffer in ms (20 to 500): smaller = less delay
lang=en               # fr or en (FR | EN button of the menu)
swap_l=0              # 1: swap L and ZL
swap_r=0              # 1: swap R and ZR
pad_ip=               # fixed adapter address (leave empty: it has two, router and own Wi-Fi)
wifi_uri=             # page opened by the Wi-Fi bar (settings_dlg:wifi by default)
mac_ip=               # Mac address if the search fails
app_fullscreen=1      # 0: do not put opened applications full screen
auto_mirror=0         # 1: start mirroring when AirVita opens
```

## Controller over Wi-Fi (the Mac or the ESP32-S3 adapter)

The Vita sends its buttons over Wi-Fi, either:

- **to the Mac itself** (1.09): `AirVita Pad.app`, installed with the agent, creates a virtual PS4 controller (same protocol as the adapter, the Vita sees it as "<Mac> (Mac)"). It uses the **Virtual HID** authorization Apple granted the project (`com.apple.developer.hid.virtual.device`, Developer ID provisioning profile of `com.airvita.vpad`): nothing to turn off on the Mac. To turn it off: `off` in `~/Library/Application Support/AirVita/virtualpad.txt`;
- **to a small ESP32-S3 adapter** plugged into the Mac, which shows up as a wired PS4 controller. See [esp32-pad/README.en.md](esp32-pad/README.en.md); the installer programs the board. It is still needed for the no-router mode; when it is plugged in, the Mac's virtual controller stays silent and lets it answer.

## Opening Mac applications from the Vita

A small program, `airvita-agent`, runs on the Mac and waits for AirVita's requests on the local network (ports 47800 TCP and 47801 UDP).

1. Install it with the installer (Mac step), or by hand: `cd ~/airplayvita/AirVita/mac-agent && ./install.sh`. It starts right away, then at each login.
2. Choose the applications: in the installer (Mac step > "Choose the applications…"), click their icons, 12 at most. You can also edit `~/Library/Application Support/AirVita/apps.txt`: one per line, `.app` file name without ".app" (`Safari`, `Steam`…), full path, or `path|name shown on the Vita`.
3. On the Vita: **MAC APPS**. The first time, the Mac shows an "AirVita" window: click **Allow**.
4. Touch an application to open it. The **MODE** button goes from OPEN to ON THE VITA (show an already open application full screen on the Vita), then QUIT. A green dot marks an open application.

### Open applications

The **Favorites | Open** switch at the top of the page goes from the favorites (`apps.txt`) to the **applications open** on the Mac (the ones in the Dock, 16 at most, in alphabetical order). In this list, **MODE** chooses between **ON THE VITA** (window moved to the Vita screen and put full screen) and **QUIT** (normal quit: the application may ask to save, on the Mac). The Finder does not quit.

### Starting mirroring from the Vita

While nothing is mirrored, AirVita looks for the agent on the network every 4 seconds and shows "… is ready". The **START MIRRORING** button then asks the Mac to start mirroring to the Vita. With `auto_mirror=1`, this happens by itself when AirVita starts.

macOS has no official command for this: the agent drives Control Center (Screen Mirroring > "PS Vita") with the Accessibility permission, as if you clicked. A macOS update can break this step; the agent log then lists what it found.

### Choosing the mirrored Mac screen

The **MAC SCREEN** button (in the menu's status card) opens the list of the Mac's screens:

- a **Mac screen** (built-in, external monitor…): the Vita mirrors that one;
- **SEPARATE DISPLAY**: the Vita becomes a screen of its own (extended desktop);
- **MAXIMUM SHARPNESS**: the other way round, the Mac's main screen copies the Vita, set to its best size (up to 1280×720); the Mac draws straight at the size it sends, nothing is shrunk twice (the Mac's screen is coarser meanwhile);
- **MAC SETTING**: AirVita changes nothing any more, macOS decides.

The green dot shows what the Vita displays right now. The choice is applied right away if mirroring is running, and the agent keeps it (`screen.txt` in `~/Library/Application Support/AirVita`) to apply it again after each **START MIRRORING**. The agent uses CoreGraphics (the same setting as "Mirror" in System Settings > Displays), with no extra permission.

### Moving the mirroring to another AirPlay screen

On the **MAC SCREEN** page, the **OTHER AIRPLAY** button lists the AirPlay screens the Mac sees (Apple TV, AirPlay TV, another Vita…), as in Control Center > Screen Mirroring. Touching a screen sends the mirroring there instead of the Vita (the agent ticks that screen, then unticks the Vita); touching **This Vita** brings it back to the Vita, with the Mac screen chosen above. The screen being mirrored is colored, with a green dot. To make the list, the agent opens Control Center for a few seconds on the Mac.

While the mirroring is on another screen, the applications follow: in **MAC APPS**, OPEN (with `app_fullscreen=1`) and ON "…" move the application to that screen and put it full screen. If the other screen is a separate display, the window goes to it; if it mirrors a Mac screen, it goes to the screen it mirrors. The agent remembers that screen (`airplay_target.txt`) until the mirroring comes back to the Vita (**This Vita** or **START MIRRORING**).

### Full screen on the Vita

In OPEN mode, the application is also moved to the Vita screen and put full screen (`app_fullscreen=0` to stop that).

- If the Mac uses the Vita as a **separate display**, the window is moved to the screen whose name contains the Vita's name ("PS Vita"), then put full screen.
- While **mirroring**, the window goes to the mirrored screen (the main one, or the one chosen with MAC SCREEN) and is put full screen.
- `airvita-agent` needs the **Accessibility** permission (System Settings > Privacy & Security > Accessibility). After each `install.sh`, remove it from this list and add it again.
- Some games handle their own full screen and cannot be moved: set the screen in the game's options then.

Only the applications of `apps.txt` can be opened or quit, and only by an approved Vita (list in `tokens.txt`, same folder; deleting this file removes all approvals).

macOS may ask: to accept incoming connections for `airvita-agent` (firewall), local network access, and the first time an application is quit, to allow `airvita-agent` to control it. Answer yes.

Log: `~/Library/Logs/airvita-agent.log`. Uninstall: `./uninstall.sh`.

The Vita finds the Mac through the AirPlay connection; without mirroring, it looks for it on the network. The address can also be forced with `mac_ip=`.

## Remote play (Moonlight + Sunshine)

> **Experimental.** Remote play through Sunshine is still at an early stage: pairing, picture, sound or buttons may not work on every setup. Bug reports are welcome (GitHub issues, with `ux0:data/AirVita/log.txt`).

AirPlay mirroring only works on the home network (the Mac connects to the Vita). To play the Mac's games, at home or elsewhere (4G, another Wi-Fi):

- **Picture and sound**: [Sunshine](https://github.com/LizardByte/Sunshine) on the Mac, Moonlight client **built into AirVita** (`src/moonlight.c`, with [moonlight-common-c](https://github.com/moonlight-stream/moonlight-common-c) and the `libgamestream` of [moonlight-embedded](https://github.com/moonlight-stream/moonlight-embedded) in `third_party/`). The Vita connects to the Mac: away from home, forward Sunshine's ports on the router to the Mac (TCP 47984, 47989, 48010; UDP 47998-48000, 48002, 48010), or let Sunshine open them (UPnP).
- **On the Vita**: the **Remote play** tile. Choose **Home** (the Mac found by the agent) or **Internet** (`remote_pad_host`), pair with the code shown, list of Sunshine's games, then the game full screen: video through the same hardware decoder as AirPlay, Opus sound through ffmpeg, the screen is a mouse (slide, touch = click, two fingers = right click). SELECT + START (2 s) goes back to AirVita (the game keeps running on the Mac; "Quit the game" stops it). The "Moonlight app" button opens the separate application, as a fallback.
- **Buttons**: Sunshine cannot create a controller on macOS. The buttons go through the Mac's virtual controller (`AirVita Pad.app`) or the ESP32-S3 adapter; remotely, forward UDP port 47820 to the Mac or to the adapter. With the separate Moonlight application, the `remote-pad/` plugin (`airvita_remote_pad.suprx`, taiHEN sections `*XYZZ00002` and `*VMOON0001`) sends the buttons to the adapter; remotely it sends them to `remote_pad_host:remote_pad_port` (UDP port forwarded by the router to the adapter).
- **Automatic pairing**: at home, AirVita asks the agent (`SUNPIN`) to type the code into Sunshine through its API (`https://localhost:47990/api/pin`), with the Sunshine login saved by the installer in `~/Library/Application Support/AirVita/sunshine.netrc`.
- **Building**: `vdpm curl expat` is needed (besides ffmpeg). Without them, AirVita builds without the built-in client and the page says so.

The installer ("Remote" step) installs Sunshine (link), the chosen Moonlight applications ([Vita Moonlight](https://github.com/xyzz/vita-moonlight) `XYZZ00002`, [VitaMoon](https://github.com/LouisF37/VitaMoon) `VMOON0001`), the picture quality, the controller plugin, `upnp = enabled` in `~/.config/sunshine/sunshine.conf` and these settings:

```
remote_pad_host=home.ddns.net     # router IP address or dynamic DNS name (empty = home only)
remote_pad_port=47820             # UDP port forwarded to the adapter
remote_pad=1                      # 0 to turn the plugin off
moonlight_titleid=XYZZ00002       # fallback Moonlight application (VMOON0001 for VitaMoon)
stream_fps=60                     # built-in client: 30 or 60 fps (960×544)
stream_bitrate=8000               # kb/s at home
stream_bitrate_internet=3000      # kb/s over the Internet
stream_gamepad=0                  # 1: also send the buttons to Sunshine (no effect on macOS today)
```

Built-in client keys: `ux0:data/AirVita/moonlight/` (created the first time, up to a minute). Plugin log: `ux0:data/AirVita/remote_pad.log`.

## Troubleshooting

The log is in `ux0:data/AirVita/log.txt` (on the Vita) and `~/Library/Logs/airvita-agent.log` (on the Mac). Send them with a description of the problem.

**Error C2-12828-1 when starting AirVita** — the application crashed. Turn on **Enable unsafe homebrew** in Settings > HENkaku Settings (AirVita needs it, and since version 01.03 it says so instead of crashing), disable your other plugins for a test, and check that the memory card has free space. If it still crashes, send `log.txt` and the `ux0:data/psp2core-….psp2dmp` file named in the error.

## Licenses

- `uxplay_lib/`: UxPlay code (GPL-3.0 / LGPL-2.1 depending on the file, see `uxplay_lib/LICENSE.UxPlay`), modified for the Vita.
- `compat/plist.c`: replaces libplist (LGPL-2.1+).
- `third_party/moonlight-common-c` (GPL-3.0) and `third_party/libgamestream` (GPL-3.0, moonlight-embedded), see their `README.AirVita`.
- `sce_gap.ld`: from juanjsebgarcia/vita-moonlight (GPL-3.0).
- `src/touch_map.h`: from vita-ns-controller, MIT license (kyokuheishin), notice in the file.
- The rest of AirVita: GPL-3.0-or-later.

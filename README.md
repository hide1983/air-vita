# AirVita

[Français](README.fr.md) · **English**

[☕ Support the project](https://buymeacoffee.com/hide1983)

PS Vita homebrew that turns the console into an **AirPlay display for the Mac** (screen mirroring with sound) and a **controller** for the Mac's games.

- **Screen mirroring**: the Vita shows up as an AirPlay display ("PS Vita") in the Mac's Control Center. H.264 video decoded by the Vita's chip, AAC-ELD / ALAC sound. From the Vita, choose which Mac screen is mirrored, or make it a separate display.
- **Controller**: over Bluetooth (the Vita shows up as a PS4 controller or Pro Controller), or over Wi-Fi with the **AirVita Pad** adapter (ESP32-S3 plugged into the Mac, seen as a wired PS4 controller).
- **Driving the Mac from the Vita** (Mac agent): start mirroring, open / quit applications, show them full screen on the Vita.
- **Remote play** (*experimental*): Moonlight client built into AirVita, with Sunshine on the Mac (at home or over the Internet).
- **AirVita Installer**: Mac application that installs everything without technical knowledge, including programming the ESP32-S3 adapter.
- **French and English**: AirVita (FR | EN button of the menu), the agent and the installer (picker at the bottom left) switch language at any time.

Tested on a PS Vita with firmware 3.60 (HENkaku / Enso, taiHEN, VitaShell) and a recent macOS.

## Screenshots

| | |
|---|---|
| ![Menu (mirroring, controller, sound)](AirVita/docs/screenshots/vita-menu.jpg) | ![Mac screen to mirror](AirVita/docs/screenshots/vita-screens.jpg) |
| Menu (mirroring, controller, sound) | Mac screen to mirror |
| ![Move the mirroring to another AirPlay screen](AirVita/docs/screenshots/vita-airplay.jpg) | ![Favorite Mac apps](AirVita/docs/screenshots/vita-apps.jpg) |
| Move the mirroring to another AirPlay screen | Favorite Mac apps |
| ![Open apps: show full screen on the Vita](AirVita/docs/screenshots/vita-apps-open.jpg) | ![Open apps: quit](AirVita/docs/screenshots/vita-apps-quit.jpg) |
| Open apps: show full screen on the Vita | Open apps: quit |
| ![Remote play (Sunshine + built-in Moonlight)](AirVita/docs/screenshots/vita-remote-play.jpg) | ![A Mac game streamed to the Vita](AirVita/docs/screenshots/vita-remote-play-menu.jpg) |
| Remote play (Sunshine + built-in Moonlight) | A Mac game streamed to the Vita |

## Minimum requirements

| For | You need |
|---|---|
| **PS Vita** | a PS Vita (1000 or 2000 model) on firmware **3.60 to 3.74** with **HENkaku / Ensō or h-encore**, **taiHEN** and **VitaShell** (its FTP server is used for the installation) |
| **Bluetooth controller** | firmware **3.60** only (the kernel plugin does not start on other versions); otherwise, the Wi-Fi adapter |
| **Mac** | **macOS 13 Ventura** or later, Apple Silicon or Intel, on the **same network** as the Vita |
| **Mac agent** | the **Accessibility** permission (System Settings > Privacy & Security), given once |
| **Wi-Fi adapter** (optional) | an **ESP32-S3 board with native USB** (DevKitC-1, ESP32-S3-Zero, XIAO ESP32S3…, for example [this ESP32-S3 Mini](https://amzn.eu/d/0eFrbOGb)) and a **2.4 GHz** Wi-Fi (Wi-Fi 7 router: turn 802.11be off) |
| **Remote play** (optional, experimental) | [Sunshine](https://github.com/LizardByte/Sunshine) on the Mac; away from home, a router that forwards the ports (or UPnP) |
| **Building it yourself** | [VitaSDK](https://vitasdk.org), Apple developer tools, cmake, about 2 GB free (ESP32 firmware included): `make_release.sh` installs what is missing |

## Repository content

| Folder | Role |
|---|---|
| [`AirVita/`](AirVita/README.en.md) | the Vita application (AirPlay receiver, sound, controller, menu, Moonlight client) |
| [`AirVita/mac-agent/`](AirVita/mac-agent) | the Mac agent (applications, full screen, starting mirroring, screen choice) |
| [`AirVita/esp32-pad/`](AirVita/esp32-pad/README.en.md) | firmware of the Wi-Fi controller adapter (ESP32-S3) |
| [`AirVita/remote-pad/`](AirVita/remote-pad) | controller plugin for the separate Moonlight application |
| [`AirVita/installer/`](AirVita/installer/README.en.md) | the Mac installer and the script that makes the version to distribute |
| [`vita-ns-controller/`](vita-ns-controller/README.md) | the Bluetooth controller kernel plugin (modified version, see below) |

## Quick install

**For everyone**: download the "Installer AirVita" app (*Releases* tab) and follow its steps.

**To build** (VitaSDK, Apple developer tools):

```sh
cd AirVita/installer
bash make_release.sh      # builds the plugin, AirVita, the agent, the ESP32-S3 firmware and the installer
```

Or one by one: see [`AirVita/README.en.md`](AirVita/README.en.md).

## Support the project

AirVita is free and open source. To support its development: [☕ buymeacoffee.com/hide1983](https://buymeacoffee.com/hide1983)

## Licenses and code origin

- **AirVita**: GPL-3.0 (see [`LICENSE`](LICENSE)). It contains a modified copy of the AirPlay library of [UxPlay](https://github.com/FDH2/UxPlay) (GPL-3.0) in `AirVita/uxplay_lib/`, as well as [moonlight-common-c](https://github.com/moonlight-stream/moonlight-common-c) and the `libgamestream` of [moonlight-embedded](https://github.com/moonlight-stream/moonlight-embedded) (GPL-3.0) in `AirVita/third_party/`.
- **vita-ns-controller**: MIT license ([`vita-ns-controller/LICENSE`](vita-ns-controller/LICENSE)), based on [kyokuheishin/vita-ns-controller](https://github.com/kyokuheishin/vita-ns-controller). Changes: Bluetooth DualShock 4 emulation (`protocol/ds4.c`), kernel-side button reading, AirVita support, reconnection delays and timestamped log.

Not affiliated with Sony or Apple. PlayStation, PS Vita and DualShock are trademarks of Sony Interactive Entertainment; AirPlay and macOS are trademarks of Apple.

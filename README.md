# AirVita

[Français](README.fr.md) · **English**

[☕ Support the project](https://buymeacoffee.com/hide1983)

PS Vita homebrew that turns the console into an **AirPlay display for the Mac** (screen mirroring with sound) and a **controller** for the Mac's games.

- **Screen mirroring**: the Vita shows up as an AirPlay display ("PS Vita") in the Mac's Control Center. H.264 video decoded by the Vita's chip, AAC-ELD / ALAC sound. From the Vita, choose which Mac screen is mirrored, make it a separate display, or pick **maximum sharpness** (the Mac draws at the Vita's size). The **"Fast · 60 / Sharp · 30"** button chooses between smoothness and sharpness when the bitrate is low.
- **Controller**: over Wi-Fi, with **the Mac itself** as a virtual PS4 controller (1.09, Apple's Virtual HID authorization: no extra hardware), or with the **AirVita Pad** adapter (ESP32-S3 plugged into the Mac, seen as a wired PS4 controller; needed for the no-router mode). The Vita's Bluetooth is not used: it shares the console's only 2.4 GHz radio with the Wi-Fi of the mirroring, which takes it away for seconds at a time (Bluetooth controller removed in 1.04).
- **No router, travelling** (1.05): the adapter has its **own Wi-Fi** and is also a **USB network card** for the Mac, on the same plug; mirroring and the controller then go through it, with no router and nothing to set on the Mac. At home, it also joins the router. In AirVita, the **Wi-Fi bar** under the title moves the Vita from one network to the other.
- **Driving the Mac from the Vita** (Mac agent): start mirroring, open / quit applications, show them full screen on the Vita.
- **Remote play** (*experimental*): Moonlight client built into AirVita, with Sunshine on the Mac (at home or over the Internet).
- **AirVita Installer**: Mac application that installs everything without technical knowledge, including programming the ESP32-S3 adapter.
- **Windows** (*new, not yet tested on real hardware*): the AirVita Assistant installs AirVita on the Vita, programs the adapter and sets up PC games through Sunshine. No AirPlay mirroring of the PC (Windows cannot send AirPlay). See [`AirVita/installer-windows/`](AirVita/installer-windows/README.en.md).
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
| **Mac** | **macOS 13 Ventura** or later, Apple Silicon or Intel, on the **same network** as the Vita, or linked to the adapter (no router: leave **Internet Sharing** off for it) |
| **Mac agent** | the **Accessibility** permission (System Settings > Privacy & Security), given once |
| **Controller** | the **AirVita Pad** adapter: an **ESP32-S3 board with native USB** (DevKitC-1, ESP32-S3-Zero, XIAO ESP32S3…, for example [this ESP32-S3 Mini](https://amzn.eu/d/0eFrbOGb)); at home, a **2.4 GHz** Wi-Fi (Wi-Fi 7 router: turn 802.11be off); with no router, nothing else |
| **Remote play** (optional, experimental) | [Sunshine](https://github.com/LizardByte/Sunshine) on the Mac; away from home, a router that forwards the ports (or UPnP) |
| **Building it yourself** | [VitaSDK](https://vitasdk.org), Apple developer tools, cmake, about 2 GB free: `make_release.sh` installs what is missing. The ESP32-S3 firmware is rebuilt when [ESP-IDF 5.3](https://docs.espressif.com/projects/esp-idf/) is installed, otherwise the repository's prebuilt image is used |

## Security

AirVita is open source (GPL-3.0): everything that runs on the Vita and the Mac is built from this repository. No scan can prove that a program is free of malware, so here is what each part does, and how to check what you download.

**What each part does**

| Part | Runs | Access |
|---|---|---|
| AirVita (`AirVita.vpk`) | Vita app | local network only: AirPlay receiver, Mac agent, Wi-Fi adapter, Sunshine (remote play); the Wi-Fi bar only opens the Wi-Fi page of the Vita's Settings |
| AirVita Pad adapter | ESP32-S3 plugged into the Mac | USB controller, USB network card and own Wi-Fi (WPA2, password chosen in the installer); links only the Mac and the devices on its Wi-Fi, no Internet access; hands out 192.168.77.x addresses; answers only the first paired Vita; log sent to the Mac only (UDP 47822) |
| `airvita_remote_pad.suprx` | Vita user plugin, loaded **only** in the Moonlight apps | sends the buttons to the Wi-Fi adapter |
| Mac agent (`airvita-agent`) | LaunchAgent, your user account | TCP 47800 / UDP 47801 on the local network; opens or quits **only** the apps of `apps.txt`, **only** for a Vita you approved (pairing code shown on the Mac and the Vita, then HMAC-SHA256 challenge at each connection); menu bar icon to forget a Vita; the **Accessibility** permission is used to move windows and click Control Center's Screen Mirroring |
| Installer | Mac app | VitaShell FTP, the agent, the ESP32-S3 over USB; it downloads only the Moonlight apps you tick (from their GitHub releases) and, if you ask for it, your public IP address (api.ipify.org) |

No telemetry, no account, no data sent anywhere else. Files on the Mac: `~/Library/Application Support/AirVita/` and `~/Library/LaunchAgents/com.airvita.agent.plist`; uninstall with `AirVita/mac-agent/uninstall.sh`.

**Code scanning** — GitHub CodeQL scans the source; results are public in the [Security tab](https://github.com/hide1983/air-vita/security/code-scanning).

**Checking a download** — release files are built by [GitHub Actions](https://github.com/hide1983/air-vita/actions/workflows/release.yml) from the release's source, with a signed build provenance attestation and `SHA256SUMS.txt`:

```sh
gh attestation verify Installer-AirVita-01.09.zip -R hide1983/air-vita   # built from this repository?
shasum -a 256 -c SHA256SUMS.txt                                      # file unchanged?
```

Each release also links its [VirusTotal](https://www.virustotal.com) reports. A Vita plugin or an app not signed by Apple can trigger a false alarm in one or two antivirus engines.

| v1.01 file | VirusTotal |
|---|---|
| `Installer-AirVita-01.01.zip` | [report](https://www.virustotal.com/gui/file/0919a2d566243b587e5aacc4bc7af0d736deac4c1f8ab7cccbd42044918df565) |
| `AirVita.vpk` | [report](https://www.virustotal.com/gui/file/7d46f5d72f2fc107f5e0ea1e5b9df58807a728ad92e4eff33a88eeda2fd120ec) |
| `vita_ns_controller.skprx` | [report](https://www.virustotal.com/gui/file/e78c7d5c39bba8686354ae2e7afddb74a4b93bf422e88ee33013fdefabdb603a) |
| `airvita_remote_pad.suprx` | [report](https://www.virustotal.com/gui/file/08ec339fde4dfcd1f27576758c6acda27a5f59553e074d79f0108dd628817276) |

## What's new in 1.09

- **The Mac is the controller, no extra hardware**: Apple granted AirVita the *Virtual HID* authorization. The installer now puts `AirVita Pad.app` next to the agent: the Mac creates a virtual PS4 controller fed by the Vita over Wi-Fi (same protocol and secure pairing as the adapter), with SIP and the Mac's security left on. The Vita finds it as "<your Mac> (Mac)". The ESP32-S3 adapter stays useful for the no-router mode, and takes over when it is plugged in. *Tested on the author's Mac.*

## What's new in 1.08

- **Windows**: `AirVita-1.08-Windows-Setup.exe` installs the **AirVita Assistant** (French / English): installs AirVita on the Vita, programs the AirVita Pad adapter, sets up PC games through Sunshine (Sunshine's virtual controller on Windows: the Vita's buttons go straight into the game) and pairs the Vita with Sunshine. No mirroring of the PC's screen (Windows cannot send AirPlay). *Not yet tested on a real Windows PC.* Details: [`AirVita/installer-windows/`](AirVita/installer-windows/README.en.md).

## What's new in 1.07

- **iPad and iPhone mirroring**: the picture no longer freezes after the first frame (their long-term references are rewritten for the Vita's decoder), with the same low delay as the Mac.

## What's new in 1.06

- **Secure pairing**: the first time, the Mac and the Vita show the same 6-digit code to approve; afterwards each connection is checked with a shared key (HMAC-SHA256), and the controller packets are signed and protected against replay. Vitas with an older AirVita must be updated.
- **Menu bar icon** for the Mac agent: allowed Vitas, their pairing code, "Forget this Vita".
- **Allowed Vitas** in the installer, with a Remove button.
- **Signed installer**: Developer ID signature and Apple notarization, so macOS opens it without warning.

## What's new in 1.05

- **No-router mode**: the adapter also becomes a USB network card and creates its own Wi-Fi; mirroring and the controller go through it. It joins the router at the same time, and the controller answers on both networks.
- **Wi-Fi bar** in AirVita: the Vita's network and address, the Wi-Fi Settings one touch away, network changes followed automatically.
- **"Fast · 60 / Sharp · 30"**: at 30 frames per second, each picture gets twice as much data.
- **Less delay**: the Vita's decoder holds 4 pictures instead of 7.
- **Maximum sharpness** (Mac screen page): the Mac's screen copies the Vita at its size.
- **Installer**: new adapter firmware, router Wi-Fi optional, the board's own Wi-Fi settings, board log over USB.

Details: [`AirVita/esp32-pad/README.en.md`](AirVita/esp32-pad/README.en.md).

## Repository content

| Folder | Role |
|---|---|
| [`AirVita/`](AirVita/README.en.md) | the Vita application (AirPlay receiver, sound, controller, menu, Moonlight client) |
| [`AirVita/mac-agent/`](AirVita/mac-agent) | the Mac agent (applications, full screen, starting mirroring, screen choice) |
| [`AirVita/esp32-pad/`](AirVita/esp32-pad/README.en.md) | firmware of the AirVita Pad adapter (ESP32-S3: controller, network card, own Wi-Fi) |
| [`AirVita/remote-pad/`](AirVita/remote-pad) | controller plugin for the separate Moonlight application |
| [`AirVita/installer/`](AirVita/installer/README.en.md) | the Mac installer and the script that makes the version to distribute |
| [`AirVita/installer-windows/`](AirVita/installer-windows/README.en.md) | the Windows assistant and its setup program |

## Quick install

**For everyone**: download the "Installer AirVita" app (*Releases* tab) and follow its steps. On Windows: `AirVita-<version>-Windows-Setup.exe`, then the "AirVita Assistant".

**To build** (VitaSDK, Apple developer tools):

```sh
cd AirVita/installer
bash make_release.sh      # builds AirVita, the Moonlight plugin, the agent, the ESP32-S3 firmware and the installer
```

Or one by one: see [`AirVita/README.en.md`](AirVita/README.en.md).

## Support the project

AirVita is free and open source. To support its development: [☕ buymeacoffee.com/hide1983](https://buymeacoffee.com/hide1983)

## Licenses and code origin

- **AirVita**: GPL-3.0 (see [`LICENSE`](LICENSE)). It contains a modified copy of the AirPlay library of [UxPlay](https://github.com/FDH2/UxPlay) (GPL-3.0) in `AirVita/uxplay_lib/`, as well as [moonlight-common-c](https://github.com/moonlight-stream/moonlight-common-c) and the `libgamestream` of [moonlight-embedded](https://github.com/moonlight-stream/moonlight-embedded) (GPL-3.0) in `AirVita/third_party/`.
- `AirVita/src/touch_map.h` (rear touch zones) comes from [kyokuheishin/vita-ns-controller](https://github.com/kyokuheishin/vita-ns-controller) (MIT license, notice in the file). Up to version 1.03, AirVita also shipped a modified copy of that Bluetooth controller kernel plugin; it was removed in 1.04, and the installer removes it from the Vita.

Not affiliated with Sony or Apple. PlayStation, PS Vita and DualShock are trademarks of Sony Interactive Entertainment; AirPlay and macOS are trademarks of Apple.

# AirVita Installer (Mac application)

[Français](README.md) · **English**

[☕ Support the project](https://buymeacoffee.com/hide1983)

An installer that does **everything** for the user:

- finds the PS Vita on the Wi-Fi (VitaShell's FTP server);
- sends and **installs AirVita** on the Vita (without leaving VitaShell, thanks to its "PROM" FTP command);
- removes the old **Bluetooth controller plugin** (versions 1.03 and earlier) from taiHEN's configuration if it is there (with a backup `config_avant_airvita.txt`), then deletes it;
- sends AirVita's **settings** (screen name, sound, automatic mirroring, language);
- installs and starts the **Mac agent**, and opens the right System Settings panel to allow it;
- programs the **AirVita Pad adapter** (ESP32-S3) plugged in over USB: controller + network card, the router's Wi-Fi and the board's own Wi-Fi (to play with no router); firmware + Wi-Fi settings, or the Wi-Fi settings only;
- prepares **remote play** (Sunshine, Moonlight, router ports), still experimental.

The user needs neither VitaSDK, nor the Terminal, nor an FTP client: everything is inside the application.

Requirements: macOS 13 Ventura or later, and a modded PS Vita with VitaShell (details on [the AirVita page](../README.en.md#minimum-requirements)).

**Language**: **Français | English** picker at the bottom of the left column, usable at any time. The first time, the installer takes the macOS language. The choice is also sent to the Vita (`lang=` in `config.txt`, with the settings) and to the Mac agent (`lang.txt`, for its windows). On the Vita, the **FR | EN** button of the menu changes AirVita's language at any time.

## Making the application (you, once per version)

The script starts with a **0/7 Dependencies** step that checks and installs what is missing:

- Apple's developer tools (it runs `xcode-select --install`, then asks you to run the script again once the installation is finished);
- `cmake`, with Homebrew if it is there (otherwise: links to https://brew.sh and https://cmake.org/download/);
- **VitaSDK** in `$VITASDK` (`/usr/local/vitasdk` by default): the script offers to install it with vdpm's official `bootstrap-vitasdk.sh` (it may ask for your password). If it cannot (refused, folder already there but incomplete, download failure), it stops and points to https://vitasdk.org;
- the VitaSDK packages: taihen, zlib, libpng, libvita2d, openssl-1.1.1, curl, expat, lame, mpg123, ffmpeg, installed with `vdpm` when missing. An old OpenSSL 1.0.2 is replaced by 1.1.1.

`DEPS=OFF bash make_release.sh` only checks, without installing anything.

```sh
cd ~/airplayvita/AirVita/installer
bash make_release.sh
```

The script builds the plugin, AirVita, the Moonlight plugin, the ESP32-S3 adapter firmware (built with ESP-IDF 5.3 when `IDF_PATH` is set, otherwise the prebuilt image `esp32-pad/adapter/prebuilt/airvita_pad.bin`; `esptool` comes from an Arduino ESP32 install if there is one, otherwise it is downloaded from Espressif into `installer/.tools`), the agent (Intel + Apple Silicon), the Mac's virtual controller `AirVita Pad.app` (see below) and the installer, then makes:

- `dist/Installer AirVita.app`
- `dist/Installer-AirVita-<version>.zip` ← the file to share

The script's messages follow the macOS language (`AIRVITA_LANG=fr` or `AIRVITA_LANG=en` to force it).

**Mac virtual controller (`AirVita Pad.app`)**: it is included only with a Developer ID certificate and the provisioning profile of the `com.airvita.vpad` identifier carrying Apple's Virtual HID authorization, placed in `mac-agent/airvita-vpad.provisionprofile` (or given by `VPAD_PROFILE`). That file is not in the repository; on GitHub Actions it comes from the `VPAD_PROVISION_PROFILE` secret (base64). The bundle goes into `Installer AirVita.app/Contents/Helpers/` and the installer copies it next to the agent. `VPAD=OFF` to leave it out, `VPAD=ON` without a profile for an ad hoc build (Macs with SIP off only).

Options: `DS4=OFF bash make_release.sh` for a "Pro Controller" plugin instead of a "PS4 controller", `KERNEL_INPUT=OFF` to turn the controller off outside AirVita, `PAD_FIRMWARE=OFF` to skip the adapter firmware (the "AirVita Pad adapter" step then says so).

## Use (anyone)

1. Unzip the .zip, drag **Installer AirVita** into Applications, open it.
2. Follow the steps: Vita (VitaShell, SELECT button, then "Install on the Vita"), Mac ("Install the agent", then allow it), Settings, Wi-Fi controller (if you have the adapter), Remote.
3. Restart the Vita and start AirVita.

### First launch: macOS warning

The application is not signed by a developer registered with Apple, so macOS blocks the first opening of a downloaded application:

- **macOS 15 and later**: open the application once (warning message), then System Settings > Privacy & Security > at the bottom, **Open Anyway**.
- **macOS 13–14**: right-click (or ctrl-click) the application > **Open** > Open.

Removing this warning would need signing and "notarizing" the application with an Apple Developer account ($99 a year).

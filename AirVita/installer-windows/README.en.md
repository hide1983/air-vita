# AirVita for Windows (installer)

[Français](README.md) · **English**

[☕ Support the project](https://buymeacoffee.com/hide1983)

A setup program `AirVita-<version>-Windows-Setup.exe` that puts the **AirVita Assistant** on the PC (Start menu + desktop, no administrator rights). The assistant does, with no command to type:

- **PS Vita**: finds the Vita on the Wi-Fi (VitaShell's FTP screen), sends and **installs AirVita** (VitaShell's "PROM" FTP command), removes the old **Bluetooth controller plugin** (1.03 and earlier, with a `config_avant_airvita.txt` backup), sends the **settings** (screen name, sound, language);
- **Wi-Fi controller**: programs the **AirVita Pad adapter** (ESP32-S3) plugged in over USB with `esptool` (included): full firmware or Wi-Fi settings only; router Wi-Fi found with `netsh wlan`, password saved in Windows; the board's own Wi-Fi (no router); finds the adapter on the network, then sets `pad=wifi` on the Vita; board log (UDP 47822);
- **PC games**: sets up AirVita's built-in Moonlight client for **Sunshine** on this PC (PC address at home, router address away, quality, `stream_gamepad=1`), turns on Sunshine's **UPnP** (asks for administrator permission, `sunshine.conf.avant-airvita` backup), **pairs** the Vita by typing its code into Sunshine (`/api/pin`), optionally installs the Vita Moonlight app (fallback).

**Language**: **Français | English** buttons at the bottom left, at any time; the first time, the language of Windows. The choice is also sent to the Vita (`lang=`).

Requirements: Windows 10 (64-bit) or 11, a modded PS Vita with VitaShell. Nothing else to install (the .NET runtime is inside the exe).

## Differences with the Mac version

| | Mac | Windows |
|---|---|---|
| Mirroring the computer's screen (AirPlay) | yes | **no**: Windows cannot send AirPlay. An iPhone / iPad can still mirror its screen to the Vita. |
| Agent (apps, full screen, start mirroring from the Vita) | yes | no |
| Controller (ESP32-S3 adapter) | yes | yes (wired PS4 controller, recognised by Windows) |
| Computer games on the Vita | Sunshine + built-in Moonlight, buttons through the adapter | Sunshine + built-in Moonlight, **buttons straight through Sunshine** (Sunshine's ViGEmBus virtual controller) |
| Sunshine pairing code | typed by the agent | typed by the assistant (step 5 of "PC games"), or by hand in Sunshine > PIN |

On Windows there is no agent to find the PC: the assistant writes its address in `mac_ip=` (the Moonlight client's "Home" address). If the PC's address changes (DHCP), run "Set up the Vita for PC games" again, or reserve the address on the router.

## Installed files

`%LOCALAPPDATA%\Programs\AirVita\`: `AirVitaAssistant.exe`, `AirVita.vpk`, `airvita_pad.bin` (adapter firmware), `esptool\esptool.exe` (Espressif, GPL-2.0), `LICENSE.txt`, `README.txt`, `Uninstall.exe`. Fields remembered by the assistant: `%APPDATA%\AirVita\assistant.json` (never a Wi-Fi or Sunshine password). Uninstall: Settings > Apps.

## Building the setup program

**With GitHub Actions (recommended)**:

- for each published release, `release.yml` (job `windows`) builds it from the macOS job's files and attaches it to the release, with `SHA256SUMS-windows.txt` and a provenance attestation;
- for a release already published: *Actions* tab > **Windows installer** > *Run workflow*, give the tag (`v1.08`), tick *attach* to add it to the release.

**By hand** (Windows, macOS or Linux, with the .NET 8 SDK and NSIS):

```powershell
# payload folder: AirVita.vpk + Installer-AirVita-<version>.zip of the same version (for the adapter firmware)
pwsh AirVita/installer-windows/build.ps1 -Payload payload
```

The script: version read from `AirVita/CMakeLists.txt`, `dotnet publish` (one self-contained exe, win-x64), adapter firmware taken from the macOS zip (else `esp32-pad/adapter/prebuilt/airvita_pad.bin`), `esptool` v4.8.1 downloaded from Espressif (same version as `make_release.sh`), then `makensis setup.nsi` → `dist/AirVita-<version>-Windows-Setup.exe` + `SHA256SUMS-windows.txt`.

The setup program is not signed (no Windows certificate): Windows SmartScreen may show "Windows protected your PC" → **More info** > **Run anyway**. Provenance can be checked with `gh attestation verify AirVita-<version>-Windows-Setup.exe -R hide1983/air-vita`.

## Sources

| File | Role |
|---|---|
| `src/MainForm.cs` | window and steps (Welcome, PS Vita, Wi-Fi controller, PC games, Done) |
| `src/VitaFtp.cs` | FTP client for ftpvita (PASV, STOR/RETR, PROM), finding the Vita, AirVita's and taiHEN's `config.txt` |
| `src/PadFlasher.cs` | adapter: `avcfg` sector (AVCFG02 + CRC-32), COM ports, esptool, UDP 47821 discovery, UDP 47822 log; Wi-Fi through `netsh wlan` |
| `src/Sunshine.cs` | Sunshine: UPnP (`--sunshine-upnp` run again as administrator), `/api/pin` pairing, Internet address, quality presets |
| `src/Lang.cs` | French / English, remembered fields |
| `setup.nsi` | NSIS setup program (French / English, per user) |
| `build.ps1` | builds everything |

## Test status

Built and packaged; FTP client, Wi-Fi sector (same CRC as the Mac version), `netsh` parsing (French and English output) and settings checked outside Windows. **Not yet tested on a real Windows PC** with the Vita, the adapter and Sunshine.

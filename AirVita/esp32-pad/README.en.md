# AirVita Pad (ESP32-S3)

[Français](README.md) · **English**

[☕ Support the project](https://buymeacoffee.com/hide1983)

A small adapter plugged into **a single USB port** of the Mac. For the Mac it is both:

- a **wired PS4 controller** (DualShock 4, Sony 054C:09CC): the Vita sends it its buttons over Wi-Fi;
- a **network card**: the board has its **own Wi-Fi**. When travelling, with no router, the Vita joins it and the AirPlay mirroring goes through the board too.

```
            ┌── USB network card ──┐               ┌─ AirPlay picture and sound ─┐
Mac ── USB ─┤                      ├── ESP32-S3 ── board's own Wi-Fi ───────── Vita
            └── PS4 controller ────┘               └─ the Vita's buttons ────────┘
```

At home, the board **also** joins your router (both at once): the Vita can stay on the router as before, and the controller works on both sides. In AirVita, the Wi-Fi bar under the title moves the Vita from one network to the other.

No Bluetooth, no plugin on the Vita, nothing to install on the Mac.

## Hardware

An **ESP32-S3** board with native USB: ESP32-S3-DevKitC-1, Waveshare ESP32-S3-Zero, Seeed XIAO ESP32S3, etc. (not a "classic" ESP32, nor a C3/C6).

Tested board: **ESP32-S3 Mini** (a single USB-C port, RGB LED on GPIO 21), [available here](https://amzn.eu/d/0eFrbOGb).

## Installing with the installer

The **Installer AirVita** app ("AirVita Pad adapter" step) programs the board:

1. Hold **BOOT** while plugging the board into the Mac, then release (two-port DevKitC: **UART** port, no BOOT).
2. The **router's** Wi-Fi (2.4 GHz, optional) and the **board's own** Wi-Fi (name and password, suggested by the installer), then **Program the adapter**.
3. Unplug the board and plug it in again by its **USB** port, without BOOT.
4. On the Vita, add the board's Wi-Fi once (Settings > Network > Wi-Fi Settings).

The Wi-Fi settings are written into a separate sector (`avcfg`, at 0x290000): **Change the Wi-Fi settings only** changes them without reprogramming the board or pairing the Vita again.

**The Mac's Internet Sharing: leave it off for this board.** The board hands out the addresses on its network itself:

| Device | Address |
|---|---|
| Mac (USB network card) | 192.168.77.1 (no gateway: the Internet stays on its Wi-Fi) |
| Vita on the board's Wi-Fi | 192.168.77.10 and up |
| the board itself | 192.168.77.254 |

## Firmware (ESP-IDF)

The code is in `adapter/` (ESP-IDF 5.3, TinyUSB):

| File | Role |
|---|---|
| `airvita_pad.c` | USB (controller + NCM network card), USB ↔ Wi-Fi Ethernet bridge, access point |
| `sta.c` | joining the router, `avcfg` settings |
| `dhcp_server.c` | addresses of the board's network |
| `pad.c` | controller protocol (UDP 47820/47821), DualShock 4 reports |
| `netlog.c` | log sent to the Mac (UDP 47822) |
| `status.c` | LED, `AVPAD-STATUS` line |

`adapter/prebuilt/airvita_pad.bin` is the complete image (written at 0x0), used by `make_release.sh` when ESP-IDF is not installed. To rebuild it:

```
. ~/esp/esp-idf/export.sh        # ESP-IDF 5.3.x
cd AirVita/esp32-pad/adapter && idf.py build
```

The `airvita_pad/` folder holds the former Arduino firmware (router only, no network card or own Wi-Fi), kept for reference.

## The board's log

The board has no serial port next to the controller and the network card: its log reaches the Mac over the USB network (UDP broadcast, port 47822). In the installer: **Board log**. By hand:

```
nc -ukl 47822
```

Every 3 s, an `AVPAD-STATUS` line sums up the state: router, the board's Wi-Fi and connected devices, USB, Vita (`via=box` or `via=own`). Every 2 s, the traffic each way, lost packets and stations. On a DevKitC, the same log also comes out of the UART port (115200 bauds).

## The board's LED (RGB LED: GPIO 21, 48 or 38)

| Colour | Meaning |
|---|---|
| green | the Vita sends its buttons |
| blue | ready |
| purple | not seen by the Mac (USB port?) |
| slow red blink | router not found: wrong name, 5 GHz-only network, or too far |
| fast red blink | router password refused |

There is no red while a device is connected to the board's Wi-Fi. So that the picture does not stutter, the board also stops looking for the router while a Vita is on its Wi-Fi.

## If the board does not join the router

- **Fast red blink although the password is right, with a Wi-Fi 7 router (Freebox Ultra…)**: turn Wi-Fi 7 (802.11be) off in the router's settings.
- **Slow red blink**: wrong Wi-Fi name, or 5 GHz-only network.

The board's Wi-Fi follows the router's channel when it is connected to it.

## Picture quality with no router

The bitrate is the Mac's choice. If the picture is blocky, AirVita's **"Sharp · 30"** button asks the Mac for 30 frames per second: twice as much data per picture, at the cost of a little delay; **"Fast · 60"** for fast games.

## Button mapping

| Vita | PS4 controller |
|---|---|
| ✕ ○ □ △, d-pad, sticks | same |
| L / R | L1 / R1 |
| rear pad top left / right | L2 / R2 |
| rear pad bottom left / right | L3 / R3 |
| SELECT / START | SHARE / OPTIONS |
| menu HOME button | PS |
| menu CAPTURE button | touchpad click |

The L↔ZL / R↔ZR menu options swap L1↔L2 / R1↔R2.

## Security

The adapter remembers the **first Vita** that talks to it and ignores the others. To pair it with another Vita: hold **BOOT** 3 seconds (board plugged in normally). Its Wi-Fi is protected with WPA2 by the password chosen in the installer.

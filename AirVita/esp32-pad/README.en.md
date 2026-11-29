# AirVita Pad (ESP32-S3)

[Français](README.md) · **English**

[☕ Support the project](https://buymeacoffee.com/hide1983)

A small adapter plugged into a USB port of the Mac. The Mac sees it as a **wired PS4 controller** (DualShock 4, Sony 054C:09CC). The Vita sends it its buttons over **Wi-Fi**: no more Bluetooth, no controller plugin on the Vita, nothing to install on the Mac.

```
Vita --Wi-Fi--> ESP32-S3 --USB--> Mac (wired PS4 controller)
```

The ESP32-S3 joins your router like any other device: the Vita keeps the Mac's AirPlay mirroring at the same time.

## Hardware

An **ESP32-S3** board with native USB: ESP32-S3-DevKitC-1, Waveshare ESP32-S3-Zero, Seeed XIAO ESP32S3, etc. (not a "classic" ESP32, nor a C3/C6).

Tested board: **ESP32-S3 Mini** (a single USB-C port, RGB LED on GPIO 21), [available here](https://amzn.eu/d/0eFrbOGb).

The DevKitC-1 has two USB-C ports:
- **UART**: to upload the firmware and see its messages;
- **USB**: the "controller" port, to plug into the Mac.

## Installing with the installer (easiest)

The **AirVita Installer** ("Wi-Fi controller" step) programs the board by itself:

1. Plug the board's **UART** port into the Mac (single-port board: hold **BOOT** while plugging it in).
2. Choose the port, type the Wi-Fi name and password (2.4 GHz), click **Program the adapter**.
3. Then plug the **USB** port into the Mac. The installer also sets the Vita to `pad=wifi` if it can be reached.

The Wi-Fi is written into a small separate sector (`avcfg`, at 0x290000, see `partitions.csv`): to change routers, **Change the Wi-Fi only** is enough, without reprogramming or pairing the Vita again. The installer contains the built firmware and `esptool` (added by `make_release.sh`, which downloads `arduino-cli` and the ESP32 support if needed; `PAD_FIRMWARE=OFF` to skip it).

## Installing by hand (Arduino IDE)

1. Install **Arduino IDE 2**, then in *Tools > Board > Boards Manager*, install **esp32 by Espressif Systems** (version 3.x). If it does not show up, add in *Settings > Additional boards manager URLs*: `https://espressif.github.io/arduino-esp32/package_esp32_index.json`
2. Open `airvita_pad/airvita_pad.ino`.
3. In the `config.h` tab, put **your Wi-Fi name and password** (2.4 GHz network, the same as the Vita's). They are used as long as the installer has not written a Wi-Fi into the board. The folder's `partitions.csv` file is used automatically.
4. *Tools* menu:
   - Board: **ESP32S3 Dev Module** (or the exact model of your board)
   - USB Mode: **USB-OTG (TinyUSB)**
   - USB CDC On Boot: **Disabled**
5. Plug the **UART** port into the Mac, choose its port, click **Upload**.
   - Board with a single USB port (XIAO…): hold **BOOT**, plug the board in, release BOOT, choose the port, upload, then press **RESET**. To program it again later, do the same.
6. Plug the (native) **USB** port into the Mac. The Mac should see a "Wireless Controller" (System Settings > Game Controllers, or System Information > USB).

## On the Vita

In `ux0:data/AirVita/config.txt`:

```
pad=wifi
```

(`pad=bt` to go back to Bluetooth.) AirVita's menu shows the adapter status in the **WI-FI ADAPTER** tile; touching it searches again. If the search fails on your network, give the board's address: `pad_ip=192.168.x.x` (visible in your router's interface, name `airvita-pad`).

The Bluetooth plugin is not needed in this mode (you can leave it installed).

## Board LED (if it has an RGB LED: GPIO 48, 38 or 21)

| Color | Meaning |
|---|---|
| slow red blink | Wi-Fi not found: wrong name, 5 GHz-only network, or too far |
| fast red blink | Wi-Fi password refused |
| steady red | not connected to the Wi-Fi (yet); after 20 s, the board tries again with a lower transmit power (useful for small boards like the ESP32-S3-Zero) |
| purple | Wi-Fi OK, but not seen by the Mac (native USB port?) |
| blue | ready, waiting for the Vita |
| green | the Vita sends its buttons |

## If the board does not connect to the Wi-Fi

- **Fast red blink although the password is right, with a Wi-Fi 7 router (Freebox Ultra…)**: in the router's interface, turn Wi-Fi 7 (802.11be) off. Checked with a Freebox Ultra. Another solution: a separate 2.4 GHz network, in WPA2 – AES.
- **Slow red blink**: wrong Wi-Fi name, or 5 GHz-only network.

## Button mapping

| Vita | PS4 controller |
|---|---|
| ✕ ○ □ △, D-pad, sticks | same |
| L / R | L1 / R1 |
| rear touchpad top left / right | L2 / R2 |
| rear touchpad bottom left / right | L3 / R3 |
| SELECT / START | SHARE / OPTIONS |
| HOME button of the menu | PS |
| CAPTURE button of the menu | touchpad click |

The L↔ZL / R↔ZR options of the menu swap L1↔L2 / R1↔R2.

## Security

The adapter remembers the **first Vita** that talks to it and ignores the others. To pair it with another Vita: hold **BOOT** for 3 seconds (board powered).

## Troubleshooting

The board's messages show in *Tools > Serial Monitor* (115200 baud, UART port): Wi-Fi connection, searches from the Vita, requests from the Mac (`feature 0x..`), packet counters.

A held button stays held: the Vita sends its state 100 times a second, and the board only releases everything after 900 ms without a message (`PAD_FAILSAFE_MS` in `config.h`). The `AVPAD-STATUS` line gives `gaps` (silences longer than 100 ms) and `maxgap` (the longest, in ms): if `maxgap` goes over 900, the Wi-Fi is too busy (move the Vita closer to the router, or lower the mirroring quality).

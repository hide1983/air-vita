#!/bin/bash
# Compile tout (AirVita, plugins manette, agent du Mac, assistant) et fabrique
# « Installer AirVita.app » + un .zip à partager.
#
#   cd ~/airplayvita/AirVita/installer && bash make_release.sh
#
# Options (variables d'environnement) :
#   DS4=ON|OFF            plugin : manette PS4 (ON) ou Pro Controller (OFF)   [ON]
#   KERNEL_INPUT=ON|OFF   plugin : manette utilisable hors d'AirVita          [ON]
#   VITASDK=...           emplacement de VitaSDK                              [/usr/local/vitasdk]
#   PAD_FIRMWARE=ON|OFF   programme de l'adaptateur ESP32-S3 (arduino-cli,
#                         téléchargé au besoin, ~1 Go la première fois)      [ON]
#   AIRVITA_LANG=fr|en    langue des messages / language of the messages      [macOS]
#
# Builds everything (AirVita, controller plugins, Mac agent, installer) and makes
# "Installer AirVita.app" + a .zip to share. Same options as above.
set -euo pipefail

if [ -z "${AIRVITA_LANG:-}" ]; then
    AIRVITA_LANG=$(defaults read -g AppleLanguages 2>/dev/null | sed -n '2s/[^a-z]*\([a-z][a-z]\).*/\1/p' || true)
fi
[ "${AIRVITA_LANG:-}" = fr ] || AIRVITA_LANG=en
t() { if [ "$AIRVITA_LANG" = en ]; then printf '%s' "$2"; else printf '%s' "$1"; fi; }

HERE="$(cd "$(dirname "$0")" && pwd)"
AIRVITA="$(cd "$HERE/.." && pwd)"
ROOT="$(cd "$AIRVITA/.." && pwd)"
PLUGIN_DIR="$ROOT/vita-ns-controller"
OUT="$HERE/dist"
APP="$OUT/Installer AirVita.app"
WORK="$OUT/work"

export VITASDK="${VITASDK:-/usr/local/vitasdk}"
export PATH="$VITASDK/bin:$PATH"
MAKE=/usr/bin/make

step() { printf '\n\033[1m== %s\033[0m\n' "$*"; }
fail() { printf '\n\033[31m%s%s\033[0m\n' "$(t 'Erreur : ' 'Error: ')" "$*"; exit 1; }

[ -d "$VITASDK" ] || fail "$(t "VitaSDK introuvable dans $VITASDK" "VitaSDK not found in $VITASDK")"
command -v cmake >/dev/null || fail "$(t "cmake introuvable" "cmake not found")"
/usr/bin/xcrun --find clang >/dev/null 2>&1 || fail "$(t "outils de développement d'Apple absents : xcode-select --install" "Apple developer tools missing: xcode-select --install")"
/usr/bin/xcrun --find swiftc >/dev/null 2>&1 || fail "$(t "swiftc absent : xcode-select --install" "swiftc missing: xcode-select --install")"

rm -rf "$WORK" "$APP"
mkdir -p "$WORK" "$OUT"

step "1/7 $(t "Plugin manette" "Controller plugin") (DS4=${DS4:-ON}, KERNEL_INPUT=${KERNEL_INPUT:-ON})"
cmake -S "$PLUGIN_DIR" -B "$PLUGIN_DIR/build" -DCMAKE_MAKE_PROGRAM="$MAKE" \
      -DVITA_NS_DS4="${DS4:-ON}" -DVITA_NS_KERNEL_INPUT="${KERNEL_INPUT:-ON}"
cmake --build "$PLUGIN_DIR/build"
[ -f "$PLUGIN_DIR/build/vita_ns_controller.skprx" ] || fail "$(t "vita_ns_controller.skprx non produit" "vita_ns_controller.skprx not built")"

step "2/7 AirVita (PS Vita)"
cmake -S "$AIRVITA" -B "$AIRVITA/build" -DCMAKE_MAKE_PROGRAM="$MAKE"
cmake --build "$AIRVITA/build"
VPK="$(ls -t "$AIRVITA"/build/*.vpk 2>/dev/null | head -1)"
[ -n "$VPK" ] || fail "$(t "VPK d'AirVita non produit" "AirVita VPK not built")"

step "3/7 $(t "Plugin manette pour Moonlight (jeu à distance)" "Controller plugin for Moonlight (remote play)")"
cmake -S "$AIRVITA/remote-pad" -B "$AIRVITA/remote-pad/build" -DCMAKE_MAKE_PROGRAM="$MAKE"
cmake --build "$AIRVITA/remote-pad/build"
[ -f "$AIRVITA/remote-pad/build/airvita_remote_pad.suprx" ] || fail "$(t "airvita_remote_pad.suprx non produit" "airvita_remote_pad.suprx not built")"

step "4/7 $(t "Programme de l'adaptateur AirVita Pad (ESP32-S3)" "AirVita Pad adapter firmware (ESP32-S3)")"
PAD_BIN=""
ESPTOOL_DIR=""
build_pad_firmware() {
    local sketch="$AIRVITA/esp32-pad/airvita_pad"
    local fqbn="esp32:esp32:esp32s3:USBMode=default,CDCOnBoot=default,FlashSize=4M"
    local url="https://espressif.github.io/arduino-esp32/package_esp32_index.json"
    local cli
    cli="$(command -v arduino-cli || true)"
    if [ -z "$cli" ]; then
        local tools="$HERE/.tools"
        cli="$tools/arduino-cli"
        if [ ! -x "$cli" ]; then
            mkdir -p "$tools"
            local arch=macOS_64bit
            [ "$(uname -m)" = arm64 ] && arch=macOS_ARM64
            t "Téléchargement d'arduino-cli ($arch)..." "Downloading arduino-cli ($arch)..."; echo
            curl -fsSL "https://downloads.arduino.cc/arduino-cli/arduino-cli_latest_${arch}.tar.gz" \
                | tar xz -C "$tools" arduino-cli \
            || curl -fsSL "https://downloads.arduino.cc/arduino-cli/arduino-cli_latest_macOS_64bit.tar.gz" \
                | tar xz -C "$tools" arduino-cli \
            || return 1
        fi
    fi
    "$cli" core update-index --additional-urls "$url" || return 1
    if ! "$cli" core list --additional-urls "$url" | grep -q '^esp32:esp32 '; then
        t "Installation du support ESP32 d'Arduino (une seule fois, quelques minutes)..." "Installing Arduino ESP32 support (only once, a few minutes)..."; echo
        "$cli" core install esp32:esp32 --additional-urls "$url" || return 1
    fi
    "$cli" compile --fqbn "$fqbn" --additional-urls "$url" --output-dir "$WORK/pad" "$sketch" || return 1

    # esptool from the ESP32 package, shipped in the app to program the board
    local data
    data="$("$cli" config get directories.data 2>/dev/null || echo "$HOME/Library/Arduino15")"
    local tool
    tool="$(find "$data/packages/esp32/tools/esptool_py" -maxdepth 3 -type f -name esptool 2>/dev/null | sort | tail -1)"
    [ -n "$tool" ] || { t "esptool introuvable dans $data" "esptool not found in $data"; echo; return 1; }
    ESPTOOL_DIR="$(dirname "$tool")"

    PAD_BIN="$WORK/pad/airvita_pad.ino.merged.bin"
    if [ ! -f "$PAD_BIN" ]; then
        # older cores: put the pieces together ourselves
        local boot_app0
        boot_app0="$(find "$data/packages/esp32/hardware/esp32" -path '*tools/partitions/boot_app0.bin' | sort | tail -1)"
        "$tool" --chip esp32s3 merge_bin -o "$WORK/pad/merged.bin" --flash_mode dio --flash_size 4MB \
            0x0 "$WORK/pad/airvita_pad.ino.bootloader.bin" 0x8000 "$WORK/pad/airvita_pad.ino.partitions.bin" \
            0xe000 "$boot_app0" 0x10000 "$WORK/pad/airvita_pad.ino.bin" || return 1
        PAD_BIN="$WORK/pad/merged.bin"
    fi
}
if [ "${PAD_FIRMWARE:-ON}" = ON ]; then
    if ! build_pad_firmware; then
        PAD_BIN=""
        t "(programme de l'adaptateur non compilé : l'assistant ne pourra pas programmer l'ESP32-S3)" "(adapter firmware not built: the installer will not be able to program the ESP32-S3)"; echo
    fi
else
    t "(ignoré : PAD_FIRMWARE=OFF)" "(skipped: PAD_FIRMWARE=OFF)"; echo
fi

step "5/7 $(t "Agent du Mac" "Mac agent") (Intel + Apple Silicon)"
/usr/bin/xcrun clang -O2 -Wall -fobjc-arc -arch arm64 -arch x86_64 -mmacosx-version-min=12.0 \
    -o "$WORK/airvita-agent" \
    "$AIRVITA/mac-agent/airvita-agent.c" "$AIRVITA/mac-agent/airvita-window.m" "$AIRVITA/mac-agent/airvita-mirror.m" "$AIRVITA/mac-agent/airvita-screens.m" \
    -framework AppKit -framework ApplicationServices

step "6/7 $(t "Assistant d'installation" "Installer")"
SWIFT_SRC="$HERE/AirVitaInstaller.swift"
/usr/bin/xcrun swiftc -O -parse-as-library -target arm64-apple-macos13.0 "$SWIFT_SRC" -o "$WORK/installer-arm64"
if /usr/bin/xcrun swiftc -O -parse-as-library -target x86_64-apple-macos13.0 "$SWIFT_SRC" -o "$WORK/installer-x86_64" 2>/dev/null; then
    /usr/bin/lipo -create "$WORK/installer-arm64" "$WORK/installer-x86_64" -output "$WORK/installer"
else
    t "(version Intel non compilée : l'assistant ne marchera que sur les Mac Apple Silicon)" "(Intel version not built: the installer will only run on Apple Silicon Macs)"; echo
    cp "$WORK/installer-arm64" "$WORK/installer"
fi

step "7/7 Application"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
cp "$WORK/installer" "$APP/Contents/MacOS/Installer AirVita"
cp "$VPK" "$APP/Contents/Resources/AirVita.vpk"
cp "$PLUGIN_DIR/build/vita_ns_controller.skprx" "$APP/Contents/Resources/"
cp "$WORK/airvita-agent" "$APP/Contents/Resources/"
cp "$AIRVITA/remote-pad/build/airvita_remote_pad.suprx" "$APP/Contents/Resources/"
if [ -n "$PAD_BIN" ]; then
    cp "$PAD_BIN" "$APP/Contents/Resources/airvita_pad.bin"
    mkdir -p "$APP/Contents/Resources/esptool"
    cp -R "$ESPTOOL_DIR/." "$APP/Contents/Resources/esptool/"
fi

VERSION="$(sed -n 's/.*VITA_VERSION *"\([0-9.]*\)".*/\1/p' "$AIRVITA/CMakeLists.txt" | head -1)"
VERSION="${VERSION:-1.0}"
cat > "$APP/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleExecutable</key>         <string>Installer AirVita</string>
    <key>CFBundleIdentifier</key>         <string>com.airvita.installer</string>
    <key>CFBundleName</key>               <string>Installer AirVita</string>
    <key>CFBundleDisplayName</key>        <string>Installer AirVita</string>
    <key>CFBundlePackageType</key>        <string>APPL</string>
    <key>CFBundleShortVersionString</key> <string>$VERSION</string>
    <key>CFBundleVersion</key>            <string>$(date +%Y%m%d%H%M)</string>
    <key>CFBundleIconFile</key>           <string>AppIcon</string>
    <key>LSMinimumSystemVersion</key>     <string>13.0</string>
    <key>NSHighResolutionCapable</key>    <true/>
    <key>LSApplicationCategoryType</key>  <string>public.app-category.utilities</string>
    <key>NSLocalNetworkUsageDescription</key>
    <string>Pour trouver ta PS Vita sur le réseau et y installer AirVita.</string>
    <key>NSLocationWhenInUseUsageDescription</key>
    <string>macOS ne donne les noms des réseaux Wi-Fi qu'aux applications autorisées à la localisation : l'assistant s'en sert seulement pour proposer ton Wi-Fi à l'adaptateur manette.</string>
    <key>NSLocationUsageDescription</key>
    <string>macOS ne donne les noms des réseaux Wi-Fi qu'aux applications autorisées à la localisation : l'assistant s'en sert seulement pour proposer ton Wi-Fi à l'adaptateur manette.</string>
</dict>
</plist>
PLIST
# system dialogs (network, location) in the language of macOS
plutil -insert CFBundleDevelopmentRegion -string fr "$APP/Contents/Info.plist" 2>/dev/null || true
plutil -insert CFBundleAllowMixedLocalizations -bool YES "$APP/Contents/Info.plist" 2>/dev/null || true
mkdir -p "$APP/Contents/Resources/fr.lproj" "$APP/Contents/Resources/en.lproj"
cat > "$APP/Contents/Resources/fr.lproj/InfoPlist.strings" <<'STRINGS'
"NSLocalNetworkUsageDescription" = "Pour trouver ta PS Vita sur le réseau et y installer AirVita.";
"NSLocationWhenInUseUsageDescription" = "macOS ne donne les noms des réseaux Wi-Fi qu'aux applications autorisées à la localisation : l'assistant s'en sert seulement pour proposer ton Wi-Fi à l'adaptateur manette.";
"NSLocationUsageDescription" = "macOS ne donne les noms des réseaux Wi-Fi qu'aux applications autorisées à la localisation : l'assistant s'en sert seulement pour proposer ton Wi-Fi à l'adaptateur manette.";
STRINGS
cat > "$APP/Contents/Resources/en.lproj/InfoPlist.strings" <<'STRINGS'
"CFBundleDisplayName" = "AirVita Installer";
"NSLocalNetworkUsageDescription" = "To find your PS Vita on the network and install AirVita on it.";
"NSLocationWhenInUseUsageDescription" = "macOS only gives Wi-Fi network names to apps allowed to use location: the installer only uses it to offer your Wi-Fi to the controller adapter.";
"NSLocationUsageDescription" = "macOS only gives Wi-Fi network names to apps allowed to use location: the installer only uses it to offer your Wi-Fi to the controller adapter.";
STRINGS

# icon from the LiveArea icon of the Vita app
ICON_SRC="$AIRVITA/sce_sys/icon0.png"
if [ -f "$ICON_SRC" ]; then
    ICONSET="$WORK/AppIcon.iconset"
    mkdir -p "$ICONSET"
    for s in 16 32 128 256 512; do
        sips -s format png -z $s $s "$ICON_SRC" --out "$ICONSET/icon_${s}x${s}.png" >/dev/null 2>&1 || true
        d=$((s * 2))
        sips -s format png -z $d $d "$ICON_SRC" --out "$ICONSET/icon_${s}x${s}@2x.png" >/dev/null 2>&1 || true
    done
    iconutil -c icns "$ICONSET" -o "$APP/Contents/Resources/AppIcon.icns" 2>/dev/null || { t "(icône non créée)" "(icon not made)"; echo; }
fi

codesign --force -s - "$APP/Contents/Resources/airvita-agent"
if [ -d "$APP/Contents/Resources/esptool" ]; then
    # every program inside esptool's folder, so that macOS lets it run
    find "$APP/Contents/Resources/esptool" -type f -perm -u+x -exec codesign --force -s - {} \; 2>/dev/null || true
fi
codesign --force --deep -s - "$APP"

ZIP="$OUT/Installer-AirVita-$VERSION.zip"
rm -f "$ZIP"
ditto -c -k --keepParent "$APP" "$ZIP"
rm -rf "$WORK"

step "$(t "Terminé" "Done")"
echo "Application : $APP"
echo "$(t "À partager  :" "To share    :") $ZIP"

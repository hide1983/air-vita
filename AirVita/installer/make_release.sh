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
#   DEPS=ON|OFF           étape 0 : vérifier et installer ce qui manque (VitaSDK,
#                         paquets vdpm, cmake, outils d'Apple)                [ON]
#   DEPS_YES=1            répondre oui tout seul (installer VitaSDK), pour la CI [0]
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

VITASDK_URL="https://vitasdk.org"
interactive() { [ -t 0 ] && [ -t 1 ]; }
ask_yes() {   # ask_yes "question" : yes by default, no when nobody can answer (DEPS_YES=1: yes)
    [ "${DEPS_YES:-0}" = 1 ] && { echo "$1 -> yes (DEPS_YES=1)"; return 0; }
    interactive || return 1
    local a
    printf '%s %s ' "$1" "$(t "[O/n]" "[Y/n]")"
    read -r a || return 1
    case "$a" in [nN]*) return 1;; *) return 0;; esac
}

# ---- 0/7: everything the build needs, installed when possible ----
apple_tools() {
    /usr/bin/xcrun --find clang >/dev/null 2>&1 && /usr/bin/xcrun --find swiftc >/dev/null 2>&1 && return 0
    if [ "${DEPS:-ON}" != OFF ]; then
        t "Installation des outils de développement d'Apple (fenêtre de macOS)..." \
          "Installing Apple's developer tools (macOS window)..."; echo
        xcode-select --install >/dev/null 2>&1 || true
    fi
    fail "$(t "outils de développement d'Apple absents : termine l'installation (xcode-select --install), puis relance ce script" \
              "Apple developer tools missing: finish installing them (xcode-select --install), then run this script again")"
}

need_cmake() {
    command -v cmake >/dev/null && return 0
    if [ "${DEPS:-ON}" != OFF ] && command -v brew >/dev/null; then
        t "Installation de cmake avec Homebrew..." "Installing cmake with Homebrew..."; echo
        brew install cmake && command -v cmake >/dev/null && return 0
    fi
    fail "$(t "cmake introuvable. Installe-le avec Homebrew (https://brew.sh puis : brew install cmake) ou depuis https://cmake.org/download/" \
              "cmake not found. Install it with Homebrew (https://brew.sh then: brew install cmake) or from https://cmake.org/download/")"
}

install_vitasdk() {
    [ -x "$VITASDK/bin/arm-vita-eabi-gcc" ] && return 0
    local why
    why="$(t "VitaSDK introuvable dans $VITASDK." "VitaSDK not found in $VITASDK.")"
    if [ "${DEPS:-ON}" = OFF ] || [ -e "$VITASDK" ] ||
       ! ask_yes "$why $(t "L'installer maintenant (quelques centaines de Mo) ?" "Install it now (a few hundred MB)?")"; then
        fail "$why $(t "Installe-le en suivant $VITASDK_URL, puis relance ce script." \
                       "Install it by following $VITASDK_URL, then run this script again.")"
    fi
    local tools="$HERE/.tools" parent
    mkdir -p "$tools"
    rm -rf "$tools/vdpm"
    git clone --depth 1 https://github.com/vitasdk/vdpm "$tools/vdpm" ||
        fail "$(t "téléchargement de vdpm impossible. Installe VitaSDK en suivant $VITASDK_URL" \
                  "cannot download vdpm. Install VitaSDK by following $VITASDK_URL")"
    parent="$(dirname "$VITASDK")"
    [ -w "$parent" ] || { t "$parent est protégé : le script de VitaSDK va demander ton mot de passe (sudo)." \
                             "$parent is protected: the VitaSDK script will ask for your password (sudo)."; echo; }
    (cd "$tools/vdpm" && ./bootstrap-vitasdk.sh --install-dir "$VITASDK") &&
        [ -x "$VITASDK/bin/arm-vita-eabi-gcc" ] ||
        fail "$(t "l'installation de VitaSDK a échoué. Suis les instructions de $VITASDK_URL, puis relance ce script." \
                  "VitaSDK installation failed. Follow the instructions at $VITASDK_URL, then run this script again.")"
    t "VitaSDK installé. Pour tes prochains terminaux, ajoute à ~/.zshrc :" \
      "VitaSDK installed. For your next terminals, add to ~/.zshrc:"; echo
    echo "  export VITASDK=$VITASDK"
    echo "  export PATH=\"\$VITASDK/bin:\$PATH\""
}

# vdpm packages: "<package> <file that proves it is installed>"
VITA_PACKAGES="
taihen arm-vita-eabi/include/taihen.h
zlib arm-vita-eabi/lib/libz.a
libpng arm-vita-eabi/lib/libpng.a
libvita2d arm-vita-eabi/include/vita2d.h
openssl-1.1.1 arm-vita-eabi/lib/libssl.a
curl arm-vita-eabi/include/curl/curl.h
expat arm-vita-eabi/lib/libexpat.a
lame arm-vita-eabi/lib/libmp3lame.a
mpg123 arm-vita-eabi/lib/libmpg123.a
ffmpeg arm-vita-eabi/lib/libavcodec.a
"

openssl_too_old() {   # OpenSSL 1.0.2 (old "openssl" package): curl and AirVita need 1.1.1
    local h="$VITASDK/arm-vita-eabi/include/openssl/opensslv.h" v
    [ -f "$h" ] || return 1
    v=$(sed -n 's/^#[ ]*define OPENSSL_VERSION_NUMBER[ ]*0x\([0-9a-fA-F]*\).*/\1/p' "$h" | head -n1)
    [ -n "$v" ] && [ $((16#${v:0:7})) -lt $((16#1010100)) ]
}

vita_packages() {
    local missing="" pkg file
    while read -r pkg file; do
        [ -n "$pkg" ] || continue
        [ -e "$VITASDK/$file" ] || missing="$missing $pkg"
    done <<EOF_PKG
$VITA_PACKAGES
EOF_PKG
    if openssl_too_old; then
        case "$missing" in *openssl-1.1.1*) ;; *) missing="$missing openssl-1.1.1";; esac
    fi
    if [ -z "$missing" ]; then
        t "Paquets VitaSDK : tout est là" "VitaSDK packages: all present"; echo
        return 0
    fi
    t "Paquets VitaSDK manquants :" "Missing VitaSDK packages:"; echo "$missing"
    [ "${DEPS:-ON}" != OFF ] ||
        fail "$(t "installe-les avec : vdpm install$missing" "install them with: vdpm install$missing")"
    if [ -x "$VITASDK/libexec/vdpm/pacman" ]; then
        # package client (pacman): openssl-1.1.1 may replace the old "openssl" (--ask=4 says yes to that)
        vdpm pacman -- --sync --needed --noconfirm --ask=4 $missing ||
            fail "$(t "vdpm n'a pas pu installer :$missing (voir les messages au-dessus, ou $VITASDK_URL)" \
                      "vdpm could not install:$missing (see the messages above, or $VITASDK_URL)")"
    else
        # older VitaSDK (archive vdpm): never install its "openssl" package (1.0.2): curl brings 1.1.1
        local old_names
        old_names=$(echo "$missing" | sed 's/openssl-1.1.1//; s/libvita2d/vita2d/')
        for pkg in $old_names; do
            vdpm "$pkg" </dev/null ||
                fail "$(t "vdpm n'a pas pu installer $pkg (VitaSDK ancien : mets-le à jour en suivant $VITASDK_URL)" \
                          "vdpm could not install $pkg (old VitaSDK: update it by following $VITASDK_URL)")"
        done
    fi
    for pkg in $missing; do
        file=$(echo "$VITA_PACKAGES" | awk -v p="$pkg" '$1 == p { print $2 }')
        [ -z "$file" ] || [ -e "$VITASDK/$file" ] ||
            fail "$(t "$pkg toujours absent après vdpm ($file)" "$pkg still missing after vdpm ($file)")"
    done
    if openssl_too_old; then
        fail "$(t "OpenSSL 1.0.2 est encore installé : lance « vdpm install openssl-1.1.1 » (et accepte de remplacer openssl)" \
                  "OpenSSL 1.0.2 is still installed: run \"vdpm install openssl-1.1.1\" (and accept replacing openssl)")"
    fi
}

step "0/7 $(t "Dépendances" "Dependencies")$([ "${DEPS:-ON}" = OFF ] && t " (vérification seulement, DEPS=OFF)" " (check only, DEPS=OFF)")"
apple_tools
need_cmake
install_vitasdk
vita_packages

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

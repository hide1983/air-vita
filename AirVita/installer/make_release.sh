#!/bin/bash
# Compile tout (AirVita, plugin manette, agent du Mac, assistant) et fabrique
# « Installer AirVita.app » + un .zip à partager.
#
#   cd ~/airplayvita/AirVita/installer && bash make_release.sh
#
# Options (variables d'environnement) :
#   DS4=ON|OFF            plugin : manette PS4 (ON) ou Pro Controller (OFF)   [ON]
#   KERNEL_INPUT=ON|OFF   plugin : manette utilisable hors d'AirVita          [ON]
#   VITASDK=...           emplacement de VitaSDK                              [/usr/local/vitasdk]
set -euo pipefail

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
fail() { printf '\n\033[31mErreur : %s\033[0m\n' "$*"; exit 1; }

[ -d "$VITASDK" ] || fail "VitaSDK introuvable dans $VITASDK"
command -v cmake >/dev/null || fail "cmake introuvable"
/usr/bin/xcrun --find clang >/dev/null 2>&1 || fail "outils de développement d'Apple absents : xcode-select --install"
/usr/bin/xcrun --find swiftc >/dev/null 2>&1 || fail "swiftc absent : xcode-select --install"

rm -rf "$WORK" "$APP"
mkdir -p "$WORK" "$OUT"

step "1/5 Plugin manette (DS4=${DS4:-ON}, KERNEL_INPUT=${KERNEL_INPUT:-ON})"
cmake -S "$PLUGIN_DIR" -B "$PLUGIN_DIR/build" -DCMAKE_MAKE_PROGRAM="$MAKE" \
      -DVITA_NS_DS4="${DS4:-ON}" -DVITA_NS_KERNEL_INPUT="${KERNEL_INPUT:-ON}"
cmake --build "$PLUGIN_DIR/build"
[ -f "$PLUGIN_DIR/build/vita_ns_controller.skprx" ] || fail "vita_ns_controller.skprx non produit"

step "2/5 AirVita (PS Vita)"
cmake -S "$AIRVITA" -B "$AIRVITA/build" -DCMAKE_MAKE_PROGRAM="$MAKE"
cmake --build "$AIRVITA/build"
VPK="$(ls -t "$AIRVITA"/build/*.vpk 2>/dev/null | head -1)"
[ -n "$VPK" ] || fail "VPK d'AirVita non produit"

step "3/5 Agent du Mac (Intel + Apple Silicon)"
/usr/bin/xcrun clang -O2 -Wall -fobjc-arc -arch arm64 -arch x86_64 -mmacosx-version-min=12.0 \
    -o "$WORK/airvita-agent" \
    "$AIRVITA/mac-agent/airvita-agent.c" "$AIRVITA/mac-agent/airvita-window.m" "$AIRVITA/mac-agent/airvita-mirror.m" \
    -framework AppKit -framework ApplicationServices

step "4/5 Assistant d'installation"
SWIFT_SRC="$HERE/AirVitaInstaller.swift"
/usr/bin/xcrun swiftc -O -parse-as-library -target arm64-apple-macos13.0 "$SWIFT_SRC" -o "$WORK/installer-arm64"
if /usr/bin/xcrun swiftc -O -parse-as-library -target x86_64-apple-macos13.0 "$SWIFT_SRC" -o "$WORK/installer-x86_64" 2>/dev/null; then
    /usr/bin/lipo -create "$WORK/installer-arm64" "$WORK/installer-x86_64" -output "$WORK/installer"
else
    echo "(version Intel non compilée : l'assistant ne marchera que sur les Mac Apple Silicon)"
    cp "$WORK/installer-arm64" "$WORK/installer"
fi

step "5/5 Application"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
cp "$WORK/installer" "$APP/Contents/MacOS/Installer AirVita"
cp "$VPK" "$APP/Contents/Resources/AirVita.vpk"
cp "$PLUGIN_DIR/build/vita_ns_controller.skprx" "$APP/Contents/Resources/"
cp "$WORK/airvita-agent" "$APP/Contents/Resources/"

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
</dict>
</plist>
PLIST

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
    iconutil -c icns "$ICONSET" -o "$APP/Contents/Resources/AppIcon.icns" 2>/dev/null || echo "(icône non créée)"
fi

codesign --force -s - "$APP/Contents/Resources/airvita-agent"
codesign --force --deep -s - "$APP"

ZIP="$OUT/Installer-AirVita-$VERSION.zip"
rm -f "$ZIP"
ditto -c -k --keepParent "$APP" "$ZIP"
rm -rf "$WORK"

step "Terminé"
echo "Application : $APP"
echo "À partager  : $ZIP"

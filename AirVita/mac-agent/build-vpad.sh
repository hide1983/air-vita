#!/bin/bash
# Fabrique « AirVita Pad.app » : la manette virtuelle du Mac (airvita-vpad) dans
# un petit paquet, pour qu'il porte le profil d'approvisionnement Developer ID
# qui contient l'autorisation d'Apple com.apple.developer.hid.virtual.device.
# Builds "AirVita Pad.app": the Mac's virtual controller (airvita-vpad) inside a
# small bundle, so it can carry the Developer ID provisioning profile holding
# Apple's com.apple.developer.hid.virtual.device authorization.
#
#   bash build-vpad.sh <dossier/folder> [SIGN_ID] [profil/profile]
#
#   SIGN_ID = Developer ID + profil  -> marche avec SIP actif (utilisateurs)
#                                       works with SIP on (users)
#   SIGN_ID = - (ad hoc), sans profil -> seulement SIP/AMFI désactivés (dev)
#                                        only with SIP/AMFI off (development)
# Variables : VPAD_ARCHS ("-arch arm64 -arch x86_64"), VPAD_BUNDLE_ID (com.airvita.vpad),
#             VPAD_VERSION (1.0), AIRVITA_LANG (fr|en)
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
DEST="$1"
SIGN="${2:--}"
PROFILE="${3:-}"
ARCHS="${VPAD_ARCHS:--arch arm64 -arch x86_64}"
BUNDLE_ID="${VPAD_BUNDLE_ID:-com.airvita.vpad}"
VERSION="${VPAD_VERSION:-1.0}"
[ "${AIRVITA_LANG:-}" = fr ] || AIRVITA_LANG=en
t() { if [ "$AIRVITA_LANG" = en ]; then echo "$2"; else echo "$1"; fi; }

APPB="$DEST/AirVita Pad.app"
rm -rf "$APPB"
mkdir -p "$APPB/Contents/MacOS"
# shellcheck disable=SC2086
/usr/bin/xcrun clang -O2 -Wall -fobjc-arc $ARCHS -mmacosx-version-min=12.0 \
    -I"$HERE/../common" -o "$APPB/Contents/MacOS/airvita-vpad" \
    "$HERE/airvita-vpad.m" "$HERE/../common/avsec.c" \
    -framework Foundation -framework IOKit

cat > "$APPB/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleExecutable</key>         <string>airvita-vpad</string>
    <key>CFBundleIdentifier</key>         <string>$BUNDLE_ID</string>
    <key>CFBundleName</key>               <string>AirVita Pad</string>
    <key>CFBundlePackageType</key>        <string>APPL</string>
    <key>CFBundleShortVersionString</key> <string>$VERSION</string>
    <key>CFBundleVersion</key>            <string>$(date +%Y%m%d%H%M)</string>
    <key>LSMinimumSystemVersion</key>     <string>12.0</string>
    <key>LSBackgroundOnly</key>           <true/>
</dict>
</plist>
PLIST

ENT="$(mktemp -t airvita-vpad-ent)"
trap 'rm -f "$ENT" "$ENT.prof"' EXIT

if [ "$SIGN" != - ] && [ -n "$PROFILE" ]; then
    [ -f "$PROFILE" ] || { t "Profil introuvable : $PROFILE" "Profile not found: $PROFILE"; exit 1; }
    security cms -D -i "$PROFILE" > "$ENT.prof"
    pb() { /usr/libexec/PlistBuddy -c "Print :$1" "$ENT.prof" 2>/dev/null; }
    TEAM=$(pb TeamIdentifier:0)
    APPID=$(pb Entitlements:com.apple.application-identifier || pb Entitlements:application-identifier || true)
    if [ "$APPID" != "$TEAM.$BUNDLE_ID" ]; then
        t "Le profil est pour « $APPID », pas pour « $TEAM.$BUNDLE_ID »." \
          "The profile is for \"$APPID\", not \"$TEAM.$BUNDLE_ID\"."
        exit 1
    fi
    if [ "$(pb Entitlements:com.apple.developer.hid.virtual.device || true)" != true ]; then
        t "Le profil ne contient pas l'autorisation Virtual HID : coche-la dans l'identifiant $BUNDLE_ID (onglet Additional Capabilities) puis recrée le profil." \
          "The profile lacks the Virtual HID authorization: tick it on the $BUNDLE_ID identifier (Additional Capabilities tab), then make the profile again."
        exit 1
    fi
    EXP=$(pb ExpirationDate || true)
    cp "$PROFILE" "$APPB/Contents/embedded.provisionprofile"
    cat > "$ENT" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>com.apple.application-identifier</key>  <string>$TEAM.$BUNDLE_ID</string>
    <key>com.apple.developer.team-identifier</key> <string>$TEAM</string>
    <key>com.apple.developer.hid.virtual.device</key> <true/>
</dict>
</plist>
PLIST
    codesign --force --timestamp --options runtime --entitlements "$ENT" -s "$SIGN" "$APPB"
    t "AirVita Pad.app signé (Developer ID, profil valable jusqu'au $EXP)" \
      "AirVita Pad.app signed (Developer ID, profile valid until $EXP)"
else
    # development only: macOS accepts it with SIP/AMFI off
    codesign --force -s - --entitlements "$HERE/airvita-vpad.entitlements" "$APPB"
    t "AirVita Pad.app signé ad hoc (ne marche qu'avec SIP/AMFI désactivés)" \
      "AirVita Pad.app ad hoc signed (works only with SIP/AMFI off)"
fi
codesign --verify --strict "$APPB"

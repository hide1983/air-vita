#!/bin/bash
# Installe airvita-agent sur le Mac : il démarre tout seul à chaque ouverture de session.
# Installs airvita-agent on the Mac: it starts by itself at each login.
set -e
cd "$(dirname "$0")"
# language: AIRVITA_LANG=fr|en, else lang.txt (installer), else macOS
AV_DIR="$HOME/Library/Application Support/AirVita"
if [ -z "$AIRVITA_LANG" ]; then
    AIRVITA_LANG=$(head -c 2 "$AV_DIR/lang.txt" 2>/dev/null || true)
    [ -n "$AIRVITA_LANG" ] || AIRVITA_LANG=$(defaults read -g AppleLanguages 2>/dev/null | sed -n '2s/[^a-z]*\([a-z][a-z]\).*/\1/p')
fi
[ "$AIRVITA_LANG" = fr ] || AIRVITA_LANG=en
t() { if [ "$AIRVITA_LANG" = en ]; then echo "$2"; else echo "$1"; fi; }

DIR="$HOME/Library/Application Support/AirVita"
PLIST="$HOME/Library/LaunchAgents/com.airvita.agent.plist"
LOGFILE="$HOME/Library/Logs/airvita-agent.log"

if ! /usr/bin/xcrun --find clang >/dev/null 2>&1; then
    t "Il faut les outils de développement d'Apple : xcode-select --install" "Apple's developer tools are needed: xcode-select --install"
    exit 1
fi

mkdir -p "$DIR" "$HOME/Library/LaunchAgents" "$HOME/Library/Logs"
/usr/bin/xcrun clang -O2 -Wall -fobjc-arc -I../common -o "$DIR/airvita-agent" airvita-agent.c airvita-window.m airvita-mirror.m airvita-screens.m airvita-menubar.m ../common/avsec.c \
    -framework AppKit -framework ApplicationServices
t "Compilé : $DIR/airvita-agent" "Built: $DIR/airvita-agent"
# virtual controller (AirVita Pad.app). VPAD=AUTO (default): built when a
# Developer ID certificate and the provisioning profile holding Apple's Virtual
# HID authorization are there (airvita-vpad.provisionprofile here, or VPAD_PROFILE).
# VPAD=ON without a profile: ad hoc, only for Macs with SIP/AMFI off. VPAD=OFF: none.
VPAD="${VPAD:-AUTO}"
VPAD_PROFILE="${VPAD_PROFILE:-$PWD/airvita-vpad.provisionprofile}"
SIGN_ID="${SIGN_ID:-$(security find-identity -v -p codesigning 2>/dev/null | awk '/Developer ID Application/ { print $2; exit }')}"
rm -rf "$DIR/airvita-vpad" "$DIR/AirVita Pad.app"
if [ "$VPAD" != OFF ] && [ -f airvita-vpad.m ]; then
    if [ -n "$SIGN_ID" ] && [ -f "$VPAD_PROFILE" ]; then
        AIRVITA_LANG=$AIRVITA_LANG VPAD_ARCHS="-arch $(uname -m)" bash build-vpad.sh "$DIR" "$SIGN_ID" "$VPAD_PROFILE"
    elif [ "$VPAD" = ON ]; then
        AIRVITA_LANG=$AIRVITA_LANG VPAD_ARCHS="-arch $(uname -m)" bash build-vpad.sh "$DIR" -
    else
        t "Manette virtuelle non compilée (profil ou certificat Developer ID absent)." \
          "Virtual controller not built (no profile or Developer ID certificate)."
    fi
fi

cat > "$PLIST" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>Label</key>
    <string>com.airvita.agent</string>
    <key>ProgramArguments</key>
    <array>
        <string>$DIR/airvita-agent</string>
    </array>
    <key>RunAtLoad</key>
    <true/>
    <key>KeepAlive</key>
    <true/>
    <key>ProcessType</key>
    <string>Interactive</string>
    <key>StandardErrorPath</key>
    <string>$LOGFILE</string>
    <key>StandardOutPath</key>
    <string>$LOGFILE</string>
</dict>
</plist>
PLIST

launchctl bootout "gui/$(id -u)/com.airvita.agent" 2>/dev/null || true
sleep 1
launchctl bootstrap "gui/$(id -u)" "$PLIST"

sleep 1
if launchctl print "gui/$(id -u)/com.airvita.agent" 2>/dev/null | grep -q "state = running"; then
    t "airvita-agent tourne." "airvita-agent is running."
else
    t "airvita-agent ne semble pas démarré, voir $LOGFILE" "airvita-agent does not seem to run, see $LOGFILE"
fi
echo
t "Liste des applications autorisées : $DIR/apps.txt" "Allowed applications : $DIR/apps.txt"
t "Journal                           : $LOGFILE" "Log                  : $LOGFILE"
t "Pour l'ouvrir maintenant          : open -e \"$DIR/apps.txt\"" "To open it now       : open -e \"$DIR/apps.txt\""
echo
t "Pour mettre les applications en plein écran sur la Vita, airvita-agent doit avoir" "To put applications full screen on the Vita, airvita-agent needs"
t "l'accès Accessibilité : Réglages Système > Confidentialité et sécurité > Accessibilité." "Accessibility access: System Settings > Privacy & Security > Accessibility."
t "Après une réinstallation, retire puis remets airvita-agent dans cette liste." "After a reinstall, remove airvita-agent from this list and add it again."

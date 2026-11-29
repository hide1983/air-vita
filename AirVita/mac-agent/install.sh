#!/bin/bash
# Installe airvita-agent sur le Mac : il démarre tout seul à chaque ouverture de session.
set -e
cd "$(dirname "$0")"

DIR="$HOME/Library/Application Support/AirVita"
PLIST="$HOME/Library/LaunchAgents/com.airvita.agent.plist"
LOGFILE="$HOME/Library/Logs/airvita-agent.log"

if ! /usr/bin/xcrun --find clang >/dev/null 2>&1; then
    echo "Il faut les outils de développement d'Apple : xcode-select --install"
    exit 1
fi

mkdir -p "$DIR" "$HOME/Library/LaunchAgents" "$HOME/Library/Logs"
/usr/bin/xcrun clang -O2 -Wall -fobjc-arc -o "$DIR/airvita-agent" airvita-agent.c airvita-window.m airvita-mirror.m airvita-screens.m \
    -framework AppKit -framework ApplicationServices
echo "Compilé : $DIR/airvita-agent"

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
    echo "airvita-agent tourne."
else
    echo "airvita-agent ne semble pas démarré, voir $LOGFILE"
fi
echo
echo "Liste des applications autorisées : $DIR/apps.txt"
echo "Journal                           : $LOGFILE"
echo "Pour l'ouvrir maintenant          : open -e \"$DIR/apps.txt\""
echo
echo "Pour mettre les applications en plein écran sur la Vita, airvita-agent doit avoir"
echo "l'accès Accessibilité : Réglages Système > Confidentialité et sécurité > Accessibilité."
echo "Après une réinstallation, retire puis remets airvita-agent dans cette liste."

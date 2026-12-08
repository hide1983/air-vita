#!/bin/bash
# Arrête et retire airvita-agent (garde apps.txt et tokens.txt).
# Stops and removes airvita-agent (keeps apps.txt and tokens.txt).
# language: AIRVITA_LANG=fr|en, else lang.txt (installer), else macOS
AV_DIR="$HOME/Library/Application Support/AirVita"
if [ -z "$AIRVITA_LANG" ]; then
    AIRVITA_LANG=$(head -c 2 "$AV_DIR/lang.txt" 2>/dev/null || true)
    [ -n "$AIRVITA_LANG" ] || AIRVITA_LANG=$(defaults read -g AppleLanguages 2>/dev/null | sed -n '2s/[^a-z]*\([a-z][a-z]\).*/\1/p')
fi
[ "$AIRVITA_LANG" = fr ] || AIRVITA_LANG=en
t() { if [ "$AIRVITA_LANG" = en ]; then echo "$2"; else echo "$1"; fi; }
PLIST="$HOME/Library/LaunchAgents/com.airvita.agent.plist"
launchctl bootout "gui/$(id -u)/com.airvita.agent" 2>/dev/null || true
rm -f "$PLIST" "$HOME/Library/Application Support/AirVita/airvita-agent" "$HOME/Library/Application Support/AirVita/airvita-vpad"
rm -rf "$HOME/Library/Application Support/AirVita/AirVita Pad.app"
t "airvita-agent désinstallé (apps.txt et tokens.txt sont gardés dans ~/Library/Application Support/AirVita)." "airvita-agent removed (apps.txt and tokens.txt are kept in ~/Library/Application Support/AirVita)."

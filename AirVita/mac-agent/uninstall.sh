#!/bin/bash
# Arrête et retire airvita-agent (garde apps.txt et tokens.txt).
PLIST="$HOME/Library/LaunchAgents/com.airvita.agent.plist"
launchctl bootout "gui/$(id -u)/com.airvita.agent" 2>/dev/null || true
rm -f "$PLIST" "$HOME/Library/Application Support/AirVita/airvita-agent"
echo "airvita-agent désinstallé (apps.txt et tokens.txt sont gardés dans ~/Library/Application Support/AirVita)."

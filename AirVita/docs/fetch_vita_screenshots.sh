#!/bin/bash
# Copie les captures d'écran de la Vita (PS + START) dans docs/screenshots/vita/,
# par le serveur FTP de VitaShell (ouvre VitaShell et appuie sur SELECT).
# Copies the Vita's screenshots (PS + START) into docs/screenshots/vita/,
# through VitaShell's FTP server (open VitaShell and press SELECT).
#
#   bash fetch_vita_screenshots.sh 192.168.1.73
set -euo pipefail
ip="${1:?usage: $0 <Vita IP address shown by VitaShell>}"
base="ftp://$ip:1337/ux0:/picture/SCREENSHOT"
out="$(cd "$(dirname "$0")" && pwd)/screenshots/vita"
mkdir -p "$out"
ftp() { curl -s --disable-epsv --ftp-method nocwd --connect-timeout 5 "$@"; }

list=$(ftp --list-only "$base/") || { echo "VitaShell FTP not reachable at $ip:1337 (VitaShell open, SELECT pressed?)"; exit 1; }
n=0
for entry in $list; do
    entry=${entry%$'\r'}
    case "$entry" in
        *.jpg|*.JPG|*.png|*.PNG|*.bmp|*.BMP) files="$entry"; dir="" ;;
        *) dir="$entry/"; files=$(ftp --list-only "$base/$dir" | tr -d '\r') || continue ;;
    esac
    for f in $files; do
        case "$f" in *.jpg|*.JPG|*.png|*.PNG|*.bmp|*.BMP) ;; *) continue ;; esac
        [ -f "$out/$f" ] && continue
        ftp -o "$out/$f" "$base/$dir$f" && n=$((n + 1)) && echo "  $dir$f"
    done
done
echo "$n new screenshot(s) in $out"

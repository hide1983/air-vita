#!/bin/bash
# Copie les captures d'écran de la Vita (PS + START) dans docs/screenshots/vita/,
# par le serveur FTP de VitaShell (ouvre VitaShell et appuie sur SELECT).
# Copies the Vita's screenshots (PS + START) into docs/screenshots/vita/,
# through VitaShell's FTP server (open VitaShell and press SELECT).
#
#   bash fetch_vita_screenshots.sh 192.168.1.73 [folder on the Vita]
# Folder: ux0:/picture/SCREENSHOT/, with one subfolder per application.
set -uo pipefail
ip="${1:?usage: $0 <Vita IP address shown by VitaShell> [folder, e.g. ux0:/picture/SCREENSHOT/]}"
folder="${2:-}"
port="${FTP_PORT:-1337}"
out="$(cd "$(dirname "$0")" && pwd)/screenshots/vita"
mkdir -p "$out"

# VitaShell lists the current folder whatever LIST is given: change folder first
# (singlecwd: "CWD /ux0:/picture/SCREENSHOT" then LIST / RETR)
ftp() { curl -sS --disable-epsv --ftp-method singlecwd --connect-timeout 5 --max-time 30 "$@"; }

# "ls -l" lines of a folder (VitaShell answers LIST, not always NLST).
# The path goes to VitaShell as "/ux0:/..." ("//" in the URL: absolute path).
list_dir() { ftp "ftp://$ip:$port/${1:+/}$1"; }
names() { awk '{ n = $9; for (i = 10; i <= NF; i++) n = n " " $i; sub(/\r$/, "", n); if (n != "." && n != "..") print substr($1, 1, 1) "\t" n }'; }

if ! root=$(list_dir "" 2>&1); then
    echo "VitaShell FTP not reachable at $ip:$port: $root"
    echo "-> VitaShell open on the Vita, SELECT pressed, same Wi-Fi as the Mac?"
    exit 1
fi

base=""
if [ -n "$folder" ]; then
    case "$folder" in */) ;; *) folder="$folder/" ;; esac
    case "$folder" in ux0:/*) ;; ux0:*) folder="ux0:/${folder#ux0:}" ;; esac
fi
# VitaShell may answer an empty list for a folder that does not exist: keep
# the first folder that has something in it
for b in $folder "ux0:/picture/SCREENSHOT/" "ux0:/picture/"; do
    if [ -n "$(list_dir "$b" 2>/dev/null | names)" ]; then base="$b"; break; fi
    echo "  nothing in $b"
done
if [ -z "$base" ]; then
    echo "What VitaShell answers (for the developer):"
    echo "--- /"; printf '%s\n' "$root" | head -n 8
    echo "--- /ux0:/"; list_dir "ux0:/" 2>&1 | head -n 12
    echo "--- /ux0:/picture/"; list_dir "ux0:/picture/" 2>&1 | head -n 8
    echo "No screenshot found in ux0:/picture/SCREENSHOT/ (take some with PS + START)."
    echo "Give it as second argument, e.g.: $0 $ip ux0:/picture/SCREENSHOT/"
    exit 1
fi
echo "Looking in $base"

n=0
fetch_folder() {   # fetch_folder <ftp path ending with /> <depth>
    local dir="$1" depth="$2" kind name
    while IFS=$'\t' read -r kind name; do
        [ -n "$name" ] || continue
        if [ "$kind" = d ]; then
            [ "$depth" -lt 3 ] && fetch_folder "$dir$name/" $((depth + 1))
            continue
        fi
        case "$name" in *.jpg|*.JPG|*.jpeg|*.png|*.PNG|*.bmp|*.BMP) ;; *) continue ;; esac
        local dest="$out/${name// /_}"
        [ -f "$dest" ] && continue
        if ftp -o "$dest" "ftp://$ip:$port//$dir$name"; then
            n=$((n + 1))
            echo "  $dir$name"
        fi
    done < <(list_dir "$dir" 2>/dev/null | names)
}
fetch_folder "$base" 0
echo "$n new screenshot(s) in $out"

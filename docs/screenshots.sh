#!/usr/bin/env bash
# Renders the README screenshots from the editor page in demo mode.
# Usage: docs/screenshots.sh [output folder]   (default: docs/)
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
out="${1:-$root/docs}"
port=8765
# The window size is the wide layout in ui/index.html (LAYOUTS) and the bar over it.

python3 -m http.server "$port" --bind 127.0.0.1 --directory "$root/ui" >/dev/null 2>&1 &
server=$!
trap 'kill "$server" 2>/dev/null || true' EXIT
sleep 1
kill -0 "$server" 2>/dev/null || { echo "Cannot serve ui/ on port $port" >&2; exit 1; }

for u in dl4 mm4 fm4; do
  google-chrome --headless=new --hide-scrollbars --force-device-scale-factor=2 --window-size=1152,622 \
    --screenshot="$out/$u.png" "http://127.0.0.1:$port/index.html?demo&unit=$u"
done

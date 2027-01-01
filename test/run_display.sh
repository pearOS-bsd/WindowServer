#!/bin/sh
# WindowServer drawing through the display helper (FreeBSD; gmake bridge display-mem first): the helper's picture is what wsshot sees.   sh test/run_display.sh [HELPER [SERVER [SHOT]]]
set -e
cd "$(dirname "$0")/.."
H=${1:-./WindowServerDisplay.mem}; W=${2:-./WindowServer}; S=${3:-./wsshot}
T=$(mktemp -d); DS="$T/display.sock"; SOCK="$T/ws.sock"; DUMP="$T/display.ppm"; SHOT="$T/shot.ppm"
export WS_SOCKET="$SOCK"
WSD_MEM_SIZE=1024x768 WSD_MEM_DUMP="$DUMP" "$H" -s "$DS" & D=$!
WSD=
trap 'kill $D $WSD 2>/dev/null || true' EXIT
i=0; while [ ! -S "$DS" ] && [ $i -lt 50 ]; do i=$((i+1)); sleep 0.1; done
"$W" -t -b bridge -c "$DS" -s "$SOCK" & WSD=$!
i=0; while { [ ! -S "$SOCK" ] || [ ! -s "$DUMP" ]; } && [ $i -lt 100 ]; do i=$((i+1)); sleep 0.1; done
sleep 1
"$S" "$SHOT"
head -3 "$DUMP" | grep -q "1024 768" || { echo "FAIL: the display got no 1024x768 frame"; exit 1; }
cmp "$DUMP" "$SHOT" || { echo "FAIL: the display and the screenshot differ"; exit 1; }
# the helper goes away: WindowServer must not spin, it ends (launchd starts both again)
kill $D; i=0; while kill -0 $WSD 2>/dev/null && [ $i -lt 50 ]; do i=$((i+1)); sleep 0.1; done
if kill -0 $WSD 2>/dev/null; then echo "FAIL: WindowServer still runs without its display"; exit 1; fi
echo "display bridge: ok"

#!/bin/sh
# Starts WindowServer (-t) with a private render socket and runs test_cadelete against it: a context that is released frees its render window and slot,
# 500 windows opened and closed do not grow the server, and a killed client loses its windows.   sh test/run_cadelete.sh
set -e
cd "$(dirname "$0")/.."
T="${TMPDIR:-/tmp}"
SOCK="$T/wsd-cad.$$.sock"; CASOCK="$T/wsd-cad-ca.$$.sock"
export WS_SOCKET="$SOCK" WSD_CA_SOCKET="$CASOCK"
./WindowServer -t -g 640x480 >/dev/null 2>"$T/wsd-cad.$$.log" &
WSD=$!
export WSD_PID=$WSD
trap 'kill $WSD 2>/dev/null || true; rm -f "$SOCK" "$CASOCK" "$T/wsd-cad.$$.log"' EXIT
i=0; while { [ ! -S "$SOCK" ] || [ ! -S "$CASOCK" ]; } && [ $i -lt 50 ]; do i=$((i+1)); sleep 0.1; done
rc=0; ./test_cadelete || rc=$?
[ $rc -eq 0 ] || tail -20 "$T/wsd-cad.$$.log"
exit $rc

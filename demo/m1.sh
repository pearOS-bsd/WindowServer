#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Milestone M1 of "no Mac disk": a Mach-O program draws a window in a root that holds only files built from source, with the dyld cache refused.
# As root, darwinator.ko loaded, ROOT already filled by libsystem/tools/build.sh and demo/build-macho.sh:
#   sh demo/m1.sh ROOT OUTDIR      -> OUTDIR/m1.ppm (screenshot), OUTDIR/files.txt (every path the program looked up)
# Fails when the window does not appear or ROOT holds a /System tree (where the dyld cache and Apple's frameworks would be).
R=$(cd "$(dirname "$0")/.." && pwd); ROOT=$(cd "$1" && pwd) || exit 1; O=$2
[ -n "$O" ] || { echo "usage: $0 ROOT OUTDIR"; exit 1; }
mkdir -p $O $ROOT/tmp $ROOT/dev
mount | grep -q " $ROOT/dev " || mount -t devfs devfs $ROOT/dev
old=$(sysctl -n kern.darwinator.use_cache)
sysctl kern.darwinator.dyld=1 kern.darwinator.use_cache=0 >/dev/null
rm -f $ROOT/tmp/WindowServer.sock $ROOT/*.core
$R/WindowServer -t -s $ROOT/tmp/WindowServer.sock > $O/ws.log 2>&1 &
ws=$!; trap 'kill $ws 2>/dev/null; sysctl kern.darwinator.use_cache=$old >/dev/null; umount $ROOT/dev 2>/dev/null' EXIT
sleep 2
WS_SOCKET=/tmp/WindowServer.sock ktrace -i -f $O/m1.ktrace -t n chroot $ROOT /usr/local/bin/pearwindow 8 > $O/pearwindow.log 2>&1 &
app=$!; sleep 3
export WS_SOCKET=$ROOT/tmp/WindowServer.sock
$R/wswins > $O/windows.txt 2>&1 || true
$R/wsshot $O/m1.ppm
wait $app; st=$?
cat $O/pearwindow.log $O/windows.txt
kdump -f $O/m1.ktrace | sed -n 's/.*NAMI  "\(.*\)"/\1/p' | sort -u > $O/files.txt
chmod -R a+rX $O	# run as root: the caller (CI) must be able to read the results
[ $st -eq 0 ] || { echo "FAIL: pearwindow status $st"; exit 1; }
grep -q "bounds 380,220 520x320" $O/windows.txt || { echo "FAIL: no window on screen"; exit 1; }
# the proof: chroot lets the program see ROOT only, and ROOT holds only what the two build scripts wrote (no Apple binary, no /System)
[ ! -e $ROOT/System ] || { echo "FAIL: $ROOT/System exists"; exit 1; }
(cd $ROOT && find . -type f ! -path "./tmp/*" | sort | xargs sha256 -r)
echo "OK: window drawn by a Mach-O program; screenshot $O/m1.ppm"

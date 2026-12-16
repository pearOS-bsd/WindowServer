#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# libwsclient.dylib and pearwindow as Mach-O, on FreeBSD (llvm21), against the header tree made from Apple's open sources (no Xcode SDK) and
# the libSystem of pearOS-bsd/libsystem.   usage: sh demo/build-macho.sh ROOT [WORK [SKYLIGHT]]
#   ROOT: the tree libsystem/tools/build.sh filled (usr/lib/libSystem.B.dylib); WORK: the open sources + sdk (dyld/tools/sdk); adds usr/local/lib/libwsclient.dylib, usr/local/bin/pearwindow
set -e
R=$(cd "$(dirname "$0")/.." && pwd); ROOT=$1; W=${2:-/root/oss}; SL=${3:-$R/../SkyLight}
[ -n "$ROOT" ] || { echo "usage: $0 ROOT [WORK [SKYLIGHT]]"; exit 1; }
CC=${CC:-/usr/local/llvm21/bin/clang}; LD=${LD64:-/usr/local/llvm21/bin/ld64.lld}
RES=$($CC --print-resource-dir)/include
O=$(mktemp -d); trap 'rm -rf "$O"' EXIT
FL="--target=x86_64-apple-macosx14.0 -O2 -nostdinc -isystem $RES -isystem $W/sdk/usr/include -I$R/include -I$SL/include -DXNU_PLATFORM_MacOSX -DWS_DARWIN_ON_BSD -fno-stack-protector -D_FORTIFY_SOURCE=0 -Wno-nullability-completeness -Wno-availability"
for f in client ipc buffer region evrec compositor_sw; do $CC $FL -c "$R/src/$f.c" -o "$O/$f.o"; done
$CC $FL -c "$R/demo/pearwindow.c" -o "$O/pearwindow.o"
mkdir -p "$ROOT/usr/local/lib" "$ROOT/usr/local/bin"
$LD -arch x86_64 -platform_version macos 14.0 14.0 -syslibroot "$ROOT" -dylib -install_name /usr/local/lib/libwsclient.dylib -o "$ROOT/usr/local/lib/libwsclient.dylib" \
	"$O/client.o" "$O/ipc.o" "$O/buffer.o" "$O/region.o" "$O/evrec.o" "$O/compositor_sw.o" "$ROOT/usr/lib/libSystem.B.dylib"
$LD -arch x86_64 -platform_version macos 14.0 14.0 -syslibroot "$ROOT" -e _main -o "$ROOT/usr/local/bin/pearwindow" "$O/pearwindow.o" "$ROOT/usr/local/lib/libwsclient.dylib" "$ROOT/usr/lib/libSystem.B.dylib"
echo "built $ROOT/usr/local/bin/pearwindow"

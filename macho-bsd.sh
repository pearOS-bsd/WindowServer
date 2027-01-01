#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Builds the Mach-O WindowServer ON FreeBSD (the image build), without a Mac: clang for x86_64-apple-macosx + ld64.lld, the header tree of dyld/tools/sdk made from Apple's
# open sources, text stubs for the libraries (the symbols are looked up at run time in what dyld loads).  On a Mac use `make macho`.
#   sh macho-bsd.sh OUTDIR [WORK]        -> OUTDIR/WindowServer (unsigned: sign it with src/WindowServer.entitlements, iso/tools/pcodesign.py)
# SKYLIGHT, METAL, IOKIT: the checkouts beside this one.  WORK (default /root/oss): fetch-sources.sh, build-migcom.sh, gen-headers.sh and assemble-sdk.sh ran there.
set -e
R="$(cd "$(dirname "$0")" && pwd)"; mkdir -p "${1:?usage: $0 OUTDIR [WORK]}"; O="$(cd "$1" && pwd)"; W="${2:-/root/oss}"
SKYLIGHT="${SKYLIGHT:-$R/../SkyLight}"; METAL="${METAL:-$R/../Metal}"; IOKIT="${IOKIT:-$R/../IOKit}"; I="$W/sdk/usr/include"
CC="${CLANG:-/usr/local/llvm21/bin/clang}"; LD="${LD64:-/usr/local/llvm21/bin/ld64.lld}"; RES="$($CC --print-resource-dir)/include"
[ -f "$I/mach/mach.h" ] || { echo "no header tree in $W (dyld/tools/sdk)" >&2; exit 1; }
mkdir -p "$O/o" "$O/hdr"; cp /usr/include/zlib.h /usr/include/zconf.h "$W/xnu/libsyscall/wrappers/libproc/libproc.h" "$O/hdr/"	# what the tree has not
[ -d "$W/CommonCrypto" ] || git clone -q --depth 1 https://github.com/apple-oss-distributions/CommonCrypto "$W/CommonCrypto"	# vnc.c
mkdir -p "$O/hdr/CommonCrypto"; cp "$W"/CommonCrypto/include/*.h "$O/hdr/CommonCrypto/"
FL="--target=x86_64-apple-macosx14.0 -O2 -std=c99 -nostdinc -isystem $RES -isystem $I -isystem $O/hdr -I$R/include -I$R/src -I$SKYLIGHT/include -I$SKYLIGHT/server -I$METAL/client -I$IOKIT/include
 -DXNU_PLATFORM_MacOSX -D_DEFAULT_SOURCE -D_DARWIN_C_SOURCE -DWS_DARWIN_ON_BSD -DWS_KMS -DWS_BRIDGE -DWS_MACH_SERVICES -fblocks -fno-stack-protector -D_FORTIFY_SOURCE=0 -Wno-nullability-completeness -Wno-availability -Wno-deprecated-declarations"
# the sources are the Makefile's: one list
SRC="$(gmake -s -C "$R" macho-sources SKYLIGHT="$SKYLIGHT" METAL="$METAL" IOKIT="$IOKIT")"
OBJ=""
for f in $SRC; do
	case "$f" in /*) p="$f";; *) p="$R/$f";; esac
	n=$(basename "$f"); o="$O/o/${n%.*}.o"; $CC $FL -c "$p" -o "$o" || { echo "FAILED $f" >&2; exit 1; }
	OBJ="$OBJ $o"
done
tbd() { printf -- "--- !tapi-tbd\ntbd-version: 4\ntargets: [ x86_64-macos ]\ninstall-name: '%s'\nexports:\n  - targets: [ x86_64-macos ]\n    symbols: [ %s ]\n...\n" "$2" "$3" > "$O/$1.tbd"; LIBS="$LIBS $O/$1.tbd"; }
LIBS=""
tbd libSystem /usr/lib/libSystem.B.dylib dyld_stub_binder
tbd libz /usr/lib/libz.1.dylib _compress2
tbd CoreFoundation /System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation _CFRelease
tbd IOKit /System/Library/Frameworks/IOKit.framework/Versions/A/IOKit _IOHIDEventSystemCreate
$LD -arch x86_64 -platform_version macos 14.0 14.0 -e _main -undefined dynamic_lookup -o "$O/WindowServer" $OBJ $LIBS
echo "built $O/WindowServer"

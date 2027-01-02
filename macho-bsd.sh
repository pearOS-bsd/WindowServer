#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Builds the Mach-O WindowServer ON FreeBSD (the image build), without a Mac: clang for x86_64-apple-macosx + ld64.lld, the header tree of dyld/tools/sdk made from Apple's
# open sources, text stubs for the libraries (the symbols are looked up at run time in what dyld loads).  On a Mac use `make macho`.
# The Metal compositor (src/compositor_metal.m, chosen at run time with WSD_COMPOSITOR=metal) takes the Objective-C headers of that tree and the declarations of the Metal API
# that src/compat/Metal/Metal.h has; its shaders, compositor.metal, go beside the program and are compiled by the Metal driver at start.
#   sh macho-bsd.sh OUTDIR [WORK]        -> OUTDIR/WindowServer and OUTDIR/compositor.metal (unsigned: sign it with src/WindowServer.entitlements, iso/tools/pcodesign.py)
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
 -DXNU_PLATFORM_MacOSX -D_DEFAULT_SOURCE -D_DARWIN_C_SOURCE -DWS_DARWIN_ON_BSD -DWS_KMS -DWS_BRIDGE -DWS_MACH_SERVICES -DWS_METAL -fblocks -fno-stack-protector -D_FORTIFY_SOURCE=0 -Wno-nullability-completeness -Wno-availability -Wno-deprecated-declarations"
# the sources are the Makefile's: one list
SRC="$(gmake -s -C "$R" macho-sources SKYLIGHT="$SKYLIGHT" METAL="$METAL" IOKIT="$IOKIT")"
OBJ=""
for f in $SRC; do
	case "$f" in /*) p="$f";; *) p="$R/$f";; esac
	n=$(basename "$f"); o="$O/o/${n%.*}.o"; $CC $FL -c "$p" -o "$o" || { echo "FAILED $f" >&2; exit 1; }
	OBJ="$OBJ $o"
done
# Foundation's headers are the open ones of that tree (ravyn), whose CGFloat is the 32-bit one
if [ ! -d "$O/ravyn" ]; then
	cp -R "$W/sdk/ravyn" "$O/ravyn"
	grep -rl "typedef float CGFloat;" "$O/ravyn" | while read -r f; do sed "s/typedef float CGFloat;/typedef double CGFloat;/" "$f" > "$O/cgfloat.tmp" && cat "$O/cgfloat.tmp" > "$f"; done
fi
$CC --target=x86_64-apple-macosx14.0 -x objective-c -fobjc-runtime=macosx-14.0 -fblocks -O2 -nostdinc -isystem "$RES" -isystem "$I" -isystem "$R/src/compat" -isystem "$O/ravyn" -isystem "$W/sdk/stubs" \
	-isystem "$R/../SDK/include" -I"$R/include" -I"$R/src" -I"$SKYLIGHT/include" -I"$SKYLIGHT/server" -DXNU_PLATFORM_MacOSX -D_DARWIN_C_SOURCE -DWS_DARWIN_ON_BSD -DWS_METAL \
	-Wno-everything -Werror=implicit-function-declaration -Werror=int-conversion -c "$R/src/compositor_metal.m" -o "$O/o/compositor_metal.o" || { echo "FAILED src/compositor_metal.m" >&2; exit 1; }
OBJ="$OBJ $O/o/compositor_metal.o"
cp "$R/src/compositor.metal" "$O/compositor.metal"
tbd() { printf -- "--- !tapi-tbd\ntbd-version: 4\ntargets: [ x86_64-macos ]\ninstall-name: '%s'\nexports:\n  - targets: [ x86_64-macos ]\n    symbols: [ %s ]\n...\n" "$2" "$3" > "$O/$1.tbd"; LIBS="$LIBS $O/$1.tbd"; }
LIBS=""
tbd libSystem /usr/lib/libSystem.B.dylib dyld_stub_binder
tbd libz /usr/lib/libz.1.dylib _compress2
tbd CoreFoundation /System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation _CFRelease
tbd IOKit /System/Library/Frameworks/IOKit.framework/Versions/A/IOKit _IOHIDEventSystemCreate
tbd Foundation /System/Library/Frameworks/Foundation.framework/Versions/C/Foundation _NSLog
tbd Metal /System/Library/Frameworks/Metal.framework/Versions/A/Metal _MTLCreateSystemDefaultDevice
tbd libobjc /usr/lib/libobjc.A.dylib _objc_msgSend
$LD -arch x86_64 -platform_version macos 14.0 14.0 -e _main -undefined dynamic_lookup -o "$O/WindowServer" $OBJ $LIBS
echo "built $O/WindowServer"

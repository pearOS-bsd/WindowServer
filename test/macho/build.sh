#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# On macOS: WindowServer and its protocol tests as x86_64 Mach-O programs that run on pearOS (darwinator; WS_DARWIN_ON_BSD), in a directory of their own.
#   sh test/macho/build.sh OUTDIR      (OUTDIR must not exist; SKYLIGHT, METAL, IOKIT: as for make)
# Then on pearOS:  sh OUTDIR/test/macho/check.sh
set -e
R=$(cd "$(dirname "$0")/../.." && pwd); O=$1
[ -n "$O" ] && [ ! -e "$O" ] || { echo "usage: $0 OUTDIR (must not exist)"; exit 1; }
SKYLIGHT=$(cd "${SKYLIGHT:-$R/../SkyLight}" && pwd); METAL=$(cd "${METAL:-$R/../Metal}" && pwd); IOKIT=$(cd "${IOKIT:-$R/../IOKit}" && pwd)
mkdir -p "$O"; cp -R "$R/Makefile" "$R/display" "$R/src" "$R/include" "$R/test" "$R/docs" "$O/"
make -C "$O" CC="cc -arch ${MACHO_ARCH:-x86_64} -mmacosx-version-min=14.0 -DWS_DARWIN_ON_BSD" SKYLIGHT="$SKYLIGHT" METAL="$METAL" \
	WindowServer test_wire test_interactive test_robust test_golden test_generic test_props test_window_release test_opset26 test_cadelete test_shim test_shim2 test_shim3 test_shim4
# the server with the display backend of the helper (-b bridge); the tests above run the headless one
make -C "$O" CC="cc -arch ${MACHO_ARCH:-x86_64} -mmacosx-version-min=14.0 -DWS_DARWIN_ON_BSD" SKYLIGHT="$SKYLIGHT" METAL="$METAL" IOKIT="$IOKIT" WindowServer.macho compositor.metal metal_compare

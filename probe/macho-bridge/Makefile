# The probe: pws-bridge runs on FreeBSD (gmake freebsd), pws-probe is a Mach-O program built on macOS (make mac).
CFLAGS ?= -O2 -Wall -Wextra
ARCH ?= x86_64
DARWINATOR ?= ../../../darwinator

freebsd: pws-bridge
pws-bridge: bridge.c bridge.h
	cc $(CFLAGS) -I$(DARWINATOR)/src -I/usr/local/include -I/usr/local/include/libdrm -o pws-bridge bridge.c -L/usr/local/lib -ldrm -lgbm -lEGL -lGLESv2

mac: pws-probe metalcompose
pws-probe: probe.c bridge.h
	clang $(CFLAGS) -arch $(ARCH) -mmacosx-version-min=14.0 -o pws-probe probe.c -framework IOSurface -framework CoreFoundation
metalcompose: metalcompose.m
	clang $(CFLAGS) -fobjc-arc -arch $(ARCH) -mmacosx-version-min=14.0 -o metalcompose metalcompose.m -framework Metal -framework IOSurface -framework Foundation

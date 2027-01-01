# Portable: works with BSD make and GNU make.
CC      ?= cc
CFLAGS  ?= -O2 -g
# SkyLight (github.com/pearOS-bsd/SkyLight): the SLS wire headers, the server handlers (server/sls_*.c), the client shim (client/skylight.c)
SKYLIGHT ?= ../SkyLight
COREUI ?= ../CoreUI
# IOKit (github.com/pearOS-bsd/IOKit): the table of HID usages of the Mach-O build's input
IOKIT ?= ../IOKit
# Metal (github.com/pearOS-bsd/Metal): client/pmwc.c, the client of pear-metal-helper (Liquid Glass with QuartzCore's shaders, src/glass_gpu.c)
METAL ?= ../Metal
CFLAGS  += -std=c99 -D_DEFAULT_SOURCE -D_BSD_SOURCE -Wall -Wextra -Iinclude -Isrc -I$(SKYLIGHT)/include -I$(SKYLIGHT)/server -I$(METAL)/client
LDLIBS   = -lm -lpthread
CORE     = src/input.c src/keymap.c src/cursor.c src/fps.c src/compositor_sw.c src/blur.c src/server.c src/shadow.c src/region.c src/ipc.c src/evrec.c src/buffer.c
HDRS = src/peer.h include/ws_mach_front.h include/ws_gl.h include/ws_buffer.h include/ws_evrec.h include/ws.h include/ws_client.h include/ws_backend.h include/ws_ipc.h include/ws_region.h include/mach_compat.h $(SKYLIGHT)/include/sls_wire.h $(SKYLIGHT)/include/sls_msgids.h src/wsd_priv.h $(SKYLIGHT)/server/sls_zero_ndr.h src/bplist.h
OUT          = window
# set by the `kms` target
EXTRA_SRC    =
FAMILIES     = $(SKYLIGHT)/server/sls_ext.c $(SKYLIGHT)/server/sls_session.c $(SKYLIGHT)/server/sls_sessctl.c $(SKYLIGHT)/server/sls_cursor.c $(SKYLIGHT)/server/sls_transition.c $(SKYLIGHT)/server/sls_batch2.c $(SKYLIGHT)/server/sls_window.c $(SKYLIGHT)/server/sls_tap.c $(SKYLIGHT)/server/sls_transaction.c $(SKYLIGHT)/server/sls_golden.c $(SKYLIGHT)/server/sls_blobs.c $(SKYLIGHT)/server/sls_display.c $(SKYLIGHT)/server/sls_display_tpl.c $(SKYLIGHT)/server/sls_display_mac.c $(SKYLIGHT)/server/sls_harvest.c $(SKYLIGHT)/server/sls_generic.c $(SKYLIGHT)/server/sls_hotkey.c $(SKYLIGHT)/server/sls_hotkey_defaults.c $(SKYLIGHT)/server/sls_capture.c $(SKYLIGHT)/server/sls_space.c src/bplist.c src/peer.c src/sandbox.c src/vnc.c $(SKYLIGHT)/server/sls_carender.c $(SKYLIGHT)/server/sls_menubar.c $(SKYLIGHT)/server/sls_statusbar.c src/ca_scene.c
EXTRA_CFLAGS =
EXTRA_LIBS   =

all: WindowServer test_bplist test_window test_interactive test_robust test_compose test_region test_wire test_evrec test_buffer test_diff

WindowServer: $(CORE) src/indicator.c $(EXTRA_SRC) $(FAMILIES) src/wsd.c src/glass_gpu.c $(METAL)/client/pmwc.c $(HDRS)
	$(CC) $(CFLAGS) $(EXTRA_CFLAGS) -o $@ $(CORE) src/indicator.c $(EXTRA_SRC) $(FAMILIES) src/wsd.c src/glass_gpu.c $(METAL)/client/pmwc.c $(EXTRA_LIBS) $(LDLIBS) $$([ "$$(uname -s)" = Darwin ] || echo -lcrypto) -lz

# WindowServer as a Mac (Mach-O) program: the portable core (server, software compositor, SkyLight handlers; headless, or -b bridge), built on macOS, run on pearOS under darwinator
# next to the FreeBSD WindowServer, which stays the default (docs development/WINDOWSERVER-MACHO.md). WS_DARWIN_ON_BSD: the same sequenced packets as native clients.
MACHO_ARCH ?= x86_64
# The Metal compositor is Objective-C against the Mac SDK's Metal: only the build on macOS has it (macho-sources, the FreeBSD build, does not).
MACHO_SRC = $(CORE) src/indicator.c $(FAMILIES) src/backend_bridge.c src/hid_input.c src/mach_front.c src/wsd.c src/glass_gpu.c $(METAL)/client/pmwc.c
# the same list for the build on FreeBSD (macho-bsd.sh)
macho-sources:
	@echo $(MACHO_SRC)
macho: WindowServer.macho compositor.metal
WindowServer.macho: $(MACHO_SRC) src/compositor_metal.m $(HDRS) include/ws_display.h include/ws_metal.h include/ws_mach_front.h $(IOKIT)/include/pear_hid_usage.h src/WindowServer.entitlements
	$(CC) -arch $(MACHO_ARCH) -mmacosx-version-min=14.0 $(CFLAGS) -DWS_DARWIN_ON_BSD -DWS_KMS -DWS_BRIDGE -DWS_MACH_SERVICES -DWS_METAL -I$(IOKIT)/include -o $@ $(MACHO_SRC) -x objective-c src/compositor_metal.m -x none $(LDLIBS) -lz -framework CoreFoundation -framework IOKit -weak_framework Metal -framework Foundation
	codesign -f -s - --entitlements src/WindowServer.entitlements $@
# the shaders of the Metal compositor (src/compositor_metal.m), and its comparison with the software compositor (test/metal_compare.c), both built on macOS
compositor.metal: src/compositor.metal
	cp src/compositor.metal $@
metal_compare: $(CORE) test/metal_compare.c src/compositor_metal.m src/glass_gpu.c $(METAL)/client/pmwc.c $(HDRS) include/ws_metal.h compositor.metal
	$(CC) -arch $(MACHO_ARCH) -mmacosx-version-min=14.0 $(CFLAGS) -DWS_DARWIN_ON_BSD -o $@ $(CORE) test/metal_compare.c src/glass_gpu.c -x objective-c src/compositor_metal.m -x none $(METAL)/client/pmwc.c $(LDLIBS) -framework Metal -framework Foundation

# The display helper of a WindowServer that is a Mac program (display/displayd.c, include/ws_display.h), FreeBSD: kms needs libdrm, .fb the vt(4) framebuffer, .mem is a display in memory for tests.
DISPLAY_SRC = display/displayd.c src/ipc.c src/buffer.c src/compositor_sw.c src/region.c src/vt_switch.c
display-mem: WindowServerDisplay.mem
WindowServerDisplay.mem: $(DISPLAY_SRC) display/display_mem.c include/ws_display.h include/ws_backend.h
	$(CC) $(CFLAGS) -DWS_KMS -o $@ $(DISPLAY_SRC) display/display_mem.c $(LDLIBS)
WindowServerDisplay: $(DISPLAY_SRC) src/backend_kms.c include/ws_display.h include/ws_backend.h
	$(CC) $(CFLAGS) -DWS_KMS `pkg-config --cflags libdrm` -o $@ $(DISPLAY_SRC) src/backend_kms.c `pkg-config --libs libdrm` $(LDLIBS)
WindowServerDisplay.fb: $(DISPLAY_SRC) src/backend_fb.c include/ws_display.h include/ws_backend.h
	$(CC) $(CFLAGS) -DWS_KMS -DWS_FB -o $@ $(DISPLAY_SRC) src/backend_fb.c $(LDLIBS)
# WindowServer drawing through the helper (-b bridge).  Built natively this is how the bridge backend is tested (test/run_display.sh)
bridge: clean
	$(MAKE) WindowServer wsshot EXTRA_SRC=src/backend_bridge.c EXTRA_CFLAGS="-DWS_KMS -DWS_BRIDGE"

test_interactive: src/client.c src/compositor_sw.c src/region.c src/ipc.c src/evrec.c src/buffer.c test/test_interactive.c $(HDRS)
	$(CC) $(CFLAGS) $(EXTRA_CFLAGS) -o $@ src/client.c src/compositor_sw.c src/region.c src/ipc.c src/evrec.c src/buffer.c test/test_interactive.c $(EXTRA_LIBS) $(LDLIBS)

test_generic: src/ipc.c test/test_generic.c $(HDRS)
	$(CC) $(CFLAGS) $(EXTRA_CFLAGS) -o $@ src/ipc.c test/test_generic.c $(LDLIBS)

test_input: $(CORE) test/test_input.c $(HDRS) include/ws_input.h
	$(CC) $(CFLAGS) -o $@ $(CORE) test/test_input.c $(LDLIBS)

test_damage: $(CORE) test/test_damage.c $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(CORE) test/test_damage.c $(LDLIBS)

test_space: $(CORE) test/test_space.c $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(CORE) test/test_space.c $(LDLIBS)

test_lens: $(CORE) test/test_lens.c $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(CORE) test/test_lens.c $(LDLIBS)

test_fxcache: $(CORE) test/test_fxcache.c $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(CORE) test/test_fxcache.c $(LDLIBS)

test_touchpad: $(CORE) src/touchpad.c test/test_touchpad.c include/ws_touchpad.h $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(CORE) src/touchpad.c test/test_touchpad.c $(LDLIBS)

test_xkb: $(CORE) src/xkbmap.c test/test_xkb.c include/ws_xkb.h $(HDRS)
	$(CC) $(CFLAGS) $$(pkg-config --cflags xkbcommon) -o $@ $(CORE) src/xkbmap.c test/test_xkb.c $$(pkg-config --libs xkbcommon) $(LDLIBS)

soak: src/client.c src/compositor_sw.c src/region.c src/ipc.c src/evrec.c src/buffer.c test/soak.c $(HDRS)
	$(CC) $(CFLAGS) -o $@ src/client.c src/compositor_sw.c src/region.c src/ipc.c src/evrec.c src/buffer.c test/soak.c $(LDLIBS)

test_golden: src/ipc.c test/test_golden.c $(HDRS)
	$(CC) $(CFLAGS) $(EXTRA_CFLAGS) -o $@ src/ipc.c test/test_golden.c $(LDLIBS)

test_boxpx: test/test_boxpx.c src/ca_scene.c include/ca_scene.h
	$(CC) $(CFLAGS) -Iinclude -Isrc -o $@ test/test_boxpx.c -lm

test_glass_group: test/test_glass_group.c src/ca_scene.c include/ca_scene.h
	$(CC) $(CFLAGS) -Iinclude -Isrc -o $@ test/test_glass_group.c -lm

test_scroll: test/test_scroll.c src/ca_scene.c include/ca_scene.h
	$(CC) $(CFLAGS) -Iinclude -Isrc -o $@ test/test_scroll.c -lm

test_alpha_follow: $(CORE) test/test_alpha_follow.c $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(CORE) test/test_alpha_follow.c $(LDLIBS)

test_sheet_order: $(CORE) test/test_sheet_order.c $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(CORE) test/test_sheet_order.c $(LDLIBS)

test_remote_cover: $(CORE) test/test_remote_cover.c $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(CORE) test/test_remote_cover.c $(LDLIBS)

test_remote_host: test/test_remote_host.c src/ca_scene.c include/ca_scene.h
	$(CC) $(CFLAGS) -Iinclude -Isrc -o $@ test/test_remote_host.c -lm

test_shield: $(CORE) test/test_shield.c $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(CORE) test/test_shield.c $(LDLIBS)

test_release_owner: $(CORE) test/test_release_owner.c $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(CORE) test/test_release_owner.c $(LDLIBS)

test_masks_round: test/test_masks_round.c src/ca_scene.c include/ca_scene.h
	$(CC) $(CFLAGS) -Iinclude -Isrc -o $@ test/test_masks_round.c -lm

test_portal: test/test_portal.c src/ca_scene.c include/ca_scene.h
	$(CC) $(CFLAGS) -Iinclude -Isrc -o $@ test/test_portal.c -lm
test_chameleon: test/test_chameleon.c src/ca_scene.c include/ca_scene.h
	$(CC) $(CFLAGS) -Iinclude -Isrc -o $@ test/test_chameleon.c -lm

test_roots: test/test_roots.c src/ca_scene.c include/ca_scene.h
	$(CC) $(CFLAGS) -Iinclude -Isrc -o $@ test/test_roots.c -lm

test_glass_host: test/test_glass_host.c src/ca_scene.c include/ca_scene.h
	$(CC) $(CFLAGS) -Iinclude -Isrc -o $@ test/test_glass_host.c -lm

test_under: $(CORE) test/test_under.c $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(CORE) test/test_under.c $(LDLIBS)

test_ctxfree: test/test_ctxfree.c src/ca_scene.c include/ca_scene.h
	$(CC) $(CFLAGS) -Iinclude -Isrc -o $@ test/test_ctxfree.c -lm

test_subtexture: test/test_subtexture.c src/ca_scene.c include/ca_scene.h
	$(CC) $(CFLAGS) -Iinclude -Isrc -o $@ test/test_subtexture.c -lm

test_multiply: test/test_multiply.c src/ca_scene.c include/ca_scene.h
	$(CC) $(CFLAGS) -Iinclude -Isrc -o $@ test/test_multiply.c -lm

test_ringmove: test/test_ringmove.c src/ca_scene.c include/ca_scene.h
	$(CC) $(CFLAGS) -Iinclude -Isrc -o $@ test/test_ringmove.c -lm

test_surface_wrap: test/test_surface_wrap.c src/ca_scene.c include/ca_scene.h
	$(CC) $(CFLAGS) -Iinclude -Isrc -o $@ test/test_surface_wrap.c -lm

test_surface_layer: test/test_surface_layer.c src/ca_scene.c include/ca_scene.h
	$(CC) $(CFLAGS) -Iinclude -Isrc -o $@ test/test_surface_layer.c -lm

test_cmdops: test/test_cmdops.c src/ca_scene.c include/ca_scene.h
	$(CC) $(CFLAGS) -Iinclude -Isrc -o $@ test/test_cmdops.c -lm

test_bplist: test/test_bplist.c src/bplist.c $(HDRS)
	$(CC) $(CFLAGS) $(EXTRA_CFLAGS) -Isrc -o $@ test/test_bplist.c src/bplist.c

test_opset26: src/client.c src/compositor_sw.c src/region.c src/ipc.c src/evrec.c src/buffer.c test/test_opset26.c $(HDRS)
	$(CC) $(CFLAGS) $(EXTRA_CFLAGS) -o $@ src/client.c src/compositor_sw.c src/region.c src/ipc.c src/evrec.c src/buffer.c test/test_opset26.c $(EXTRA_LIBS) $(LDLIBS)

test_window_release: src/client.c src/compositor_sw.c src/region.c src/ipc.c src/evrec.c src/buffer.c test/test_window_release.c $(HDRS)
	$(CC) $(CFLAGS) $(EXTRA_CFLAGS) -o $@ src/client.c src/compositor_sw.c src/region.c src/ipc.c src/evrec.c src/buffer.c test/test_window_release.c $(EXTRA_LIBS) $(LDLIBS)

test_props: src/client.c src/compositor_sw.c src/region.c src/ipc.c src/evrec.c src/buffer.c test/test_props.c $(HDRS)
	$(CC) $(CFLAGS) $(EXTRA_CFLAGS) -o $@ src/client.c src/compositor_sw.c src/region.c src/ipc.c src/evrec.c src/buffer.c test/test_props.c $(EXTRA_LIBS) $(LDLIBS)

test_shim: $(SKYLIGHT)/client/skylight.c src/client.c src/compositor_sw.c src/region.c src/ipc.c src/evrec.c src/buffer.c test/test_shim.c test/shim_api.inc $(SKYLIGHT)/include/SkyLight.h $(HDRS)
	$(CC) $(CFLAGS) $(EXTRA_CFLAGS) -o $@ $(SKYLIGHT)/client/skylight.c src/client.c src/compositor_sw.c src/region.c src/ipc.c src/evrec.c src/buffer.c test/test_shim.c $(EXTRA_LIBS) $(LDLIBS)

test_shim2: $(SKYLIGHT)/client/skylight.c src/client.c src/compositor_sw.c src/region.c src/ipc.c src/evrec.c src/buffer.c test/test_shim2.c test/shim_api2.inc $(SKYLIGHT)/include/SkyLight.h $(HDRS)
	$(CC) $(CFLAGS) $(EXTRA_CFLAGS) -o $@ $(SKYLIGHT)/client/skylight.c src/client.c src/compositor_sw.c src/region.c src/ipc.c src/evrec.c src/buffer.c test/test_shim2.c $(EXTRA_LIBS) $(LDLIBS)

test_shim3: $(SKYLIGHT)/client/skylight.c src/client.c src/compositor_sw.c src/region.c src/ipc.c src/evrec.c src/buffer.c test/test_shim3.c test/shim_api3.inc $(SKYLIGHT)/include/SkyLight.h $(HDRS)
	$(CC) $(CFLAGS) $(EXTRA_CFLAGS) -o $@ $(SKYLIGHT)/client/skylight.c src/client.c src/compositor_sw.c src/region.c src/ipc.c src/evrec.c src/buffer.c test/test_shim3.c $(EXTRA_LIBS) $(LDLIBS)

test_shim4: $(SKYLIGHT)/client/skylight.c src/client.c src/compositor_sw.c src/region.c src/ipc.c src/evrec.c src/buffer.c test/test_shim4.c test/shim_api4.inc $(SKYLIGHT)/include/SkyLight.h $(HDRS)
	$(CC) $(CFLAGS) $(EXTRA_CFLAGS) -o $@ $(SKYLIGHT)/client/skylight.c src/client.c src/compositor_sw.c src/region.c src/ipc.c src/evrec.c src/buffer.c test/test_shim4.c $(EXTRA_LIBS) $(LDLIBS)

test_robust: src/client.c src/compositor_sw.c src/region.c src/ipc.c src/evrec.c src/buffer.c test/test_robust.c $(HDRS)
	$(CC) $(CFLAGS) $(EXTRA_CFLAGS) -o $@ src/client.c src/compositor_sw.c src/region.c src/ipc.c src/evrec.c src/buffer.c test/test_robust.c $(EXTRA_LIBS) $(LDLIBS)

test_cadelete: src/client.c src/compositor_sw.c src/region.c src/ipc.c src/evrec.c src/buffer.c test/test_cadelete.c $(HDRS)
	$(CC) $(CFLAGS) $(EXTRA_CFLAGS) -o $@ src/client.c src/compositor_sw.c src/region.c src/ipc.c src/evrec.c src/buffer.c test/test_cadelete.c $(EXTRA_LIBS) $(LDLIBS)

test_window: src/client.c src/compositor_sw.c src/region.c src/ipc.c src/evrec.c src/buffer.c test/test_window.c $(HDRS)
	$(CC) $(CFLAGS) $(EXTRA_CFLAGS) -o $@ src/client.c src/compositor_sw.c src/region.c src/ipc.c src/evrec.c src/buffer.c test/test_window.c $(EXTRA_LIBS) $(LDLIBS)

test_compose: $(CORE) test/test_compose.c $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(CORE) test/test_compose.c $(LDLIBS)

# FreeBSD display (DRM/KMS) and input (evdev): needs the libdrm package. UNTESTED, see docs/FREEBSD.md.
kms: clean
	$(MAKE) WindowServer test_window EXTRA_SRC="src/backend_kms.c src/evdev.c src/touchpad.c src/vt_switch.c" EXTRA_CFLAGS="-DWS_KMS `pkg-config --cflags libdrm`" EXTRA_LIBS="`pkg-config --libs libdrm`"

# FreeBSD display without a GPU driver: the vt(4) framebuffer (EFI GOP / simplefb: a QEMU window, a UEFI machine without a KMS driver). Input: evdev. No libdrm needed.
fb: clean
	$(MAKE) WindowServer test_window EXTRA_SRC="src/backend_fb.c src/evdev.c src/touchpad.c src/vt_switch.c" EXTRA_CFLAGS="-DWS_KMS -DWS_FB"

test_region: $(CORE) test/test_region.c $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(CORE) test/test_region.c $(LDLIBS)

test_buffer: src/buffer.c src/compositor_sw.c test/test_buffer.c $(HDRS)
	$(CC) $(CFLAGS) -o $@ src/buffer.c src/compositor_sw.c test/test_buffer.c $(LDLIBS)

test_diff: $(CORE) test/test_diff.c $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(CORE) test/test_diff.c $(LDLIBS)

test_evrec: src/evrec.c test/test_evrec.c $(HDRS)
	$(CC) $(CFLAGS) -o $@ src/evrec.c test/test_evrec.c $(LDLIBS)

test_wire: src/compositor_sw.c src/region.c src/ipc.c src/evrec.c src/buffer.c test/test_wire.c $(HDRS)
	$(CC) $(CFLAGS) -o $@ src/compositor_sw.c src/region.c src/ipc.c src/evrec.c src/buffer.c test/test_wire.c $(LDLIBS)

# GPU compositor (OpenGL ES 2 on EGL/GBM, Mesa): needs the mesa-libs and libdrm packages. UNTESTED, see docs/FREEBSD.md.
gl: clean
	$(MAKE) WindowServer test_window test_interactive test_robust EXTRA_SRC=src/compositor_gl.c EXTRA_CFLAGS="-DWS_GL -DWS_GBM -DWS_EGL `pkg-config --cflags egl gbm glesv2`" EXTRA_LIBS="`pkg-config --libs egl gbm glesv2`"

# display, input and GPU compositor together
full: clean
	$(MAKE) WindowServer test_window EXTRA_SRC="src/backend_kms.c src/evdev.c src/touchpad.c src/vt_switch.c src/compositor_gl.c" EXTRA_CFLAGS="-DWS_KMS -DWS_GL -DWS_GBM -DWS_EGL `pkg-config --cflags libdrm egl gbm glesv2`" EXTRA_LIBS="`pkg-config --libs libdrm egl gbm glesv2`"

check: test_masks_round test_sheet_order test_remote_cover test_remote_host test_shield test_indicator test_window_release test_alpha_follow test_multiply test_subtexture test_ringmove test_space test_boxpx test_glass_group test_scroll test_portal test_chameleon test_roots test_glass_host test_under test_ctxfree test_cmdops test_surface_wrap test_surface_layer test_cadelete test_bplist test_input test_touchpad test_fxcache test_lens test_damage test_compose test_region test_evrec test_buffer test_diff WindowServer test_wire test_interactive test_robust test_golden test_generic test_props test_opset26 test_shim test_shim2 test_shim3 test_shim4 test_shim2
	@if [ -d "$(COREUI)" ]; then $(MAKE) -C "$(COREUI)" check; else echo "(CoreUI not found: skipping its tests; COREUI=path of the CoreUI repository)"; fi
	./test_indicator
	./test_subtexture
	./test_glass_host
	./test_remote_cover
	./test_remote_host
	./test_under
	./test_surface_wrap
	./test_ringmove
	./test_multiply
	./test_alpha_follow
	./test_shield
	./test_sheet_order
	./test_space
	./test_input
	./test_touchpad
	./test_fxcache
	./test_lens
	./test_damage 600 1 && ./test_damage 600 2 1 && ./test_damage 600 3 1
	./test_compose
	./test_region
	./test_evrec
	./test_buffer
	./test_diff
	sh test/run_wire.sh
	sh test/run_interactive.sh
	sh test/run_robust.sh
	sh test/run_golden.sh
	sh test/run_one.sh test_generic
	@if pkg-config --exists xkbcommon 2>/dev/null; then $(MAKE) test_xkb && ./test_xkb; else echo 'xkbcommon not found, skipping test_xkb'; fi
	./test_boxpx
	./test_glass_group
	./test_scroll
	./test_portal
	./test_masks_round
	./test_chameleon
	./test_roots
	./test_ctxfree
	./test_cmdops
	./test_surface_layer
	sh test/run_cadelete.sh
	./test_bplist
	sh test/run_one.sh test_props
	sh test/run_one.sh test_window_release
	WSD_OPSET=26 sh test/run_one.sh test_opset26
	sh test/run_shim.sh test_shim shim_basic
	sh test/run_shim.sh test_shim2 shim_api2
	sh test/run_shim.sh test_shim3 shim_api3
	sh test/run_shim.sh test_shim4 shim_api4
	sh test/run_install.sh
	sh test/run_vnc.sh

PREFIX  ?= /usr/local
DESTDIR ?=
# install: the server, the tools, the client library and headers, wsstart and the manual page
install: WindowServer tools_all
	install -d $(DESTDIR)$(PREFIX)/sbin $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(PREFIX)/include/wsbsd $(DESTDIR)$(PREFIX)/lib $(DESTDIR)$(PREFIX)/share/man/man8
	install -m 0755 WindowServer $(DESTDIR)$(PREFIX)/sbin/WindowServer
	install -m 0755 wsspace wsshot wsshow wscarender wsclick wskey wsdrag wswins wshit wsfps wsmove wscursor $(DESTDIR)$(PREFIX)/bin/
	sed 's|%%PREFIX%%|$(PREFIX)|g' dist/wsstart > $(DESTDIR)$(PREFIX)/bin/wsstart && chmod 0755 $(DESTDIR)$(PREFIX)/bin/wsstart
	install -d $(DESTDIR)$(PREFIX)/etc/xdg/fastfetch $(DESTDIR)$(PREFIX)/share/wsbsd $(DESTDIR)$(PREFIX)/etc/profile.d
	install -m 0644 dist/fastfetch.jsonc $(DESTDIR)$(PREFIX)/etc/xdg/fastfetch/config.jsonc
	install -m 0644 dist/neofetch.conf $(DESTDIR)$(PREFIX)/share/wsbsd/neofetch.conf
	install -m 0644 dist/WindowServer.sh $(DESTDIR)$(PREFIX)/etc/profile.d/WindowServer.sh
	sed 's|%%PREFIX%%|$(PREFIX)|g' man/WindowServer.8 > $(DESTDIR)$(PREFIX)/share/man/man8/WindowServer.8
	install -m 0644 include/ws.h include/ws_client.h include/ws_buffer.h include/ws_evrec.h include/ws_region.h include/ws_ipc.h $(SKYLIGHT)/include/sls_wire.h $(SKYLIGHT)/include/sls_msgids.h include/mach_compat.h $(SKYLIGHT)/include/SkyLight.h $(DESTDIR)$(PREFIX)/include/wsbsd/
	install -m 0644 libwsclient.a $(DESTDIR)$(PREFIX)/lib/libwsclient.a

VERSION ?= 0.1
# a relocatable tarball of the installed tree (stage with DESTDIR, tar with the prefix as root)
package:
	rm -rf stage && $(MAKE) install DESTDIR=$(CURDIR)/stage PREFIX=$(PREFIX)
	tar -czf wsbsd-$(VERSION)-$$(uname -s)-$$(uname -m).tar.gz -C stage .
	rm -rf stage

CLIENT_SRC = src/client.c src/compositor_sw.c src/region.c src/ipc.c src/evrec.c src/buffer.c
libwsclient.a: $(CLIENT_SRC) $(HDRS)
	for f in $(CLIENT_SRC); do $(CC) $(CFLAGS) -c -o $${f%.c}.client.o $$f || exit 1; done
	rm -f $@ && ar rcs $@ $(CLIENT_SRC:.c=.client.o)
wsshot: tools/wsshot.c libwsclient.a
	$(CC) $(CFLAGS) -o $@ tools/wsshot.c libwsclient.a $(LDLIBS)
wsshow: tools/wsshow.c libwsclient.a
	$(CC) $(CFLAGS) -o $@ tools/wsshow.c libwsclient.a $(LDLIBS)
carepl: tools/carepl.c src/ca_scene.c include/ca_scene.h
	$(CC) $(CFLAGS) -Iinclude -o $@ tools/carepl.c src/ca_scene.c -lm
caoffline: tools/caoffline.c src/ca_scene.c include/ca_scene.h
	$(CC) $(CFLAGS) -Iinclude -o $@ tools/caoffline.c src/ca_scene.c -lm
wscarender: tools/wscarender.c src/ca_scene.c include/ca_scene.h libwsclient.a
	$(CC) $(CFLAGS) -o $@ tools/wscarender.c src/ca_scene.c libwsclient.a $(LDLIBS)
wsclick: tools/wsclick.c libwsclient.a
	$(CC) $(CFLAGS) -o $@ tools/wsclick.c libwsclient.a $(LDLIBS)
wskey: tools/wskey.c libwsclient.a
	$(CC) $(CFLAGS) -o $@ tools/wskey.c libwsclient.a $(LDLIBS)
wsspace: tools/wsspace.c libwsclient.a
	$(CC) $(CFLAGS) -o $@ tools/wsspace.c libwsclient.a $(LDLIBS)
wsdrag: tools/wsdrag.c libwsclient.a
	$(CC) $(CFLAGS) -o $@ tools/wsdrag.c libwsclient.a $(LDLIBS)
wswins: tools/wswins.c libwsclient.a
	$(CC) $(CFLAGS) -o $@ tools/wswins.c libwsclient.a $(LDLIBS)
wshit: tools/wshit.c libwsclient.a
	$(CC) $(CFLAGS) -o $@ tools/wshit.c libwsclient.a $(LDLIBS)
wsgrey: tools/wsgrey.c libwsclient.a
	$(CC) $(CFLAGS) -o $@ tools/wsgrey.c libwsclient.a $(LDLIBS)
wsfps: tools/wsfps.c libwsclient.a
	$(CC) $(CFLAGS) -o $@ tools/wsfps.c libwsclient.a $(LDLIBS)
wsmove: tools/wsmove.c libwsclient.a
	$(CC) $(CFLAGS) -o $@ tools/wsmove.c libwsclient.a $(LDLIBS)
wscursor: tools/wscursor.c libwsclient.a
	$(CC) $(CFLAGS) -o $@ tools/wscursor.c libwsclient.a $(LDLIBS)
tools_all: wsspace wsshot wsshow wscarender wsclick wskey wsdrag wswins wshit wsfps wsmove wscursor

# start WindowServer, draw the test window through the protocol, save window.ppm (window.png on macOS), stop WindowServer
demo: WindowServer test_window
	OUT="$(OUT)" sh test/run_demo.sh

clean:
	rm -rf stage wsbsd-*.tar.gz; rm -f test_window_release test_input test_touchpad test_fxcache test_lens libwsclient.a src/*.client.o wsshot wsshow wsclick wskey wsdrag test_generic test_space test_alpha_follow test_shield test_sheet_order WindowServer test_window test_interactive test_robust test_golden test_props test_shim test_compose test_region test_wire test_evrec test_buffer test_diff test_bplist carepl out.ppm window.ppm window.png

test_indicator: src/indicator.c test/test_indicator.c include/ws_indicator.h
	$(CC) $(CFLAGS) -o $@ src/indicator.c test/test_indicator.c

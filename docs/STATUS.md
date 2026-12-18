# wsbsd status (2026-10-17)

What it is: `WindowServer`, a window server and compositor for FreeBSD that speaks the macOS WindowServer (SkyLight) wire protocol, plus a client library, test suites and the packaging around it.

## Numbers (approximate, from the repository)
- SkyLight server routines known from the macOS 27 decompile: 728. With a dedicated handler holding real state: about 265 (36%; the recorded replies cover most of the rest correctly). Answered from replies recorded on a real macOS 26 WindowServer: ~280.
  The rest are generated acceptors with the right sizes and a success reply.
- Differential runs against the real server (macOS 26 runner, `lab/state*.scen`, `lab/spaces*.scen`, `lab/wq*.scen`): state2 146/175 replies equal, state3a 100/111, state4 55/67; the differences are mostly macOS 26 vs 27
  (request sizes, ids the 26 server lacks) and routines the real server serves on another port.
- Tests: `make check` (wire conformance, golden replies from the real server, property / window / space / input suites, shim tests, install and VNC tests), a sanitizer fuzz job (random, size-exact, mutated requests), soak (`test/soak.c`).

## Works
AppKit look (GNUstep + `appkit/back-wsd/WsdMacTheme.m`, measured against real AppKit, `docs/UI-MAC.md`): window decorations, push buttons, check boxes, radios, text and search fields, sliders, progress and level bars, steppers, segmented controls, pop-ups, combo boxes, date pickers, table views, group boxes, alerts, menus and the menu bar, `NSVisualEffectView` materials with behind-window blur. Gallery difference against the Mac: 2 to 13 per channel in dark (text rendering floor ~8, date picker 23), up to 20 in light.
Windows (create, move, resize, shapes, levels, ordering, groups, properties), spaces (basic), window rights and grants, tracking areas, event routing (mouse, keys, scroll, flags), input translation from evdev,
software and GL compositors with shadows, rounded corners, alpha and background blur, capture, cursor (images, scale, hide, lock, decouple), WindowQuery with names / displays, hot keys, shared memory regions.
Real applications on it: GNUstep AppKit programs (Sudoku, Gorm, the Terminal in `../terminal`), through the GNUstep back-end in `appkit/back-wsd`.

Hardening: Capsicum sandbox (`-S`), per-connection limits, peer credential check, 0600 socket, VT switching with input discarded on other consoles.
Product: `make install` / `make package`, rc.d script, `wsstart`, `WindowServer(8)`.

## Not done
- Routines needing more of the system: menu bar, display wall / HMD, selective sharing, capture streams, session management beyond the single session.
- Event taps: the registry is real (PlaceTap, PlaceTapOnConnection, Release, Enable, IsEnabled, GetEventTapList, timeout, option; `src/sls_tap.c`); listen-only taps now receive the serialized events as notifications (`docs/EVENT-TAPS.md`); taps that modify events are not served yet.
- Window transforms are rendered (software and GL, affine about the centre), CIColorInvert too; screen zoom only by the software compositor; other CIFilters are stored, not rendered; the cursor scale is.
- KMS / GPU paths compile and run in a VM (software and Mesa llvmpipe) but have never run on real hardware. The CI VM (FreeBSD 14.2 under QEMU) has a Virtio 1.0 GPU (VGA class) but no DRM driver for it: drm-kmod installs, `virtio_gpu` is not a loadable module and `/dev/dri` does not exist (checked in the freebsd-gl job), FreeBSD 15.0 under the same QEMU is the same (no virtio GPU DRM module either), so `-b kms` can only be exercised on real hardware.
- No Quartz (CoreGraphics / Core Animation) and no AppKit of Apple: no Cocoa application has run on it; the Terminal probe shows what is missing (`../terminal/docs/GAPS.md`).
- Version drift: ids and request sizes follow macOS 27, the recorded behaviour comes from macOS 26 (no macOS 27 runner exists yet).

## How to verify
`gmake && gmake check` (FreeBSD or macOS), CI in `.github/workflows/wsbsd.yml`, recordings in `docs/golden/`, scenarios in `lab/`.

## Core Animation over Opal (FreeBSD)
GNUstep QuartzCore (CALayer tree, implicit and explicit animations) renders into a WindowServer window through Opal (`demo/ca_demo.m`, CI job freebsd-quartzcore, screenshots ca-a/ca-b).
Pitfall found: Opal's CGBitmapContext assumes rows `width*4` bytes apart and ignores a padded bytesPerRow, while WindowServer buffers are padded to 128 bytes; draw into a tight buffer and copy the rows (the GNUstep back-end uses Cairo with the real stride and is not affected).

## Keyboard layouts (xkbcommon)
`src/xkbmap.c` + `include/ws_xkb.h` translate macOS key codes and CGEventFlags to text through xkbcommon (`WSD_XKB_LAYOUT`, `WSD_XKB_VARIANT`, `WSD_XKB_OPTIONS`; Option acts as AltGr). The AppKit backend uses it when built with `-DWSD_XKB` (CI does), falling back to the US table. `test_xkb` runs in `make check` when xkbcommon is installed.

## Commands of the render server stream (`ca_scene.c`, QuartzCore 26.7.2)
The table of `CA::Render::Server::CmdStreamMsg::run` has the commands 0 to 0x28; 0x19 and anything above 0x28 is a fatal error for Apple's render server too, so `unknown command 0x40` means that an earlier command or object was read with the wrong length.
- `set_colorspace` (9) is a `decode_colorspace`: i8 kind, then nothing (0, 3), i8 (1) or a CF object (2, 4: ICC data).
- `ImageProvider::set_subimage` (0x17): id, three int32, an object, two int32.
- `GradientLayer`: the cached texture is present when Object flags bit 11 is set; a colorspace always follows.
- `add_animation` (4): layer id and an Animation object. Every class is read to its end (`skip_animation`: Basic 0x05, External 0x11, Group 0x15, Keyframe 0x1b, MatchMove 0x20, MatchProperty 0x21, Spring 0x35, Transition 0x3d, with Array 1, Function 0x13, KeyPathValue 0x1c and the CF types 8 to 13). The server shows the model values; nothing is animated. Images that only an animation carries are read in order with the message's out-of-line data.

## Contents colour and filters of a layer record (`ca_scene.c`, QuartzCore 26.7.2)
Evidence from disassembly (`Render::Layer::encode`, `-[CALayer _copyRenderLayer:...]` with the selector strings read from the shared cache, `OGL::render_contents_background`, `Render::Layer::copy_properties`) and from captured Finder streams.
- `contentsMultiplyColor` is the 0x14 byte block at ext + 0x134 (premultiplied, default white); `contentsSwizzle` `"AAAA"` is bit 0 of the last byte of the extension block. AppKit tints a template image (black with an alpha) with both. The contents colour is texture (swizzled) x Image colour x multiply colour. A captured stream holds the tint of a test symbol (0.1234 0.5678 0.9012, alpha 0.7) exactly, premultiplied.
- The colour of an Image belongs to the Image: a record that refers to it by id keeps it.
- Property groups of a record (bit of the group mask): 0x200 filters, 0x400 background filters, 0x800 compositingFilter, 0x8000 multiply colour and swizzle. A record with the bit replaces the values, also by nothing. A captured appearance change replaces `plusD` by `plusL` this way.
- Test: `test_multiply`.

## Contents that are an IOSurface (RenderBox: SwiftUI `Canvas`, gradients, `drawingGroup`)
Measured 2026-12-14 with the same program on macOS 26.7.2 and on pearOS (its own layer tree is identical on both):
- RenderBox's surface layer has position 0,0 and bounds **0 x 0** on the Mac too.  Its `contentsGravity` is `bottomLeft`, its `contentsRect` picks its piece of a shared (atlas) surface, and the contents are seen at their natural size.
- In the commit the contents are a `Surface` object without a size, and the pixels are a **port of the surface** (`IOSurfaceCreateMachPort`), not a memory entry.  `carender-stub` (repository `d`) looks up the id and sends `IOSURFID` + id in the place of the memory; `ca_scene.c` maps the surface through `/dev/iosurface`.
- `contentsRect` is the vector at index 5 of the extension block's objects; `contentsGravity` is bits 12..15 of the second flag word.
- A surface is drawn into again without new contents (only a new `contentsRect`): the copy is taken again with every record of a layer that shows it.
- Not handled: `contentsScale` (taken as 1); non-resize gravities on layers that have a size; a surface redrawn with no commit at all.
- The mark is not memory: every path that takes "the next port with data" as the pixels of a picture or a queue reads through `ool_load_memory`, which skips it.  Without that the Finder's desktop icons disappeared and Window > Move and Resize failed (e2e s01, s36).

## Remote contexts and WebKit pages (2026-12-18)
Evidence and the whole chase: `docs/development/WEBKIT.md` section 14 (pearOS-bsd/docs); the programs: `tests/webkit/calayerhost`.
- A remote CAContext (`+[CAContext remoteContextWithOptions:]`, no window of the window server) registers like any context (CASRegisterClient 0x9d0a; the context id is a random 32-bit number on the Mac, a counter in `carender-stub`: both are only ever used as a key) and commits normally.  Another process shows it with a `CALayerHost` (layer class 0x1f: flags, port, i32 context id, u8): `ca_scene.c` paints the hosted root inside the host layer.  A context that no window owns gets a render window when it commits (the Dock draws like that); `SkyLight` `server/sls_carender.c` `repaint` now shows the scene again when a `CALayerHost` names it, and `ca_show` releases that window: a remote context is shown only inside its host layer (the first version drew a second copy at the screen origin).
- A `Surface` object (type 0x39 / 0x53) of mode 1 wraps another Surface: the pixels are the inner one's (shared memory or, for an IOSurface of the GPU process, the IOSURFID record that `carender-stub` forwards).  macOS 26 WebKit puts its page tiles into layers that way (`RemoteLayerTreeDrawingAreaMac`: the UI process builds the layers, the GPU process draws into IOSurfaces); before this the tiles were read as a 0 x 0 image and the page showed only its background colour.  Debug: `CA_DEBUG=1` prints `contents: IOSurface N WxH` per layer, `CA_DUMP=dir` keeps every command stream.

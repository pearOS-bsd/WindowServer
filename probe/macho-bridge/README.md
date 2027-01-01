# Feasibility probe: WindowServer as a Mac program, the GPU behind a bridge

A Mach-O program draws on the screen of pearOS through a FreeBSD process that owns the display and the GPU.  Numbers, findings and what
moving the whole WindowServer needs: pearOS-bsd/docs `development/WINDOWSERVER-MACHO.md`.  Probe only: one client, no input, no VT
switching, no hotplug.

| file | runs on | what |
|---|---|---|
| `bridge.c` (`pws-bridge`) | FreeBSD | DRM master, two scan-out buffers, page flips, CPU and GLES composition |
| `probe.c` (`pws-probe`) | pearOS (and macOS for `bench`) | the Mac program: IOSurface window surfaces, drawing, timing |
| `metalcompose.m` | macOS, pearOS | the same scene with Metal, off screen (pearOS: through `pear-metal-helper`) |
| `bridge.h` | both | the protocol |

How memory is shared (no copy between the two processes):
- scan-out: the bridge sends its DRM descriptor with `SCM_RIGHTS`; the client `mmap`s the dumb buffers with it;
- window surfaces: IOSurfaces of the client, opened by the bridge through darwinator's `/dev/iosurface`.

Page flips: the bridge answers a frame only after the flip event, so the client never draws into the buffer on screen.

Build: `make mac` on macOS, `make freebsd` on FreeBSD (pkg `libdrm mesa-libs libglvnd`; `DARWINATOR=` points to a darwinator checkout).
Run on pearOS (GPU driver loaded, the system's WindowServer stopped), as root:

    ./pws-bridge &
    ./pws-probe direct|compose|socket|cpu|gl 600      # PWS_DIRTY=1, PWS_NOFINISH=1, PWS_DUMP=1
    ./pws-probe bench                                  # no bridge; also on macOS
    ./metalcompose 300

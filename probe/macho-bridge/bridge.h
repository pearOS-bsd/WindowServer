/* The protocol of the feasibility probe "WindowServer as a Mac program": a Mach-O client (probe.c) and the FreeBSD process that owns the
 * display and the GPU (bridge.c), over a local stream socket.  Probe only: one client, one request at a time.  BSD-2-Clause. */
#ifndef PWS_BRIDGE_H
#define PWS_BRIDGE_H
#include <stdint.h>

#define PWS_SOCKET "/var/run/pws-bridge.sock"
#define PWS_MAX_LAYERS 16

enum { PWS_HELLO = 1, PWS_PRESENT, PWS_COMPOSE_CPU, PWS_COMPOSE_GL, PWS_PIXELS, PWS_PING, PWS_DUMP };

struct pws_req { uint32_t op, len; };			/* then len bytes */

struct pws_hello {					/* the answer to HELLO; SCM_RIGHTS carries the DRM descriptor */
	uint32_t width, height, stride, gl;
	uint64_t size, offset[2];			/* the two scan-out buffers: mmap(fd, offset) */
	uint32_t back;					/* the buffer the client may draw into */
	char renderer[96];
};

struct pws_layer { uint32_t surface; int32_t x, y; uint32_t dirty; };	/* surface: IOSurfaceGetID; dirty: its pixels changed */
struct pws_compose { uint32_t n, nofinish; struct pws_layer layer[PWS_MAX_LAYERS]; };

struct pws_done {					/* the answer to PRESENT, COMPOSE_*, PIXELS: sent when the flip happened */
	uint32_t status, back;				/* status 0 or errno; back: the next buffer to draw into (PRESENT) */
	uint64_t compose_ns;				/* the bridge's own drawing (GL: upload, draw, glFinish) */
	uint64_t flip_ns;				/* from the page flip request to its event */
	uint64_t flip_time_us;				/* the time in the flip event */
};
#endif

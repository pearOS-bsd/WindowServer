/* SPDX-License-Identifier: BSD-2-Clause
 * The Metal compositor of the window server (src/compositor_metal.m, src/compositor.metal): the Mac's window server composites with Metal.
 * Built into the Mach-O WindowServer only.  The software compositor stays the fallback: for a frame with something this one does not draw,
 * and for good when there is no Metal device or command buffers fail. */
#ifndef WS_METAL_H
#define WS_METAL_H
#include "ws.h"

typedef struct ws_metal ws_metal;
struct ws_metal_times {
	double encode_ms, wait_ms, copy_ms, gpu_ms;
	double upload_ms, new_ms, field_ms;	/* parts of encode_ms: window pixels into textures, new textures, the distance fields of grouped glass */
	double begin_ms, check_ms, cb_ms, walk_ms, cmp_ms;
	int uploads, news, glass; size_t upload_bytes; int w, h;	/* w, h: the rectangle drawn */
};

/* metallib: compositor.metal compiled; NULL: compositor.metallib beside the program, else compositor.metal beside it, compiled at start.  NULL when Metal cannot be used. */
ws_metal *wsm_create(const char *metallib);
void wsm_destroy(ws_metal *);
const char *wsm_describe(const ws_metal *);
/* The frame of the server's windows into screen, which holds the last frame composed on it (only what changed is drawn and copied; the
 * damage tracking is the server's).  0 done; 1 this frame needs the software compositor; -1 Metal failed. */
int wsm_render(ws_metal *, ws_server *, ws_surface *screen);
void wsm_times(const ws_metal *, struct ws_metal_times *);	/* of the last frame that was drawn */
const char *wsm_unsupported(const ws_metal *);			/* why the last frame returned 1 */
#endif

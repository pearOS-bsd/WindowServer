/* SPDX-License-Identifier: BSD-2-Clause
 * The protocol between the two halves of pearOS' window server when WindowServer itself is a Mac (Mach-O) program: it cannot open a DRM device or load Mesa, so a small
 * FreeBSD process (display/displayd.c) owns the display.  On the Mac the window server talks to its display through I/O Kit; this is that driver boundary, private to pearOS.
 * One message per packet (ws_ipc.h), one client.  Pixels never cross the socket (the pointer image excepted): the client maps the buffers with the descriptors of MODE. */
#ifndef WS_DISPLAY_H
#define WS_DISPLAY_H
#include <stdint.h>

#define WSD_DISPLAY_SOCKET "/var/run/wsbsd/display.sock"
#define WSD_DISPLAY_VERSION 1
#define WSD_DISPLAY_CURSOR_MAX 64

enum {
	/* client to display */
	WSDD_PRESENT = 1,	/* a: buffer drawn, x y w h: what changed.  Answered with PRESENTED when the next buffer may be drawn into */
	WSDD_CURSOR_SET,	/* w h (0: hide), x y: hot spot; then w * h premultiplied BGRA pixels.  No answer */
	WSDD_CURSOR_MOVE,	/* x y: top left corner.  No answer */
	WSDD_SET_MODE,		/* take the mode MODE_CHANGED announced.  Answered with MODE */
	WSDD_VT_ACTIVATE,	/* x: switch to that console (vt(4)).  No answer */
	/* display to client */
	WSDD_MODE,		/* the first message, and the answer to SET_MODE: struct ws_display_mode, one descriptor per buffer.  status != 0: SET_MODE failed, no buffers */
	WSDD_PRESENTED,		/* x: the buffer to draw into next */
	WSDD_MODE_CHANGED,	/* w h: the display has a new size */
	WSDD_VT,		/* x: 0 another console is in front (do not draw), 1 this one is back (draw everything) */
};

struct ws_display_msg { uint32_t op, a; int32_t x, y, w, h; };

struct ws_display_mode {
	uint32_t op, version, status, nbuf;	/* op = WSDD_MODE; nbuf 1 or 2 */
	int32_t w, h, back;			/* back: the buffer to draw into */
	uint32_t hw_cursor;			/* 1: CURSOR_SET / CURSOR_MOVE move a plane of the display */
	struct { uint64_t offset, size; uint32_t stride, pad; } buf[2];
};
#endif

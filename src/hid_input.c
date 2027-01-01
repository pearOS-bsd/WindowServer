/* SPDX-License-Identifier: BSD-2-Clause
 * Hardware input of the Mach-O WindowServer, as on the Mac: the window server hosts the HID event system (IOHIDEventSystemCreate / IOHIDEventSystemOpen of IOKit.framework;
 * SkyLight does it in _WSInitialize and takes the events in CGXHIDEventCallback, macOS 26.7.2).  The system serves com.apple.iohideventsystem to every program, and the
 * devices are its services: on pearOS the virtual services of pear-hid-evdev (IOKit/hid-evdev).  Docs: development/WINDOWSERVER-INPUT.md.
 * The callback runs on the event system's queue; the server is one thread, so an event goes through a pipe, as evdev triplets, to the same ws_input as the FreeBSD server's
 * (modifier state, caps lock, pointer acceleration).  It answers wsd.c's evdev calls: one "device", the pipe. */
#if defined(WS_KMS) && defined(WS_BRIDGE) && defined(__APPLE__)
#include "ws_backend.h"
#include "ws_input.h"
#include "pear_hid_usage.h"
#include <CoreFoundation/CoreFoundation.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct __IOHIDEvent *IOHIDEventRef;
typedef struct __IOHIDEventSystem *IOHIDEventSystemRef;
typedef void (*IOHIDEventSystemCallback)(void *target, void *refcon, void *sender, IOHIDEventRef event);
extern IOHIDEventSystemRef IOHIDEventSystemCreate(CFAllocatorRef);
extern Boolean IOHIDEventSystemOpen(IOHIDEventSystemRef, IOHIDEventSystemCallback, void *target, void *refcon, uint32_t options);
extern uint32_t IOHIDEventGetType(IOHIDEventRef);
extern long IOHIDEventGetIntegerValue(IOHIDEventRef, uint32_t field);
extern double IOHIDEventGetFloatValue(IOHIDEventRef, uint32_t field);
extern Boolean IOHIDEventIsAbsolute(IOHIDEventRef);
extern Boolean IOHIDEventIsRepeat(IOHIDEventRef);

enum { HID_KEYBOARD = 3, HID_SCROLL = 6, HID_POINTER = 17 };		/* IOHIDEventType; a field is type << 16 | number */
#define FIELD(type, n) ((uint32_t)(type) << 16 | (n))
#define ABS_RANGE 65535

struct rec { int32_t type, code, value; };
struct ws_evdev { int rd, wr; ws_input in; int in_init; uint32_t buttons; };

static void put(struct rec *r, int *n, int type, int code, int value) { r[*n].type = type; r[*n].code = code; r[*n].value = value; (*n)++; }

static void hid_event(void *target, void *refcon, void *sender, IOHIDEventRef e)
{
	ws_evdev *d = target;
	struct rec r[12];
	int n = 0;
	(void)refcon; (void)sender;
	switch (IOHIDEventGetType(e)) {
	case HID_KEYBOARD: {
		int code = pear_hid_to_evdev((int)IOHIDEventGetIntegerValue(e, FIELD(HID_KEYBOARD, 0)), (int)IOHIDEventGetIntegerValue(e, FIELD(HID_KEYBOARD, 1)));
		if (code < 0) return;
		put(r, &n, WSI_EV_KEY, code, !IOHIDEventGetIntegerValue(e, FIELD(HID_KEYBOARD, 2)) ? 0 : IOHIDEventIsRepeat(e) ? 2 : 1);
		break;
	}
	case HID_POINTER: {
		double x = IOHIDEventGetFloatValue(e, FIELD(HID_POINTER, 0)), y = IOHIDEventGetFloatValue(e, FIELD(HID_POINTER, 1));
		uint32_t b = (uint32_t)IOHIDEventGetIntegerValue(e, FIELD(HID_POINTER, 3));
		if (IOHIDEventIsAbsolute(e)) { put(r, &n, WSI_EV_ABS, 0, (int)(x * ABS_RANGE)); put(r, &n, WSI_EV_ABS, 1, (int)(y * ABS_RANGE)); }
		else { if ((int)x) put(r, &n, WSI_EV_REL, 0, (int)x); if ((int)y) put(r, &n, WSI_EV_REL, 1, (int)y); }
		for (int i = 0; i < 5; i++) if ((b ^ d->buttons) >> i & 1) put(r, &n, WSI_EV_KEY, 0x110 + i, b >> i & 1);	/* BTN_LEFT .. BTN_EXTRA */
		d->buttons = b;
		break;
	}
	case HID_SCROLL: {
		int x = (int)IOHIDEventGetFloatValue(e, FIELD(HID_SCROLL, 0)), y = (int)IOHIDEventGetFloatValue(e, FIELD(HID_SCROLL, 1));
		if (x) put(r, &n, WSI_EV_REL, 6, x);
		if (y) put(r, &n, WSI_EV_REL, 8, y);
		break;
	}
	default:
		return;
	}
	put(r, &n, WSI_EV_SYN, 0, 0);
	if (write(d->wr, r, (size_t)n * sizeof r[0]) < 0) perror("WindowServer: HID event lost");	/* one write below PIPE_BUF: whole */
}

/* the event system takes com.apple.iohideventsystem; until it can (another holder, no bootstrap server yet) it is tried again */
static void *host(void *arg)
{
	ws_evdev *d = arg;
	for (int told = 0; ; sleep(2)) {
		IOHIDEventSystemRef s = IOHIDEventSystemCreate(NULL);
		if (s && IOHIDEventSystemOpen(s, hid_event, d, NULL, 0)) { fprintf(stderr, "WindowServer: HID event system open\n"); return NULL; }
		if (s) CFRelease(s);
		if (!told++) fprintf(stderr, "WindowServer: no HID event system yet (com.apple.iohideventsystem)\n");
	}
}

ws_evdev *ws_evdev_open(const char *dir)
{
	(void)dir;
	ws_evdev *d = calloc(1, sizeof *d);
	int p[2];
	if (!d || pipe(p)) { free(d); return NULL; }
	d->rd = p[0]; d->wr = p[1];
	fcntl(d->rd, F_SETFL, O_NONBLOCK); fcntl(d->rd, F_SETFD, FD_CLOEXEC); fcntl(d->wr, F_SETFD, FD_CLOEXEC);
	pthread_t t;
	if (pthread_create(&t, NULL, host, d)) { close(p[0]); close(p[1]); free(d); return NULL; }
	pthread_detach(t);
	return d;
}

int ws_evdev_count(ws_evdev *d) { (void)d; return 1; }
int ws_evdev_fd(ws_evdev *d, int i) { return i == 0 ? d->rd : -1; }
int ws_evdev_rescan(ws_evdev *d) { (void)d; return -1; }		/* hot plug is the event system's */
void ws_evdev_forget(ws_evdev *d, int i) { (void)d; (void)i; }
void ws_evdev_close(ws_evdev *d) { (void)d; }				/* the event system's queue writes the pipe until the process ends */

int ws_evdev_drain(ws_evdev *d, int i)
{
	struct rec r[64];
	(void)i;
	while (read(d->rd, r, sizeof r) > 0) ;
	return 0;
}

int ws_evdev_dispatch(ws_evdev *d, int i, ws_server *srv, int sw, int sh)
{
	struct rec r[64];
	(void)i;
	if (!d->in_init) {
		ws_input_init(&d->in, sw, sh);
		ws_input_set_abs_range(&d->in, 0, 0, ABS_RANGE); ws_input_set_abs_range(&d->in, 1, 0, ABS_RANGE);
		d->in_init = 1;
	}
	if (d->in.sw != sw || d->in.sh != sh) {
		if (d->in.sw > 0 && d->in.sh > 0) { d->in.x = d->in.x * sw / d->in.sw; d->in.y = d->in.y * sh / d->in.sh; }
		d->in.sw = sw; d->in.sh = sh;
	}
	for (;;) {
		ssize_t n = read(d->rd, r, sizeof r);		/* records are whole: every write is, and the buffer is a multiple */
		if (n < 0) return errno == EAGAIN ? 0 : -1;
		if (n == 0) return -1;
		for (size_t j = 0; j < (size_t)n / sizeof r[0]; j++) {
			if (getenv("WSD_INPUT_LOG") && r[j].type) fprintf(stderr, "WindowServer: input type %d code %d value %d\n", r[j].type, r[j].code, r[j].value);
			if (r[j].type == WSI_EV_KEY && r[j].code == 1 && r[j].value == 1 && (d->in.flags & 0x1c0000u) == 0x1c0000u) {	/* Ctrl+Option+Command+Esc: the rescue console, as evdev.c */
				int fd = open("/var/run/pearos-rescue.trigger", O_WRONLY | O_NONBLOCK);
				if (fd >= 0) { (void)!write(fd, "rescue\n", 7); close(fd); }
				continue;
			}
			ws_input_feed(&d->in, srv, r[j].type, r[j].code, r[j].value);
		}
	}
}
#endif

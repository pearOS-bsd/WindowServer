/* SPDX-License-Identifier: BSD-2-Clause
 * Hardware input of the Mach-O WindowServer, as on the Mac: the window server hosts the HID event system (IOHIDEventSystemCreate / IOHIDEventSystemOpen of IOKit.framework;
 * SkyLight does it in _WSInitialize and takes the events in CGXHIDEventCallback, macOS 26.7.2).  The system serves com.apple.iohideventsystem to every program, and the
 * devices are its services: on pearOS the virtual services of pear-hid-evdev (IOKit/hid-evdev).  Docs: development/WINDOWSERVER-INPUT.md.
 * The callback runs on the event system's queue; the server is one thread, so an event goes through a pipe, as evdev triplets, to the same ws_input as the FreeBSD server's
 * (modifier state, caps lock, pointer acceleration).  It answers wsd.c's evdev calls: one "device", the pipe.
 * Trackpad scrolling (phase, momentum), magnify and rotate go to ws_server_scroll_phase / ws_server_gesture; the events made for Mac programs carry the IOHIDEvent
 * (CGEventCopyIOHIDEvent).  Control + Option + F1..F12 switches the console, as the FreeBSD server does. */
#if defined(WS_KMS) && defined(WS_BRIDGE) && defined(__APPLE__)
#include "ws_backend.h"
#include "ws_input.h"
void wsd_set_hid_event(const void *data, size_t n);	/* wsd.c: the IOHIDEvent behind the events being dispatched */
#include "pear_hid_usage.h"
#include <CoreFoundation/CoreFoundation.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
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
extern uint8_t IOHIDEventGetPhase(IOHIDEventRef);
extern uint32_t IOHIDEventGetScrollMomentum(IOHIDEventRef);
extern CFDataRef IOHIDEventCreateData(CFAllocatorRef, IOHIDEventRef);

enum { HID_KEYBOARD = 3, HID_ROTATION = 5, HID_SCROLL = 6, HID_SCALE = 7, HID_POINTER = 17 };		/* IOHIDEventType; a field is type << 16 | number */
enum { CG_GESTURE_ROTATE = 5, CG_GESTURE_ZOOM = 8 };	/* field 110 of a gesture event */
#define FIELD(type, n) ((uint32_t)(type) << 16 | (n))
#define ABS_RANGE 65535

struct rec { int32_t type, code, value; };
/* one message of the pipe, written whole (below PIPE_BUF): this head, nrec evdev triplets, hidlen bytes of the IOHIDEvent.  kind 0: the triplets; else a scroll with
 * phase or a gesture, in the head */
enum { MSG_RECS, MSG_SCROLL, MSG_GESTURE };
struct msg { uint16_t nrec, hidlen; int32_t kind, phase, momentum, dx, dy, gesture; float value; };
#define MAXREC 12
#define MAXHID 1024
struct ws_evdev { int rd, wr; ws_input in; int in_init; uint32_t buttons; double sx, sy; };

static void put(struct rec *r, int *n, int type, int code, int value) { r[*n].type = type; r[*n].code = code; r[*n].value = value; (*n)++; }

static void send_msg(ws_evdev *d, struct msg *m, const struct rec *r, IOHIDEventRef e)
{
	uint8_t buf[sizeof *m + MAXREC * sizeof *r + MAXHID];
	CFDataRef data = IOHIDEventCreateData(NULL, e);
	size_t hid = data && CFDataGetLength(data) <= MAXHID ? (size_t)CFDataGetLength(data) : 0, n = m->nrec * sizeof *r;
	m->hidlen = (uint16_t)hid;
	memcpy(buf, m, sizeof *m);
	if (n) memcpy(buf + sizeof *m, r, n);
	if (hid) memcpy(buf + sizeof *m + n, CFDataGetBytePtr(data), hid);
	if (data) CFRelease(data);
	if (write(d->wr, buf, sizeof *m + n + hid) < 0) perror("WindowServer: HID event lost");
}

static void hid_event(void *target, void *refcon, void *sender, IOHIDEventRef e)
{
	ws_evdev *d = target;
	struct rec r[MAXREC];
	struct msg m = { 0 };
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
		double x = IOHIDEventGetFloatValue(e, FIELD(HID_SCROLL, 0)), y = IOHIDEventGetFloatValue(e, FIELD(HID_SCROLL, 1));
		uint32_t hm = IOHIDEventGetScrollMomentum(e);
		m.kind = MSG_SCROLL; m.phase = IOHIDEventGetPhase(e);
		m.momentum = hm & 4 ? 3 : hm & 2 ? 1 : hm & 1 ? 2 : 0;	/* HID continue 1, start 2, end 4: kCGMomentumScrollPhase begin 1, continue 2, end 3 */
		/* one line is 10 points, as the Mac translates; the fraction is kept for the next one */
		d->sx += x * 10; d->sy += y * 10;
		m.dx = (int)d->sx; m.dy = (int)d->sy; d->sx -= m.dx; d->sy -= m.dy;
		send_msg(d, &m, NULL, e);
		return;
	}
	case HID_SCALE: case HID_ROTATION: {
		uint32_t t = IOHIDEventGetType(e);
		double z = IOHIDEventGetFloatValue(e, FIELD(t, 2));
		m.kind = MSG_GESTURE; m.phase = IOHIDEventGetPhase(e);
		m.gesture = t == HID_ROTATION ? CG_GESTURE_ROTATE : CG_GESTURE_ZOOM;
		m.value = (float)(t == HID_ROTATION ? z * 180 / M_PI : z);
		send_msg(d, &m, NULL, e);
		return;
	}
	default:
		return;
	}
	put(r, &n, WSI_EV_SYN, 0, 0);
	m.nrec = (uint16_t)n;
	send_msg(d, &m, r, e);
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

static int read_all(int fd, void *p, size_t n) { return n == 0 || read(fd, p, n) == (ssize_t)n ? 0 : -1; }

/* one message: 1 read, 0 none waiting, -1 the pipe is broken */
static int next_msg(ws_evdev *d, struct msg *m, struct rec *r, uint8_t *hid)
{
	ssize_t n = read(d->rd, m, sizeof *m);
	if (n < 0) return errno == EAGAIN ? 0 : -1;
	if (n != sizeof *m || m->nrec > MAXREC || m->hidlen > MAXHID || read_all(d->rd, r, m->nrec * sizeof *r) || read_all(d->rd, hid, m->hidlen)) return -1;
	return 1;
}

int ws_evdev_drain(ws_evdev *d, int i)
{
	struct msg m; struct rec r[MAXREC]; uint8_t hid[MAXHID];
	(void)i;
	while (next_msg(d, &m, r, hid) > 0) ;
	return 0;
}

static void key_record(ws_evdev *d, ws_server *srv, const struct rec *r)
{
	if (r->type == WSI_EV_KEY && r->value == 1) {
		if (r->code == 1 && (d->in.flags & 0x1c0000u) == 0x1c0000u) {	/* Ctrl+Option+Command+Esc: the rescue console, as evdev.c */
			int fd = open("/var/run/pearos-rescue.trigger", O_WRONLY | O_NONBLOCK);
			if (fd >= 0) { (void)!write(fd, "rescue\n", 7); close(fd); }
			return;
		}
		int vt = r->code >= 59 && r->code <= 68 ? r->code - 58 : r->code == 87 ? 11 : r->code == 88 ? 12 : 0;	/* F1..F10, F11, F12 */
		if (vt && (d->in.flags & 0xc0000u) == 0xc0000u && wsd_vt_activate(vt) == 0) return;		/* Control + Option */
	}
	ws_input_feed(&d->in, srv, r->type, r->code, r->value);
}

int ws_evdev_dispatch(ws_evdev *d, int i, ws_server *srv, int sw, int sh)
{
	struct msg m; struct rec r[MAXREC]; uint8_t hid[MAXHID];
	int got;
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
	while ((got = next_msg(d, &m, r, hid)) > 0) {
		int x = (int)d->in.x, y = (int)d->in.y;
		wsd_set_hid_event(hid, m.hidlen);
		if (m.kind == MSG_SCROLL) {
			if (m.phase || m.momentum) ws_server_scroll_phase(srv, x, y, m.dx, m.dy, m.phase, m.momentum);
			else ws_server_scroll(srv, x, y, m.dx, m.dy, 0);
		} else if (m.kind == MSG_GESTURE) ws_server_gesture(srv, x, y, m.gesture, m.phase, m.value);
		else for (int j = 0; j < m.nrec; j++) {
			if (getenv("WSD_INPUT_LOG") && r[j].type) fprintf(stderr, "WindowServer: input type %d code %d value %d\n", r[j].type, r[j].code, r[j].value);
			key_record(d, srv, &r[j]);
		}
		if (m.kind != MSG_RECS && getenv("WSD_INPUT_LOG")) fprintf(stderr, "WindowServer: input %s phase %d momentum %d dx %d dy %d gesture %d value %g\n", m.kind == MSG_SCROLL ? "scroll" : "gesture", m.phase, m.momentum, m.dx, m.dy, m.gesture, (double)m.value);
		wsd_set_hid_event(NULL, 0);
	}
	return got;
}
#endif

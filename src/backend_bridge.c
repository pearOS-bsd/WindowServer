/* SPDX-License-Identifier: BSD-2-Clause
 * The display backend of a WindowServer that cannot open the display itself (the Mach-O one): ws_backend.h over ws_display.h, the FreeBSD helper (display/displayd.c) does
 * the work.  Card name: the helper's socket.  Input does not come from here: in the Mach-O server it is the HID event system (hid_input.c); the native build, which only tests this
 * backend, has none.  The console (VT) is the helper's: it tells with WSDD_VT when another
 * one is in front, and that becomes the signals the server listens for (SIGUSR1 leave, SIGUSR2 come back, as vt_switch.c of the FreeBSD server). */
#if defined(WS_KMS) && defined(WS_BRIDGE)
#include "ws_backend.h"
#include "ws_display.h"
#include "ws_ipc.h"
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/socket.h>

struct ws_kms {
	int fd, nbuf, back, pending, hw_cursor, new_w, new_h;
	ws_surface *buf[2];
};

static ws_kms *g_kms;			/* for the console calls, which have no display argument */

static void lost(void) { fprintf(stderr, "WindowServer: the display helper is gone\n"); exit(1); }

static void send_msg(ws_kms *k, uint32_t op, uint32_t a, int x, int y, int w, int h, const void *data, size_t n)
{
	struct ws_display_msg m = { op, a, x, y, w, h };
	struct iovec v[2] = { { &m, sizeof m }, { (void *)data, n } };
	if (ws_ipc_send(k->fd, v, n ? 2 : 1, NULL, 0)) lost();
}

static void unmap_buffers(ws_kms *k)
{
	for (int i = 0; i < 2; i++) if (k->buf[i]) { ws_surface_free(k->buf[i]); k->buf[i] = NULL; }
}

static int take_mode(ws_kms *k, const struct ws_display_mode *md, const int *fds, int nfds)
{
	if (md->version != WSD_DISPLAY_VERSION || md->status || md->nbuf < 1 || md->nbuf > 2 || nfds != (int)md->nbuf) return -1;
	ws_surface *s[2] = { NULL, NULL };
	for (int i = 0; i < nfds; i++) {
		size_t size = (size_t)md->buf[i].size;
		void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fds[i], (off_t)md->buf[i].offset);
		if (p == MAP_FAILED || !(s[i] = calloc(1, sizeof *s[i]))) {
			perror("WindowServer: map of a display buffer");
			if (p != MAP_FAILED) munmap(p, size);
			if (s[0]) ws_surface_free(s[0]);
			return -1;
		}
		s[i]->w = md->w; s[i]->h = md->h; s[i]->stride = md->buf[i].stride; s[i]->px = p; s[i]->map = p; s[i]->maplen = size;
	}
	unmap_buffers(k);
	k->buf[0] = s[0]; k->buf[1] = s[1]; k->nbuf = (int)md->nbuf; k->back = md->back == 1 && k->nbuf == 2; k->hw_cursor = (int)md->hw_cursor; k->pending = 0;
	return 0;
}

/* one message from the helper; returns its op */
static int read_one(ws_kms *k)
{
	union { uint32_t op; struct ws_display_msg m; struct ws_display_mode md; } u;
	int fds[WS_IPC_MAX_FDS], nfds = 0, op;
	memset(&u, 0, sizeof u);
	ssize_t n = ws_ipc_recv(k->fd, &u, sizeof u, fds, &nfds);
	if (n < (ssize_t)sizeof u.m) lost();
	op = (int)u.op;
	if (op == WSDD_PRESENTED) { k->pending = 0; if (u.m.x >= 0 && u.m.x < k->nbuf) k->back = u.m.x; }
	else if (op == WSDD_VT) kill(getpid(), u.m.x ? SIGUSR2 : SIGUSR1);
	else if (op == WSDD_MODE_CHANGED) { k->new_w = u.m.w; k->new_h = u.m.h; }
	else if (op == WSDD_MODE && (n != (ssize_t)sizeof u.md || take_mode(k, &u.md, fds, nfds))) op = -1;
	for (int i = 0; i < nfds; i++) close(fds[i]);		/* the mappings stay */
	return op;
}

static int wait_mode(ws_kms *k)
{
	for (;;) {
		struct pollfd p = { .fd = k->fd, .events = POLLIN };
		if (poll(&p, 1, 10000) <= 0) return -1;
		int op = read_one(k);
		if (op == WSDD_MODE) return 0;
		if (op < 0) return -1;
	}
}

ws_kms *ws_kms_open(const char *path, int *w, int *h)
{
	ws_kms *k = calloc(1, sizeof *k);
	if (!k) return NULL;
	if (!path || !strncmp(path, "/dev/", 5)) path = WSD_DISPLAY_SOCKET;		/* the default card name belongs to the DRM backend */
	k->fd = ws_ipc_connect(path);
	if (k->fd < 0 || wait_mode(k)) { if (k->fd >= 0) close(k->fd); free(k); return NULL; }
	*w = k->buf[0]->w; *h = k->buf[0]->h;
	g_kms = k;
	return k;
}

int ws_kms_fd(ws_kms *k) { return k->fd; }
ws_surface *ws_kms_back(ws_kms *k) { return k->buf[k->back]; }
int ws_kms_present_ready(ws_kms *k) { return !k->pending; }

int ws_kms_present_rect(ws_kms *k, int x, int y, int w, int h)
{
	if (k->pending) return 1;
	send_msg(k, WSDD_PRESENT, (uint32_t)k->back, x, y, w, h, NULL, 0);
	k->pending = 1;
	return 0;
}
int ws_kms_present(ws_kms *k) { return ws_kms_present_rect(k, 0, 0, k->buf[0]->w, k->buf[0]->h); }

int ws_kms_cursor_supported(ws_kms *k) { return k->hw_cursor; }
int ws_kms_cursor_set(ws_kms *k, const ws_surface *img, int hot_x, int hot_y)
{
	uint8_t px[WSD_DISPLAY_CURSOR_MAX * WSD_DISPLAY_CURSOR_MAX * 4];
	if (!k->hw_cursor) return -1;
	if (!img) { send_msg(k, WSDD_CURSOR_SET, 0, 0, 0, 0, 0, NULL, 0); return 0; }
	if (!img->px || img->w <= 0 || img->h <= 0 || img->w > WSD_DISPLAY_CURSOR_MAX || img->h > WSD_DISPLAY_CURSOR_MAX) return -1;
	for (int y = 0; y < img->h; y++) memcpy(px + (size_t)y * (size_t)img->w * 4, img->px + (size_t)y * img->stride, (size_t)img->w * 4);
	send_msg(k, WSDD_CURSOR_SET, 0, hot_x, hot_y, img->w, img->h, px, (size_t)img->w * (size_t)img->h * 4);
	return 0;
}
int ws_kms_cursor_move(ws_kms *k, int x, int y) { send_msg(k, WSDD_CURSOR_MOVE, 0, x, y, 0, 0, NULL, 0); return 0; }

void ws_kms_pause(ws_kms *k) { (void)k; }
int ws_kms_resume(ws_kms *k) { (void)k; return 0; }
int ws_kms_handle_events(ws_kms *k) { return read_one(k) < 0 ? -1 : 0; }
int ws_kms_poll_mode(ws_kms *k, int *w, int *h)
{
	if (!k->new_w || (k->new_w == k->buf[0]->w && k->new_h == k->buf[0]->h)) return 0;
	*w = k->new_w; *h = k->new_h; return 1;
}
int ws_kms_set_mode(ws_kms *k, int *w, int *h)
{
	send_msg(k, WSDD_SET_MODE, 0, 0, 0, 0, 0, NULL, 0);
	k->new_w = k->new_h = 0;
	if (wait_mode(k)) return -1;
	*w = k->buf[0]->w; *h = k->buf[0]->h; return 0;
}
void ws_kms_close(ws_kms *k) { if (!k) return; g_kms = NULL; unmap_buffers(k); close(k->fd); free(k); }

/* input: hid_input.c */
#ifndef __APPLE__
ws_evdev *ws_evdev_open(const char *dir) { (void)dir; return NULL; }
int ws_evdev_count(ws_evdev *e) { (void)e; return 0; }
int ws_evdev_fd(ws_evdev *e, int i) { (void)e; (void)i; return -1; }
int ws_evdev_dispatch(ws_evdev *e, int i, ws_server *s, int w, int h) { (void)e; (void)i; (void)s; (void)w; (void)h; return -1; }
int ws_evdev_drain(ws_evdev *e, int i) { (void)e; (void)i; return -1; }
int ws_evdev_rescan(ws_evdev *e) { (void)e; return -1; }
void ws_evdev_forget(ws_evdev *e, int i) { (void)e; (void)i; }
void ws_evdev_close(ws_evdev *e) { (void)e; }
#endif
/* console switching: the helper's (see above) */
int wsd_vt_setup(const char *console) { (void)console; return g_kms ? 0 : -1; }
void wsd_vt_release_ack(void) { }
void wsd_vt_acquire_ack(void) { }
void wsd_vt_restore(void) { }
int wsd_vt_activate(int n)
{
	if (!g_kms || n < 1 || n > 16) return -1;
	send_msg(g_kms, WSDD_VT_ACTIVATE, 0, n, 0, 0, 0, NULL, 0);
	return 0;
}
#endif

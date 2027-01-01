/* SPDX-License-Identifier: BSD-2-Clause
 * WindowServerDisplay: the FreeBSD half of a WindowServer that is a Mac program (include/ws_display.h).  It opens the display through the same backend code as the
 * FreeBSD WindowServer (ws_backend.h: src/backend_kms.c, src/backend_fb.c, or the memory display of display/display_mem.c for tests) for one client at a time.
 *   WindowServerDisplay [-s SOCKET] [-c CARD] [-u UID] [-v CONSOLE]     only root and UID (default: its own user) may connect
 * -v /dev/ttyv0: take that console (vt(4), src/vt_switch.c) while a client draws; switching away drops the display and tells the client, and back again.
 * With two buffers that can be mapped by descriptor (DRM) the client draws into the scan-out buffers themselves and a present is a page flip; else it draws into shared
 * memory and what changed is copied. */
#include "ws_backend.h"
#include "ws_display.h"
#include "ws_ipc.h"
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/socket.h>

static volatile sig_atomic_t quit;
static void on_signal(int s) { (void)s; quit = 1; }
static const char *console;
static volatile sig_atomic_t vt_leave, vt_back;
static void on_vt(int s) { if (s == SIGUSR1) vt_leave = 1; else vt_back = 1; }

struct client {
	int fd, w, h, direct, flipping;
	ws_surface *shm;		/* copy mode: what the client draws */
	int shm_fd;
	int dx, dy, dw, dh;		/* copy mode: damage not on the display yet */
};

static void damage(struct client *c, int x, int y, int w, int h)
{
	if (w <= 0 || h <= 0 || x >= c->w || y >= c->h || w > 65536 || h > 65536 || x < -65536 || y < -65536) return;
	int x2 = x + w, y2 = y + h;
	if (x < 0) x = 0;
	if (y < 0) y = 0;
	if (x2 > c->w) x2 = c->w;
	if (y2 > c->h) y2 = c->h;
	if (x2 <= x || y2 <= y) return;
	if (c->dw > 0) {
		if (c->dx < x) x = c->dx;
		if (c->dy < y) y = c->dy;
		if (c->dx + c->dw > x2) x2 = c->dx + c->dw;
		if (c->dy + c->dh > y2) y2 = c->dy + c->dh;
	}
	c->dx = x; c->dy = y; c->dw = x2 - x; c->dh = y2 - y;
}

static int send_msg(int fd, uint32_t op, int x, int w, int h)
{
	struct ws_display_msg m = { op, 0, x, 0, w, h };
	struct iovec v = { &m, sizeof m };
	return ws_ipc_send(fd, &v, 1, NULL, 0);
}

static int send_mode(struct client *c, ws_kms *k, uint32_t status)
{
	struct ws_display_mode md = { .op = WSDD_MODE, .version = WSD_DISPLAY_VERSION, .status = status };
	int fds[2], n = 0;
	if (!status) {
		md.w = c->w; md.h = c->h; md.hw_cursor = (uint32_t)ws_kms_cursor_supported(k);
		int back = 0;
		for (int i = 0; i < 2; i++) {
			uint64_t off, size; uint32_t stride;
			if (ws_kms_buffer(k, i, &fds[i], &off, &size, &stride, &back)) break;
			md.buf[i].offset = off; md.buf[i].size = size; md.buf[i].stride = stride; n++;
		}
		c->direct = n == 2;
		if (c->direct) md.back = back;
		else {
			if (c->shm) { ws_surface_free(c->shm); close(c->shm_fd); }
			c->shm = ws_surface_shm_anon(c->w, c->h, &c->shm_fd);
			if (!c->shm) return -1;
			fds[0] = c->shm_fd; n = 1; md.buf[0].offset = 0; md.buf[0].size = c->shm->maplen; md.buf[0].stride = (uint32_t)c->shm->stride;
		}
		md.nbuf = (uint32_t)n;
	}
	struct iovec v = { &md, sizeof md };
	return ws_ipc_send(c->fd, &v, 1, fds, n);
}

/* copy mode: the damaged part into the display's buffer, then show it.  A display that flips has two buffers: it gets the whole frame. */
static int show(struct client *c, ws_kms *k)
{
	if (!c->dw || !ws_kms_present_ready(k)) return 0;
	ws_surface *b = ws_kms_back(k);
	int x = c->dx, y = c->dy, w = c->dw, h = c->dh;
	if (ws_kms_flips(k)) { x = y = 0; w = c->w; h = c->h; }
	for (int r = y; r < y + h && r < b->h; r++) memcpy(b->px + (size_t)r * b->stride + (size_t)x * 4, c->shm->px + (size_t)r * c->shm->stride + (size_t)x * 4, (size_t)w * 4);
	int rc = ws_kms_present_rect(k, x, y, w, h);
	if (rc == 0) { c->dw = 0; c->flipping = ws_kms_flips(k); }
	return rc;
}

static void serve(int fd, const char *card)
{
	struct client c = { .fd = fd };
	ws_kms *k = ws_kms_open(card, &c.w, &c.h);
	if (!k) { fprintf(stderr, "WindowServerDisplay: cannot open the display %s\n", card); return; }
	if (send_mode(&c, k, 0)) goto out;
	fprintf(stderr, "WindowServerDisplay: client %dx%d, %s\n", c.w, c.h, c.direct ? "draws into the scan-out buffers" : "draws into shared memory");
	int new_w = 0, new_h = 0, owed = 0;	/* owed: a PRESENT not answered yet */
	int vt = console && wsd_vt_setup(console) == 0;
	if (console && !vt) fprintf(stderr, "WindowServerDisplay: %s is not a vt(4) console: no console switching\n", console);
	while (!quit) {
		if (vt_leave) { vt_leave = 0; ws_kms_pause(k); c.flipping = 0; if (send_msg(fd, WSDD_VT, 0, 0, 0)) break; wsd_vt_release_ack(); }
		if (vt_back) { vt_back = 0; wsd_vt_acquire_ack(); if (ws_kms_resume(k)) fprintf(stderr, "WindowServerDisplay: cannot take the display back\n"); if (send_msg(fd, WSDD_VT, 1, 0, 0)) break; }
		struct pollfd p[2] = { { .fd = fd, .events = POLLIN }, { .fd = ws_kms_fd(k), .events = POLLIN } };
		if (poll(p, 2, 1000) < 0) { if (errno == EINTR) continue; break; }
		if (p[1].revents & POLLIN) { ws_kms_handle_events(k); if (ws_kms_present_ready(k)) c.flipping = 0; }
		if (p[0].revents & (POLLIN | POLLHUP)) {
			static uint8_t buf[sizeof(struct ws_display_msg) + WSD_DISPLAY_CURSOR_MAX * WSD_DISPLAY_CURSOR_MAX * 4];
			struct ws_display_msg m; int fds[WS_IPC_MAX_FDS], nfds = 0;
			ssize_t n = ws_ipc_recv(fd, buf, sizeof buf, fds, &nfds);
			for (int i = 0; i < nfds; i++) close(fds[i]);
			if (n < (ssize_t)sizeof m) break;
			memcpy(&m, buf, sizeof m);
			if (m.op == WSDD_PRESENT) {
				if (c.direct) { if (ws_kms_present(k) == 0) c.flipping = ws_kms_flips(k); }
				else damage(&c, m.x, m.y, m.w, m.h);
				owed = 1;
			} else if (m.op == WSDD_VT_ACTIVATE) { if (vt) wsd_vt_activate(m.x); }
			else if (m.op == WSDD_CURSOR_MOVE) ws_kms_cursor_move(k, m.x, m.y);
			else if (m.op == WSDD_CURSOR_SET) {
				if (!m.w || !m.h) ws_kms_cursor_set(k, NULL, 0, 0);
				else if (m.w > 0 && m.h > 0 && m.w <= WSD_DISPLAY_CURSOR_MAX && m.h <= WSD_DISPLAY_CURSOR_MAX && n == (ssize_t)sizeof m + (ssize_t)m.w * m.h * 4) {
					ws_surface img = { .w = m.w, .h = m.h, .stride = (size_t)m.w * 4, .px = buf + sizeof m };
					ws_kms_cursor_set(k, &img, m.x, m.y);
				}
			} else if (m.op == WSDD_SET_MODE) {
				int w = 0, h = 0;
				if (ws_kms_set_mode(k, &w, &h)) { if (send_mode(&c, k, 1)) break; }
				else { c.w = w; c.h = h; c.dw = c.flipping = owed = 0; new_w = new_h = 0; if (send_mode(&c, k, 0)) break; }
			}
		}
		if (!c.direct && show(&c, k) < 0) break;
		if (owed && !c.flipping && (c.direct || !c.dw)) {
			int back = 0;
			if (c.direct) { int f; uint64_t o, s; uint32_t st; ws_kms_buffer(k, 0, &f, &o, &s, &st, &back); }
			if (send_msg(fd, WSDD_PRESENTED, back, 0, 0)) break;
			owed = 0;
		}
		int w, h;
		if (ws_kms_poll_mode(k, &w, &h) && (w != new_w || h != new_h)) { new_w = w; new_h = h; if (send_msg(fd, WSDD_MODE_CHANGED, 0, w, h)) break; }
	}
out:
	wsd_vt_restore();
	if (c.shm) { ws_surface_free(c.shm); close(c.shm_fd); }
	ws_kms_close(k);
	fprintf(stderr, "WindowServerDisplay: client gone\n");
}

int main(int argc, char **argv)
{
	const char *path = WSD_DISPLAY_SOCKET, *card = "/dev/dri/card0";
	uid_t allowed = geteuid();
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-s") && i + 1 < argc) path = argv[++i];
		else if (!strcmp(argv[i], "-c") && i + 1 < argc) card = argv[++i];
		else if (!strcmp(argv[i], "-v") && i + 1 < argc) console = argv[++i];
		else if (!strcmp(argv[i], "-u") && i + 1 < argc) allowed = (uid_t)strtoul(argv[++i], NULL, 10);
		else { fprintf(stderr, "usage: %s [-s socket] [-c card] [-u uid] [-v console]\n", argv[0]); return 64; }
	}
	signal(SIGPIPE, SIG_IGN);
	struct sigaction sa;
	memset(&sa, 0, sizeof sa); sa.sa_handler = on_signal;
	sigaction(SIGTERM, &sa, NULL); sigaction(SIGINT, &sa, NULL);
	sa.sa_handler = on_vt;
	sigaction(SIGUSR1, &sa, NULL); sigaction(SIGUSR2, &sa, NULL);
	int ls = ws_ipc_listen(path);
	if (ls < 0) { perror("WindowServerDisplay: listen"); return 1; }
	if (allowed != geteuid() && chown(path, allowed, (gid_t)-1)) { perror("WindowServerDisplay: chown"); return 1; }
	fprintf(stderr, "WindowServerDisplay: listening on %s\n", path);
	while (!quit) {
		int fd = accept(ls, NULL, NULL);
		if (fd < 0) continue;
		uid_t u; gid_t g;
		if (getpeereid(fd, &u, &g) || (u != 0 && u != allowed)) { close(fd); continue; }
		serve(fd, card);
		close(fd);
	}
	unlink(path);
	return 0;
}

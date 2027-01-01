/* WindowServer: the window server daemon. kqueue loop, SOCK_SEQPACKET + SCM_RIGHTS transport carrying SkyLight-layout MIG messages,
 * shared-memory backing stores, software compositor. Display backend: headless (PPM) or FreeBSD KMS (untested).
 * Protocol facts: docs/SPEC-SLS-WIRE.md. */
#ifdef __FreeBSD__
#include <sys/resource.h>
#include <sys/param.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/ucred.h>
#include <sys/un.h>
#include <sys/sysctl.h>
#include <sys/user.h>
#endif
#include <sys/stat.h>
#include "ca_scene.h"
#include "ws.h"
#include "ws_backend.h"
#include "ws_ipc.h"
#include "ws_region.h"
#include "ws_evrec.h"
#include "ws_input.h"
#include "ws_buffer.h"
#include "ws_indicator.h"
#ifdef WS_METAL
#include "ws_metal.h"
#endif
#ifdef WS_GL
#include "ws_gl.h"
#endif
#include "sls_wire.h"
#include "wsd_priv.h"
#include "peer.h"
#include "ws_mach_front.h"
#include "ws_mach_front.h"
#include "sls_menubar.h"
#include "sls_statusbar.h"
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <time.h>
#include <sys/event.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#ifdef __FreeBSD__
#include <sys/param.h>
#include <sys/ucred.h>
#endif
#include <fcntl.h>
#include <math.h>
#include <pwd.h>
/* Fast user switching, as on the Mac: every account that is signed in has a session (listed in $WSD_SESSION_DIR/sessions, one uid per line, by the session script that is the login window's root side) and
 * one of them owns the console ($WSD_SESSION_DIR/console: its uid, empty while the login window is shown). The windows of the other sessions keep running but are not on the screen and get no input
 * (kCGSSessionOnConsoleKey); the windows of root (the login window) and of the server's user are always shown. A client of a session that is not listed is refused. */
static uid_t sess_uids[32]; static int sess_n; static uid_t console_uid = (uid_t)-1; static int fus_active;       /* fus_active: the session script made the directory (without it every client is shown, as before) */
static void sess_refresh(void)
{
	static double checked; struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); double now = ts.tv_sec + ts.tv_nsec * 1e-9; if (now - checked < 0.2) return; checked = now;
	const char *d = getenv("WSD_SESSION_DIR"); if (!d) d = "/var/run/wsbsd"; char path[256], line[64]; FILE *fp;
	snprintf(path, sizeof path, "%s/sessions", d); sess_n = 0; if ((fp = fopen(path, "r"))) { while (sess_n < 32 && fgets(line, sizeof line, fp)) if (line[0] >= '0' && line[0] <= '9') sess_uids[sess_n++] = (uid_t)strtoul(line, NULL, 10); fclose(fp); }
	snprintf(path, sizeof path, "%s/console", d); console_uid = (uid_t)-1; fus_active = 0; if ((fp = fopen(path, "r"))) { fus_active = 1; if (fgets(line, sizeof line, fp) && line[0] >= '0' && line[0] <= '9') console_uid = (uid_t)strtoul(line, NULL, 10); fclose(fp); }
}
/* what the session dictionary says of a client's session: is it on the console, and is a user logged in there (the login window leaves the console file empty) */
void wsd_session_state(uid_t *uid, int *on_console, int *login_done)
{
	sess_refresh();
	if (fus_active && console_uid != (uid_t)-1 && (*uid == 0 || *uid == geteuid())) *uid = console_uid;	/* a front (wsbridge) connects as root for its clients: the account on the screen */
	*on_console = !fus_active || *uid == console_uid || *uid == 0;
	*login_done = !fus_active || console_uid != (uid_t)-1;
}
static int uid_has_session(uid_t u) { sess_refresh(); for (int i = 0; i < sess_n; i++) if (sess_uids[i] == u) return 1; return 0; }

#define DEFAULT_SOCKET ws_default_socket_path()
#define MAXCONN 128

ws_server *srv;
static int chameleon_source(float rgb[3]) { return srv ? ws_server_chameleon_color(srv, rgb) : 0; }
int wsd_screen_w = 1280, wsd_screen_h = 800;
static ws_surface *screen;
static int running = 1;
int wsd_dirty;
#define dirty wsd_dirty
static void cursors_owner_cleanup(uint32_t owner);
int wsd_vnc_read(ws_server *srv, ws_input *in, int sw, int sh, const char *name);
static int fps_overlay;        /* -F: draw the system-wide frame rate on the screen */
static int mach_services;      /* -m: the Mac's Mach services are this program's own (src/mach_front.c) */
static int mach_services;      /* -m: the Mac's Mach services are this program's own (src/mach_front.c) */
static int test_mode;          /* -t: enables the private test requests (screenshot to a file, input injection, quit) */
static uint8_t rbuf[WS_IPC_RECV_CAP];        /* receive buffer: requests are parsed in place, nothing is allocated per message */

extern int (*ws_owner_visible_hook)(uint32_t owner);
extern void (*ws_space_changed_hook)(uint32_t space);
static conn conns[MAXCONN];
static int conn_is_dock(conn *c);
static int owner_on_console(uint32_t owner)     /* the hook of the server: is a window of this connection shown (its session owns the console, or it is the login window / the server's own) */
{
	for (int i = 0; i < MAXCONN; i++) if (conns[i].fd >= 0 && conns[i].id == owner) { uid_t u = conns[i].uid; int dk = conn_is_dock(&conns[i]) ? 4 : 0; if (u == 0 || u == geteuid()) return (getenv("WSD_NO_SYSTEM_WINDOWS") ? 1 : 3) | dk;       /* root's windows (the login window) show in every space; the dev VM runs everything as root: WSD_NO_SYSTEM_WINDOWS=1 for tests */ sess_refresh(); return (!fus_active || u == console_uid) ? 1 | dk : 0; }
	return 1;
}
static uint32_t next_conn = 1;
void wsd_note_mach(conn *c, uint32_t type, const void *data, uint32_t n);
static void space_changed(uint32_t space)      /* the active space changed: SLS notification 1401 (kCGSNotificationSpaceChanged) to the Mach clients that asked for it; AppKit's full-screen transitions end on it */
{
	(void)space;
	for (int i = 0; i < MAXCONN; i++) if (conns[i].fd >= 0 && conns[i].mach) wsd_note_mach(&conns[i], 1401, NULL, 0);
}

#ifdef WS_GL
static gl_compositor *glc;           /* NULL: the software compositor renders */
static int gl_failures;
#endif
#ifdef WS_METAL
static ws_metal *metalc;       /* -DWS_METAL (the Mach-O server): WSD_COMPOSITOR=metal; NULL: the software compositor renders */
static int metal_failures;
/* Made on a thread of its own: making the Metal device asks the window server (this process, through the Mach services that lead to it) and would wait for the main loop for ever */
static ws_metal *metal_made;
static void *metal_start(void *unused)
{
	(void)unused;
	ws_metal *m = wsm_create(NULL);
	fprintf(stderr, "WindowServer: %s%s\n", m ? "compositor: " : "Metal compositor unavailable, using the software compositor", m ? wsm_describe(m) : "");
	__atomic_store_n(&metal_made, m, __ATOMIC_RELEASE);
	return NULL;
}
#endif

/* Renders the scene (windows only) into dst: GL when available (with a software fallback for a failed frame), else software.
 * The cursor is separate: it is blended afterwards when with_cursor is set (screenshots, no hardware cursor plane). */
static void render_frame(ws_surface *dst, int with_cursor)
{
	int done = 0;
#ifdef WS_GL
	if (glc) {
		if (compositor_render_frame(glc, srv) == 0 && glc_read_pixels(glc, dst) == 0) { gl_failures = 0; done = 1; ws_server_force_full(srv); }
		else if (++gl_failures >= 3) { fprintf(stderr, "WindowServer: GL compositor keeps failing, falling back to software\n"); glc_destroy(glc); glc = NULL; }
	}
#endif
#ifdef WS_METAL
	if (!metalc && __atomic_load_n(&metal_made, __ATOMIC_ACQUIRE)) metalc = __atomic_exchange_n(&metal_made, NULL, __ATOMIC_ACQ_REL);
	if (!done && metalc) {		/* 1: a frame it does not draw (the software compositor does this one) */
		int r = wsm_render(metalc, srv, dst);
		if (r == 0) { metal_failures = 0; done = 1; }
		else if (r < 0 && ++metal_failures >= 3) { fprintf(stderr, "WindowServer: the Metal compositor keeps failing, falling back to software\n"); wsm_destroy(metalc); metalc = NULL; }
		if (r != 0 && getenv("WSD_METAL_DEBUG")) fprintf(stderr, "WindowServer: software frame: %s\n", wsm_unsupported(metalc));
		if (getenv("WSD_METAL_STATS") && metalc && r == 0) { struct ws_metal_times t; wsm_times(metalc, &t); fprintf(stderr, "metal frame: encode %.2f wait %.2f copy %.2f GPU %.2f ms\n", t.encode_ms, t.wait_ms, t.copy_ms, t.gpu_ms); }
	}
#endif
	if (!done) ws_compose_scene(srv, dst);
	if (ws_ind_mask()) {                                       /* the privacy indicator: above every window, every frame */
		int sc = dst->w >= 2560 ? 2 : 1;
		ws_ind_draw(dst, sc);
		ws_server_overdraw(srv, (ws_rect){ dst->w - 24 * sc - 7 * sc, 11 * sc - 7 * sc, 14 * sc, 14 * sc });
	}
	if (with_cursor) ws_draw_cursor(srv, dst);
}

/* The composed pixels of a part of the screen (without the windows that exclude themselves from capture), in a new shared memory object of w * h BGRA pixels: its descriptor, -1 on failure */
int wsd_capture_shm(int x, int y, int w, int h, int with_cursor)
{
	render_frame(screen, with_cursor);
	int fd = -1; ws_surface *out = ws_surface_shm_anon(w, h, &fd);
	if (!out) return -1;
	ws_fill(out, (ws_rect){ 0, 0, w, h }, 0, 0, 0, 0);
	ws_copy(out, 0, 0, screen, (ws_rect){ x, y, w, h });
	ws_capture_apply_exclusions(srv, out, x, y);
	ws_surface_free(out);
	return fd;
}

/* shared buffers registered by clients (the IOSurface counterpart) and the surface slots bound to them */
#define MAXBUF 256
#define MAXSURF 512
static ws_buffer bufs[MAXBUF];
static uint32_t next_buf = 1;
typedef struct { int used; uint32_t wid, sid; int kind; uint32_t a, b; uint32_t owner; int32_t ox, oy; uint8_t opaque; float alpha; } surf;
static surf surfs[MAXSURF];
static uint32_t next_sid = 0x100;                   /* the real server's CGXCreateSurfaceID starts at 0x100 (recorded) */

static ws_buffer *buf_by_id(uint32_t id) { for (int i = 0; i < MAXBUF; i++) if (bufs[i].id == id && id) return &bufs[i]; return NULL; }
static surf *surf_find(uint32_t wid, uint32_t sid) { for (int i = 0; i < MAXSURF; i++) if (surfs[i].used && surfs[i].wid == wid && surfs[i].sid == sid) return &surfs[i]; return NULL; }
static void surf_unbind(surf *sf) { if (sf->kind == SLS_BIND_CONTEXT) ws_window_set_content(srv, sf->wid, NULL, 0); sf->kind = 0; sf->a = sf->b = 0; }
static void buf_release(ws_buffer *b)
{
#ifdef WS_GL
	if (glc) glc_forget_buffer(glc, b->id);
#endif
	if (b->cpu) ws_server_drop_content(srv, b->cpu);
	for (int i = 0; i < MAXSURF; i++) if (surfs[i].used && surfs[i].kind == SLS_BIND_CONTEXT && surfs[i].b == b->id) { surfs[i].kind = 0; surfs[i].b = 0; }
	ws_buffer_close(b);
	memset(b, 0, sizeof *b);
}
void wsd_rights_cleanup(uint32_t cid);
static void owner_cleanup(uint32_t owner)
{
	wsd_rights_cleanup(owner);
	{ unsigned g0 = ws_ind_generation(); ws_ind_owner_cleanup(owner); if (ws_ind_generation() != g0) ws_server_invalidate(srv); }      /* the indicator lasts as long as its connection */
	sls_ext_owner_cleanup(owner);
	cursors_owner_cleanup(owner);
	for (int i = 0; i < MAXSURF; i++) if (surfs[i].used && surfs[i].owner == owner) surfs[i].used = 0;
	for (int i = 0; i < MAXBUF; i++) if (bufs[i].id && bufs[i].owner == owner) buf_release(&bufs[i]);
}






/* ---- registered cursors (SetRegisteredCursor & co.): named cursors, per connection or global; the image is BGRA premultiplied ---- */
typedef struct {
	int used, global; uint32_t owner;
	char name[SLS_CURSOR_NAME_MAX + 1];
	uint32_t cols, rows, frames, wpts, hpts, duration; int hotx_px, hoty_px;
	uint8_t *px;                                                  /* cols * rows * frames pixels, frames stacked vertically */
} cursor_entry;
#define MAXCURSORS 64
static cursor_entry cursors[MAXCURSORS];

static cursor_entry *cursor_find(uint32_t owner, const char *name)
{
	cursor_entry *g = NULL;
	for (int i = 0; i < MAXCURSORS; i++) if (cursors[i].used && !strcmp(cursors[i].name, name)) {
		if (!cursors[i].global && cursors[i].owner == owner) return &cursors[i];          /* the connection's own cursor first */
		if (cursors[i].global) g = &cursors[i];
	}
	return g;
}
static void cursor_free(cursor_entry *e) { free(e->px); memset(e, 0, sizeof *e); }
static void cursors_owner_cleanup(uint32_t owner) { for (int i = 0; i < MAXCURSORS; i++) if (cursors[i].used && !cursors[i].global && cursors[i].owner == owner) cursor_free(&cursors[i]); }
/* a connection that closed, or whose process is gone: everything it owns goes (buffers, surfaces, windows, cursors, its render scene) */
static void drop_conn(ws_server *srv_, conn *c, int cals_)
{
	int fd = c->fd;
	owner_cleanup(c->id);                                   /* its buffers and surfaces go too */
	ws_release_owner(srv_, c->id);                          /* a client going away takes its windows with it */
	if (c->efd >= 0) close(c->efd);
	if (fd >= 0) close(fd);
	c->fd = -1; c->efd = -1;
	if (cals_ >= 0 && c->mach) { int cp = c->cpid ? c->cpid : c->pid; if (cp > 0 && !wsd_conn_by_client_pid(cp)) wsd_ca_client_closed(srv_, cp); }	/* a client that was killed: its render windows and layers go now */
}
/* a client that was killed with SIGKILL and not waited for is a zombie: its socket (through wsbridge, a process of its own) stays open and kill(pid, 0) succeeds, so its windows stayed on the screen for as long as
 * its parent did not wait (the ghost windows of the e2e tests).  Once a second the connections of processes that are gone or zombies are closed here. */
static int reap_dead_conns(ws_server *srv_, int cals_)
{
	int any = 0;
	for (int i = 0; i < MAXCONN; i++) {
		conn *c = &conns[i];
		if (c->fd < 0 || !c->mach || c->cpid <= 0 || !wsd_pid_gone(c->cpid)) continue;
		fprintf(stderr, "WindowServer: the client %d (connection %u) is gone: its windows are released\n", c->cpid, c->id);
		drop_conn(srv_, c, cals_); any = 1;
	}
	return any;
}

/* the cursor image the screen shows: the first frame, scaled to its size in points, hotspot converted from pixels to points */
static void cursor_apply(const cursor_entry *e)
{
	int w = (int)e->wpts, h = (int)e->hpts;
	ws_surface *img = ws_surface_new(w, h);
	if (!img) return;
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			uint32_t sx = (uint32_t)((uint64_t)x * e->cols / (uint32_t)w), sy = (uint32_t)((uint64_t)y * e->rows / (uint32_t)h);
			memcpy(img->px + (size_t)y * img->stride + (size_t)x * 4, e->px + ((size_t)sy * e->cols + sx) * 4, 4);
		}
	ws_server_set_cursor_image(srv, img, (int)((double)e->hotx_px / e->cols * w), (int)((double)e->hoty_px / e->rows * h));
	ws_surface_free(img);
}

/* the name in a name request: offset@0x20 ignored, length@0x24, bytes@0x28; size must be pad4(length) + extra */
static int cursor_name(const mach_msg_header_t *h, const uint8_t *buf, size_t len, uint32_t extra, char *out)
{
	if ((h->msgh_bits & MACH_MSGH_BITS_COMPLEX) || len != h->msgh_size || h->msgh_size < 0x28 || h->msgh_size > 0xa8 + extra) return 0;
	uint32_t n; memcpy(&n, buf + 0x24, 4);
	if (n > SLS_CURSOR_NAME_MAX || h->msgh_size != ((n + 3) & ~3u) + 0x28 + extra) return 0;
	memcpy(out, buf + 0x28, n); out[n] = 0;
	out[strnlen(out, n)] = 0;
	return 1;
}

static int do_cursor_register(conn *c, const uint8_t *buf, size_t len)
{
	const mach_msg_header_t *h = (const mach_msg_header_t *)buf;
	if (!(h->msgh_bits & MACH_MSGH_BITS_COMPLEX) || len < 0x68 || h->msgh_size < 0x68 || h->msgh_size > 0xe8 || len < h->msgh_size) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
	uint32_t count, nlen, oolsize; uint8_t otype = buf[0x27];
	memcpy(&count, buf + 0x18, 4); memcpy(&oolsize, buf + 0x28, 4); memcpy(&nlen, buf + 0x38, 4);
	if (count != 1) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
	if (otype != MACH_MSG_OOL_DESCRIPTOR) return reply_simple(c->fd, h, MIG_TYPE_ERROR);
	if (nlen > SLS_CURSOR_NAME_MAX) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
	uint32_t P = (nlen + 3) & ~3u;
	if (h->msgh_size != P + 0x68 || len != (size_t)h->msgh_size + oolsize) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
	uint32_t f[11]; memcpy(f, buf + 0x3c + P, sizeof f);                  /* global, set_now, cols, rows, wpts, hpts, hotx, hoty, npix, frames, duration */
	if (f[8] != oolsize / 4) return reply_simple(c->fd, h, MIG_TYPE_ERROR);
	uint32_t cols = f[2], rows = f[3], wpts = f[4], hpts = f[5], frames = f[9], npix = f[8];
	if (wpts > 0x400 || hpts > 0x400 || !wpts || !hpts || !cols || !rows || !frames || (uint64_t)cols * rows * frames > npix) return reply_simple(c->fd, h, CGS_ERROR_ILLEGAL_ARGUMENT);   /* 1001 */
	char name[SLS_CURSOR_NAME_MAX + 1]; memcpy(name, buf + 0x3c, nlen); name[nlen] = 0; name[strnlen(name, nlen)] = 0;
	cursor_entry tmp = { .used = 1, .global = (uint8_t)f[0], .owner = c->id, .cols = cols, .rows = rows, .frames = frames, .wpts = wpts, .hpts = hpts,
	                     .duration = f[10], .hotx_px = (int)f[6], .hoty_px = (int)f[7] };
	snprintf(tmp.name, sizeof tmp.name, "%s", name);
	tmp.px = malloc((size_t)cols * rows * frames * 4);
	if (!tmp.px) return reply_simple(c->fd, h, CGS_ERROR_FAILURE);
	memcpy(tmp.px, buf + h->msgh_size, (size_t)cols * rows * frames * 4);
	if (name[0]) {                                                        /* replaces an entry of the same name and scope */
		for (int i = 0; i < MAXCURSORS; i++) if (cursors[i].used && !strcmp(cursors[i].name, name) && cursors[i].global == tmp.global && (tmp.global || cursors[i].owner == c->id)) cursor_free(&cursors[i]);
		cursor_entry *slot = NULL;
		for (int i = 0; i < MAXCURSORS && !slot; i++) if (!cursors[i].used) slot = &cursors[i];
		if (!slot) { free(tmp.px); return reply_simple(c->fd, h, CGS_ERROR_FAILURE); }
		*slot = tmp;
		if (f[1]) cursor_apply(slot);
	} else if (f[1]) { cursor_apply(&tmp); free(tmp.px); }
	else { free(tmp.px); return reply_simple(c->fd, h, 1001); }           /* an unnamed cursor must be set at once */
	return reply_value(c->fd, h, f[1] ? (int32_t)ws_cursor_serial(srv) : 0);
}

static int do_cursor_get_data(conn *c, const mach_msg_header_t *h, const cursor_entry *e)
{
	uint32_t bytes = e->cols * e->rows * e->frames * 4;
	uint8_t m[0x58]; memset(m, 0, sizeof m);
	mach_msg_header_t *r = (mach_msg_header_t *)m;
	fill_reply_header(r, h, sizeof m, 1);
	uint32_t one = 1; memcpy(m + 0x18, &one, 4);                          /* descriptor count */
	m[0x24] = 0; m[0x25] = 1; m[0x26] = 0; m[0x27] = MACH_MSG_OOL_DESCRIPTOR;
	memcpy(m + 0x28, &bytes, 4);
	memcpy(m + 0x2c, &WS_NDR, 8);
	uint32_t v[9] = { e->cols, e->rows * e->frames, e->wpts, e->hpts,                    /* size in points first, then the hotspot (verified live) */
	                  (uint32_t)((double)e->hotx_px / e->cols * e->wpts), (uint32_t)((double)e->hoty_px / e->rows * e->hpts), bytes, e->frames, e->duration };
	memcpy(m + 0x34, v, sizeof v);
	struct iovec iov[2] = { { m, sizeof m }, { e->px, bytes } };         /* out-of-line data follows the message in the same datagram */
	return ws_ipc_send(c->fd, iov, 2, NULL, 0);
}

#define conn_by_id wsd_conn_by_id

/* The click state of mouse events (CGEvent field 1, NSEvent clickCount): the Mac's HID system counts it, not the application: a press of the same button within the click
 * time (kIOHIDClickTimeKey, 0.5 s, down to down) and the click space (a few points) of the last press of that window continues the series (2 = double click), anything
 * else starts a new one; the release carries the count of its press.  Every mouse event used to say 1, so no double click ever reached AppKit. */
static int g_click_state = 1;
static void count_click(const ws_event *e)
{
	static struct { int64_t ms; int x, y, n, b; ws_wid wid; } last;
	if (e->type != WS_EV_MOUSE_DOWN) return;
	struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); int64_t ms = (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000; int b = (e->buttons & 2) ? 2 : (e->buttons & 4) ? 4 : 1;
	if (last.n && ms - last.ms < 30) return;						/* the same press offered a second time (another owner of the event) */
	if (last.n && last.b == b && last.wid == e->wid && ms - last.ms <= 500 && abs(e->x - last.x) <= 4 && abs(e->y - last.y) <= 4) { last.n++; }
	else { last.n = 1; last.b = b; last.wid = e->wid; last.x = e->x; last.y = e->y; }
	last.ms = ms; g_click_state = last.n;
}
/* listen-only event taps: every event queued for a window is also serialized as a CGEvent record and offered to the taps (src/sls_tap.c) */
static void tap_deliver(const ws_event *e)
{
	int cg; uint8_t rec[512]; size_t n = 0; ws_rect f = { 0, 0, 0, 0 }; ws_window_frame(srv, e->wid, &f);
	float gx = (float)(f.x + e->x), gy = (float)(f.y + e->y);
	switch (e->type) {
	case WS_EV_MOUSE_MOVE: cg = (e->buttons & 1) ? 6 : (e->buttons & 2) ? 7 : 5; n = ws_evrec_make_mouse(rec, sizeof rec, cg, gx, gy, e->flags, 0, 0, 0); break;      /* a move with a button down is a drag */
	case WS_EV_MOUSE_DOWN: cg = (e->buttons & 2) ? 3 : 1; n = ws_evrec_make_mouse(rec, sizeof rec, cg, gx, gy, e->flags, g_click_state, (e->buttons & 2) ? 1 : 0, 0); break;
	case WS_EV_MOUSE_UP: cg = (e->buttons & 2) ? 4 : 2; n = ws_evrec_make_mouse(rec, sizeof rec, cg, gx, gy, e->flags, g_click_state, (e->buttons & 2) ? 1 : 0, 0); break;
	case WS_EV_KEY_DOWN: cg = 10; n = ws_evrec_make_key(rec, sizeof rec, 1, e->key, e->flags, gx, gy, 0, 0, 0x0a); break;
	case WS_EV_KEY_UP: cg = 11; n = ws_evrec_make_key(rec, sizeof rec, 0, e->key, e->flags, gx, gy, 0, 0, 0x0a); break;
	default: return;
	}
	if (n && !ws_server_shielded(srv)) sls_tap_deliver(cg, rec, n);        /* no tap sees what happens on the login window */
}



/* the character of a CGKeyCode on the US keyboard (ANSI layout; shift selects the upper row): the keyboard fields of a CGEvent carry it and AppKit inserts it from there */
static int cgkey_char(int code, uint32_t flags)
{
	static const char lo[] = "asdfhgzxcv\0bqweryt123465=97-80]ou[ip\rlj'k;\\,/nm.\t `\177";
	static const char up[] = "ASDFHGZXCV\0BQWERYT!@#$^%+(&_*)}OU{IP\rLJ\"K:|<?NM>\t ~\177";
	if (code < 0 || code >= (int)sizeof lo - 1) return 0;
	return (flags & 0x20000) ? up[code] : lo[code];
}
/* The datagram form of a CGEvent record: the records of ws_evrec (CGEventCreateData form, every word big-endian) become the body of a kind 0 datagram of the Mac's SkyLight (measured on a Mac,
 * SwiftUI/docs/EVIDENCE.md, 69th pass): the leading word and the tags and the integers are little-endian, the pairs of floats keep their big-endian bytes, a 64-bit integer is little-endian.
 * Field 0x33 is the window number, 0x34 the event number, 0x39 the location in the window; the rest of the record is the one of ws_evrec. */
static size_t evrec_to_datagram(const uint8_t *r, size_t n, uint8_t *o, size_t cap, uint32_t wid, uint32_t evno, float lx, float ly, uint64_t ts)
{
	size_t i = 4, w = 4;
	if (n < 4 || cap < n + 16) return 0;
	o[0] = 0; o[1] = 0; o[2] = 0; o[3] = 3;
	while (i + 4 <= n) {
		uint32_t t = (uint32_t)r[i] << 24 | (uint32_t)r[i + 1] << 16 | (uint32_t)r[i + 2] << 8 | r[i + 3];
		unsigned kind = t >> 16, top = (t >> 14) & 3, id = t & 0x3fff; i += 4;
		memcpy(o + w, &t, 4); w += 4;				/* the tag, little-endian */
		if ((t & 0xffff) == WS_EV_TAG_HID) {			/* the attached IOHIDEvent: bytes, as they are */
			size_t bytes = (kind + 3u) & ~3u;
			if (i + bytes > n || w + bytes > cap) return 0;
			memcpy(o + w, r + i, bytes); i += bytes; w += bytes;
		} else if (top == 1 && kind > 1) {				/* an array of 32-bit integers (the 15 data words of an AppKit-defined event, field 0x54): each word little-endian */
			if (i + 4 * kind > n || w + 4 * kind > cap) return 0;
			for (unsigned k = 0; k < kind; k++) { uint32_t v = (uint32_t)r[i] << 24 | (uint32_t)r[i + 1] << 16 | (uint32_t)r[i + 2] << 8 | r[i + 3]; i += 4; memcpy(o + w, &v, 4); w += 4; }
		} else if (top == 1 || (top == 3 && kind == 1)) {
			uint32_t v; if (i + 4 > n) return 0; v = (uint32_t)r[i] << 24 | (uint32_t)r[i + 1] << 16 | (uint32_t)r[i + 2] << 8 | r[i + 3]; i += 4;
			if (id == 0x33) v = wid; else if (id == 0x34) v = evno;
			memcpy(o + w, &v, 4); w += 4;
		} else {
			if (i + 8 > n) return 0;
			if (top == 3) {					/* a pair of floats: the bytes stay as they are */
				if (id == 0x39) { uint32_t a, b; memcpy(&a, &lx, 4); memcpy(&b, &ly, 4); for (int k = 0; k < 4; k++) { o[w + k] = (uint8_t)(a >> (24 - 8 * k)); o[w + 4 + k] = (uint8_t)(b >> (24 - 8 * k)); } }
				else memcpy(o + w, r + i, 8);
				w += 8;
			} else {					/* a 64-bit integer */
				uint64_t v = (uint64_t)r[i] << 56 | (uint64_t)r[i + 1] << 48 | (uint64_t)r[i + 2] << 40 | (uint64_t)r[i + 3] << 32 | (uint64_t)r[i + 4] << 24 | (uint64_t)r[i + 5] << 16 | (uint64_t)r[i + 6] << 8 | r[i + 7];
				if ((id == 0x3a || id == 0xa9) && ts) v = ts;
				memcpy(o + w, &v, 8); w += 8;
			}
			i += 8;
		}
	}
	return w;
}
/* the window server moved a window of a Mac client itself (the status bar layout): its AppKit is told with an AppKit-defined event, subtype 4 (NSEventSubtypeWindowMoved), for that
 * window, as on the Mac (decompiled: -[NSWindow _internalHandleAppKitDefinedEvent:] -> -_windowMoved: -> NSCGSWindow -frame); without it NSStatusBarWindow keeps the frame it had. */
/* the end of a drag the window server did (SLSPackagesDragWindowRelativeToMouse): AppKit's monitor of the drag (-[NSWindow _dragWindowRelativeToMouseDown:options:completionHandler:]) ends it on a mouse up or on an
 * AppKit-defined event of subtype 0x15 (decompiled block); the button of the application's tracking went up inside the window server, so the application is told with that event, for the window */
void wsd_tell_window_drag_end(uint32_t wid)
{
	conn *c = wsd_conn_by_id(ws_window_owner(srv, wid));
	ws_rect f = { 0, 0, 0, 0 };
	uint8_t rec[256], dg[384];
	static uint32_t evno2 = 0x7b000;
	if (!c || !c->mach || c->efd < 0) return;
	ws_window_frame(srv, wid, &f);
	size_t n = ws_evrec_make_appkit(rec, sizeof rec, 0x15, wid, (float)f.x, (float)f.y, 0, 0);
	struct timespec tsp; clock_gettime(CLOCK_MONOTONIC, &tsp);
	size_t dn = n ? evrec_to_datagram(rec, n, dg, sizeof dg, wid, ++evno2, (float)f.x, (float)f.y, (uint64_t)tsp.tv_sec * 1000000000ull + (uint64_t)tsp.tv_nsec) : 0;
	if (dn) wsd_datagram_push(c, 0, dg, (uint32_t)dn);
	if (getenv("WSD_TRACE")) fprintf(stderr, "WindowServer: drag of window %u ended: AppKit-defined event (subtype 0x15) to conn %u\n", wid, c->id);
}

void wsd_tell_window_moved(uint32_t wid)
{
	conn *c = wsd_conn_by_id(ws_window_owner(srv, wid));
	ws_rect f = { 0, 0, 0, 0 };
	uint8_t rec[256], dg[384];
	static uint32_t evno = 0x7a000;
	if (!c || !c->mach || c->efd < 0) return;
	ws_window_frame(srv, wid, &f);
	wsd_window_state_moved(wid);					/* the origin SkyLight reads (before the event: AppKit asks for the frame when it handles it) */
	size_t n = ws_evrec_make_appkit(rec, sizeof rec, 4, wid, (float)f.x, (float)f.y, 0, 0);
	struct timespec tsp; clock_gettime(CLOCK_MONOTONIC, &tsp);			/* a time of now: NSCGSWindow keeps the time of the last frame change and an older event would not count */
	size_t dn = n ? evrec_to_datagram(rec, n, dg, sizeof dg, wid, ++evno, (float)f.x, (float)f.y, (uint64_t)tsp.tv_sec * 1000000000ull + (uint64_t)tsp.tv_nsec) : 0;
	if (dn) wsd_datagram_push(c, 0, dg, (uint32_t)dn);
	if (getenv("WSD_TRACE")) fprintf(stderr, "WindowServer: window %u moved to %d,%d: AppKit-defined event (window moved) to conn %u\n", wid, f.x, f.y, c->id);
}
void wsd_datagram_push(conn *c, uint32_t kind, const void *payload, uint32_t n);
/* events queued for a window are also pushed to its owner's event channel, if the connection opened one */
extern ws_wid sls_render_bound_window(ws_wid rw);
extern void sls_remote_views_check(ws_server *s);
extern ws_wid sls_render_remote_target(ws_server *s, ws_wid host, int x, int y, int key, int *rx, int *ry);
/* the pointer and the keyboard over a remote view (a CALayerHost) go to the window of the view service (sls_render_remote_target); a button pressed there keeps them until it is released */
static uint32_t remote_retarget(ws_event *ev, uint32_t owner)
{
	static ws_wid host, to; static int dx, dy;
	int key = ev->type == WS_EV_KEY_DOWN || ev->type == WS_EV_KEY_UP || ev->type == WS_EV_FLAGS;
	if (!key && ev->type != WS_EV_MOUSE_MOVE && ev->type != WS_EV_MOUSE_DOWN && ev->type != WS_EV_MOUSE_UP && ev->type != WS_EV_SCROLL && ev->type != WS_EV_GESTURE) return owner;
	ws_wid r = 0; int rx = 0, ry = 0;
	if (to && ev->wid == host && (ev->type == WS_EV_MOUSE_UP || (ev->type == WS_EV_MOUSE_MOVE && ev->buttons))) { r = to; rx = ev->x - dx; ry = ev->y - dy; }
	else r = sls_render_remote_target(srv, ev->wid, ev->x, ev->y, key, &rx, &ry);
	if (ev->type == WS_EV_MOUSE_DOWN) { to = r; host = ev->wid; dx = ev->x - rx; dy = ev->y - ry; }
	else if (ev->type == WS_EV_MOUSE_UP && !ev->buttons) to = 0;
	uint32_t o = r ? ws_window_owner(srv, r) : 0;
	if (!o) return owner;
	ev->wid = r;
	if (!key) { ev->x = rx; ev->y = ry; }
	return o;
}
/* the IOHIDEvent whose translation is being dispatched (hid_input.c): the events it makes for Mac programs carry it, as on the Mac */
static const void *g_hid; static size_t g_hid_len;
void wsd_set_hid_event(const void *p, size_t n) { g_hid = p; g_hid_len = n; }

static void push_event(void *ctx, uint32_t owner, const ws_event *e0)
{
	(void)ctx;
	ws_event ev = *e0; const ws_event *e = &ev;
	if (owner == 0 && ev.wid && ev.wid == sls_menubar_window()) {	/* a click on the menu bar goes to the application whose bar it is: a client of the Mac gets a mouse event of no window (window 0, the location in
									 * screen coordinates), as on the Mac; the AppKit of pearOS tracks its menus in the window it draws the bar into, so it gets the event there (the bar is at 0,0: the same coordinates) */
		owner = sls_menubar_shown_owner(); conn *oc = conn_by_id(owner); ev.wid = oc && oc->mach ? 0 : sls_menubar_shown_image(); }
	if (owner == 0) { ws_wid b = sls_render_bound_window(ev.wid); if (b) { ev.wid = b; owner = ws_window_owner(srv, b); } }
	if (ev.type == WS_EV_MOUSE_DOWN && ev.wid && sls_statusbar_is_item(ev.wid)) sls_menubar_clear_forced_inactive();	/* a click on a status item ends a forced inactive bar (PKGRetargetEventForStatusItems on the Mac) */	/* the keyboard focus can sit on the render window that shows a client's window: its events are the client window's */
	count_click(e); tap_deliver(e);
	ws_rect at = { 0, 0, 0, 0 }; ws_window_frame(srv, ev.wid, &at);
	int scx = at.x + ev.x, scy = at.y + ev.y;		/* the place on the screen, before the event may go to a remote view's window */
	if (ev.type == WS_EV_MOUSE_DOWN || ev.type == WS_EV_KEY_DOWN) sls_remote_views_check(srv);	/* the program of a remote view hears that it was covered before the click or the key arrives */
	owner = remote_retarget(&ev, owner);
	conn *c = conn_by_id(owner);
	if (getenv("WSD_TRACE")) fprintf(stderr, "WindowServer: event %d for window %u -> owner %u (%s)\n", e->type, (unsigned)e->wid, owner, c ? (c->efd >= 0 ? "pushed" : "no event channel") : "no connection");
	if (!c || c->efd < 0) return;
	if (c->mach && !getenv("WSD_NO_MAC_DG")) {		/* the SkyLight of the Mac takes the events as serialized CGEvents from the datagram stream (woken by a message on its notification port) */
		int cg; uint8_t rec[1024]; size_t n = 0;
		float gx = (float)scx, gy = (float)scy;
		switch (e->type) {
		case WS_EV_MOUSE_MOVE: cg = (e->buttons & 1) ? 6 : (e->buttons & 2) ? 7 : 5; n = ws_evrec_make_mouse(rec, sizeof rec, cg, gx, gy, e->flags, 0, 0, 0); break;      /* a move with a button down is a drag */
		case WS_EV_MOUSE_DOWN: cg = (e->buttons & 2) ? 3 : 1; n = ws_evrec_make_mouse(rec, sizeof rec, cg, gx, gy, e->flags, g_click_state, (e->buttons & 2) ? 1 : 0, 0); break;
		case WS_EV_MOUSE_UP: cg = (e->buttons & 2) ? 4 : 2; n = ws_evrec_make_mouse(rec, sizeof rec, cg, gx, gy, e->flags, g_click_state, (e->buttons & 2) ? 1 : 0, 0); break;
		case WS_EV_SCROLL: cg = 22; n = ws_evrec_make_scroll(rec, sizeof rec, gx, gy, e->flags, e->dx, e->dy, e->continuous, 0); if (n) ws_evrec_set_scroll_phase(rec, n, e->key & 0xff, e->key >> 8); break;
		case WS_EV_GESTURE: { float v; memcpy(&v, &e->dx, 4); cg = 29; n = ws_evrec_make_gesture(rec, sizeof rec, gx, gy, e->flags, e->key & 0xff, e->key >> 8, v, 0); break; }
		case WS_EV_KEY_DOWN: cg = 10; n = ws_evrec_make_key(rec, sizeof rec, 1, e->key, e->flags, gx, gy, 0, cgkey_char(e->key, e->flags), 0x0a); break;
		case WS_EV_KEY_UP: cg = 11; n = ws_evrec_make_key(rec, sizeof rec, 0, e->key, e->flags, gx, gy, 0, cgkey_char(e->key, e->flags), 0x0a); break;
		default: break;
		}
		if (n && g_hid_len) n = ws_evrec_attach_hid(rec, n, sizeof rec, g_hid, g_hid_len);
		if (n) {
			static uint32_t evno = 0x597db; uint8_t dg[1200]; struct timespec tsp; clock_gettime(CLOCK_MONOTONIC, &tsp);
			size_t dn = evrec_to_datagram(rec, n, dg, sizeof dg, e->wid, ++evno, (float)e->x, (float)e->y, (uint64_t)tsp.tv_sec * 1000000000ull + (uint64_t)tsp.tv_nsec);
			if (dn) wsd_datagram_push(c, 0, dg, (uint32_t)dn);
			if (getenv("WSD_TRACE")) fprintf(stderr, "WindowServer:   datagram (kind 0) with a CGEvent record of %zu bytes for the Mac client\n", n); }
		return;
	}
	if (e->type == WS_EV_GESTURE) return;		/* the programs of pearOS' own protocol have no gesture events */
	wsx_event_msg m; memset(&m, 0, sizeof m);
	m.h.msgh_bits = MACH_MSG_TYPE_MOVE_SEND_ONCE; m.h.msgh_size = sizeof m; m.h.msgh_id = WSX_EVENT_PUSH;
	m.ndr = WS_NDR; m.type = e->type; m.wid = e->wid; m.x = e->x; m.y = e->y; m.buttons = e->buttons; m.key = e->key; m.flags = e->flags; m.dx = e->dx; m.dy = e->dy; m.continuous = e->continuous;
	struct iovec v = { &m, sizeof m };
	{ int rc = ws_ipc_send(c->efd, &v, 1, NULL, 0); if (getenv("WSD_TRACE")) fprintf(stderr, "WindowServer:   send on the event channel: %d (errno %d)\n", rc, rc ? errno : 0); }                     /* non-blocking: a full channel drops the event */
}

/* volume and mute keys: an NSSystemDefined event for the session's event taps (the BezelServices agent of d is one), no key event for any window, as on the Mac */
static void tap_aux_key(void *ctx, int nx_key, int down, int repeat)
{
	uint8_t rec[512]; int cx = 0, cy = 0;
	(void)ctx;
	ws_cursor_pos(srv, &cx, &cy);
	size_t n = ws_evrec_make_system(rec, sizeof rec, 8, ws_server_modifier_flags(srv), (float)cx, (float)cy, nx_key << 16 | (down ? 0x0a : 0x0b) << 8 | (repeat != 0), -1);
	if (n) sls_tap_deliver(14, rec, n);
}

conn *wsd_conn_by_id(uint32_t id);
/* hot keys (after the event taps, as on the Mac): the press goes to the connection that registered it as a system-defined event of subtype 6 (data1: its id) and to no window; the release and repeats of that key are swallowed */
static int hot_key_filter(int key, int down)
{
	static uint8_t held[256];
	uint32_t owner; uint64_t id;
	if (key < 0 || key > 255) return 0;
	if (!down) { int was = held[key]; held[key] = 0; return was; }
	if (held[key]) return 1;
	if (!sls_hotkey_match(key, ws_server_modifier_flags(srv), &owner, &id)) return 0;
	conn *c = wsd_conn_by_id(owner);
	if (!c || !c->mach || c->efd < 0) return 0;
	held[key] = 1;
	uint8_t rec[512], dg[640]; int cx = 0, cy = 0; struct timespec tsp;
	static uint32_t evno = 0x7c000;
	ws_cursor_pos(srv, &cx, &cy);
	size_t n = ws_evrec_make_system(rec, sizeof rec, 6, ws_server_modifier_flags(srv), (float)cx, (float)cy, (int32_t)id, (int32_t)id);
	clock_gettime(CLOCK_MONOTONIC, &tsp);
	size_t dn = n ? evrec_to_datagram(rec, n, dg, sizeof dg, 0, ++evno, (float)cx, (float)cy, (uint64_t)tsp.tv_sec * 1000000000ull + (uint64_t)tsp.tv_nsec) : 0;
	if (dn) wsd_datagram_push(c, 0, dg, (uint32_t)dn);
	if (getenv("WSD_TRACE")) fprintf(stderr, "WindowServer: hot key: keycode %d to conn %u, id %llu\n", key, owner, (unsigned long long)id);
	return 1;
}

static int tap_key_filter(void *ctx, int key, int down)
{
	(void)ctx;
	if (ws_server_shielded(srv)) return 0;        /* no tap or hot key behind the login window: the key goes to its window */
	if (!ws_key_window(srv)) {		/* no window has the keyboard: the event goes to no window, but a session tap sees every key on the Mac (Spotlight's Command-Space works on an empty desktop); listen-only taps get it here */
		ws_event e = { 0 }; int cx = 0, cy = 0;
		ws_cursor_pos(srv, &cx, &cy);
		e.type = down ? WS_EV_KEY_DOWN : WS_EV_KEY_UP; e.key = key; e.flags = ws_server_modifier_flags(srv); e.x = cx; e.y = cy;
		tap_deliver(&e);
	}
	int taken = sls_tap_filter_key(key, down);
	return taken ? taken : hot_key_filter(key, down);
}

static float bits2f(uint32_t v) { float f; memcpy(&f, &v, sizeof f); return f; }

/* ---- replies ---- */
int wsd_reply_id_delta;		/* the request id was changed to the number of the table of macOS 27 (WSD_OPSET=26): the reply id keeps the number that the client sent */
void fill_reply_header(mach_msg_header_t *r, const mach_msg_header_t *req, uint32_t size, int complex)
{
	/* as a Mach receiver sees a MIG reply (recorded from the real server): remote disposition 0, local disposition 0x12 (the consumed send-once right) */
	r->msgh_bits = (complex ? MACH_MSGH_BITS_COMPLEX : 0) | (MACH_MSG_TYPE_MOVE_SEND_ONCE << 8);
	r->msgh_size = size;
	r->msgh_remote_port = 0; r->msgh_local_port = 0; r->msgh_voucher_port = 0;
	(void)req;
	r->msgh_id = req->msgh_id + 100 + wsd_reply_id_delta;
}

#undef ws_ipc_send
#include "sls_zero_ndr.h"
int wsd_send(int sock, const struct iovec *iov, int iovcnt, const int *fds, int nfds)
{
	if (iovcnt == 1 && iov[0].iov_len == 36) {                          /* a kern-return-only reply: some routines leave the NDR record zero on success */
		uint8_t m[36]; memcpy(m, iov[0].iov_base, 36);
		const mach_msg_header_t *h = (const mach_msg_header_t *)m;
		int32_t ret; memcpy(&ret, m + 0x20, 4);
		if (ret != 0 && !(h->msgh_bits & MACH_MSGH_BITS_COMPLEX) && h->msgh_id > 100 && !(ret <= -300 && ret >= -310)) {
			for (size_t k = 0; k < sizeof zero_ndr_err_ids / sizeof *zero_ndr_err_ids; k++)
				if ((uint32_t)zero_ndr_err_ids[k] + 100 == (uint32_t)h->msgh_id) { memset(m + 0x18, 0, 8); break; }
		}
		if (ret == 0 && !(h->msgh_bits & MACH_MSGH_BITS_COMPLEX) && h->msgh_id > 100) {
			for (size_t k = 0; k < sizeof zero_ndr_ids / sizeof *zero_ndr_ids; k++)
				if ((uint32_t)zero_ndr_ids[k] + 100 == (uint32_t)h->msgh_id) { memset(m + 0x18, 0, 8); break; }
		}
		struct iovec v = { m, 36 };
		return ws_ipc_send(sock, &v, 1, fds, nfds);
	}
	return ws_ipc_send(sock, iov, iovcnt, fds, nfds);
}
#define ws_ipc_send wsd_send

int reply_simple(int fd, const mach_msg_header_t *req, int32_t retcode)
{
	sls_simple_reply r;
	memset(&r, 0, sizeof r);
	fill_reply_header(&r.h, req, sizeof r, 0);
	r.ndr = WS_NDR; r.retcode = retcode;
	struct iovec v = { &r, sizeof r };
	return ws_ipc_send(fd, &v, 1, NULL, 0);
}

int reply_mig_error(int fd, const mach_msg_header_t *req, int32_t code)
{
	sls_simple_reply r;
	memset(&r, 0, sizeof r);
	fill_reply_header(&r.h, req, sizeof r, 0);
	r.h.msgh_id = MACH_ERROR_REPLY_ID;           /* what a MIG server sends for an unknown id */
	r.ndr = WS_NDR; r.retcode = code;
	struct iovec v = { &r, sizeof r };
	return ws_ipc_send(fd, &v, 1, NULL, 0);
}

int reply_value(int fd, const mach_msg_header_t *req, int32_t value)
{
	sls_value_reply r;
	memset(&r, 0, sizeof r);
	fill_reply_header(&r.h, req, sizeof r, 0);
	r.ndr = WS_NDR; r.value = value;
	struct iovec v = { &r, sizeof r };
	return ws_ipc_send(fd, &v, 1, NULL, 0);
}

int simple_ok(const mach_msg_header_t *h, size_t len, size_t want)
{
	return !(h->msgh_bits & MACH_MSGH_BITS_COMPLEX) && h->msgh_size == want && len == want;
}

/* ---- window rights: the owner holds everything; GrantConnectionRightsOnWindow offers rights to another connection, CompleteWindowRightsGrant accepts them, WindowRightsRelinquish gives them back ---- */
#define MAXRTS 256
#define MAXGRANTS 64
static struct { uint32_t wid, cid, mask; } rts[MAXRTS];
static struct { int used; uint32_t wid, recip, a, b, id; } grants[MAXGRANTS];
static uint32_t next_grant = 1;

/* The Dock works on the windows of every application (genie minimize, restore): the real WindowServer lets it. The peer is the Dock when its executable is called Dock. */
static int conn_is_dock(conn *c)
{
	if (c->dock) return c->dock > 0;
	c->dock = -1;
	char b[1024];
	if (wsd_pid_name(c->cpid > 0 ? c->cpid : wsd_peer_pid(c->fd), b, sizeof b) == 0 && (!strcmp(b, "Dock") || !strcmp(b, "wm-stub") || !strcmp(b, "WindowManager"))) c->dock = 1;                /* wm-stub: our WindowManager (com.apple.windowmanager.server), which orders the windows of the applications */
	return c->dock > 0;
}

/* who may mark a window as not covering remote views (SLSWindowSetTrustedForObscuring).  The Mac asks for the universal-owner or accessibility entitlement; signatures are not enforced here, so it is the
 * Dock of the system: the name, and an executable under /System (the read-only image).  A program that could mark its own window would cover a panel unseen. */
int wsd_may_trust_for_obscuring(conn *c)
{
	if (!conn_is_dock(c)) return 0;
	char path[1024];
	return wsd_pid_path(c->cpid > 0 ? c->cpid : wsd_peer_pid(c->fd), path, sizeof path) == 0 && strncmp(path, "/System/", 8) == 0;
}

uint32_t wsd_rights_held(const conn *c, uint32_t wid)
{
	if (!wid) return 0;
	if (ws_window_owner(srv, wid) == c->id) return 0x30007u;
	if (conn_is_dock((conn *)c) && ws_window_exists(srv, wid)) return 0x30007u;
	uint32_t m = 0;
	for (int i = 0; i < MAXRTS; i++) if (rts[i].wid == wid && rts[i].cid == c->id) m |= rts[i].mask;
	return m;
}
int holds_rights(const conn *c, uint32_t wid) { return wid && wsd_rights_held(c, wid) != 0; }

/* offers rights (a: the main set, b: reserved) on a window to a connection; the caller must be able to extend them. Returns the return code. */
int wsd_grant_create(conn *c, uint32_t recip, uint32_t wid, uint32_t a, uint32_t b)
{
	if (!wsd_conn_by_id(recip)) return 1001;                                     /* the recipient connection must exist */
	if (!ws_window_exists(srv, wid)) return 1001;
	for (int i = 0; i < MAXGRANTS; i++) if (grants[i].used && grants[i].wid == wid) return 1001;     /* one offer at a time */
	if ((a & b & 7) != 0) return 1001;
	if (!(a & 1) && b != 0) return 1001;
	if ((wsd_rights_held(c, wid) & (a | b | 1)) != (a | b | 1)) return 1001;       /* the caller lacks the privilege to extend these rights */
	for (int i = 0; i < MAXGRANTS; i++) if (!grants[i].used) { grants[i].used = 1; grants[i].wid = wid; grants[i].recip = recip; grants[i].a = a; grants[i].b = b; grants[i].id = next_grant++; return 0; }
	return 1000;
}
int wsd_grant_complete(conn *c, uint32_t wid, uint32_t id)
{
	for (int i = 0; i < MAXGRANTS; i++) if (grants[i].used && grants[i].wid == wid) {
		if (grants[i].recip != c->id) return 1010;                                 /* not the grant recipient */
		if (grants[i].id != id) return 1010;                                       /* grant id mismatch */
		for (int k = 0; k < MAXRTS; k++) if (!rts[k].wid) { rts[k].wid = wid; rts[k].cid = c->id; rts[k].mask = grants[i].a | grants[i].b; grants[i].used = 0; return 0; }
		return 1000;
	}
	return 1001;                                                                    /* no grant exists */
}
uint32_t wsd_grant_id(uint32_t wid) { for (int i = 0; i < MAXGRANTS; i++) if (grants[i].used && grants[i].wid == wid) return grants[i].id; return 0; }
int wsd_rights_relinquish(conn *c, uint32_t wid, uint32_t mask)
{
	if (!ws_window_exists(srv, wid) || (mask & 7)) return 1001;                      /* exclusive rights (1, 2, 4) cannot be relinquished */
	uint32_t held = 0; for (int i = 0; i < MAXRTS; i++) if (rts[i].wid == wid && rts[i].cid == c->id) held |= rts[i].mask;
	if (mask & ~held) return 1001;                                                  /* rights not directly held */
	for (int i = 0; i < MAXRTS; i++) if (rts[i].wid == wid && rts[i].cid == c->id) { rts[i].mask &= ~mask; if (!rts[i].mask) rts[i].wid = 0; }
	return 0;
}
void wsd_rights_cleanup(uint32_t cid)
{
	for (int i = 0; i < MAXRTS; i++) if (rts[i].cid == cid) rts[i].wid = 0;
	for (int i = 0; i < MAXGRANTS; i++) if (grants[i].used && grants[i].recip == cid) grants[i].used = 0;
}

/* ---- SkyLight routines ---- */
#define WSD_MAX_WINDOWS_PER_CONN 2048
#define WSD_MAX_BYTES_PER_CONN (1.0 * 1024 * 1024 * 1024)       /* 1 GiB of window backing per connection */
static int do_create_window(conn *c, const uint8_t *buf, size_t len)
{
	const mach_msg_header_t *h = (const mach_msg_header_t *)buf;
	if (!(h->msgh_bits & MACH_MSGH_BITS_COMPLEX) || h->msgh_size != sizeof(sls_create_window_req) || len < h->msgh_size)
		return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
	sls_create_window_req rq;
	memcpy(&rq, buf, sizeof rq);
	if (rq.body.msgh_descriptor_count != 1) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
	if (rq.region.type != MACH_MSG_OOL_DESCRIPTOR || rq.region.size != rq.region_size || len != sizeof rq + rq.region.size)
		return reply_simple(c->fd, h, MIG_TYPE_ERROR);
	if (rq.window_type != 2 && rq.window_type != 3 && rq.window_type != 5) {     /* mask 0x2c in the original */
		fprintf(stderr, "WindowServer: CreateWindow refused: type %d\n", rq.window_type);
		return reply_simple(c->fd, h, CGS_ERROR_ILLEGAL_ARGUMENT);
	}
	ws_rect *rects; int n; ws_rect bounds;
	int pr = ws_region_parse(buf + sizeof rq, rq.region.size, &rects, &n, &bounds);
	if (pr == 0 && (bounds.w <= 0 || bounds.h <= 0) && n == 0) {	/* an empty region (a window that is sized later, as AppKit makes the windows of an application at launch): 1x1, the shape comes with SetWindowShape */
		bounds.w = 1; bounds.h = 1;
	}
	if (pr || bounds.w <= 0 || bounds.h <= 0 || bounds.w > 8192 || bounds.h > 8192) {
		fprintf(stderr, "WindowServer: CreateWindow refused: region of %u bytes, bounds %gx%g\n", rq.region.size, (double)bounds.w, (double)bounds.h);
		return reply_simple(c->fd, h, CGS_ERROR_FAILURE);
	}
	{ int nw; double nb; ws_owner_usage(srv, c->id, &nw, &nb);                   /* a connection cannot exhaust the server: limits on windows and backing memory */
	  if (nw >= WSD_MAX_WINDOWS_PER_CONN || nb + (double)bounds.w * bounds.h * 4.0 > WSD_MAX_BYTES_PER_CONN) { free(rects); return reply_simple(c->fd, h, CGS_ERROR_FAILURE); } }
	int pfd = -1;
	ws_wid wid = ws_create_window_fd(srv, bounds, c->id, &pfd);
	if (!wid) { free(rects); return reply_simple(c->fd, h, CGS_ERROR_FAILURE); }
	if (c->mach) { int sfd = wsd_window_state_shm(wid); if (sfd >= 0) { close(pfd); pfd = sfd; } }   /* a client of the Mac maps the memory of a window as its state, not as pixels */
	ws_set_window_shape(srv, wid, rects, n);
	free(rects);
	if (rq.ca_context_id) wsd_bind_layer_ctx(wid, rq.ca_context_id);
	sls_create_window_rep r;
	memset(&r, 0, sizeof r);
	{ mach_msg_header_t rh; fill_reply_header(&rh, h, sizeof r, 1); memcpy(&r.h, &rh, sizeof rh); }   /* r is packed */
	r.body.msgh_descriptor_count = 1;
	r.shmem = (mach_msg_port_descriptor_t){ .name = 1, .disposition = MACH_MSG_TYPE_MOVE_SEND, .type = MACH_MSG_PORT_DESCRIPTOR };
	r.ndr = WS_NDR; r.window_id = wid;
	/* the owner's connection id: CGSWindowConstructInternal keeps it at +0x24 of the window object, and _CGSWindowFinalize sends TerminateWindow only if the process owns it
	 * (CGSCurrentProcessOwnsConnectionID).  With 0 here no window of an AppKit program was ever released. */
	r.out34 = c->id;
	struct iovec v = { &r, sizeof r };
	int rc = ws_ipc_send(c->fd, &v, 1, &pfd, 1);
	close(pfd);
	return rc;
}


/* The memory of a window as SkyLight of the Mac maps it (CreateWindow, GetWindowShmemReference: CGSWindowConstructInternal keeps it at +0x30 of its window object): a state that
 * the window server writes.  Read on the Mac VM (macOS 26.7.2, research/menubar-wire: lldb, CGSWindowGetMappedImpl of a window of AppKit that is not on the screen):
 *   01 00 00 00  02 00 00 00  02 00 00 00  0 0  then 1.0f 0 0 1.0f 0 0 1.0f (a 3x3 identity at 0x14), 0 0 0 0, 1.0f 0 0 0 0 1.0f 0 0 0 0 1.0f (from 0x40), then -1 at 0x6c.
 * SLSWindowIsOnCurrentSpace (decompiled) reads the int at 0x6c: below 0 it asks the server (CopySpacesForWindows with mask 0x30007), else it is the answer.  -1 here: the client
 * always asks.  The rest is copied as read; what those numbers mean is not known. */
/* One state per window, kept mapped here: the window server writes it.  window_update_origin of the Mac's SkyLight (decompiled, macOS 26.7.2) reads it: the int at 0x8 is a seed and the two
 * floats at 0xc and 0x10 the origin of the window (global, top left); when the seed differs from the one the client saw last, it takes that origin (GetWindowBounds -> CGSWindowGetShapeBounds;
 * AppKit's NSCGSWindow -frame).  So a window that the server moves (the status bar layout) gets its new origin written here and the seed bumped (wsd_window_state_moved). */
#define WSTATE_MAX 512
static struct { uint32_t wid; int fd; uint8_t *map; } wstate[WSTATE_MAX];
int wsd_window_state_shm(uint32_t wid)
{
	static const uint32_t st[] = { 1, 2, 2, 0, 0, 0x3f800000, 0, 0, 0x3f800000, 0, 0, 0x3f800000, 0, 0, 0, 0, 0x3f800000, 0, 0, 0, 0, 0x3f800000, 0, 0, 0, 0, 0x3f800000, 0xffffffffu };
	int slot = -1;
	for (int i = 0; i < WSTATE_MAX; i++) {
		if (wstate[i].map && wstate[i].wid == wid && ws_window_exists(srv, wid)) return dup(wstate[i].fd);	/* the same memory for every connection that maps the window */
		if (slot < 0 && (!wstate[i].map || !ws_window_exists(srv, wstate[i].wid))) slot = i;
	}
	int fd = ws_shm_create_anon();
	if (fd < 0) return -1;
	/* filled through a mapping: a shared memory object of macOS takes no write() */
	void *m = ftruncate(fd, 4096) == 0 ? mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
	if (m == MAP_FAILED) { close(fd); return -1; }
	memcpy(m, st, sizeof st);
	/* int at 0x98: the connection that owns the window.  _CGSWindowFinalize of the Mac's SkyLight takes the port it sends TerminateWindow to from it (decompiled, macOS 26.7.2). */
	{ uint32_t owner = ws_window_owner(srv, wid); memcpy((uint8_t *)m + 0x98, &owner, 4); }
	if (slot < 0) { munmap(m, 4096); return fd; }				/* no room to keep it: the state stays as it began */
	if (wstate[slot].map) { munmap(wstate[slot].map, 4096); close(wstate[slot].fd); wstate[slot].map = NULL; }
	wstate[slot].wid = wid; wstate[slot].fd = fd; wstate[slot].map = m;
	wsd_window_state_moved(wid);
	return dup(fd);
}
void wsd_window_state_moved(uint32_t wid)
{
	for (int i = 0; i < WSTATE_MAX; i++) if (wstate[i].map && wstate[i].wid == wid) {
		ws_rect f = { 0, 0, 0, 0 }; ws_window_frame(srv, wid, &f);
		float x = (float)f.x, y = (float)f.y; uint32_t seed;
		memcpy(wstate[i].map + 0xc, &x, 4); memcpy(wstate[i].map + 0x10, &y, 4);
		{ float tx = -x, ty = -y; memcpy(wstate[i].map + 0x24, &tx, 4); memcpy(wstate[i].map + 0x28, &ty, 4); }	/* the translation of the transform that SLSGetCatenatedWindowTransform reads (six floats from 0x14: a b c d tx ty): see wsd_window_state_sync */
		memcpy(&seed, wstate[i].map + 8, 4); seed++; __atomic_store_n((uint32_t *)(void *)(wstate[i].map + 8), seed, __ATOMIC_RELEASE);
		return;
	}
}

/* The transform that `SLSGetCatenatedWindowTransform` hands out for a window it has mapped is read from this state (six floats from 0x14: a b c d tx ty; decompiled, macOS 26.7.2).  AppKit's
 * `-[NSDragDestination draggingLocation]` takes the drag's global pointer position through it (x' = a x + c y + tx, y' = b x + d y + ty, then window height - y'): the window's screen to window
 * conversion is the translation by minus the origin (docs/development/DRAG-AND-DROP.md, "Where draggingLocation comes from"); with the identity a drop got (screen x, H - screen y) and
 * missed every target in a window.  A window moved by its own client (SLSMoveWindow / frame changes) is not announced to this file, so the translations are kept right once a loop. */
void wsd_window_state_sync(void)
{
	for (int i = 0; i < WSTATE_MAX; i++) if (wstate[i].map) {
		ws_rect f;
		if (ws_window_frame(srv, wstate[i].wid, &f)) continue;
		float tx = -(float)f.x, ty = -(float)f.y, ot[2];
		memcpy(ot, wstate[i].map + 0x24, 8);
		if (ot[0] != tx || ot[1] != ty) { memcpy(wstate[i].map + 0x24, &tx, 4); memcpy(wstate[i].map + 0x28, &ty, 4); }
	}
}

/* surface operations shared by the direct requests and the transaction ops: return the retcode */
int wsd_remove_surface(conn *c, uint32_t wid, uint32_t sid)
{
	if (!holds_rights(c, wid)) return CGS_ERROR_FAILURE;
	surf *sf = surf_find(wid, sid);
	if (sf) { surf_unbind(sf); sf->used = 0; }
	return 0;
}

/* the ids of the surfaces of a window, oldest first (the list the window keeps); returns the count */
int wsd_window_surfaces(uint32_t wid, uint32_t *out, int max)
{
	int n = 0;
	for (int i = 0; i < MAXSURF; i++) if (surfs[i].used && surfs[i].wid == wid) { if (n < max) out[n] = surfs[i].sid; n++; }
	return n;
}

int wsd_remove_all_surfaces(conn *c, uint32_t wid)
{
	if (!ws_window_exists(srv, wid) || !holds_rights(c, wid)) return 1000;            /* needs write access to the window */
	for (int i = 0; i < MAXSURF; i++) if (surfs[i].used && surfs[i].wid == wid) { surf_unbind(&surfs[i]); surfs[i].used = 0; }
	return 0;
}

int wsd_bind_surface(conn *c, uint32_t wid, uint32_t sid, int kind, uint32_t a, uint32_t bid)
{
	if (!holds_rights(c, wid)) return CGS_ERROR_FAILURE;
	surf *sf = surf_find(wid, sid);
	if (!sf) return CGS_ERROR_ILLEGAL_ARGUMENT;                                                 /* "Invalid surface" */
	switch (kind) {
	case SLS_BIND_NONE: surf_unbind(sf); break;
	case SLS_BIND_INVALID: return CGS_ERROR_ILLEGAL_ARGUMENT;
	case SLS_BIND_CONTEXT: {
		ws_buffer *b = buf_by_id(bid);
		if (!b || b->owner != c->id) return CGS_ERROR_ILLEGAL_ARGUMENT;
		if (!b->cpu) return CGS_ERROR_FAILURE;                                                  /* neither a CPU view nor a GL import */
		surf_unbind(sf);
		sf->kind = SLS_BIND_CONTEXT; sf->a = a; sf->b = bid;
		ws_window_set_content(srv, sf->wid, b->cpu, b->id);
		break;
	}
	case SLS_BIND_WINDOW: case SLS_BIND_ACCEL: return CGS_ERROR_FAILURE;                       /* not supported by wsbsd */
	default: break;                                                                           /* unknown kinds fall through to success in the original */
	}
	return 0;
}

static int do_simple(conn *c, const uint8_t *buf, size_t len)
{
	const mach_msg_header_t *h = (const mach_msg_header_t *)buf;
	switch (h->msgh_id) {
	case SLS_MSG_PackagesDragWindowRelativeToMouse: {          /* __XPackagesDragWindowRelativeToMouse (decompiled): wid@0x20, the point (two floats)@0x24 / @0x28, options u64@0x2c, size 0x34; no reply port (answered all the same, see below).  The window server drags the window with the pointer until the left button goes up and tells the application of each move (AppKit-defined event: window moved) */
		if (len < 0x34) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		uint32_t wid; float fx, fy; memcpy(&wid, buf + 0x20, 4); memcpy(&fx, buf + 0x24, 4); memcpy(&fy, buf + 0x28, 4);
		if (!holds_rights(c, wid)) return reply_simple(c->fd, h, CGS_ERROR_FAILURE);
		ws_rect f; int gx = -1, gy = -1; if (!ws_window_frame(srv, wid, &f)) { gx = (int)fx; gy = (int)fy; }		/* the point is the mouse down in the window (419,29 for a click at 600,94 on a window at 180,64: top left origin): the window keeps that point under the pointer; with it taken as a screen point (minus the window's origin) it was always out of the window and the grab was where the pointer was when the message arrived, 7 pixels late */
		int rc = ws_server_begin_window_drag(srv, wid, gx, gy);
		if (getenv("WSD_TRACE")) fprintf(stderr, "WindowServer: drag of window %u at %g,%g: %s\n", wid, fx, fy, rc ? "refused (button not down)" : "started");
		return reply_simple(c->fd, h, 0);		/* the answer is not part of the Mac's routine (a message without a reply), but wsbridge reads the answer of every request that has no reply port and drops it (forward(): it blocks in recvmsg until WindowServer answers): without it the front of the client stood still, no wake, no request got through, the Finder's menus and test aids were dead after the first title bar click */
	}
	case SLS_MSG_TerminateWindow: {
		if (!simple_ok(h, len, sizeof(sls_terminate_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		const sls_terminate_req *q = (const void *)buf;
		if (holds_rights(c, q->wid)) ws_release_window(srv, q->wid);
		return reply_simple(c->fd, h, 0);
	}
	case SLS_MSG_MoveWindow: {
		if (!simple_ok(h, len, sizeof(sls_move_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		const sls_move_req *q = (const void *)buf;
		if (!holds_rights(c, q->wid)) return reply_simple(c->fd, h, CGS_ERROR_FAILURE);
		ws_move_window(srv, q->wid, q->x, q->y);               /* absolute origin, as observed */
		return reply_simple(c->fd, h, 0);
	}
	case SLS_MSG_OrderWindow: {
		if (!simple_ok(h, len, sizeof(sls_order_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		const sls_order_req *q = (const void *)buf;
		if (!holds_rights(c, q->wid)) return reply_simple(c->fd, h, CGS_ERROR_FAILURE);
		return reply_simple(c->fd, h, ws_order_window(srv, q->wid, q->op, q->relative) ? CGS_ERROR_FAILURE : 0);
	}
	case SLS_MSG_SetWindowLevel: {
		if (!simple_ok(h, len, sizeof(sls_level_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		const sls_level_req *q = (const void *)buf;
		if (holds_rights(c, q->wid)) ws_set_window_level(srv, q->wid, q->level);
		return reply_simple(c->fd, h, 0);
	}
	case SLS_MSG_SetWindowListAlpha: {
		/* AppKit's request has 44 bytes (bytes seen with QLPreviewPanel's fade steps and the transition windows): wid@0x20, alpha (float)@0x24 and a word @0x28 that is 0 (every one seen).  This repository's own client
		 * shim sends the 40 byte form without the last word.  Until 2026-12-04 only the 40 byte form was accepted: AppKit's fade steps got MIG_BAD_ARGUMENTS and the alpha stayed 1 (the panel's fade out never
		 * made it invisible). */
		if (!(h->msgh_size == 44 && len == 44 && !(h->msgh_bits & MACH_MSGH_BITS_COMPLEX)) && !simple_ok(h, len, sizeof(sls_alpha_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		const sls_alpha_req *q = (const void *)buf;
		if (holds_rights(c, q->wid)) ws_set_window_alpha(srv, q->wid, bits2f(q->alpha_bits));
		return reply_simple(c->fd, h, 0);
	}
	case SLS_MSG_GetWindowShmemReference:                        /* we have no shared window state: the error that the Mac's server gives for a window without it (harvest id 30082, variants 0 and 2: 1000).  The recorded success reply carried a port that stood for nothing: the client could not map it, asked again every time (NotificationCenter: 80 times a second) and each reply left a port behind in wsbridge */
		return reply_simple(c->fd, h, 1000);
	case SLS_MSG_GetWindowLevel: {
		if (!simple_ok(h, len, sizeof(sls_wid_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		int lv;
		if (ws_window_level(srv, ((const sls_wid_req *)buf)->wid, &lv)) return reply_simple(c->fd, h, CGS_ERROR_FAILURE);
		return reply_value(c->fd, h, lv);
	}
	case SLS_MSG_GetWindowAlpha: {
		if (!simple_ok(h, len, sizeof(sls_wid_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		float a = 0;                                           /* an unknown window still succeeds, with the value left at 0 */
		ws_window_alpha(srv, ((const sls_wid_req *)buf)->wid, &a);
		uint32_t bits; memcpy(&bits, &a, 4);
		return reply_value(c->fd, h, (int32_t)bits);
	}
	case SLS_MSG_GetWindowCount: {
		if (!simple_ok(h, len, sizeof(sls_wid_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		return reply_value(c->fd, h, ws_count_owned(srv, ((const sls_wid_req *)buf)->wid));   /* the argument is a connection id */
	}
	case SLS_MSG_GetWindowFrameBounds: {
		if (!simple_ok(h, len, sizeof(sls_wid_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		ws_rect f;
		if (ws_window_frame(srv, ((const sls_wid_req *)buf)->wid, &f)) return reply_simple(c->fd, h, CGS_ERROR_FAILURE);
		sls_bounds_reply r; memset(&r, 0, sizeof r);
		{ mach_msg_header_t rh; fill_reply_header(&rh, h, sizeof r, 0); memcpy(&r.h, &rh, sizeof rh); }
		r.ndr = WS_NDR; r.x = f.x; r.y = f.y; r.w = f.w; r.ht = f.h;
		struct iovec v = { &r, sizeof r };
		return ws_ipc_send(c->fd, &v, 1, NULL, 0);
	}
	case SLS_MSG_GetWindowOwner: {
		if (!simple_ok(h, len, sizeof(sls_wid_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		uint32_t wid = ((const sls_wid_req *)buf)->wid, owner = ws_window_owner(srv, wid);
		if (!wid || !c->id || !owner) return reply_simple(c->fd, h, CGS_ERROR_FAILURE);
		sls_owner_reply r; memset(&r, 0, sizeof r);
		fill_reply_header(&r.h, h, sizeof r, 0);
		r.ndr = WS_NDR; r.owner = (int32_t)owner;
		r.rights = holds_rights(c, wid) ? 0x30007 : 0;          /* recorded on a macOS runner: the owner holds 0x30007 */
		r.extra = 1;                                            /* recorded: window+0x8dc (the sharing state), 1 for an ordinary window */
		struct iovec v = { &r, sizeof r };
		return ws_ipc_send(c->fd, &v, 1, NULL, 0);
	}
	case SLS_MSG_FindWindow: {
		if (!simple_ok(h, len, sizeof(sls_find_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		const sls_find_req *q = (const void *)buf;
		uint32_t hit = ws_find_window(srv, q->x, q->y);        /* q->wid and the other fields are not understood yet */
		/* a window of the Core Animation path (the glass Finder: SDK 26) is shown by a render window, owner 0, in front of the client's own window (wswins: 163 over 162).  The Mac's server has no such window and answers with the
		 * client's: a drag asks here for the window under the pointer (CoreDrag GetDragTarget) and needs one of its own application, else no drop target is found and the drop never happens (e2e s12 in the glass layout) */
		{ ws_wid b = hit ? sls_render_bound_window(hit) : 0; if (b) hit = b; }
		sls_find_reply r; memset(&r, 0, sizeof r);
		{ mach_msg_header_t rh; fill_reply_header(&rh, h, sizeof r, 0); memcpy(&r.h, &rh, sizeof rh); }
		r.ndr = WS_NDR; r.wid = hit; r.owner = hit ? ws_window_owner(srv, hit) : 0;
		{ ws_rect f; if (hit && ws_window_frame(srv, hit, &f) == 0) { r.lx = q->x - f.x; r.ly = q->y - f.y; } }       /* the point in the window (SLSFindWindowAndOwner's windowPoint: CoreDrag turns the pointer of a drag into the window's coordinates with it) */
		struct iovec v = { &r, sizeof r };
		return ws_ipc_send(c->fd, &v, 1, NULL, 0);
	}
	case SLS_MSG_GetOnScreenWindowCount: {
		if (!simple_ok(h, len, sizeof(sls_wid_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		return reply_value(c->fd, h, ws_count_onscreen_owned(srv, ((const sls_wid_req *)buf)->wid));
	}
	case SLS_MSG_GetWindowSubLevel: {
		if (!simple_ok(h, len, sizeof(sls_wid_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		int sl;
		if (ws_window_sublevel(srv, ((const sls_wid_req *)buf)->wid, &sl)) return reply_simple(c->fd, h, CGS_ERROR_FAILURE);
		return reply_value(c->fd, h, sl);
	}
	case SLS_MSG_SetWindowSubLevel: {
		if (!simple_ok(h, len, sizeof(sls_sublevel_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		const sls_sublevel_req *q = (const void *)buf;
		if (holds_rights(c, q->wid)) ws_set_window_sublevel(srv, q->wid, q->level);
		return reply_simple(c->fd, h, 0);
	}
	case SLS_MSG_GetWindowShapeBounds: {
		if (!simple_ok(h, len, sizeof(sls_wid_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		ws_rect b;
		if (ws_window_shape_bounds(srv, ((const sls_wid_req *)buf)->wid, &b)) return reply_simple(c->fd, h, CGS_ERROR_FAILURE);
		sls_shape_bounds_reply r; memset(&r, 0, sizeof r);
		fill_reply_header(&r.h, h, sizeof r, 0);
		r.ndr = WS_NDR; r.x = b.x; r.y = b.y; r.w = b.w; r.ht = b.h;
		struct iovec v = { &r, sizeof r };
		return ws_ipc_send(c->fd, &v, 1, NULL, 0);
	}
	case SLS_MSG_MoveWindowList: {                             /* variable length, validated like the original */
		const uint32_t *w = (const uint32_t *)buf;
		uint32_t size = h->msgh_size, n = len >= 0x2c ? w[10] : 0;
		if ((h->msgh_bits & MACH_MSGH_BITS_COMPLEX) || size < 0x2c || size > 0x102c || len != size || n > SLS_LIST_MAX || size != n * 4 + 0x2c)
			return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		if (n == 0) return reply_simple(c->fd, h, CGS_ERROR_FAILURE);
		int32_t dx = (int32_t)w[8], dy = (int32_t)w[9];        /* the original passes these as a delta to CGXMoveWindowList */
		for (uint32_t i = 0; i < n; i++) {
			uint32_t wid = w[11 + i]; ws_rect f;
			if (holds_rights(c, wid) && !ws_window_frame(srv, wid, &f)) ws_move_window(srv, wid, f.x + dx, f.y + dy);
		}
		return reply_simple(c->fd, h, 0);
	}
	case SLS_MSG_OrderWindowList: {
		const uint32_t *w = (const uint32_t *)buf;
		uint32_t size = h->msgh_size;
		if ((h->msgh_bits & MACH_MSGH_BITS_COMPLEX) || size < 0x2c || size > 0x302c || len != size) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		uint32_t n = w[8];
		if (n > SLS_LIST_MAX || n * 4 + 0x2c > size) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		uint32_t m = w[9 + n];
		if (m > SLS_LIST_MAX || (size - n * 4) < m * 4 + 0x2c) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		uint32_t k = w[10 + n + m];
		if (k > SLS_LIST_MAX || size != (n + m + k) * 4 + 0x2c) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		const uint32_t *ids = w + 9, *ops = w + 10 + n, *rel = w + 11 + n + m;
		for (uint32_t i = 0; i < n; i++)                       /* operation and relative window per index (inferred) */
			if (holds_rights(c, ids[i]) && m && k) ws_order_window(srv, ids[i], (int32_t)ops[i < m ? i : m - 1], rel[i < k ? i : k - 1]);
		return reply_simple(c->fd, h, 0);
	}
	case SLS_MSG_ConnectionGetPIDAndVersion: {
		if (!simple_ok(h, len, sizeof(sls_wid_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		conn *t = conn_by_id(((const sls_wid_req *)buf)->wid);
		if (!t) return reply_simple(c->fd, h, 0x3ea);          /* unknown connection: 1002 */
		sls_pid_version_rep r; memset(&r, 0, sizeof r);
		{ mach_msg_header_t rh; fill_reply_header(&rh, h, sizeof r, 0); memcpy(&r.h, &rh, sizeof rh); }
		r.ndr = WS_NDR; r.value = (uint64_t)(uint32_t)wsd_conn_pid(t);   /* the original copies 8 bytes of connection state; layout inferred */
		struct iovec v = { &r, sizeof r };
		return ws_ipc_send(c->fd, &v, 1, NULL, 0);
	}
	case SLS_MSG_WarpCursorPosition: {
		if (!simple_ok(h, len, sizeof(sls_warp_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		const sls_warp_req *q = (const void *)buf;
		ws_server_warp_cursor(srv, q->x, q->y);                /* the original warps first, then validates the interval */
		float iv = bits2f(q->interval_bits);
		if (!(iv >= 0.0f && iv <= 10.0f)) return reply_simple(c->fd, h, 0x3ef);     /* "Invalid interval": 1007 */
		return reply_simple(c->fd, h, 0);
	}
	case SLS_MSG_SetWindowBackgroundBlurRadius: {                       /* wid@0x20, radius@0x24 (clamped to 60), flag byte@0x28, float@0x2c; always 0 */
		if (!simple_ok(h, len, 0x30)) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		uint32_t wid = rd32(buf, 0x20), rad = rd32(buf, 0x24); float amt = bits2f(rd32(buf, 0x2c));
		if (holds_rights(c, wid)) ws_set_window_blur(srv, wid, rad > 60 ? 60 : (int)rad, buf[0x28] != 0, amt);
		return reply_simple(c->fd, h, 0);
	}
	case SLS_MSG_GetWindowTags: {                                        /* wid@0x20; reply 0x2c with the 64-bit tags@0x24 (0 for an unknown window) */
		if (!simple_ok(h, len, 0x24)) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		uint8_t m[0x2c]; memset(m, 0, sizeof m);
		fill_reply_header((mach_msg_header_t *)m, h, sizeof m, 0);
		memcpy(m + 0x18, &WS_NDR, 8);
		uint64_t t = ws_window_tags(srv, rd32(buf, 0x20)); memcpy(m + 0x24, &t, 8);
		struct iovec v = { m, sizeof m };
		return ws_ipc_send(c->fd, &v, 1, NULL, 0);
	}
	case SLS_MSG_GetWindowEventMask: {
		if (!simple_ok(h, len, 0x24)) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		int mask = 0;
		if (ws_window_event_mask(srv, rd32(buf, 0x20), &mask)) return sls_ext_dispatch(c, buf, len);     /* unknown window: what the real server answers (recorded) */
		return reply_value(c->fd, h, mask);
	}
	case SLS_MSG_SetWindowEventMask: {
		if (!simple_ok(h, len, sizeof(sls_eventmask_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		const sls_eventmask_req *q = (const void *)buf;
		if (holds_rights(c, q->wid)) ws_set_window_event_mask(srv, q->wid, q->level);
		return reply_simple(c->fd, h, 0);
	}
	case SLS_MSG_GetCursorScale: {
		if (!simple_ok(h, len, sizeof(sls_header_only_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		float one = 1.0f; uint32_t bits; memcpy(&bits, &one, 4);
		return reply_value(c->fd, h, (int32_t)bits);
	}
	case SLS_MSG_ModifyKeyFocus: {
		if (!c->registered) return reply_simple(c->fd, h, -600);                    /* no process record: procNotFound */
		if (!simple_ok(h, len, sizeof(sls_two_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		const sls_two_req *q = (const void *)buf;
		if ((uint8_t)q->a == 1) { ws_keyfocus_release(srv, c->id, 0); return reply_simple(c->fd, h, 0); }
		return reply_simple(c->fd, h, ws_keyfocus_steal(srv, c->id, q->b, 0, NULL));
	}
	case SLS_MSG_StealKeyFocusReturningID: {
		if (!c->registered) return reply_simple(c->fd, h, -600);                    /* no process record: procNotFound */
		if (!simple_ok(h, len, sizeof(sls_terminate_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		int id = 0, rc = ws_keyfocus_steal(srv, c->id, (int)((const sls_terminate_req *)buf)->wid, 1, &id);
		return rc ? reply_simple(c->fd, h, rc) : reply_value(c->fd, h, id);          /* success replies are 0x28 long with the id */
	}
	case SLS_MSG_ReleaseKeyFocusWithID: {
		if (!c->registered) return reply_simple(c->fd, h, -600);                    /* no process record: procNotFound */
		if (!simple_ok(h, len, sizeof(sls_terminate_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		return reply_simple(c->fd, h, ws_keyfocus_release(srv, c->id, (int)((const sls_terminate_req *)buf)->wid));
	}
	case SLS_MSG_GetKeyFocusProcess: {
		if (!simple_ok(h, len, sizeof(sls_header_only_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		int dflt = 0; uint32_t holder = ws_keyfocus_holder(srv, &dflt);
		if (!holder) return reply_simple(c->fd, h, -600);                       /* procNotFound */
		sls_keyproc_reply r; memset(&r, 0, sizeof r);
		fill_reply_header(&r.h, h, sizeof r, 0);
		/* the PSN of the process that holds key focus: the one its main connection registered (CreateApplication), the same that GetCurrentProcess / GetFrontProcess give it.  HIToolbox's
		 * TSMAppActivationHandler and CurrentProcessHasKeyFocus compare it with the current process (SLPSEqualProcess): with the connection id as the low word they never matched, so
		 * the text services (TSM) of a process were never made active and an input method never got a key.  A holder with no registered process keeps the old stand-in. */
		conn *kc = conn_by_id(holder), *kp = !kc ? NULL : kc->registered ? kc : wsd_conn_by_client_pid(wsd_conn_pid(kc));	/* the holder's own record first (by pid only finds Mach connections) */
		r.ndr = WS_NDR; r.is_default = dflt;
		if (kp && kp->registered) { r.psn_hi = kp->psn_hi; r.psn_lo = kp->psn_lo; } else r.psn_lo = holder;
		struct iovec v = { &r, sizeof r };
		return ws_ipc_send(c->fd, &v, 1, NULL, 0);
	}
	case SLS_MSG_GetTypingFocusProcess: {
		if (!simple_ok(h, len, sizeof(sls_header_only_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		conn *t = conn_by_id(ws_keyfocus_holder(srv, NULL));
		return t ? reply_value(c->fd, h, wsd_conn_pid(t)) : reply_simple(c->fd, h, -600);
	}
	case SLS_MSG_HideCursor: case SLS_MSG_ObscureCursor: case SLS_MSG_RevealCursor: {
		if (!simple_ok(h, len, sizeof(sls_terminate_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		uint32_t cid = ((const sls_terminate_req *)buf)->wid;
		int known = conn_by_id(cid) != NULL;
		if (h->msgh_id == SLS_MSG_RevealCursor) { if (known) ws_cursor_reveal(srv, cid); return reply_simple(c->fd, h, 0); }
		if (!known) return reply_simple(c->fd, h, h->msgh_id == SLS_MSG_HideCursor ? 1000 : 1001);
		if (h->msgh_id == SLS_MSG_HideCursor) ws_cursor_hide(srv, cid); else ws_cursor_obscure(srv, cid);
		return reply_simple(c->fd, h, 0);
	}
	case SLS_MSG_ShowCursor: {
		if (!simple_ok(h, len, sizeof(sls_two_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		const sls_two_req *q = (const void *)buf;
		if (conn_by_id((uint32_t)q->a)) ws_cursor_unhide(srv, (uint32_t)q->a, (uint8_t)q->b);
		return reply_simple(c->fd, h, 0);                                        /* always 0, even for an unknown connection */
	}
	case SLS_MSG_RegisterCursorWithData: return do_cursor_register(c, buf, len);
	case SLS_MSG_SetRegisteredCursor: case SLS_MSG_IsCursorRegistered: case SLS_MSG_GetRegisteredCursorDataSize: case SLS_MSG_GetRegisteredCursorData: {
		char name[SLS_CURSOR_NAME_MAX + 1];
		if (!cursor_name(h, buf, len, 0, name)) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		cursor_entry *e = cursor_find(c->id, name);
		if (h->msgh_id == SLS_MSG_IsCursorRegistered) { sls_value_reply r; memset(&r, 0, sizeof r); fill_reply_header(&r.h, h, sizeof r, 0); r.ndr = WS_NDR; r.value = e != NULL; struct iovec v = { &r, sizeof r }; return ws_ipc_send(c->fd, &v, 1, NULL, 0); }
		if (!e) return reply_simple(c->fd, h, 0x3ef);                    /* 1007 */
		if (h->msgh_id == SLS_MSG_SetRegisteredCursor) { cursor_apply(e); return reply_simple(c->fd, h, 0); }
		if (h->msgh_id == SLS_MSG_GetRegisteredCursorDataSize) return reply_value(c->fd, h, (int32_t)(e->cols * e->rows * e->frames * 4));
		return do_cursor_get_data(c, h, e);
	}
	case SLS_MSG_RemoveRegisteredCursor: {
		char name[SLS_CURSOR_NAME_MAX + 1];
		if (!cursor_name(h, buf, len, 4, name)) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		if (!name[0] || !strncmp(name, "com.apple.coregraphics.", 0x17)) return reply_simple(c->fd, h, 1000);   /* the system's own names are not removable */
		uint32_t n; memcpy(&n, buf + 0x24, 4);
		int global = buf[0x28 + ((n + 3) & ~3u)] != 0;
		for (int i = 0; i < MAXCURSORS; i++) if (cursors[i].used && !strcmp(cursors[i].name, name) && ((!cursors[i].global && cursors[i].owner == c->id) || (global && cursors[i].global))) cursor_free(&cursors[i]);
		return reply_simple(c->fd, h, 0);
	}
	case SLS_MSG_AddSurface: {
		if (!simple_ok(h, len, sizeof(sls_wid_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		uint32_t wid = ((const sls_wid_req *)buf)->wid;
		if (!holds_rights(c, wid)) return reply_simple(c->fd, h, CGS_ERROR_FAILURE);
		surf *sf = NULL;
		{ int ns = 0; for (int i = 0; i < MAXSURF; i++) if (surfs[i].used && surfs[i].owner == c->id) ns++; if (ns >= 128) return reply_simple(c->fd, h, CGS_ERROR_FAILURE); }       /* per-connection surface limit */
		for (int i = 0; i < MAXSURF && !sf; i++) if (!surfs[i].used) sf = &surfs[i];
		if (!sf) return reply_simple(c->fd, h, CGS_ERROR_FAILURE);
		memset(sf, 0, sizeof *sf); sf->used = 1; sf->wid = wid; sf->sid = next_sid++; sf->owner = c->id; sf->alpha = 1.0f;
		return reply_value(c->fd, h, (int32_t)sf->sid);
	}
	case SLS_MSG_RemoveSurface: {
		if (!simple_ok(h, len, sizeof(sls_surface_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		const sls_surface_req *q = (const void *)buf;
		return reply_simple(c->fd, h, wsd_remove_surface(c, q->wid, (uint32_t)q->level));
	}
	case SLS_MSG_BindSurface: {
		if (!simple_ok(h, len, sizeof(sls_bind_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		const sls_bind_req *q = (const void *)buf;
		return reply_simple(c->fd, h, wsd_bind_surface(c, q->wid, q->sid, q->kind, q->a, q->b));
	}
	case SLS_MSG_GetSurfaceBinding: {
		if (!simple_ok(h, len, sizeof(sls_surface_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		const sls_surface_req *q = (const void *)buf;
		surf *sf = surf_find(q->wid, (uint32_t)q->level);
		if (!sf) return reply_simple(c->fd, h, CGS_ERROR_FAILURE);
		sls_binding_reply r; memset(&r, 0, sizeof r);
		fill_reply_header(&r.h, h, sizeof r, 0);
		r.ndr = WS_NDR; r.kind = sf->kind; r.a = sf->a; r.b = sf->b;
		struct iovec v = { &r, sizeof r };
		return ws_ipc_send(c->fd, &v, 1, NULL, 0);
	}
	case SLS_MSG_MoveSurface: {                                                    /* wid@0x20, surface@0x24, x@0x28, y@0x2c (integers), size 0x30; write access needed; always 0 */
		if (!simple_ok(h, len, 0x30)) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		surf *sf = surf_find(rd32(buf, 0x20), rd32(buf, 0x24));
		if (sf && holds_rights(c, sf->wid)) { sf->ox = (int32_t)rd32(buf, 0x28); sf->oy = (int32_t)rd32(buf, 0x2c); }
		return reply_simple(c->fd, h, 0);
	}
	case SLS_MSG_OrderSurface: {                                                   /* wid@0x20, surface@0x24, mode@0x28, relative surface@0x2c, size 0x30; the stacking of a window's surfaces is not kept; always 0 */
		if (!simple_ok(h, len, 0x30)) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		return reply_simple(c->fd, h, 0);
	}
	case SLS_MSG_GetSurfaceBounds: {                                               /* wid@0x20, surface@0x24, size 0x28; reply 0x34: x y w h (integers) @0x24; 1000 unknown window, 1001 unknown surface (zeros) */
		if (!simple_ok(h, len, 0x28)) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		uint32_t wid = rd32(buf, 0x20); ws_rect f;
		if (ws_window_frame(srv, wid, &f)) return reply_simple(c->fd, h, 1000);
		surf *sf = surf_find(wid, rd32(buf, 0x24));
		if (!sf) return reply_simple(c->fd, h, 0x3e9);
		uint8_t r[0x34]; memset(r, 0, sizeof r);
		fill_reply_header((mach_msg_header_t *)r, h, sizeof r, 0);
		memcpy(r + 0x18, &WS_NDR, 8); wr32(r, 0x24, (uint32_t)sf->ox); wr32(r, 0x28, (uint32_t)sf->oy); wr32(r, 0x2c, (uint32_t)f.w); wr32(r, 0x30, (uint32_t)f.h);
		struct iovec v = { r, sizeof r };
		return ws_ipc_send(c->fd, &v, 1, NULL, 0);
	}
	case SLS_MSG_SetSurfaceOpacity: {                                              /* wid@0x20, surface@0x24, opaque (byte)@0x28, size 0x2c; always 0 */
		if (!simple_ok(h, len, 0x2c)) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		surf *sf = surf_find(rd32(buf, 0x20), rd32(buf, 0x24));
		if (sf && holds_rights(c, sf->wid)) sf->opaque = buf[0x28] != 0;
		return reply_simple(c->fd, h, 0);
	}
	case SLS_MSG_GetSurfaceOpacity: {                                              /* wid@0x20, surface@0x24, size 0x28; reply 0x28: the flag byte@0x24; 1000 unknown window, 1001 unknown surface */
		if (!simple_ok(h, len, 0x28)) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		uint32_t wid = rd32(buf, 0x20); ws_rect f;
		if (ws_window_frame(srv, wid, &f)) return reply_simple(c->fd, h, 1000);
		surf *sf = surf_find(wid, rd32(buf, 0x24));
		if (!sf) return reply_simple(c->fd, h, 0x3e9);
		uint8_t r[0x28]; memset(r, 0, sizeof r);
		fill_reply_header((mach_msg_header_t *)r, h, sizeof r, 0);
		memcpy(r + 0x18, &WS_NDR, 8); r[0x24] = sf->opaque;
		struct iovec v = { r, sizeof r };
		return ws_ipc_send(c->fd, &v, 1, NULL, 0);
	}
	case SLS_MSG_SetSurfaceListAlpha: {                                            /* wid@0x20, count@0x24 (<= 0x400), surface ids@0x28, alpha float after them; size 4 * count + 0x2c; 1000 without rights, 1001 for no surfaces or an unknown one */
		uint32_t n = h->msgh_size >= 0x2c ? rd32(buf, 0x24) : 0;
		if ((h->msgh_bits & MACH_MSGH_BITS_COMPLEX) || len != h->msgh_size || h->msgh_size < 0x2c || n > 0x400 || h->msgh_size != n * 4 + 0x2c) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
		uint32_t wid = rd32(buf, 0x20); float a; memcpy(&a, buf + 0x28 + 4 * n, 4);
		if (!ws_window_exists(srv, wid) || !holds_rights(c, wid)) return reply_simple(c->fd, h, 1000);
		if (n == 0) return reply_simple(c->fd, h, 0x3e9);
		int bad = 0; if (a != a) a = 0; a = a > 1 ? 1 : a < 0 ? 0 : a;
		for (uint32_t i = 0; i < n; i++) { surf *sf = surf_find(wid, rd32(buf, 0x28 + 4 * i)); if (sf) sf->alpha = a; else bad = 1; }
		return reply_simple(c->fd, h, bad ? 0x3e9 : 0);
	}
	case WS_MSG_PrivacyIndicator: {                                                /* the privacy indicator on or off (ws_indicator.h); the peer is the process on the socket, not what it says about itself */
		int pid = wsd_peer_pid(c->fd);
		unsigned g0 = ws_ind_generation();
		int rc = ws_ind_request(c->id, pid, buf, len, h->msgh_size);
		if (ws_ind_generation() != g0) ws_server_invalidate(srv);
		return reply_simple(c->fd, h, rc);
	}
	default: return sls_ext_dispatch(c, buf, len);
	}
}

/* FlushSurface: the client finished drawing; the bound buffer is ready to compose */
static int do_flush_surface(conn *c, const uint8_t *buf, size_t len)
{
	const mach_msg_header_t *h = (const mach_msg_header_t *)buf;
	if (!(h->msgh_bits & MACH_MSGH_BITS_COMPLEX) || h->msgh_size != sizeof(sls_flush_surface_req) || len < h->msgh_size)
		return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
	sls_flush_surface_req q; memcpy(&q, buf, sizeof q);
	if (q.body.msgh_descriptor_count != 1) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
	if (q.region.type != MACH_MSG_OOL_DESCRIPTOR || q.region.size != q.region_size || len != sizeof q + q.region.size)
		return reply_simple(c->fd, h, MIG_TYPE_ERROR);
	if (!holds_rights(c, q.wid)) return reply_simple(c->fd, h, CGS_ERROR_FAILURE);
	surf *sf = surf_find(q.wid, q.sid);
	if (!sf) return reply_simple(c->fd, h, CGS_ERROR_ILLEGAL_ARGUMENT);
	ws_rect bb = { 0, 0, 0, 0 };
	int has_region = 0;
	if (q.region.size) {                                       /* an empty region means the whole surface */
		ws_rect *r; int n;
		if (ws_region_parse(buf + sizeof q, q.region.size, &r, &n, &bb)) return reply_simple(c->fd, h, CGS_ERROR_FAILURE);
		free(r);
		has_region = 1;
	}
	if (sls_updates_hold(c->id, sf->wid, has_region ? &bb : NULL)) return reply_simple(c->fd, h, 0);      /* UI updates disabled for this connection: applied when they are enabled again */
	if (sf->kind == SLS_BIND_CONTEXT) ws_window_flush_rect(srv, sf->wid, has_region ? &bb : NULL);   /* copies and marks only this rectangle */
	return reply_simple(c->fd, h, 0);
}

/* wsbsd private: register a shared buffer received as file descriptors */
static int do_buffer_import(conn *c, const uint8_t *buf, size_t len, int *fds, int nfds)
{
	const mach_msg_header_t *h = (const mach_msg_header_t *)buf;
	int rc = 0, used[WS_IPC_MAX_FDS] = { 0 };
	wsx_buffer_import_req q;
	if (!(h->msgh_bits & MACH_MSGH_BITS_COMPLEX) || h->msgh_size != sizeof q || len != sizeof q) { rc = MIG_BAD_ARGUMENTS; goto fail; }
	memcpy(&q, buf, sizeof q);
	if (q.nplanes != 1 || q.body.msgh_descriptor_count != (uint32_t)q.nplanes || nfds < 1) { rc = MIG_BAD_ARGUMENTS; goto fail; }
	if (q.plane[0].type != MACH_MSG_PORT_DESCRIPTOR || q.plane[0].disposition != MACH_MSG_TYPE_MOVE_SEND || q.plane[0].name < 1 || (int)q.plane[0].name > nfds) { rc = MIG_TYPE_ERROR; goto fail; }
	int bpp = ws_buffer_bytes_per_pixel(q.fourcc);
	if (!bpp || q.width <= 0 || q.height <= 0 || q.width > 16384 || q.height > 16384 || (q.kind != WS_BUF_SHM && q.kind != WS_BUF_DMABUF) ||
	    q.stride[0] < (uint32_t)(q.width * bpp)) { rc = CGS_ERROR_ILLEGAL_ARGUMENT; goto fail; }
	{ int nb = 0; double bytes = 0;                                          /* per-connection limits: 64 buffers, 1 GiB of them */
	  for (int i = 0; i < MAXBUF; i++) if (bufs[i].id && bufs[i].owner == c->id) { nb++; bytes += (double)bufs[i].stride[0] * bufs[i].h; }
	  if (nb >= 64 || bytes + (double)q.stride[0] * q.height > 1024.0 * 1024 * 1024) { rc = CGS_ERROR_FAILURE; goto fail; } }
	ws_buffer *b = NULL;
	for (int i = 0; i < MAXBUF && !b; i++) if (!bufs[i].id) b = &bufs[i];
	if (!b) { rc = CGS_ERROR_FAILURE; goto fail; }
	ws_buffer_init(b);
	b->kind = q.kind; b->w = q.width; b->h = q.height; b->fourcc = q.fourcc; b->nplanes = 1;
	b->stride[0] = q.stride[0]; b->offset[0] = q.offset[0]; b->modifier = q.modifier;
	b->fd[0] = fds[q.plane[0].name - 1]; used[q.plane[0].name - 1] = 1;
	ws_buffer_map(b);                                          /* a linear buffer gets a CPU view (the software path and the GL upload path) */
	b->id = next_buf++;
#ifdef WS_GL
	if (glc && b->kind == WS_BUF_DMABUF && glc_import_buffer(glc, b) == 0) {      /* hardware path: EGLImage from the dma-buf */
		b->egl_image = b;                                      /* marker: the compositor holds the import */
		if (!b->cpu && (b->cpu = calloc(1, sizeof *b->cpu))) { b->cpu->w = b->w; b->cpu->h = b->h; b->cpu->stride = b->stride[0]; }   /* a GPU-only buffer: geometry, no pixels */
	}
#endif
	if (!b->cpu) { ws_buffer_close(b); memset(b, 0, sizeof *b); rc = CGS_ERROR_FAILURE; goto fail; }   /* tiled dma-buf and no GL import: unusable */
	b->owner = c->id;
	for (int i = 0; i < nfds; i++) if (!used[i]) close(fds[i]);
	return reply_value(c->fd, h, (int32_t)b->id);
fail:
	for (int i = 0; i < nfds; i++) if (!used[i]) close(fds[i]);
	return reply_simple(c->fd, h, rc);
}

/* PostEventRecord: decode the event record and synthesise the input it describes */
static int do_post_event(conn *c, const uint8_t *buf, size_t len)
{
	const mach_msg_header_t *h = (const mach_msg_header_t *)buf;
	if ((h->msgh_bits & MACH_MSGH_BITS_COMPLEX) || len < sizeof(sls_post_event_head) || len != h->msgh_size || h->msgh_size > 0x4038)
		return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
	sls_post_event_head hd; memcpy(&hd, buf, sizeof hd);
	uint32_t n = hd.record_len;
	if (n > 0x4000 || n > h->msgh_size - 0x38 || h->msgh_size != ((n + 3) & ~3u) + 0x38) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
	if (n == 0) return reply_simple(c->fd, h, CGS_ERROR_ILLEGAL_ARGUMENT);          /* nothing to decode: 1001 */
	ws_evrec rec;
	if (ws_evrec_parse(buf + 0x38, n, &rec)) return reply_simple(c->fd, h, CGS_ERROR_FAILURE);   /* undecodable record: 1000 */
	int type = ws_evrec_type(&rec);
	float fx = 0, fy = 0;
	ws_evrec_location(&rec, &fx, &fy);
	int x = (int)floorf(fx), y = (int)floorf(fy), b = ws_server_buttons(srv);
	switch (type) {                                                    /* CGEventType numbers */
	case 1: b |= 1; goto mouse;  case 2: b &= ~1; goto mouse;
	case 3: b |= 2; goto mouse;  case 4: b &= ~2; goto mouse;
	case 25: b |= 4; goto mouse; case 26: b &= ~4; goto mouse;
	case 5: case 6: case 7: case 27:
	mouse:
		ws_server_mouse(srv, x, y, b);
		break;
	case 12: ws_server_flags(srv, ws_evrec_flags(&rec)); break;          /* flagsChanged */
	case 22: {                                                          /* scroll wheel: point deltas (fields 96, 97), else line deltas (11, 12) x 10 */
		const ws_evfield *p1 = ws_evrec_find(&rec, 96), *p2 = ws_evrec_find(&rec, 97), *l1 = ws_evrec_find(&rec, 11), *l2 = ws_evrec_find(&rec, 12), *ic = ws_evrec_find(&rec, 88);
		int dy = p1 ? (int)p1->v[0] : l1 ? (int)l1->v[0] * 10 : 0, dx = p2 ? (int)p2->v[0] : l2 ? (int)l2->v[0] * 10 : 0;
		ws_server_scroll(srv, x, y, dx, dy, ic ? (int)ic->v[0] : 0);
		break;
	}
	case 10: case 11: {
		int kc = ws_evrec_keycode(&rec);
		if (kc >= 0) ws_server_key(srv, kc, type == 10);
		break;
	}
	default: break;                                                    /* flags-changed, scroll, ...: accepted, not delivered yet */
	}
	return reply_simple(c->fd, h, 0);
}


/* PostFilteredEventTapData (32025), ...Sync (32026) and ...OOL (32027): what SLEventPostToPid / SLEventPostToPSN send (style 2 = "to the process only"). Request (decompiled
 * __XPostFilteredEventTapData): style@0x20, tap id / PSN low@0x24, sequence / PSN high@0x28, u32@0x2c, data length n@0x30 (<= 0x4000), data@0x34, size pad4(n) + 0x34.
 * The data is a run of events: u32 token (0), u32 length, the event as CGEventCreateData makes it. SLEventPostToPid passes {1, pid}: a PSN whose low word is 1 and
 * whose high word is the pid. Delivery to the process: the key / mouse / flags / scroll event goes to the process's frontmost ordered-in window. Anyone may post
 * (the real server checks that the sender may synthesize events). */
static conn *process_for_psn(uint32_t lo, uint32_t hi)
{
	for (int i = 0; i < MAXCONN; i++) {
		conn *t = &conns[i];
		if (t->fd < 0) continue;
		if (lo == 1 && wsd_conn_pid(t) && (uint32_t)wsd_conn_pid(t) == hi) return t;            /* the pid-style PSN */
		if (t->registered && t->psn_lo == lo && t->psn_hi == hi) return t;
	}
	return NULL;
}

static int deliver_to_process(conn *t, const uint8_t *rec, size_t n)
{
	ws_evrec r;
	if (ws_evrec_parse(rec, n, &r)) return -1;
	ws_wid ids[1];
	if (ws_list_windows(srv, t->id, 1, ids, 1) < 1) return -1;                  /* no window to receive it */
	ws_rect f; if (ws_window_frame(srv, ids[0], &f)) return -1;
	int type = ws_evrec_type(&r);
	float fx = 0, fy = 0; ws_evrec_location(&r, &fx, &fy);
	int x = (int)floorf(fx) - f.x, y = (int)floorf(fy) - f.y;
	ws_event e; memset(&e, 0, sizeof e);
	e.x = x; e.y = y; e.flags = ws_evrec_flags(&r);
	switch (type) {
	case 1: case 3: case 25: e.type = WS_EV_MOUSE_DOWN; e.buttons = type == 1 ? 1 : type == 3 ? 2 : 4; break;
	case 2: case 4: case 26: e.type = WS_EV_MOUSE_UP; break;
	case 5: case 6: case 7: case 27: e.type = WS_EV_MOUSE_MOVE; break;
	case 10: case 11: { int kc = ws_evrec_keycode(&r); if (kc < 0) return -1; e.type = type == 10 ? WS_EV_KEY_DOWN : WS_EV_KEY_UP; e.key = kc; break; }
	case 12: e.type = WS_EV_FLAGS; break;
	case 22: {
		const ws_evfield *p1 = ws_evrec_find(&r, 96), *p2 = ws_evrec_find(&r, 97), *l1 = ws_evrec_find(&r, 11), *l2 = ws_evrec_find(&r, 12), *ic = ws_evrec_find(&r, 88);
		e.type = WS_EV_SCROLL; e.dy = p1 ? (int)p1->v[0] : l1 ? (int)l1->v[0] * 10 : 0; e.dx = p2 ? (int)p2->v[0] : l2 ? (int)l2->v[0] * 10 : 0; e.continuous = ic ? (int)ic->v[0] : 0;
		break;
	}
	default: return -1;
	}
	return ws_window_post(srv, ids[0], &e);
}

/* PostNotificationToConnection (30123) and PostBroadcastNotification (30122), decompiled __X routines: the notification is pushed to the connection's event channel.
 * ToConnection: type@0x20, n@0x24 (<= 0x4000), data@0x28, then the target connection id (u32 after the padded data); size pad4(n) + 0x2c.
 * Broadcast: type@0x20, n@0x24, data@0x28; size pad4(n) + 0x28; delivered to every connection whose notification interests (SetConnectionNotifyInterests) list the type. Always 0. */
int wsd_push_rc, wsd_push_errno;	/* TEMP tapdbg */
static void push_notification(conn *t, uint32_t type, const uint8_t *data, uint32_t n)
{
	if (!t || t->efd < 0) { static int n; if (type == 0x54415044u && n < 10) { n++; fprintf(stderr, "wsd: tap notification dropped: %s\n", t ? "no event channel" : "no connection"); } return; }
	wsx_notify_msg m; memset(&m, 0, sizeof m);
	m.h.msgh_bits = MACH_MSG_TYPE_MOVE_SEND_ONCE; m.h.msgh_size = sizeof m; m.h.msgh_id = WSX_NOTIFY_PUSH;
	m.ndr = WS_NDR; m.type = type; m.len = n > sizeof m.data ? (uint32_t)sizeof m.data : n; memcpy(m.data, data, m.len);
	int sr = ws_ipc_send(t->efd, &(struct iovec){ &m, sizeof m }, 1, NULL, 0); wsd_push_rc = sr; wsd_push_errno = sr ? errno : 0; { static int k; if (type == 0x54415044u && k < 10) { k++; fprintf(stderr, "wsd: tap notification to conn %u: send %d\n", t->id, sr); } }
}
void wsd_push_notification(uint32_t owner, uint32_t type, const uint8_t *data, uint32_t n) { push_notification(conn_by_id(owner), type, data, n); }

/* a notification of the window server for a Mach client (a real SkyLight process), when it asked for the type (30578): a datagram of kind 1, the payload [type u32][8 bytes][data] (the form of the
 * Mac's: 1201 carried 8 bytes and the 24 bytes of the data, a display notification none).  Found with SwiftUI/tools/msgtrace.c (the notify procedures of AppKit wrapped): when a window of the program is
 * ordered in, the Mac delivers 906 (started drawing, no data), 904 (application became visible, none), 912 (window became visible, the window id as 4 bytes) ... and AppKit turns them into
 * NSWindow.occlusionState = visible, which SwiftUI waits for before it renders. */
void wsd_note_mach(conn *c, uint32_t type, const void *data, uint32_t n)
{
	uint8_t rec[64];
	if (!c || !c->mach || n > 40) return;
	for (uint32_t k = 0; k < c->notify_n; k++) if (c->notify[k] == type) {
		memset(rec, 0, sizeof rec); memcpy(rec, &type, 4); if (n) memcpy(rec + 12, data, n);
		wsd_datagram_push(c, 1, rec, 12 + n);
		if (getenv("WSD_TRACE")) fprintf(stderr, "WindowServer: notification %u (%u bytes) to conn %u\n", type, n, c->id);
		return;
	}
}
void wsd_window_visible(conn *c, uint32_t wid)
{
	if (!c || !c->mach) return;
	for (int i = 0; i < 16; i++) if (c->vis_wids[i] == wid) return;	/* told once for each window */
	for (int i = 0; i < 16; i++) if (!c->vis_wids[i]) { c->vis_wids[i] = wid; break; }
	if (!c->vis_sent) { c->vis_sent = 1; wsd_note_mach(c, 906, NULL, 0); wsd_note_mach(c, 904, NULL, 0); }
	wsd_note_mach(c, 912, &wid, 4);
	{	/* then, as on the Mac: 1201 (the Dock's rectangle: 4 floats and two ints, here the 24 bytes that the Mac sent) and 827 (the window is a member of a space: its id) */
		static const uint8_t dock[24] = { 0x00, 0x00, 0x14, 0x42, 0x00, 0xc0, 0x37, 0x44, 0x00, 0xc0, 0x96, 0x44, 0x00, 0x00, 0x82, 0x42, 5, 0, 0, 0, 2, 0, 0, 0 };
		wsd_note_mach(c, 1201, dock, sizeof dock);
		wsd_note_mach(c, 827, &wid, 4);
	}
}

/* A render context of a client is shown by a CALayerHost in a window of another process (a remote view: the Open and Save panels).  AppKit in the owner keeps the controls that give access to something
 * disabled until the window server says that the view can be trusted (NSOcclusionDetectionView).  The notifications and their data, read from AppKit and SkyLight of the Mac: 818 (remote context status)
 * {context, 3: the event shape is valid}, 1343 / 1344 (drawn trusted / not) {context}, 1319 / 1318 (unobscured / obscured) {context, 0, the 64-bit time since which it is unobscured, 0 when it is not}.
 * Sent when the state changes, to an owner that listens for 1319 (its view is set up by then).  The state is looked at again by sls_remote_views_check (SkyLight server/sls_carender.c). */
#define RVIEWS 64
static struct rview { uint32_t conn, ctx; uint64_t since; uint8_t used, seen, placed, unob, trusted, sent_unob, sent_trusted; } rview[RVIEWS];
static uint64_t rview_now(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec; }
void wsd_remote_views_begin(void) { for (int i = 0; i < RVIEWS; i++) rview[i].seen = rview[i].placed = 0; }
void wsd_remote_view_state(uint32_t owner, uint32_t ctx, int shown, int unobscured, int trusted)
{
	struct rview *v = NULL, *empty = NULL;
	for (int i = 0; i < RVIEWS && !v; i++) if (rview[i].used && rview[i].conn == owner && rview[i].ctx == ctx) v = &rview[i]; else if (!rview[i].used && !empty) empty = &rview[i];
	if (!v) {
		conn *c = conn_by_id(owner);
		if (!c || !c->mach || !empty) return;
		uint32_t k = 0; while (k < c->notify_n && c->notify[k] != 1319) k++;
		if (k == c->notify_n) return;
		v = empty; memset(v, 0, sizeof *v); v->used = 1; v->conn = owner; v->ctx = ctx;
		uint32_t status[2] = { ctx, 3 };
		uint8_t rec[20]; uint32_t type = 818; memset(rec, 0, sizeof rec); memcpy(rec, &type, 4); memcpy(rec + 12, status, 8);	/* 818: a notify procedure of the process (SLSInstallRemoteContextNotificationHandlerV2), sent without asking the interest list */
		wsd_datagram_push(c, 1, rec, sizeof rec);
	}
	v->seen = 1;
	if (!shown) return;	/* a window that is not on the screen is no place where the view is: it neither covers it nor makes it usable */
	if (!v->placed) { v->placed = 1; v->unob = 1; v->trusted = 1; }
	v->unob &= !!unobscured; v->trusted &= !!trusted;	/* shown twice: every place has to be clean */
}
static void rview_send(struct rview *v)
{
	conn *c = conn_by_id(v->conn);
	if (!c) { v->used = 0; return; }
	if (v->trusted != v->sent_trusted) { wsd_note_mach(c, v->trusted ? 1343 : 1344, &v->ctx, sizeof v->ctx); v->sent_trusted = v->trusted; }
	if (v->unob != v->sent_unob) {
		uint32_t d[4] = { v->ctx, 0, 0, 0 };
		v->since = v->unob ? rview_now() : 0; memcpy(d + 2, &v->since, 8);
		wsd_note_mach(c, v->unob ? 1319 : 1318, d, sizeof d); v->sent_unob = v->unob;
		if (getenv("WSD_REMOTE_DEBUG")) { uint32_t k = 0, want = v->unob ? 1319 : 1318; while (k < c->notify_n && c->notify[k] != want) k++; fprintf(stderr, "WindowServer: remote view context %u: %s (conn %u, %s %u)\n", v->ctx, v->unob ? "unobscured" : "obscured", c->id, k < c->notify_n ? "told with" : "not listening for", want); }
	}
}
void wsd_remote_views_end(void)
{
	for (int i = 0; i < RVIEWS; i++) {
		struct rview *v = &rview[i];
		if (!v->used) continue;
		if (!v->placed) v->unob = v->trusted = 0;	/* on the screen nowhere */
		rview_send(v);
		if (!v->seen) v->used = 0;
	}
}
int wsd_remote_view_token_valid(uint32_t ctx, uint64_t token)
{
	for (int i = 0; i < RVIEWS; i++) if (rview[i].used && rview[i].ctx == ctx && rview[i].sent_unob) return rview[i].since <= token;
	return 0;
}

/* the client of a pid (the render server knows its clients by pid) */
void wsd_window_visible_pid(int pid, uint32_t wid)
{
	for (int i = 0; i < MAXCONN; i++) if (conns[i].fd >= 0 && conns[i].mach && (conns[i].cpid == pid || conns[i].pid == pid)) { wsd_window_visible(&conns[i], wid); return; }
}
/* the main connection of a client process (the one that registered the application, else its first Mach connection): the render server knows its clients by pid */
conn *wsd_conn_by_client_pid(int pid)
{
	conn *any = NULL;
	for (int i = 0; i < MAXCONN; i++) if (conns[i].fd >= 0 && conns[i].mach && (conns[i].cpid == pid || conns[i].pid == pid)) { if (conns[i].registered) return &conns[i]; if (!any) any = &conns[i]; }
	return any;
}
static int do_post_notification(conn *c, const uint8_t *buf, size_t len, int broadcast)
{
	const mach_msg_header_t *h = (const mach_msg_header_t *)buf;
	size_t fixed = broadcast ? 0x28 : 0x2c;
	if ((h->msgh_bits & MACH_MSGH_BITS_COMPLEX) || len != h->msgh_size || h->msgh_size < fixed || h->msgh_size > 0x4000 + fixed + 4) return reply_simple(c->fd, h, -304);
	uint32_t n = rd32(buf, 0x24), P = (n + 3) & ~3u;
	if (n > 0x4000 || h->msgh_size != P + fixed) return reply_simple(c->fd, h, -304);
	uint32_t type = rd32(buf, 0x20);
	if (broadcast) {
		for (int i = 0; i < MAXCONN; i++) {
			conn *t = &conns[i];
			if (t->fd < 0) continue;
			for (uint32_t k = 0; k < t->notify_n; k++) if (t->notify[k] == type) { push_notification(t, type, buf + 0x28, n); break; }
		}
	} else {
		push_notification(wsd_conn_by_id(rd32(buf, 0x28 + P)), type, buf + 0x28, n);
	}
	return reply_simple(c->fd, h, 0);
}

/* PostEventRecordTo (30120): request = header, NDR, PSN (hi@0x20, lo@0x24), n@0x28 (<= 0x4000), the record@0x2c, size pad4(n) + 0x2c. -304 for a bad size, -600 when no process has that PSN. */
static int do_post_event_record_to(conn *c, const uint8_t *buf, size_t len)
{
	const mach_msg_header_t *h = (const mach_msg_header_t *)buf;
	if ((h->msgh_bits & MACH_MSGH_BITS_COMPLEX) || len != h->msgh_size || h->msgh_size < 0x2c || h->msgh_size > 0x402c) return reply_simple(c->fd, h, -304);
	uint32_t n = rd32(buf, 0x28);
	if (n > 0x4000 || n > h->msgh_size - 0x2c || h->msgh_size != ((n + 3) & ~3u) + 0x2c) return reply_simple(c->fd, h, -304);
	conn *t = process_for_psn(rd32(buf, 0x24), rd32(buf, 0x20));
	if (!t) return reply_simple(c->fd, h, -600);
	if (n) deliver_to_process(t, buf + 0x2c, n);
	return reply_simple(c->fd, h, 0);
}

static int do_post_tap_data(conn *c, const uint8_t *buf, size_t len, int ool)
{
	const mach_msg_header_t *h = (const mach_msg_header_t *)buf;
	uint32_t style, a, b; const uint8_t *data; size_t n;
	if (!ool) {
		if ((h->msgh_bits & MACH_MSGH_BITS_COMPLEX) || len != h->msgh_size || h->msgh_size < 0x34 || h->msgh_size > 0x4034) return reply_simple(c->fd, h, -304);
		n = rd32(buf, 0x30);
		if (n > 0x4000 || n > h->msgh_size - 0x34 || h->msgh_size != ((n + 3) & ~(size_t)3) + 0x34) return reply_simple(c->fd, h, -304);
		style = rd32(buf, 0x20); a = rd32(buf, 0x24); b = rd32(buf, 0x28); data = buf + 0x34;
	} else {                                                                      /* one OOL descriptor (payload appended to the datagram), size 0x48 */
		if (!(h->msgh_bits & MACH_MSGH_BITS_COMPLEX) || h->msgh_size != 0x48 || len < 0x48 || rd32(buf, 0x18) != 1) return reply_simple(c->fd, h, -304);
		if (buf[0x27] != 1 || rd32(buf, 0x28) != rd32(buf, 0x44)) return reply_simple(c->fd, h, -300);
		n = rd32(buf, 0x28);
		if (len != 0x48 + n) return reply_simple(c->fd, h, -300);
		style = rd32(buf, 0x34); a = rd32(buf, 0x38); b = rd32(buf, 0x3c); data = buf + 0x48;
	}
	if (style == 0) sls_tap_post_result(a, b, data, n);                          /* an active tap's answer: tap id, sequence, the surviving events */
	if (style == 2) {
		conn *t = process_for_psn(a, b);
		size_t i = 0;
		while (t && n - i > 7) {
			uint32_t tok = rd32(data, i), l = rd32(data, i + 4);
			if (tok != 0 || l > n - i - 8) break;
			deliver_to_process(t, data + i + 8, l);
			i += 8 + l;
		}
	}
	return reply_simple(c->fd, h, 0);
}


/* The datagrams of a connection: the SkyLight of the Mac does not take the events from messages: it is woken (a message on its notification port) and asks for the stream with GetPortStreamOutofline (30117), whose
 * reply holds the records [kind u32][length u32][payload padded to 4]; kind 0 and 1 select a handler of the client. */
static int dg_wake_send(conn *c)		/* the client's notification port gets a message: it asks for the stream */
{
	mach_msg_header_t w; memset(&w, 0, sizeof w);
	w.msgh_bits = MACH_MSG_TYPE_MOVE_SEND_ONCE; w.msgh_size = sizeof w; w.msgh_id = 0x4e5;
	int rc = ws_ipc_send(c->efd, &(struct iovec){ &w, sizeof w }, 1, NULL, 0);
	if (rc >= 0) c->dg_wake = 1;
	return rc;
}
void wsd_datagram_push(conn *c, uint32_t kind, const void *payload, uint32_t n)
{
	uint32_t pad = (n + 3) & ~3u;

	if (!c) return;
	if (c->dgn + 8 + pad > c->dgcap) { size_t nc = (c->dgcap ? c->dgcap * 2 : 4096); while (nc < c->dgn + 8 + pad) nc *= 2; uint8_t *nb = realloc(c->dgq, nc); if (!nb) return; c->dgq = nb; c->dgcap = nc; }
	memcpy(c->dgq + c->dgn, &kind, 4); memcpy(c->dgq + c->dgn + 4, &n, 4);
	memset(c->dgq + c->dgn + 8, 0, pad); if (n) memcpy(c->dgq + c->dgn + 8, payload, n);
	c->dgn += 8 + pad;
	if (c->efd >= 0 && !c->dg_wake) {
		int rc = dg_wake_send(c);
		if (getenv("WSD_TRACE")) fprintf(stderr, "WindowServer:   wake of conn %u: %d (%u bytes queued)\n", c->id, rc, (unsigned)c->dgn);
	} else if (getenv("WSD_TRACE")) fprintf(stderr, "WindowServer:   no wake for conn %u (%s, %u bytes queued)\n", c->id, c->efd < 0 ? "no event channel" : "a wake is pending", (unsigned)c->dgn);
}


/* The first stream that the SkyLight of the Mac takes with GetPortStreamOutofline (captured on a Mac with SwiftUI/tools/msgtrace.c, the first pull of a plain AppKit program): a notification record (kind 1, 36 bytes: 0x4b1 = 1201 with the Dock
 * rectangle and two numbers) and a CGEvent record (kind 0, 416 bytes: an AppKit-defined event).  A real AppKit program waits for it before it orders its windows (SLSTransactionCommit). */
static const uint8_t first_note[36] = {177,4,0,0,53,28,0,0,0,0,0,0,0,0,8,66,0,64,54,68,0,128,151,68,0,0,142,66,5,0,0,0,2,0,0,0};
static const uint8_t first_event[416] = {0,0,0,3,53,64,1,0,3,0,0,0,54,64,1,0,0,0,0,0,55,64,1,0,13,0,0,0,56,192,2,0,0,0,0,0,0,0,0,0,57,192,2,0,0,0,0,0,0,0,0,0,58,0,1,0,108,138,232,156,65,68,0,0,59,64,1,0,64,0,0,0,51,64,1,0,0,0,0,0,52,64,1,0,163,150,5,0,41,64,1,0,0,0,0,0,43,64,1,0,0,0,0,0,44,64,1,0,0,0,0,0,101,64,1,0,0,0,0,0,42,0,1,0,0,0,0,0,0,0,0,0,45,64,1,0,0,0,0,0,102,64,1,0,0,0,0,0,103,64,1,0,0,0,0,0,104,64,1,0,0,0,0,0,87,0,1,0,0,0,0,0,0,0,0,0,40,64,1,0,158,50,0,0,39,64,2,0,76,192,4,0,0,0,0,0,85,64,1,0,163,150,5,0,105,64,1,0,0,0,0,0,106,64,1,0,0,0,0,0,107,64,1,0,32,3,0,0,174,16,112,0,0,0,0,3,0,0,1,0,108,138,232,156,65,68,0,0,3,64,1,0,64,0,0,0,4,64,1,0,163,150,5,0,15,64,1,0,13,0,0,0,16,0,1,0,1,0,0,0,0,0,0,0,17,0,1,0,158,50,0,0,254,140,0,0,18,0,1,0,158,50,0,0,254,140,0,0,13,16,32,0,233,66,208,65,37,25,159,213,43,210,241,224,165,141,84,144,74,163,59,59,220,117,3,76,9,202,36,152,85,136,57,165,83,64,1,0,1,0,0,0,84,64,15,0,45,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0};
static int do_get_stream(conn *c, const uint8_t *buf, size_t len)
{
	if (c->mach && !c->first_stream) { c->first_stream = 1; wsd_datagram_push(c, 1, first_note, sizeof first_note); wsd_datagram_push(c, 0, first_event, sizeof first_event); }
	const mach_msg_header_t *h = (const mach_msg_header_t *)buf;
	(void)len;
	/* The reply is ONE message of the socket (SOCK_SEQPACKET, net.local.seqpacket.maxseqpacket 8192 bytes): a queue of more than that (a client that asks late) could not be sent, the send failed with EMSGSIZE, dispatch refused the request and the connection was dropped;
	 * the bridge died of the SIGPIPE of its next write and every client lost the window server (the grey screen of the Control Center collapse, merger5 2026-12-09).  So the reply takes whole records up to
	 * what a message holds, the rest stays queued and the client is woken again. */
	size_t take = 0, lim = 8192 - 0x38 - 64;
	while (take + 8 <= c->dgn) {
		uint32_t rn; memcpy(&rn, c->dgq + take + 4, 4);
		size_t rec = 8 + (((size_t)rn + 3) & ~(size_t)3);
		if (take + rec > c->dgn) break;
		if (rec > lim) { if (take) break; fprintf(stderr, "WindowServer: conn %u: a datagram record of %zu bytes does not fit a message: dropped\n", c->id, rec); memmove(c->dgq, c->dgq + rec, c->dgn - rec); c->dgn -= rec; continue; }
		if (take + rec > lim) break;
		take += rec;
	}
	uint8_t m[0x38]; memset(m, 0, sizeof m);
	fill_reply_header((mach_msg_header_t *)m, h, sizeof m, 1);
	memcpy(m, &(uint32_t){ 0 }, 0);
	{ uint32_t one = 1; memcpy(m + 0x18, &one, 4); }
	m[0x24] = 1; m[0x25] = 1; m[0x27] = 1;			/* OOL descriptor: no deallocate, a copy, type 1 */
	{ uint32_t n = (uint32_t)take; memcpy(m + 0x28, &n, 4); memcpy(m + 0x34, &n, 4); }
	memcpy(m + 0x2c, &WS_NDR, 8);
	struct iovec v[2] = { { m, sizeof m }, { c->dgq, take } };
	int rc = ws_ipc_send(c->fd, v, take ? 2 : 1, NULL, 0);
	if (getenv("WSD_TRACE")) fprintf(stderr, "WindowServer: stream of conn %u pulled: %zu of %u bytes (send %d)\n", c->id, take, (unsigned)c->dgn, rc);
	if (rc < 0) fprintf(stderr, "WindowServer: stream of conn %u: the reply of %zu bytes could not be sent (errno %d)\n", c->id, take, errno);
	if (rc >= 0) { memmove(c->dgq, c->dgq + take, c->dgn - take); c->dgn -= take; }
	c->dg_wake = 0;
	if (rc >= 0 && c->dgn && c->efd >= 0) dg_wake_send(c);		/* more is queued: wake the client again */
	return rc;
}

static int do_new_connection(conn *c, const uint8_t *buf, size_t len, int *fds, int nfds)
{
	const mach_msg_header_t *h = (const mach_msg_header_t *)buf;
	if (!(h->msgh_bits & MACH_MSGH_BITS_COMPLEX) || len < sizeof(sls_new_connection_head) || len != h->msgh_size)
		return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
	sls_new_connection_head hd;
	memcpy(&hd, buf, sizeof hd);
	if (hd.body.msgh_descriptor_count != 2 || h->msgh_size < 0x54 || h->msgh_size > 0x454) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
	if (hd.port_a.disposition != MACH_MSG_TYPE_MOVE_SEND || hd.port_a.type != MACH_MSG_PORT_DESCRIPTOR ||
	    hd.port_b.disposition != MACH_MSG_TYPE_MOVE_SEND || hd.port_b.type != MACH_MSG_PORT_DESCRIPTOR)
		return reply_simple(c->fd, h, MIG_TYPE_ERROR);
	uint32_t n = hd.name_len, pad = (n + 3) & ~3u;
	if (n > 0x400 || h->msgh_size - 0x54 < n || h->msgh_size != pad + 0x54) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
	if (c->handshaken) return reply_simple(c->fd, h, CGS_ERROR_FAILURE);
	int sv[2] = { -1, -1 };
	if (nfds >= 1) {		/* the front of the Mach programs (wsbridge) brings the event channel itself: the end that WindowServer writes to; the client wakes on its notification port when something is written */
		sv[0] = fds[0]; for (int i = 1; i < nfds; i++) close(fds[i]);
		fcntl(sv[0], F_SETFL, fcntl(sv[0], F_GETFL) | O_NONBLOCK);
	} else {
		if (ws_ipc_socketpair(sv)) return reply_simple(c->fd, h, CGS_ERROR_FAILURE);
		fcntl(sv[0], F_SETFL, fcntl(sv[0], F_GETFL) | O_NONBLOCK);
	}
	memset(c->app, 0, sizeof c->app);
	memcpy(c->app, buf + sizeof hd, n < sizeof c->app - 1 ? n : sizeof c->app - 1);
	c->efd = sv[0]; c->handshaken = 1; c->pid = wsd_peer_pid(c->fd); c->mach = nfds >= 1;		/* a program of the Mac (through wsbridge) */
	if (getenv("WSD_TRACE")) fprintf(stderr, "WindowServer: conn %u new connection, app \"%s\" (peer pid %d)\n", c->id, c->app, c->pid);
	sls_new_connection_rep r; memset(&r, 0, sizeof r);
	{ mach_msg_header_t rh; fill_reply_header(&rh, h, sizeof r, 1); memcpy(&r.h, &rh, sizeof rh); }
	r.body.msgh_descriptor_count = 2;
	r.port1 = (mach_msg_port_descriptor_t){ .name = 0, .disposition = 20 /* MAKE_SEND */, .type = MACH_MSG_PORT_DESCRIPTOR };   /* the connection port: this socket */
	r.port2 = (mach_msg_port_descriptor_t){ .name = 1, .disposition = MACH_MSG_TYPE_MOVE_SEND, .type = MACH_MSG_PORT_DESCRIPTOR }; /* event channel */
	r.ndr = WS_NDR; r.connection_id = c->id;
	struct iovec v = { &r, sizeof r };
	int rc = ws_ipc_send(c->fd, &v, 1, sv[1] >= 0 ? &sv[1] : NULL, sv[1] >= 0 ? 1 : 0);
	if (sv[1] >= 0) close(sv[1]);
	return rc;
}

static int do_buffer_release(conn *c, const uint8_t *buf, size_t len)
{
	const mach_msg_header_t *h = (const mach_msg_header_t *)buf;
	if (!simple_ok(h, len, sizeof(wsx_buffer_release_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
	ws_buffer *b = buf_by_id((uint32_t)((const wsx_buffer_release_req *)buf)->level);
	if (!b || b->owner != c->id) return reply_simple(c->fd, h, CGS_ERROR_ILLEGAL_ARGUMENT);
	buf_release(b);
	return reply_simple(c->fd, h, 0);
}

/* ---- private wsbsd extension (ids 39001..) ---- */
static int do_private(conn *c, const uint8_t *buf, size_t len)
{
	const mach_msg_header_t *h = (const mach_msg_header_t *)buf;
	if (!simple_ok(h, len, sizeof(wsx_req))) return reply_simple(c->fd, h, MIG_BAD_ARGUMENTS);
	wsx_req q; memcpy(&q, buf, sizeof q);
	wsx_rep r; memset(&r, 0, sizeof r);
	fill_reply_header(&r.h, h, sizeof r, 0);
	r.ndr = WS_NDR;
	int32_t *a = q.a;
	if (!test_mode && (h->msgh_id == WSX_SCREENSHOT || h->msgh_id == WSX_INJECT_MOUSE || h->msgh_id == WSX_INJECT_KEY || h->msgh_id == WSX_QUIT))
		return reply_mig_error(c->fd, h, MIG_BAD_ID);          /* a client must not write files, forge input or stop the server */
	switch (h->msgh_id) {
	case WSX_FLUSH: r.retcode = holds_rights(c, (uint32_t)a[0]) ? 0 : CGS_ERROR_FAILURE; if (!r.retcode && !sls_updates_hold(c->id, (uint32_t)a[0], NULL)) ws_window_damage(srv, (ws_wid)a[0], NULL); break;
	case WSX_SCREENSHOT:
		q.s[sizeof q.s - 1] = 0;
		render_frame(screen, !(a[0] & 1));                       /* a[0] bit 0: leave the cursor out */
		if (fps_overlay) ws_draw_fps(screen);
		r.retcode = ws_write_ppm(screen, q.s) ? CGS_ERROR_FAILURE : 0;
		if (getenv("WSD_METAL_DEBUG")) { char p[sizeof q.s + 8]; snprintf(p, sizeof p, "%s.sw.ppm", q.s); ws_compose_scene_full(srv, screen); ws_write_ppm(screen, p); ws_server_force_full(srv); }	/* to compare: the same state drawn by the software compositor */
		break;
	case WSX_INJECT_MOUSE: ws_server_mouse(srv, a[0], a[1], a[2]); if (a[3] == 1) ws_server_scroll(srv, a[0], a[1], a[4], a[5], 0); break;        /* a[3] = 1: a scroll of (a[4], a[5]) points at the pointer */
	case WSX_INJECT_KEY:
		if (a[0] & 0x40000000) { uint32_t m = (uint32_t)a[0] & 0x3fffffff, cur = ws_server_modifier_flags(srv); ws_server_flags(srv, a[1] ? (cur | m) : (cur & ~m)); break; }          /* test injection of the modifier state */
		ws_server_key(srv, a[0], a[1]); break;
	case WSX_NEXT_EVENT: {
		ws_event e = { 0 };
		ws_next_event(srv, (ws_wid)a[0], &e);
		r.a[0] = e.type; r.a[1] = (int32_t)e.wid; r.a[2] = e.x; r.a[3] = e.y; r.a[4] = e.buttons; r.a[5] = e.key;
		break;
	}
	case WSX_GET_CURSOR: ws_cursor_pos(srv, &r.a[0], &r.a[1]); break;
	case WSX_FIND_WINDOW: r.a[0] = (int32_t)ws_find_window(srv, a[0], a[1]); break;
	case WSX_SET_SHADOW: r.retcode = holds_rights(c, (uint32_t)a[0]) && !ws_set_window_shadow(srv, (ws_wid)a[0], a[1], a[2]) ? 0 : CGS_ERROR_FAILURE; break;
	case WSX_CAPTURE: {                                  /* pixels of the composed scene: a[0..3] rect (all zero: the whole screen), a[4] window id (its frame, 0: none), a[5] bit 0: with the cursor; the reply carries a shared memory descriptor of w*h BGRA pixels */
		int x = a[0], y = a[1], w = a[2], hh = a[3];
		if (a[4]) { ws_rect f; if (ws_window_frame(srv, (ws_wid)a[4], &f)) return reply_mig_error(c->fd, h, MIG_BAD_ID); x = (int)f.x; y = (int)f.y; w = (int)f.w; hh = (int)f.h; }
		else if (w <= 0 || hh <= 0) { x = 0; y = 0; w = wsd_screen_w; hh = wsd_screen_h; }
		if (w <= 0 || hh <= 0 || w > 16384 || hh > 16384) { r.retcode = CGS_ERROR_FAILURE; break; }
		int fd = wsd_capture_shm(x, y, w, hh, a[5] & 1);
		if (fd < 0) { r.retcode = CGS_ERROR_FAILURE; break; }
		r.a[0] = w; r.a[1] = hh;
		struct iovec cv = { &r, sizeof r };
		int rc = ws_ipc_send(c->fd, &cv, 1, &fd, 1);
		close(fd);
		return rc;
	}
	case WSX_GET_FPS: r.a[0] = (int32_t)(ws_fps_rate() * 100 + 0.5); r.a[1] = (int32_t)(ws_fps_compose_ms() * 100 + 0.5); r.a[2] = (int32_t)(ws_fps_total() & 0x7fffffff); break;
	case WSX_SET_CURSOR: ws_server_set_cursor_shape(srv, a[0]); break;
	case WSX_SET_KEY: r.retcode = holds_rights(c, (uint32_t)a[0]) && !ws_set_key_window_by(srv, (ws_wid)a[0], c->id) ? 0 : CGS_ERROR_FAILURE; break;
	case WSX_SET_SPACE: r.retcode = holds_rights(c, (uint32_t)a[0]) ? ws_window_set_space(srv, (ws_wid)a[0], (uint32_t)a[1]) : CGS_ERROR_FAILURE; wsd_dirty = 1; break;
	case WSX_SET_ACTIVE_SPACE: ws_server_set_space(srv, (uint32_t)a[0]); wsd_dirty = 1; break;
	case WSX_SET_SHUTDOWN_SPLASH: if (c->uid == 0) { ws_server_set_shutdown_splash(srv, a[0]); wsd_dirty = 1; } else r.retcode = CGS_ERROR_FAILURE; break;
	case WSX_SET_NIGHT_SHIFT: ws_server_set_night_shift(srv, a[0]); wsd_dirty = 1; break;
	case WSX_GET_ACTIVE_SPACE: r.a[0] = (int32_t)ws_server_space(srv); break;
	case WSX_SET_GLASS: r.retcode = holds_rights(c, (uint32_t)a[0]) ? ws_set_window_glass_slot(srv, (ws_wid)a[0], a[7], (ws_rect){ a[1], a[2], a[3], a[4] }, a[5], a[6]) : CGS_ERROR_FAILURE; break;
	case WSX_QUIT: running = 0; break;
	case WSX_GET_CONNECTION_ID: r.a[0] = (int32_t)c->id; break;
	case WSX_GET_SCREEN: r.a[0] = wsd_screen_w; r.a[1] = wsd_screen_h; break;
	default: return reply_mig_error(c->fd, h, MIG_BAD_ID);
	}
	struct iovec v = { &r, sizeof r };
	return ws_ipc_send(c->fd, &v, 1, NULL, 0);
}

/* ReenableUpdateForConnectionSync (30038) carries a Mach semaphore of the client (the port descriptor: SkyLight's CGSUpdateManager::enable_updates_common waits on it for one second and logs "timed out waiting
 * for updates to reenable" otherwise; DisposeDragWindow of CoreDrag does that at the end of every drag, the main thread of the application stood still for a second).  The real server signals it when the displays
 * have been updated.  wsbridge gives the port as one end of a socketpair; a datagram (or the close) on this end makes it signal the semaphore. */
int wsd_sema_fd = -1;
void wsd_sema_signal(void)
{
	if (wsd_sema_fd < 0) return;
	uint8_t z[0x28]; memset(z, 0, sizeof z);
	(void)send(wsd_sema_fd, z, sizeof z, 0);
	close(wsd_sema_fd); wsd_sema_fd = -1;
}
static int dispatch2(conn *c, uint8_t *buf, size_t len, int *fds, int nfds);
static int dispatch(conn *c, uint8_t *buf, size_t len, int *fds, int nfds)
{
	/* The server routines of the SkyLight of macOS 26.7.2 are numbered one less than the ones of 27 (from 30521 on, where the 27 has SetHeadroomLimit and 26 has not: 30552 is CopySessionSpaceState there, 30553 here; read from the stubs of the SkyLight of 26): with
	 * WSD_OPSET=26 the request is taken for the routine of 27 and the reply keeps the number of the client. */
	static int set = -1;
	mach_msg_header_t *h0 = (mach_msg_header_t *)buf;

	if (set < 0) { const char *e = getenv("WSD_OPSET"); set = e && atoi(e) == 26 ? 26 : 27; }
	if (len >= 28 && h0->msgh_id == 0x50494400) {			/* the hello of the front of the Mach programs (wsbridge): the pid of the client that this socket belongs to (the peer of the socket is the front itself) */
		if (mach_services && (len < 40 || rd32(buf, 0x20) != (uint32_t)ws_mach_cookie || rd32(buf, 0x24) != (uint32_t)(ws_mach_cookie >> 32))) return -1;	/* with the Mac's services of its own no other program may speak for a process */
		if (mach_services && (len < 40 || rd32(buf, 0x20) != (uint32_t)ws_mach_cookie || rd32(buf, 0x24) != (uint32_t)(ws_mach_cookie >> 32))) return -1;	/* with the Mac's services of its own no other program may speak for a process */
		c->cpid = (int)rd32(buf, 0x18); c->dock = 0;
		if (mach_services) c->uid = (uid_t)rd32(buf, 0x1c);		/* the account of the client, from the audit token of its message */
		if (mach_services) c->uid = (uid_t)rd32(buf, 0x1c);		/* the account of the client, from the audit token of its message */
		if (getenv("WSD_TRACE")) fprintf(stderr, "WindowServer: conn %u is the process %d\n", c->id, c->cpid);
		return 0;
	}
	if (set == 26 && len >= sizeof *h0 && h0->msgh_id >= 30521 && h0->msgh_id < 30700) {
		int rc, delta = h0->msgh_id < 30635 ? 1 : h0->msgh_id == 30636 ? 8 : 0;		/* the shift of one ends at 30634 (the stubs of the SkyLight of 26: 30634 is InvalidateLiveUserAdjustmentForPreset = 30635 in 27; 30636 is MenuBarPrivacyIndicatorInset = 30644 in 27); from 30637 on the numbers are not read yet and stay */

		h0->msgh_id += delta; wsd_reply_id_delta = -delta;
		rc = dispatch2(c, buf, len, fds, nfds);
		wsd_reply_id_delta = 0;
		if (h0->msgh_id == 30578 && getenv("WSD_TEST_DG") && atoi(getenv("WSD_TEST_DG")) == 2) { for (uint32_t q = 0; q < c->notify_n; q++) { uint32_t rec[3] = { c->notify[q], 0, 0 }; wsd_datagram_push(c, 1, rec, sizeof rec); } fprintf(stderr, "WindowServer: pushed %u notifications of the interests\n", c->notify_n); }
		else if (h0->msgh_id == 30578 && getenv("WSD_TEST_DG")) { uint8_t z[16]; memset(z, 0, sizeof z); wsd_datagram_push(c, atoi(getenv("WSD_TEST_DG")) & 1, z, sizeof z); fprintf(stderr, "WindowServer: test datagram pushed\n"); { uint8_t *b2 = (uint8_t *)buf; fprintf(stderr, "WindowServer: 30578 request:"); for (size_t q = 0x18; q < len && q < 0x48; q++) fprintf(stderr, " %02x", b2[q]); fprintf(stderr, "\n"); } }
		return rc;
	}
	return dispatch2(c, buf, len, fds, nfds);
}
static int dispatch2(conn *c, uint8_t *buf, size_t len, int *fds, int nfds)
{
	if (len < sizeof(mach_msg_header_t)) { for (int i = 0; i < nfds; i++) close(fds[i]); return -1; }
	mach_msg_header_t *h = (mach_msg_header_t *)buf;
	if (h->msgh_id == WSX_BUFFER_IMPORT && h->msgh_size <= len) { h->msgh_local_port = c->id; return do_buffer_import(c, buf, len, fds, nfds); }
	if (h->msgh_id == SLS_MSG_NewConnectionPort) { h->msgh_local_port = c->id; return do_new_connection(c, buf, len, fds, nfds); }
	if (wsd_sema_fd >= 0) wsd_sema_signal();                            /* a reenable that was never answered (its handler did not run): the client waits on that semaphore */
	for (int i = 0; i < nfds; i++) {                                    /* every other request takes no descriptors; ReenableUpdateForConnectionSync takes the semaphore of the client */
		if (i == 0 && h->msgh_id == SLS_MSG_ReenableUpdateForConnectionSync) wsd_sema_fd = fds[i]; else close(fds[i]);
	}
	if (h->msgh_size < sizeof *h || h->msgh_size > len) return reply_mig_error(c->fd, h, MIG_BAD_ARGUMENTS);
	h->msgh_local_port = c->id;                                         /* the connection the request arrived on */
	int trace = getenv("WSD_TRACE") != NULL;                           /* looked at on every request: wsd.env sets it while the server runs */
	if (trace) fprintf(stderr, "WindowServer: request id %u (conn %u, pid %d, %u bytes)\n", h->msgh_id, c->id, c->pid, h->msgh_size);
	if (getenv("WSD_HEX_ID") && (uint32_t)atoi(getenv("WSD_HEX_ID")) == h->msgh_id) { fprintf(stderr, "WindowServer: request %u bytes:", h->msgh_id); for (size_t q = 0; q < len && q < 640; q++) fprintf(stderr, "%s%02x", q % 4 ? "" : " ", ((const uint8_t *)h)[q]); fprintf(stderr, "\n"); }	/* a debugging aid: the bytes of one request id */
	if (h->msgh_id >= WSX_FLUSH && h->msgh_id <= WSX_SET_NIGHT_SHIFT) { dirty = 1; return do_private(c, buf, len); }
	if (h->msgh_id == SLS_MSG_CreateWindow) { dirty = 1; return do_create_window(c, buf, len); }
	if (h->msgh_id == SLS_MSG_GetPortStreamOutofline) return do_get_stream(c, buf, len);
	if (h->msgh_id == SLS_MSG_FlushSurface) { dirty = 1; return do_flush_surface(c, buf, len); }
	if (h->msgh_id == WSX_BUFFER_RELEASE) return do_buffer_release(c, buf, len);
	if (h->msgh_id == SLS_MSG_PostEventRecord) { dirty = 1; return do_post_event(c, buf, len); }
	if (h->msgh_id == SLS_MSG_PostNotificationToConnection || h->msgh_id == SLS_MSG_PostBroadcastNotification) return do_post_notification(c, buf, len, h->msgh_id == SLS_MSG_PostBroadcastNotification);
	if (h->msgh_id == SLS_MSG_PostEventRecordTo) { dirty = 1; return do_post_event_record_to(c, buf, len); }
	if (h->msgh_id == SLS_MSG_PostFilteredEventTapData || h->msgh_id == SLS_MSG_PostFilteredEventTapDataSync) { dirty = 1; return do_post_tap_data(c, buf, len, 0); }
	if (h->msgh_id == SLS_MSG_PostFilteredEventTapDataOOL) { dirty = 1; return do_post_tap_data(c, buf, len, 1); }
	if (h->msgh_id == WS_MSG_PrivacyIndicator || (h->msgh_id >= 29000 && h->msgh_id < 29042) || (h->msgh_id >= SLS_MSGID_BASE && h->msgh_id < SLS_MSGID_END) ||
	    (h->msgh_id >= 32000 && h->msgh_id < 32074) || (h->msgh_id >= 33000 && h->msgh_id < 33029) || (h->msgh_id >= 34000 && h->msgh_id < 34010)) {
		int rc = do_simple(c, buf, len);
		if (rc != -2) { dirty = 1; return rc; }
	}
	if (trace) fprintf(stderr, "WindowServer: id %u is not implemented\n", h->msgh_id);
	return reply_mig_error(c->fd, h, MIG_BAD_ID);                       /* known id we do not implement, or an unknown id */
}

conn *wsd_conn_by_psn(uint32_t hi, uint32_t lo) { for (int i = 0; i < MAXCONN; i++) if (conns[i].fd >= 0 && conns[i].registered && conns[i].psn_hi == hi && conns[i].psn_lo == lo) return &conns[i]; return NULL; }
conn *wsd_conn_by_id(uint32_t id) { for (int i = 0; i < MAXCONN; i++) if (conns[i].fd >= 0 && conns[i].id == id) return &conns[i]; return NULL; }
int wsd_conn_ids_of_pid(int pid, uint32_t *ids, int max) { int n = 0; for (int i = 0; i < MAXCONN && n < max; i++) if (conns[i].fd >= 0 && (conns[i].cpid ? conns[i].cpid : conns[i].pid) == pid && pid > 0) ids[n++] = conns[i].id; return n; }	/* every connection of a process (an AppKit program has several; a Mac program's connections come through wsbridge: cpid is the program) */
int wsd_conns_for_pid(int pid, uint32_t *ids, int max) { return wsd_conn_ids_of_pid(pid, ids, max); }
static conn *conn_by_fd(int fd) { for (int i = 0; i < MAXCONN; i++) if (conns[i].fd == fd) return &conns[i]; return NULL; }


#ifdef WS_KMS
static uint64_t wsd_now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000; }
static uint64_t restart_due;
static void restart_layout_clients(void)
{
	if (!getenv("WSD_NO_RESTART_CLIENTS")) {
		/* the Finder and the menu bar lay themselves out again (NSApplicationDidChangeScreenParametersNotification).  The programs of the Mac's frameworks get 124 (the new seed: they fetch the display state
		 * again), 100, 114 and 115, but SkyLight does not call their display reconfiguration callbacks yet (the Dock's CGDisplayRegisterReconfigurationCallback never fired on the ISO VM, 2026-11-30): until it
		 * does they restart (launchd brings them back laid out on the new screen).  WSD_NO_RESTART_CLIENTS=1 tests the notifications alone */
		/* iconservicesagent first: the clients restarted here die in the middle of their icon requests, which can leave the agent's listener wedged (IconServices README); a new agent
		 * starts on the next request */
		static const char *const names[] = { "iconservicesagent", "Dock", "ControlCenter", "Spotlight", "SystemUIServer" };	/* SystemUIServer (the GNUstep bar): one of its windows stayed over the status items after a resize (they showed again when it was killed) */
		for (int i = 0; i < 5; i++) { pid_t p = fork(); if (p == 0) { execlp("pkill", "pkill", "-x", names[i], (char *)NULL); _exit(127); } }
	}
}
/* Display hotplug: the connector's preferred mode changed (the host resized a virtual display, another monitor was plugged in). The screen gets a new size: new scan-out buffers,
 * the server, the GL targets and the screen surface follow, and the clients that lay themselves out by the screen size (the Dock, the menu bar) are restarted (launchd brings them back). */
static void display_changed(ws_kms *kms, int *hw_cursor, uint64_t *last_gen)
{
	int w = 0, h = 0;
	if (ws_kms_set_mode(kms, &w, &h)) { fprintf(stderr, "WindowServer: display changed but the new mode could not be set\n"); return; }
	fprintf(stderr, "WindowServer: display changed: %dx%d\n", w, h);
	wsd_screen_w = w; wsd_screen_h = h;
	ws_server_resize(srv, w, h);
	ws_surface *ns = ws_surface_new(w, h); if (ns) { ws_surface_free(screen); screen = ns; }
#ifdef WS_GL
	if (glc && glc_resize(glc, w, h)) { fprintf(stderr, "WindowServer: GL targets for the new size failed, using the software compositor\n"); glc_destroy(glc); glc = NULL; }
#endif
	*hw_cursor = 0; *last_gen = ~0ULL;
	/* the clients that lay themselves out by the screen (the desktop picture of the Finder, the Dock, the menu bar) are told as the real WindowServer tells them: the notifications that SkyLight's
	 * display code registers for in every process (decompiled: initDisplays adds callbacks for 100 = display will reconfigure, 114 = display reconfigured, 115 = reconfiguration finalized; they read the
	 * new geometry from the server by themselves and call the CGDisplayReconfigurationCallbacks of the process, which AppKit turns into NSApplicationDidChangeScreenParametersNotification) */
	{
		static const uint32_t types[4] = { 124, 100, 114, 115 }; int told = 0;
		extern uint64_t sls_display_seed; sls_display_seed++;	/* 124 first: the processes take the new seed and fetch the display system state again (else SkyLight keeps the old size and never calls the callbacks) */
		for (int t = 0; t < 4; t++) for (int i = 0; i < MAXCONN; i++) {
			conn *c = &conns[i]; if (c->fd < 0 || c->efd < 0) continue;
			for (uint32_t k = 0; k < c->notify_n; k++) if (c->notify[k] == types[t]) {
				/* 115 carries the CGDisplayChangeSummaryFlags as 4 bytes: SkyLight's displayConfigFinalizedProc takes its 0x7000 bits when the length is 4, HIToolbox's CGDisplayChangedCallback
				 * (the 'dcf2' toolbox listener of type 0x73) reads them without checking (a notification without data crashed every HIToolbox client); 100 and 114 carry none */
				uint32_t fl = 0x1000 /* kCGDisplayDesktopShapeChangedFlag */ | 0x8 /* kCGDisplaySetModeFlag */;
				if (types[t] == 124) wsd_note_mach(c, 124, &sls_display_seed, 8); else wsd_note_mach(c, types[t], types[t] == 115 ? &fl : NULL, types[t] == 115 ? 4 : 0);
				told++; break; }
		}
		for (int i = 0; i < MAXCONN; i++) { conn *c = &conns[i]; if (c->fd < 0) continue; fprintf(stderr, "WindowServer: conn %u pid %d mach %d efd %d interests %u:", c->id, c->cpid, c->mach, c->efd, c->notify_n); for (uint32_t k = 0; k < c->notify_n && k < 24; k++) fprintf(stderr, " %u", c->notify[k]); fprintf(stderr, "\n"); }
		fprintf(stderr, "WindowServer: display reconfiguration announced %d times to the connections that asked for it\n", told);
	}
	restart_due = wsd_now_ms() + 1500;	/* the clients restart once the display has settled (a host window being resized sends several sizes in a row) */


}
#endif

/* A debugging aid: once a second the file /var/run/wsbsd/wsd.env (WSD_ENV_FILE) is looked at; when it changed, the environment of the window server is set from its lines (NAME=value; a line NAME alone or
 * NAME= removes the variable; # starts a comment).  The tracing switches of the server (WSD_TRACE, WSD_CA_DEBUG, WSD_GLASS_RECTS ...) are read with getenv at the place of use, so a trace is switched on and off
 * without a restart of the window server (and of everything that is connected to it). */
/* WSD_STATS=1 (the environment file switches it on at run time): one line every 10 s with what the server holds, for the long-run degradation hunt (docs/development/FINDER-PIXEL-DIFF.md, stab) */
static void wsd_stats_poll(void)
{
	static time_t last;
	time_t now = time(NULL);
	if (!getenv("WSD_STATS") || now - last < 10) return;
	last = now;
	int nw, on, wt = 0, st = 0, it = 0, ns = 0, nb = 0; double mb;
	ws_server_stats(srv, &nw, &on, &mb);
#ifdef WS_GL
	glc_stats(glc, &wt, &st, &it, 0);
#endif
	for (int i = 0; i < MAXSURF; i++) if (surfs[i].used) ns++;
	for (int i = 0; i < MAXBUF; i++) if (bufs[i].id) nb++;
	struct rusage ru; getrusage(RUSAGE_SELF, &ru);
	fprintf(stderr, "WindowServer: stats: windows %d on screen %d backing %.0f MB; GL textures window %d shadow %d import %d; surfaces %d buffers %d; scenes %d layers %d images %d; maxrss %ld MB\n", nw, on, mb, wt, st, it, ns, nb, ca_nscenes(), ca_nlayers(), ca_nimages(), ru.ru_maxrss / 1024);
}
static void wsd_env_poll(void)
{
	static time_t last_check, last_mtime; static int seen_file;
	time_t now = time(NULL);
	struct stat st; FILE *f; char line[256];
	const char *path = getenv("WSD_ENV_FILE");
	if (now == last_check) return;
	last_check = now;
	if (stat(path ? path : "/var/run/wsbsd/wsd.env", &st) != 0) { seen_file = 0; return; }
	if (seen_file && st.st_mtime == last_mtime) return;
	seen_file = 1; last_mtime = st.st_mtime;
	if (!(f = fopen(path ? path : "/var/run/wsbsd/wsd.env", "r"))) return;
	while (fgets(line, sizeof line, f)) {
		char *nl = strchr(line, '\n'), *eq;
		if (nl) *nl = 0;
		if (!*line || *line == '#') continue;
		if ((eq = strchr(line, '='))) { *eq = 0; if (eq[1]) setenv(line, eq + 1, 1); else unsetenv(line); }
		else unsetenv(line);
		fprintf(stderr, "WindowServer: environment %s %s\n", line, eq && eq[1] ? eq + 1 : "(removed)");
	}
	fclose(f);
}


int main(int argc, char **argv)
{
	const char *path = getenv("WS_SOCKET") ? getenv("WS_SOCKET") : DEFAULT_SOCKET;
	int w = 1280, h = 800, sandbox = 0, vnc_port = 0, vnc_ls = -1; ws_input vin;
	int vnc_updates = 0, vnc_backlog_loops = 0; double vnc_render_ms = 0, vnc_report = 0;
	const char *backend = "headless", *card = "/dev/dri/card0", *renderer = "sw", *render_node = "/dev/dri/renderD128";
	if (getenv("WSD_FPS")) fps_overlay = 1;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-s") && i + 1 < argc) path = argv[++i];
		else if (!strcmp(argv[i], "-g") && i + 1 < argc) sscanf(argv[++i], "%dx%d", &w, &h);
		else if (!strcmp(argv[i], "-b") && i + 1 < argc) backend = argv[++i];
		else if (!strcmp(argv[i], "-c") && i + 1 < argc) card = argv[++i];
		else if (!strcmp(argv[i], "-r") && i + 1 < argc) renderer = argv[++i];          /* sw | gl */
		else if (!strcmp(argv[i], "-n") && i + 1 < argc) render_node = argv[++i];
		else if (!strcmp(argv[i], "-t")) test_mode = 1;
		else if (!strcmp(argv[i], "-m")) mach_services = 1;                                 /* the Mac's Mach services (a Mach-O build only) */
		else if (!strcmp(argv[i], "-m")) mach_services = 1;                                 /* the Mac's Mach services (a Mach-O build only) */
		else if (!strcmp(argv[i], "-F")) fps_overlay = 1;                                  /* the frame rate in the top right corner (also WSD_FPS=1) */
		else if (!strcmp(argv[i], "-S")) sandbox = 1;
		else if (!strcmp(argv[i], "-V") && i + 1 < argc) vnc_port = atoi(argv[++i]);
	}
#ifdef WS_KMS
	ws_kms *kms = NULL;
	ws_evdev *input = NULL;
	int hw_cursor = 0;                          /* the cursor lives on the hardware plane: moving it needs no frame */
	uint64_t last_gen = ~0ULL; uint32_t last_cursor_serial = ~0u; int last_cx = -1, last_cy = -1;
	int vt_ok = 0, vt_active = 1;               /* console switching: vt_active is 0 while another VT is in front */
	if (!strcmp(backend, "kms")
#ifdef WS_BRIDGE
	    || !strcmp(backend, "bridge")		/* -b bridge -c SOCKET: the display helper (src/backend_bridge.c) */
#endif
	    ) {
		kms = ws_kms_open(card, &w, &h);
		if (!kms) { fprintf(stderr, "WindowServer: cannot open KMS device %s\n", card); return 1; }
		input = ws_evdev_open("/dev/input");
		if (!input || ws_evdev_count(input) == 0) fprintf(stderr, "WindowServer: warning: no evdev input devices readable\n");
	}
#else
	if (strcmp(backend, "headless")) { fprintf(stderr, "WindowServer: backend '%s' not built in (use gmake kms on FreeBSD)\n", backend); return 1; }
	(void)card;
#endif
	wsd_screen_w = w; wsd_screen_h = h;
	signal(SIGPIPE, SIG_IGN);
	srv = ws_server_new(w, h); if (getenv("WSD_SPLASH")) ws_server_set_splash(srv, 1);
	ca_set_chameleon_source(chameleon_source);
	ws_server_set_window_moved_cb(srv, wsd_tell_window_moved);
	ws_server_set_window_drag_end_cb(srv, wsd_tell_window_drag_end);
	screen = ws_surface_new(w, h);
	if (!srv || !screen) { fprintf(stderr, "WindowServer: out of memory\n"); return 1; }
	if (!strcmp(renderer, "gl")) {
#ifdef WS_GL
		glc = glc_create(render_node, w, h);
		if (glc) fprintf(stderr, "WindowServer: GL compositor: %s\n", glc_describe(glc));
		if (glc && strstr(glc_describe(glc), "llvmpipe") && !getenv("WSD_FORCE_GL")) {		/* the GL of the CPU: it composes slower than the software compositor of ours (3 frames a second with the glass of a panel at 1080 p against 8 to 10) */
			fprintf(stderr, "WindowServer: the GL renderer is llvmpipe (the CPU): using the software compositor (WSD_FORCE_GL=1 keeps GL)\n"); glc_destroy(glc); glc = NULL; }
		else if (!glc) fprintf(stderr, "WindowServer: GL compositor unavailable (EGL/GLES2 could not be initialised), using the software compositor\n");
#else
		fprintf(stderr, "WindowServer: built without GL (use gmake gl on FreeBSD), using the software compositor\n");
		(void)render_node;
#endif
	}
#ifdef WS_METAL
	{
		const char *c = getenv("WSD_COMPOSITOR");
		pthread_t t;
		if (c && !strcmp(c, "metal") && !pthread_create(&t, NULL, metal_start, NULL)) pthread_detach(t);
	}
#endif
	for (int i = 0; i < MAXCONN; i++) { conns[i].fd = -1; conns[i].efd = -1; }
	ws_server_set_event_sink(srv, push_event, NULL); ws_owner_visible_hook = owner_on_console; ws_space_changed_hook = space_changed;
	ws_server_set_key_filter(srv, tap_key_filter, NULL);
	ws_server_set_aux_sink(srv, tap_aux_key, NULL);

	int ls = ws_ipc_listen(path);
	if (ls < 0) { perror("WindowServer: listen"); return 1; }
	int kq = kqueue();
	struct kevent ev;
	EV_SET(&ev, ls, EVFILT_READ, EV_ADD, 0, 0, NULL);
	if (kevent(kq, &ev, 1, NULL, 0, NULL) < 0) { perror("WindowServer: kevent"); return 1; }
	int cals = wsd_ca_listen(getenv("WSD_CA_SOCKET") ? getenv("WSD_CA_SOCKET") : "/tmp/WindowServer-ca.sock");		/* the CoreAnimation commits of carender-stub */
	if (cals >= 0) { EV_SET(&ev, cals, EVFILT_READ, EV_ADD, 0, 0, NULL); kevent(kq, &ev, 1, NULL, 0, NULL); }
#ifdef WS_KMS
	if (kms) {
		EV_SET(&ev, ws_kms_fd(kms), EVFILT_READ, EV_ADD, 0, 0, NULL);
		kevent(kq, &ev, 1, NULL, 0, NULL);
		for (int i = 0; input && i < ws_evdev_count(input); i++) {
			if (ws_evdev_fd(input, i) < 0) continue;
			EV_SET(&ev, ws_evdev_fd(input, i), EVFILT_READ, EV_ADD, 0, 0, NULL);
			kevent(kq, &ev, 1, NULL, 0, NULL);
		}
		vt_ok = wsd_vt_setup(strncmp(card, "/dev/dri", 8) ? card : "/dev/ttyv0") == 0;                              /* console switching: SIGUSR1 = leave, SIGUSR2 = come back */
		signal(SIGUSR1, SIG_IGN); signal(SIGUSR2, SIG_IGN); signal(SIGTERM, SIG_IGN); signal(SIGINT, SIG_IGN);
		int sigs[4] = { SIGUSR1, SIGUSR2, SIGTERM, SIGINT };
		for (int i = 0; i < 4; i++) { EV_SET(&ev, sigs[i], EVFILT_SIGNAL, EV_ADD, 0, 0, NULL); kevent(kq, &ev, 1, NULL, 0, NULL); }
		if (!vt_ok) fprintf(stderr, "WindowServer: not on a vt(4) console: no console switching (input stays grabbed)\n");
	}
#endif
	if (vnc_port > 0) {                                                            /* -V port: a VNC viewer on 127.0.0.1:port (WSD_VNC_PASSWORD, at most 8 characters, enables password authentication) */
		const char *pw = getenv("WSD_VNC_PASSWORD");
		vnc_ls = wsd_vnc_listen(vnc_port, pw);
		if (vnc_ls < 0) { perror("WindowServer: vnc listen"); return 1; }
		EV_SET(&ev, vnc_ls, EVFILT_READ, EV_ADD, 0, 0, NULL); kevent(kq, &ev, 1, NULL, 0, NULL);
		ws_input_init(&vin, w, h); vin.accel = 0;
		fprintf(stderr, "WindowServer: VNC on 127.0.0.1:%d%s\n", vnc_port, pw && *pw ? " (password)" : " (no password)");
	}
	fprintf(stderr, "WindowServer: %dx%d, backend %s, listening on %s\n", w, h, backend, path);
	if (mach_services) {
#ifdef WS_MACH_SERVICES
		if (ws_mach_front_start(path) != 0) { fprintf(stderr, "WindowServer: cannot serve the Mach services\n"); return 1; }
#else
		fprintf(stderr, "WindowServer: -m: built without the Mach services (make macho)\n"); return 1;
#endif
	}
	if (mach_services) {
#ifdef WS_MACH_SERVICES
		if (ws_mach_front_start(path) != 0) { fprintf(stderr, "WindowServer: cannot serve the Mach services\n"); return 1; }
#else
		fprintf(stderr, "WindowServer: -m: built without the Mach services (make macho)\n"); return 1;
#endif
	}
	if (sandbox) { if (wsd_sandbox_enter(ls, kq) == 0) fprintf(stderr, "WindowServer: capability mode\n"); else if (sandbox == 2) return 1; }

	while (running) {
		struct kevent out[16];
		struct timespec frame = { 0, 16 * 1000 * 1000 }, *to = NULL;
#ifdef WS_KMS
		if (kms && (ws_server_generation(srv) != last_gen || !hw_cursor)) to = &frame;
		struct timespec tick = { 1, 0 }; if (kms && !to) to = &tick;             /* wake up once a second to look for a display change */
#else
		(void)frame;
#endif
		if (vnc_ls >= 0 && wsd_vnc_connected()) to = &frame;                      /* a viewer is attached: wake up to send updates */
		struct timespec held; { int ms = sls_tap_poll(); { int tm = sls_transition_poll(); if (tm >= 0 && (ms < 0 || tm < ms)) ms = tm; } if (ms >= 0) { held.tv_sec = ms / 1000; held.tv_nsec = (long)(ms % 1000) * 1000000L; if (!to || ms < 16) to = &held; } }   /* a key event held by an active tap times out */
#ifdef WS_KMS
		struct timespec scan_to = { 1, 0 };                                       /* USB keyboards and mice enumerate late (or are plugged in later): look for new input devices every second */
		if (input && (!to || to->tv_sec > 0)) to = &scan_to;
#endif
		{ static struct timespec fr16 = { 0, 16 * 1000 * 1000 }; if (ws_server_cursor_animating()) to = &fr16; }
		if (fus_active) { static struct timespec q = { 0, 250 * 1000 * 1000 }; if (!to || to->tv_sec > 0 || to->tv_nsec > q.tv_nsec) to = &q; }       /* the console may change at any time: look at it four times a second */
		{ static struct timespec one_s = { 1, 0 }; if (cals >= 0 && (!to || to->tv_sec >= 1)) to = &one_s; }	/* the render clients are looked at once a second */
		int n = kevent(kq, NULL, 0, out, 16, to);
		wsd_env_poll();
		wsd_stats_poll();
		wsd_window_state_sync();
		{ static time_t last_dead; time_t nowd = time(NULL); if (nowd != last_dead) { last_dead = nowd; if (reap_dead_conns(srv, cals)) dirty = 1; } }	/* connections of clients that were killed: their windows go (wsbridge sees only a process that no longer exists, not a zombie) */
		if (cals >= 0) { static time_t last_reap; time_t nowr = time(NULL); if (nowr != last_reap) { last_reap = nowr; if (wsd_ca_reap(srv)) dirty = 1; } }	/* render clients that are gone lose their windows */
		{ static uid_t seen = (uid_t)-2; sess_refresh(); uid_t now_c = fus_active ? console_uid : (uid_t)-3; if (now_c != seen) { seen = now_c; ws_server_invalidate(srv); dirty = 1; } }
		if (n < 0) { if (errno == EINTR) continue; perror("WindowServer: kevent"); break; }
#ifdef WS_KMS
		if (input) {
			static struct timespec last_scan; struct timespec now_ts; clock_gettime(CLOCK_MONOTONIC, &now_ts);
			if (now_ts.tv_sec != last_scan.tv_sec && (now_ts.tv_sec - last_scan.tv_sec >= 1)) {
				last_scan = now_ts;
				int first = ws_evdev_rescan(input);
				for (int j = first < 0 ? ws_evdev_count(input) : first; j < ws_evdev_count(input); j++) if (ws_evdev_fd(input, j) >= 0) { EV_SET(&ev, ws_evdev_fd(input, j), EVFILT_READ, EV_ADD, 0, 0, NULL); kevent(kq, &ev, 1, NULL, 0, NULL); }
			}
		}
#endif
		int served = 0, bursts = 0; struct timespec burst_t0; clock_gettime(CLOCK_MONOTONIC, &burst_t0);
	serve_ready:
		for (int i = 0; i < n; i++) {
			int fd = (int)out[i].ident;
			if (vnc_ls >= 0 && out[i].filter == EVFILT_READ && fd == vnc_ls) { int cfd = wsd_vnc_accept(); if (cfd >= 0) { EV_SET(&ev, cfd, EVFILT_READ, EV_ADD, 0, 0, NULL); kevent(kq, &ev, 1, NULL, 0, NULL); } continue; }
			if (vnc_ls >= 0 && out[i].filter == EVFILT_READ && fd == wsd_vnc_client_fd()) { wsd_vnc_read(srv, &vin, w, h, "WindowServer"); dirty = 1; continue; }
#ifdef WS_KMS
			if (out[i].filter == EVFILT_SIGNAL) {
				if (fd == SIGUSR1) { vt_active = 0; if (kms) ws_kms_pause(kms); wsd_vt_release_ack(); }
				else if (fd == SIGUSR2) { wsd_vt_acquire_ack(); if (kms && ws_kms_resume(kms) == 0) { vt_active = 1; last_gen = ~0ULL; ws_server_force_full(srv); last_cx = -1; last_cursor_serial = ~0u; hw_cursor = 0; dirty = 1; } }
				else if (ws_server_shutdown_splash()) { }                /* going down: the pear stays on the screen until the power goes (nothing restores the console under it) */
				else running = 0;                                         /* SIGTERM / SIGINT: leave the loop, restore the console */
				continue;
			}
			if (kms && fd == ws_kms_fd(kms)) { ws_kms_handle_events(kms); continue; }
			if (input) {
				int idx = -1;
				for (int j = 0; j < ws_evdev_count(input); j++) if (ws_evdev_fd(input, j) == fd) idx = j;
				if (idx >= 0) {
					if (!vt_active) { if (ws_evdev_drain(input, idx) < 0) { EV_SET(&ev, fd, EVFILT_READ, EV_DELETE, 0, 0, NULL); kevent(kq, &ev, 1, NULL, 0, NULL); ws_evdev_forget(input, idx); } continue; }
					if (ws_evdev_dispatch(input, idx, srv, w, h) < 0) { EV_SET(&ev, fd, EVFILT_READ, EV_DELETE, 0, 0, NULL); kevent(kq, &ev, 1, NULL, 0, NULL); ws_evdev_forget(input, idx); }
					dirty = 1;
					continue;
				}
			}
#endif
			if (cals >= 0 && out[i].filter == EVFILT_READ && fd == cals) { int cfd = wsd_ca_accept(cals); if (cfd >= 0) { EV_SET(&ev, cfd, EVFILT_READ, EV_ADD, 0, 0, NULL); kevent(kq, &ev, 1, NULL, 0, NULL); } continue; }
			if (cals >= 0 && wsd_ca_client(fd)) { if (wsd_ca_read(fd, srv, w, h) < 0) { EV_SET(&ev, fd, EVFILT_READ, EV_DELETE, 0, 0, NULL); kevent(kq, &ev, 1, NULL, 0, NULL); } dirty = 1; continue; }
			if (fd == ls) {
				int cfd = accept(ls, NULL, NULL);
				if (cfd < 0) continue;
				{ uid_t pu; gid_t pg; if (getpeereid(cfd, &pu, &pg) < 0 || (pu != geteuid() && pu != 0 && !uid_has_session(pu))) { close(cfd); continue; } }      /* defence in depth next to the socket's mode: the server's user, root, or an account that has a session may connect */
				conn *slot = conn_by_fd(-1);
				if (!slot) { close(cfd); continue; }
				memset(slot, 0, sizeof *slot); { uid_t pu2; gid_t pg2; slot->uid = getpeereid(cfd, &pu2, &pg2) == 0 ? pu2 : 0; } slot->fd = cfd; slot->efd = -1; slot->id = next_conn++; slot->pid = 0;
				EV_SET(&ev, cfd, EVFILT_READ, EV_ADD, 0, 0, NULL);
				if (kevent(kq, &ev, 1, NULL, 0, NULL) < 0) { close(cfd); slot->fd = -1; }
				continue;
			}
			conn *c = conn_by_fd(fd);
			if (!c) continue;
			int fds[WS_IPC_MAX_FDS], nfds = 0;
			ssize_t len = ws_ipc_recv(fd, rbuf, sizeof rbuf, fds, &nfds);
			{ int rq_errno = errno, bad; if (len <= 0) bad = 1; else { errno = 0; bad = dispatch(c, rbuf, (size_t)len, fds, nfds) < 0 ? 2 : 0; rq_errno = errno; }
			  if (bad) {	/* a connection that goes is logged with the reason: after about 25 scenarios of an e2e run every client's connection went within 75 ms with no word in the log (the screen turned grey) */
				  uint32_t w0 = 0, w1 = 0, w2 = 0, id = 0; if (bad == 2 && len >= 24) { memcpy(&w0, rbuf, 4); memcpy(&w1, (char *)rbuf + 4, 4); memcpy(&w2, (char *)rbuf + 8, 4); memcpy(&id, (char *)rbuf + 20, 4); }
				  fprintf(stderr, "WindowServer: connection %u (pid %d, client pid %d) dropped: %s (len %zd, errno %d, first words %08x %08x %08x, request id %u, %zu windows of it)\n", (unsigned)c->id, (int)c->pid, (int)c->cpid, bad == 1 ? "receive failed or closed" : "request refused", len, rq_errno, w0, w1, w2, (unsigned)id, (size_t)ws_count_owned(srv, c->id));
				  drop_conn(srv, c, cals); dirty = 1; } }
			served++;
		}
		/* A client's requests come one after the other (each waits for its reply: the three that a client of the Mac sends for every event of an event tap, a layer commit and its completion, ...) and
		 * this loop composes a frame between two passes (100 to 500 ms on the GPU test VM), so each request used to wait a whole frame behind the one before it: the Dock handled one tap event
		 * a second and a click came a minute late behind the pointer motion (docs/development/FINDER-E2E.md, Run 9).  The window server of the Mac answers on threads of its own while it composes; here
		 * the requests that follow the last one are taken first (a short look at the sockets, 3 ms, up to 24 passes or 60 ms) and the frame is composed when they stop coming. */
		if (served && bursts < 24) {
			struct timespec nb, bz = { 0, 3 * 1000 * 1000 }; clock_gettime(CLOCK_MONOTONIC, &nb);
			if ((nb.tv_sec - burst_t0.tv_sec) * 1000 + (nb.tv_nsec - burst_t0.tv_nsec) / 1000000 < 60) {
				int nn = kevent(kq, NULL, 0, out, 16, &bz);
				if (nn > 0) { n = nn; served = 0; bursts++; goto serve_ready; }
			}
		}
		{ int pcx, pcy; ws_cursor_pos(srv, &pcx, &pcy); sls_scoreboard_set_cursor(pcx, pcy); sls_scoreboard_set_input(ws_server_buttons(srv), ws_server_modifier_flags(srv)); }   /* the cursor, the buttons and the modifiers in the event scoreboard that SkyLight clients read */
		sls_remote_views_check(srv);                                               /* a remote view that was covered or uncovered: its program is told */
		sls_menubar_refresh(w, h);                                                 /* the bar of the active application (it may have changed with the key window) */
		if (vnc_ls >= 0 && wsd_vnc_backlog()) wsd_vnc_flush();                      /* a slow viewer: keep draining its queue between other work */
		if (vnc_ls >= 0) {                                                         /* update the viewer when it asked and something moved or changed */
			int cx, cy; ws_cursor_pos(srv, &cx, &cy);
			uint64_t key = ws_server_generation(srv) * 1000003ULL + (uint64_t)cx * 4099 + (uint64_t)cy * 31 + ws_cursor_serial(srv);
			if (wsd_vnc_wants(key)) {
				struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
				render_frame(screen, 1); clock_gettime(CLOCK_MONOTONIC, &t1);
				ws_fps_frame((t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6);
				if (fps_overlay) ws_draw_fps(screen);
				wsd_vnc_update(screen, key);
				vnc_updates++; vnc_render_ms += (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6;
			}
			if (wsd_vnc_backlog()) vnc_backlog_loops++;
			if (vnc_updates || vnc_backlog_loops) { struct timespec tn; clock_gettime(CLOCK_MONOTONIC, &tn); double nowt = tn.tv_sec + tn.tv_nsec / 1e9;
				if (nowt - vnc_report >= 5.0) { if (vnc_report > 0 && vnc_updates) fprintf(stderr, "WindowServer: vnc %d updates in 5 s, compose %.1f ms each, viewer behind %d loops\n", vnc_updates, vnc_render_ms / vnc_updates, vnc_backlog_loops); vnc_report = nowt; vnc_updates = 0; vnc_render_ms = 0; vnc_backlog_loops = 0; } }
		}
#ifdef WS_KMS
		if (kms && vt_active) {
			{ static struct timespec lp; struct timespec nw; clock_gettime(CLOCK_MONOTONIC, &nw); int w2, h2;
			  if (restart_due && wsd_now_ms() >= restart_due) { restart_due = 0; restart_layout_clients(); }
			  if ((nw.tv_sec - lp.tv_sec) * 1000 + (nw.tv_nsec - lp.tv_nsec) / 1000000 >= 1000) { lp = nw; if (ws_kms_poll_mode(kms, &w2, &h2)) { w = w2; h = h2; display_changed(kms, &hw_cursor, &last_gen); if (vnc_ls >= 0 && vin.sw > 0 && vin.sh > 0) { vin.x = vin.x * w / vin.sw; vin.y = vin.y * h / vin.sh; vin.sw = w; vin.sh = h; } } } }
			int hx = 0, hy = 0, cx, cy;
			const ws_surface *cimg = ws_cursor_image(srv, &hx, &hy);
			ws_cursor_pos(srv, &cx, &cy);
			if (!hw_cursor && cimg && ws_kms_cursor_supported(kms) && ws_kms_cursor_set(kms, ws_cursor_visible(srv) ? cimg : NULL, hx, hy) == 0) { hw_cursor = 1; last_cursor_serial = ws_cursor_serial(srv); }
			if (hw_cursor) {
				if (ws_cursor_serial(srv) != last_cursor_serial) { if (ws_kms_cursor_set(kms, ws_cursor_visible(srv) ? cimg : NULL, hx, hy)) hw_cursor = 0; last_cursor_serial = ws_cursor_serial(srv); last_cx = -1; }     /* a new image or visibility: place it again */
				if (hw_cursor && (cx != last_cx || cy != last_cy)) ws_kms_cursor_move(kms, cx - hx, cy - hy);    /* no recomposition */
			}
			uint64_t gen = ws_server_generation(srv);
			int need = gen != last_gen || (!hw_cursor && (cx != last_cx || cy != last_cy || ws_cursor_serial(srv) != last_cursor_serial));
			if (need && ws_kms_present_ready(kms)) {
				struct timespec k0, k1; clock_gettime(CLOCK_MONOTONIC, &k0);
				render_frame(ws_kms_back(kms), !hw_cursor && ws_cursor_visible(srv));
				ws_rect pr; int part = ws_server_present_rect(srv, &pr);            /* the software compositor says what it changed: nothing to draw over or to copy when that is nothing */
				int nothing = part && pr.w <= 0;
				if (fps_overlay && !nothing) { int fx, fy, fw, fh; ws_draw_fps(ws_kms_back(kms)); ws_fps_rect(ws_kms_back(kms)->w, &fx, &fy, &fw, &fh); ws_server_overdraw(srv, (ws_rect){ fx, fy, fw, fh }); part = ws_server_present_rect(srv, &pr); }
				int pres = nothing ? 0 : part ? ws_kms_present_rect(kms, pr.x, pr.y, pr.w, pr.h) : ws_kms_present(kms);
				clock_gettime(CLOCK_MONOTONIC, &k1); ws_fps_frame((k1.tv_sec - k0.tv_sec) * 1e3 + (k1.tv_nsec - k0.tv_nsec) / 1e6);       /* the whole frame: composition and the copy to the display */
				if (pres == 0) { last_gen = gen; last_cx = cx; last_cy = cy; last_cursor_serial = ws_cursor_serial(srv); }
			} else if (hw_cursor) { last_cx = cx; last_cy = cy; }
		}
#endif
	}
#ifdef WS_KMS
	ws_evdev_close(input);
	ws_kms_close(kms);
	wsd_vt_restore();
#endif
#ifdef WS_GL
	glc_destroy(glc);
#endif
	unlink(path);
	ws_server_free(srv);
	ws_surface_free(screen);
	return 0;
}

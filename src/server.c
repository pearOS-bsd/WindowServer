#include "ws.h"
#include <time.h>
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>
#include <string.h>
#include <math.h>

typedef struct {
	ws_wid id;
	ws_rect frame;
	int level;
	float alpha;
	int filter;                     /* SetWindowCIFilter: 2 = CIColorInvert (rendered), others kept only */
	float xf[6]; int has_xf;        /* SetWindowTransform: a b c d tx ty about the window centre (software compositor) */
	float *mesh; int mcols, mrows;      /* SetWindowWarp: a mesh of mcols x mrows points, 4 floats each: srcX srcY (pixels in the window) dstX dstY (screen); both y axes point up, the origin is the bottom left corner (decompiled Dock, genie) */
	ws_rect *cap_excl; int ncap_excl;   /* SetWindowCaptureExcludeShape: window-relative rectangles left out of screen captures */
	ws_rect *gclip; int ngclip;   /* SetWindowListGlobalClipShape: screen rectangles the window is cut to */
	uint32_t fade_prop;     /* SetWindowListFadeProperties: the property word of the window's fade (kept, not interpreted) */
	float brightness;       /* SetWindowListBrightness: the colour is multiplied by it (1 = unchanged); software compositor */
	int trusted_obscuring;  /* SetTrustedForObscuring: does not count as covering a remote view */
	float sys_alpha;        /* SetWindowListSystemAlpha: multiplies the alpha (fades done by the system); 1 by default */
	int syslevel;           /* SetWindowListSystemLevel class, kept */
	int on_screen;
	uint64_t order;         /* higher = in front within its level */
	ws_surface *backing;
	char shm[32];
	int shadow_on, shadow_cr;
	float shadow_over[2][WS_SHADOW_OVER]; int has_over, sls_shadow;   /* SetWindowShadowProperties: [key, not key][sigma, density, vertical offset, rim density, inner rim density]; < 0 = the default of ws_shadow_defaults */
	int shadow_cr_built;    /* the corner radius 'shadow' was built for */
	int shadow_for_active;  /* which variant 'shadow' was built for */
	ws_surface *shadow;     /* cached; rebuilt when size or active state changes */
	int shadow_pad, shadow_w, shadow_h;
	ws_event ev[64];
	unsigned ev_head, ev_tail;
	uint32_t owner;
	uint32_t space;         /* 0: the desktop; else the full-screen space this window lives in (the window id of the full-screen window) */
	int sublevel, event_mask;
	uint64_t tags;
	ws_wid parent;          /* SetWindowParent: 0 = none */
	int appearance;         /* bit 0: key appearance, bit 1: main appearance forced on by the client (SetWindowHasKeyAppearance / Main) */
	ws_wid mvparent;        /* movement group: the window this one moves with (0 = none) */
	ws_wid ogparent;        /* ordering group: the window this one is grouped with (0 = none) */
	ws_wid afollow;         /* the window whose alpha this one multiplies into its own (0 = none): the render window that shows a client window's content (see ws_window_set_alpha_parent) */
	int ogrel;              /* ordering group: 1 above / -1 below the group parent */
	int corner_radius;
	float resolution;
	uint64_t flushes;       /* counts the frames the client flushed (a window that shows another one's pixels, the menu bar, copies them again when it changes) */
	ws_surface *content;        /* borrowed */
	ws_surface *front;          /* committed copy of the content: what is shown */
	uint32_t content_id;
	int committed;
	ws_rect dmg; int has_dmg, full_dmg;
	uint32_t shadow_gen;
	int blur_radius, blur_flag; float blur_amount;   /* SetWindowBackgroundBlurRadius */
	ws_glass glass[WS_GLASS_MAX]; int nglass;   /* the glass shapes of the window */
	ws_surface *under; int has_under;          /* the content of its render context that lies below its glass in the layer tree (drawn before the glass: the glass reads it as its backdrop) */
	ws_rect *shape;       /* window-relative rectangles, NULL = the whole frame */
	int nshape;
	ws_surface *scrim_px;   /* the desktop picture with the menu bar scrim applied to its top rows (what the GL compositor gets) */
	ws_rect *evshape; int nev;   /* SetWindowEventShape: where the window takes events, when different from where it is drawn */
} window;
#define EFFA(w) ((w)->alpha * (w)->sys_alpha)
/* the alpha a window is drawn with: its own, times that of the window it shows the content of (afollow).  AppKit hides a window of its own by setting the alpha of ITS window to 0 (a drag image that is
 * not shown yet or has been dropped, a window that has faded out and is not ordered out yet, a window made but not shown): its pixels are in the render window that lies above it, which has an alpha of its
 * own that nobody sets, so those windows stayed on the screen, flat and without the shadow and the glass of the client window (stray traffic lights over the Dock, a second Finder window in front of the
 * first).  The Mac's window server draws the window and its context as one thing. */
#define EFFV(s, w) (EFFA(w) * ((w)->afollow ? eff_follow((s), (w)) : 1.0f))
#define OWN_CR(w) ((w)->corner_radius ? (w)->corner_radius : ((w)->shadow_on ? (w)->shadow_cr : 0))   /* the corner radius of the window shape: the corner mask of the window (SetWindowCornerMask), else the one of its shadow settings */
typedef struct { ws_wid id; ws_rect f; uint64_t h; } dsnap;   /* what a window looked like in the last frame composed on the tracked surface: footprint (frame + shadow + effect margin) and a hash of everything that changes its pixels */

struct ws_server {
	ws_wid sls_act;         /* the ordinary window of AppKit that has the shadow of the key window while none has the key appearance (see WIN_ACTIVE) */
	uint8_t gamma[3][256]; int gamma_on;   /* SetDisplayTransferByFormula / ByTable: a lookup table per channel (R, G, B) applied to the composed screen */
	struct { double t0, secs, sb, eb; float r, g, b; int on; } fade;   /* DisplayFade: the screen is blended toward a colour (blend from sb to eb over secs seconds, then held) */
	int w, h;
	window *win;
	size_t n, cap;
	ws_wid next_id;
	uint64_t clock;
	ws_compositor *comp;
	int cx, cy, buttons, cursor_visible;
	uint32_t active_space; int space_seen; long space_since; int reveal_top, reveal_bottom;       /* the space on the screen (0: the desktop); in a full-screen space the menu bar and the Dock come back while the pointer rests at the top / bottom edge */
	ws_wid wdrag; int wdx, wdy; void (*moved_cb)(ws_wid), (*drag_end_cb)(ws_wid);		/* a window the window server drags with the pointer (SLSPackagesDragWindowRelativeToMouse): its id, where in it the pointer holds it, who is told when it moved */
	ws_wid shield, shield_prev;      /* the login window's shield (shield_update) and the window that had the keyboard before it */
	ws_wid grab, key_win, key_lent, key_prev; uint32_t active_owner; uint32_t key_pending[8]; int nkey_pending;	/* key_pending: the connections of an application that was activated with no window on the screen yet: its next window ordered in takes the keyboard */       /* the application that had key focus last: its menu bar is the one on the screen */
	ws_event_sink sink; void *sink_ctx;
	uint64_t gen;
	ws_surface *cursor_img; int cursor_hx, cursor_hy; uint32_t cursor_serial; int cursor_shape; ws_wid cursor_win;       /* cursor_win: the window under the pointer when a non-arrow shape was set */
	struct track { int used; uint64_t id; ws_wid wid; ws_rect *r; int n; int inside; int disabled; int ox, oy; } trk[64];
	float cursor_scale; ws_surface *cursor_scaled; const ws_surface *cursor_scaled_src; float cursor_scaled_for;       /* SetCursorScale: the pointer is drawn this much larger */
	int decoupled; uint32_t decoupled_by; int rx, ry;           /* AssociateMouseAndMouseCursorPosition(false): the pointer is held still while the mouse keeps sending motion (deltas) */
	ws_rect lock; int locked;                                   /* SetCursorRegionLock: the pointer stays inside this rectangle (the bounds of the locked region) */
	struct kf { uint32_t cid; int ids[8]; int n; } kf[32]; int nkf; int kf_next;      /* key focus list, [0] is the holder */
	struct { uint32_t cid; int count; } hide[64]; int nhide; int obscured;
	/* damage tracking of the software compositor: the surface holds the last frame, so only what changed since is composed again */
	ws_surface *dm_screen; int dm_valid; dsnap *dm_snap; size_t dm_n, dm_cap; uint64_t dm_gsig;
	ws_rect od; int has_od;                  /* pixels drawn onto the surface after the composition (the pointer, the frame-rate overlay): composed again by the next frame */
	ws_rect present; int present_full;       /* what the last frame changed on the surface, the pointer included: all a backend has to copy */
};

ws_server *ws_server_new(int w, int h)
{
	ws_server *s = calloc(1, sizeof *s);
	if (!s) return NULL;
	s->w = w; s->h = h; s->next_id = 1; s->comp = &ws_compositor_sw; s->cursor_visible = 1; s->cx = w / 2; s->cy = h / 2;
	return s;
}

void ws_server_free(ws_server *s)
{
	if (!s) return;
	ws_surface_free(s->cursor_img);
	for (size_t i = 0; i < s->n; i++) { ws_surface_free(s->win[i].backing); ws_surface_free(s->win[i].shadow); if (s->win[i].shm[0]) ws_shm_unlink(s->win[i].shm); }
	free(s->win); free(s->dm_snap); free(s);
}

void ws_server_set_compositor(ws_server *s, ws_compositor *c) { if (s && c) s->comp = c; }

static void bump(ws_server *s) { s->gen++; }

/* the screen changed size (display hotplug): the cursor stays on it, everything is composed again */
void ws_server_resize(ws_server *s, int w, int h)
{
	s->w = w; s->h = h;
	if (s->cx >= w) s->cx = w - 1;
	if (s->cy >= h) s->cy = h - 1;
	s->locked = 0;
	ws_server_force_full(s); bump(s);
}
static int space_shown(ws_server *s, const window *w);
static void shield_update(ws_server *s);
extern int (*ws_owner_visible_hook)(uint32_t owner);
void ws_server_invalidate(ws_server *s) { bump(s); }
static void refresh_menubars(ws_server *s);
static void kf_remove_at_fwd(ws_server *s, int i);
static int g_splash, g_splash_visible = 1, g_shutdown_splash; static double splash_t0, splash_last, splash_cost;
static double mono_now(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec + ts.tv_nsec * 1e-9; }
/* Shake to find the cursor, as on the Mac: shaking the mouse back and forth makes the pointer big (up to 4 x), and it shrinks again when the hand is still. A reversal of the pointer's direction after at least 30 px of travel counts as a swing; three swings within 0.8 s start it, every further one makes the pointer bigger. */
static double sh_t, sh_flip[12], sh_scale_t; static int sh_dir, sh_nflip; static float sh_travel, sh_scale = 1.0f;
static void shake_feed(int dx)
{
	double now = mono_now(); if (now - sh_t > 0.25) { sh_travel = 0; sh_dir = 0; } sh_t = now;
	int d = dx > 0 ? 1 : dx < 0 ? -1 : 0; if (!d) return;
	if (sh_dir && d != sh_dir) { if (sh_travel >= 30) { if (sh_nflip == 12) { memmove(sh_flip, sh_flip + 1, 11 * sizeof sh_flip[0]); sh_nflip--; } sh_flip[sh_nflip++] = now; if (getenv("WSD_SHAKE_DEBUG")) fprintf(stderr, "WindowServer: shake flip %d\n", sh_nflip); } sh_travel = 0; }
	sh_dir = d; sh_travel += (float)abs(dx);
}
int ws_server_cursor_animating(void) { return sh_scale > 1.0f || sh_nflip > 0; }       /* the main loop wakes up every frame while the pointer is big or being shaken */
static float shake_factor(void)       /* the factor now (also moves it towards its target): 1 when nobody shakes */
{
	double now = mono_now(); int n = 0; for (int i = 0; i < sh_nflip; i++) if (now - sh_flip[i] < 0.8) n++;
	float target = n >= 3 ? 1.0f + 0.6f * (float)(n - 2) : 1.0f; if (target > 4.0f) target = 4.0f;
	double dt = sh_scale_t ? now - sh_scale_t : 0.016; if (dt > 0.1) dt = 0.1; sh_scale_t = now;
	if (target > sh_scale) { sh_scale += 9.0f * (float)dt; if (sh_scale > target) sh_scale = target; } else { sh_scale -= 2.2f * (float)dt; if (sh_scale < target) sh_scale = target; }
	if (getenv("WSD_SHAKE_DEBUG")) { static int c; if (c++ % 10 == 0) fprintf(stderr, "WindowServer: shake n=%d target=%.2f scale=%.2f\n", n, target, sh_scale); }
	if (sh_scale <= 1.0f) { sh_scale = 1.0f; sh_scale_t = 0; }
	return sh_scale;
}
uint64_t ws_server_generation(const ws_server *s)
{
	if (sh_scale > 1.0f || sh_nflip) { float before = sh_scale; shake_factor(); if (sh_scale != before) { ((ws_server *)s)->cursor_serial++; ((ws_server *)s)->gen++; } if (sh_nflip && mono_now() - sh_flip[sh_nflip - 1] > 1.0 && sh_scale <= 1.0f) sh_nflip = 0; }
	if (g_splash && g_splash_visible && !g_shutdown_splash) {       /* the boot screen's progress bar moves: the scene changes ten times a second while it is shown */
		double t = mono_now(); if (t - splash_last > (splash_cost * 20 > 0.1 ? splash_cost * 20 : 0.1)) {       /* never more often than twenty times the cost of a frame: on a slow machine the bar must not starve the clients (the Dock could not connect under emulation) */
		 splash_last = t; ((ws_server *)s)->gen++; }
	}
	return s->gen;
}

static window *get(ws_server *s, ws_wid id)
{
	for (size_t i = 0; i < s->n; i++) if (s->win[i].id == id) return &s->win[i];
	return NULL;
}
static float eff_follow(ws_server *s, const window *w) { const window *p = get(s, w->afollow); return p ? EFFA(p) : 1.0f; }
/* the corner radius that the pixels of a window are cut to: its own (OWN_CR); the render window that shows the content of a client window (it lies just above the client's window in its ordering group, with
 * the same frame) takes the radius of that window: AppKit sets the radius of the window it made, the pixels are in the render window */
/* A window that sets no corner radius but whose pixels are a rounded rectangle (a clear window with a rounded content view: Calculator): the radius, read from the pixels; 0 when the four corners are not
 * transparent or the middle of an edge is not opaque.  On the Mac the window's shadow and rim follow the window's alpha, so they are round there too. */
static int alpha_cr(const ws_surface *sf)
{
	if (!sf || !sf->px || sf->w < 64 || sf->h < 64) return 0;
#define AL(x, y) sf->px[(size_t)(y) * sf->stride + (size_t)(x) * 4 + 3]
	int W = sf->w, H = sf->h;
	if (AL(0, 0) >= 8 || AL(W - 1, 0) >= 8 || AL(0, H - 1) >= 8 || AL(W - 1, H - 1) >= 8) return 0;
	if (AL(W / 2, 0) < 200 || AL(W / 2, H - 1) < 200 || AL(0, H / 2) < 200 || AL(W - 1, H / 2) < 200) return 0;
	int d = 0; while (d < 20 && AL(d, d) < 128) d++;
	return d < 20 ? (int)(d / 0.2929 + 0.5) : 0;		/* the circle of radius r crosses the diagonal at r (1 - 1 / sqrt 2) */
#undef AL
}
#define WIN_PIXELS(w) (((w)->content && (w)->committed) ? ((w)->front ? (w)->front : (w)->content) : (w)->backing)
static int content_cr(ws_server *s, const window *w)
{
	if (!w->sls_shadow || w->shadow_on != 1) return 0;
	for (size_t i = 0; i < s->n; i++) { const window *c = &s->win[i]; if (c->ogparent == w->id && c->frame.w == w->frame.w && c->frame.h == w->frame.h) { int r = alpha_cr(WIN_PIXELS(c)); if (r) return r; } }
	return alpha_cr(WIN_PIXELS(w));
}
static int win_cr(ws_server *s, const window *w)
{
	int r = OWN_CR(w);
	if (!r) r = content_cr(s, w);
	if (r || !w->ogparent) return r;
	const window *p = get(s, w->ogparent);
	if (p && p->frame.x == w->frame.x && p->frame.y == w->frame.y && p->frame.w == w->frame.w && p->frame.h == w->frame.h) return OWN_CR(p) ? OWN_CR(p) : content_cr(s, p);
	return 0;
}
#define EFF_CR(w) win_cr(s, (w))
/* the window gets the shadow of a key window: a window of AppKit (it set its shadow properties) when it has the key or main appearance (SetWindowHasKeyAppearance / Main), or, while no window of AppKit has
 * either (a window that a program opens by itself is not told it is key: the Finder's test aid), when it is the topmost ordinary window (level 0) of AppKit with a shadow (s->sls_act: menus and panels do not
 * take the shadow of the key window from it); a window of the older client protocol when it is the topmost with a shadow, or has the appearance forced */
#define WIN_ACTIVE(w, act) ((w)->sls_shadow ? ((w)->appearance != 0 || (w)->id == s->sls_act) : ((w)->id == (act) || (w)->appearance))

static ws_wid add_window(ws_server *s, ws_rect f, ws_surface *b, const char *shm);

ws_wid ws_create_window_fd(ws_server *s, ws_rect f, uint32_t owner, int *fd_out)
{
	ws_surface *b = ws_surface_shm_anon(f.w, f.h, fd_out);
	if (!b) return 0;
	ws_wid id = add_window(s, f, b, "");
	if (!id) { ws_surface_free(b); close(*fd_out); return 0; }
	s->win[s->n - 1].owner = owner;
	return id;
}

ws_wid ws_create_window(ws_server *s, ws_rect f)
{
	ws_surface *b = ws_surface_new(f.w, f.h);
	if (!b) { fprintf(stderr, "WindowServer: ws_create_window %dx%d: no memory for the backing (%zu windows)\n", f.w, f.h, s->n); return 0; }
	ws_wid id = add_window(s, f, b, "");
	if (!id) fprintf(stderr, "WindowServer: ws_create_window: the window table did not grow (%zu windows)\n", s->n);
	return id;
}

ws_wid ws_create_window_shm(ws_server *s, ws_rect f, char name[32])
{
	snprintf(name, 32, "/WindowServer.%d.%u", (int)getpid(), (unsigned)s->next_id);
	ws_surface *b = ws_surface_shm(name, f.w, f.h, 1);
	if (!b) return 0;
	ws_wid id = add_window(s, f, b, name);
	return id;
}

static ws_wid add_window(ws_server *s, ws_rect f, ws_surface *b, const char *shm)
{
	if (s->n == s->cap) {
		size_t nc = s->cap ? s->cap * 2 : 16;
		window *nw = realloc(s->win, nc * sizeof *nw);
		if (!nw) { ws_surface_free(b); return 0; }
		s->win = nw; s->cap = nc;
	}
	window *w = &s->win[s->n++];
	*w = (window){ .id = s->next_id++, .frame = f, .alpha = 1.0f, .brightness = 1.0f, .sys_alpha = 1.0f, .backing = b, .full_dmg = 1 };
	strncpy(w->shm, shm, sizeof w->shm - 1);
	bump(s);
	return w->id;
}

void sls_render_window_released(ws_wid wid);
__attribute__((weak)) void sls_render_window_released(ws_wid wid) { (void)wid; }	/* SkyLight/server/sls_carender.c defines the real one: the render windows that show a released window go with it; the unit tests link server.c without it */
/* A burst of releases (8 windows within 200 ms) is logged with the window, its owner and the caller: after about 25 scenarios of an e2e run the Control Center panel's opening released every window of the
 * clients at once without a word in the log (docs/development/FINDER-PIXEL-DIFF.md, merger5 / stab).  Cheap: a clock read per release. */
static void trace_release(window *w, void *caller)
{
	static struct timespec t0; static int n;
	struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
	long ms = (t.tv_sec - t0.tv_sec) * 1000 + (t.tv_nsec - t0.tv_nsec) / 1000000;
	if (ms > 200 || ms < 0) { t0 = t; n = 0; ms = 0; }
	if (++n >= 8 && n < 400) fprintf(stderr, "WindowServer: release burst #%d (%ld ms): window %u owner %u level %d frame %d,%d %dx%d from %p\n", n, ms, (unsigned)w->id, (unsigned)w->owner, w->level, w->frame.x, w->frame.y, w->frame.w, w->frame.h, caller);
}
int ws_release_window(ws_server *s, ws_wid id)
{
	window *w = get(s, id);
	if (!w) return -1;
	trace_release(w, __builtin_return_address(0));
	sls_render_window_released(id);		/* may release windows of its own: w is looked up again */
	if (!(w = get(s, id))) return -1;
	if (s->grab == id) s->grab = 0;
	if (s->key_win == id) { window *l = s->key_lent != id ? get(s, s->key_lent) : NULL; s->key_win = l && l->on_screen ? l->id : 0; s->key_lent = 0; }	/* (see order_group: a borrowed keyboard goes back) */
	for (size_t i = 0; i < s->n; i++) { if (s->win[i].parent == id) s->win[i].parent = 0; if (s->win[i].mvparent == id) s->win[i].mvparent = 0; if (s->win[i].ogparent == id) s->win[i].ogparent = 0; if (s->win[i].afollow == id) s->win[i].afollow = 0; }       /* children of a destroyed window lose their parent / groups */
	ws_surface_free(w->backing); ws_surface_free(w->under); ws_surface_free(w->shadow); ws_surface_free(w->front); ws_surface_free(w->scrim_px); free(w->shape); free(w->gclip); free(w->evshape); free(w->cap_excl); free(w->mesh);
	bump(s);
	if (w->shm[0]) ws_shm_unlink(w->shm);
	*w = s->win[--s->n];
	refresh_menubars(s);                                      /* the application whose bar was shown may be gone */
	shield_update(s);
	return 0;
}

ws_surface *ws_window_backing(ws_server *s, ws_wid id) { window *w = get(s, id); return w ? w->backing : NULL; }
ws_surface *ws_window_pixels(ws_server *s, ws_wid id, uint64_t *serial) { window *w = get(s, id); if (!w) return NULL; if (serial) *serial = w->flushes; return (w->content && w->committed) ? (w->front ? w->front : w->content) : w->backing; }
ws_surface *ws_window_under(ws_server *s, ws_wid id, int wd, int ht)
{
	window *w = get(s, id); if (!w || wd <= 0 || ht <= 0) return NULL;
	if (w->under && (w->under->w != wd || w->under->h != ht)) { ws_surface_free(w->under); w->under = NULL; }
	if (!w->under) w->under = ws_surface_new(wd, ht);
	return w->under;
}
void ws_window_set_has_under(ws_server *s, ws_wid id, int on) { window *w = get(s, id); if (w && w->has_under != (on != 0)) { w->has_under = on != 0; bump(s); } else if (w && on) bump(s); }

void ws_set_window_shape(ws_server *s, ws_wid id, const ws_rect *r, int n)
{
	window *w = get(s, id);
	if (!w) return;
	free(w->shape); w->shape = NULL; w->nshape = 0;
	if (n > 0 && (w->shape = malloc((size_t)n * sizeof *w->shape))) {
		for (int i = 0; i < n; i++) w->shape[i] = (ws_rect){ r[i].x - w->frame.x, r[i].y - w->frame.y, r[i].w, r[i].h };
		w->nshape = n;
	}
}

uint32_t ws_window_owner(ws_server *s, ws_wid id) { window *w = get(s, id); return w ? w->owner : 0; }
int ws_window_frame(ws_server *s, ws_wid id, ws_rect *out) { window *w = get(s, id); if (!w) return -1; *out = w->frame; return 0; }

int ws_set_window_sublevel(ws_server *s, ws_wid id, int v) { window *w = get(s, id); if (!w) return -1; w->sublevel = (short)v; bump(s); return 0; }
int ws_window_sublevel(ws_server *s, ws_wid id, int *v) { window *w = get(s, id); if (!w) return -1; *v = w->sublevel; return 0; }
int ws_window_shape_bounds(ws_server *s, ws_wid id, ws_rect *out)       /* window-relative bounds of the shape */
{
	window *w = get(s, id);
	if (!w) return -1;
	if (!w->nshape) { *out = (ws_rect){ 0, 0, w->frame.w, w->frame.h }; return 0; }
	int x0 = w->shape[0].x, y0 = w->shape[0].y, x1 = x0 + w->shape[0].w, y1 = y0 + w->shape[0].h;
	for (int i = 1; i < w->nshape; i++) {
		if (w->shape[i].x < x0) x0 = w->shape[i].x;
		if (w->shape[i].y < y0) y0 = w->shape[i].y;
		if (w->shape[i].x + w->shape[i].w > x1) x1 = w->shape[i].x + w->shape[i].w;
		if (w->shape[i].y + w->shape[i].h > y1) y1 = w->shape[i].y + w->shape[i].h;
	}
	*out = (ws_rect){ x0, y0, x1 - x0, y1 - y0 };
	return 0;
}
int ws_window_exists(ws_server *s, ws_wid id) { return get(s, id) != NULL; }
int ws_window_on_screen(ws_server *s, ws_wid id) { window *w = get(s, id); return w && w->on_screen; }
/* the windows the server holds, those on the screen and the bytes of their backings (WSD_STATS) */
void ws_server_stats(ws_server *s, int *total, int *onscreen, double *backing_mb)
{
	double b = 0; int on = 0;
	for (size_t i = 0; i < s->n; i++) { if (s->win[i].on_screen) on++; if (s->win[i].backing) b += (double)s->win[i].backing->stride * s->win[i].backing->h; }
	*total = (int)s->n; *onscreen = on; *backing_mb = b / 1048576.0;
}
int ws_count_onscreen_owned(ws_server *s, uint32_t owner) { int n = 0; for (size_t i = 0; i < s->n; i++) n += s->win[i].owner == owner && s->win[i].on_screen; return n; }

int ws_window_set_content(ws_server *s, ws_wid id, ws_surface *c, uint32_t buffer_id)
{
	window *w = get(s, id);
	if (!w) return -1;
	ws_surface_free(w->front); w->front = NULL;
	w->content = c; w->content_id = c ? buffer_id : 0; w->committed = 0; w->full_dmg = 1;
	bump(s);
	return 0;
}

/* Copies the flushed rectangle of the bound content into the committed image; what is shown is always that image. */
int ws_window_flush_rect(ws_server *s, ws_wid id, const ws_rect *dirty)
{
	window *w = get(s, id);
	if (!w || !w->content) return -1;
	const ws_surface *c = w->content;
	if (c->px) {                                          /* a CPU-visible buffer; a GPU-only one is read by the GL compositor itself */
		int fresh = !w->front || w->front->w != c->w || w->front->h != c->h;
		if (fresh) { ws_surface_free(w->front); w->front = ws_surface_new(c->w, c->h); if (!w->front) return -1; }
		ws_rect r = (fresh || !dirty) ? (ws_rect){ 0, 0, c->w, c->h } : *dirty;
		int x0 = r.x < 0 ? 0 : r.x, y0 = r.y < 0 ? 0 : r.y, x1 = r.x + r.w > c->w ? c->w : r.x + r.w, y1 = r.y + r.h > c->h ? c->h : r.y + r.h;
		for (int y = y0; y < y1; y++)
			memcpy(w->front->px + (size_t)y * w->front->stride + (size_t)x0 * 4, c->px + (size_t)y * c->stride + (size_t)x0 * 4, (size_t)(x1 > x0 ? x1 - x0 : 0) * 4);
		if (fresh) w->full_dmg = 1;
	}
	if (!w->committed) w->full_dmg = 1;
	w->committed = 1; w->flushes++;
	ws_window_damage(s, id, dirty);
	bump(s);
	return 0;
}

int ws_window_commit(ws_server *s, ws_wid id) { return ws_window_flush_rect(s, id, NULL); }

void ws_server_drop_content(ws_server *s, const ws_surface *c)
{
	for (size_t i = 0; i < s->n; i++) if (s->win[i].content == c) {
		ws_surface_free(s->win[i].front); s->win[i].front = NULL;
		s->win[i].content = NULL; s->win[i].content_id = 0; s->win[i].committed = 0; s->win[i].full_dmg = 1;
		bump(s);
	}
}

int ws_window_level(ws_server *s, ws_wid id, int *l) { window *w = get(s, id); if (!w) return -1; *l = w->level; return 0; }
int ws_window_alpha(ws_server *s, ws_wid id, float *a) { window *w = get(s, id); if (!w) return -1; *a = w->alpha; return 0; }
int ws_count_owned(ws_server *s, uint32_t owner) { int n = 0; for (size_t i = 0; i < s->n; i++) n += s->win[i].owner == owner; return n; }

void ws_release_owner(ws_server *s, uint32_t owner)
{
	{ int nown = ws_count_owned(s, owner); if (nown >= 8) fprintf(stderr, "WindowServer: release owner %u: %d windows of %zu\n", (unsigned)owner, nown, s->n); }
	for (int i = 0; i < 64; i++) if (s->trk[i].used && ws_window_owner(s, s->trk[i].wid) == owner) { free(s->trk[i].r); memset(&s->trk[i], 0, sizeof s->trk[i]); }
	for (int i = 0; i < s->nkf;) { if (s->kf[i].cid == owner) kf_remove_at_fwd(s, i); else i++; }       /* a dying connection loses key focus ... */
	for (int i = 0; i < s->nhide; i++) if (s->hide[i].cid == owner && s->hide[i].count) { s->hide[i].count = 0; s->cursor_serial++; }   /* ... and its cursor hides */
	/* released one by one, the table looked at again from the start each time: releasing a window releases the render windows that show it (sls_render_window_released), and a release moves the last
	 * window of the table into the freed place.  A single pass over the table skipped a window of this owner that was moved into a place the pass had left behind: after a killed Control Center the
	 * window of its Control Center item stayed (test_release_owner), and the status bar went on laying it out next to the items of the next Control Center */
	for (size_t guard = s->n + 64; owner && guard; guard--) {
		ws_wid victim = 0;
		for (size_t i = 0; i < s->n; i++) if (s->win[i].owner == owner) { victim = s->win[i].id; break; }
		if (!victim || ws_release_window(s, victim) < 0) break;
	}
}

/* a window that moved takes its movement group (the windows whose mvparent chain leads to it) along by the same offset */
static void move_group(ws_server *s, ws_wid id, int dx, int dy, int depth)
{
	if (depth > 16 || (!dx && !dy)) return;
	for (size_t i = 0; i < s->n; i++) if (s->win[i].mvparent == id) { s->win[i].frame.x += dx; s->win[i].frame.y += dy; move_group(s, s->win[i].id, dx, dy, depth + 1); }
}

/* resource accounting per owner: number of windows and bytes of backing memory (frame area * 4) */
void ws_owner_usage(ws_server *s, uint32_t owner, int *windows, double *bytes)
{
	int n = 0; double b = 0;
	for (size_t i = 0; i < s->n; i++) if (s->win[i].owner == owner) { n++; b += (double)s->win[i].frame.w * (double)s->win[i].frame.h * 4.0; }
	*windows = n; *bytes = b;
}

/* WSD_WINLOG=1: every change of the place, level and order of a window is written to the log (a debugging aid: what a client really asked for, in the order it came) */
#define WINLOG(...) do { if (getenv("WSD_WINLOG")) { struct timespec ts_; clock_gettime(CLOCK_REALTIME, &ts_); fprintf(stderr, "WindowServer: winlog %02d.%03d ", (int)(ts_.tv_sec % 60), (int)(ts_.tv_nsec / 1000000)); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)
int ws_move_window(ws_server *s, ws_wid id, int x, int y)
{
	window *w = get(s, id);
	if (!w) return -1;
	if (x != (int)w->frame.x || y != (int)w->frame.y) WINLOG("window %u move to %d,%d", (unsigned)id, x, y);
	int dx = x - (int)w->frame.x, dy = y - (int)w->frame.y;
	w->frame.x = x; w->frame.y = y;
	move_group(s, id, dx, dy, 0);
	bump(s);
	return 0;
}

/* Movement groups (SLSAddWindowToWindowMovementGroup and friends): child follows parent. parent 0 detaches; a cycle is refused. */
int ws_window_set_appearance(ws_server *s, ws_wid id, int bit, int on) { window *w = get(s, id); if (!w) return -1; int old = w->appearance; if (on) w->appearance |= bit; else w->appearance &= ~bit; if (old != w->appearance) { ws_surface_free(w->shadow); w->shadow = NULL; bump(s); } return 0; }
int ws_window_set_movement_parent(ws_server *s, ws_wid child, ws_wid parent)
{
	window *w = get(s, child);
	if (!w || child == parent || (parent && !get(s, parent))) return -1;
	for (ws_wid p = parent; p; ) { if (p == child) return -1; window *pw = get(s, p); p = pw ? pw->mvparent : 0; }
	w->mvparent = parent;
	return 0;
}
ws_wid ws_window_movement_parent(ws_server *s, ws_wid id) { window *w = get(s, id); return w ? w->mvparent : 0; }
void ws_window_clear_movement_group(ws_server *s, ws_wid id)      /* the window leaves its group, and a group it leads dissolves */
{
	window *w = get(s, id); if (!w) return;
	w->mvparent = 0;
	for (size_t i = 0; i < s->n; i++) if (s->win[i].mvparent == id) s->win[i].mvparent = 0;
}
/* members of the group the window belongs to (its root and every descendant), at most max; returns the count */
int ws_window_movement_group(ws_server *s, ws_wid id, ws_wid *out, int max)
{
	window *w = get(s, id); if (!w) return 0;
	ws_wid root = id; for (int d = 0; d < 16 && get(s, root) && get(s, root)->mvparent; d++) root = get(s, root)->mvparent;
	int n = 0; ws_wid queue[256]; int qh = 0, qt = 0;
	int has = 0; for (size_t i = 0; i < s->n; i++) if (s->win[i].mvparent == root) has = 1;
	if (!has) return 0;
	queue[qt++] = root;
	while (qh < qt && qt < 256) {
		ws_wid cur = queue[qh++]; if (n < max) out[n] = cur; n++;
		for (size_t i = 0; i < s->n && qt < 256; i++) if (s->win[i].mvparent == cur) queue[qt++] = s->win[i].id;
	}
	return n;
}
/* Ordering groups: a window ordered with another (above / below) */
int ws_window_set_ordering_parent(ws_server *s, ws_wid child, int rel, ws_wid parent)
{
	window *w = get(s, child);
	if (!w || child == parent || (parent && !get(s, parent))) return -1;
	for (ws_wid p = parent; p; ) { if (p == child) return -1; window *pw = get(s, p); p = pw ? pw->ogparent : 0; }
	w->ogparent = parent; w->ogrel = rel;
	return 0;
}
/* the render window of a client window follows the alpha of that window (see EFFV); parent 0 ends it */
int ws_window_set_alpha_parent(ws_server *s, ws_wid child, ws_wid parent)
{
	window *w = get(s, child);
	if (!w || child == parent || (parent && !get(s, parent))) return -1;
	if (w->afollow != parent) { w->afollow = parent; bump(s); }
	return 0;
}
void ws_window_clear_ordering_group(ws_server *s, ws_wid id)
{
	window *w = get(s, id); if (!w) return;
	w->ogparent = 0;
	for (size_t i = 0; i < s->n; i++) if (s->win[i].ogparent == id) s->win[i].ogparent = 0;
}
int ws_window_ordering_group(ws_server *s, ws_wid id, ws_wid *out, int max)
{
	window *w = get(s, id); if (!w) return 0;
	ws_wid root = id; for (int d = 0; d < 16 && get(s, root) && get(s, root)->ogparent; d++) root = get(s, root)->ogparent;
	int has = 0; for (size_t i = 0; i < s->n; i++) if (s->win[i].ogparent == root) has = 1;
	if (!has) return 0;
	int n = 0; ws_wid queue[256]; int qh = 0, qt = 0; queue[qt++] = root;
	while (qh < qt && qt < 256) {
		ws_wid cur = queue[qh++]; if (n < max) out[n] = cur; n++;
		for (size_t i = 0; i < s->n && qt < 256; i++) if (s->win[i].ogparent == cur) queue[qt++] = s->win[i].id;
	}
	return n;
}

static int key_cmp(const window *x, const window *y)
{
	if (x->level != y->level) return x->level < y->level ? -1 : 1;
	if (x->sublevel != y->sublevel) return x->sublevel < y->sublevel ? -1 : 1;
	return 0;
}

static int by_key(const void *a, const void *b)
{
	const window *x = *(window *const *)a, *y = *(window *const *)b;
	int c = key_cmp(x, y);
	if (c) return c;
	if (x->order != y->order) return x->order < y->order ? -1 : 1;
	return x->id < y->id ? -1 : 1;
}

ws_wid sls_render_bound_window(ws_wid rw);
__attribute__((weak)) ws_wid sls_render_bound_window(ws_wid rw) { (void)rw; return 0; }	/* SkyLight/server/sls_carender.c defines the real one; the unit tests link server.c alone (a weak definition: macOS ld refuses an undefined weak reference) */
/* Places w among the on-screen windows and renumbers the order field (1 = rearmost) so that it is strictly increasing.
 * Behaviour verified against the real WindowServer (see test/test_diff.c): without a usable relative window the window goes to the
 * front (WS_ABOVE) or to the back (WS_BELOW) of its own level group; a relative window that is out, unknown, itself or at another level
 * is treated as "no relative window"; the window never adopts the relative window's level. */
static void place(ws_server *s, window *w, int mode, window *rel)
{
	window **v = malloc((s->n + 1) * sizeof *v);
	if (!v) return;
	size_t n = 0;
	for (size_t i = 0; i < s->n; i++) if (s->win[i].on_screen && &s->win[i] != w) v[n++] = &s->win[i];
	qsort(v, n, sizeof *v, by_key);
	size_t at = 0;
	if (rel && rel != w && rel->on_screen && rel->level == w->level) {
		for (size_t i = 0; i < n; i++) if (v[i] == rel) { at = mode == WS_ABOVE ? i + 1 : i; break; }
		/* the render windows of rel hold rel's own pixels (on the Mac they are in rel itself): a window ordered above rel goes above them too, else a sheet is under its parent's content */
		if (mode == WS_ABOVE && sls_render_bound_window(w->id) != rel->id) while (at < n && sls_render_bound_window(v[at]->id) == rel->id) at++;
	} else if (mode == WS_ABOVE) {
		at = 0; for (size_t i = 0; i < n; i++) if (key_cmp(v[i], w) <= 0) at = i + 1;
	} else {
		at = n; for (size_t i = n; i-- > 0;) if (key_cmp(v[i], w) >= 0) at = i;
	}
	bump(s);
	uint64_t k = 1;
	for (size_t i = 0; i < at; i++) v[i]->order = k++;
	w->order = k++; w->on_screen = 1;
	for (size_t i = at; i < n; i++) v[i]->order = k++;
	s->clock = k;
	free(v);
}

/* the program that owns a window for the purpose of the keyboard: a render window (owner 0) shows a window of a client program, and that program is its owner */
static uint32_t key_owner(ws_server *s, ws_wid id)
{
	window *w = get(s, id);
	if (!w) return 0;
	if (w->owner == 0) { ws_wid b = sls_render_bound_window(id); window *bw = b ? get(s, b) : NULL; if (bw) return bw->owner; }
	return w->owner;
}
static void set_key_window(ws_server *s, ws_wid id);
/* a window that takes the keyboard when it appears: an ordinary application window (not the menu bar, the Dock, an icon or a tooltip) */
static int takes_key(const window *w) { return w->level == 0 && w->frame.w >= 100 && w->frame.h >= 60 && EFFA(w) > 0; }
static int pending_key_owner(const ws_server *s, uint32_t o) { for (int k = 0; k < s->nkey_pending; k++) if (s->key_pending[k] == o) return 1; return 0; }
static int order_group(ws_server *s, ws_wid id, int mode, ws_wid rel, int depth)
{
	window *w = get(s, id);
	if (!w) return -1;
	if (mode == WS_OUT) {
		w->on_screen = 0; bump(s);
		if (depth == 0 && s->key_win == id) {                              /* the key window went away: the frontmost ordinary window takes the keyboard (as on a Mac), else nobody */
			window *best = NULL, *l = s->key_lent != id ? get(s, s->key_lent) : NULL;
			/* a window that took the keyboard by appearing gives it back to the window that had it, whatever its level: Quick Look's panel (level 3) lost it for good when a window of the
			 * view service came and went, and every key after it was dropped */
			if (l && l->on_screen && space_shown(s, l)) best = l;
			else {
				/* the keyboard goes back to the window of the same program that had it before (a panel that closes: Quick Look's gave it to nobody and every key after it was dropped until a click, because the
				 * Finder's desktop window is below level 0), else to the frontmost ordinary window */
				window *pv = s->key_prev != id ? get(s, s->key_prev) : NULL;
				if (pv && pv->on_screen && space_shown(s, pv) && key_owner(s, pv->id) != 0 && key_owner(s, pv->id) == key_owner(s, id)) best = pv;
				else for (size_t i = 0; i < s->n; i++) { window *c = &s->win[i]; if (c->on_screen && space_shown(s, c) && c->id != id && takes_key(c) && (!best || c->order > best->order)) best = c; }
			}
			set_key_window(s, best ? best->id : 0);
		}
	} else {
		int was_on = w->on_screen;
		place(s, w, mode == WS_BELOW ? WS_BELOW : WS_ABOVE, rel ? get(s, rel) : NULL);
		if (depth == 0 && !was_on && mode != WS_BELOW && w->owner && pending_key_owner(s, w->owner) && w->level >= 0 && w->level < 24) { s->nkey_pending = 0; set_key_window(s, id); }	/* the activated application's first window ordered in (Spotlight's panel, level 8; no size test: a window of AppKit is 1 x 1 until its root layer gives the size) */
		else if (depth == 0 && !was_on && mode != WS_BELOW && takes_key(w) && !(w->owner != 0 && s->key_win != id && get(s, s->key_win) && get(s, s->key_win)->on_screen && key_owner(s, s->key_win) == w->owner)) { ws_wid from = s->key_win; set_key_window(s, id); s->key_lent = from; }      /* (a second window of a program that has the keyboard does not take it: AppKit asks for the key window itself; SwiftUI's text field opens a helper window) */      /* a window that appears becomes the key window, the one the keys go to */
		/* a floating panel (level 3: Quick Look's, an inspector) of the program that has the keyboard, or lent it to a helper window that came with the panel, becomes the key window when it appears: on the Mac its
		 * makeKeyAndOrderFront: is the key change, and Esc, the arrows and Space reach the panel.  Here AppKit sends no key request for it (QUICKLOOK.md: every key after the picture was dropped). */
		else if (depth == 0 && !was_on && mode != WS_BELOW && w->level == 3 && w->owner != 0 && (key_owner(s, s->key_win) == w->owner || (s->key_lent && key_owner(s, s->key_lent) == w->owner))) { set_key_window(s, id); }
	}
	if (depth < 8)                                                      /* the windows grouped with this one for ordering follow it: out with it, else above / below it */
		for (size_t i = 0; i < s->n; i++) {
			window *c = &s->win[i];
			if (c->ogparent != id) continue;
			ws_wid cid = c->id; int crel = c->ogrel;
			order_group(s, cid, mode == WS_OUT ? WS_OUT : (crel < 0 ? WS_BELOW : WS_ABOVE), id, depth + 1);
		}
	return 0;
}
int ws_order_window(ws_server *s, ws_wid id, int mode, ws_wid rel) { WINLOG("window %u order mode %d rel %u", (unsigned)id, mode, (unsigned)rel); int r = order_group(s, id, mode, rel, 0); shield_update(s); return r; }

int ws_window_invalidate_shadow(ws_server *s, ws_wid id) { window *w = get(s, id); if (!w) return -1; ws_surface_free(w->shadow); w->shadow = NULL; bump(s); return 0; }

int ws_window_set_parent(ws_server *s, ws_wid child, ws_wid parent)
{
	window *w = get(s, child);
	if (!w || child == parent || (parent && !get(s, parent))) return -1;
	for (ws_wid p = parent; p; ) { if (p == child) return -1; window *pw = get(s, p); p = pw ? pw->parent : 0; }   /* no cycles */
	w->parent = parent; bump(s);
	return 0;
}
ws_wid ws_window_parent(ws_server *s, ws_wid id) { window *w = get(s, id); return w ? w->parent : 0; }

int ws_set_window_system_alpha(ws_server *s, ws_wid id, float a) { window *w = get(s, id); if (!w) return -1; w->sys_alpha = a < 0 ? 0 : a > 1 ? 1 : a; bump(s); return 0; }
int ws_set_window_filter(ws_server *s, ws_wid id, int type) { window *w = get(s, id); if (!w) return -1; w->filter = type; bump(s); return 0; }

int ws_set_window_transform(ws_server *s, ws_wid id, const float m[6])
{
	window *w = get(s, id); if (!w) return -1;
	for (int i = 0; i < 6; i++) if (!isfinite(m[i]) || fabsf(m[i]) > 1e4f) return -1;
	int ident = m[0] == 1 && m[1] == 0 && m[2] == 0 && m[3] == 1 && m[4] == 0 && m[5] == 0;
	if (getenv("WS_XF_DEBUG")) fprintf(stderr, "WindowServer: window %u transform %g %g %g %g %g %g (frame %d,%d)\n", (unsigned)id, m[0], m[1], m[2], m[3], m[4], m[5], (int)w->frame.x, (int)w->frame.y);
	memcpy(w->xf, m, sizeof w->xf); w->has_xf = !ident; bump(s); return 0;
}

/* the window's pixels through its affine transform (inverse mapping, nearest sample) into a new surface covering the transformed box; the box origin goes to *ox,*oy */
/* a window drawn through its mesh: every cell is two triangles whose corners carry the screen position and the position in the window; the pixels are taken from the window with bilinear filtering (premultiplied) */
static float edge_fn(float ax, float ay, float bx, float by, float px, float py) { return (bx - ax) * (py - ay) - (by - ay) * (px - ax); }
static void warp_pixel(const ws_surface *src, float u, float v, uint8_t *out, float cover)
{
	float fu = u * src->w - 0.5f, fv = v * src->h - 0.5f; int iu = (int)floorf(fu), iv = (int)floorf(fv); float a = fu - iu, b = fv - iv;
	float acc[4] = { 0, 0, 0, 0 };
	for (int k = 0; k < 4; k++) {
		int xx = iu + (k & 1), yy = iv + (k >> 1); float wgt = ((k & 1) ? a : 1 - a) * ((k >> 1) ? b : 1 - b);
		if (xx < 0) xx = 0; if (yy < 0) yy = 0; if (xx >= src->w) xx = src->w - 1; if (yy >= src->h) yy = src->h - 1;
		const uint8_t *p = src->px + (size_t)yy * src->stride + (size_t)xx * 4;
		for (int c = 0; c < 4; c++) acc[c] += p[c] * wgt;
	}
	float ia = 1.0f - acc[3] * cover / 255.0f;
	for (int c = 0; c < 4; c++) { float nv = acc[c] * cover + out[c] * ia; out[c] = (uint8_t)(nv > 255 ? 255 : nv + 0.5f); }
}
static ws_surface *warp_surface(const ws_server *srv, const window *w, const ws_surface *src, int *ox, int *oy)
{
	int cols = w->mcols, rows = w->mrows; const float *m = w->mesh;
	/* the mesh of the Dock: source and destination in a coordinate system with y up (the origin is the bottom left corner of the window and of the screen): converted to rows from the top */
	size_t np = (size_t)cols * rows; float *q = malloc(np * 4 * sizeof(float)); if (!q) return NULL;
	for (size_t i = 0; i < np; i++) { q[4 * i] = m[4 * i + 2]; q[4 * i + 1] = (float)srv->h - m[4 * i + 3]; q[4 * i + 2] = m[4 * i] / (float)src->w; q[4 * i + 3] = ((float)src->h - m[4 * i + 1]) / (float)src->h; }
	m = q;
	float minx = 1e9f, miny = 1e9f, maxx = -1e9f, maxy = -1e9f;
	for (int i = 0; i < cols * rows; i++) { float x = m[4 * i], y = m[4 * i + 1]; if (x < minx) minx = x; if (x > maxx) maxx = x; if (y < miny) miny = y; if (y > maxy) maxy = y; }
	int x0 = (int)floorf(minx) - 1, y0 = (int)floorf(miny) - 1, bw = (int)ceilf(maxx) + 1 - x0, bh = (int)ceilf(maxy) + 1 - y0;
	if (bw <= 0 || bh <= 0 || bw > 8192 || bh > 8192) { free(q); return NULL; }
	const int ssf = ((long)bw * bh > 450000) ? 1 : 2;       /* 2 x 2 samples per pixel for small boxes; a big window (the genie of a maximized one) gets one: four times fewer samples, the animation kept at the frame rate instead of two frames */
	ws_surface *o = ws_surface_new(bw, bh); if (!o) { free(q); return NULL; }
	/* 2 x 2 samples per pixel kept in a buffer of their own, so that the two triangles of a cell that share a pixel along the diagonal add up to full coverage */
	size_t sw = (size_t)bw * ssf, sh = (size_t)bh * ssf; uint8_t *ss = calloc(sw * sh, 4); if (!ss) { ws_surface_free(o); free(q); return NULL; }
	for (int r = 0; r + 1 < rows; r++) for (int c = 0; c + 1 < cols; c++) {
		const float *p00 = m + 4 * (r * cols + c), *p10 = p00 + 4, *p01 = p00 + 4 * cols, *p11 = p01 + 4;
		float tx0 = fminf(fminf(p00[0], p10[0]), fminf(p01[0], p11[0])), tx1 = fmaxf(fmaxf(p00[0], p10[0]), fmaxf(p01[0], p11[0]));
		float ty0 = fminf(fminf(p00[1], p10[1]), fminf(p01[1], p11[1])), ty1 = fmaxf(fmaxf(p00[1], p10[1]), fmaxf(p01[1], p11[1]));
		int ix0 = (int)floorf((tx0 - x0) * ssf) - 1, ix1 = (int)ceilf((tx1 - x0) * ssf) + 1, iy0 = (int)floorf((ty0 - y0) * ssf) - 1, iy1 = (int)ceilf((ty1 - y0) * ssf) + 1;
		if (ix0 < 0) ix0 = 0; if (iy0 < 0) iy0 = 0; if (ix1 > (int)sw) ix1 = (int)sw; if (iy1 > (int)sh) iy1 = (int)sh;
		/* the quad is mapped bilinearly: p = p00 + s (p10 - p00) + t (p01 - p00) + s t (p00 - p10 - p01 + p11); the inverse is solved per sample (a quadratic in t) */
		float e1x = p10[0] - p00[0], e1y = p10[1] - p00[1], e2x = p01[0] - p00[0], e2y = p01[1] - p00[1], e3x = p00[0] - p10[0] - p01[0] + p11[0], e3y = p00[1] - p10[1] - p01[1] + p11[1];
		for (int y = iy0; y < iy1; y++) for (int x = ix0; x < ix1; x++) {
			float px = x0 + (x + 0.5f) / ssf - p00[0], py = y0 + (y + 0.5f) / ssf - p00[1];
			float hx = px, hy = py;
			float k2 = e3x * e2y - e3y * e2x, k1 = (e1x * e2y - e1y * e2x) + (hx * e3y - hy * e3x), k0 = hx * e1y - hy * e1x;      /* cross2(g,f), cross2(e,f) + cross2(h,g), cross2(h,e) */
			float t, sv;
			if (fabsf(k2) < 1e-6f) { if (fabsf(k1) < 1e-9f) continue; t = -k0 / k1; sv = (hx - e2x * t) / (e1x + e3x * t); }
			else {
				float disc = k1 * k1 - 4 * k0 * k2; if (disc < 0) continue; float sq = sqrtf(disc);
				float t1 = (-k1 - sq) / (2 * k2), t2 = (-k1 + sq) / (2 * k2), s1 = (hx - e2x * t1) / (e1x + e3x * t1), s2 = (hx - e2x * t2) / (e1x + e3x * t2);
				const float lo = -1e-4f, hi = 1.0001f;
				if (t1 >= lo && t1 <= hi && s1 >= lo && s1 <= hi) { t = t1; sv = s1; } else if (t2 >= lo && t2 <= hi && s2 >= lo && s2 <= hi) { t = t2; sv = s2; } else continue;
			}
			if (t < -1e-4f || t > 1.0001f || sv < -1e-4f || sv > 1.0001f) continue;
			float u = (1 - sv) * (1 - t) * p00[2] + sv * (1 - t) * p10[2] + (1 - sv) * t * p01[2] + sv * t * p11[2];
			float v = (1 - sv) * (1 - t) * p00[3] + sv * (1 - t) * p10[3] + (1 - sv) * t * p01[3] + sv * t * p11[3];
			uint8_t *dst = ss + ((size_t)y * sw + x) * 4; dst[0] = dst[1] = dst[2] = dst[3] = 0;
			warp_pixel(src, u, v, dst, 1.0f);
		}
	}
	for (int y = 0; y < bh; y++) for (int x = 0; x < bw; x++) {
		uint8_t *d = o->px + (size_t)y * o->stride + (size_t)x * 4;
		for (int k = 0; k < 4; k++) { int sum = 0; for (int sy = 0; sy < ssf; sy++) for (int sx = 0; sx < ssf; sx++) sum += ss[((size_t)(ssf * y + sy) * sw + ssf * x + sx) * 4 + k]; d[k] = (uint8_t)((sum + ssf * ssf / 2) / (ssf * ssf)); }
	}
	free(ss);
	free(q);
	*ox = x0; *oy = y0;
	return o;
}
static ws_surface *xform_surface(const window *w, const ws_surface *src, int *ox, int *oy)
{
	float cx = src->w / 2.0f, cy = src->h / 2.0f, a = w->xf[0], b = w->xf[1], c = w->xf[2], d = w->xf[3];
	float det = a * d - b * c; if (fabsf(det) < 1e-6f) return NULL;
	float minx = 1e9f, miny = 1e9f, maxx = -1e9f, maxy = -1e9f;
	for (int i = 0; i < 4; i++) {
		float px = (i & 1 ? src->w : 0) - cx, py = (i & 2 ? src->h : 0) - cy;
		float X = a * px + c * py + cx + w->xf[4], Y = b * px + d * py + cy + w->xf[5];
		if (X < minx) minx = X; if (X > maxx) maxx = X; if (Y < miny) miny = Y; if (Y > maxy) maxy = Y;
	}
	int bw = (int)ceilf(maxx - minx), bh = (int)ceilf(maxy - miny);
	if (bw <= 0 || bh <= 0 || bw > 8192 || bh > 8192) return NULL;
	ws_surface *o = ws_surface_new(bw, bh); if (!o) return NULL;
	for (int y = 0; y < bh; y++) for (int x = 0; x < bw; x++) {
		float X = minx + x + 0.5f - cx - w->xf[4], Y = miny + y + 0.5f - cy - w->xf[5];
		float u = (d * X - c * Y) / det + cx, v = (-b * X + a * Y) / det + cy;
		int iu = (int)floorf(u), iv = (int)floorf(v);
		if (iu < 0 || iv < 0 || iu >= src->w || iv >= src->h) continue;
		memcpy(o->px + (size_t)y * o->stride + (size_t)x * 4, src->px + (size_t)iv * src->stride + (size_t)iu * 4, 4);
	}
	*ox = (int)floorf(minx); *oy = (int)floorf(miny);
	return o;
}

int ws_set_window_system_level(ws_server *s, ws_wid id, int cls) { window *w = get(s, id); if (!w) return -1; w->syslevel = cls; return 0; }

int ws_window_set_event_shape(ws_server *s, ws_wid id, const ws_rect *r, int n)
{
	window *w = get(s, id);
	if (!w) return -1;
	free(w->evshape); w->evshape = NULL; w->nev = 0;
	if (n > 0) { w->evshape = malloc((size_t)n * sizeof *r); if (!w->evshape) return -1; memcpy(w->evshape, r, (size_t)n * sizeof *r); w->nev = n; }
	return 0;
}

int ws_window_has_shadow(ws_server *s, ws_wid id) { window *w = get(s, id); return w && w->shadow_on; }

int ws_set_window_shadow(ws_server *s, ws_wid id, int cr, int on)
{
	window *w = get(s, id);
	if (!w) return -1;
	w->shadow_on = on; w->shadow_cr = cr; bump(s);
	ws_surface_free(w->shadow); w->shadow = NULL;
	return 0;
}

/* SetWindowShadowProperties of AppKit: the window has a shadow (on) with the given sigma of the blur ('radius'), density, vertical offset, rim and inner rim density of the key window (over[0]) and of the
 * window that is not key (over[1]); a value < 0 keeps the default */
int ws_window_set_shadow_props(ws_server *s, ws_wid id, int on, const float over[2][WS_SHADOW_OVER])
{
	window *w = get(s, id);
	if (!w) return -1;
	if (w->shadow_on == 2 && on) return 0;                      /* a menu keeps the shadow measured for menus */
	w->shadow_on = on;
	w->has_over = over != NULL; w->sls_shadow = 1;
	for (int i = 0; i < 2; i++) for (int k = 0; k < WS_SHADOW_OVER; k++) w->shadow_over[i][k] = over ? over[i][k] : -1.0f;
	ws_surface_free(w->shadow); w->shadow = NULL; bump(s);
	return 0;
}

int ws_set_window_level(ws_server *s, ws_wid id, int level)
{
	window *w = get(s, id);
	if (!w) return -1;
	if (w->level != level) WINLOG("window %u level %d (was %d)", (unsigned)id, level, w->level);
	if (w->level != level) { w->level = level; bump(s); refresh_menubars(s); if (w->on_screen) place(s, w, WS_ABOVE, NULL); }   /* the real server brings it to the front of the new level */
	shield_update(s);
	return 0;
}
int ws_set_window_warp(ws_server *s, ws_wid id, int cols, int rows, const float *mesh)
{
	window *w = get(s, id); if (!w) return -1;
	free(w->mesh); w->mesh = NULL; w->mcols = w->mrows = 0;
	if (cols >= 2 && rows >= 2 && mesh) {
		size_t n = (size_t)cols * rows * 4; w->mesh = malloc(n * sizeof(float)); if (!w->mesh) return -1;
		memcpy(w->mesh, mesh, n * sizeof(float)); w->mcols = cols; w->mrows = rows;
	}
	bump(s); return 0;
}
int ws_window_warp(ws_server *s, ws_wid id, int *cols, int *rows) { window *w = get(s, id); if (!w) return -1; *cols = w->mcols; *rows = w->mrows; return 0; }
int ws_set_window_capture_exclude(ws_server *s, ws_wid id, const ws_rect *r, int n)
{
	window *w = get(s, id); if (!w) return -1;
	free(w->cap_excl); w->cap_excl = NULL; w->ncap_excl = 0;
	if (n > 0 && r) { w->cap_excl = malloc(sizeof(ws_rect) * (size_t)n); if (!w->cap_excl) return -1; memcpy(w->cap_excl, r, sizeof(ws_rect) * (size_t)n); w->ncap_excl = n; }
	return 0;
}
/* clears what the windows excluded from capture cover in `out`, a capture of the screen rectangle whose top left corner is (ox, oy) */
void ws_capture_apply_exclusions(ws_server *s, ws_surface *out, int ox, int oy)
{
	for (size_t i = 0; i < s->n; i++) {
		window *w = &s->win[i]; if (!w->ncap_excl || !w->on_screen) continue;
		for (int k = 0; k < w->ncap_excl; k++) {
			ws_rect r = w->cap_excl[k]; r.x += w->frame.x - ox; r.y += w->frame.y - oy;
			int x0 = (int)floorf(r.x), y0 = (int)floorf(r.y), x1 = (int)ceilf(r.x + r.w), y1 = (int)ceilf(r.y + r.h);
			if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > out->w) x1 = out->w; if (y1 > out->h) y1 = out->h;
			for (int y = y0; y < y1; y++) memset(out->px + (size_t)y * out->stride + x0 * 4, 0, (size_t)(x1 - x0) * 4);
		}
	}
}
int ws_set_window_brightness(ws_server *s, ws_wid id, float b) { window *w = get(s, id); if (!w) return -1; w->brightness = b < 0 ? 0 : b > 8 ? 8 : b; bump(s); return 0; }
int ws_window_brightness(ws_server *s, ws_wid id, float *b) { window *w = get(s, id); if (!w) return -1; *b = w->brightness; return 0; }
/* an application activated while none of its windows could take the keyboard (pending_key_owner): a window of it that becomes visible later takes it.  Spotlight's panel is on
 * the screen already, transparent, when Spotlight activates itself; it shows by its alpha, never by being ordered in again, and kept the keyboard from it (keys went to the Finder) */
static void key_pending_check(ws_server *s, window *w)
{
	if (s->nkey_pending && w->owner && pending_key_owner(s, w->owner) && w->on_screen && space_shown(s, w) && w->level >= 0 && w->level < 24 && w->frame.w >= 100 && w->frame.h >= 30 && EFFA(w) > 0) { s->nkey_pending = 0; set_key_window(s, w->id); }
}
int ws_set_window_alpha(ws_server *s, ws_wid id, float a) { window *w = get(s, id); if (!w) return -1; WINLOG("window %u alpha %g", (unsigned)id, (double)a); w->alpha = a < 0 ? 0 : a > 1 ? 1 : a; bump(s); key_pending_check(s, w); shield_update(s); return 0; }

static int back_to_front(const void *a, const void *b)
{
	const window *x = *(window *const *)a, *y = *(window *const *)b;
	if (x->level != y->level) return x->level < y->level ? -1 : 1;
	if (x->sublevel != y->sublevel) return x->sublevel < y->sublevel ? -1 : 1;
	if (x->order != y->order) return x->order < y->order ? -1 : 1;
	return x->id < y->id ? -1 : 1;
}

int (*ws_owner_visible_hook)(uint32_t owner) = 0;       /* fast user switching: the windows of a session that is not on the console are left out; bit 0 shown, bit 1 a system window (root's: always shown), bit 2 the Dock's */
void (*ws_space_changed_hook)(uint32_t space) = 0;       /* the active space changed (a full-screen space came or went): the connections are told (SLS notification 1401, the one AppKit turns into NSWorkspaceActiveSpaceDidChangeNotification) */
/* Spaces: the desktop (0) and the full-screen spaces. On the desktop the windows of full-screen spaces are away; in a full-screen space only its own window, the system's (the login window) and, while the pointer rests at the edge, the menu bar (level 20) and the Dock show */
/* the space a window lives in: its own; a window that is ordered with another (the render window that shows a client's window lies in the ordering group of that window, ogparent) lives where that window does */
static uint32_t effective_space(ws_server *s, const window *w)
{
	for (int d = 0; d < 4 && w->ogparent; d++) { const window *p = get(s, w->ogparent); if (!p) break; w = p; }
	return w->space;
}
static int space_shown(ws_server *s, const window *w)
{
	int f = ws_owner_visible_hook ? ws_owner_visible_hook(w->owner) : 1;
	if (!(f & 1)) return 0;
	uint32_t sp = effective_space(s, w);
	if (s->active_space == 0) return sp == 0 || (f & 2);
	if (sp == s->active_space || (f & 2)) return 1;
	if (f & 4) return s->reveal_bottom;
	if (w->level == 20 && sp == 0) return s->reveal_top;
	return 0;
}
int ws_window_set_space(ws_server *s, ws_wid id, uint32_t space) { window *w = get(s, id); if (!w) return -1; w->space = space; bump(s); return 0; }
void ws_server_set_space(ws_server *s, uint32_t space) { if (s->active_space == space) return; s->active_space = space; s->space_seen = 0; s->space_since = (long)time(NULL); s->reveal_top = s->reveal_bottom = 0; bump(s); if (ws_space_changed_hook) ws_space_changed_hook(space); }
uint32_t ws_server_space(const ws_server *s) { return s->active_space; }
static size_t sorted(ws_server *s, window **out)
{
	size_t n = 0;
	/* a full-screen space with no window of its own on the screen goes back to the desktop, but not before one was there: AppKit puts its windows into the space and orders them in only when its transition has
	 * run (t45: the window of the space was still ordered out when the first frame came and the desktop returned at once, with the Finder's window hidden in the space); 8 seconds without any is the limit */
	if (s->active_space) { int any = 0; for (size_t i = 0; i < s->n; i++) if (s->win[i].space == s->active_space && s->win[i].on_screen) { any = 1; break; } if (any) s->space_seen = 1; if (!any && (s->space_seen || (long)time(NULL) - s->space_since > 8)) { s->active_space = 0; s->reveal_top = s->reveal_bottom = 0; bump(s); if (ws_space_changed_hook) ws_space_changed_hook(0); } }       /* the window of the full-screen space went away: back to the desktop */
	for (size_t i = 0; i < s->n; i++) if (s->win[i].on_screen && space_shown(s, &s->win[i])) out[n++] = &s->win[i];
	qsort(out, n, sizeof *out, back_to_front);
	return n;
}

int ws_set_window_trusted_for_obscuring(ws_server *s, ws_wid id, int on)
{
	window *w = get(s, id);
	if (!w) return -1;
	w->trusted_obscuring = !!on;
	return 0;
}

/* The alpha of the window does not count: on macOS 26 the panel service keeps -[NSWindow _isDrawnTrusted] YES with the host's panel window at alpha 0.6 and 0.1, and Open still acts (development/REMOTE-VIEWS.md) */
int ws_window_drawn_trusted(ws_server *s, ws_wid id)
{
	window *w = get(s, id);
	return w && !w->mesh && !w->has_xf && w->brightness == 1.0f && !w->filter && !w->ngclip;
}

/* The window server of the Mac takes from the region of a remote view the frame shape of every window above it (SkyLight, create_frame_shape_above_for_window): transparent pixels count too, only the
 * picture decides for nobody.  Here one window of the Mac is a client window plus its render windows (owner 0; those bound to no window have no counterpart on the Mac and fill the screen), so a
 * render window counts where it has pixels, a client window by its frame.  A window drawn through a warp or a transform can be anywhere: it covers. */
int ws_window_rect_obscured(ws_server *s, ws_wid shown_in, ws_rect r, ws_wid *by)
{
	if (by) *by = 0;
	if (r.w <= 0 || r.h <= 0 || r.x < 0 || r.y < 0 || r.x + r.w > s->w || r.y + r.h > s->h) return 1;
	window **v = malloc((s->n + 1) * sizeof *v);
	if (!v) return 1;
	size_t n = sorted(s, v), i = 0;
	while (i < n && v[i]->id != shown_in) i++;
	int covered = i == n;
	for (i++; !covered && i < n; i++) {
		window *w = v[i], *of = w->owner ? NULL : get(s, sls_render_bound_window(w->id));
		if (w->trusted_obscuring || (of && of->trusted_obscuring)) continue;	/* create_frame_shape_above_for_window, the trusted variant */
		if (w->mesh || w->has_xf) covered = EFFA(w) > 0;
		else {
			int x0 = r.x > w->frame.x ? r.x : (int)w->frame.x, y0 = r.y > w->frame.y ? r.y : (int)w->frame.y;
			int x1 = r.x + r.w < w->frame.x + w->frame.w ? r.x + r.w : (int)(w->frame.x + w->frame.w), y1 = r.y + r.h < w->frame.y + w->frame.h ? r.y + r.h : (int)(w->frame.y + w->frame.h);
			if (x1 <= x0 || y1 <= y0) continue;
			if (!w->owner) {
				const ws_surface *px = (w->content && w->committed) ? (w->front ? w->front : w->content) : w->backing;
				if (w->nglass > 0 || w->blur_radius > 0) covered = 1;
				else if (px && px->px && EFFV(s, w) > 0) {
					int bx = (int)w->frame.x, by0 = (int)w->frame.y;
					for (int y = y0; y < y1 && !covered && y - by0 < px->h; y++)
						for (int x = x0; x < x1 && x - bx < px->w; x++)
							if (px->px[(size_t)(y - by0) * px->stride + (size_t)(x - bx) * 4 + 3]) { covered = 1; break; }
				}
			} else if (w->nshape) {
				for (int k = 0; k < w->nshape && !covered; k++) {
					ws_rect q = w->shape[k];
					covered = x0 < w->frame.x + q.x + q.w && x1 > w->frame.x + q.x && y0 < w->frame.y + q.y + q.h && y1 > w->frame.y + q.y;
				}
			} else covered = 1;
		}
		if (covered && by) *by = w->id;
	}
	free(v);
	return covered;
}

ws_wid ws_find_window(ws_server *s, int x, int y)
{
	window **v = malloc((s->n + 1) * sizeof *v);
	if (!v) return 0;
	size_t n = sorted(s, v);
	ws_wid hit = 0;
	for (size_t i = n; i-- > 0;) {
		window *w = v[i];
		if (EFFA(w) <= 0) continue;
		if (w->level == 500) continue;                    /* kCGDraggingWindowLevel: the drag image of CoreDrag follows the pointer and never takes an event (its window is the size of the screen here; with it in the way the drag's mouse-dragged and mouse-up events went to a window of no view and the drag never ended) */
		int in = 0;
		if (w->nev) {                                     /* the event shape decides first */
			for (int k = 0; k < w->nev && !in; k++) {
				ws_rect q = w->evshape[k];
				in = x >= w->frame.x + q.x && y >= w->frame.y + q.y && x < w->frame.x + q.x + q.w && y < w->frame.y + q.y + q.h;
			}
		} else if (w->nshape) {                                  /* the window shape (clip) decides, not the bounding frame */
			for (int k = 0; k < w->nshape && !in; k++) {
				ws_rect q = w->shape[k];
				in = x >= w->frame.x + q.x && y >= w->frame.y + q.y && x < w->frame.x + q.x + q.w && y < w->frame.y + q.y + q.h;
			}
		} else {
			in = x >= w->frame.x && y >= w->frame.y && x < w->frame.x + w->frame.w && y < w->frame.y + w->frame.h;
		}
		if (in) { hit = w->id; break; }
	}
	free(v);
	return hit;
}

ws_wid ws_active_window(ws_server *s)
{
	window **v = malloc((s->n + 1) * sizeof *v);
	ws_wid r = 0;
	if (!v) return 0;
	size_t n = sorted(s, v);
	for (size_t i = n; i-- > 0;) if (v[i]->shadow_on && !v[i]->sls_shadow && v[i]->alpha > 0) { r = v[i]->id; break; }
	{ int keyed = 0; ws_wid top = 0;
	  for (size_t i = n; i-- > 0;) { if (!v[i]->sls_shadow || !v[i]->shadow_on || v[i]->alpha <= 0) continue; if (v[i]->appearance) keyed = 1; if (!top && v[i]->level == 0) top = v[i]->id; }
	  s->sls_act = keyed ? 0 : top; }
	free(v);
	return r;
}

static ws_event_sink sink; static void *sink_ctx;
static uint32_t g_flags;                                   /* modifier state (CGEventFlags) */
static void post_ex(window *w, ws_event e);
static void post(window *w, int type, int x, int y, int buttons, int key)
{
	post_ex(w, (ws_event){ type, w->id, x, y, buttons, key, g_flags, 0, 0, 0 });
}
static void post_ex(window *w, ws_event e)
{
	e.wid = w->id;
	if (w->ev_head - w->ev_tail == 64) w->ev_tail++;           /* queue full: drop the oldest */
	w->ev[w->ev_head++ % 64] = e;
	if (sink) sink(sink_ctx, w->owner, &w->ev[(w->ev_head - 1) % 64]);
}

int ws_window_post(ws_server *s, ws_wid id, const ws_event *e) { window *w = get(s, id); if (!w) return -1; post_ex(w, *e); return 0; }

int ws_next_event(ws_server *s, ws_wid id, ws_event *out)
{
	window *w = get(s, id);
	if (!w || w->ev_head == w->ev_tail) return 0;
	*out = w->ev[w->ev_tail++ % 64];
	return 1;
}

/* the menu bar: the window server shows the bar of the active application (SkyLight/server/sls_menubar.c, as on macOS 26: the applications hand their bars over with
 * SetMenuBars and draw none on the screen).  The active application is the owner of the key window, or the last one that had it; when it has no bar (it quit), the
 * desktop's application (the Finder) takes over. */
int sls_menubar_owner_has_bar(uint32_t owner);
__attribute__((weak)) int sls_menubar_owner_has_bar(uint32_t owner) { (void)owner; return 0; }	/* SkyLight/server/sls_menubar.c: the application gave its bar to the window server (SLSTransactionSetMenuBars) */
uint32_t sls_menubar_window(void);
__attribute__((weak)) uint32_t sls_menubar_window(void) { return 0; }	/* SkyLight/server/sls_menubar.c: the window "Menubar" */
static void refresh_menubars(ws_server *s)
{
	window *k = s->key_win ? get(s, s->key_win) : NULL; if (k) { uint32_t o = key_owner(s, s->key_win); if (o) s->active_owner = o; }
	if (!s->active_owner || !sls_menubar_owner_has_bar(s->active_owner)) {
		for (size_t i = 0; i < s->n; i++) if (s->win[i].level == -2147483603 && sls_menubar_owner_has_bar(s->win[i].owner)) { s->active_owner = s->win[i].owner; break; }
	}
}
/* chosen again while the active owner has no bar: at login the Finder hands its bar over after the last key change, and the left of the bar stayed empty until a click */
uint32_t ws_active_owner(ws_server *s) { if (!s->active_owner || !sls_menubar_owner_has_bar(s->active_owner)) refresh_menubars(s); return s->active_owner; }
static uint32_t g_key_requester;
static void set_key_window(ws_server *s, ws_wid id)
{
	if (s->key_win == id || (s->shield && id != s->shield)) return;      /* behind the shield no other window takes the keyboard */
	s->key_lent = 0;
	if (getenv("WSD_DEBUG")) fprintf(stderr, "WindowServer: key window %u -> %u\n", (unsigned)s->key_win, (unsigned)id);
	window *o = get(s, s->key_win), *n = get(s, id);
	/* a key change that the owner asked for is not echoed to it (g_key_requester): it knows its windows, and the echoes arriving late made an application with two or three windows pass the key around forever (every echo made a window key, which asked again) */
	if (o && !(g_key_requester && o->owner == g_key_requester)) post(o, WS_EV_FOCUS_OUT, 0, 0, 0, 0);
	if (s->key_win) s->key_prev = s->key_win;                          /* the window that had the keyboard before: it gets it back when this one goes away (order_group) */
	s->key_win = id; refresh_menubars(s);
	if (n && !(g_key_requester && n->owner == g_key_requester)) post(n, WS_EV_FOCUS_IN, 0, 0, 0, 0);
}

static void track_update(ws_server *s, int x, int y);

void ws_cursor_lock(ws_server *s, const ws_rect *bounds)
{
	if (bounds && bounds->w > 0 && bounds->h > 0) { s->lock = *bounds; s->locked = 1; } else s->locked = 0;
	if (s->locked) { if (s->cx < s->lock.x) s->cx = s->lock.x; if (s->cy < s->lock.y) s->cy = s->lock.y; if (s->cx >= s->lock.x + s->lock.w) s->cx = s->lock.x + s->lock.w - 1; if (s->cy >= s->lock.y + s->lock.h) s->cy = s->lock.y + s->lock.h - 1; }
}

void ws_server_decouple(ws_server *s, uint32_t owner, int on)
{
	if (on) { s->decoupled = 1; s->decoupled_by = owner; s->rx = s->cx; s->ry = s->cy; }
	else if (s->decoupled && (!owner || s->decoupled_by == owner)) s->decoupled = 0;
}

void ws_server_set_window_moved_cb(ws_server *s, void (*cb)(ws_wid)) { s->moved_cb = cb; }
void ws_server_set_window_drag_end_cb(ws_server *s, void (*cb)(ws_wid)) { s->drag_end_cb = cb; }
/* SLSPackagesDragWindowRelativeToMouse: from now on the window follows the pointer while the left button is down; (gx, gy): where in the window the pointer holds it (< 0: where the pointer is now).  0 or -1 (the button is not down) */
int ws_server_begin_window_drag(ws_server *s, ws_wid id, int gx, int gy)
{
	window *w = get(s, id); if (!w || !(s->buttons & 1)) return -1;
	if (gx < 0 || gy < 0 || gx > w->frame.w || gy > w->frame.h) { gx = s->cx - w->frame.x; gy = s->cy - w->frame.y; }
	s->wdrag = id; s->wdx = gx; s->wdy = gy; return 0;
}
void ws_server_mouse(ws_server *s, int x, int y, int buttons)
{
	int ddx = 0, ddy = 0, held = 0;
	if (s->decoupled) { ddx = x - s->rx; ddy = y - s->ry; s->rx = x; s->ry = y; x = s->cx; y = s->cy; held = ddx || ddy; }   /* the pointer stays, the motion survives as deltas */
	if (s->locked) { if (x < s->lock.x) x = s->lock.x; if (y < s->lock.y) y = s->lock.y; if (x >= s->lock.x + s->lock.w) x = s->lock.x + s->lock.w - 1; if (y >= s->lock.y + s->lock.h) y = s->lock.y + s->lock.h - 1; }
	x = x < 0 ? 0 : x >= s->w ? s->w - 1 : x;
	y = y < 0 ? 0 : y >= s->h ? s->h - 1 : y;
	int moved = x != s->cx || y != s->cy, pressed = buttons & ~s->buttons, released = s->buttons & ~buttons;
	if (moved && !buttons && !s->decoupled) shake_feed(x - s->cx);
	s->cx = x; s->cy = y;
	if (s->wdrag) {		/* the window server drags the window (AppKit's title bar / toolbar drag): the window follows the pointer while the left button is down; its top never goes above the menu bar */
		if (buttons & 1) {
			window *dw = get(s, s->wdrag);
			if (dw) {
				int nx = x - s->wdx, ny = y - s->wdy; if (ny < 30) ny = 30;
				if (nx != dw->frame.x || ny != dw->frame.y) {
					int ddx_ = nx - (int)dw->frame.x, ddy_ = ny - (int)dw->frame.y;
					ws_move_window(s, s->wdrag, nx, ny);
					/* the render windows (owner 0, the window server's windows that show the client's layers: sls_render_bound_window) go with the window they show; the application moves them itself when it moves the window with SLSMoveWindow */
					for (size_t i = 0; i < s->n; i++) { window *rw = &s->win[i]; if (rw->owner == 0 && rw->id != s->wdrag && sls_render_bound_window(rw->id) == s->wdrag) ws_move_window(s, rw->id, (int)rw->frame.x + ddx_, (int)rw->frame.y + ddy_); }
					if (s->moved_cb) s->moved_cb(s->wdrag);
				}
			}
			else s->wdrag = 0;
		} else { ws_wid id = s->wdrag; s->wdrag = 0; if (s->moved_cb) s->moved_cb(id); if (s->drag_end_cb) s->drag_end_cb(id); }
	}
	if (s->active_space) { int rt = y <= (s->reveal_top ? 32 : 1), rb = y >= s->h - (s->reveal_bottom ? 96 : 2); if (rt != s->reveal_top || rb != s->reveal_bottom) { s->reveal_top = rt; s->reveal_bottom = rb; bump(s); } }
	if (moved) track_update(s, x, y);
	if (moved && s->obscured) { s->obscured = 0; s->cursor_serial++; }       /* an obscured cursor comes back when the mouse moves */
	ws_wid target = s->grab ? s->grab : ws_find_window(s, x, y);
	if (moved && s->cursor_shape != 0 && !s->grab && target != s->cursor_win) ws_server_set_cursor_shape(s, 0);        /* the pointer left the window that asked for this cursor (a resize arrow, an I-beam): back to the arrow */
	if (pressed && !s->grab && target && target == sls_menubar_window()) {   /* the menu bar of the window server: the click goes to the application whose bar it is (wsd.c push_event); the key window stays */
		s->grab = target;
	} else if (pressed && !s->grab && target) {                       /* click: raise within its level, focus, grab */
		ws_order_window(s, target, WS_ABOVE, 0);
		set_key_window(s, target);
		s->grab = target;
	} else if (pressed && !target) {
		set_key_window(s, 0);
	}
	window *w = get(s, target);
	if (getenv("WSD_TRACE_MOUSE") && (moved || pressed || released)) fprintf(stderr, "WindowServer: mouse %d,%d buttons %d target %u window %s event_mask %#x\n", x, y, buttons, (unsigned)target, w ? "yes" : "none", w ? (unsigned)w->event_mask : 0);
	if (w) {
		int lx = x - w->frame.x, ly = y - w->frame.y;
		if (moved) post(w, WS_EV_MOUSE_MOVE, lx, ly, buttons, 0);
		else if (held) post_ex(w, (ws_event){ WS_EV_MOUSE_MOVE, w->id, lx, ly, buttons, 0, 0, ddx, ddy, 0 });
		if (pressed) post(w, WS_EV_MOUSE_DOWN, lx, ly, buttons, 0);
		if (released) post(w, WS_EV_MOUSE_UP, lx, ly, buttons, 0);
	}
	if (released && !buttons) s->grab = 0;
	s->buttons = buttons;
}

/* The shield.  The login window (at the first login and over a locked session) covers the display with an opaque window of root's at level 2000 or above (above the screen saver's 1000).  While it is on
 * the screen the keyboard is that window's: it gets it when it appears, no click, activation or request of another window takes it, and event taps and hot keys see nothing (wsd.c), as behind the Mac's
 * lock screen.  Before this a locked session left the keyboard with the application in front (the password went to it) and clicks reached the Dock's tap. */
#define SHIELD_LEVEL 2000
static void shield_update(ws_server *s)
{
	window *best = NULL;
	for (size_t i = 0; i < s->n; i++) {
		window *w = &s->win[i];
		if (w->level < SHIELD_LEVEL || !w->on_screen || !w->owner || EFFA(w) < 0.99f || w->frame.x > 0 || w->frame.y > 0 || w->frame.x + w->frame.w < s->w || w->frame.y + w->frame.h < s->h) continue;
		if (!ws_owner_visible_hook || !(ws_owner_visible_hook(w->owner) & 2)) continue;       /* bit 1: a system window (root's) */
		if (!best || w->level > best->level || (w->level == best->level && w->order > best->order)) best = w;
	}
	ws_wid id = best ? best->id : 0;
	if (id == s->shield) return;
	if (id) {
		if (!s->shield) s->shield_prev = s->key_win;
		s->shield = id; set_key_window(s, id);
	} else {
		window *p = get(s, s->shield_prev);
		s->shield = 0; s->shield_prev = 0;
		if (p && p->on_screen) set_key_window(s, p->id);
	}
}
int ws_server_shielded(const ws_server *s) { return s->shield != 0; }

static ws_key_filter key_filter; static void *key_filter_ctx;
void ws_server_set_key_filter(ws_server *s, ws_key_filter fn, void *ctx) { (void)s; key_filter = fn; key_filter_ctx = ctx; }
static ws_aux_sink aux_sink; static void *aux_sink_ctx; static unsigned aux_held;
void ws_server_set_aux_sink(ws_server *s, ws_aux_sink fn, void *ctx) { (void)s; aux_sink = fn; aux_sink_ctx = ctx; }
void ws_server_key(ws_server *s, int key, int down)
{
	if (key >= 0x48 && key <= 0x4a) {                                      /* volume up, volume down, mute */
		static const int nx[3] = { 0, 1, 7 };
		unsigned bit = 1u << (key - 0x48); int repeat = down && (aux_held & bit);
		aux_held = down ? aux_held | bit : aux_held & ~bit;
		if (aux_sink) aux_sink(aux_sink_ctx, nx[key - 0x48], down != 0, repeat);
		return;
	}
	if (key_filter && key_filter(key_filter_ctx, key, down)) return;
	ws_server_key_unfiltered(s, key, down);
}

void ws_server_key_unfiltered(ws_server *s, int key, int down)
{
	window *w = get(s, s->key_win);
	if (w) post(w, down ? WS_EV_KEY_DOWN : WS_EV_KEY_UP, 0, 0, s->buttons, key);
}

void ws_server_set_event_sink(ws_server *s, ws_event_sink fn, void *ctx) { (void)s; sink = fn; sink_ctx = ctx; }
int ws_server_buttons(ws_server *s) { return s->buttons; }
void ws_server_warp_cursor(ws_server *s, int x, int y) { if (s->locked) { if (x < s->lock.x) x = s->lock.x; if (y < s->lock.y) y = s->lock.y; if (x >= s->lock.x + s->lock.w) x = s->lock.x + s->lock.w - 1; if (y >= s->lock.y + s->lock.h) y = s->lock.y + s->lock.h - 1; }  s->cx = x < 0 ? 0 : x >= s->w ? s->w - 1 : x; s->cy = y < 0 ? 0 : y >= s->h ? s->h - 1 : y; }
int ws_set_window_event_mask(ws_server *s, ws_wid id, int m) { window *w = get(s, id); if (!w) return -1; w->event_mask = m; return 0; }
int ws_window_event_mask(ws_server *s, ws_wid id, int *m) { window *w = get(s, id); if (!w) return -1; *m = w->event_mask; return 0; }

void ws_cursor_pos(ws_server *s, int *x, int *y) { *x = s->cx; *y = s->cy; }
ws_wid ws_key_window(ws_server *s) { return s->key_win; }
/* an application is made the active one (SLSSetFrontProcessWithInfo: NSApp activate): the keyboard goes to its frontmost window on the screen (any level below the menu bar, at least 100 x 30: not a status
 * item or a helper), as on the Mac, where key events go to the key window of the active application; with none on the screen yet, its next window ordered in takes it */
int ws_activate_owners(ws_server *s, const uint32_t *owners, int nown)
{
	window *best = NULL;
	if (nown <= 0) return -1;
	for (size_t i = 0; i < s->n; i++) { window *c = &s->win[i]; int mine = 0; for (int k = 0; k < nown; k++) if (c->owner && c->owner == owners[k]) mine = 1; if (mine && c->on_screen && space_shown(s, c) && c->level >= 0 && c->level < 24 && c->frame.w >= 100 && c->frame.h >= 30 && EFFA(c) > 0 && (!best || c->level > best->level || (c->level == best->level && c->order > best->order))) best = c; }
	if (!best) for (size_t i = 0; i < s->n; i++) { window *c = &s->win[i]; int mine = 0; for (int k = 0; k < nown; k++) if (c->owner && c->owner == owners[k]) mine = 1; if (mine && c->on_screen && space_shown(s, c) && c->level >= 0 && c->level < 24 && EFFA(c) > 0 && (!best || c->level > best->level || (c->level == best->level && c->order > best->order))) best = c; }	/* a window of AppKit is 1 x 1 until its root layer gives the size: ordered in before the activation, it is still the one */
	if (best) {
		/* the application's ordinary windows (level 0) come in front of those of the other applications, in the order they had: on the Mac activating an application brings all its windows forward (a second Dock
		 * click on a running application left its window behind another one's although the menu bar already named it, ISO 44) */
		ws_wid ids[64]; int nid = 0;
		for (size_t i = 0; i < s->n && nid < 64; i++) { window *c = &s->win[i]; int mine = 0; for (int k = 0; k < nown; k++) if (c->owner && c->owner == owners[k]) mine = 1; if (mine && c->on_screen && space_shown(s, c) && c->level == 0 && takes_key(c)) ids[nid++] = c->id; }
		for (int a = 1; a < nid; a++) for (int b = a; b > 0 && get(s, ids[b])->order < get(s, ids[b - 1])->order; b--) { ws_wid t = ids[b]; ids[b] = ids[b - 1]; ids[b - 1] = t; }
		for (int a = 0; a < nid; a++) order_group(s, ids[a], WS_ABOVE, 0, 0);
		s->nkey_pending = 0; set_key_window(s, best->id); return 0;
	}
	s->nkey_pending = nown > 8 ? 8 : nown; for (int k = 0; k < s->nkey_pending; k++) s->key_pending[k] = owners[k]; return 1;
}
int ws_set_key_window(ws_server *s, ws_wid id) { window *w = get(s, id); if (!w || !w->on_screen) return -1; set_key_window(s, id); return 0; }
int ws_set_key_window_by(ws_server *s, ws_wid id, uint32_t requester) { g_key_requester = requester; int r = ws_set_key_window(s, id); g_key_requester = 0; return r; }
void ws_cursor_show(ws_server *s, int v) { if ((v != 0) != s->cursor_visible) s->cursor_serial++; s->cursor_visible = v != 0; }

/* ---- cursor: an image with a hotspot, independent of every window buffer ---- */
static int in_poly(const float *px, const float *py, int n, float x, float y)
{
	int c = 0;
	for (int i = 0, j = n - 1; i < n; j = i++)
		if (((py[i] > y) != (py[j] > y)) && (x < (px[j] - px[i]) * (y - py[i]) / (py[j] - py[i]) + px[i])) c = !c;
	return c;
}

#define CURSOR_SIZE 24
/* the arrow of the Mac (NSCursor arrow on a 1x screen), measured: the pointer was put over two flat backgrounds and the picture taken with the cursor (screencapture -C); the alpha and colour of every pixel are solved from the two. 13 x 20, hotspot (2, 2); premultiplied ARGB */
static const unsigned arrow_w = 13, arrow_h = 20;
static const uint32_t arrow_px[] = {
	0x00000000, 0x5e59595b, 0x423d3d3e, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
	0x0c000002, 0xfcfbfbfb, 0xf8efefef, 0x52484849, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
	0x17000002, 0xffffffff, 0xff373737, 0xf8e8e8e7, 0x53474748, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
	0x1b000001, 0xffffffff, 0xff000000, 0xff373737, 0xf8e8e8e7, 0x53474748, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
	0x1c000001, 0xffffffff, 0xff000000, 0xff000000, 0xff383838, 0xf8e8e8e7, 0x53474749, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
	0x1c000001, 0xffffffff, 0xff000000, 0xff000000, 0xff000000, 0xff383838, 0xf8e8e8e7, 0x51474748, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
	0x1c000001, 0xffffffff, 0xff000000, 0xff000000, 0xff000000, 0xff000000, 0xff383838, 0xf7e8e8e8, 0x51474748, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
	0x1c000001, 0xffffffff, 0xff000000, 0xff000000, 0xff000000, 0xff000000, 0xff000000, 0xff393939, 0xf7e8e8e8, 0x51464648, 0x00000000, 0x00000000, 0x00000000,
	0x1c000001, 0xffffffff, 0xff000000, 0xff000000, 0xff000000, 0xff000000, 0xff000000, 0xff000000, 0xff393939, 0xf7e8e8e8, 0x51464648, 0x00000000, 0x00000000,
	0x1c000001, 0xffffffff, 0xff000000, 0xff000000, 0xff000000, 0xff000000, 0xff000000, 0xff000000, 0xff000000, 0xff393939, 0xf6e8e8e8, 0x30232325, 0x00000000,
	0x1c000001, 0xffffffff, 0xff000000, 0xff000000, 0xff000000, 0xff000000, 0xff000000, 0xff000000, 0xff000000, 0xff020202, 0xffbfbfbf, 0x64545455, 0x08000002,
	0x1c000001, 0xffffffff, 0xff000000, 0xff000000, 0xff070707, 0xff020202, 0xff000000, 0xffd1d1d1, 0xffffffff, 0xfffefefe, 0xcdbebebf, 0x290b0b0d, 0x09000002,
	0x1c000001, 0xffffffff, 0xff000000, 0xff111111, 0xffc1c1c1, 0xff4e4e4e, 0xff000000, 0xff656565, 0xc7afafaf, 0x40000001, 0x2c000001, 0x16000002, 0x00000000,
	0x1b000002, 0xe2dadadb, 0xff868686, 0xffd5d5d5, 0xd5bfbfc0, 0xffb9b9b9, 0xff000000, 0xff0a0a0a, 0xfdebebeb, 0x431d1d1f, 0x16000002, 0x0a000002, 0x00000000,
	0x15000002, 0x4e272728, 0xaa8e8e8f, 0x82565657, 0x4a070708, 0xefe7e7e7, 0xff262626, 0xff000000, 0xff8e8e8e, 0x94858585, 0x0c000002, 0x00000000, 0x00000000,
	0x0b000002, 0x1b000002, 0x26000002, 0x28000002, 0x2c000001, 0x9f838384, 0xff909090, 0xff000000, 0xff363636, 0xd7d0d0d0, 0x10000002, 0x00000000, 0x00000000,
	0x00000000, 0x09000002, 0x0c000002, 0x0d000002, 0x16000002, 0x431b1b1c, 0xf8eaeaea, 0xff5b5b5b, 0xff9d9d9d, 0xb5a5a5a5, 0x13000002, 0x00000000, 0x00000000,
	0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x0b000003, 0x1d000001, 0x68404042, 0xc4afafaf, 0xaf949495, 0x38111113, 0x10000002, 0x00000000, 0x00000000,
	0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x0e000002, 0x20000002, 0x2c000001, 0x29000002, 0x19000002, 0x0a000002, 0x00000000, 0x00000000,
	0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x0b000002, 0x10000002, 0x0e000002, 0x08000002, 0x00000000, 0x00000000, 0x00000000,
};
static ws_surface *make_default_cursor(void)
{
	ws_surface *img = ws_surface_new(CURSOR_SIZE, CURSOR_SIZE);
	if (!img) return NULL;
	for (unsigned y = 0; y < arrow_h; y++) for (unsigned x = 0; x < arrow_w; x++) *(uint32_t *)(img->px + (size_t)y * img->stride + (size_t)x * 4) = arrow_px[y * arrow_w + x];
	return img;
}
static int default_hot_x(void) { return 2; }                       /* the arrow's tip is at (0,0) of the polygon, drawn 2 px into the image */

const ws_surface *ws_cursor_image(ws_server *s, int *hx, int *hy)
{
	if (!s->cursor_img) {
		s->cursor_img = make_default_cursor();
		s->cursor_hx = s->cursor_hy = default_hot_x();
		s->cursor_serial++;
	}
	if (hx) *hx = s->cursor_hx;
	if (hy) *hy = s->cursor_hy;
	return s->cursor_img;
}

uint32_t ws_cursor_serial(const ws_server *s) { return s->cursor_serial; }
static int hidden_total(const ws_server *s) { int t = 0; for (int i = 0; i < s->nhide; i++) t += s->hide[i].count; return t; }
int ws_cursor_visible(const ws_server *s) { return s->cursor_visible && !s->obscured && hidden_total(s) == 0; }

int ws_server_cursor_shape(const ws_server *s) { return s->cursor_shape; }
void ws_server_set_cursor_shape(ws_server *s, int shape)
{
	if (shape == s->cursor_shape && s->cursor_img) return;
	int hx = 0, hy = 0; ws_surface *img = ws_cursor_shape_image(shape, &hx, &hy);
	ws_server_set_cursor_image(s, img, hx, hy);                      /* NULL: the default arrow */
	ws_surface_free(img);
	s->cursor_shape = img ? shape : 0;
	s->cursor_win = s->cursor_shape ? ws_find_window(s, s->cx, s->cy) : 0;
}

void ws_server_set_cursor_image(ws_server *s, const ws_surface *img, int hx, int hy)
{
	ws_surface_free(s->cursor_img); s->cursor_img = NULL;
	if (img && img->px) {
		s->cursor_img = ws_surface_new(img->w, img->h);
		if (s->cursor_img) {
			for (int y = 0; y < img->h; y++) memcpy(s->cursor_img->px + (size_t)y * s->cursor_img->stride, img->px + (size_t)y * img->stride, (size_t)img->w * 4);
			s->cursor_hx = hx; s->cursor_hy = hy;
		}
	}
	s->cursor_serial++;                                              /* a NULL image falls back to the default arrow on the next query */
}

/* software path: blend the cursor image onto a finished frame */
/* bilinear scaling of premultiplied BGRA */
static ws_surface *scale_surface(const ws_surface *src, float k)
{
	int nw = (int)(src->w * k + 0.5f), nh = (int)(src->h * k + 0.5f);
	if (nw < 1 || nh < 1 || nw > 512 || nh > 512) return NULL;
	ws_surface *d = ws_surface_new(nw, nh); if (!d) return NULL;
	for (int y = 0; y < nh; y++) {
		float fy = (y + 0.5f) / k - 0.5f; int y0 = (int)floorf(fy); float ty = fy - y0; int y1 = y0 + 1; if (y0 < 0) y0 = 0; if (y1 < 0) y1 = 0; if (y0 >= src->h) y0 = src->h - 1; if (y1 >= src->h) y1 = src->h - 1;
		for (int x = 0; x < nw; x++) {
			float fx = (x + 0.5f) / k - 0.5f; int x0 = (int)floorf(fx); float tx = fx - x0; int x1 = x0 + 1; if (x0 < 0) x0 = 0; if (x1 < 0) x1 = 0; if (x0 >= src->w) x0 = src->w - 1; if (x1 >= src->w) x1 = src->w - 1;
			const uint8_t *p00 = src->px + (size_t)y0 * src->stride + 4 * (size_t)x0, *p10 = src->px + (size_t)y0 * src->stride + 4 * (size_t)x1;
			const uint8_t *p01 = src->px + (size_t)y1 * src->stride + 4 * (size_t)x0, *p11 = src->px + (size_t)y1 * src->stride + 4 * (size_t)x1;
			uint8_t *o = d->px + (size_t)y * d->stride + 4 * (size_t)x;
			for (int c = 0; c < 4; c++) { float v = (p00[c] * (1 - tx) + p10[c] * tx) * (1 - ty) + (p01[c] * (1 - tx) + p11[c] * tx) * ty; o[c] = (uint8_t)(v + 0.5f); }
		}
	}
	return d;
}

void ws_set_cursor_scale(ws_server *s, float k) { if (k > 0 && k < 16 && k != s->cursor_scale) { s->cursor_scale = k; s->cursor_serial++; } }

void ws_server_overdraw(ws_server *s, ws_rect r);
static void draw_cursor(ws_server *s, ws_surface *scr)
{
	int hx, hy;
	const ws_surface *img = ws_cursor_image(s, &hx, &hy);
	if (!img) return;
	float k = (s->cursor_scale > 0 ? s->cursor_scale : 1.0f) * sh_scale;
	if (k != 1.0f) {
		if (!s->cursor_scaled || s->cursor_scaled_src != img || s->cursor_scaled_for != k) { ws_surface_free(s->cursor_scaled); s->cursor_scaled = scale_surface(img, k); s->cursor_scaled_src = img; s->cursor_scaled_for = k; }
		if (s->cursor_scaled) { img = s->cursor_scaled; hx = (int)(hx * k + 0.5f); hy = (int)(hy * k + 0.5f); }
	}
	ws_rect all = { 0, 0, scr->w, scr->h };
	s->comp->over(s->comp, scr, s->cx - hx, s->cy - hy, img, 1.0f, all);
	if (scr == s->dm_screen) ws_server_overdraw(s, (ws_rect){ s->cx - hx, s->cy - hy, img->w, img->h });       /* the next frame composes this place again */
}

/* The luminance (0 dark .. 1 light) of the two outermost rows and columns of a window's pixels (premultiplied BGRA), sampled: what the "ContentAware" rim of a window's shadow (com.apple.WindowShadowContentAwareActive, set by AppKit) looks at.  Measured on the Mac (FINDER-GLASS.md, window chrome): the 1 px ring just outside a window is 94 % black around a dark window (edge luminance 0.16) and 19 % around a light one (0.99); the inner white rim is 0.2 to 0.3 in both. */
static float edge_luma(const ws_surface *sf, const ws_surface *under)
{
	/* a glass window keeps what lies below its first glass in 'under' (same size): the edge of the window is often only there */
#define EL_PIX(q0, qs) { const uint8_t *q = (q0); if (q[3] < 200 && under && under->px && under->w == sf->w && under->h == sf->h) q = under->px + ((q0) - sf->px) / (ptrdiff_t)sf->stride * under->stride + (((q0) - sf->px) % (ptrdiff_t)sf->stride); if (q[3] < 200) continue; sum += (0.0722 * q[0] + 0.7152 * q[1] + 0.2126 * q[2]) / q[3]; n++; }
	if (!sf || !sf->px || sf->w < 8 || sf->h < 8) return -1.0f;
	double sum = 0; int n = 0;
	for (int d = 0; d < 2; d++) {
		for (int x = 16; x < sf->w - 16; x += 7) for (int side = 0; side < 2; side++) EL_PIX(sf->px + (size_t)(side ? sf->h - 1 - d : d) * sf->stride + (size_t)x * 4, 0)
		for (int y = 16; y < sf->h - 16; y += 7) for (int side = 0; side < 2; side++) EL_PIX(sf->px + (size_t)y * sf->stride + (size_t)(side ? sf->w - 1 - d : d) * 4, 0)
	}
	return n ? (float)(sum / n) : -1.0f;
#undef EL_PIX
}

static void ensure_shadow(ws_server *s, window *w, int active)
{
	(void)s;
	int lkey = 0;
	ws_shadow_params p = ws_shadow_defaults(active);
	if (w->shadow_on == 2) p = (ws_shadow_params){ 8.0f, 0.285f, 2.0f, 0.87f, 1.0f, 0.0f, 1.0f, 0 };       /* the shadow of a menu, measured on the Mac over a white backdrop: 11 % of darkness 2 px outside the edge falling to 1 % at 16 px (sigma 8, fitted), weaker above than at the sides (offset 2), a 1 px dark ring (33 of 255) at the edge */
	active = w->shadow_on == 2 ? 2 + (active ? 1 : 0) : active;       /* the cache key tells the menu style from the window's */
	if (w->shadow_on != 2 && w->has_over) {                       /* what the client asked for with SetWindowShadowProperties wins over the defaults */
		const float *o = w->shadow_over[active ? 0 : 1];
		if (o[0] >= 0) p.stdev = o[0];
		if (o[1] >= 0) p.density = o[1];
		if (o[2] >= 0) p.vertical_offset = o[2];
		if (o[3] >= 0) p.rim_density = o[3];
		if (o[4] >= 0) p.inner_rim_density = o[4];
		{		/* content aware: the ring follows the window's edge luminance (see edge_luma), quantised so that the cached shadow is rebuilt only when it changes by a step */
			const ws_surface *px = (w->content && w->committed) ? (w->front ? w->front : w->content) : w->backing;
			float L = edge_luma(px, w->has_under ? w->under : NULL);
			if (L >= 0) {
				lkey = 1 + (int)(L * 6.0f + 0.5f); L = (lkey - 1) / 6.0f;
				float rr = p.rim_density / 0.6f * (1.08f - 0.9f * L);
				p.rim_density = rr < 0 ? 0 : rr > 0.97f ? 0.97f : rr;
				p.inner_rim_density *= 2.5f;
			}
		}
	}
	int cr = EFF_CR(w);
	active += lkey << 4;
	if (!w->shadow || w->shadow_for_active != active || w->shadow_w != w->frame.w || w->shadow_h != w->frame.h || w->shadow_cr_built != cr) {
		ws_surface_free(w->shadow);
		w->shadow = ws_shadow_make(w->frame.w, w->frame.h, cr, &p, &w->shadow_pad);
		w->shadow_gen++;
		w->shadow_cr_built = cr;
		w->shadow_for_active = active; w->shadow_w = w->frame.w; w->shadow_h = w->frame.h;
	}
}

static void draw_shadow(ws_server *s, window *w, ws_surface *screen, int active, ws_rect clip)
{
	ensure_shadow(s, w, active);
	if (!w->shadow) return;
	s->comp->over(s->comp, screen, w->frame.x - w->shadow_pad, w->frame.y - w->shadow_pad, w->shadow, EFFA(w), clip);
}

void ws_window_damage(ws_server *s, ws_wid id, const ws_rect *r)
{
	window *w = get(s, id);
	if (!w) return;
	bump(s);
	if (!r) { w->full_dmg = 1; return; }
	int x0 = r->x < 0 ? 0 : r->x, y0 = r->y < 0 ? 0 : r->y;                  /* clip to the window */
	int x1 = r->x + r->w > w->frame.w ? w->frame.w : r->x + r->w, y1 = r->y + r->h > w->frame.h ? w->frame.h : r->y + r->h;
	if (x1 <= x0 || y1 <= y0) return;
	if (!w->has_dmg) { w->dmg = (ws_rect){ x0, y0, x1 - x0, y1 - y0 }; w->has_dmg = 1; return; }
	int ax1 = w->dmg.x + w->dmg.w, ay1 = w->dmg.y + w->dmg.h;
	if (x0 < w->dmg.x) w->dmg.x = x0;
	if (y0 < w->dmg.y) w->dmg.y = y0;
	w->dmg.w = (x1 > ax1 ? x1 : ax1) - w->dmg.x; w->dmg.h = (y1 > ay1 ? y1 : ay1) - w->dmg.y;
}

void ws_server_clear_damage(ws_server *s) { for (size_t i = 0; i < s->n; i++) { s->win[i].has_dmg = 0; s->win[i].full_dmg = 0; } }
/* the chameleon colour of the render contexts (CARenderContextSetChameleonColor: the tint a CAChameleonLayer paints, "desktop tinting" of the windows): the mean colour of the desktop picture,
 * sampled every 8th pixel.  Measured on the Mac: the mean of the clouds picture under the Finder window, 151 / 150 / 154, at a layer opacity of 0.1 over the fill 30 gives its window background 42 / 41 / 42. */
int ws_server_chameleon_color(ws_server *s, float rgb[3])
{
	static struct timespec last; static float cache[3]; static int have, valid;		/* the mean is looked at again at most four times a second: the painter asks at every frame for every context with a chameleon layer */
	struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
	if (valid && (now.tv_sec - last.tv_sec) * 1000 + (now.tv_nsec - last.tv_nsec) / 1000000 < 250) { if (have) memcpy(rgb, cache, sizeof cache); return have; }
	last = now; valid = 1; have = 0;
	for (size_t i = s->n; i-- > 0;) {
		window *w = &s->win[i];
		if (!WS_DESKTOP_PICTURE_LEVEL(w->level) || !w->on_screen || !w->backing || !w->backing->px || w->backing->w < 16 || w->backing->h < 16) continue;
		const ws_surface *b = w->backing; double sum[3] = { 0, 0, 0 }; long n = 0;
		for (int y = 4; y < b->h; y += 8) for (int x = 4; x < b->w; x += 8) { const uint8_t *q = (const uint8_t *)b->px + (size_t)y * b->stride + x * 4; if (q[3] == 0) continue; sum[0] += q[2] * 255.0 / q[3]; sum[1] += q[1] * 255.0 / q[3]; sum[2] += q[0] * 255.0 / q[3]; n++; }
		if (n < 16) continue;
		for (int k = 0; k < 3; k++) cache[k] = rgb[k] = (float)(sum[k] / n / 255.0);
		have = 1; return 1;
	}
	return 0;
}
void ws_server_desktop_color(ws_server *s, float rgb[3]) { (void)s; rgb[0] = rgb[1] = rgb[2] = 37.0f / 255.0f; }
void ws_draw_cursor(ws_server *s, ws_surface *screen) { if (ws_cursor_visible(s)) draw_cursor(s, screen); }

/* the desktop picture for the GL compositor: a copy with the scrim of the menu bar applied to its top rows (the scrim is in the pixels, not in the window shader: a branch in that shader changed how the
 * glass of the windows above it is drawn on the VM's GL, 2026-12-04).  The copy follows the damage of the picture. */
static void scrim_row(uint8_t *d, const uint8_t *src, int w, int y)
{
	memcpy(d, src, (size_t)w * 4);
	if (y >= WS_SCRIM_HEIGHT) return;
	for (int x = 0; x < w; x++, d += 4) {
		float l = (d[0] + d[1] + d[2]) * (1.0f / 765.0f), a = ws_menubar_scrim((float)y, l) * 255.0f;
		if (a <= 0) continue;
		for (int k = 0; k < 3; k++) { float v = d[k] - a + 0.5f; d[k] = v < 0 ? 0 : (uint8_t)v; }
	}
}
static void scrim_copy(window *w, ws_visit *vis)
{
	const ws_surface *src = vis->pixels;
	int fresh = !w->scrim_px || w->scrim_px->w != src->w || w->scrim_px->h != src->h;
	int r0 = 0, r1 = src->h;
	if (fresh) { ws_surface_free(w->scrim_px); w->scrim_px = ws_surface_new(src->w, src->h); if (!w->scrim_px) return; }
	else if (!w->full_dmg) { if (!w->has_dmg) goto done; r0 = w->dmg.y < 0 ? 0 : w->dmg.y; r1 = w->dmg.y + w->dmg.h > src->h ? src->h : w->dmg.y + w->dmg.h; }
	for (int y = r0; y < r1; y++) scrim_row(w->scrim_px->px + (size_t)y * w->scrim_px->stride, src->px + (size_t)y * src->stride, src->w, w->frame.y + y);
done:
	vis->pixels = w->scrim_px; vis->buffer_id = 0;
	if (fresh) vis->full_damage = 1;
}

void ws_server_walk(ws_server *s, ws_visit_fn fn, void *ctx)
{
	window **v = malloc((s->n + 1) * sizeof *v);
	if (!v) return;
	ws_wid act = ws_active_window(s);
	size_t n = sorted(s, v);
	for (size_t i = 0; i < n; i++) {
		window *w = v[i];
		if (w->shadow_on) ensure_shadow(s, w, WIN_ACTIVE(w, act));
		ws_visit vis;
		memset(&vis, 0, sizeof vis);
		vis.id = w->id; vis.frame = w->frame; vis.alpha = EFFV(s, w); vis.corner_radius = EFF_CR(w); vis.no_stroke = w->has_over; vis.level = w->level; vis.blur_radius = w->blur_radius; vis.active = WIN_ACTIVE(w, act);
		vis.pixels = (w->content && w->committed) ? (w->front ? w->front : w->content) : w->backing;
		vis.buffer_id = (w->content && w->committed) ? w->content_id : 0;
		if (w->shadow_on && w->shadow && !w->mesh) {
			vis.shadow = w->shadow; vis.shadow_x = w->frame.x - w->shadow_pad; vis.shadow_y = w->frame.y - w->shadow_pad; vis.shadow_gen = w->shadow_gen;
		}
		vis.glass = w->nglass ? w->glass : NULL; vis.nglass = w->nglass;
		vis.under = w->has_under ? w->under : NULL; vis.has_under = w->has_under;
		vis.brightness = w->brightness; vis.mesh = w->mesh; vis.mcols = w->mcols; vis.mrows = w->mrows;
		vis.invert = w->filter == 2; vis.has_xf = w->has_xf; memcpy(vis.xf, w->xf, sizeof vis.xf);
		vis.damage = w->dmg; vis.has_damage = w->has_dmg; vis.full_damage = w->full_dmg;
		if (WS_DESKTOP_PICTURE_LEVEL(w->level) && w->alpha >= 1.0f && !w->mesh && !w->has_xf && vis.pixels && vis.pixels->px && vis.pixels->h > 0) scrim_copy(w, &vis);
		fn(ctx, &vis);
	}
	free(v);
}

/* the scrim of the menu bar on the desktop picture just drawn (ws_menubar_scrim): rows 0..WS_SCRIM_HEIGHT of the part of the picture that lies in the clip */
static void menubar_scrim(ws_surface *screen, ws_rect fr, ws_rect clip)
{
	int x0 = fr.x > clip.x ? fr.x : clip.x, x1 = fr.x + fr.w < clip.x + clip.w ? fr.x + fr.w : clip.x + clip.w, y1 = fr.y + fr.h < clip.y + clip.h ? fr.y + fr.h : clip.y + clip.h;
	int y0 = fr.y > clip.y ? fr.y : clip.y;
	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 > screen->w) x1 = screen->w;
	if (y1 > WS_SCRIM_HEIGHT) y1 = WS_SCRIM_HEIGHT;
	for (int y = y0; y < y1; y++) {
		uint8_t *p = screen->px + (size_t)y * screen->stride + (size_t)x0 * 4;
		for (int x = x0; x < x1; x++, p += 4) {
			float l = (p[0] + p[1] + p[2]) * (1.0f / 765.0f), a = ws_menubar_scrim((float)y, l) * 255.0f;
			if (a <= 0) continue;
			for (int k = 0; k < 3; k++) { float v = p[k] - a + 0.5f; p[k] = v < 0 ? 0 : (uint8_t)v; }
		}
	}
}

/* a copy of the window's pixels with the four corners cut to a circle of radius r (anti-aliased by exact-ish coverage); NULL when nothing to cut */
static ws_surface *round_corners(const ws_surface *src, int r)
{
	if (r <= 0 || !src || !src->px || src->w < 2 * r || src->h < 2 * r) return NULL;
	ws_surface *o = ws_surface_new(src->w, src->h); if (!o) return NULL;
	for (int y = 0; y < src->h; y++) memcpy(o->px + (size_t)y * o->stride, src->px + (size_t)y * src->stride, (size_t)src->w * 4);
	for (int cy = 0; cy < r; cy++)
		for (int cx = 0; cx < r; cx++) {
			float dx = (float)r - (cx + 0.5f), dy = (float)r - (cy + 0.5f);
			float d = sqrtf(dx * dx + dy * dy) - (float)r;                      /* signed distance to the arc, > 0 outside */
			float cov = 0.5f - d; cov = cov < 0 ? 0 : cov > 1 ? 1 : cov;
			if (cov >= 1.0f) continue;
			int xs[2] = { cx, src->w - 1 - cx }, ys[2] = { cy, src->h - 1 - cy };
			for (int a = 0; a < 2; a++) for (int b = 0; b < 2; b++) {
				uint8_t *p = o->px + (size_t)ys[b] * o->stride + (size_t)xs[a] * 4;
				for (int k = 0; k < 4; k++) p[k] = (uint8_t)(p[k] * cov + 0.5f);
			}
		}
	return o;
}

/* a window that has just grown while its client has not drawn the new size yet: the new strip shows the nearest edge of what is there (not the desktop), so that a resize does not flash */
static ws_surface *grow_edge(const ws_surface *src, int w, int h)
{
	ws_surface *o = ws_surface_new(w, h); if (!o) return NULL;
	for (int y = 0; y < h; y++) {
		int sy = y < src->h ? y : src->h - 1; const uint8_t *sp = src->px + (size_t)sy * src->stride; uint8_t *dp = o->px + (size_t)y * o->stride;
		int cw = src->w < w ? src->w : w; memcpy(dp, sp, (size_t)cw * 4);
		for (int x = cw; x < w; x++) memcpy(dp + (size_t)x * 4, sp + (size_t)(src->w - 1) * 4, 4);
	}
	return o;
}

#include "splash_pear.inc"
void ws_server_set_splash(ws_server *s, int on) { (void)s; g_splash = on; splash_t0 = mono_now(); }
void ws_server_set_shutdown_splash(ws_server *s, int on) { g_shutdown_splash = on; if (on) { g_splash = 1; s->cursor_visible = 0; } bump(s); }       /* the machine is going down: the pear alone, over everything, until the power goes */
static int g_night; static uint8_t night_g[256], night_b[256];
static float zoom_scale_v = 1.0f;
void ws_server_set_night_shift(ws_server *s, int pct) { if (pct < 0) pct = 0; if (pct > 100) pct = 100; g_night = pct; for (int i = 0; i < 256; i++) { night_g[i] = (uint8_t)(i * (1.0 - 0.20 * pct / 100.0) + 0.5); night_b[i] = (uint8_t)(i * (1.0 - 0.50 * pct / 100.0) + 0.5); } bump(s); }
int ws_server_shutdown_splash(void) { return g_shutdown_splash; }
/* the boot screen: black with the pear of pearOS in the middle, shown while no window of the desktop picture's level (the Finder's desktop) is on the screen yet */
static void draw_splash(ws_surface *screen)
{
	for (int y = 0; y < screen->h; y++) memset(screen->px + (size_t)y * screen->stride, 0, (size_t)screen->w * 4);
	for (int y = 0; y < screen->h; y++) { uint32_t *p = (uint32_t *)(screen->px + (size_t)y * screen->stride); for (int x = 0; x < screen->w; x++) p[x] = 0xff000000u; }
	int ox = (screen->w - (int)pear_w) / 2, oy = (screen->h - (int)pear_h) / 2;       /* exactly where loader.efi and the kernel's vt(4) draw it (pearOS-bsd/base): the three screens are one picture */
	if (!g_shutdown_splash) {       /* the progress bar (not on the way down), where boot.efi and xnu have it: 234 x 6 (x 2 from 2560 wide), its middle at 94 % of the height minus 34 points.  loader.efi and the kernel fill the first half; the rest is ours and runs with the time since the window server started (the real progress of the desktop is not known to it): fast at first, never quite full */
		double t = mono_now() - splash_t0; double p = 1.0 - exp(-t / 7.0); if (p > 0.96) p = 0.96;
		int s = screen->w >= 2560 ? 2 : 1, bw = 234 * s, bh = 6 * s, bx = (screen->w - bw) / 2, by = screen->h * 94 / 100 - 34 * s - bh / 2, fill = (int)(bw * (0.5 + p / 2));
		for (int yy = 0; yy < bh; yy++) for (int xx = 0; xx < bw; xx++) {
			int cx = bx + xx, cy = by + yy; if (cx < 0 || cy < 0 || cx >= screen->w || cy >= screen->h) continue;
			double rx = xx < bh / 2 ? bh / 2 - xx : xx >= bw - bh / 2 ? xx - (bw - bh / 2 - 1) : 0, ry = yy - (bh - 1) / 2.0; if (rx > 0 && rx * rx + ry * ry > (bh / 2.0) * (bh / 2.0)) continue;       /* rounded ends */
			unsigned v = xx < fill ? 212 : 38; *(uint32_t *)(screen->px + (size_t)cy * screen->stride + (size_t)cx * 4) = 0xff000000u | v << 16 | v << 8 | v;
		}
	}
	for (unsigned y = 0; y < pear_h; y++) for (unsigned x = 0; x < pear_w; x++) { int dx = ox + (int)x, dy = oy + (int)y; if (dx < 0 || dy < 0 || dx >= screen->w || dy >= screen->h) continue; unsigned a = pear_a[y * pear_w + x]; *(uint32_t *)(screen->px + (size_t)dy * screen->stride + (size_t)dx * 4) = 0xff000000u | a << 16 | a << 8 | a; }
}
static void apply_zoom(ws_surface *screen);
static ws_rect r_union(ws_rect a, ws_rect b)
{
	if (a.w <= 0 || a.h <= 0) return b;
	if (b.w <= 0 || b.h <= 0) return a;
	int x0 = a.x < b.x ? a.x : b.x, y0 = a.y < b.y ? a.y : b.y, x1 = a.x + a.w > b.x + b.w ? a.x + a.w : b.x + b.w, y1 = a.y + a.h > b.y + b.h ? a.y + a.h : b.y + b.h;
	return (ws_rect){ x0, y0, x1 - x0, y1 - y0 };
}
static ws_rect r_clip(ws_rect a, int W, int H)
{
	int x0 = a.x < 0 ? 0 : a.x, y0 = a.y < 0 ? 0 : a.y, x1 = a.x + a.w > W ? W : a.x + a.w, y1 = a.y + a.h > H ? H : a.y + a.h;
	if (x1 <= x0 || y1 <= y0) return (ws_rect){ 0, 0, 0, 0 };
	return (ws_rect){ x0, y0, x1 - x0, y1 - y0 };
}
static int r_meet(ws_rect a, ws_rect b) { return a.w > 0 && a.h > 0 && b.w > 0 && b.h > 0 && a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h; }
static uint64_t fnv(uint64_t h, const void *p, size_t n) { const uint8_t *b = p; while (n--) { h ^= *b++; h *= 1099511628211ULL; } return h; }
static int dm_off(void) { static int off = -1; if (off < 0) off = getenv("WSD_FULL_COMPOSE") != NULL; return off; }

/* a hash of everything that decides how a window looks on the screen except the pixels of its content (their changes arrive as damage) */
static uint64_t win_hash(ws_server *s, const window *w, size_t idx, int is_act)
{
	struct { float shadow_dens; ws_rect fr; int level, filter, has_xf, ngclip, nglass, shadow_on, shadow_cr, corner_radius, appearance, blur_radius, blur_flag, committed, nshape, idx, is_act, has_mesh;
	         float alpha, sys_alpha, brightness, resolution, blur_amount, xf[6]; uint32_t content_id; const void *content, *front, *backing; } k;
	memset(&k, 0, sizeof k);
	k.fr = w->frame; k.level = w->level; k.filter = w->filter; k.has_xf = w->has_xf; k.ngclip = w->ngclip; k.nglass = w->nglass; k.shadow_on = w->shadow_on; k.shadow_cr = w->shadow_cr; k.shadow_dens = 0; if (w->has_over) for (int i = 0; i < 2; i++) for (int q = 0; q < WS_SHADOW_OVER; q++) k.shadow_dens += w->shadow_over[i][q] * (float)(q + 1 + 7 * i);
	k.corner_radius = win_cr(s, w); k.appearance = w->appearance; k.blur_radius = w->blur_radius; k.blur_flag = w->blur_flag; k.committed = w->committed;
	k.nshape = w->nshape; k.idx = (int)idx; k.is_act = is_act; k.has_mesh = w->mesh != NULL; k.alpha = w->alpha * (w->afollow ? eff_follow(s, w) : 1.0f); k.sys_alpha = w->sys_alpha; k.brightness = w->brightness; k.resolution = w->resolution;
	k.blur_amount = w->blur_amount; memcpy(k.xf, w->xf, sizeof k.xf); k.content_id = w->content_id; k.content = w->content; k.front = w->front; k.backing = w->backing;
	uint64_t h = fnv(1469598103934665603ULL, &k, sizeof k);
	if (w->nglass > 0) h = fnv(h, w->glass, (size_t)w->nglass * sizeof w->glass[0]);
	if (w->ngclip > 0) h = fnv(h, w->gclip, (size_t)w->ngclip * sizeof w->gclip[0]);
	if (w->nshape > 0 && w->shape) h = fnv(h, w->shape, (size_t)w->nshape * sizeof w->shape[0]);
	return h;
}
/* where the window can put pixels: its frame, its shadow, and the margin an effect reads around it (a blur, the lens of the glass); the whole screen for a warped or transformed window */
static ws_rect win_footprint(ws_server *s, window *w, int is_act)
{
	if (w->mesh || w->has_xf) return (ws_rect){ 0, 0, s->w, s->h };
	int pad = 0;
	if (w->shadow_on) { ensure_shadow(s, w, is_act); pad = w->shadow ? w->shadow_pad : 96; }
	if (w->nglass > 0 && pad < 96) pad = 96;
	if (w->blur_radius > 0) { int m = (int)ceilf(3.0f * ws_blur_sigma(w->blur_radius)) + 2; if (m > pad) pad = m; }
	return r_clip((ws_rect){ w->frame.x - pad, w->frame.y - pad, w->frame.w + 2 * pad, w->frame.h + 2 * pad }, s->w, s->h);
}
static int full_frame(ws_rect a, ws_rect scr) { return a.x == scr.x && a.y == scr.y && a.w == scr.w && a.h == scr.h; }
static int has_fx(const window *w) { return w->nglass > 0 || w->blur_radius > 0; }

/* what the last frame changed on the surface (the pointer and the overlay included): 1 and the rectangle, or 0 when the whole surface has to be copied */
int ws_server_present_rect(const ws_server *s, ws_rect *r)
{
	if (s->present_full) return 0;
	*r = s->present; return 1;
}
/* pixels put on the surface after the composition (the software pointer, the frame-rate overlay): the next frame composes them again, a backend copies them now */
void ws_server_overdraw(ws_server *s, ws_rect r)
{
	r = r_clip(r, s->w, s->h); if (r.w <= 0) return;
	s->od = s->has_od ? r_union(s->od, r) : r; s->has_od = 1;
	s->present = r_union(s->present, r);
}
void ws_server_force_full(ws_server *s) { s->dm_valid = 0; s->present_full = 1; s->has_od = 0; }

static void compose_impl(ws_server *s, ws_surface *screen, int reference);
void ws_compose_scene(ws_server *s, ws_surface *screen) { compose_impl(s, screen, 0); }
void ws_compose_scene_full(ws_server *s, ws_surface *screen) { compose_impl(s, screen, 1); }       /* every pixel, no tracking: the reference the damage path is tested against */

/* What has to be composed again on a surface that holds the last frame composed on it: one rectangle (a window that moved or was redrawn, its shadow, what an effect reads around it, the pointer).
 * Everything else is the full frame: another surface, a changed screen-wide setting, a warped / transformed window, the boot screen, a fade, a zoom. WSD_FULL_COMPOSE=1 turns this off.
 * 0: nothing changed (the damage is cleared).  1: compose fd->all; frame_done() afterwards remembers how every window looked. */
struct frame_damage { ws_rect all; dsnap *cur; uint64_t gsig; int animated; };
static int frame_damage(ws_server *s, ws_surface *screen, int reference, window **v, size_t n, ws_wid act, struct frame_damage *out)
{
	ws_rect scr = { 0, 0, screen->w, screen->h }, all = scr;
	dsnap *cur = NULL; int track = !reference && !dm_off() && screen->w == s->w && screen->h == s->h;
	int animated = g_splash || s->fade.on || zoom_scale_v > 1.0f;
	int full = !track || s->dm_screen != screen || !s->dm_valid || g_splash || s->fade.on || zoom_scale_v > 1.0f;
	uint64_t gsig = 0;
	if (track) {
		struct { int night, gon, w, h; } g = { g_night, s->gamma_on, screen->w, screen->h };
		gsig = fnv(1469598103934665603ULL, &g, sizeof g); if (s->gamma_on) gsig = fnv(gsig, s->gamma, sizeof s->gamma);
		if (gsig != s->dm_gsig) full = 1;
		cur = malloc((n + 1) * sizeof *cur);
		if (!cur) { track = 0; full = 1; }
	}
	if (track) {
		for (size_t i = 0; i < n; i++) {
			int ia = WIN_ACTIVE(v[i], act);
			cur[i].id = v[i]->id; cur[i].h = win_hash(s, v[i], i, ia); cur[i].f = win_footprint(s, v[i], ia);
			if (v[i]->mesh || v[i]->has_xf) full = 1;
		}
		if (!full) {
			ws_rect D = { 0, 0, 0, 0 };
			for (size_t k = 0; k < s->dm_n; k++) {                              /* what was there and is gone or different */
				size_t i = 0; while (i < n && cur[i].id != s->dm_snap[k].id) i++;
				if (i == n || cur[i].h != s->dm_snap[k].h) D = r_union(D, s->dm_snap[k].f);
			}
			for (size_t i = 0; i < n; i++) {                                    /* what is new or different, and what its content redrew */
				size_t k = 0; while (k < s->dm_n && s->dm_snap[k].id != cur[i].id) k++;
				if (k == s->dm_n || s->dm_snap[k].h != cur[i].h) D = r_union(D, cur[i].f);
				if (v[i]->full_dmg) D = r_union(D, cur[i].f);
				else if (v[i]->has_dmg) D = r_union(D, r_clip((ws_rect){ v[i]->frame.x + v[i]->dmg.x, v[i]->frame.y + v[i]->dmg.y, v[i]->dmg.w, v[i]->dmg.h }, screen->w, screen->h));
			}
			if (s->has_od) D = r_union(D, s->od);
			D = r_clip(D, screen->w, screen->h);
			for (int again = 1; again && D.w > 0;) {                            /* an effect that meets the damage is composed whole (it reads the backdrop around it); that may reach another one */
				again = 0;
				for (size_t i = 0; i < n; i++) if (has_fx(v[i]) && r_meet(cur[i].f, D)) { ws_rect u = r_union(D, cur[i].f); if (u.x != D.x || u.y != D.y || u.w != D.w || u.h != D.h) { D = u; again = 1; } }
			}
			if (D.w <= 0) {                                                     /* nothing changed */
				s->has_od = 0; s->present = (ws_rect){ 0, 0, 0, 0 }; s->present_full = 0;
				ws_server_clear_damage(s); out->cur = cur; return 0;
			}
			if ((long)D.w * D.h * 10 >= (long)scr.w * scr.h * 6) D = scr;
			all = D;
		}
	}
	*out = (struct frame_damage){ all, cur, gsig, animated };
	return 1;
}
static void frame_done(ws_server *s, ws_surface *screen, const struct frame_damage *fd, size_t n)
{
	ws_rect scr = { 0, 0, screen->w, screen->h };
	if (fd->cur) {                                                              /* the surface now holds this frame: remember how every window looked */
		free(s->dm_snap); s->dm_snap = fd->cur; s->dm_n = n; s->dm_screen = screen; s->dm_gsig = fd->gsig; s->dm_valid = !fd->animated;
		s->has_od = 0; s->present = fd->all; s->present_full = full_frame(fd->all, scr);
		ws_server_clear_damage(s);
	} else { s->dm_valid = 0; s->has_od = 0; s->present_full = 1; }
}

/* A compositor that does not draw with compose_impl (compositor_metal.m) shares its damage tracking.  plain: the frame is made of the windows that ws_server_walk shows and nothing else (no boot screen,
 * fade, zoom, Night Shift, gamma table or global clip): NULL, else what else there is.  begin: 0 nothing changed, 1 draw *r; end after that (r may have grown).  A begin without end leaves the damage for the next frame. */
const char *ws_server_plain(const ws_server *s)
{
	if (g_shutdown_splash) return "the shutdown screen";
	if (g_splash) {		/* the boot screen is drawn below every window until the desktop is there: a desktop picture over the whole screen hides it */
		int desk = 0;
		for (size_t i = 0; i < s->n; i++) {
			const window *w = &s->win[i];
			if (w->on_screen && (w->level == -2147483603 || (WS_DESKTOP_PICTURE_LEVEL(w->level) && w->alpha >= 1.0f && w->frame.x <= 0 && w->frame.y <= 0 && w->frame.w >= s->w && w->frame.h >= s->h))) desk = 1;
		}
		if (!desk) return "the boot screen";
	}
	if (s->fade.on) return "a display fade";
	if (s->gamma_on) for (int c = 0; c < 3; c++) for (int i = 0; i < 256; i++) if (s->gamma[c][i] != i) return "a gamma table";
	if (g_night > 0) return "Night Shift";
	if (zoom_scale_v > 1.0f) return "screen zoom";
	for (size_t i = 0; i < s->n; i++) if (s->win[i].on_screen && s->win[i].ngclip) return "a global clip shape";
	return NULL;
}
static struct frame_damage pending; static size_t pending_n;
int ws_server_frame_begin(ws_server *s, ws_surface *screen, ws_rect *r)
{
	window **v = malloc((s->n + 1) * sizeof *v);
	if (!v) return 0;
	ws_wid act = ws_active_window(s);
	size_t n = sorted(s, v);
	free(pending.cur); memset(&pending, 0, sizeof pending);
	int any = frame_damage(s, screen, 0, v, n, act, &pending);
	if (!any) { free(pending.cur); pending.cur = NULL; } else { pending_n = n; *r = pending.all; }
	free(v);
	return any;
}
void ws_server_frame_end(ws_server *s, ws_surface *screen, ws_rect r)
{
	pending.all = r;
	frame_done(s, screen, &pending, pending_n);
	pending.cur = NULL;
}

static void compose_impl(ws_server *s, ws_surface *screen, int reference)

{
	window **v = malloc((s->n + 1) * sizeof *v);
	if (!v) return;
	ws_rect scr = { 0, 0, screen->w, screen->h }, all = scr;
	ws_wid act = ws_active_window(s);
	size_t n = sorted(s, v);
	struct frame_damage fd;
	if (!frame_damage(s, screen, reference, v, n, act, &fd)) { free(fd.cur); free(v); return; }	/* nothing changed */
	all = fd.all;
	dsnap *cur = fd.cur;
	uint64_t gsig = fd.gsig; int animated = fd.animated;
	s->comp->fill(s->comp, screen, all, 37.0f / 255.0f, 37.0f / 255.0f, 37.0f / 255.0f, 1.0f);   /* desktop: #252525 */
	if (g_splash) { int desk = 0; for (size_t i = 0; i < n; i++) if (v[i]->level == -2147483603) desk = 1; if (g_shutdown_splash) { desk = 0; n = 0; } g_splash_visible = !desk; if (!desk) { if (s->comp->flush) s->comp->flush(s->comp); { double c0 = mono_now(); draw_splash(screen); splash_cost = mono_now() - c0; } } }
	for (size_t i = 0; i < n; i++) {
		if (getenv("WS_GLASS_DEBUG") && v[i]->nglass > 0) { static int dq; if (dq++ < 60) fprintf(stderr, "compose: window %u nglass %d meets %d\n", (unsigned)v[i]->id, v[i]->nglass, !cur || full_frame(all, scr) || r_meet(cur[i].f, all)); }
		if (cur && !full_frame(all, scr) && !r_meet(cur[i].f, all)) continue;       /* nothing of this window (shadow and effect margin included) lies in the damage */
		if (v[i]->mesh) {}       /* a window drawn through its mesh (the genie): its blur / glass stays out, else the backdrop of the unwarped rectangle stayed blurred (a blur spot) and every frame paid for it */
		else if (v[i]->nglass > 0) {                                               /* the glass material (the Dock's bar, the menu bar, glass views): the window's shapes melt into one */
			ws_surface *pre = NULL;
			/* a window moved by its transform (WindowManager's "click wallpaper to reveal desktop" slides it with SetWindowTransform): its glass and the content below it travel with the picture; drawn at the
			 * frame they stayed behind as a ghost of the window (white content with the icons, empty glass shapes).  A translation moves them; any other transform (a zoom) leaves out the glass and
			 * draws the content below through the transform. */
			float gtx = 0, gty = 0; int gxf = v[i]->has_xf;
			if (gxf && fabsf(v[i]->xf[0] - 1) < 1e-3f && fabsf(v[i]->xf[3] - 1) < 1e-3f && fabsf(v[i]->xf[1]) < 1e-3f && fabsf(v[i]->xf[2]) < 1e-3f) { gtx = v[i]->xf[4]; gty = v[i]->xf[5]; gxf = 0; }
			int gfx = (int)floorf(v[i]->frame.x + gtx + 0.5f), gfy = (int)floorf(v[i]->frame.y + gty + 0.5f);
			if (v[i]->has_under && v[i]->under) {	/* the content below the glass first: the glass reads it */
				int sb = 0; for (int q = 0; q < v[i]->nglass; q++) if (v[i]->glass[q].src_blur > 0) sb = 1;
				if (sb && (pre = ws_surface_new(screen->w, screen->h))) for (int y = 0; y < screen->h; y++) memcpy(pre->px + (size_t)y * pre->stride, screen->px + (size_t)y * screen->stride, (size_t)screen->w * 4);	/* the screen before it: a gaussianBlur backdrop blurs only that */
				if (s->comp->flush) s->comp->flush(s->comp);
				{ int ucr = EFF_CR(v[i]); ws_surface *ur = ucr > 0 ? round_corners(v[i]->under, ucr) : NULL;	/* the content below the glass is cut to the window shape too */
				  if (gxf) { int uxo = 0, uyo = 0; ws_surface *xs2 = xform_surface(v[i], ur ? ur : v[i]->under, &uxo, &uyo); if (xs2) { s->comp->over(s->comp, screen, v[i]->frame.x + uxo, v[i]->frame.y + uyo, xs2, EFFV(s, v[i]), all); if (s->comp->flush) s->comp->flush(s->comp); ws_surface_free(xs2); } }
				  else s->comp->over(s->comp, screen, gfx, gfy, ur ? ur : v[i]->under, EFFV(s, v[i]), all);
				  if (ur) { if (s->comp->flush) s->comp->flush(s->comp); ws_surface_free(ur); } }
				if (s->comp->flush) s->comp->flush(s->comp);
				ws_glass_pre = pre; ws_glass_under = v[i]->under; ws_glass_under_x = gfx; ws_glass_under_y = gfy;
			}
			if (s->comp->flush) s->comp->flush(s->comp);
			if (!gxf) ws_glass_regions(screen, v[i]->glass, v[i]->nglass, gfx, gfy);
			ws_glass_pre = NULL; ws_glass_under = NULL; ws_surface_free(pre);
		} else if (v[i]->blur_radius > 0) {                                          /* blur what is behind the window (sigma = radius / 2: an estimate) */
			if (s->comp->flush) s->comp->flush(s->comp);
			float sg = ws_blur_sigma(v[i]->blur_radius); int m = (int)ceilf(3.0f * sg);
			ws_rect bf = v[i]->frame; int bskip = 0;      /* a window moved by its transform (reveal desktop): the blur goes where the picture is; a transform that is not a translation draws no blur */
			if (v[i]->has_xf) { if (fabsf(v[i]->xf[0] - 1) < 1e-3f && fabsf(v[i]->xf[3] - 1) < 1e-3f && fabsf(v[i]->xf[1]) < 1e-3f && fabsf(v[i]->xf[2]) < 1e-3f) { bf.x += (int)floorf(v[i]->xf[4] + 0.5f); bf.y += (int)floorf(v[i]->xf[5] + 0.5f); } else bskip = 1; }
			if (!bskip) ws_blur_region(screen, (ws_rect){ bf.x - m, bf.y - m, bf.w + 2 * m, bf.h + 2 * m }, bf, sg);   /* the backdrop beyond the edges feeds the blur */
		}
		{
			if (v[i]->has_under && v[i]->under && v[i]->nglass <= 0 && !v[i]->mesh) {	/* split at a glass backdrop, but no glass shape: what lies below it is still part of the window */
				int ucr = EFF_CR(v[i]); ws_surface *ur = ucr > 0 ? round_corners(v[i]->under, ucr) : NULL; ws_surface *u = ur ? ur : v[i]->under;
				if (v[i]->has_xf) { int uxo = 0, uyo = 0; ws_surface *ux = xform_surface(v[i], u, &uxo, &uyo); if (ux) { s->comp->over(s->comp, screen, v[i]->frame.x + uxo, v[i]->frame.y + uyo, ux, EFFV(s, v[i]), all); if (s->comp->flush) s->comp->flush(s->comp); ws_surface_free(ux); } }
				else s->comp->over(s->comp, screen, v[i]->frame.x, v[i]->frame.y, u, EFFV(s, v[i]), all);
				if (ur) { if (s->comp->flush) s->comp->flush(s->comp); ws_surface_free(ur); }
			}
			const ws_surface *px = (v[i]->content && v[i]->committed) ? (v[i]->front ? v[i]->front : v[i]->content) : v[i]->backing;
			ws_surface *xs = NULL; int xo = 0, yo = 0;
			ws_surface *inv = NULL;
			if (v[i]->filter == 2 && px && px->px && (inv = ws_surface_new(px->w, px->h))) {      /* CIColorInvert on premultiplied pixels: c' = a - c */
				for (int y = 0; y < px->h; y++) { const uint8_t *sp = px->px + (size_t)y * px->stride; uint8_t *dp = inv->px + (size_t)y * inv->stride; for (int x = 0; x < px->w; x++, sp += 4, dp += 4) { dp[0] = sp[3] - sp[0]; dp[1] = sp[3] - sp[1]; dp[2] = sp[3] - sp[2]; dp[3] = sp[3]; } }
				px = inv;
			}
			ws_surface *brt = NULL;
			if (v[i]->brightness != 1.0f && px && px->px && (brt = ws_surface_new(px->w, px->h))) {          /* SetWindowListBrightness: the colour channels of the premultiplied pixels are scaled, the alpha is not */
				int k = (int)(v[i]->brightness * 256.0f + 0.5f);
				for (int y = 0; y < px->h; y++) { const uint8_t *sp = px->px + (size_t)y * px->stride; uint8_t *dp = brt->px + (size_t)y * brt->stride; for (int x = 0; x < px->w; x++, sp += 4, dp += 4) { for (int c = 0; c < 3; c++) { int t = (sp[c] * k + 128) >> 8; dp[c] = (uint8_t)(t > sp[3] ? sp[3] : t); } dp[3] = sp[3]; } }
				px = brt;
			}
			ws_surface *gcl = NULL;
			if (v[i]->ngclip && px && px->px && (gcl = ws_surface_new(px->w, px->h))) {                       /* the global clip shape: only the pixels inside the rectangles (screen coordinates) stay */
				for (int y = 0; y < px->h; y++) for (int x = 0; x < px->w; x++) {
					int in = 0; for (int k = 0; k < v[i]->ngclip && !in; k++) { ws_rect q = v[i]->gclip[k]; int sx = (int)v[i]->frame.x + x, sy = (int)v[i]->frame.y + y; in = sx >= q.x && sx < q.x + q.w && sy >= q.y && sy < q.y + q.h; }
					*(uint32_t *)(gcl->px + (size_t)y * gcl->stride + (size_t)x * 4) = in ? *(const uint32_t *)(px->px + (size_t)y * px->stride + (size_t)x * 4) : 0;
				}
				px = gcl;
			}
			ws_surface *grown = NULL;
			if (px && px->px && px->w > 0 && px->h > 0 && (px->w < v[i]->frame.w || px->h < v[i]->frame.h) && !v[i]->mesh && (grown = grow_edge(px, v[i]->frame.w, v[i]->frame.h))) px = grown;
			ws_surface *rnd = NULL; int cr = EFF_CR(v[i]);
			if (cr > 0 && px && (rnd = round_corners(px, cr))) px = rnd;
			if (v[i]->mesh && px && px->px) { xs = warp_surface(s, v[i], px, &xo, &yo); xo -= (int)v[i]->frame.x; yo -= (int)v[i]->frame.y; }
			else if (v[i]->has_xf && px && px->px) xs = xform_surface(v[i], px, &xo, &yo);
			if (xs) { s->comp->over(s->comp, screen, v[i]->frame.x + xo, v[i]->frame.y + yo, xs, EFFV(s, v[i]), all); if (s->comp->flush) s->comp->flush(s->comp); ws_surface_free(xs); }
			else s->comp->over(s->comp, screen, v[i]->frame.x, v[i]->frame.y, px, EFFV(s, v[i]), all);
			if (inv || rnd || brt || grown || gcl) { if (s->comp->flush) s->comp->flush(s->comp); ws_surface_free(inv); ws_surface_free(rnd); ws_surface_free(brt); ws_surface_free(grown); ws_surface_free(gcl); }
			if (WS_DESKTOP_PICTURE_LEVEL(v[i]->level) && v[i]->alpha >= 1.0f && !v[i]->mesh && !v[i]->has_xf) {
				if (s->comp->flush) s->comp->flush(s->comp);
				menubar_scrim(screen, v[i]->frame, all);
			}
		}
		/* the shadow layer is rendered above its window (it is cut out of the window shape; the inner rim lies inside it); a window zoomed or moved by its transform (Quick Look's zoom from the icon) has none: it would stay at the frame as a ghost of the panel */
		if (v[i]->shadow_on && !v[i]->mesh && !(v[i]->has_xf && (fabsf(v[i]->xf[0] - 1) > 0.05f || v[i]->xf[4] != 0 || v[i]->xf[5] != 0))) draw_shadow(s, v[i], screen, WIN_ACTIVE(v[i], act), all);     /* a warped window (genie) has no shadow: it is not where the frame is */
	}
	if (s->comp->flush) s->comp->flush(s->comp);
	free(v);
	apply_zoom(screen);
	if (g_night > 0) for (int y = all.y; y < all.y + all.h; y++) { uint8_t *p = screen->px + (size_t)y * screen->stride + (size_t)all.x * 4; for (int x = 0; x < all.w; x++, p += 4) { p[0] = night_b[p[0]]; p[1] = night_g[p[1]]; } }       /* Night Shift */
	if (s->gamma_on) for (int y = all.y; y < all.y + all.h; y++) { uint8_t *p = screen->px + (size_t)y * screen->stride + (size_t)all.x * 4; for (int x = 0; x < all.w; x++, p += 4) { p[0] = s->gamma[2][p[0]]; p[1] = s->gamma[1][p[1]]; p[2] = s->gamma[0][p[2]]; } }
	if (s->fade.on) {                                                      /* DisplayFade: every pixel moves toward the fade colour by the current blend */
		struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); double now = ts.tv_sec + ts.tv_nsec * 1e-9, e = s->fade.secs > 0 ? (now - s->fade.t0) / s->fade.secs : 1;
		if (e > 1) e = 1; double bl = s->fade.sb + (s->fade.eb - s->fade.sb) * e; if (bl < 0) bl = 0; if (bl > 1) bl = 1;
		if (bl > 0) {
			int k = (int)(bl * 256 + 0.5), fr = (int)(s->fade.r * 255 + 0.5), fg = (int)(s->fade.g * 255 + 0.5), fb = (int)(s->fade.b * 255 + 0.5);
			for (int y = 0; y < screen->h; y++) { uint8_t *p = screen->px + (size_t)y * screen->stride; for (int x = 0; x < screen->w; x++, p += 4) { p[0] += (uint8_t)(((fb - p[0]) * k) >> 8); p[1] += (uint8_t)(((fg - p[1]) * k) >> 8); p[2] += (uint8_t)(((fr - p[2]) * k) >> 8); } }
		}
		if (e >= 1 && bl <= 0) s->fade.on = 0;
	}
	if (reference) return;
	fd.cur = cur; fd.all = all; fd.gsig = gsig; fd.animated = animated;
	frame_done(s, screen, &fd, n);
}

/* screen zoom (SetZoomParameters): the frame is magnified about the zoom centre, nearest sample; scale 1 is off */
static int zoom_cx, zoom_cy;
int ws_server_set_zoom(ws_server *s, float scale, int cx, int cy) { (void)s; if (!(scale >= 1.0f) || scale > 64.0f) scale = 1.0f; zoom_scale_v = scale; zoom_cx = cx; zoom_cy = cy; return 0; }
static void apply_zoom(ws_surface *screen)
{
	if (zoom_scale_v <= 1.0f || screen->w <= 0 || screen->h <= 0) return;
	float vw = screen->w / zoom_scale_v, vh = screen->h / zoom_scale_v;
	float x0 = zoom_cx - vw / 2, y0 = zoom_cy - vh / 2;                       /* the visible window, kept on the screen */
	if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x0 + vw > screen->w) x0 = screen->w - vw; if (y0 + vh > screen->h) y0 = screen->h - vh;
	ws_surface *copy = ws_surface_new(screen->w, screen->h); if (!copy) return;
	for (int y = 0; y < screen->h; y++) memcpy(copy->px + (size_t)y * copy->stride, screen->px + (size_t)y * screen->stride, (size_t)screen->w * 4);
	for (int y = 0; y < screen->h; y++) {
		int sy = (int)(y0 + (y + 0.5f) / zoom_scale_v); if (sy >= screen->h) sy = screen->h - 1;
		for (int x = 0; x < screen->w; x++) { int sx = (int)(x0 + (x + 0.5f) / zoom_scale_v); if (sx >= screen->w) sx = screen->w - 1; memcpy(screen->px + (size_t)y * screen->stride + (size_t)x * 4, copy->px + (size_t)sy * copy->stride + (size_t)sx * 4, 4); }
	}
	ws_surface_free(copy);
}

void ws_compose(ws_server *s, ws_surface *screen)
{
	ws_compose_scene(s, screen);
	if (ws_cursor_visible(s)) draw_cursor(s, screen);
}

/* ---- key focus ---- */
static struct kf *kf_find(ws_server *s, uint32_t cid) { for (int i = 0; i < s->nkf; i++) if (s->kf[i].cid == cid) return &s->kf[i]; return NULL; }
static void kf_remove_at(ws_server *s, int i) { memmove(&s->kf[i], &s->kf[i + 1], (size_t)(s->nkf - i - 1) * sizeof s->kf[0]); s->nkf--; }

int ws_keyfocus_steal(ws_server *s, uint32_t cid, int options, int want_id, int *id_out)
{
	if (id_out) *id_out = 0;
	if (!cid) return -600;
	if (!want_id && s->nkf && s->kf[0].cid == cid) return (options >> 9) & 1 ? 1010 : 0;       /* already the holder */
	if (!s->nkf) {                                                                              /* nobody stole it: the key window's owner has it */
		ws_wid kw = s->key_win;
		if (kw && ws_window_owner(s, kw) == cid) return 1010;
	}
	struct kf e = { cid, { 0 }, 0 };
	struct kf *old = kf_find(s, cid);
	if (old) { e = *old; kf_remove_at(s, (int)(old - s->kf)); }
	else if (s->nkf == 32) return 1010;
	int id = 0;
	if (want_id) { id = s->kf_next ? (s->kf_next == 0x7fffffff ? WS_KEYFOCUS_FIRST_ID : s->kf_next + 1) : WS_KEYFOCUS_FIRST_ID; s->kf_next = id; }
	int have = 0;
	for (int i = 0; i < e.n; i++) have |= e.ids[i] == id && !want_id;
	if (!have && e.n < 8) memmove(&e.ids[1], &e.ids[0], (size_t)e.n++ * sizeof e.ids[0]), e.ids[0] = id;
	memmove(&s->kf[1], &s->kf[0], (size_t)s->nkf * sizeof s->kf[0]);                            /* the thief becomes the holder */
	s->kf[0] = e; s->nkf++;
	if (id_out) *id_out = id;
	bump(s);
	return 0;
}

int ws_keyfocus_release(ws_server *s, uint32_t cid, int id)
{
	for (int i = 0; i < s->nkf; i++) {
		struct kf *e = &s->kf[i];
		if (id ? 1 : e->cid == cid)
			for (int k = 0; k < e->n; k++) if (e->ids[k] == id) {
				memmove(&e->ids[k], &e->ids[k + 1], (size_t)(e->n - k - 1) * sizeof e->ids[0]);
				if (--e->n == 0) kf_remove_at(s, i);
				bump(s);
				return 0;
			}
	}
	return 0;
}

uint32_t ws_keyfocus_holder(ws_server *s, int *is_default)
{
	if (s->nkf) { if (is_default) *is_default = 0; return s->kf[0].cid; }
	if (is_default) *is_default = 1;
	return s->key_win ? ws_window_owner(s, s->key_win) : 0;
}

/* ---- cursor hide / obscure ---- */
static int *hide_slot(ws_server *s, uint32_t cid, int create)
{
	for (int i = 0; i < s->nhide; i++) if (s->hide[i].cid == cid) return &s->hide[i].count;
	if (!create || s->nhide == 64) return NULL;
	s->hide[s->nhide].cid = cid; s->hide[s->nhide].count = 0;
	return &s->hide[s->nhide++].count;
}
static void cursor_changed(ws_server *s) { s->cursor_serial++; }
void ws_cursor_hide(ws_server *s, uint32_t cid) { int *c = hide_slot(s, cid, 1); if (c) { (*c)++; cursor_changed(s); } }
void ws_cursor_unhide(ws_server *s, uint32_t cid, int force)
{
	int *c = hide_slot(s, cid, 0);
	if (c) { if (force) *c = 0; else if (*c > 0) (*c)--; }
	cursor_changed(s);
}
void ws_cursor_obscure(ws_server *s, uint32_t cid) { (void)cid; if (!s->obscured) { s->obscured = 1; cursor_changed(s); } }
void ws_cursor_reveal(ws_server *s, uint32_t cid) { (void)cid; if (s->obscured) { s->obscured = 0; cursor_changed(s); } }

static void kf_remove_at_fwd(ws_server *s, int i) { kf_remove_at(s, i); bump(s); }

/* ---- backdrop blur ---- */
int ws_set_window_glass_slot(ws_server *s, ws_wid id, int slot, ws_rect r, int radius, int mode)
{
	window *w = get(s, id); if (!w || slot < 0 || slot >= WS_GLASS_MAX) return -1;
	ws_glass *g = &w->glass[slot];
	if (g->mode != mode || g->radius != radius || g->rect.x != r.x || g->rect.y != r.y || g->rect.w != r.w || g->rect.h != r.h) {
		g->rect = r; g->radius = radius; g->mode = mode;
		int n = 0; for (int i = 0; i < WS_GLASS_MAX; i++) if (w->glass[i].mode > 0) n = i + 1;
		w->nglass = n; bump(s);
	}
	return 0;
}
ws_surface *ws_glass_pre; const ws_surface *ws_glass_under; int ws_glass_under_x, ws_glass_under_y;	/* set by compose while a window's glass is drawn (glass_gpu.c reads them) */

int ws_set_window_glass_params(ws_server *s, ws_wid id, int slot, const float (*p)[4], const unsigned char *set, float src_blur, int nfill, const float (*fill)[24], uint64_t backdrop_id, int owner)
{
	window *w = get(s, id); if (!w || slot < 0 || slot >= WS_GLASS_MAX) return -1;
	ws_glass *g = &w->glass[slot];
	g->backdrop_id = backdrop_id; g->owner = owner;
	if (!p) { if (g->has_params) { g->has_params = 0; bump(s); } return 0; }
	if (!g->has_params || memcmp(g->p, p, sizeof g->p) || memcmp(g->set, set, sizeof g->set) || g->src_blur != src_blur || g->nfill != nfill || (nfill > 0 && memcmp(g->fill, fill, sizeof g->fill[0] * (size_t)nfill))) { if (nfill > WS_GLASS_FILLS) nfill = WS_GLASS_FILLS; if (nfill < 0) nfill = 0; memcpy(g->p, p, sizeof g->p); memcpy(g->set, set, sizeof g->set); g->src_blur = src_blur; g->nfill = nfill; g->has_under = nfill > 0; if (nfill) memcpy(g->fill, fill, sizeof g->fill[0] * (size_t)nfill); g->has_params = 1; bump(s); }
	return 0;
}
int ws_set_window_glass_group(ws_server *s, ws_wid id, int slot, int nel, const int (*el)[5], float smooth)
{
	window *w = get(s, id); if (!w || slot < 0 || slot >= WS_GLASS_MAX) return -1;
	ws_glass *g = &w->glass[slot];
	if (nel < 2 || !el) nel = 0;
	if (nel > WS_GLASS_ELEMS) nel = WS_GLASS_ELEMS;
	if (g->nel != nel || g->smooth != smooth || (nel && memcmp(g->el, el, sizeof(int[5]) * (size_t)nel))) { g->nel = nel; g->smooth = smooth; if (nel) memcpy(g->el, el, sizeof(int[5]) * (size_t)nel); bump(s); }
	return 0;
}
int ws_set_window_glass(ws_server *s, ws_wid id, ws_rect r, int radius, int mode) { return ws_set_window_glass_slot(s, id, 0, r, radius, mode); }
int ws_set_window_blur(ws_server *s, ws_wid id, int radius, int flag, float amount)
{
	window *w = get(s, id);
	if (!w) return -1;
	radius = radius < 0 ? 0 : radius > 60 ? 60 : radius;
	if (radius != w->blur_radius || flag != w->blur_flag || amount != w->blur_amount) { w->blur_radius = radius; w->blur_flag = flag; w->blur_amount = amount; bump(s); }
	return 0;
}
int ws_window_blur(ws_server *s, ws_wid id, int *radius, int *flag, float *amount)
{
	window *w = get(s, id);
	if (!w) return -1;
	*radius = w->blur_radius; *flag = w->blur_flag; *amount = w->blur_amount;
	return 0;
}
int ws_server_has_blur(ws_server *s) { for (size_t i = 0; i < s->n; i++) if (s->win[i].on_screen && s->win[i].blur_radius > 0) return 1; return 0; }

int ws_resize_window(ws_server *s, ws_wid id, int w, int h)
{
	window *win = get(s, id);
	if (!win || w <= 0 || h <= 0 || w > 16384 || h > 16384) return -1;
	if (win->frame.w != w || win->frame.h != h) {
		win->frame.w = w; win->frame.h = h;
		if (win->shadow) { ws_surface_free(win->shadow); win->shadow = NULL; }          /* the shadow is rebuilt for the new size */
		win->full_dmg = 1; win->has_dmg = 1;
		bump(s);
		key_pending_check(s, win);	/* a window of AppKit is 1 x 1 until its layer gives it a size */
	}
	return 0;
}

void ws_server_scroll(ws_server *s, int x, int y, int dx, int dy, int continuous)
{
	ws_wid target = s->grab ? s->grab : ws_find_window(s, x, y);
	window *w = get(s, target);
	if (!w) return;
	post_ex(w, (ws_event){ WS_EV_SCROLL, w->id, x - w->frame.x, y - w->frame.y, s->buttons, 0, g_flags, dx, dy, continuous });
}

static void post_at(ws_server *s, int x, int y, int type, int key, int dx, int dy, int continuous)
{
	window *w = get(s, s->grab ? s->grab : ws_find_window(s, x, y));
	if (!w) return;
	post_ex(w, (ws_event){ type, w->id, x - w->frame.x, y - w->frame.y, s->buttons, key, g_flags, dx, dy, continuous });
}

void ws_server_scroll_phase(ws_server *s, int x, int y, int dx, int dy, int phase, int momentum) { post_at(s, x, y, WS_EV_SCROLL, (phase & 0xff) | momentum << 8, dx, dy, 1); }

void ws_server_gesture(ws_server *s, int x, int y, int kind, int phase, float value)
{
	int bits; memcpy(&bits, &value, 4);
	post_at(s, x, y, WS_EV_GESTURE, kind | phase << 8, bits, 0, 0);
}

void ws_server_flags(ws_server *s, uint32_t flags)
{
	if (flags == g_flags) return;
	g_flags = flags;
	window *w = get(s, s->key_win);
	if (w) post_ex(w, (ws_event){ WS_EV_FLAGS, w->id, 0, 0, s->buttons, 0, flags, 0, 0, 0 });
}
uint32_t ws_server_modifier_flags(const ws_server *s) { (void)s; return g_flags; }

int ws_list_windows(ws_server *s, uint32_t owner, int onscreen, ws_wid *out, int max)
{
	window **v = malloc((s->n + 1) * sizeof *v);
	if (!v) return 0;
	size_t n = sorted(s, v);
	int total = 0;
	for (size_t i = n; i-- > 0;) if (!owner || v[i]->owner == owner) { if (total < max) out[total] = v[i]->id; total++; }
	if (!onscreen) for (size_t i = 0; i < s->n; i++) if (!s->win[i].on_screen && (!owner || s->win[i].owner == owner)) { if (total < max) out[total] = s->win[i].id; total++; }
	free(v);
	return total;
}

uint64_t ws_window_tags(ws_server *s, ws_wid id) { window *w = get(s, id); return w ? w->tags : 0; }
int ws_window_set_tags(ws_server *s, ws_wid id, uint64_t tags, int clear)
{
	window *w = get(s, id);
	if (!w) return -1;
	uint64_t n = clear ? (w->tags & ~tags) : (w->tags | tags);
	if (n != w->tags) { w->tags = n; bump(s); }
	return 0;
}

int ws_set_window_global_clip(ws_server *s, ws_wid id, const ws_rect *r, int n) { window *w = get(s, id); if (!w) return -1; free(w->gclip); w->gclip = NULL; w->ngclip = 0; if (n > 0 && (w->gclip = malloc((size_t)n * sizeof *w->gclip))) { memcpy(w->gclip, r, (size_t)n * sizeof *w->gclip); w->ngclip = n; } bump(s); return 0; }
void ws_display_fade(ws_server *s, double secs, double start, double end, float r, float g, float b) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); s->fade.t0 = ts.tv_sec + ts.tv_nsec * 1e-9; s->fade.secs = secs; s->fade.sb = start; s->fade.eb = end; s->fade.r = r; s->fade.g = g; s->fade.b = b; s->fade.on = 1; bump(s); }
/* CGSetDisplayTransferByFormula: out = min + (max - min) * in ^ gamma per channel (v: redMin redMax redGamma, green..., blue...); the identity turns the table off */
void ws_display_gamma_formula(ws_server *s, const float v[9])
{
	int ident = 1;
	for (int c = 0; c < 3; c++) {
		float mn = v[3 * c], mx = v[3 * c + 1], g = v[3 * c + 2]; if (mn != 0 || mx != 1 || g != 1) ident = 0;
		for (int i = 0; i < 256; i++) { float o = mn + (mx - mn) * powf(i / 255.0f, g); if (!(o >= 0)) o = 0; if (o > 1) o = 1; s->gamma[c][i] = (uint8_t)(o * 255.0f + 0.5f); }
	}
	s->gamma_on = !ident; bump(s);
}
/* CGSetDisplayTransferByTable: count entries in [0, 1] for each of the three channels, one after the other (a table whose size is not a multiple of three serves all channels); interpolated to 256 steps */
void ws_display_gamma_table(ws_server *s, const float *t, int count)
{
	int n = count % 3 == 0 && count >= 3 ? count / 3 : count, chans = count % 3 == 0 && count >= 3 ? 3 : 1; if (n < 1) return;
	for (int c = 0; c < 3; c++) for (int i = 0; i < 256; i++) {
		const float *tab = t + (chans == 3 ? c * n : 0); float pos = n > 1 ? i / 255.0f * (n - 1) : 0; int k = (int)pos; float f = pos - k, a = tab[k], b = tab[k + 1 < n ? k + 1 : k], o = a + (b - a) * f;
		if (!(o >= 0)) o = 0; if (o > 1) o = 1; s->gamma[c][i] = (uint8_t)(o * 255.0f + 0.5f);
	}
	s->gamma_on = 1; bump(s);
}
int ws_set_window_fade_property(ws_server *s, ws_wid id, uint32_t prop) { window *w = get(s, id); if (!w) return -1; w->fade_prop = prop; return 0; }
int ws_set_window_corner_radius(ws_server *s, ws_wid id, int radius)
{
	window *w = get(s, id);
	if (!w) return -1;
	radius = radius < 0 ? 0 : radius;
	if (radius != w->corner_radius) { w->corner_radius = radius; if (w->shadow_on) { ws_surface_free(w->shadow); w->shadow = NULL; } bump(s); }
	return 0;
}

/* ---- tracking regions ---- */
static int track_contains(const struct track *t, int lx, int ly)
{
	for (int i = 0; i < t->n; i++) if (lx >= t->r[i].x && ly >= t->r[i].y && lx < t->r[i].x + t->r[i].w && ly < t->r[i].y + t->r[i].h) return 1;
	return 0;
}
static void track_update(ws_server *s, int x, int y)
{
	ws_wid top = ws_find_window(s, x, y);
	for (int i = 0; i < 64; i++) {
		struct track *t = &s->trk[i];
		if (!t->used) continue;
		window *w = get(s, t->wid);
		int in = !t->disabled && w && top == t->wid && track_contains(t, x - w->frame.x, y - w->frame.y);
		if (in == t->inside) continue;
		t->inside = in;
		if (w) post_ex(w, (ws_event){ in ? WS_EV_TRACK_ENTER : WS_EV_TRACK_EXIT, w->id, x - w->frame.x, y - w->frame.y, s->buttons, (int)(uint32_t)t->id, g_flags, 0, (int)(uint32_t)(t->id >> 32), 0 });
	}
}
int ws_tracking_set(ws_server *s, uint64_t id, ws_wid wid, const ws_rect *rects, int n)
{
	struct track *t = NULL;
	for (int i = 0; i < 64; i++) if (s->trk[i].used && s->trk[i].id == id) t = &s->trk[i];
	for (int i = 0; i < 64 && !t; i++) if (!s->trk[i].used) t = &s->trk[i];
	if (!t || !get(s, wid)) return -1;
	if (t->used == 0) { int mine = 0; uint32_t ow = get(s, wid)->owner; for (int i = 0; i < 64; i++) if (s->trk[i].used && ws_window_owner(s, s->trk[i].wid) == ow) mine++; if (mine >= 24) return -1; }      /* a connection cannot fill the table of tracking regions */
	free(t->r); t->r = NULL; t->n = 0;
	if (n > 0) { t->r = malloc((size_t)n * sizeof *t->r); if (!t->r) return -1; memcpy(t->r, rects, (size_t)n * sizeof *t->r); t->n = n; }
	t->used = 1; t->id = id; t->wid = wid; t->inside = 0; t->ox = t->oy = 0;
	track_update(s, s->cx, s->cy);                                 /* a region created under the pointer is entered at once */
	return 0;
}
void ws_tracking_remove(ws_server *s, uint64_t id)
{
	for (int i = 0; i < 64; i++) if (s->trk[i].used && s->trk[i].id == id) { free(s->trk[i].r); memset(&s->trk[i], 0, sizeof s->trk[i]); }
}
void ws_tracking_remove_window(ws_server *s, ws_wid wid)
{
	for (int i = 0; i < 64; i++) if (s->trk[i].used && s->trk[i].wid == wid) { free(s->trk[i].r); memset(&s->trk[i], 0, sizeof s->trk[i]); }
}
int ws_tracking_set_enabled(ws_server *s, uint64_t id, ws_wid wid, int enabled)
{
	for (int i = 0; i < 64; i++) if (s->trk[i].used && s->trk[i].id == id && s->trk[i].wid == wid) { s->trk[i].disabled = !enabled; track_update(s, s->cx, s->cy); return 0; }
	return -1;
}
int ws_tracking_move(ws_server *s, uint64_t id, ws_wid wid, int x, int y)      /* the region's origin moves to (x, y) in window coordinates; -1 when the window has no such region */
{
	for (int i = 0; i < 64; i++) if (s->trk[i].used && s->trk[i].id == id && s->trk[i].wid == wid) {
		struct track *t = &s->trk[i];
		for (int k = 0; k < t->n; k++) { t->r[k].x += x - t->ox; t->r[k].y += y - t->oy; }
		t->ox = x; t->oy = y; track_update(s, s->cx, s->cy);
		return 0;
	}
	return -1;
}
int ws_tracking_set_shape(ws_server *s, uint64_t id, const ws_rect *rects, int n)
{
	for (int i = 0; i < 64; i++) if (s->trk[i].used && s->trk[i].id == id) return ws_tracking_set(s, id, s->trk[i].wid, rects, n);
	return -1;
}

int ws_set_window_resolution(ws_server *s, ws_wid id, float scale) { window *w = get(s, id); if (!w) return -1; if (w->resolution != scale) { w->resolution = scale; bump(s); } return 0; }
int ws_window_resolution(ws_server *s, ws_wid id, float *scale) { window *w = get(s, id); if (!w) return -1; *scale = w->resolution > 0 ? w->resolution : 1.0f; return 0; }
int ws_set_window_frame(ws_server *s, ws_wid id, int x, int y, int w, int h)
{
	window *win = get(s, id);
	if (!win) return -1;
	WINLOG("window %u frame %d,%d %dx%d", (unsigned)id, x, y, w, h);
	if (win->frame.x != x || win->frame.y != y) { int dx = x - (int)win->frame.x, dy = y - (int)win->frame.y; win->frame.x = x; win->frame.y = y; move_group(s, id, dx, dy, 0); bump(s); }
	return ws_resize_window(s, id, w, h);
}

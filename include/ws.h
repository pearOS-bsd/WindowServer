/* wsbsd - window server for FreeBSD (no X11/Wayland).
 * Clean-room reimplementation of the behaviour observed in macOS SkyLight.
 * Pixel format everywhere: 32-bit BGRA, premultiplied alpha (as CompositorSW). */
#ifndef WS_H
#define WS_H

#include <stdint.h>
#include <stddef.h>

typedef struct { int32_t x, y, w, h; } ws_rect;

/* A pixel buffer. Stands in for IOSurface: later backed by shm / memfd. */
typedef struct {
	int w, h;
	size_t stride;          /* bytes per row */
	uint8_t *px;            /* BGRA, premultiplied */
	void *map;              /* non-NULL: px lives in a shared mapping (shm), freed with munmap */
	size_t maplen;
} ws_surface;

ws_surface *ws_surface_new(int w, int h);
/* Shared-memory surface (the IOSurface stand-in). name like "/WindowServer.123.4"; create=1 makes it. */
ws_surface *ws_surface_shm(const char *name, int w, int h, int create);
void ws_shm_unlink(const char *name);
/* Anonymous shared surface: returns the mapped surface and a descriptor to pass to another process. */
ws_surface *ws_surface_shm_anon(int w, int h, int *fd_out);
ws_surface *ws_surface_from_fd(int fd, int w, int h);
void ws_surface_free(ws_surface *s);

/* Compositor (CPU). Mirrors CompositorSW: FillSurface, CopySurface, CompositeLayers. */
void ws_fill(ws_surface *s, ws_rect r, float red, float green, float blue, float alpha);
void ws_copy(ws_surface *dst, int dx, int dy, const ws_surface *src, ws_rect sr);
/* Source-over of src into dst at (dx,dy), scaled by opacity 0..1, clipped to clip. */
void ws_over(ws_surface *dst, int dx, int dy, const ws_surface *src, float opacity, ws_rect clip);

/* Compositor backend interface. SkyLight has CompositorSW / CompositorMetal / CompositorNoop;
 * here: sw (CPU, below), gl (EGL/GLES2 on GBM via drm-kmod + Mesa, planned), noop. */
typedef struct ws_compositor ws_compositor;
struct ws_compositor {
	const char *name;
	void (*fill)(ws_compositor *, ws_surface *dst, ws_rect r, float red, float green, float blue, float alpha);
	void (*over)(ws_compositor *, ws_surface *dst, int dx, int dy, const ws_surface *src, float opacity, ws_rect clip);
	void (*flush)(ws_compositor *);   /* GPU: submit and fence; CPU: no-op */
	void *priv;
};
extern ws_compositor ws_compositor_sw;
ws_compositor *ws_compositor_get(const char *name);   /* "sw", later "gl"; NULL if unavailable */

/* Server model (subset of the SkyLight routines: CreateWindow, MoveWindow, OrderWindow,
 * SetWindowLevel, SetWindowAlpha, ...). Window ids start at 1; 0 means "none". */
typedef struct ws_server ws_server;
typedef uint32_t ws_wid;
enum { WS_BELOW = -1, WS_ABOVE = 1, WS_OUT = 0 };

ws_server *ws_server_new(int screen_w, int screen_h);
void ws_server_resize(ws_server *, int screen_w, int screen_h);   /* display hotplug: the screen has a new size */
void ws_server_free(ws_server *);
ws_wid ws_create_window(ws_server *, ws_rect frame);         /* heap backing store */
ws_wid ws_create_window_shm(ws_server *, ws_rect frame, char name[32]); /* shm backing, name returned */
ws_wid ws_create_window_fd(ws_server *, ws_rect frame, uint32_t owner, int *fd_out); /* anonymous shm backing, fd returned */
void ws_set_window_shape(ws_server *, ws_wid, const ws_rect *abs_rects, int n);      /* region in screen coordinates; hit testing uses it */
uint32_t ws_window_owner(ws_server *, ws_wid);
int ws_window_frame(ws_server *, ws_wid, ws_rect *out);
int ws_resize_window(ws_server *, ws_wid, int w, int h);       /* new size, same origin; pixels come from the bound buffer */
int ws_window_level(ws_server *, ws_wid, int *level);
int ws_window_alpha(ws_server *, ws_wid, float *alpha);
int ws_count_owned(ws_server *, uint32_t owner);
int ws_count_onscreen_owned(ws_server *, uint32_t owner);
int ws_window_exists(ws_server *, ws_wid);
int ws_set_window_resolution(ws_server *, ws_wid, float scale);        /* backing scale of the window (1.0 default) */
int ws_window_resolution(ws_server *, ws_wid, float *scale);
int ws_set_window_frame(ws_server *, ws_wid, int x, int y, int w, int h);   /* origin and size at once (ShapeWindow) */
int ws_set_window_global_clip(ws_server *, ws_wid, const ws_rect *r, int n);   /* SetWindowListGlobalClipShape: screen rectangles; n = 0 removes it */
void ws_display_fade(ws_server *, double secs, double start_blend, double end_blend, float r, float g, float b);   /* DisplayFade */
void ws_display_gamma_formula(ws_server *, const float v[9]);   /* SetDisplayTransferByFormula: redMin redMax redGamma, green..., blue... */
void ws_display_gamma_table(ws_server *, const float *t, int count);   /* SetDisplayTransferByTable */
int ws_set_window_fade_property(ws_server *, ws_wid, uint32_t prop);        /* SetWindowListFadeProperties */
int ws_set_window_corner_radius(ws_server *, ws_wid, int radius);       /* rounded corners of the window shape (the compositor clips to it) */
uint64_t ws_window_tags(ws_server *, ws_wid);                  /* window tag bits (0 for an unknown window) */
int ws_window_set_tags(ws_server *, ws_wid, uint64_t tags, int clear);   /* set or clear bits */
/* front-to-back list of windows (owner 0: all owners); onscreen: only ordered-in windows, else the others follow in creation order. Returns the total, fills up to max. */
int ws_list_windows(ws_server *, uint32_t owner, int onscreen, ws_wid *out, int max);
void ws_server_stats(ws_server *, int *total, int *onscreen, double *backing_mb);
int ws_window_on_screen(ws_server *, ws_wid);                 /* 1 when ordered in */
int ws_set_window_sublevel(ws_server *, ws_wid, int sublevel);                      /* a 16-bit value, ordered after the level */
int ws_window_sublevel(ws_server *, ws_wid, int *sublevel);
int ws_window_shape_bounds(ws_server *, ws_wid, ws_rect *out);
/* Bound content (a shared buffer's CPU view, borrowed): composed in place of the backing store once committed. */
int ws_window_set_content(ws_server *, ws_wid, ws_surface *content, uint32_t buffer_id); /* NULL unbinds; clears the committed state */
int ws_window_commit(ws_server *, ws_wid);                               /* the client finished a frame: content is ready to compose */
/* FlushSurface: copies the dirty rectangle (NULL = everything) of the bound content into the window's committed image and marks it dirty.
 * Only what was flushed is shown: a change to the buffer that was not flushed does not appear. */
int ws_window_flush_rect(ws_server *, ws_wid, const ws_rect *dirty);
uint64_t ws_server_generation(const ws_server *);                       /* increases whenever anything that affects the rendered scene changes */
void ws_server_drop_content(ws_server *, const ws_surface *content);     /* a buffer is going away */                                      /* windows held by a connection */
void ws_release_owner(ws_server *, uint32_t owner);                                  /* a connection went away */
int ws_set_window_shadow(ws_server *, ws_wid, int corner_radius, int enabled);
int ws_window_has_shadow(ws_server *, ws_wid);
#define WS_SHADOW_OVER 5     /* per state: sigma (the 'radius' of AppKit), density, vertical offset, rim density, inner rim density */
int ws_window_set_shadow_props(ws_server *, ws_wid, int on, const float over[2][WS_SHADOW_OVER]);   /* SetWindowShadowProperties: the values of the key window [0] and of the one that is not key [1]; < 0 = default */
int ws_window_set_event_shape(ws_server *, ws_wid, const ws_rect *rects, int n);   /* window-relative; n = 0 clears */
int ws_set_window_filter(ws_server *, ws_wid, int type);                  /* 2: CIColorInvert, 0 none */
int ws_set_window_transform(ws_server *, ws_wid, const float m[6]);   /* a b c d tx ty about the window centre; identity clears */
int ws_set_window_system_alpha(ws_server *, ws_wid, float a);   /* the system's own fade factor, multiplied with the window's alpha */
int ws_set_window_system_level(ws_server *, ws_wid, int cls);
int ws_window_set_parent(ws_server *, ws_wid child, ws_wid parent);   /* parent 0 clears; -1 for unknown windows or a cycle */
ws_wid ws_window_parent(ws_server *, ws_wid);                            /* 0 when none */
int ws_window_invalidate_shadow(ws_server *, ws_wid);            /* drops the cached shadow image: rebuilt on the next frame */                  /* 1 when the window casts a shadow */
uint32_t ws_active_owner(ws_server *);                      /* the application whose menu bar is on the screen (the owner of the key window, or the last one that had it) */
ws_wid ws_active_window(ws_server *);                        /* frontmost window that has a shadow */
int ws_release_window(ws_server *, ws_wid);
ws_surface *ws_window_backing(ws_server *, ws_wid);
ws_surface *ws_window_pixels(ws_server *, ws_wid, uint64_t *serial);   /* what the window shows (its flushed buffer, else its backing); serial counts its flushes */
int ws_move_window(ws_server *, ws_wid, int x, int y);
int ws_server_begin_window_drag(ws_server *, ws_wid, int grab_x, int grab_y);      /* the window follows the pointer while the left button is down (SLSPackagesDragWindowRelativeToMouse) */
void ws_server_set_window_drag_end_cb(ws_server *, void (*cb)(ws_wid));        /* called when a drag of the window server ends (the button went up): AppKit's drag monitor waits for it (an AppKit-defined event, subtype 21) */
void ws_server_set_window_moved_cb(ws_server *, void (*cb)(ws_wid));           /* called when the window server moved a window by a drag, and when the drag ends */
void ws_owner_usage(ws_server *, uint32_t owner, int *windows, double *bytes);   /* windows owned and bytes of their backing stores */
/* movement groups (the group follows when a member moves) and ordering groups (kept, grouped windows are listed) */
int ws_window_set_appearance(ws_server *, ws_wid, int bit, int on);          /* bit 1: key appearance, 2: main appearance (drawn active even when not the key window) */
int ws_window_set_movement_parent(ws_server *, ws_wid child, ws_wid parent);
ws_wid ws_window_movement_parent(ws_server *, ws_wid);
void ws_window_clear_movement_group(ws_server *, ws_wid);
int ws_window_movement_group(ws_server *, ws_wid, ws_wid *out, int max);
int ws_window_set_ordering_parent(ws_server *, ws_wid child, int rel, ws_wid parent);
int ws_window_set_alpha_parent(ws_server *, ws_wid child, ws_wid parent);	/* child is drawn with its own alpha times the alpha of parent (the render window of a client window) */
void ws_window_clear_ordering_group(ws_server *, ws_wid);
int ws_window_ordering_group(ws_server *, ws_wid, ws_wid *out, int max);
int ws_activate_owners(ws_server *, const uint32_t *owners, int n); /* the keyboard to the frontmost window of an activated application, given by its connections (or to its next window ordered in) */
int ws_order_window(ws_server *, ws_wid, int mode, ws_wid relative); /* WS_ABOVE/WS_BELOW/WS_OUT */
int ws_set_window_level(ws_server *, ws_wid, int level);
int ws_set_window_alpha(ws_server *, ws_wid, float alpha);
int ws_set_window_capture_exclude(ws_server *, ws_wid, const ws_rect *rects, int n);
void ws_capture_apply_exclusions(ws_server *, ws_surface *out, int ox, int oy);
int ws_set_window_warp(ws_server *, ws_wid, int cols, int rows, const float *mesh);   /* x y u v per point; NULL / fewer than 2x2 removes it */
int ws_window_warp(ws_server *, ws_wid, int *cols, int *rows);
int ws_set_window_brightness(ws_server *, ws_wid, float brightness);
int ws_window_brightness(ws_server *, ws_wid, float *brightness);
ws_wid ws_find_window(ws_server *, int x, int y);
int ws_set_window_trusted_for_obscuring(ws_server *, ws_wid, int on);	/* SLSWindowSetTrustedForObscuring: the window does not count as covering a remote view (the Dock's) */            /* topmost on-screen at point */
/* remote views (development/REMOTE-VIEWS.md): is anything drawn over the screen rectangle r above the window shown_in (the window that holds the picture)?  1 when covered, off the screen, or shown_in is out */
int ws_window_rect_obscured(ws_server *, ws_wid shown_in, ws_rect r, ws_wid *by);
int ws_window_drawn_trusted(ws_server *, ws_wid);           /* 1 when the window is drawn as it is: opaque alpha, no warp, transform, filter, brightness or clip */
int ws_window_set_space(ws_server *, ws_wid id, uint32_t space);   /* 0: the desktop; else a full-screen space */
void ws_server_set_space(ws_server *, uint32_t space);              /* the space on the screen */
uint32_t ws_server_space(const ws_server *);
void ws_server_set_shutdown_splash(ws_server *, int on);   /* the pear alone over everything (no bar): the machine is shutting down */
int ws_server_shutdown_splash(void);
int ws_server_cursor_animating(void);   /* shake to find the cursor: frames are wanted */
void ws_server_set_night_shift(ws_server *, int percent);   /* Night Shift: the screen warmer (less blue, a little less green), 0 = off, 100 = the warmest */
void ws_server_invalidate(ws_server *);   /* the scene changed from outside (the console moved to another session): compose again */
void ws_server_set_compositor(ws_server *, ws_compositor *);  /* default: sw */
int ws_server_set_zoom(ws_server *, float scale, int cx, int cy);   /* magnify the composed frame about (cx, cy); 1 = off */
void ws_compose(ws_server *, ws_surface *screen);            /* one full frame */

/* Input and cursor. The server is fed absolute pointer positions and key events by a backend (evdev on FreeBSD,
 * injection in tests); it picks the target window, raises on click, grabs while a button is held and queues
 * events per window. Clients drain their window's queue. */
enum { WS_EV_NONE = 0, WS_EV_MOUSE_MOVE, WS_EV_MOUSE_DOWN, WS_EV_MOUSE_UP, WS_EV_KEY_DOWN, WS_EV_KEY_UP, WS_EV_FOCUS_IN, WS_EV_FOCUS_OUT, WS_EV_SCROLL, WS_EV_FLAGS, WS_EV_TRACK_ENTER, WS_EV_TRACK_EXIT, WS_EV_GESTURE };   /* track events: key = low 32 bits of the region id, dy = high 32 bits */
/* x,y are window-local; flags are the CGEventFlags modifier mask; dx,dy the scroll deltas in points (continuous: pixel deltas from a trackpad) */
typedef struct { int type; ws_wid wid; int x, y; int buttons, key; uint32_t flags; int dx, dy, continuous; } ws_event;
int ws_window_post(ws_server *, ws_wid, const ws_event *);          /* queues an event for one window (and pushes it to its owner) without routing it */
void ws_server_mouse(ws_server *, int x, int y, int buttons);   /* absolute, screen coordinates; buttons bitmask */
void ws_server_key(ws_server *, int key, int down);
/* Tracking regions (AddStructuralRegionOfType with a tracking type): window-relative rectangles; the pointer entering or leaving them while their window is the one under it
 * posts WS_EV_TRACK_ENTER / WS_EV_TRACK_EXIT to that window. */
int ws_tracking_set(ws_server *, uint64_t id, ws_wid wid, const ws_rect *rects, int n);       /* creates or replaces */
void ws_tracking_remove(ws_server *, uint64_t id);
void ws_tracking_remove_window(ws_server *, ws_wid wid);                       /* every tracking region of the window */
int ws_tracking_set_enabled(ws_server *, uint64_t id, ws_wid wid, int enabled);   /* -1 when the window has no such region */
int ws_tracking_move(ws_server *, uint64_t id, ws_wid wid, int x, int y);     /* -1 when the window has no such region */
int ws_tracking_set_shape(ws_server *, uint64_t id, const ws_rect *rects, int n);
void ws_set_cursor_scale(ws_server *, float k);                              /* the pointer is drawn k times larger (0 < k < 16) */
void ws_server_decouple(ws_server *, uint32_t owner, int on);                 /* the pointer stops following the mouse (motion arrives as dx / dy); on = 0 releases, owner 0 releases whoever holds it */
void ws_server_scroll(ws_server *, int x, int y, int dx, int dy, int continuous);   /* to the window under the pointer */
/* a scroll with the phase and momentum of a trackpad (WS_EV_SCROLL: key = phase | momentum << 8), and a magnify or rotate gesture (WS_EV_GESTURE: key = IOHIDEventType | phase << 8,
 * dx = the bits of the float value); gestures reach Mac programs only */
void ws_server_scroll_phase(ws_server *, int x, int y, int dx, int dy, int phase, int momentum);
void ws_server_gesture(ws_server *, int x, int y, int kind, int phase, float value);
void ws_server_flags(ws_server *, uint32_t flags);                    /* modifier state changed: event to the key window; later key events carry it */
uint32_t ws_server_modifier_flags(const ws_server *);
int ws_next_event(ws_server *, ws_wid, ws_event *out);          /* 1 if an event was returned */
void ws_cursor_pos(ws_server *, int *x, int *y);
ws_wid ws_key_window(ws_server *);
int ws_server_shielded(const ws_server *);       /* the login window covers the display: it alone has the keyboard */
int ws_set_key_window(ws_server *, ws_wid id);                     /* the application asked for the keyboard (makeKeyWindow): a floating panel, which the pointer rule alone would not make key */
int ws_set_key_window_by(ws_server *, ws_wid id, uint32_t requester);   /* the same for a request of a client: its own windows get no FOCUS events for the change (the echoes made an application with several windows pass the key around forever) */
typedef void (*ws_event_sink)(void *ctx, uint32_t owner, const ws_event *e);
void ws_server_set_event_sink(ws_server *, ws_event_sink fn, void *ctx);          /* called for every event queued for a window */
typedef int (*ws_key_filter)(void *ctx, int key, int down);                  /* returns nonzero when it holds the key event back (active event taps); the holder re-injects it with ws_server_key_unfiltered */
void ws_server_set_key_filter(ws_server *, ws_key_filter fn, void *ctx);
void ws_server_key_unfiltered(ws_server *, int key, int down);
/* the volume and mute keys are not key events on the Mac: they are "aux control buttons" (NSSystemDefined, subtype 8) that loginwindow's BezelServices turns into volume changes.  ws_server_key
 * hands the virtual key codes 0x48 (volume up), 0x49 (down) and 0x4a (mute) to this function instead of a window: nx_key is NX_KEYTYPE_SOUND_UP 0, SOUND_DOWN 1, MUTE 7 */
typedef void (*ws_aux_sink)(void *ctx, int nx_key, int down, int repeat);
void ws_server_set_aux_sink(ws_server *, ws_aux_sink fn, void *ctx);
void ws_server_warp_cursor(ws_server *, int x, int y);
void ws_cursor_lock(ws_server *, const ws_rect *bounds);        /* keep the pointer inside bounds (NULL or empty: release) */
int ws_server_buttons(ws_server *);
int ws_set_window_event_mask(ws_server *, ws_wid, int mask);
int ws_window_event_mask(ws_server *, ws_wid, int *mask);
void ws_cursor_show(ws_server *, int visible);

/* Key focus, the theft model of CGXStealKeyFocusReturningID / CGXReleaseKeyFocusWithID (decompiled). A connection takes key focus either
 * plainly (theft id 0) or with a theft id (>= 0x65, a counter shared by all connections that wraps at 0x7fffffff back to 0x65); releasing
 * by id hands focus back to the previous holder. Returns 0, 1010 (nothing to do / not permitted) or -600 (unknown connection). */
#define WS_KEYFOCUS_FIRST_ID 0x65
int ws_keyfocus_steal(ws_server *, uint32_t cid, int options, int want_id, int *id_out);
int ws_keyfocus_release(ws_server *, uint32_t cid, int id);
uint32_t ws_keyfocus_holder(ws_server *, int *is_default);        /* connection holding key focus, 0 if none; default: nobody stole it */
/* Cursor visibility as the real routines keep it: a hide count per connection, a "force show" that clears one connection's count, and
 * obscure/reveal (hidden until the mouse moves). The cursor is drawn when no count is set, it is not obscured and ws_cursor_show is on. */
void ws_cursor_hide(ws_server *, uint32_t cid);
void ws_cursor_unhide(ws_server *, uint32_t cid, int force);
void ws_server_set_splash(ws_server *, int on);          /* the boot screen (a pear on black) while no desktop window is on the screen */
void ws_cursor_obscure(ws_server *, uint32_t cid);
void ws_cursor_reveal(ws_server *, uint32_t cid);

/* Renderer interface for GPU compositors: a back-to-front walk over the on-screen windows with everything a renderer needs to draw one
 * (geometry, opacity, corner radius, pixels, shadow layer, damage since the last frame). */
/* one glass shape: a rounded rectangle (window-relative) of a window and its style (1 regular, 2 clear; 0 = unused slot). A window has up to WS_GLASS_MAX shapes; the compositor melts the ones that touch */
/* WS_GLASS_KEYS: the keys of a glassBackground filter (CA atoms 0x14d..0x1af, QuartzCore's GlassBackgroundFilter, Solarium docs/CONTROLCENTER-GLASS.md): p[key - 0x14d] = up to 4 numbers; has_params 0 = none (the compositor's own material) */
#define WS_GLASS_KEY0 0x14d
#define WS_GLASS_KEYS 100
#define WS_GLASS_ELEMS 8
#define WS_GLASS_FILLS 4	/* the vibrantColorMatrix fills of a glass shape: each the 20 numbers of its matrix and the colour of its layer (r, g, b, a, the opacity in a) */
typedef struct { ws_rect rect; int radius, mode; int has_params; float p[WS_GLASS_KEYS][4]; unsigned char set[WS_GLASS_KEYS]; float src_blur; int has_under; int nfill; float fill[WS_GLASS_FILLS][24]; uint64_t backdrop_id; int owner; int nel; int el[WS_GLASS_ELEMS][5]; float smooth; } ws_glass;	/* backdrop_id / owner: the CABackdropLayer of the glass and its client (pid): the render server reports the luma of its backdrop (0x9dd9) */	/* has_under / under_m: a vibrantColorMatrix layer of the shape drawn before its glass (SwiftUI's tile): applied to the backdrop the glass reads */	/* src_blur: the inputRadius of the gaussianBlur backdrop the shape's glass reads (SwiftUI's container: its blur feeds the glass and is not drawn itself), 0 none */
#define WS_GLASS_MAX 32
typedef struct {
	ws_wid id;
	ws_rect frame;
	float alpha;
	int corner_radius;              /* from the window's shadow settings; 0 if none */
	int no_stroke;                  /* the window has the shadow properties of AppKit (SetWindowShadowProperties): its edge is the rim of the shadow, no extra dark 1 px stroke */
	int level;                      /* the window level (the desktop picture: the menu bar scrim darkens it, see ws_menubar_scrim) */
	int active;                     /* the window that gets the active shadow */
	const ws_surface *pixels;       /* committed bound content if any, else the backing store (CPU view) */
	uint32_t buffer_id;             /* registered buffer the pixels come from, 0 for the backing store */
	const ws_surface *shadow;       /* premultiplied shadow layer or NULL; drawn above the window at (shadow_x, shadow_y) */
	int shadow_x, shadow_y;
	uint32_t shadow_gen;            /* changes whenever the shadow layer is rebuilt */
	ws_rect damage;                 /* union of the dirty rectangles since the last frame, window-local */
	int has_damage, full_damage;    /* full_damage: the whole content changed (new window, resize, new buffer) */
	int blur_radius;        /* background blur radius in points behind this window, 0 = none */
	int invert;                     /* CIColorInvert filter */
	int has_xf; float xf[6];        /* SetWindowTransform: a b c d tx ty about the window centre */
	const ws_glass *glass; int nglass;   /* the glass shapes of the window (window-relative), NULL / 0 = none */
	const ws_surface *under; int has_under;   /* what of the window's content lies below its glass (drawn before the glass, which reads it) */
	float brightness;               /* SetWindowListBrightness: colour channels are multiplied by it (1 = unchanged) */
	const float *mesh; int mcols, mrows;   /* SetWindowWarp: srcX srcY dstX dstY per point in pixels, y up (NULL = none) */
} ws_visit;
typedef void (*ws_visit_fn)(void *ctx, const ws_visit *v);
void ws_server_walk(ws_server *, ws_visit_fn fn, void *ctx);              /* bottom to top, on-screen windows only */
void ws_window_damage(ws_server *, ws_wid, const ws_rect *r);            /* r = NULL: the whole content changed */
void ws_server_clear_damage(ws_server *);                                /* after a frame was rendered */
void ws_draw_cursor(ws_server *, ws_surface *screen);                    /* software cursor onto a rendered frame */
/* The cursor is independent of every window buffer: an image with a hotspot and a position. A KMS backend puts the image on the hardware
 * cursor plane and only moves it; the software path blends it onto the finished frame. */
const ws_surface *ws_cursor_image(ws_server *, int *hot_x, int *hot_y);
uint32_t ws_cursor_serial(const ws_server *);                            /* changes when the image changes */
int ws_cursor_visible(const ws_server *);
void ws_server_set_cursor_image(ws_server *, const ws_surface *img, int hot_x, int hot_y);
/* Standard shapes: 0 arrow, 1 I-beam, 2 pointing hand, 3 crosshair, 4 resize left-right, 5 up-down, 6 NW-SE, 7 NE-SW, 8 open hand, 9 closed hand, 10 move */
int ws_cursor_shape_count(void);
ws_surface *ws_cursor_shape_image(int shape, int *hot_x, int *hot_y);       /* NULL for the arrow / unknown; free with ws_surface_free */
int ws_server_cursor_shape(const ws_server *);                    /* the standard shape in use (0: the arrow) */
void ws_server_set_cursor_shape(ws_server *, int shape);   /* copies; NULL restores the default arrow */
void ws_compose_scene(ws_server *, ws_surface *screen);                  /* windows only, no cursor */
void ws_compose_scene_full(ws_server *, ws_surface *screen);             /* the same, every pixel and no damage tracking (the reference for tests) */
const char *ws_server_plain(const ws_server *);                          /* NULL: the frame is only what ws_server_walk shows; else what else is on (a fade, zoom, ...) */
int ws_server_frame_begin(ws_server *, ws_surface *screen, ws_rect *r);  /* the damage tracking of ws_compose_scene for another compositor: 0 nothing changed, 1 draw *r */
void ws_server_frame_end(ws_server *, ws_surface *screen, ws_rect r);
/* The software compositor composes only what changed since the last frame on the same surface. After a frame: the rectangle that changed (the pointer and overlays drawn since included) so that a
 * backend copies no more than that (returns 0 when the whole surface changed); ws_server_overdraw tells it about pixels drawn on the surface after the composition (the overlay); force_full makes the next frame whole. */
int ws_server_present_rect(const ws_server *, ws_rect *r);
void ws_server_overdraw(ws_server *, ws_rect r);
void ws_server_force_full(ws_server *);
void ws_server_desktop_color(ws_server *, float rgb[3]);
int ws_server_chameleon_color(ws_server *, float rgb[3]);	/* the mean colour of the desktop picture (the tint of CAChameleonLayers), 0 while there is none */
/* system-wide frame rate (src/fps.c): every presented frame is reported, the rate is over the last second; ws_draw_fps puts "NN FPS | x.x ms" in the top right corner */
void ws_fps_frame(double compose_ms);
void ws_fps_rect(int screen_w, int *x, int *y, int *w, int *h);              /* the rectangle ws_draw_fps can draw in */
double ws_fps_rate(void);
double ws_fps_compose_ms(void);
unsigned long ws_fps_total(void);
void ws_draw_fps(ws_surface *img);
int ws_draw_text_small(ws_surface *img, int x, int y, const char *s, int scale);   /* 5x7 font; returns the x after the text */
void ws_glass_regions(ws_surface *img, const ws_glass *g, int n, int origin_x, int origin_y);
void ws_glass_field(const ws_glass *g, int ox, int oy, int x0, int y0, int W, int H, float *fd);	/* the distance field of a group of shapes over a W x H region at x0, y0: distance, gradient, 1 (glass_gpu.c) */
void ws_glass_block(const ws_glass *g, int sw, int sh, int W, int H, uint8_t *u);	/* the 320-byte constant block of QuartzCore's glass_background_sdf for a shape of sw x sh in a W x H backdrop (glass_gpu.c) */
/* the parameters of a glass slot's glassBackground filter (NULL: none) */
int ws_set_window_glass_params(ws_server *s, ws_wid id, int slot, const float (*p)[4], const unsigned char *set, float src_blur, int nfill, const float (*fill)[24], uint64_t backdrop_id, int owner);
ws_surface *ws_window_under(ws_server *s, ws_wid id, int w, int h);	/* the surface of what lies below the window's glass (made or resized on demand) */
void ws_window_set_has_under(ws_server *s, ws_wid id, int on);
extern ws_surface *ws_glass_pre; extern const ws_surface *ws_glass_under; extern int ws_glass_under_x, ws_glass_under_y;	/* while a window's glass is drawn: the screen before its under-glass content, that content and where it lies (a source blur applies to the screen part only) */
int ws_set_window_glass_group(ws_server *s, ws_wid id, int slot, int nel, const int (*el)[5], float smooth);	/* nel >= 2: the slot's shape is the smooth union (smoothness) of these rounded rectangles (window coordinates like the slot's rect); 0: a single shape */
/* the luma of a glass's backdrop changed (glass_gpu): sls_carender sends it to the client through carender-stub */
void ws_glass_luma(int owner, uint64_t backdrop_id, float luma) __attribute__((weak));
/* the glass material over a rounded rectangle of the screen image: blur, saturation, lens at the edge, specular rim (mode 1 regular, 2 clear) */
void ws_glass_region(ws_surface *img, ws_rect rect, int radius, int mode);
int ws_set_window_glass(ws_server *, ws_wid id, ws_rect rect_in_window, int radius, int mode);   /* slot 0; mode 0 removes it */
int ws_set_window_glass_slot(ws_server *, ws_wid id, int slot, ws_rect rect_in_window, int radius, int mode);
void ws_blur_region(ws_surface *img, ws_rect src, ws_rect write, float sigma);   /* gaussian blur of src (edges clamped at the image), only write is stored back */
float ws_blur_sigma(int radius);                                         /* radius in points -> gaussian sigma (estimate: radius / 2) */
/* Background blur behind a window (SetWindowBackgroundBlurRadius): radius in points (0..60), the compositor blurs what is behind the window before drawing it. */
int ws_set_window_blur(ws_server *, ws_wid, int radius, int flag, float amount);
int ws_window_blur(ws_server *, ws_wid, int *radius, int *flag, float *amount);
int ws_server_has_blur(ws_server *);                                     /* any on-screen window with a blur */

/* Backends. headless writes PPM; drm (FreeBSD KMS) comes next. */
/* Shadow generator. Model recovered from SkyLight's ShadowVerticalBlurRGBA shader (see docs/DESIGN.md).
 * All windows-space quantities are in pixels. radius = (int)(stdev * 2.8), as in WSWindowShadowSigmaToRadius. */
typedef struct {
	float stdev;            /* gaussian sigma of the diffuse shadow */
	float density;          /* diffuse shadow opacity */
	float vertical_offset;  /* diffuse shadow is shifted down by this many pixels */
	float rim_density;      /* thin outer rim, outside the window shape */
	float rim_radius;       /* rim blur radius (sigma = radius / 2.8) */
	float inner_rim_density;/* white rim inside the window edge */
	float inner_rim_radius;
	int rim_white;          /* outer rim colour: 1 white, 0 black */
} ws_shadow_params;

ws_shadow_params ws_shadow_defaults(int active);
/* Returns a (w+2*pad)x(h+2*pad) premultiplied BGRA surface for a rounded-rect window of w x h placed at
 * (pad,pad). Draw it at (x-pad, y-pad) on top of the window: the shadow is cut out of the window shape and the
 * inner rim lies inside it. Built in nine parts from a cached prototype when large enough. */
ws_surface *ws_shadow_make(int w, int h, int corner_radius, const ws_shadow_params *p, int *pad_out);
int ws_write_ppm(const ws_surface *s, const char *path);
/* The corner radius that a window corner mask (one byte of coverage per pixel; AppKit sends a small stretchable picture of one corner) stands for: 0 for none */
/* The scrim of the menu bar (macOS 26, measured on the real Finder desktop of the Mac VM against the same wallpaper without it): the bright parts of the desktop picture under the menu bar are pulled down
 * so that the menu titles stay legible, strongest in the bar and fading over the next 54 pixels; dark parts are left alone.  The same amount comes off all three channels:
 * amount(y, luma) = fade(y) * min(0.64 * (luma - 0.392), 0.2235), luma = (r + g + b) / 3 of the picture (0..1), fade = 1 down to y 6, a cubic to 0 at y 60.  GLSL twin: FS in compositor_gl.c. */
#define WS_SCRIM_HEIGHT 60
#define WS_DESKTOP_PICTURE_LEVEL(l) ((l) < -2147483603 && (l) > -2147483640)
float ws_menubar_scrim(float y, float luma);
/* The scrim exists for the light ink: over a picture bright enough for the dark ink (SkyLight sls_menubar.c: average luma >= 194) the real bar lightens the picture instead and nothing darkens it (measured on the Mac VM,
 * uniform greys 195..250: bar 209..250, no gradient below the bar).  Returns 1 when the setting changed (the caller damages the picture). */
int ws_menubar_scrim_enable(int on);
int ws_corner_radius_of_mask(const uint8_t *m, int w, int h);

#endif

/* test_alpha_follow: the render window that shows the content of a client's window is drawn with the alpha of that window.  AppKit hides a window of its own (a drag image that is not shown yet or
 * was dropped, a window that has faded out and is not ordered out yet) by setting the alpha of ITS window to 0; the pixels are in the render window above it, and that window kept alpha 1: the
 * content stayed on the screen, flat and without the client window's shadow and glass (docs/development/FINDER-PIXEL-DIFF.md, "ghost": stray traffic lights over the Dock, a second Finder window in
 * front of the first).  Also: a fade (0.5) shows in both, the system alpha counts too, the link ends with the parent's release and with parent 0. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ws.h"
static int fail;
#define CHECK(c, ...) do { if (!(c)) { fail++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)
typedef struct { ws_wid id[16]; float a[16]; int n; } list;
static void on_visit(void *ctx, const ws_visit *v) { list *l = ctx; if (l->n < 16) { l->id[l->n] = v->id; l->a[l->n++] = v->alpha; } }
static float alpha_of(ws_server *s, ws_wid id)
{
	list l; memset(&l, 0, sizeof l); ws_server_walk(s, on_visit, &l);
	for (int i = 0; i < l.n; i++) if (l.id[i] == id) return l.a[i];
	return -1;
}
int main(void)
{
	ws_server *s = ws_server_new(800, 600);
	ws_wid a = ws_create_window(s, (ws_rect){ 100, 100, 300, 200 }), r = ws_create_window(s, (ws_rect){ 100, 100, 300, 200 }), o = ws_create_window(s, (ws_rect){ 100, 100, 300, 200 });
	ws_order_window(s, a, WS_ABOVE, 0); ws_order_window(s, r, WS_ABOVE, a); ws_order_window(s, o, WS_ABOVE, a);
	CHECK(ws_window_set_ordering_parent(s, r, 1, a) == 0 && ws_window_set_alpha_parent(s, r, a) == 0, "the links are made");
	CHECK(alpha_of(s, r) == 1.0f, "render window at 1 while its window is at 1 (%g)", (double)alpha_of(s, r));
	ws_set_window_alpha(s, a, 0.0f);
	CHECK(alpha_of(s, r) == 0.0f, "the window hidden by alpha 0: its render window is hidden too (%g)", (double)alpha_of(s, r));
	CHECK(alpha_of(s, o) == 1.0f, "a window that only lies above it (no alpha link) keeps its alpha (%g)", (double)alpha_of(s, o));
	ws_set_window_alpha(s, a, 0.5f);
	CHECK(alpha_of(s, r) == 0.5f, "a fade shows in the render window (%g)", (double)alpha_of(s, r));
	ws_set_window_alpha(s, r, 0.5f);
	CHECK(alpha_of(s, r) == 0.25f, "its own alpha multiplies (%g)", (double)alpha_of(s, r));
	ws_set_window_alpha(s, r, 1.0f); ws_set_window_system_alpha(s, a, 0.5f);
	CHECK(alpha_of(s, r) == 0.25f, "the system alpha of the window counts too (%g)", (double)alpha_of(s, r));
	ws_set_window_system_alpha(s, a, 1.0f); ws_set_window_alpha(s, a, 1.0f);
	CHECK(alpha_of(s, r) == 1.0f, "back to 1 (%g)", (double)alpha_of(s, r));
	CHECK(ws_window_set_alpha_parent(s, r, r) != 0 && ws_window_set_alpha_parent(s, r, 9999) != 0, "a window is not its own parent, the parent must exist");
	ws_set_window_alpha(s, a, 0.0f); ws_window_set_alpha_parent(s, r, 0);
	CHECK(alpha_of(s, r) == 1.0f, "parent 0 ends the link (%g)", (double)alpha_of(s, r));
	ws_window_set_alpha_parent(s, r, a); ws_release_window(s, a);
	CHECK(alpha_of(s, r) == 1.0f, "the link ends with the release of the window (%g)", (double)alpha_of(s, r));
	printf(fail ? "test_alpha_follow: %d FAILED\n" : "test_alpha_follow: all passed\n", fail);
	return fail != 0;
}

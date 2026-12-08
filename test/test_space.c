/* test_space: the window server's full-screen space (the spaces of type 4 of SkyLight/server/sls_space.c reach it as ws_window_set_space / ws_server_set_space).  On the desktop (space 0) the windows of a
 * full-screen space are away; in the full-screen space only the windows that live in it show, and a window that is ordered with another one (the render window that shows a client's window lies in its ordering
 * group) lives where that window does. */
#include <stdio.h>
#include <stdlib.h>
#include "ws.h"
static int fail;
#define CHECK(c, ...) do { if (!(c)) { fail++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)
static ws_wid mk(ws_server *s, int x) { ws_wid w = ws_create_window(s, (ws_rect){ x, 100, 100, 100 }); ws_surface *b = ws_window_backing(s, w); if (b) ws_fill(b, (ws_rect){ 0, 0, 100, 100 }, 1, 1, 1, 1); ws_order_window(s, w, WS_ABOVE, 0); ws_window_damage(s, w, NULL); return w; }
int main(void)
{
	ws_server *s = ws_server_new(800, 600);
	ws_wid a = mk(s, 0), r = mk(s, 0), b = mk(s, 300);        /* a: the client's window, r: its render window (the same place), b: another window */
	ws_window_set_ordering_parent(s, r, 1, a);
	CHECK(ws_find_window(s, 50, 150) == r, "desktop: the render window is on top (%u)", (unsigned)ws_find_window(s, 50, 150));
	CHECK(ws_find_window(s, 350, 150) == b, "desktop: b shows");
	ws_window_set_space(s, a, 7); ws_server_set_space(s, 7);
	CHECK(ws_find_window(s, 50, 150) == r, "full-screen space: the render window of a shows with a (%u)", (unsigned)ws_find_window(s, 50, 150));
	CHECK(ws_find_window(s, 350, 150) == 0, "full-screen space: b (desktop) is away (%u)", (unsigned)ws_find_window(s, 350, 150));
	ws_server_set_space(s, 0);
	CHECK(ws_find_window(s, 50, 150) == 0, "desktop again: the windows of the full-screen space are away (%u)", (unsigned)ws_find_window(s, 50, 150));
	CHECK(ws_find_window(s, 350, 150) == b, "desktop again: b shows");
	ws_window_set_space(s, a, 0);
	CHECK(ws_find_window(s, 50, 150) == r, "left the full-screen space: a and its render window show again");
	printf(fail ? "test_space: %d FAILED\n" : "test_space: all passed\n", fail);
	return fail != 0;
}

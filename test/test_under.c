/* test_under: a window whose render context was split at a glass backdrop (the content below it is in the "under" surface) but that has no glass shape still shows that content.  The Open panel of an
 * application was blank: everything below the sidebar's backdrop of the hosted context went under, and under was drawn only for a window with glass. */
#include <stdio.h>
#include <stdint.h>
#include "ws.h"
int main(void)
{
	ws_server *srv = ws_server_new(640, 480); if (!srv) { printf("FAIL: no server\n"); return 1; }
	ws_rect f = { 100, 100, 200, 150 };
	ws_wid w = ws_create_window(srv, f); ws_order_window(srv, w, WS_ABOVE, 0);
	ws_surface *u = ws_window_under(srv, w, f.w, f.h), *screen = ws_surface_new(640, 480);
	if (!w || !u || !screen) { printf("FAIL: no window\n"); return 1; }
	for (int y = 0; y < u->h; y++) for (int x = 0; x < u->w; x++) { uint8_t *p = u->px + (size_t)y * u->stride + (size_t)x * 4; p[0] = 0; p[1] = 0; p[2] = 255; p[3] = 255; }
	ws_window_set_has_under(srv, w, 1);
	ws_compose_scene_full(srv, screen);
	const uint8_t *p = screen->px + (size_t)175 * screen->stride + (size_t)200 * 4;
	int ok = p[0] == 0 && p[1] == 0 && p[2] == 255;
	if (!ok) printf("FAIL: pixel %d %d %d, want the red of the content below the glass\n", p[2], p[1], p[0]);
	ws_surface_free(screen); ws_server_free(srv);
	if (ok) printf("test_under: ok\n");
	return ok ? 0 : 1;
}

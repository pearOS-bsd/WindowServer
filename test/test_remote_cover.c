/* test_remote_cover: what covers a remote view (the Open and Save panels; docs development/REMOTE-VIEWS.md).  A program that puts anything over the panel to catch a click meant for something else
 * makes the view obscured, and the panel's buttons stop acting until it is clean again. */
#include <stdio.h>
#include <unistd.h>
#include "ws.h"
static int fail;
#define CHECK(c, ...) do { if (!(c)) { fail++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)
static ws_wid client(ws_server *s, ws_rect f, uint32_t owner) { int fd = -1; ws_wid w = ws_create_window_fd(s, f, owner, &fd); if (fd >= 0) close(fd); return w; }
int main(void)
{
	ws_server *s = ws_server_new(800, 600);
	ws_rect f = { 100, 100, 300, 200 }, view = { 110, 110, 200, 100 }, over = { 150, 130, 40, 40 }, aside = { 500, 400, 40, 40 }, all = { 0, 0, 800, 600 };
	ws_wid host = client(s, f, 7), by = 0;
	ws_order_window(s, host, WS_ABOVE, 0);
	CHECK(!ws_window_rect_obscured(s, host, view, &by), "nothing above: not covered");
	CHECK(ws_window_drawn_trusted(s, host), "an opaque window without effects is drawn trusted");

	ws_wid below = client(s, all, 8);
	ws_order_window(s, below, WS_BELOW, host);
	CHECK(!ws_window_rect_obscured(s, host, view, &by), "a window below does not cover");

	ws_wid other = client(s, aside, 8);
	ws_order_window(s, other, WS_ABOVE, 0);
	CHECK(!ws_window_rect_obscured(s, host, view, &by), "a window above, beside the view, does not cover");

	/* another program's window over the view, fully transparent: as on the Mac, the frame counts */
	ws_wid evil = client(s, over, 8);
	ws_order_window(s, evil, WS_ABOVE, 0);
	CHECK(ws_window_rect_obscured(s, host, view, &by) && by == evil, "a transparent window of a program over the view covers it (by %u)", (unsigned)by);
	ws_set_window_alpha(s, evil, 0.0f);
	CHECK(ws_window_rect_obscured(s, host, view, &by), "also at alpha 0");
	ws_order_window(s, evil, WS_OUT, 0);
	CHECK(!ws_window_rect_obscured(s, host, view, &by), "ordered out: clean again");

	ws_order_window(s, evil, WS_ABOVE, 0);
	ws_set_window_trusted_for_obscuring(s, evil, 1);
	CHECK(!ws_window_rect_obscured(s, host, view, &by), "a window that is trusted for obscuring (the Dock's) does not count");
	ws_set_window_trusted_for_obscuring(s, evil, 0);
	CHECK(ws_window_rect_obscured(s, host, view, &by), "unmarked: it counts again");
	ws_order_window(s, evil, WS_OUT, 0);

	/* a render window (no owner): it counts where it has pixels */
	ws_wid render = ws_create_window(s, all);
	ws_order_window(s, render, WS_ABOVE, 0);
	CHECK(!ws_window_rect_obscured(s, host, view, &by), "a transparent full screen render window does not cover");
	ws_surface *px = ws_window_backing(s, render);
	CHECK(px && px->px, "backing");
	if (px && px->px) {
		px->px[(size_t)150 * px->stride + 160 * 4 + 3] = 1;
		CHECK(ws_window_rect_obscured(s, host, view, &by) && by == render, "one pixel over the view covers it");
		px->px[(size_t)150 * px->stride + 160 * 4 + 3] = 0;
		px->px[(size_t)400 * px->stride + 600 * 4 + 3] = 255;
		CHECK(!ws_window_rect_obscured(s, host, view, &by), "pixels elsewhere do not");
	}

	CHECK(ws_window_rect_obscured(s, host, (ws_rect){ 700, 100, 200, 50 }, &by), "partly off the screen: covered");
	ws_set_window_alpha(s, host, 0.5f);
	CHECK(ws_window_drawn_trusted(s, host), "a translucent window stays drawn trusted, as on the Mac");
	ws_order_window(s, host, WS_OUT, 0);
	CHECK(ws_window_rect_obscured(s, host, view, &by), "a window that is not on the screen shows nothing");
	printf(fail ? "test_remote_cover: %d FAILED\n" : "test_remote_cover: all passed\n", fail);
	return fail != 0;
}

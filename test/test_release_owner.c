/* test_release_owner: ws_release_owner releases every window of a connection, also when releasing one window releases others first (the render windows that show it: SkyLight's
 * sls_render_window_released) and so moves the last window of the table into a place that was already passed.  A single pass left such a window behind: after a Control Center was
 * killed, the window of its Control Center item stayed on the screen and in the status bar's layout (e2e s01, docs/development/FINDER-E2E.md). */
#include <stdio.h>
#include <unistd.h>
#include "ws.h"
static int fail;
#define CHECK(c, ...) do { if (!(c)) { fail++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)
static ws_server *srv; static ws_wid parent_win, render_win;
static ws_wid mk(uint32_t owner) { int fd = -1; ws_rect f = { 0, 0, 40, 30 }; ws_wid w = ws_create_window_fd(srv, f, owner, &fd); if (fd >= 0) close(fd); return w; }
/* the hook the real server has: the render window of a released window goes with it */
void sls_render_window_released(ws_wid wid) { if (wid == parent_win && render_win) { ws_wid r = render_win; render_win = 0; ws_release_window(srv, r); } }
int main(void)
{
	srv = ws_server_new(1280, 800); if (!srv) { printf("FAIL: no server\n"); return 1; }
	render_win = mk(0);          /* table index 0: a render window of the server (owner 0) */
	parent_win = mk(5);          /* index 1: the client's window it shows */
	ws_wid stranger = mk(6);                                    /* index 2: a window of another client stays */
	ws_wid other = mk(5);                                       /* index 3, the last: another window of the same client, moved to index 0 when the render window goes (the pass was at index 1) */
	CHECK(ws_count_owned(srv, 5) == 2 && render_win && parent_win && other && stranger, "setup");
	ws_release_owner(srv, 5);
	CHECK(ws_count_owned(srv, 5) == 0, "%d windows of the connection are left (want 0)", ws_count_owned(srv, 5));
	CHECK(ws_count_owned(srv, 6) == 1, "the other connection's window was released");
	ws_release_owner(srv, 0);                                   /* owner 0 is the server itself: nothing is released by it */
	CHECK(ws_count_owned(srv, 6) == 1, "owner 0 released a window");
	ws_server_free(srv);
	if (fail) { printf("%d failed\n", fail); return 1; }
	printf("test_release_owner: all checks passed\n"); return 0;
}

/* test_shield: the login window's shield (server.c shield_update).  An opaque full screen window of root's at level 2000 gets the keyboard when it appears and keeps it: clicks, activation and key
 * requests of other windows do not move it; the keyboard goes back when the window is gone.  The clock of the login window (translucent) is not a shield. */
#include <stdio.h>
#include <unistd.h>
#include "ws.h"
static int fail;
#define CHECK(c, ...) do { if (!(c)) { fail++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)
static ws_server *srv;
extern int (*ws_owner_visible_hook)(uint32_t owner);
static int hook(uint32_t owner) { return owner == 9 ? 3 : 1; }      /* connection 9 is root's */
static ws_wid mk(uint32_t owner, int w, int h, int level, float alpha)
{
	int fd = -1; ws_rect f = { 0, 0, w, h }; ws_wid id = ws_create_window_fd(srv, f, owner, &fd); if (fd >= 0) close(fd);
	ws_set_window_level(srv, id, level); ws_set_window_alpha(srv, id, alpha); ws_order_window(srv, id, WS_ABOVE, 0); return id;
}
int main(void)
{
	srv = ws_server_new(1280, 800); if (!srv) { printf("FAIL: no server\n"); return 1; }
	ws_owner_visible_hook = hook;
	ws_wid app = mk(5, 600, 400, 0, 1);
	CHECK(ws_key_window(srv) == app && !ws_server_shielded(srv), "the application's window has the keyboard");
	ws_wid wall = mk(9, 1280, 800, 1999, 1);
	ws_wid login = mk(9, 1280, 800, 2000, 1);
	CHECK(ws_server_shielded(srv) && ws_key_window(srv) == login, "key %u, want the login window %u", (unsigned)ws_key_window(srv), (unsigned)login);
	ws_wid clock = mk(9, 1280, 800, 2000, 0.42f);
	CHECK(ws_key_window(srv) == login, "the clock took the keyboard");
	ws_server_mouse(srv, 640, 700, 1); ws_server_mouse(srv, 640, 700, 0);        /* the clock is on top: the click lands on it */
	CHECK(ws_key_window(srv) == login, "a click moved the keyboard to %u", (unsigned)ws_key_window(srv));
	uint32_t owner = 5;
	ws_activate_owners(srv, &owner, 1);
	CHECK(ws_key_window(srv) == login, "an activation moved the keyboard");
	CHECK(ws_set_key_window(srv, app) == 0 && ws_key_window(srv) == login, "a key request moved the keyboard");
	ws_release_window(srv, clock); ws_release_window(srv, login); ws_release_window(srv, wall);
	CHECK(!ws_server_shielded(srv) && ws_key_window(srv) == app, "key %u after the login window, want %u", (unsigned)ws_key_window(srv), (unsigned)app);
	ws_wid high = mk(5, 1280, 800, 2000, 1);
	CHECK(!ws_server_shielded(srv) && high, "a window that is not root's shields");
	ws_server_free(srv);
	if (fail) { printf("%d failed\n", fail); return 1; }
	printf("test_shield: all checks passed\n"); return 0;
}

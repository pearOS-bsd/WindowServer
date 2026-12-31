/* test_sheet_order: a window ordered above a window goes above its render windows too.  The render windows hold the window's own pixels (on the Mac there is one window), so a sheet placed between the
 * window and its render window is drawn under the parent's content and never seen (the Save sheet of TextEdit). */
#include <stdio.h>
#include <string.h>
#include "ws.h"
static ws_wid rw, bound;
ws_wid sls_render_bound_window(ws_wid w) { return w == rw ? bound : 0; }	/* overrides the weak one of server.c */
static int fail;
#define CHECK(c, ...) do { if (!(c)) { fail++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)
typedef struct { ws_wid id[16]; int n; } list;
static void on_visit(void *ctx, const ws_visit *v) { list *l = ctx; if (l->n < 16) l->id[l->n++] = v->id; }
static int pos(ws_server *s, ws_wid id)	/* place in the drawing order, the lowest first */
{
	list l; memset(&l, 0, sizeof l); ws_server_walk(s, on_visit, &l);
	for (int i = 0; i < l.n; i++) if (l.id[i] == id) return i;
	return -1;
}
int main(void)
{
	ws_server *s = ws_server_new(800, 600);
	ws_rect f = { 100, 100, 300, 200 };
	ws_wid a = ws_create_window(s, f), r = ws_create_window(s, f), sheet = ws_create_window(s, f);
	rw = r; bound = a;
	ws_order_window(s, a, WS_ABOVE, 0); ws_order_window(s, r, WS_ABOVE, a);
	CHECK(pos(s, a) < pos(s, r), "the render window is above its window");
	ws_order_window(s, sheet, WS_ABOVE, a);
	CHECK(pos(s, r) < pos(s, sheet), "a window ordered above the parent is above the parent's content");
	ws_window_set_ordering_parent(s, r, 1, a); ws_window_set_ordering_parent(s, sheet, 1, a);
	ws_order_window(s, a, WS_ABOVE, 0);
	CHECK(pos(s, a) < pos(s, r) && pos(s, r) < pos(s, sheet), "the group keeps the order when the parent is raised (%d %d %d)", pos(s, a), pos(s, r), pos(s, sheet));
	ws_order_window(s, r, WS_ABOVE, a);
	CHECK(pos(s, a) < pos(s, r) && pos(s, r) < pos(s, sheet), "the render window ordered again stays under the sheet (%d %d %d)", pos(s, a), pos(s, r), pos(s, sheet));
	printf(fail ? "test_sheet_order: %d FAILED\n" : "test_sheet_order: all passed\n", fail);
	return fail != 0;
}

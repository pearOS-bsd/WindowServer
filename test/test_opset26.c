/* Transaction operations of the SkyLight of macOS 26.7.2 (WSD_OPSET=26: the server numbers the operations above 54 as that SkyLight does).  Run with
 *   WSD_OPSET=26 sh test/run_one.sh test_opset26
 * AppKit of macOS 26 places every pop-up menu window (a context menu, an NSPopUpButton's menu, a menu of a program that is not the active one) with SetWindowOriginRelativeToWindow (operation 65)
 * and then sets its level (6) and orders it in (1) in the same stream; an operation the server did not decode ended the stream, so the menu was never moved to its place, raised or shown.  The bytes
 * of the stream are those of a context menu captured on pearOS (decompiled encoder: PKGTransactionSetWindowOriginRelativeToWindow). */
#include "ws_client.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

int main(void)
{
	const char *e = getenv("WSD_OPSET");
	if (!e || atoi(e) != 26) { printf("test_opset26: needs WSD_OPSET=26 in the server's environment (sh test/run_one.sh with WSD_OPSET=26): skipped\n"); return 0; }
	ws_conn *c = ws_connect(NULL);
	if (!c) return 1;
	ws_win base, menu, kid;
	CHECK(ws_win_create(c, (ws_rect){ 200, 272, 480, 328 }, 0, &base) == 0);
	CHECK(ws_win_create(c, (ws_rect){ 0, 0, 168, 141 }, 0, &menu) == 0);
	CHECK(ws_win_create(c, (ws_rect){ 0, 0, 50, 50 }, 0, &kid) == 0);
	{ /* the menu window: origin = base origin + (100, 171), then level 101, then ordered in; the flag byte 0 */
		uint8_t st[128]; size_t n = 0;
		st[n++] = 65; n += ws_tx_packed(st + n, base.id); n += ws_tx_packed(st + n, menu.id); n += ws_tx_double(st + n, 100.0); n += ws_tx_double(st + n, 171.0); st[n++] = 0;
		st[n++] = 6; n += ws_tx_packed(st + n, menu.id); n += ws_tx_packed(st + n, 101);
		st[n++] = 1; n += ws_tx_packed(st + n, menu.id); st[n++] = 1; n += ws_tx_packed(st + n, 0);
		st[n++] = 0xff;
		CHECK(ws_transaction_commit(c, st, n, 1) == 0);
		ws_rect fr; int lv = -1;
		CHECK(ws_win_get_bounds(c, &menu, &fr) == 0 && fr.x == 300 && fr.y == 443);
		CHECK(ws_win_get_level(c, &menu, &lv) == 0 && lv == 101);
		int in = 0; CHECK(ws_win_is_ordered_in(c, &menu, &in) == 0 && in == 1);
	}
	{ /* with the flag the window follows the base (movement parent); the base moves, the child goes along */
		uint8_t st[128]; size_t n = 0; ws_rect fr;
		st[n++] = 65; n += ws_tx_packed(st + n, base.id); n += ws_tx_packed(st + n, kid.id); n += ws_tx_double(st + n, 10.0); n += ws_tx_double(st + n, -5.0); st[n++] = 1; st[n++] = 0xff;
		CHECK(ws_transaction_commit(c, st, n, 1) == 0);
		CHECK(ws_win_get_bounds(c, &kid, &fr) == 0 && fr.x == 210 && fr.y == 267);
		CHECK(ws_win_move(c, &base, 300, 300) == 0);
		CHECK(ws_win_get_bounds(c, &kid, &fr) == 0 && fr.x == 310 && fr.y == 295);
	}
	{ /* movement group and ordering group operations (83, 84, 85, 87, 88, 89) are decoded: the stream after them is still applied */
		uint8_t st[128]; size_t n = 0; int lv = -1;
		st[n++] = 84; n += ws_tx_packed(st + n, base.id); n += ws_tx_packed(st + n, kid.id);
		st[n++] = 87; n += ws_tx_packed(st + n, kid.id); st[n++] = 1; n += ws_tx_packed(st + n, base.id);
		st[n++] = 88; n += ws_tx_packed(st + n, kid.id);
		st[n++] = 85; n += ws_tx_packed(st + n, base.id);
		st[n++] = 89; n += ws_tx_packed(st + n, base.id);
		st[n++] = 6; n += ws_tx_packed(st + n, kid.id); n += ws_tx_packed(st + n, 9);
		st[n++] = 0xff;
		CHECK(ws_transaction_commit(c, st, n, 1) == 0);
		CHECK(ws_win_get_level(c, &kid, &lv) == 0 && lv == 9);
	}
	{ /* a window that is not ours is left alone (no rights), the operation is still decoded */
		uint8_t st[64]; size_t n = 0;
		st[n++] = 65; n += ws_tx_packed(st + n, 99999); n += ws_tx_packed(st + n, menu.id); n += ws_tx_double(st + n, 1.0); n += ws_tx_double(st + n, 2.0); st[n++] = 0; st[n++] = 0xff;
		CHECK(ws_transaction_commit(c, st, n, 1) == 0);
		ws_rect fr; CHECK(ws_win_get_bounds(c, &menu, &fr) == 0 && fr.x == 300 && fr.y == 443);
	}
	{ /* EnsureSpaceSwitchToActiveProcess (112) has no arguments: the operations after it (AppKit: the order-front) are still applied */
		uint8_t st[64]; size_t n = 0; int lv = -1, in = 0;
		ws_win w; CHECK(ws_win_create(c, (ws_rect){ 10, 10, 40, 40 }, 0, &w) == 0);
		st[n++] = 112;
		st[n++] = 6; n += ws_tx_packed(st + n, w.id); n += ws_tx_packed(st + n, 7);
		st[n++] = 91; n += ws_tx_packed(st + n, w.id); n += ws_tx_packed(st + n, 0); n += ws_tx_packed(st + n, 0); n += ws_tx_packed(st + n, 0);	/* OrderWindowGroupFrontConditionally */
		st[n++] = 0xff;
		CHECK(ws_transaction_commit(c, st, n, 1) == 0);
		CHECK(ws_win_get_level(c, &w, &lv) == 0 && lv == 7);
		CHECK(ws_win_is_ordered_in(c, &w, &in) == 0 && in == 1);
	}
	/* truncated arguments are still refused */
	{ uint8_t st[4] = { 65, 0x10, 0x05, 0xff }; CHECK(ws_transaction_commit(c, st, 4, 0) == 1001); }
	ws_disconnect(c);
	if (failures) { printf("test_opset26: %d failures\n", failures); return 1; }
	printf("test_opset26: ok\n");
	return 0;
}

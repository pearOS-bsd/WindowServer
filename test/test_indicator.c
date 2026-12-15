/* The privacy indicator: who may switch it on, that it lasts as long as the connection, which colour wins, that it is drawn on top. */
#include "ws_indicator.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

static int entitled_pid_camera = 100, entitled_pid_mic = 200;
static int fake_entitled(int pid, int kind) { return (kind == WS_IND_CAMERA && pid == entitled_pid_camera) || (kind == WS_IND_MIC && pid == entitled_pid_mic); }

static int req(uint32_t owner, int pid, uint32_t kind, uint32_t on)
{
	uint8_t m[0x28]; memset(m, 0, sizeof m); memcpy(m + 0x20, &kind, 4); memcpy(m + 0x24, &on, 4);
	return ws_ind_request(owner, pid, m, sizeof m, 0x28);
}
static uint8_t px(ws_surface *s, int x, int y, int ch) { return s->px[(size_t)y * s->stride + (size_t)x * 4 + ch]; }

int main(void)
{
	ws_surface s = { .w = 400, .h = 100, .stride = 400 * 4 }; s.px = calloc(1, s.stride * s.h);
	for (size_t i = 0; i < s.stride * s.h; i += 4) { s.px[i] = 0x80; s.px[i + 1] = 0x80; s.px[i + 2] = 0x80; s.px[i + 3] = 0xff; }
	int cx = 400 - 24, cy = 11;

	/* the default answer without a system to ask (this test is not on a protected FreeBSD): nobody is entitled */
	CHECK(req(1, 100, WS_IND_CAMERA, 1) == 0x3f2); CHECK(ws_ind_mask() == 0);
	ws_ind_entitled = fake_entitled;

	CHECK(req(1, 999, WS_IND_CAMERA, 1) == 0x3f2);                    /* a program without the entitlement */
	CHECK(req(1, 100, WS_IND_MIC, 1) == 0x3f2);                       /* the camera entitlement does not give the microphone */
	CHECK(req(1, 100, 7, 1) == 1001); CHECK(req(1, 100, WS_IND_CAMERA, 2) == 1001);
	CHECK(ws_ind_request(1, 100, (uint8_t[0x20]){ 0 }, 0x20, 0x20) == -304);   /* a bad size */
	CHECK(ws_ind_mask() == 0); ws_ind_draw(&s, 1); CHECK(px(&s, cx, cy, 1) == 0x80);   /* nothing drawn */

	unsigned g0 = ws_ind_generation();
	CHECK(req(1, 100, WS_IND_CAMERA, 1) == 0); CHECK(ws_ind_mask() == WS_IND_CAMERA); CHECK(ws_ind_generation() != g0);
	ws_ind_draw(&s, 1);
	CHECK(px(&s, cx, cy, 2) == 0x30 && px(&s, cx, cy, 1) == 0xd1 && px(&s, cx, cy, 0) == 0x58);   /* green (BGRA) */
	CHECK(px(&s, cx + 30, cy, 1) == 0x80);                            /* only the dot */

	unsigned g1 = ws_ind_generation(); CHECK(req(1, 100, WS_IND_CAMERA, 1) == 0 && ws_ind_generation() == g1);   /* the same twice: no change */
	CHECK(req(2, 200, WS_IND_MIC, 1) == 0); CHECK(ws_ind_mask() == (WS_IND_CAMERA | WS_IND_MIC));
	ws_ind_draw(&s, 1); CHECK(px(&s, cx, cy, 1) == 0xd1);             /* the camera's green wins over the orange */

	/* the connection of the camera daemon closes (crash): the dot goes, the microphone's stays */
	ws_ind_owner_cleanup(1); CHECK(ws_ind_mask() == WS_IND_MIC);
	for (size_t i = 0; i < s.stride * s.h; i += 4) { s.px[i] = s.px[i + 1] = s.px[i + 2] = 0x80; }
	ws_ind_draw(&s, 1); CHECK(px(&s, cx, cy, 2) == 0xff && px(&s, cx, cy, 1) == 0x9f);   /* orange */
	/* a program may not switch off what another connection switched on */
	CHECK(req(3, 200, WS_IND_MIC, 0) == 0); CHECK(ws_ind_mask() == WS_IND_MIC);
	CHECK(req(2, 200, WS_IND_MIC, 0) == 0); CHECK(ws_ind_mask() == 0);
	ws_ind_owner_cleanup(2); CHECK(ws_ind_mask() == 0);

	/* drawn at 2x */
	ws_surface b = { .w = 800, .h = 200, .stride = 800 * 4 }; b.px = calloc(1, b.stride * b.h);
	req(1, 100, WS_IND_CAMERA, 1); ws_ind_draw(&b, 2); CHECK(px(&b, 800 - 48, 22, 1) == 0xd1);
	ws_ind_owner_cleanup(1);

	if (failures) { printf("test_indicator: %d failures\n", failures); return 1; }
	printf("test_indicator: all passed\n"); return 0;
}

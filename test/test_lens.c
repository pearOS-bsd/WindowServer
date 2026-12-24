/* test_lens: a shape whose glassBackground filter is a clear lens (small blur, inner refraction: the Dock's bar) is drawn from the filter's values, whatever its height: the backdrop stays readable,
 * is taken from further inside at the edge, and the rim is lit.  Without the filter's values the same shape keeps the fitted material. */
#include <stdio.h>
#include <string.h>
#include "ws.h"

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)
static void key(ws_glass *g, int k, float v) { g->p[k - WS_GLASS_KEY0][0] = v; g->set[k - WS_GLASS_KEY0] = 1; }
static void stripes(ws_surface *s) { for (int y = 0; y < s->h; y++) for (int x = 0; x < s->w; x++) { uint8_t *p = s->px + (size_t)y * s->stride + (size_t)x * 4; p[0] = p[1] = p[2] = (x / 24) & 1 ? 230 : 20; p[3] = 255; } }
static int at(const ws_surface *s, int x, int y) { return s->px[(size_t)y * s->stride + (size_t)x * 4 + 1]; }
/* the contrast between the light and the dark stripe on a row */
static int contrast(const ws_surface *s, int y) { int d = at(s, 324, y) - at(s, 300, y); return d < 0 ? -d : d; }

int main(void)
{
	ws_surface *lens = ws_surface_new(640, 200), *fit = ws_surface_new(640, 200);
	static ws_glass g; g = (ws_glass){ { 40, 60, 560, 90 }, 22, 10 };
	stripes(fit); ws_glass_regions(fit, &g, 1, 0, 0);
	g.has_params = 1; key(&g, 0x164, 3); key(&g, 0x182, -60); key(&g, 0x183, 20); key(&g, 0x176, 0.075f); key(&g, 0x179, 0.9f); key(&g, 0x178, 1.06f);
	stripes(lens); ws_glass_regions(lens, &g, 1, 0, 0);
	CHECK(contrast(lens, 105) > 140);                             /* the middle: the stripes are readable */
	CHECK(contrast(lens, 105) > contrast(fit, 105) + 40);         /* and much clearer than the fitted small-control material */
	CHECK(at(lens, 300, 60) > at(lens, 300, 90) + 20);            /* the lit top rim over a dark stripe */
	CHECK(at(lens, 42, 105) != at(fit, 42, 105));
	int diff = 0; for (int x = 42; x < 60; x++) diff += (at(lens, x, 105) > 128) != (((x / 24) & 1) != 0);
	CHECK(diff > 0);                                              /* at the left edge the backdrop comes from further inside */
	ws_surface_free(lens); ws_surface_free(fit);
	if (failures) { printf("%d failure(s)\n", failures); return 1; } printf("test_lens: ok\n"); return 0;
}

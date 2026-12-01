/* test_boxpx: an image shown smaller than it is (the Dock's 128 px icons at 43 to 58 px) is averaged, not sampled: a fine pattern gives its mean, a flat colour stays exact at any ratio.  Includes ca_scene.c
 * for its static box_px. */
#include "../src/ca_scene.c"
static int fail;
#define CHECK(c, ...) do { if (!(c)) { fail++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)
int main(void)
{
	enum { W = 128 };
	uint8_t *px = malloc((size_t)W * W * 4);
	/* a 1 px checkerboard of opaque black and white */
	for (int y = 0; y < W; y++) for (int x = 0; x < W; x++) { uint8_t v = ((x + y) & 1) ? 255 : 0; uint8_t *p = px + ((size_t)y * W + x) * 4; p[0] = p[1] = p[2] = v; p[3] = 255; }
	img_t im = { W, W, 4, W * 4, px };
	for (int out = 40; out <= 64; out += 6) {
		double r, g, b, a; box_px(&im, out / 3, out / 2, out, out, &r, &g, &b, &a);
		CHECK(fabs(r - 0.5) < 0.04 && fabs(g - 0.5) < 0.04 && fabs(b - 0.5) < 0.04 && fabs(a - 1) < 1e-9, "checkerboard to %d px: %.3f %.3f %.3f %.3f (want 0.5 0.5 0.5 1)", out, r, g, b, a);
	}
	/* a flat premultiplied colour (half transparent red) at the ratio 128 : 58 */
	for (int i = 0; i < W * W; i++) { uint8_t *p = px + (size_t)i * 4; p[0] = 0; p[1] = 0; p[2] = 128; p[3] = 128; }
	for (int i = 0; i < 58; i += 17) {
		double r, g, b, a; box_px(&im, i, 57 - i, 58, 58, &r, &g, &b, &a);
		CHECK(fabs(r - 128 / 255.0) < 1e-6 && g == 0 && b == 0 && fabs(a - 128 / 255.0) < 1e-6, "flat colour at pixel %d: %.4f %.4f %.4f %.4f", i, r, g, b, a);
	}
	/* a hard edge keeps its position: the left half black, the right half white, 128 -> 64: pixel 31 black, 32 white, none in between */
	for (int y = 0; y < W; y++) for (int x = 0; x < W; x++) { uint8_t v = x < 64 ? 0 : 255; uint8_t *p = px + ((size_t)y * W + x) * 4; p[0] = p[1] = p[2] = v; p[3] = 255; }
	{ double r, g, b, a, r2; box_px(&im, 31, 10, 64, 64, &r, &g, &b, &a); box_px(&im, 32, 10, 64, 64, &r2, &g, &b, &a); CHECK(r < 0.01 && r2 > 0.99, "edge: %.3f %.3f", r, r2); }
	free(px);
	if (!fail) printf("boxpx: all checks passed\n");
	return fail != 0;
}

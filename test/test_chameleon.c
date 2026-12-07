/* test_chameleon: CAChameleonLayer (the "desktop tint" of NSVisualEffectView's materials).  CA::OGL::render_subclass(ChameleonLayer) paints a solid background of the render context's
 * chameleon colour at the layer's opacity, and nothing while the context has no colour.  Measured on the Mac in Dark: the material's fill 0.1176 (30) with the tint at opacity 0.1
 * (the byte 0x1a) over the clouds picture (mean 151 / 150 / 154) gives the window background 42 / 41 / 42.  Includes ca_scene.c for its static painter. */
#include "../src/ca_scene.c"
static int fail;
#define CHECK(c, ...) do { if (!(c)) { fail++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)
enum { CW = 40, CH = 40 };
static uint8_t cv[CW * CH * 4];
static void mk(uint64_t id, uint64_t parent, int grey, int op)
{
	layer_t *l = get(id);
	l->dd[0] = 0; l->dd[1] = 0; l->dd[4] = CW; l->dd[5] = CH; l->w = CW; l->h = CH;
	l->unk[0] = op; l->unk[3] = 1u << 24;
	if (grey >= 0) { l->any_col = 1; l->col[0] = l->col[1] = l->col[2] = grey / 255.0f; l->col[3] = 1; l->col[4] = 1; }
	if (parent) { layer_t *p = find(parent); p->subs[p->nsubs++] = id; }
}
static int src_on; static int src(float rgb[3]) { rgb[0] = 151 / 255.0f; rgb[1] = 150 / 255.0f; rgb[2] = 154 / 255.0f; return src_on; }
static void scene(void)
{
	ca_reset(); S = calloc(1, sizeof *S);
	mk(1, 0, -1, 0xff); mk(2, 1, 30, 0xff); mk(3, 1, -1, 0x1a);	/* window, fill 30, desktop tint at 0.1 */
	find(3)->cls = 'C';
	if (!scenes) { scenes = calloc(1, sizeof *scenes); capscenes = 1; }
	nscenes = 1; scenes[0] = S;
	ca_set_chameleon_source(src);
	ca_paint_scene(0, cv, CW, CH, CW * 4);
}
int main(void)
{
	const uint8_t *p = cv + ((size_t)20 * CW + 20) * 4;
	unlink("/tmp/ca-cham-picture");
	/* the default: pixel's neutral lift (0.47 x opacity), whatever the picture is: the Dark window background of the Mac, 42 */
	src_on = 1; scene();
	CHECK(abs(p[2] - 42) <= 1 && abs(p[1] - 42) <= 1 && abs(p[0] - 42) <= 1, "neutral tint over the fill: %d %d %d (Mac: 42 41 42)", p[2], p[1], p[0]);
	src_on = 0; scene();
	CHECK(abs(p[2] - 42) <= 1 && abs(p[1] - 42) <= 1 && abs(p[0] - 42) <= 1, "neutral tint without a picture colour: %d %d %d", p[2], p[1], p[0]);
	/* the colour of the desktop picture (touch /tmp/ca-cham-picture): the fill 30 + 0.1 x (151 150 154 - 30) = 42 41 42, and nothing while the context has no colour */
	{ FILE *f = fopen("/tmp/ca-cham-picture", "w"); if (f) fclose(f); }
	src_on = 1; scene();
	CHECK(abs(p[2] - 42) <= 1 && abs(p[1] - 41) <= 1 && abs(p[0] - 42) <= 1, "picture tint over the fill: %d %d %d (Mac: 42 41 42)", p[2], p[1], p[0]);
	src_on = 0; scene();
	CHECK(p[2] == 30 && p[1] == 30 && p[0] == 30, "picture mode, no chameleon colour: the layer paints nothing: %d %d %d", p[2], p[1], p[0]);
	unlink("/tmp/ca-cham-picture");
	ca_reset();
	if (fail) { printf("%d check(s) failed\n", fail); return 1; }
	printf("test_chameleon: ok\n");
	return 0;
}

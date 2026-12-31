/* test_masks_round: masksToBounds with a cornerRadius cuts a layer's sublayers at its rounded corners (Calculator's content view); without masksToBounds they stay square. */
#include "../src/ca_scene.c"
static int fail;
#define CHECK(c, ...) do { if (!(c)) { fail++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)
enum { CW = 100, CH = 100 };
static uint8_t cv[CW * CH * 4];
static void mk(uint64_t id, uint64_t parent, double x, double y, double w, double h, int red)
{
	layer_t *l = get(id);
	l->dd[0] = x; l->dd[1] = y; l->dd[4] = w; l->dd[5] = h; l->w = w; l->h = h;
	l->unk[0] = 0xff; l->unk[3] = 1u << 24;
	if (red) { l->any_col = 1; l->col[0] = l->col[3] = l->col[4] = 1; }
	if (parent) { layer_t *p = find(parent); p->subs[p->nsubs++] = id; }
}
static int alpha(int x, int y) { return cv[((size_t)y * CW + x) * 4 + 3]; }
static void paint(int masks)
{
	ca_reset(); S = calloc(1, sizeof *S); memset(cv, 0, sizeof cv);
	mk(1, 0, 0, 0, CW, CH, 0);
	mk(2, 1, 10, 10, 80, 80, 0); find(2)->cr = 26; if (masks) find(2)->unk[2] = CA_MASKS_TO_BOUNDS;
	mk(3, 2, 0, 0, 80, 80, 1);
	if (!scenes) { scenes = calloc(1, sizeof *scenes); capscenes = 1; }
	nscenes = 1; scenes[0] = S;
	ca_paint_scene(0, cv, CW, CH, CW * 4);
}
int main(void)
{
	paint(1);
	CHECK(alpha(10, 10) == 0 && alpha(89, 10) == 0 && alpha(10, 89) == 0 && alpha(89, 89) == 0, "the four corners are cut: %d %d %d %d", alpha(10, 10), alpha(89, 10), alpha(10, 89), alpha(89, 89));
	CHECK(alpha(50, 10) == 255 && alpha(10, 50) == 255 && alpha(50, 50) == 255, "edges and centre stay: %d %d %d", alpha(50, 10), alpha(10, 50), alpha(50, 50));
	paint(0);
	CHECK(alpha(10, 10) == 255, "without masksToBounds the corner stays: %d", alpha(10, 10));
	ca_reset();
	if (fail) { printf("%d check(s) failed\n", fail); return 1; }
	printf("test_masks_round: ok\n");
	return 0;
}

/* test_portal: CAPortalLayer in the painter (docs/development/FINDER-PIXEL-DIFF.md, "Portals of the glass Finder").  The flags of a portal are its nine booleans (bit 0 hidesSourceLayer, 1 matchesOpacity,
 * 2 matchesPosition, 3 matchesTransform, 4 allowsBackdropGroups ...): the portals of the glass views carry 0xd, those of NSScrollPocket's masks 0x1d, its replays 0x1 or 0.
 *   - the source of a 0xd portal within three levels of a glass backdrop is not drawn in place but on top of the glass layer that holds the portal and the backdrop (the contents stay sharp above the glass),
 *     below the layers that come after the glass layer in the tree (traffic lights, toolbar);
 *   - the source of a 0xd portal with no glass backdrop near it is painted in its place (where the portal would show it);
 *   - the source of a 0x1d portal (a mask: the black ShapeView of the pocket) is not drawn at all;
 *   - the source of a portal that does not hide it (flags 0 or 0x1d without bit 0) stays where it is.
 * Includes ca_scene.c for its static painter. */
#include "../src/ca_scene.c"
static int fail;
#define CHECK(c, ...) do { if (!(c)) { fail++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)
enum { CW = 200, CH = 100 };
static uint8_t cv[CW * CH * 4];
static void mk(uint64_t id, uint64_t parent, double x, double y, double w, double h, int r, int g, int b)
{
	layer_t *l = get(id);
	l->dd[0] = x; l->dd[1] = y; l->dd[4] = w; l->dd[5] = h; l->w = w; l->h = h;
	l->unk[0] = 0xff; l->unk[3] = 1u << 24;		/* opaque, anchor point 0 0: position = frame origin */
	if (r >= 0) { l->any_col = 1; l->col[0] = r / 255.0f; l->col[1] = g / 255.0f; l->col[2] = b / 255.0f; l->col[3] = 1; l->col[4] = 1; }
	if (parent) { layer_t *p = find(parent); p->subs[p->nsubs++] = id; }
}
static void portal(uint64_t id, uint64_t src, uint32_t fl) { layer_t *l = find(id); l->cls = 'P'; l->portal_src = src; l->portal_fl = fl; }
static void glass(uint64_t id) { layer_t *l = find(id); l->gp = calloc(100, sizeof *l->gp); l->gset = calloc(100, 1); }
static void paint(void)
{
	if (!scenes) { scenes = calloc(1, sizeof *scenes); capscenes = 1; }
	nscenes = 1; scenes[0] = S;
	ca_paint_scene(0, cv, CW, CH, CW * 4);
}
static uint32_t at(int x, int y) { const uint8_t *p = cv + ((size_t)y * CW + x) * 4; return p[3] ? (uint32_t)p[2] << 16 | p[1] << 8 | p[0] : 0; }
#define RED 0xff0000
#define GREEN 0x00ff00
#define BLUE 0x0000ff
/* cover_in: the blue cover is a sublayer of the glass layer 8 (after the backdrop), else a sibling of 8 that comes after it in the tree */
static void scene(uint32_t fl, int gl, int cover_in)
{
	ca_reset(); S = calloc(1, sizeof *S);
	/* window 1; view 2: [source 3 (red, 40 x 40 at 10, 50), glass layer 8 (SwiftUI's SDFLayer) > [holder 4 > portal 5, glass backdrop 6 or a plain layer, (cover 7)], (cover 7)] */
	mk(1, 0, 0, 0, CW, CH, -1, 0, 0);
	mk(2, 1, 0, 0, CW, CH, -1, 0, 0);
	mk(3, 2, 10, 50, 40, 40, 255, 0, 0);
	mk(8, 2, 0, 0, CW, CH, -1, 0, 0);
	mk(4, 8, 0, 0, CW, CH, -1, 0, 0);
	mk(5, 4, 0, 0, CW, CH, -1, 0, 0);
	mk(6, 8, 0, 0, 0, 0, -1, 0, 0);
	mk(7, cover_in ? 8 : 2, 10, 50, 40, 40, 0, 0, 255);
	if (gl) glass(6);
	portal(5, 3, fl);
}
int main(void)
{
	/* a pixel inside the source / cover: 20 from the left, 70 up from the bottom of a 100 high canvas = row 30 from the top */
	scene(0xd, 1, 1); paint();
	CHECK(at(20, 30) == RED, "glass portal (0xd): the source is drawn on top of its glass layer, over the cover that is inside it: %06x", at(20, 30));
	scene(0xd, 1, 0); paint();
	CHECK(at(20, 30) == BLUE, "glass portal (0xd): a layer after the glass layer in the tree (the traffic lights, the toolbar) stays above the contents: %06x", at(20, 30));
	scene(0xd, 1, 1); { FILE *f = fopen("/tmp/ca-nodefer", "w"); if (f) fclose(f); } paint(); remove("/tmp/ca-nodefer");
	CHECK(at(20, 30) == BLUE, "glass portal with /tmp/ca-nodefer: the source goes back to its place (the cover is above it): %06x", at(20, 30));
	scene(0x1d, 0, 1); paint();
	CHECK(at(20, 30) == BLUE, "pocket mask portal (0x1d, no glass): the source is not drawn: %06x", at(20, 30));
	scene(0x1d, 0, 1); find(7)->unk[0] = 0; paint();		/* cover invisible: what is under it shows */
	CHECK(at(20, 30) == 0, "pocket mask portal, cover hidden: nothing under it (the source is out): %06x", at(20, 30));
	scene(0x1, 0, 1); find(7)->unk[0] = 0; paint();
	CHECK(at(20, 30) == RED, "replay portal (0x1, matches nothing): the source stays in place: %06x", at(20, 30));
	scene(0xc, 1, 1); find(7)->unk[0] = 0; paint();
	CHECK(at(20, 30) == RED, "a portal that does not hide its source: the source stays in place: %06x", at(20, 30));
	/* SwiftUI's glass stand-in draws the portal alone, with no glass backdrop near it: the portal shows the source where it is, so it must not vanish */
	scene(0xd, 0, 1); find(7)->unk[0] = 0; paint();
	CHECK(at(20, 30) == RED, "portal 0xd with no glass near: the source stays visible: %06x", at(20, 30));
	ca_reset();
	if (fail) { printf("%d check(s) failed\n", fail); return 1; }
	printf("test_portal: ok\n");
	return 0;
}

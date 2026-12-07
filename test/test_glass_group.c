/* test_glass_group: the elements of one CASDFLayer are melted into one glass shape only when the smooth union has something to blend (gap <= smoothness / 2, or touching /
 * overlapping); the Finder toolbar's capsules (one NSGlassContainerView, smoothness 0, gaps of 17 points) stay separate shapes. */
#include "../src/ca_scene.c"
static int fail;
#define CHECK(c, ...) do { if (!(c)) { fail++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)
static ca_glass el(int x, int w, uint64_t sdf, float smooth) { ca_glass g; memset(&g, 0, sizeof g); g.x = x; g.y = 8; g.w = w; g.h = 36; g.radius = 18; g.mode = 10; g.sdf = sdf; g.smooth = smooth; return g; }
int main(void)
{
	ca_glass o[8]; int n;
	/* the toolbar of the Mac (window coordinates): back/forward 208 + 73, view 615 + 48, group 679 + 50, share/tags/action 747 + 110, search 875 + 37; smoothness 0 */
	o[0] = el(208, 73, 7, 0); o[1] = el(615, 48, 7, 0); o[2] = el(679, 50, 7, 0); o[3] = el(747, 110, 7, 0); o[4] = el(875, 37, 7, 0);
	n = glass_group(o, 5);
	CHECK(n == 5, "five separate capsules, got %d shapes", n);
	for (int i = 0; i < n; i++) CHECK(o[i].nel == 0, "capsule %d is a single shape (nel %d)", i, o[i].nel);
	CHECK(o[1].x == 615 && o[1].w == 48, "the second capsule keeps its rectangle (%d + %d)", o[1].x, o[1].w);
	/* touching or overlapping elements are one group even with smoothness 0 */
	o[0] = el(0, 40, 9, 0); o[1] = el(30, 40, 9, 0); o[2] = el(200, 40, 9, 0);
	n = glass_group(o, 3);
	CHECK(n == 2, "overlapping elements are one shape, the far one another (%d shapes)", n);
	CHECK(o[0].nel == 2 && o[0].x == 0 && o[0].w == 70, "the group holds both and spans 0..70 (nel %d, x %d, w %d)", o[0].nel, o[0].x, o[0].w);
	CHECK(o[1].nel == 0 && o[1].x == 200, "the far element stays alone");
	/* smoothness k melts what is within k / 2: gap 15 with k 40 melts, gap 25 does not */
	o[0] = el(0, 40, 3, 40); o[1] = el(55, 40, 3, 40); n = glass_group(o, 2);
	CHECK(n == 1 && o[0].nel == 2, "gap 15 with smoothness 40 melts (%d shapes)", n);
	o[0] = el(0, 40, 3, 40); o[1] = el(65, 40, 3, 40); n = glass_group(o, 2);
	CHECK(n == 2, "gap 25 with smoothness 40 stays apart (%d shapes)", n);
	/* elements of different layers never melt */
	o[0] = el(0, 40, 1, 100); o[1] = el(10, 40, 2, 100); n = glass_group(o, 2);
	CHECK(n == 2, "elements of different SDF layers stay apart (%d)", n);
	/* a shape that is no SDF element (sdf 0) is passed through */
	o[0] = el(0, 40, 0, 0); o[1] = el(10, 40, 0, 0); n = glass_group(o, 2);
	CHECK(n == 2 && o[0].nel == 0, "plain shapes are passed through (%d)", n);
	printf(fail ? "test_glass_group: %d FAILED\n" : "test_glass_group: all passed\n", fail);
	return fail != 0;
}

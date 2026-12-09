/* test_ringmove: a layer that moves between the contexts of one client.  AppKit's automatic focus ring is one layer for the process, put into the window that has the first responder: the Finder's
 * Connect to Server panel (an older context) took the ring that the Finder window (a newer context) had held, with a record that brings a new image (the 452 x 32 ring of the address field).
 * The window server ghosted that record (the rule for the late commit of a closed menu: an older context that touches a layer of a newer one), so the layer kept the 110 x 35 ring of the
 * window's rename editor and the panel drew it over its Favorite Servers list (e2e s30 after s25).  A record with contents of an older context takes the layer; a record without contents
 * (the hide and unhook of a closed menu) is still ghosted.  Includes ca_scene.c. */
#include "../src/ca_scene.c"
static int fail;
#define CHECK(c, ...) do { if (!(c)) { fail++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

int main(void)
{
	const uint64_t ring = 0x330ab0a870d72024ULL;
	int idx = -1;
	S = scene_for(9, &idx);
	/* the Finder window (context 240) holds the ring: 110 x 35 */
	cur_ctx = 240; layer_t *l = get(ring); l->w = 110; l->h = 35; l->dd[4] = 110; l->dd[5] = 35; l->rec = 1;
	/* the newer context lists the layer among the sublayers of one of its layers: a record with contents of the older context is still a late commit */
	cur_ctx = 240; { layer_t *par = get(0x1111); par->subs[0] = ring; par->nsubs = 1; }
	cur_ctx = 227; g_rec_contents = 1; layer_t *g0 = get(ring); g_rec_contents = 0;
	CHECK(g0 != l, "a record with contents went to a layer that the newer context still lists");
	cur_ctx = 240; { layer_t *par = get(0x1111); par->nsubs = 0; }
	/* the late commit of the older context 227 without contents: ghost, the layer is not touched */
	cur_ctx = 227; g_rec_contents = 0; layer_t *g = get(ring);
	CHECK(g != l, "a record without contents of an older context went to the layer of the newer one");
	CHECK(find(ring) == l && l->ctx == 240 && l->w == 110, "the layer of the newer context changed under a ghost");
	/* the same context with a new image (the ring of the address field): it takes the layer */
	cur_ctx = 227; g_rec_contents = 1; layer_t *t = get(ring); g_rec_contents = 0;
	CHECK(t == l && t->ctx == 227, "a record with contents of an older context did not take the layer (ctx %u)", (unsigned)t->ctx);
	CHECK(t->w == 0 && t->h == 0 && t->rec == 0, "the taken layer kept the old ring's size %gx%g (rec %d)", t->w, t->h, t->rec);
	CHECK(find(ring) == t, "the layer is gone");
	if (fail) { printf("test_ringmove: %d FAIL\n", fail); return 1; }
	printf("test_ringmove: ok\n");
	return 0;
}

/* test_roots: a client with many render contexts (the Finder: five menu bar images, and a window plus a context for every menu, sub-menu and pop-up AppKit ever opened; docs/development/MENUS.md, 6).
 * The 17th context used to get no root layer (MAXROOTS was 16): its window was an empty frame, so every menu of a long-running Finder after the first ten was empty.  Also: only the root whose
 * context committed is marked changed (the others are not painted again), and a context seen again keeps its root.  Includes ca_scene.c. */
#include "../src/ca_scene.c"
static int fail;
#define CHECK(c, ...) do { if (!(c)) { fail++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

/* a command stream message (id 0x9c42, not complex): 0x1c bytes of header, then seed, context id, time stamp, "set root layer" (op 7), end */
static int commit(uint32_t key, uint32_t ctx, uint64_t root)
{
	uint8_t m[0x1c + 16 + 1 + 8 + 1]; memset(m, 0, sizeof m);
	uint32_t id = 0x9c42; memcpy(m + 0x14, &id, 4);
	memcpy(m + 0x1c + 4, &ctx, 4);
	m[0x1c + 16] = 7; memcpy(m + 0x1c + 17, &root, 8);
	return ca_feed_key(key, m, sizeof m);
}
int main(void)
{
	const uint32_t client = 4242;
	int sc = -1;
	for (uint32_t c = 1; c <= 90; c++) { int s = commit(client, 1000 + c, 0x100000000ULL * c + 1); if (sc < 0) sc = s; CHECK(s == sc, "context %u went to scene %d, not %d", c, s, sc); }
	CHECK(sc >= 0, "no scene");
	CHECK(ca_scene_nroots(sc) == 90, "%d roots for 90 contexts (want 90)", ca_scene_nroots(sc));
	CHECK(ca_scene_root_ctx(sc, 16) == 1017, "the 17th root is context %u (want 1017)", (unsigned)ca_scene_root_ctx(sc, 16));
	CHECK(ca_scene_root_ctx(sc, 89) == 1090, "the last root is context %u (want 1090)", (unsigned)ca_scene_root_ctx(sc, 89));
	/* every new root is changed once, then clean */
	int first = 0, second = 0;
	for (int k = 0; k < 90; k++) first += ca_scene_root_take_dirty(sc, k);
	for (int k = 0; k < 90; k++) second += ca_scene_root_take_dirty(sc, k);
	CHECK(first == 90 && second == 0, "dirty roots: %d then %d (want 90 then 0)", first, second);
	/* a commit of one context changes its root only; a context seen again keeps its slot */
	commit(client, 1050, 0x100000000ULL * 50 + 1);
	int d = 0, which = -1;
	for (int k = 0; k < 90; k++) if (ca_scene_root_take_dirty(sc, k)) { d++; which = k; }
	CHECK(d == 1 && which == 49, "a commit of context 1050 changed %d roots (root %d), want 1 (root 49)", d, which);
	CHECK(ca_scene_nroots(sc) == 90, "%d roots after a commit of a known context (want 90)", ca_scene_nroots(sc));
	/* everything changed (an image queue frame, a hosted scene): all roots */
	ca_scene_dirty_all(sc); d = 0;
	for (int k = 0; k < 90; k++) d += ca_scene_root_take_dirty(sc, k);
	CHECK(d == 90, "dirty_all: %d roots (want 90)", d);
	/* there is no limit: the table grows with the contexts */
	for (uint32_t c = 91; c <= 1000; c++) commit(client, 1000 + c, 0x100000000ULL * c + 1);
	CHECK(ca_scene_nroots(sc) == 1000, "%d roots for 1000 contexts (want 1000)", ca_scene_nroots(sc));
	CHECK(ca_scene_root_ctx(sc, 999) == 2000, "the 1000th root is context %u (want 2000)", (unsigned)ca_scene_root_ctx(sc, 999));
	ca_reset();
	if (fail) { printf("%d check(s) failed\n", fail); return 1; }
	printf("test_roots: ok\n");
	return 0;
}

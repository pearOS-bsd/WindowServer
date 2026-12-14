/* test_ctxfree: a render context that is gone gives back everything it used (docs/development/MENUS.md, 6 and 7).
 * The Cocoa Finder (every AppKit program) keeps one CoreAnimation context for each window it makes: a menu, a sub-menu, a pop-up, a panel.  The context ends when the CAContext is released:
 * -[CAContext invalidate] hides its root layer and, when the last reference goes, CA::Context::destroy sends CASDeleteClient (message 0x9d0b, QuartzCore of macOS 26.7.2) to the render server, which deletes
 * the context with its layer tree.  Until 2026-12-02 the window server never did: the roots, layers and images of released windows stayed for ever, and a long session ran out of slots.
 * Here: a single context goes with all it owns (layers, shapes, gradients, images, image queues, root), what other contexts own stays, the root slot is taken by the next context, and 500 windows
 * opened and closed one after the other leave the scene as small as it was (the number of slots and the memory do not grow).  Includes ca_scene.c. */
#include "../src/ca_scene.c"
#include <sys/resource.h>
static int fail;
#define CHECK(c, ...) do { if (!(c)) { fail++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

/* a commit stream message (id 0x9c42, not complex): header, seed, context id, time stamp, "set root layer" (op 7), end */
static int commit(uint32_t key, uint32_t ctx, uint64_t root)
{
	uint8_t m[0x1c + 16 + 1 + 8 + 1]; memset(m, 0, sizeof m);
	uint32_t id = 0x9c42; memcpy(m + 0x14, &id, 4);
	memcpy(m + 0x1c + 4, &ctx, 4);
	m[0x1c + 16] = 7; memcpy(m + 0x1c + 17, &root, 8);
	return ca_feed_key(key, m, sizeof m);
}
/* what a window of AppKit makes: a root, `n` layers below it (one of them a shape layer, one a gradient), and an image for the root of 128 x 128 pixels */
static void make_window(int scene, uint32_t ctx, int n)
{
	uint64_t base = (uint64_t)ctx << 20;
	S = scenes[scene]; cur_ctx = ctx;
	layer_t *root = get(base + 1);
	root->w = 300; root->h = 200; root->dd[4] = 300; root->dd[5] = 200;
	for (int i = 0; i < n; i++) {
		layer_t *l = get(base + 2 + i);
		l->w = 10; l->h = 10; l->dd[4] = 10; l->dd[5] = 10;
		if (i == 0) { l->pshape = calloc(1, sizeof *l->pshape); l->pshape->types = malloc(4); l->pshape->pts = malloc(64); }
		if (i == 1) { l->grad = calloc(1, sizeof *l->grad); l->grad->v = malloc(40); l->grad->loc = malloc(8); }
		if (i == 2) { l->gp = calloc(100, sizeof *l->gp); l->gset = calloc(100, 1); }
		if (root->nsubs < MAXS) root->subs[root->nsubs++] = l->id;
	}
	img_t im; im.w = im.h = 128; im.bpp = 4; im.stride = 512; im.px = calloc(1, 512 * 128);
	root->img = base + 0xffff; setimg(root->img, &im);
}
static long rss_kb(void)
{
	struct rusage u; getrusage(RUSAGE_SELF, &u);
#ifdef __APPLE__
	return u.ru_maxrss / 1024;		/* macOS counts bytes */
#else
	return u.ru_maxrss;
#endif
}

int main(void)
{
	const uint32_t A = 4242, B = 4343;
	int root = -2, sa, sb;

	/* one context goes, the others stay */
	for (uint32_t c = 1; c <= 5; c++) { sa = commit(A, 100 + c, ((uint64_t)(100 + c) << 20) + 1); make_window(sa, 100 + c, 20); }
	sb = commit(B, 900, ((uint64_t)900 << 20) + 1); make_window(sb, 900, 20);
	CHECK(sa != sb, "two clients, one scene");
	CHECK(ca_scene_nroots(sa) == 5 && ca_scene_nlive_roots(sa) == 5, "%d roots (%d live) of client A, want 5", ca_scene_nroots(sa), ca_scene_nlive_roots(sa));
	{ int nl, ni; ca_scene_info(sa, &nl, &ni); CHECK(nl == 5 * 21 && ni == 5, "client A: %d layers, %d images (want 105 and 5)", nl, ni); }
	CHECK(ca_scene_context_release(A, 103, &root) == sa && root == 2, "released context 103: scene %d slot %d (want %d, 2)", sa, root, sa);
	{ int nl, ni; ca_scene_info(sa, &nl, &ni); CHECK(ni == 4, "client A: %d images after the release (want 4)", ni); CHECK(nl == 5 * 21, "the table of layers keeps its length while slots are in the middle (%d)", nl); }
	CHECK(ca_scene_nlive_roots(sa) == 4 && ca_scene_nroots(sa) == 5, "after the release: %d live roots, table length %d (want 4, 5)", ca_scene_nlive_roots(sa), ca_scene_nroots(sa));
	CHECK(ca_scene_root_ctx(sa, 2) == 0 && !ca_scene_root_used(sa, 2), "the slot 2 is free");
	CHECK(ca_scene_root_ctx(sa, 1) == 102 && ca_scene_root_ctx(sa, 3) == 104, "the roots next to it stay");
	{ S = scenes[sa]; CHECK(find(((uint64_t)103 << 20) + 1) == NULL, "the root layer of 103 is gone"); CHECK(find(((uint64_t)104 << 20) + 1) != NULL && find(((uint64_t)104 << 20) + 5) != NULL, "the layers of 104 stay"); }
	{ S = scenes[sb]; CHECK(find(((uint64_t)900 << 20) + 1) != NULL, "the other client is not touched"); }
	CHECK(ca_scene_context_release(A, 103, &root) == sa && root == -1, "released twice: slot %d (want -1)", root);
	CHECK(ca_scene_context_release(7777, 100, &root) == -1 && root == -1, "unknown client");
	/* the next context takes the free slot (the window server indexes its render windows by it) */
	sa = commit(A, 106, ((uint64_t)106 << 20) + 1); make_window(sa, 106, 20);
	CHECK(ca_scene_root_ctx(sa, 2) == 106 && ca_scene_nroots(sa) == 5, "the new context is in slot 2 (context %u, %d slots)", (unsigned)ca_scene_root_ctx(sa, 2), ca_scene_nroots(sa));
	{ int nl, ni; ca_scene_info(sa, &nl, &ni); CHECK(nl == 5 * 21 && ni == 5, "the new context reused the layers: %d layers, %d images", nl, ni); }
	/* the last roots going shortens the table */
	ca_scene_context_release(A, 105, &root); ca_scene_context_release(A, 104, &root);
	CHECK(ca_scene_nroots(sa) == 3 && ca_scene_nlive_roots(sa) == 3, "%d slots, %d live after the two last went (want 3, 3)", ca_scene_nroots(sa), ca_scene_nlive_roots(sa));
	/* an image that a layer of another context shows stays with it */
	{
		uint64_t shared = ((uint64_t)101 << 20) + 0xffff;
		S = scenes[sa]; cur_ctx = 106; layer_t *l = get(((uint64_t)106 << 20) + 2); l->img = shared;
		ca_scene_context_release(A, 101, &root);
		S = scenes[sa];
		CHECK(getimg(shared) != NULL, "the image of context 101 is still shown by a layer of 106");
		ca_scene_context_release(A, 106, &root);
		S = scenes[sa];
		CHECK(getimg(shared) == NULL, "and goes with 106");
	}
	/* a layer id that the next context uses again (AppKit frees a menu's layers and the heap gives the same ids to the next menu's: 24 openings of File lost the text of the rows) belongs to that
	 * context from its commit on: the old context's release (CASDeleteClient arrives later) and its delete record must not take it away (docs/development/MENUS.md 11) */
	{
		uint64_t id = ((uint64_t)107 << 20) + 50;
		S = scenes[sa]; cur_ctx = 107; layer_t *o = get(id); o->w = 20; o->h = 20;
		o->h = 20; o->img = 77; o->nsubs = 1;
		cur_ctx = 108; layer_t *n = get(id); n->w = 30;
		CHECK(n == o && n->ctx == 108, "the layer of 107 moved to the context 108 that committed it again");
		CHECK(n->h == 0 && n->img == 0 && n->nsubs == 0, "and starts with its defaults (a freed layer whose id was given again): h %g img %llu subs %d", n->h, (unsigned long long)n->img, n->nsubs);
		{ uint64_t hid = id + 1; cur_ctx = 107; layer_t *h = get(hid); h->cls = 'H'; h->hostctx = 9; h->w = 11; cur_ctx = 108; h = get(hid);
		  CHECK(h->ctx == 108 && h->w == 11 && h->hostctx == 9, "a host layer (CALayerHost) that moves to another context keeps its state"); }
		cur_ctx = 107; { layer_t *late = get(id); late->w = 99; late->unk[2] |= CA_HIDDEN; }		/* the late commit of the old menu */
		CHECK(find(id)->w == 30 && find(id)->ctx == 108, "a late commit of the older context 107 does not take the layer back (w %g ctx %u)", find(id)->w, (unsigned)find(id)->ctx);
		ca_scene_context_release(A, 107, &root);
		S = scenes[sa];
		CHECK(find(id) != NULL && find(id)->w == 30, "the old context's release left the layer that 108 committed");
		ca_scene_context_release(A, 108, &root);
		S = scenes[sa];
		CHECK(find(id) == NULL, "and it goes with 108");
	}
	/* the image queues of the text layers: 200 contexts (a Finder that opened a menu 200 times and keeps the contexts) each with 8 queues must all be known (the table was a fixed 32) */
	{
		S = scenes[sa];
		for (uint32_t c = 0; c < 200; c++) { cur_ctx = 3000 + c; for (int k = 0; k < 8; k++) queue_register(((uint64_t)c << 8) + k + 1, 70000 + (int)c, k); }
		int n = 0; for (int q = 0; q < MAXQ; q++) if (Q[q].used) n++;
		CHECK(n == 1600, "%d image queues registered, want 1600", n);
		for (uint32_t c = 0; c < 200; c++) ca_scene_context_release(A, 3000 + c, &root);
		n = 0; for (int q = 0; q < MAXQ; q++) if (Q[q].used) n++;
		CHECK(n == 0, "%d image queues left after every context went", n);
	}
	/* more images than three chunks hold (the File menu's 5th opening was the first to have more than 768 images in the scene): every image keeps its own pixels */
	{
		S = scenes[sa]; cur_ctx = 4000;
		for (uint64_t k = 1; k <= 1500; k++) { img_t im; im.w = 4; im.h = 4; im.bpp = 4; im.stride = 16; im.px = malloc(64); memset(im.px, (int)(k & 0xff), 64); setimg(0x7000000 + k, &im); }
		int bad = 0; for (uint64_t k = 1; k <= 1500; k++) { img_t *g = getimg(0x7000000 + k); if (!g || !g->px || g->px[0] != (uint8_t)(k & 0xff) || g->px[63] != (uint8_t)(k & 0xff)) bad++; }
		CHECK(bad == 0, "%d of 1500 images in the scene lost their pixels", bad);
		ca_scene_context_release(A, 4000, &root);
	}
	/* a layer that gets a new image (a new id) for every update, as the backing stores of the Dock and the desktop do: the images that no layer shows go (they filled the table for ever: 2.7 MB of
	 * resident memory a second in the window server of the GPU VM, and getimg walks the table for every layer it paints), the one that is shown stays with its pixels */
	{
		const uint32_t C = 7001, key = 5151; uint64_t rid = ((uint64_t)C << 20) + 1; int sc = commit(key, C, rid);
		S = scenes[sc]; cur_ctx = C; layer_t *l = get(rid);
		for (int k = 1; k <= 700; k++) {
			img_t im; im.w = 128; im.h = 128; im.bpp = 4; im.stride = 512; im.px = malloc(512 * 128); memset(im.px, k & 0xff, 512 * 128);
			S = scenes[sc]; cur_ctx = C; l->img = 0x9000000 + k; setimg(l->img, &im);
			if (k % 25 == 0) commit(key, C, rid);
		}
		commit(key, C, rid);
		{ int nl, ni; ca_scene_info(sc, &nl, &ni); CHECK(ni < 100, "%d images in the scene after 700 updates of one layer (want a few)", ni); }
		S = scenes[sc]; { img_t *g = getimg(l->img); CHECK(g && g->px && g->px[0] == (uint8_t)(700 & 0xff), "the image that the layer shows is still there with its pixels"); }
		ca_scene_context_release(key, C, &root);
	}
	/* the client goes: everything goes */
	ca_scene_drop(sa);
	{ int nl, ni; ca_scene_info(sa, &nl, &ni); CHECK(nl == 0 && ni == 0 && ca_scene_nroots(sa) == 0, "a dropped scene: %d layers, %d images, %d roots", nl, ni, ca_scene_nroots(sa)); }
	ca_reset();

	/* stress: 500 windows opened and closed one after the other, 20 of them open at any time (a client that keeps some menus and closes the others) */
	{
		int s = -1, slots_max = 0, layers_max = 0, images_max = 0; long rss0 = 0, rss1 = 0;
		for (uint32_t n = 0; n < 500; n++) {
			uint32_t ctx = 1000 + n;
			s = commit(A, ctx, ((uint64_t)ctx << 20) + 1); make_window(s, ctx, 60);
			if (n >= 20) { ca_scene_context_release(A, 1000 + n - 20, &root); }
			int nl, ni; ca_scene_info(s, &nl, &ni);
			if (ca_scene_nroots(s) > slots_max) slots_max = ca_scene_nroots(s);
			if (nl > layers_max) layers_max = nl;
			if (ni > images_max) images_max = ni;
			if (n == 100) rss0 = rss_kb();
		}
		rss1 = rss_kb();
		CHECK(ca_scene_nlive_roots(s) == 20, "%d live roots after the loop (want 20)", ca_scene_nlive_roots(s));
		CHECK(slots_max <= 21, "root slots grew to %d (want at most 21)", slots_max);
		CHECK(layers_max <= 21 * 61, "layer slots grew to %d (want at most %d)", layers_max, 21 * 61);
		CHECK(images_max <= 21, "images grew to %d (want at most 21)", images_max);
#ifndef __SANITIZE_ADDRESS__		/* the address sanitizer holds freed memory back: its size says nothing */
		CHECK(rss1 - rss0 < 4096, "the process grew by %ld KB between window 100 and window 500 (want under 4096)", rss1 - rss0);
#endif
		(void)rss0; (void)rss1;
		for (uint32_t n = 480; n < 500; n++) ca_scene_context_release(A, 1000 + n, &root);
		int nl, ni; ca_scene_info(s, &nl, &ni);
		CHECK(nl == 0 && ni == 0 && ca_scene_nroots(s) == 0 && ca_scene_nlive_roots(s) == 0, "all closed: %d layers, %d images, %d slots (want 0)", nl, ni, ca_scene_nroots(s));
		CHECK(scenes[s]->nlch == 0 && scenes[s]->nich == 0, "the chunks of the tables are given back (%d, %d)", scenes[s]->nlch, scenes[s]->nich);
	}
	ca_reset();

	/* 500 windows open together (a very long session of a program that never closes anything): nothing is refused */
	{
		int s = -1;
		for (uint32_t n = 0; n < 500; n++) { s = commit(A, 5000 + n, ((uint64_t)(5000 + n) << 20) + 1); make_window(s, 5000 + n, 30); }
		int nl, ni; ca_scene_info(s, &nl, &ni);
		CHECK(ca_scene_nroots(s) == 500 && nl == 500 * 31 && ni == 500, "500 windows open: %d roots, %d layers, %d images (want 500, 15500, 500)", ca_scene_nroots(s), nl, ni);
		for (uint32_t n = 0; n < 500; n++) ca_scene_context_release(A, 5000 + n, &root);
		ca_scene_info(s, &nl, &ni);
		CHECK(nl == 0 && ni == 0 && ca_scene_nroots(s) == 0, "all closed again: %d layers, %d images, %d roots", nl, ni, ca_scene_nroots(s));
	}
	ca_reset();
	if (fail) { printf("%d check(s) failed\n", fail); return 1; }
	printf("test_ctxfree: ok\n");
	return 0;
}

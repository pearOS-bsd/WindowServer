/* test_glass_host: the glass shapes of a context that a CALayerHost shows are the window's glass, at the place the painter draws them (the Open panel's sidebar lives in the panel service's context). */
#include "../src/ca_scene.c"
static int fail;
#define CHECK(c, ...) do { if (!(c)) { fail++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)
/* a command stream message that sets the root layer of a context (see test_roots.c) */
static int commit(uint32_t key, uint32_t ctx, uint64_t root)
{
	uint8_t m[0x1c + 16 + 1 + 8 + 1]; memset(m, 0, sizeof m);
	uint32_t id = 0x9c42; memcpy(m + 0x14, &id, 4);
	memcpy(m + 0x1c + 4, &ctx, 4);
	m[0x1c + 16] = 7; memcpy(m + 0x1c + 17, &root, 8);
	return ca_feed_key(key, m, sizeof m);
}
static layer_t *mk(int scene, uint64_t id, double cx, double cy, double w, double h)
{
	S = scenes[scene]; cur_ctx = 0;
	layer_t *l = get(id); l->dd[0] = cx; l->dd[1] = cy; l->w = w; l->h = h;
	return l;
}
int main(void)
{
	int app = commit(1, 11, 0x100), service = commit(2, 22, 0x200);
	CHECK(app >= 0 && service >= 0 && app != service, "scenes %d %d", app, service);
	mk(app, 0x100, 440, 224, 880, 448); mk(app, 0x101, 440, 224, 880, 448)->hostctx = 22;
	layer_t *r = mk(app, 0x100, 440, 224, 880, 448); r->subs[0] = 0x101; r->nsubs = 1;
	mk(service, 0x201, 150, 100, 100, 50)->cls = 'E';
	r = mk(service, 0x200, 440, 224, 880, 448); r->subs[0] = 0x201; r->nsubs = 1;
	ca_glass g[4];
	int n = ca_scene_glass(app, 0, 448, g, 4);
	CHECK(n == 1, "%d glass shapes, want 1", n);
	if (n == 1) CHECK(g[0].x == 100 && g[0].y == 323 && g[0].w == 100 && g[0].h == 50, "glass at %d,%d %dx%d, want 100,323 100x50", g[0].x, g[0].y, g[0].w, g[0].h);
	if (fail) { printf("%d check(s) failed\n", fail); return 1; }
	printf("test_glass_host: ok\n");
	return 0;
}

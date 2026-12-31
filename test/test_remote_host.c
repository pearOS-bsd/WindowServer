/* test_remote_host: a layer of the hosting program that is drawn over a CALayerHost (in the same layer tree, so no window is above) makes the hosted picture covered (docs development/REMOTE-VIEWS.md). */
#include "../src/ca_scene.c"
static int fail;
#define CHECK(c, ...) do { if (!(c)) { fail++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)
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
	layer_t *l = get(id); l->dd[0] = cx; l->dd[1] = cy; l->w = w; l->h = h; l->unk[0] = 0xff;	/* opacity 1 */
	return l;
}
static void colour(layer_t *l, float r) { l->any_col = 1; l->col[0] = r; l->col[1] = 0; l->col[2] = 0; l->col[3] = 1; l->col[4] = 1; }
static uint8_t px[200 * 100 * 4];
static int paint(int app, ca_host *out)
{
	memset(px, 0, sizeof px);
	ca_paint_root(app, 0, px, 200, 100, 200 * 4);
	return ca_painted_hosts(out, 4);
}
int main(void)
{
	int app = commit(1, 11, 0x100), service = commit(2, 22, 0x200);
	CHECK(app >= 0 && service >= 0 && app != service, "scenes %d %d", app, service);
	mk(app, 0x101, 100, 50, 200, 100)->hostctx = 22;
	colour(mk(app, 0x102, 100, 50, 40, 20), 1);
	layer_t *r = mk(app, 0x100, 100, 50, 200, 100); r->subs[0] = 0x101; r->nsubs = 1;
	colour(mk(service, 0x200, 100, 50, 200, 100), 0.5f);
	ca_host h[4] = { 0 };
	int n = paint(app, h);
	CHECK(n == 1 && h[0].ctx == 22, "one hosted context, got %d", n);
	CHECK(n == 1 && !h[0].covered && !h[0].faded, "nothing above: not covered (%d %d)", h[0].covered, h[0].faded);
	S = scenes[app]; r = find(0x100); r->subs[1] = 0x102; r->nsubs = 2;
	n = paint(app, h);
	CHECK(n == 1 && h[0].covered, "a sibling layer drawn over the host covers it");
	S = scenes[app]; r = find(0x100); r->subs[0] = 0x102; r->subs[1] = 0x101;
	n = paint(app, h);
	CHECK(n == 1 && !h[0].covered, "the same layer under the host does not");
	if (fail) { printf("test_remote_host: %d FAILED\n", fail); return 1; }
	printf("test_remote_host: ok\n");
	return 0;
}

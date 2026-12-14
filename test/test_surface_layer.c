/* test_surface_layer: CALayers whose contents are an IOSurface and whose bounds are 0 x 0 (RenderBox's surface layers, on the Mac too): the contents are
 * painted at their natural size, the piece contentsRect names, placed by contentsGravity (bits 12..15 of the second flag word) and by whether the layer's
 * coordinates are flipped; and the mark carender-stub sends for the port of a surface is told from the memory of a picture.  Includes ca_scene.c. */
#include "../src/ca_scene.c"
static int fail;
#define CHECK(c, ...) do { if (!(c)) { fail++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

/* an 8 x 8 picture whose pixel (x, y) is blue = 16 x, green = 16 y, opaque */
static void picture(uint64_t id)
{
	img_t im; im.w = im.h = 8; im.bpp = 4; im.stride = 32; im.px = malloc(256);
	for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) { uint8_t *p = im.px + y * 32 + x * 4; p[0] = (uint8_t)(16 * x); p[1] = (uint8_t)(16 * y); p[2] = 200; p[3] = 255; }
	setimg(id, &im);
}
/* paints the one layer (at the canvas's left edge, `y` above its bottom edge, the root being depth 0) on a 16 x 16 canvas: the box of what was painted */
static void box(int gravity, int flipped, int *x0, int *y0, int *x1, int *y1, uint8_t *first)
{
	static uint8_t px[16 * 16 * 4]; memset(px, 0, sizeof px);
	ca_canvas c; memset(&c, 0, sizeof c); c.px = px; c.w = 16; c.h = 16; c.stride = 64;
	layer_t *l = get(0x77);
	l->dd[0] = 8; l->dd[1] = 8; l->w = l->h = 0; l->img = 0x99; l->unk[0] = 0xff; l->unk[1] = (uint32_t)gravity << 12; l->unk[2] = flipped ? CA_FLIPPED : 0;
	l->has_crect = 1; l->crect[0] = 0.25; l->crect[1] = 0.5; l->crect[2] = 0.75; l->crect[3] = 0.75;	/* x 2..6, y 4..6 of the picture: 4 x 2 */
	paint_layer_f(&c, 0x77, 0, 0, 0, 0, 1.0, 1, 0, 16);
	*x0 = *y0 = 99; *x1 = *y1 = -1;
	for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x++) if (px[y * 64 + x * 4 + 3]) { if (x < *x0) *x0 = x; if (y < *y0) *y0 = y; if (x > *x1) *x1 = x; if (y > *y1) *y1 = y; }
	if (*x1 >= 0) memcpy(first, px + *y0 * 64 + *x0 * 4, 4);
}

static uint8_t *feed(void *ctx, int msg, int desc, size_t *sz)	/* port 0: nothing; port 1: the mark of a surface; port 2: the memory of a picture */
{
	(void)ctx; (void)msg;
	static int taken[3];
	if (desc > 2 || desc == 0 || taken[desc]) return NULL;
	taken[desc] = 1;
	uint8_t *p = malloc(12); uint32_t id = 4242;
	if (desc == 1) { memcpy(p, "IOSURFID", 8); memcpy(p + 8, &id, 4); } else memset(p, 7, 12);
	*sz = 12; return p;
}

/* a transaction as the payload of a context (command 8): in the stream, or (large: a length of all ones) in the message's out-of-line descriptor */
static uint8_t got[64]; static size_t got_n;
static void took(uint32_t key, uint32_t ctx, const uint8_t *txn, size_t n) { (void)key; (void)ctx; got_n = n; memcpy(got, txn, n < sizeof got ? n : sizeof got); }
static uint8_t *far_txn(void *ctx, int msg, int desc, size_t *sz) { (void)ctx; (void)msg; if (desc) return NULL; uint8_t *p = malloc(4); memcpy(p, "far!", 4); *sz = 4; return p; }
static void commit_txn(int out_of_line)
{
	uint8_t m[128]; size_t n = 0x1c; memset(m, 0, sizeof m);
#define PUT(v, l) do { uint64_t x_ = (v); memcpy(m + n, &x_, l); n += l; } while (0)
	if (out_of_line) { m[3] = 0x80; m[0x18] = 1; m[n + 11] = 1; n += 16; }
	PUT(3, 4); PUT(9, 4); PUT(0, 8);	/* the commit's header: the context 9 */
	PUT(8, 1); PUT(7, 1); PUT(1, 8);	/* command 8: a dictionary of one pair */
	PUT(2, 1); PUT(1, 1); PUT(7, 8); memcpy(m + n, "SLSTxn", 7); n += 7;
	PUT(5, 1); if (out_of_line) PUT(~0ULL, 8); else { PUT(4, 8); memcpy(m + n, "near", 4); n += 4; }
	PUT(0, 1);
#undef PUT
	got_n = 0; ca_feed_key(1, m, n);
}

int main(void)
{
	int idx; S = scene_for(1, &idx); cur_ctx = 1;
	CHECK(S != NULL, "no scene"); if (!S) return 1;
	picture(0x99);
	/* the layer's point is the middle of the canvas, (8, 8) */
	static const struct { const char *name; int gravity, flipped, dx, dy; } t[] = {
		{ "bottomLeft, flipped (RenderBox)", 7, 1, 0, 0 }, { "bottomLeft", 7, 0, 0, -2 }, { "topLeft", 5, 0, 0, 0 }, { "topLeft, flipped", 5, 1, 0, -2 },
		{ "bottomRight, flipped", 8, 1, -4, 0 }, { "center", 0, 0, -2, -1 } };
	int bx0 = 0, by0 = 0;
	for (unsigned i = 0; i < sizeof t / sizeof *t; i++) {
		int x0, y0, x1, y1; uint8_t f[4] = { 0 };
		box(t[i].gravity, t[i].flipped, &x0, &y0, &x1, &y1, f);
		if (i == 0) { bx0 = x0; by0 = y0; CHECK(x0 == 8 && y0 == 8, "RenderBox: the top left of the contents is at %d,%d, not at the layer's point 8,8", x0, y0); }
		CHECK(x1 - x0 == 3 && y1 - y0 == 1, "%s: painted %d..%d x %d..%d, not 4 x 2", t[i].name, x0, x1, y0, y1);
		CHECK(x0 == bx0 + t[i].dx && y0 == by0 + t[i].dy, "%s: at %d,%d, expected %d,%d", t[i].name, x0, y0, bx0 + t[i].dx, by0 + t[i].dy);
		CHECK(f[0] == 32 && f[1] == 64 && f[2] == 200, "%s: the first pixel is %d %d %d, not that of 2,4 of the picture", t[i].name, f[0], f[1], f[2]);
	}
	{ int x0, y0, x1, y1; uint8_t f[4]; box(9, 1, &x0, &y0, &x1, &y1, f); CHECK(x1 < 0, "gravity resize on a 0 x 0 layer painted something"); }

	ca_set_ool_loader(feed, NULL);
	cur_ool_msg = 0; n_port = 3; port_desc[0] = 0; port_desc[1] = 1; port_desc[2] = 2; port_taken = 0;
	CHECK(surface_of_next_port() == 4242 && port_taken == 2, "the surface's mark was not found after a port without data");
	CHECK(surface_of_next_port() == 0 && port_taken == 2, "a picture's memory was taken for a surface");
	{ size_t sz = 0; uint8_t *p = ool_load_dump(0, 2, &sz); CHECK(p && sz == 12 && p[0] == 7, "the picture's memory that was looked at is gone"); free(p); }
	{ size_t sz = 0; static int again; (void)again; ool_back.msg = 0; ool_back.desc = 5; ool_back.p = malloc(12); ool_back.sz = 12; memcpy(ool_back.p, "IOSURFID\1\0\0\0", 12);
	  CHECK(ool_load_memory(0, 5, &sz) == NULL, "the mark of a surface was taken as the memory of a picture"); }
	{ uint8_t px[4] = { 0x11, 10, 20, 30 }; img_t im; memset(&im, 0, sizeof im); im.w = 1; im.h = 1; im.bpp = 4; im.stride = 4; im.px = px; to_bgra(&im, 3);	/* XRGB (image format 2: the picture of the Quick Look panel) */
	  CHECK(px[0] == 30 && px[1] == 20 && px[2] == 10 && px[3] == 255, "an XRGB pixel was not turned into opaque BGRA"); }
	ca_set_payload_handler(took); ca_set_ool_loader(far_txn, NULL);
	commit_txn(0); CHECK(got_n == 4 && !memcmp(got, "near", 4), "a transaction in the stream did not arrive (%zu bytes)", got_n);
	commit_txn(1); CHECK(got_n == 4 && !memcmp(got, "far!", 4), "an out-of-line transaction did not arrive (%zu bytes)", got_n);
	printf(fail ? "test_surface_layer: %d FAILED\n" : "test_surface_layer: ok\n", fail);
	return fail != 0;
}

/* test_subtexture: CA::Render::Subtexture (object type 0x38, QuartzCore 26.7.2 Decoder::decode_object): Object flags, the texture object, the bounds (4 x i32).  CoreAnimation puts small images (AppKit's button glyphs)
 * into a shared texture and gives the layer a Subtexture; the window server did not know the type, so the record of the layer failed ("object at ... (type 0x38) failed", the commit went on at the next
 * record) and the close and full screen buttons of the Quick Look panel drew nothing.  Here: a Subtexture of a 4 x 4 image is read to its end, the piece is cut out, and a later reference by the Subtexture's id
 * finds the same texture and piece.  Includes ca_scene.c. */
#include "../src/ca_scene.c"
static int fail;
#define CHECK(c, ...) do { if (!(c)) { fail++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)
static uint8_t buf[512]; static size_t bn;
static void put(const void *p, size_t n) { memcpy(buf + bn, p, n); bn += n; }
static void b1(uint8_t v) { put(&v, 1); } static void b2(uint16_t v) { put(&v, 2); } static void b4(uint32_t v) { put(&v, 4); } static void b8(uint64_t v) { put(&v, 8); }

int main(void)
{
	int idx = -1; S = scene_for(11, &idx);
	/* 0xfe: the Subtexture's own id and generation, then type 0x38: flags, the texture (0xfe id gen, an Image 0x17: BGRA 4 x 4, 16 row bytes, the pixels inline), the bounds 1 1 2 2 */
	b1(0xfe); b8(0x7000); b4(5);
	b1(0x38); b4(0);
	b1(0xfe); b8(0x6000); b4(9);
	b1(0x17); b4(0); b1(1); b1(1); b4(4); b4(4); b8(16); b1(0); b8(64);
	uint8_t px[64]; for (int i = 0; i < 64; i++) px[i] = (uint8_t)i; put(px, 64);
	b1(0); b4(0); b2(0); b2(0); b2(0); b2(0); b4(0); b4(0); b4(0);		/* texture_tail: colour space 0, i32, 4 x u16, no shape, two words */
	b4(1); b4(1); b4(2); b4(2);
	rd r = { buf, bn, 0, 0 }; contents_t ct; memset(&ct, 0, sizeof ct);
	skip_obj(&r, 0, &ct);
	CHECK(!r.err && r.p == bn, "the Subtexture was read to %zu of %zu (err %d)", r.p, bn, r.err);
	CHECK(ct.has_sub && ct.sub[0] == 1 && ct.sub[1] == 1 && ct.sub[2] == 2 && ct.sub[3] == 2, "bounds %d %d %d %d", ct.sub[0], ct.sub[1], ct.sub[2], ct.sub[3]);
	CHECK(ct.kind == 1 && ct.w == 4 && ct.h == 4, "the texture is a %dx%d image (kind %d)", ct.w, ct.h, ct.kind);
	/* a later reference by the Subtexture's id */
	uint64_t key = 0x7000 ^ (uint64_t)5 * 0x9e3779b97f4a7c15ULL;
	{ contents_t c2; memset(&c2, 0, sizeof c2); sub_lookup(key, &c2); CHECK(c2.has_sub && c2.sub[2] == 2 && c2.imgid == ct.imgid, "the reference did not find the texture and the piece"); }
	/* the piece: pixels (1,1) .. (2,2) of the texture */
	{ img_t im; im.w = 4; im.h = 4; im.bpp = 4; im.stride = 16; im.px = malloc(64); memcpy(im.px, px, 64); setimg(ct.imgid, &im);
	  uint64_t k = sub_image(ct.imgid, ct.sub); img_t *c = getimg(k);
	  CHECK(k != ct.imgid && c && c->w == 2 && c->h == 2, "the piece was not cut");
	  CHECK(c && c->px[0] == px[1 * 16 + 4] && c->px[4] == px[1 * 16 + 8] && c->px[8] == px[2 * 16 + 4], "the piece has other pixels than (1,1)-(2,2)"); }
	if (fail) { printf("test_subtexture: %d FAIL\n", fail); return 1; }
	printf("test_subtexture: ok\n");
	return 0;
}

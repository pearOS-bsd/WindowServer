/* test_multiply: contentsMultiplyColor and contentsSwizzle of a layer record.  AppKit draws a template image (black with an alpha) as a layer with contentsSwizzle "AAAA" and the tint as
 * contentsMultiplyColor, premultiplied; CoreAnimation reads the texture as (a, a, a, a) and multiplies it (CA::OGL::render_contents_background, QuartzCore 26.7.2).  The window server skipped both, so
 * every template glyph was black, in Dark too.  Also: the colour of an Image is kept when a later record refers to the Image by its id (the Finder's labels turned black).
 * Here: commits with one 2 x 2 image layer, painted.  Includes ca_scene.c. */
#include "../src/ca_scene.c"
static int fail;
#define CHECK(c, ...) do { if (!(c)) { fail++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)
static uint8_t buf[2048]; static size_t bn;
static void put(const void *p, size_t n) { memcpy(buf + bn, p, n); bn += n; }
static void zero(size_t n) { memset(buf + bn, 0, n); bn += n; }
static void b1(uint8_t v) { put(&v, 1); } static void b2(uint16_t v) { put(&v, 2); } static void b4(uint32_t v) { put(&v, 4); } static void b8(uint64_t v) { put(&v, 8); }
static void f4(float v) { put(&v, 4); }
enum { LAYER = 0x1234, IMG = 0x6000 };

/* the Image object: 2 x 2, bpp 1 or 4, black at alpha 255 (A8: coverage 255); colour: NULL none */
static void image(int bpp, const float *colour)
{
	b1(0xfe); b8(IMG + bpp); b4(1);
	b1(0x17); b4(colour ? 0x1000 : 0); b1(bpp == 4 ? 1 : 8); b1(1); b4(2); b4(2); b8(2 * bpp); b1(0); b8(4 * bpp);
	for (int i = 0; i < 4; i++) {
		if (bpp == 4) zero(3);
		b1(255);
	}
	b1(0); b4(0); b2(0); b2(0); b2(0); b2(0); b4(0); b4(0); b4(0);		/* texture_tail */
	if (colour) { for (int i = 0; i < 4; i++) f4(colour[i]); f4(0); }
}
/* one commit: the root layer (2 x 2) with the image (ref: by its id), an extension block when mult != NULL */
static uint32_t mask = 0xffffffffu;
static int comp;		/* the name atom of a compositingFilter, 0 none */
static void commit(int bpp, const float *colour, int ref, const float *mult, int swz)
{
	bn = 0; zero(0x1c);		/* the message header: not a complex message */
	b4(0); b4(77); b8(0);		/* the stream header: context 77 */
	b1(2); b8(LAYER); b4(1); b1(0x1e);
	b4(0);
	{ size_t pod = bn; zero(0x58); buf[pod + 0x14] = 0xff; double d[6] = { 0, 0, 0, 0, 2, 2 }; memcpy(buf + pod + 0x28, d, sizeof d); }
	if (ref) { b1(0xff); b8(IMG + bpp); b4(1); } else image(bpp, colour);
	b1(0);		/* sublayers */
	b8(0); b1(0);
	b1(mult ? 1 : 0);
	if (mult) {
		zero(11);		/* 11 objects */
		if (comp) { b1(0x12); b4(0x100); b1(0xfe); b2((uint16_t)comp); }		/* the 12th: the compositingFilter, a Filter by its name alone */
		else b1(0);
		zero(2);		/* two arrays */
		zero(3);
		zero(1);
		zero(2);
		zero(1);
		zero(32);		/* two rects */
		b8(0); b8(0); zero(0x14);		/* shadowColor */
		zero(8); b4(0); b4(0); b4(0); b4(0); zero(0x14);		/* border colour */
		zero(5 * 4);
		for (int i = 0; i < 4; i++) f4(mult[i]); f4(1);		/* contentsMultiplyColor */
		zero(5 * 4); zero(0x14); b4(0); b8(0); zero(2);
		b1((uint8_t)swz);		/* contentsSwizzle */
	}
	b4(mask);		/* the group mask */
	b1(7); b8(LAYER);
	b1(0);
	ca_feed_key(5, buf, bn);
}
/* the colour of the painted pixel, over white */
static void paint(int *r, int *g, int *b)
{
	static uint8_t px[2 * 2 * 4]; memset(px, 0, sizeof px);
	int sc = -1; for (int i = 0; i < ca_nscenes(); i++) if (ca_scene_nroots(i) > 0) sc = i;
	if (sc < 0) { *r = *g = *b = -1; return; }
	ca_paint_root(sc, 0, px, 2, 2, 8);
	*b = px[0] + 255 - px[3]; *g = px[1] + 255 - px[3]; *r = px[2] + 255 - px[3];
}
#define NEAR(a, b) (abs((a) - (b)) <= 1)
#define PIXEL(R, G, B, what) do { int r, g, b; paint(&r, &g, &b); CHECK(NEAR(r, R) && NEAR(g, G) && NEAR(b, B), "%s: %d %d %d, want %d %d %d", what, r, g, b, R, G, B); } while (0)

int main(void)
{
	/* the measured tint of a template symbol: (0.1234 0.5678 0.9012) at alpha 0.7, premultiplied on the wire; over white it is 255 * (0.3 + premultiplied) */
	const float tint[4] = { 0.08638f, 0.39746f, 0.63084f, 0.7f }, white[4] = { 1, 1, 1, 1 };
	commit(4, white, 0, NULL, 0); PIXEL(0, 0, 0, "a black image with no extension block");
	ca_reset(); commit(4, white, 0, tint, 1); PIXEL(99, 178, 237, "AAAA and a multiply colour on a black BGRA image");
	ca_reset(); commit(4, white, 0, tint, 0); PIXEL(77, 77, 77, "a multiply colour without swizzle leaves black black (at its alpha)");
	ca_reset(); commit(1, NULL, 0, tint, 0); PIXEL(99, 178, 237, "a multiply colour on an A8 image without a colour of its own");
	{ const float half[4] = { 0.5f, 0.5f, 0.5f, 1 }; const float red[4] = { 1, 0, 0, 1 };
	  ca_reset(); commit(1, red, 0, half, 0); PIXEL(128, 0, 0, "the Image's colour times the multiply colour");
	  ca_reset(); commit(1, red, 0, NULL, 0); PIXEL(255, 0, 0, "an A8 image with its colour");
	  commit(1, NULL, 1, NULL, 0); PIXEL(255, 0, 0, "a reference to the Image keeps its colour");
	  commit(4, white, 0, tint, 1); commit(4, white, 1, NULL, 0); PIXEL(0, 0, 0, "a new record without an extension block: no multiply colour, no swizzle"); }
	/* a change of appearance replaces the compositingFilter: plusD (562) by plusL (564), by none; a record without the group (bit 11) keeps it */
	{ const uint64_t id = LAYER; ca_reset();
	  comp = 562; commit(4, white, 0, white, 0); layer_t *l = find(id); CHECK(l && l->plusd && !l->plusl, "plusD");
	  comp = 564; commit(4, white, 1, white, 0); l = find(id); CHECK(l && l->plusl && !l->plusd, "plusL after plusD: the old filter stayed");
	  comp = 0; mask = 0x8000u; commit(4, white, 1, white, 0); l = find(id); CHECK(l && l->plusl, "a record without the group of bit 11 took the compositingFilter away");
	  mask = 0xffffffffu; commit(4, white, 1, white, 0); l = find(id); CHECK(l && !l->plusl && !l->plusd, "a removed compositingFilter stayed"); }
	/* a later record without the group of bit 15 keeps both (CA::Render::Layer::copy_properties) */
	ca_reset(); commit(4, white, 0, tint, 1); mask = 0x1u; commit(4, white, 1, NULL, 0); PIXEL(99, 178, 237, "a contents-only record keeps the multiply colour and the swizzle"); mask = 0xffffffffu;
	if (fail) { printf("test_multiply: %d FAIL\n", fail); return 1; }
	printf("test_multiply: ok\n");
	return 0;
}

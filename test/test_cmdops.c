/* test_cmdops: the commands of the render server's command stream (CA::Render::Server::CmdStreamMsg::run, macOS 26.7.2) that carry no layer: remove_animation (6, with the CF string key "opacity"),
 * remove_all_animations (5), the image provider commands (0x11 .. 0x18), the slot commands (0xe, 0xf, 0x10, 0x12), 0x21, 0x22 (a rect), 0x23, 0x24, 0x28.  Each used to END THE COMMIT ("unknown command 0x6 ...
 * the rest of the commit is dropped"), so everything after it was lost: a window whose commits were cut early had no content (docs/development/FINDER-PIXEL-DIFF.md, "stab").  The root layer (op 7) is put
 * AFTER the command under test: it must be seen.  Includes ca_scene.c. */
#include "../src/ca_scene.c"
static int fail;
#define CHECK(c, ...) do { if (!(c)) { fail++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)
static uint8_t buf[2048]; static size_t bn;
static void put(const void *p, size_t n) { memcpy(buf + bn, p, n); bn += n; }
static void b1(uint8_t v) { put(&v, 1); }
static void b4(uint32_t v) { put(&v, 4); }
static void b8(uint64_t v) { put(&v, 8); }
static void cfstr(const char *s) { b1(2); b1(1); b8(strlen(s) + 1); put(s, strlen(s) + 1); }
/* a commit (message id 0x9c42, not complex) of context ctx: header, seed, ctx, time stamp, the command bytes in buf[0..bn), then the root layer, end */
static int commit(uint32_t key, uint32_t ctx, uint64_t root)
{
	uint8_t m[4096]; memset(m, 0, sizeof m);
	uint32_t id = 0x9c42; memcpy(m + 0x14, &id, 4);
	memcpy(m + 0x1c + 4, &ctx, 4);
	size_t n = 0x1c + 16; memcpy(m + n, buf, bn); n += bn;
	m[n++] = 7; memcpy(m + n, &root, 8); n += 8;
	return ca_feed_key(key, m, n);
}
static int roots_after(const char *name, uint32_t ctx)
{
	int sc = commit(7, ctx, 0x1000 + ctx);
	int ok = sc >= 0 && ca_scene_nroots(sc) > 0 && ca_scene_root_ctx(sc, ca_scene_nroots(sc) - 1) == ctx;
	CHECK(ok, "%s: the root layer after the command was not read (the commit was cut)", name);
	return ok;
}

/* the record that follows an object that is not decoded (an animation) is found whatever the generation is: a Finder that had made 65 536 objects lost the rest of every commit after its first animation */
static void test_rec_at(void)
{
	uint8_t b[64];
	for (uint32_t gen = 1; gen < 0x01000000u; gen = gen * 3 + 7) {
		memset(b, 0, sizeof b); b[0] = 2; uint64_t id = 0xa0ff6bd3c0884c7fULL; memcpy(b + 1, &id, 8); memcpy(b + 9, &gen, 4); b[13] = 0x1e;
		rec_have = 1; rec_last_id = 0xa0ff6bd3c0000000ULL; rec_last_gen = gen > 3 ? gen - 2 : 0;
		CHECK(rec_at(b, 0, sizeof b), "a record with generation %u (the one before: %u) was not found", (unsigned)gen, (unsigned)rec_last_gen);
	}
	{ uint32_t gen = 66713; memset(b, 0, sizeof b); b[0] = 2; uint64_t id = 0xa0ff6bd3c0884c7fULL; memcpy(b + 1, &id, 8); memcpy(b + 9, &gen, 4); b[13] = 0x1e;
	  rec_have = 1; rec_last_id = 0xa0ff6bd3c0000000ULL; rec_last_gen = 66712;
	  CHECK(rec_at(b, 0, sizeof b), "the record of generation 66713 after 66712 (the first window that lost its content) was not found");
	  rec_last_id = 0x1234567800000000ULL; CHECK(!rec_at(b, 0, sizeof b), "a record with the high bytes of another process's ids is taken for one of this commit");
	  rec_last_id = 0xa0ff6bd3c0000000ULL; rec_last_gen = 66713 + 2000000u; CHECK(!rec_at(b, 0, sizeof b), "a generation far from the one before is taken for a record");
	  rec_have = 0; CHECK(rec_at(b, 0, sizeof b), "without a record before, generation 66713 (high bytes 1, 0) was not accepted"); }
	rec_have = 0;
}
/* a GradientLayer (0x14) object is read to its end: the cached texture is there when Object flags bit 11 is set (bit 3 of the word on the wire) and a colorspace always is.  The texture was not read: a
 * SwiftUI window's titlebar gradient (colorspace 3 behind it) lost its record and the decoder went on in the middle of it (found with the SwiftUI gradient test program) */
static void test_gradient(uint32_t of, uint8_t cs)
{
	bn = 0; b1(0x14); b4(of); b8(2); b4(5); b4(0); for (int i = 0; i < 10; i++) b4(0x3f800000u);		/* two stops */
	for (int i = 0; i < 4; i++) b8(0);
	b1(0); b4(0);		/* the atom, an i32 */
	if (of & 8) { b1(0xff); b8(0x55); b4(1); }		/* the texture, by its id */
	b1(cs); if (cs == 2) { b1(5); b8(64); for (int i = 0; i < 8; i++) b8(0); }		/* ICC data: its length is not a command */
	rd r = { buf, bn, 0, 0 }; contents_t ct; memset(&ct, 0, sizeof ct);
	skip_obj(&r, 0, &ct);
	CHECK(!r.err && r.p == bn && ct.grad && ct.grad->n == 2, "gradient layer flags %#x colorspace %u: read %zu of %zu (err %d)", (unsigned)of, cs, r.p, bn, r.err);
	if (ct.grad) { free(ct.grad->v); free(ct.grad->loc); free(ct.grad); }
}
/* a Surface (0x39) whose Object flags have bit 12 ends with 5 floats, as an Image does.  They were left in the stream: the rest of the layer record and every command after it were read one byte off, and
 * the Finder's desktop (a 1920 x 1080 Surface in its first record) stayed without icons whenever the byte read as a command was not one ("unknown command 0x4e at 624 of 1700") */
static void test_surface_tail(uint32_t of, int tail)
{
	bn = 0; b1(0x39); b1(0); b4(of); b4(1); b1(1); for (int i = 0; i < 7; i++) b1(0);
	b1(0); b4(0); b4(0); b4(0); b4(0); b4(1920); b4(1080);		/* colorspace, i32, 4 x i16, no shape, the size */
	for (int i = 0; i < tail; i++) b4(0x3f800000u);
	rd r = { buf, bn, 0, 0 }; contents_t ct; memset(&ct, 0, sizeof ct);
	skip_obj(&r, 0, &ct);
	CHECK(!r.err && r.p == bn && ct.w == 1920 && ct.h == 1080, "Surface flags %#x: read %zu of %zu (err %d)", (unsigned)of, r.p, bn, r.err);
}
/* add_animation (command 4) with its Animation objects, as AppKit sent them (bytes of captured Finder commits: the command byte, the layer id, the object).  Until they were read to their end
 * the decoder looked for the next layer record after an animation, and a commit whose tail had none was cut ("no layer record after the animation ... the rest of the commit is dropped"): the server
 * kept the old layers (ghost copies of the Finder's sidebar and icons).  The root layer follows each command: it must be seen. */
static const struct { const char *name, *hex; } captured[] = {
	{ "BasicAnimation",
	"04bc45a2a95980cb4505194100003a040000000000803f00000000000000009a9999999999a93f000000000076f84000000000000000000000000000"
	"0000003e04000000000000000000d03f000000a09999b93f000000000000d03f000000000000f03f020108000000000000006f706163697479000d00"
	"000000000000000000000000000000000000010000fe1b02003e01000000000000c0ccccec3f000000000000000000000000000000000000" },
	{ "SpringAnimation",
	"04a77c0a88bc51a94435191800003a000000000000803f0000000000000000000000000000e03f0000000030e3f84000000000000000000000000000"
	"0000003e0400000000000000000000000000000000000000000000000000f03f000000000000f03f02010900000000000000706f736974696f6e009b"
	"11000000000000000000000000000000000000010000fe3902003e020000000000000000000000000000000000104000000000000000000000000000"
	"0000000000000000000000f03f00000000000079400000000000c082400000000000000000" },
	{ "TransitionAnimation",
	"04a5d7b473094769fd3d094000003a040000000000803f0000000000000000000000000000d03f00000000a0aef84000000000000000000000000000"
	"0000003e04000000000000000000d03f000000a09999b93f000000000000d03f000000000000f03f02010b000000000000007472616e736974696f6e"
	"008685000000000000000000000000000000000000f100000000000000803f0000" },
};
/* the other classes, built as their decoders read them (no captured stream holds one) */
static void anim_head(uint8_t t) { b1(t); b4(0); b1(0); b1(0); b1(0); for (int i = 0; i < 5; i++) b4(0); }
static void anim_whole(const char *name) { rd r = { buf, bn, 0, 0 }; skip_obj(&r, 0, NULL); CHECK(!r.err && r.p == bn, "%s: read %zu of %zu (err %d)", name, r.p, bn, r.err); }
static void path_and_timing(void) { uint16_t n = 1; put(&n, 2); b1(0); b1(5); b1(0x13); b1(1); b1(2); }
static void test_built_animations(void)
{
	bn = 0; anim_head(0x1b); path_and_timing(); b1(1); b4(0); b4(1); b1(0x3e); b4(1); b8(0); b1(0); b1(0); b1(0); b1(1); b1(0); b1(0); b1(0); anim_whole("KeyframeAnimation");
	bn = 0; anim_head(0x15); b1(1); b4(0); b4(1); anim_head(0x05); path_and_timing(); b1(0); b1(0); b1(0); b8(0); b8(0); anim_whole("GroupAnimation");
	bn = 0; anim_head(0x11); path_and_timing(); b8(7); anim_whole("ExternalAnimation");
	bn = 0; anim_head(0x21); b8(1); b8(2); b4(3); { uint16_t n = 1; put(&n, 2); b1(1); b4(4); } anim_whole("MatchPropertyAnimation");
	bn = 0; anim_head(0x20); b8(1); b8(2); b4(3); { uint16_t n = 0; put(&n, 2); } b1(0); anim_whole("MatchMoveAnimation");
}
static void test_animations(uint32_t *ctx)
{
	for (size_t k = 0; k < sizeof captured / sizeof captured[0]; k++) {
		const char *h = captured[k].hex; bn = 0;
		for (; h[0] && h[1]; h += 2) { unsigned v; sscanf(h, "%2x", &v); b1((uint8_t)v); }
		CHECK(bn > 9 && buf[0] == 4, "%s: not an add_animation command", captured[k].name);
		rd r = { buf + 9, bn - 9, 0, 0 }; skip_obj(&r, 0, NULL);
		CHECK(!r.err && r.p == bn - 9, "%s: read %zu of %zu (err %d)", captured[k].name, r.p, bn - 9, r.err);
		roots_after(captured[k].name, (*ctx)++);
	}
}
int main(void)
{
	test_rec_at();
	test_gradient(8, 3); test_gradient(8, 0); test_gradient(0, 0); test_gradient(0, 2);
	uint32_t ctx = 100;
	bn = 0; b1(6); b8(0x44a951bc88fa83e7ULL); cfstr("opacity"); roots_after("remove_animation (6)", ctx++);
	bn = 0; b1(5); b8(0x44a951bc88fa83e7ULL); roots_after("remove_all_animations (5)", ctx++);
	bn = 0; b1(0x18); b8(0x44a951bc88fa83e7ULL); for (int i = 0; i < 6; i++) b4(i); roots_after("ImageProvider::invalidate (0x18)", ctx++);
	bn = 0; b1(0x21); b4(0x2d02); roots_after("0x21", ctx++);
	bn = 0; b1(0x23); b4(1); roots_after("0x23", ctx++);
	bn = 0; b1(0x22); for (int i = 0; i < 4; i++) b8(0x4090000000000000ULL); roots_after("set_unobscured_roi (0x22)", ctx++);
	bn = 0; b1(0x14); b8(0x44a951bc88fa83e7ULL); b4(33); b4(33); roots_after("set_image_size (0x14)", ctx++);
	bn = 0; b1(0x10); b4(1); b4(2); roots_after("transfer_slot (0x10)", ctx++);
	bn = 0; b1(0xf); b4(1); roots_after("delete_slot (0xf)", ctx++);
	bn = 0; b1(0x12); b4(1); b4(2); roots_after("flush_image_queue (0x12)", ctx++);
	bn = 0; b1(0x24); b1(1); roots_after("0x24", ctx++);
	bn = 0; b1(0x28); b8(0); roots_after("set_glitch_request (0x28)", ctx++);
	bn = 0; b1(0x11); b8(0x44a951bc88fa83e7ULL); b4(0); roots_after("0x11", ctx++);
	bn = 0; b1(9); b1(0); roots_after("set_colorspace (9), kind 0", ctx++);
	bn = 0; b1(9); b1(1); b1(2); roots_after("set_colorspace (9), a named one", ctx++);
	bn = 0; b1(9); b1(2); b1(5); b8(0x240); for (int i = 0; i < 72; i++) b8(0x4040404040404040ULL); roots_after("set_colorspace (9), ICC data of 576 bytes (read as two bytes it gave \"unknown command 0x40\")", ctx++);
	bn = 0; b1(0x17); b8(0x44a951bc88fa83e7ULL); b4(1); b4(2); b4(3); b1(0); b4(4); b4(5); roots_after("ImageProvider::set_subimage (0x17)", ctx++);
	test_surface_tail(0x00800400, 0);
	test_surface_tail(0x00811400, 5);
	test_animations(&ctx);
	test_built_animations();
	/* several of them in a row, as AppKit sends them when a window's animations are cancelled */
	bn = 0; for (int i = 0; i < 20; i++) { b1(6); b8(0x44a951bc88fa8000ULL + 16u * i); cfstr(i & 1 ? "opacity" : "position"); b1(5); b8(0x44a951bc88fa8000ULL + 16u * i); } roots_after("40 commands in a row", ctx++);
	ca_reset();
	if (fail) { printf("%d check(s) failed\n", fail); return 1; }
	printf("test_cmdops: ok\n");
	return 0;
}

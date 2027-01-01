/* glass_gpu: the Liquid Glass of a shape drawn with QuartzCore's own shaders (sdf_filter_vert_lpf + glass_background_sdf_lpf of QuartzCore's
 * default.metallib) through pear-metal-helper (Metal client/pmwc), the way the Mac's render server draws a glassBackground filter
 * (CA::OGL::GlassBackgroundFilter::render, decompiled: Solarium docs/CONTROLCENTER-GLASS.md has every key, default and uniform).
 * The backdrop goes as a mipmapped texture (the shader samples it with an explicit level for its blur); the result is drawn over the backdrop
 * with premultiplied blending.  0 when the helper or the library is not there: the compositor's own material is drawn instead. */
#include <time.h>
#include "ws.h"
#include "pmwc.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int state;		/* 0 not tried, 1 ready, -1 not available */
static uint64_t pso, pso_srgb, pso_grp;	/* pso_grp: variable_blur_vert_lpf + glass_background_lpf, the glass of a group of SDF elements (its shape is a distance-field texture) */

static int glass_init(void)
{
	if (state) return state > 0;
	state = -1;
	if (getenv("WS_GLASS_GPU") && !strcmp(getenv("WS_GLASS_GPU"), "0")) return 0;
	if (pmwc_connect(NULL) != 0) return 0;
	const char *path = getenv("WS_QC_METALLIB") ? getenv("WS_QC_METALLIB") : "/System/Library/Frameworks/QuartzCore.framework/Versions/A/Resources/default.metallib";
	uint64_t lib = pmwc_library_file(path);
	uint64_t vf = lib ? pmwc_function(lib, "sdf_filter_vert_lpf") : 0, ff = lib ? pmwc_function(lib, "glass_background_sdf_lpf") : 0;
	if (!vf || !ff) { fprintf(stderr, "WindowServer: glass shaders not available (%s)\n", path); return 0; }
	uint8_t q[sizeof(pmw_render_desc) + 4 + 3 * 16 + 4 + 16]; memset(q, 0, sizeof q);
	pmw_render_desc *rd = (pmw_render_desc *)q;
	rd->vertex_fn = vf; rd->fragment_fn = ff; rd->samples = 1;
	rd->color[0] = (pmw_blend){ 80 /* BGRA8Unorm */, 1, 1 /* one */, 5 /* one minus source alpha */, 0, 1, 5, 0, 0xf };
	uint32_t *w = (uint32_t *)(q + sizeof *rd);
	uint32_t vd[] = { 3, 0, 31, 0, 0,  1, 29, 16, 0,  2, 29, 24, 0,  1, 0, 32, 1, 1 };	/* position float4 @0, sdf_uv float2 @16, src_uv float2 @24; buffer 0, stride 32 */
	memcpy(w, vd, sizeof vd);
	uint8_t *a = NULL; uint32_t n = 0;
	if (pmwc_call(PMW_RENDER_PSO_NEW, q, sizeof q, &a, &n) == 0 && n >= 8) memcpy(&pso, a, 8);
	else fprintf(stderr, "WindowServer: glass pipeline: %.*s\n", (int)n, a ? (char *)a : "");
	free(a);
	if (!pso) return 0;
	if (getenv("WS_GLASS_BLEND") && !atoi(getenv("WS_GLASS_BLEND"))) {		/* WS_GLASS_BLEND=0: the shader's output replaces the pixels (experiment) */
		rd->color[0].blending = 0; uint64_t p2 = 0; a = NULL; n = 0;
		if (pmwc_call(PMW_RENDER_PSO_NEW, q, sizeof q, &a, &n) == 0 && n >= 8) memcpy(&p2, a, 8);
		free(a); if (p2) pso = p2;
	}
	rd->color[0].format = 81;
	a = NULL; n = 0;
	if (pmwc_call(PMW_RENDER_PSO_NEW, q, sizeof q, &a, &n) == 0 && n >= 8) memcpy(&pso_srgb, a, 8);
	free(a);
	{	/* GlassBackgroundFilter::render without an inline element (pipeline 0x44): the backdrop at texture 3, the group's field at texture 4, the same 272-byte GlassBackgroundUniforms at buffer 1 */
		uint64_t vg = pmwc_function(lib, "variable_blur_vert_lpf"), fg = pmwc_function(lib, "glass_background_lpf");
		if (vg && fg) { rd->vertex_fn = vg; rd->fragment_fn = fg; rd->color[0].format = 80; a = NULL; n = 0;
			if (pmwc_call(PMW_RENDER_PSO_NEW, q, sizeof q, &a, &n) == 0 && n >= 8) memcpy(&pso_grp, a, 8);
			else fprintf(stderr, "WindowServer: glass group pipeline: %.*s\n", (int)n, a ? (char *)a : "");
			free(a); }
	}
	state = 1;
	fprintf(stderr, "WindowServer: Liquid Glass through QuartzCore's shaders\n");
	return 1;
}

static uint16_t half_of(float f)
{
	uint32_t x; memcpy(&x, &f, 4);
	uint32_t s = (x >> 16) & 0x8000; int e = (int)((x >> 23) & 0xff) - 127 + 15; uint32_t m = x & 0x7fffff;
	if (((x >> 23) & 0xff) == 0 || e <= 0) return (uint16_t)s;
	if (e >= 31) return (uint16_t)(s | 0x7c00);
	return (uint16_t)(s | ((uint32_t)e << 10) | (m >> 13));
}

/* the value of a key (0x14d + i), or its default (GlassBackgroundFilter::render) */
static float K(const ws_glass *g, int key, float d) { int i = key - WS_GLASS_KEY0; return g->set[i] ? g->p[i][0] : d; }
static void KC(const ws_glass *g, int key, float c[4]) { int i = key - WS_GLASS_KEY0; for (int k = 0; k < 4; k++) c[k] = g->set[i] ? g->p[i][k] : 0; }
static float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

/* CA::ColorMatrix::set_ycc_composite(white, black, saturation, tint): RGBfromYCC * S * C * YCCfromRGB (BT.709), times (1 - tint.a), tint added to the bias column */
static void ycc_composite(float white, float black, float sat, const float tint[4], float out[4][5])
{
	static const float Y[5][5] = { { 0.2126f, 0.7152f, 0.0722f, 0, 0 }, { -0.11457f, -0.38543f, 0.5f, 0, 0.5f }, { 0.5f, -0.45415f, -0.04585f, 0, 0.5f }, { 0, 0, 0, 1, 0 }, { 0, 0, 0, 0, 1 } };
	static const float R[5][5] = { { 1, 0, 1.5748f, 0, -0.7874f }, { 1, -0.18733f, -0.46812f, 0, 0.32773f }, { 1, 1.8556f, 0, 0, -0.9278f }, { 0, 0, 0, 1, 0 }, { 0, 0, 0, 0, 1 } };
	float C[5][5] = { { white - black, 0, 0, 0, black }, { 0, 1, 0, 0, 0 }, { 0, 0, 1, 0, 0 }, { 0, 0, 0, 1, 0 }, { 0, 0, 0, 0, 1 } };
	float S[5][5] = { { 1, 0, 0, 0, 0 }, { 0, sat, 0, 0, 0.5f - 0.5f * sat }, { 0, 0, sat, 0, 0.5f - 0.5f * sat }, { 0, 0, 0, 1, 0 }, { 0, 0, 0, 0, 1 } };
	float t1[5][5], t2[5][5], t3[5][5];
#define MUL(A, B, O) for (int i = 0; i < 5; i++) for (int j = 0; j < 5; j++) { float v = 0; for (int k = 0; k < 5; k++) v += A[i][k] * B[k][j]; O[i][j] = v; }
	MUL(C, Y, t1); MUL(S, t1, t2); MUL(R, t2, t3);
#undef MUL
	for (int i = 0; i < 4; i++) { for (int j = 0; j < 5; j++) out[i][j] = t3[i][j] * (1 - tint[3]); out[i][4] += tint[i]; }
}
static void put_cm(uint8_t *dst, const float m[4][5]) { for (int k = 0; k < 3; k++) { uint16_t h[4] = { half_of(m[k][0]), half_of(m[k][1]), half_of(m[k][2]), half_of(m[k][4]) }; memcpy(dst + 8 * k, h, 8); } }
static void putf(uint8_t *u, int off, float v) { memcpy(u + off, &v, 4); }

/* The cache of drawn glass: the render server draws a backdrop group again only when its generation changed (what lies under it or its layers);
 * here the same question is asked of the pixels: the region the shader reads (backdrop, margin and all) and every input of the draw are hashed,
 * and when both match a shape drawn before, its result is copied back without running the shader, and no luma is sent (update_backdrop_luma
 * samples only groups that were rendered again).  WS_GLASS_CACHE=0 turns it off. */
static uint64_t hash_bytes(uint64_t h, const void *p, size_t n)
{
	const uint8_t *b = p; uint64_t w;
	for (; n >= 8; n -= 8, b += 8) { memcpy(&w, b, 8); h = (h ^ w) * 0x9E3779B97F4A7C15ULL; h ^= h >> 29; }
	while (n--) { h = (h ^ *b++) * 0x100000001B3ULL; }
	return h;
}
#define GC_N 48
static struct { int sx, sy, W, H; uint64_t hin, hpar; uint8_t *out; unsigned age; } gc[GC_N];
static unsigned gc_clock;

/* the constant block of glass_background_sdf (Solarium docs/CONTROLCENTER-GLASS.md): SdfFragmentUniforms (48) + GlassBackgroundUniforms (272), as GlassBackgroundFilter::render
 * writes it, for a shape of sw x sh in a backdrop region of W x H; scale 1 (a point is a pixel here).  Shared by the Metal path and the GL compositor (compositor_gl.c) */
void ws_glass_block(const ws_glass *g, int sw, int sh, int W, int H, uint8_t *u)
{
	/* the uniforms (Solarium docs/CONTROLCENTER-GLASS.md): SdfFragmentUniforms (48) + GlassBackgroundUniforms (272); scale 1 (a point is a pixel here) */
	memset(u, 0, 320);
	float R = (float)(g->radius > 0 ? g->radius : 0.01f), hx = sw / 2.0f, hy = sh / 2.0f;
	float ax = 2.8915570f - 1.4457785f * 2 * hx / (1.528665f * R), ay = 2.8915570f - 1.4457785f * 2 * hy / (1.528665f * R);
	float sdf[12] = { hx, hy, 4, 0,  1, 0, 0, 1,  ax < 0 ? 0 : ax > 1 ? 1 : ax, ay < 0 ? 0 : ay > 1 ? 1 : ay, R, 0 };	/* arg2.z = R: supercircle_sdf scales it by 1.528665 itself (its IR) */
	memcpy(u, sdf, sizeof sdf);
	uint8_t *G = u + 48;
	float dm[4] = { 1.0f / W, 0, 0, 1.0f / H }; memcpy(G, dm, 16);
	float inner = K(g, 0x182, -150), outer = K(g, 0x18b, 100);
	putf(G, 16, inner); putf(G, 20, 1 / K(g, 0x183, 60)); putf(G, 24, outer); putf(G, 28, 1 / K(g, 0x18c, 50));
	putf(G, 32, K(g, 0x195, -11)); putf(G, 36, K(g, 0x196, -3));
	putf(G, 40, 1.6f * K(g, 0x164, 30)); putf(G, 44, 1.6f * (K(g, 0x157, 1) > 0 ? K(g, 0x14e, 100) * 0.5f : 0));
	putf(G, 48, K(g, 0x14d, 400)); putf(G, 52, 1 / K(g, 0x156, 500)); putf(G, 56, K(g, 0x1a1, 200)); putf(G, 60, 1 / (K(g, 0x1aa, 250) * (getenv("WS_GLASS_SHADOW_H") ? (float)atof(getenv("WS_GLASS_SHADOW_H")) : 1.0f)));
	{ int i = 0x1ab - WS_GLASS_KEY0; /* the shadow offset is added to v_sdf, which is in pixels (SDF_VS), not in units of the backdrop region: the divisions by W and H made it a hundredth of a pixel and the shadow sat centred under every shape
	 * (Light, Mac against ours: under a toolbar capsule 243 against 247, beside it 248 against 245, below the sidebar 228 against 238).  y points down in v_sdf, the shadow falls down: the sign is that of the key. */
	float sdy = getenv("WS_GLASS_SHADOW_DY") ? (float)atof(getenv("WS_GLASS_SHADOW_DY")) : 0, sof = getenv("WS_GLASS_SHADOW_OFS") ? (float)atof(getenv("WS_GLASS_SHADOW_OFS")) : 1;
	float so[2] = { (g->set[i] ? g->p[i][0] : 0) * sof, -((g->set[i] ? g->p[i][1] : 10) * sof + sdy) }; memcpy(G + 64, so, 8); }
	putf(G, 72, 1.6f * (K(g, 0x1ac, 1) > 0 ? K(g, 0x1a2, 25) * 0.5f : 0)); putf(G, 76, 1 / (K(g, 0x1ad, 25) * (getenv("WS_GLASS_SHADOW_R") ? (float)atof(getenv("WS_GLASS_SHADOW_R")) : 1.0f)));
	float tint[4], cm[4][5];
	KC(g, 0x177, tint);
	/* Dark toolbar capsules (36 pt high, one SDF group of separate shapes, face fill (0, 0, 0, 0.31)): the Mac shows the face matrix alone (Y = 0.165 -> 0.18 = 46 over a window of 42), without the (1 - alpha) of the fill, while the 504 pt
	 * high sidebar (fill alpha 0.4) does show it (29 to 34 on the Mac); the cause is not known, so a fill of 0.25 or more on a shape of at most 40 pt is not applied (the Control Center's pills are 63 pt, its fills 0.05 to 0.1).  WS_GLASS_TINT_SCALE (wsd.env) scales the alpha. */
	if (sh <= 40 && tint[3] >= 0.25f) tint[3] = 0;
	if (getenv("WS_GLASS_TINT_SCALE")) tint[3] *= (float)atof(getenv("WS_GLASS_TINT_SCALE"));
	ycc_composite(K(g, 0x179, 1), K(g, 0x176, 0), K(g, 0x178, 1), tint, cm); put_cm(G + 80, cm);
	KC(g, 0x150, tint); ycc_composite(K(g, 0x152, 1), K(g, 0x14f, 0), K(g, 0x151, 1), tint, cm); put_cm(G + 104, cm);
	KC(g, 0x1a6, tint); { float k19f = K(g, 0x19f, 0); if (k19f > 0) tint[3] += k19f; }	/* + key 0x19f * (1 - t), t = 0 for a display without EDR headroom */
	ycc_composite(K(g, 0x1a8, 1), K(g, 0x1a5, 0), K(g, 0x1a7, 1), tint, cm); put_cm(G + 128, cm);
	putf(G, 152, K(g, 0x1ae, 1)); putf(G, 156, tint[3]);
	float a = K(g, 0x15f, 1), b = K(g, 0x160, 0.1f), c = K(g, 0x161, 0.1f), d = K(g, 0x162, 0.4f);
	putf(G, 160, a); putf(G, 164, a - b); putf(G, 168, b - c); putf(G, 172, c - d);
	putf(G, 176, K(g, 0x15a, -450)); putf(G, 180, K(g, 0x15b, -3)); putf(G, 184, K(g, 0x15c, -0.0f)); putf(G, 188, K(g, 0x15d, 0));
	putf(G, 192, K(g, 0x154, -400)); putf(G, 196, K(g, 0x155, -42));
	putf(G, 200, clamp01(K(g, 0x157, 0.2f))); putf(G, 204, clamp01(K(g, 0x17a, 1)));
	{ float bd[2]; if (K(g, 0x153, 0) != 0) { bd[0] = 1; bd[1] = 0; } else { bd[0] = -1; bd[1] = 1; } memcpy(G + 208, bd, 8); }
	putf(G, 216, K(g, 0x1a9, -50)); putf(G, 220, clamp01(K(g, 0x1ac, 1) * (getenv("WS_GLASS_SHADOW_OPA") ? (float)atof(getenv("WS_GLASS_SHADOW_OPA")) : 1.0f))); putf(G, 224, K(g, 0x199, 0.75f));
	putf(G, 228, K(g, 0x19d, 0) != 0 ? 1.0f : 0.0f); putf(G, 232, K(g, 0x19b, -2.5f)); putf(G, 236, K(g, 0x19c, -1.5f));
	putf(G, 240, 1.0f); putf(G, 244, K(g, 0x167, 0)); putf(G, 248, K(g, 0x19e, 0.97f)); putf(G, 252, 1.0f);
	putf(G, 256, (a != b || b != c || c != d || inner != 0 || outer != 0) ? 1.0f : 0.0f);
}

/* The vibrantColorMatrix fill of a glass shape (SwiftUI's regular glass: one white fill layer per element, M = white with alpha 0.17).  On the Mac the fills are not in the backdrop the
 * glass reads: SwiftUI's SDFLayer holds them, and an SDFPortalLayer after the CABackdropLayer draws them, so they go over the glass's result.  QuartzCore (vibrancy_strength_reduction,
 * inlined in CA::OGL::prepare_layer_image, decompiled) swaps the fill's vibrantColorMatrix filter for the compositing filter vibrantColorMatrixSourceOver (0x2e6); the colour matrix
 * (SW::tex_color_matrix_4x4_bias, decompiled) works on the unpremultiplied destination: c' = M . c + bias, alpha' likewise, premultiplied by alpha' and clamped; the SourceOver puts it
 * over the destination: out = c' alpha' + dst (1 - alpha').  A fill has the shape of its own layer: in a group every element has its own, so the neck between two melted circles
 * has none and stays darker, as on the Mac.  Measured with Solarium tools/merge: inside the circles within 10 levels of the Mac, the neck within 8 (docs/CONTROLCENTER-GLASS.md). */
static void vibrant_fill(uint8_t *px, int W, int H, int x0, int y0, const ws_glass *g, int ox, int oy, int sx, int sy, int sw, int sh)
{
	int ne = g->nel >= 2 ? g->nel : 1;
	for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
		float cov = 0;
		for (int e = 0; e < ne; e++) {
			float ex = g->nel >= 2 ? (float)(ox + g->el[e][0]) : (float)sx, ey = g->nel >= 2 ? (float)(oy + g->el[e][1]) : (float)sy;
			float ew = g->nel >= 2 ? (float)g->el[e][2] : (float)sw, eh = g->nel >= 2 ? (float)g->el[e][3] : (float)sh, R2 = (float)(g->nel >= 2 ? g->el[e][4] : g->radius);
			if (R2 < 0) R2 = 0; if (R2 > ew / 2) R2 = ew / 2; if (R2 > eh / 2) R2 = eh / 2;
			float px_ = x0 + x + 0.5f - ex, py_ = y0 + y + 0.5f - ey;
			if (px_ < 0 || py_ < 0 || px_ > ew || py_ > eh) continue;
			float cx_ = px_ < R2 ? R2 : px_ > ew - R2 ? ew - R2 : px_, cy_ = py_ < R2 ? R2 : py_ > eh - R2 ? eh - R2 : py_, dx_ = px_ - cx_, dy_ = py_ - cy_;
			float d_ = sqrtf(dx_ * dx_ + dy_ * dy_) - R2 + 0.5f, c1 = d_ <= 0 ? 1 : d_ >= 1 ? 0 : 1 - d_;
			if (c1 > cov) cov = c1;
		}
		if (cov <= 0) continue;
		uint8_t *p = px + ((size_t)y * W + x) * 4;
		for (int f = 0; f < g->nfill; f++) {	/* the fills in the order of the tree, each over the result of the one before */
			const float *m = g->fill[f], *col = g->fill[f] + 20;	/* render_vibrant_color_matrix (decompiled) scales the matrix by the layer's colour (unpremultiplied r, g, b; a) */
			float da = p[3] / 255.0f, c[4], o[4];
			if (da > 0) { c[0] = p[2] / 255.0f / da; c[1] = p[1] / 255.0f / da; c[2] = p[0] / 255.0f / da; } else c[0] = c[1] = c[2] = 0;
			c[3] = da;
			for (int k = 0; k < 4; k++) { const float *r = m + 5 * k; o[k] = clamp01(col[k] * (r[0] * c[0] + r[1] * c[1] + r[2] * c[2] + r[3] * c[3] + r[4])); }
			float a2 = o[3] * cov;
			p[2] = (uint8_t)(clamp01(o[0] * a2 + c[0] * da * (1 - a2)) * 255 + 0.5f);
			p[1] = (uint8_t)(clamp01(o[1] * a2 + c[1] * da * (1 - a2)) * 255 + 0.5f);
			p[0] = (uint8_t)(clamp01(o[2] * a2 + c[2] * da * (1 - a2)) * 255 + 0.5f);
			p[3] = (uint8_t)(clamp01(a2 + da * (1 - a2)) * 255 + 0.5f);
		}
	}
}

void ws_glass_field(const ws_glass *g, int ox, int oy, int x0, int y0, int W, int H, float *fd)
{
	float k = g->smooth > 1e-4f ? g->smooth : 1e-4f;
	for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
		float px = x0 + x + 0.5f, py = y0 + y + 0.5f, D = 1e4f, Gx = 0, Gy = 0; int have = 0;
		for (int e = 0; e < g->nel; e++) {
			const int *el = g->el[e]; float ew = (float)el[2], eh = (float)el[3], r = (float)el[4], hw = ew / 2, hh = eh / 2;
			if (r > hw) r = hw; if (r > hh) r = hh; if (r < 0) r = 0;
			float dx = px - (ox + el[0] + hw), dy = py - (oy + el[1] + hh), sx_ = dx < 0 ? -1.0f : 1.0f, sy_ = dy < 0 ? -1.0f : 1.0f;
			float qx = fabsf(dx) - (hw - r), qy = fabsf(dy) - (hh - r), d, gx, gy;
			if (qx > 0 && qy > 0) { float l = sqrtf(qx * qx + qy * qy); d = l - r; gx = qx / l * sx_; gy = qy / l * sy_; }
			else if (qx > qy) { d = qx - r; gx = sx_; gy = 0; }
			else { d = qy - r; gx = 0; gy = sy_; }
			if (!have) { D = d; Gx = gx; Gy = gy; have = 1; continue; }
			float kk = k * clamp01(0.5f - 0.5f * (gx * Gx + gy * Gy)), h = kk > 1e-6f ? clamp01(0.5f + 0.5f * (D - d) / kk) : (D > d ? 1.0f : D < d ? 0.0f : 0.5f);
			D = D + (d - D) * h - kk * h * (1 - h); Gx = Gx + (gx - Gx) * h; Gy = Gy + (gy - Gy) * h;
		}
		float *o = fd + ((size_t)y * W + x) * 4; o[0] = D; o[1] = Gx; o[2] = Gy; o[3] = 1;
	}
}

int ws_glass_gpu(ws_surface *img, const ws_glass *g, int ox, int oy)
{
	if (!g->has_params || !glass_init()) return 0;
	int sx = ox + g->rect.x, sy = oy + g->rect.y, sw = g->rect.w, sh = g->rect.h, M = getenv("WS_GLASS_MARGIN") ? atoi(getenv("WS_GLASS_MARGIN")) : 160;	/* the backdrop around the shape: the blurred levels reach far (a narrow margin repeats its edge columns: stripes) */
	int x0 = sx - M < 0 ? 0 : sx - M, y0 = sy - M < 0 ? 0 : sy - M, x1 = sx + sw + M > img->w ? img->w : sx + sw + M, y1 = sy + sh + M > img->h ? img->h : sy + sh + M;
	int W = x1 - x0, H = y1 - y0;
	if (W < 8 || H < 8) { if (getenv("WS_GLASS_DEBUG")) fprintf(stderr, "glass_gpu: region %dx%d too small (origin %d,%d rect %d,%d %dx%d, image %dx%d)\n", W, H, ox, oy, g->rect.x, g->rect.y, g->rect.w, g->rect.h, img->w, img->h); return 0; }
	int levels = 1; while ((W >> levels) > 0 || (H >> levels) > 0) levels++;
	static int use_cache = -1; if (use_cache < 0) use_cache = !(getenv("WS_GLASS_CACHE") && !strcmp(getenv("WS_GLASS_CACHE"), "0"));
	uint64_t hin = 0, hpar = 0; int ci = -1;
	if (use_cache) {
		hin = 0xcbf29ce484222325ULL;
		for (int y = 0; y < H; y++) hin = hash_bytes(hin, img->px + (size_t)(y0 + y) * img->stride + (size_t)x0 * 4, (size_t)W * 4);
		hpar = hash_bytes(0x84222325cbf29ce4ULL, &g->rect, sizeof g->rect);
		int ints[4] = { g->radius, g->mode, g->has_under, sx - x0 }; hpar = hash_bytes(hpar, ints, sizeof ints);
		hpar = hash_bytes(hpar, g->p, sizeof g->p); hpar = hash_bytes(hpar, g->set, sizeof g->set); hpar = hash_bytes(hpar, &g->src_blur, sizeof g->src_blur);
		if (g->nfill) hpar = hash_bytes(hpar, g->fill, sizeof g->fill[0] * (size_t)g->nfill);
		hpar = hash_bytes(hpar, &g->backdrop_id, sizeof g->backdrop_id);
		if (g->nel >= 2) { hpar = hash_bytes(hpar, g->el, sizeof(int[5]) * (size_t)g->nel); hpar = hash_bytes(hpar, &g->smooth, sizeof g->smooth); }
		static int verify = -1; if (verify < 0) verify = getenv("WS_GLASS_CACHE_VERIFY") && *getenv("WS_GLASS_CACHE_VERIFY") == '1';	/* debug: draw anyway and compare with what the cache had */
		for (int i = 0; i < GC_N && !verify; i++) if (gc[i].out && gc[i].sx == x0 && gc[i].sy == y0 && gc[i].W == W && gc[i].H == H && gc[i].hin == hin && gc[i].hpar == hpar) {
			for (int y = 0; y < H; y++) memcpy(img->px + (size_t)(y0 + y) * img->stride + (size_t)x0 * 4, gc[i].out + (size_t)y * W * 4, (size_t)W * 4);
			gc[i].age = ++gc_clock;
			if (getenv("WS_GLASS_DEBUG")) { static int hits; if (++hits % 100 == 1) fprintf(stderr, "glass_gpu: cache hits %d\n", hits); }
			return 1;
		}
		if (getenv("WS_GLASS_DEBUG")) { static int miss; if (++miss % 100 == 1) fprintf(stderr, "glass_gpu: cache misses %d\n", miss); }
		ci = 0; for (int i = 1; i < GC_N; i++) if (!gc[i].out || (gc[ci].out && gc[i].age < gc[ci].age)) ci = i;	/* a free slot, else the least recently used */
	}

	/* the backdrop with its mipmaps (2 x 2 averages) */
	uint32_t fmt = getenv("WS_GLASS_SRGB") && atoi(getenv("WS_GLASS_SRGB")) ? 81 /* BGRA8Unorm_sRGB: the shader works on linear values */ : 80;
	pmw_texture_desc td = { 2, fmt, 1 | 4, 0, (uint64_t)W, (uint64_t)H, 1, (uint64_t)levels, 1, 1, 0 };
	uint64_t src = pmwc_texture(&td);
	pmw_texture_desc tdd = { 2, fmt, 1 | 4, 0, (uint64_t)W, (uint64_t)H, 1, 1, 1, 1, 0 };
	uint64_t dst = pmwc_texture(&tdd);
	if (!src || !dst) { if (getenv("WS_GLASS_DEBUG")) fprintf(stderr, "glass_gpu: textures %dx%d levels %d: %llx %llx\n", W, H, levels, (unsigned long long)src, (unsigned long long)dst); pmwc_release(src); pmwc_release(dst); return 0; }
	uint8_t *lv = malloc((size_t)W * H * 4), *nx = malloc((size_t)W * H * 4);
	for (int y = 0; y < H; y++) memcpy(lv + (size_t)y * W * 4, img->px + (size_t)(y0 + y) * img->stride + (size_t)x0 * 4, (size_t)W * 4);
	if (g->backdrop_id && ws_glass_luma) {		/* the average luma (Rec. 709) of the backdrop under the shape (calculate_average_luma), quantised to 1/64 as update_backdrop_luma does: reported when it changes */
		double acc = 0; long cnt = 0;
		for (int y = sy - y0; y < sy - y0 + sh; y += 2) for (int x = sx - x0; x < sx - x0 + sw; x += 2) { if (x < 0 || y < 0 || x >= W || y >= H) continue; const uint8_t *p = lv + ((size_t)y * W + x) * 4; acc += 0.2126 * p[2] + 0.7152 * p[1] + 0.0722 * p[0]; cnt++; }
		float luma = cnt ? (float)(acc / cnt / 255.0) : 0; luma = floorf(luma * 64 + 0.5f) / 64;
		static struct { uint64_t id; float l; double t; } seen[64]; int k2, slot = -1;
		struct timespec ts_; clock_gettime(CLOCK_MONOTONIC, &ts_); double tnow = ts_.tv_sec + ts_.tv_nsec / 1e9;
		for (k2 = 0; k2 < 64; k2++) if (seen[k2].id == g->backdrop_id) { slot = k2; break; }
		if (slot < 0) for (k2 = 0; k2 < 64; k2++) if (!seen[k2].id) { slot = k2; seen[k2].id = g->backdrop_id; seen[k2].l = -1; break; }
		if (slot < 0) { slot = 0; for (k2 = 1; k2 < 64; k2++) if (seen[k2].t < seen[slot].t) slot = k2; seen[slot].id = g->backdrop_id; seen[slot].l = -1; seen[slot].t = 0; }	/* full (every window AppKit makes has backdrops of its own, and the table kept the first 64 for ever: no luma was sent after them): the one seen longest ago goes */
		if (getenv("WS_GLASS_LUMA_ALL") && *getenv("WS_GLASS_LUMA_ALL")) { static int c3; if (c3++ < 400) fprintf(stderr, "glass_luma %d,%d %dx%d %.4f\n", sx, sy, sw, sh, luma); }
		/* update_backdrop_luma samples each tracked backdrop whose group was rendered again (its generation changed) and sends the value every time, changed or not: SwiftUI smooths it over the messages (one message moved inputFaceColorMatrixWhite 0.95 -> 0.9497 and the transition stopped).
		 * Here a shape is drawn only when its region was damaged, which is that condition; the Mac's sample period (next time rounded to 1/4 s) would need a compose scheduled for later, so every draw sends */
		if (slot >= 0) { seen[slot].l = luma; seen[slot].t = tnow; ws_glass_luma(g->owner, g->backdrop_id, luma); }
	}
	int grp = g->nel >= 2 && pso_grp;
	float *fd = NULL;
	if (grp) {	/* the group's distance field, as SDFElementGroupNode draws it (LayerNode::apply, decompiled): each element's signed distance in device pixels (negative inside) with its
			 * gradient, in a float surface, the first one copied, the next ones combined with ShaderUtils::sdf_union(src, dst, k), k = max(smoothness, 1e-4):
			 *   kk = k * saturate(0.5 - 0.5 * dot(src.g, dst.g)); h = saturate(0.5 + 0.5 * (dst.d - src.d) / kk); d = mix(dst.d, src.d, h) - kk * h * (1 - h); g = mix(dst.g, src.g, h) */
		fd = malloc((size_t)W * H * 16); ws_glass_field(g, ox, oy, x0, y0, W, H, fd);
	}
	pmwc_texture_replace(dst, (uint32_t)W, (uint32_t)H, lv, (uint64_t)W * 4);	/* the target: the backdrop as it is */
	if (g->src_blur > 0) {		/* the glass reads its container's gaussianBlur backdrop (inputRadius; sigma = radius / WS_GLASS_BLUR_DIV, 2 by default) */
		float div = getenv("WS_GLASS_BLUR_DIV") ? (float)atof(getenv("WS_GLASS_BLUR_DIV")) : 2.0f;
		ws_surface t = { 0 }; t.w = W; t.h = H; t.stride = (size_t)W * 4; t.px = lv;
		if (ws_glass_pre && ws_glass_under) {	/* the blur of the window's gaussianBlur backdrop reaches only what lies below it (the desktop), not the window's own content drawn after it: source = under + (1 - under alpha) * blur(screen before under) */
			uint8_t *pb = malloc((size_t)W * H * 4);
			for (int y = 0; y < H; y++) memcpy(pb + (size_t)y * W * 4, ws_glass_pre->px + (size_t)(y0 + y) * ws_glass_pre->stride + (size_t)x0 * 4, (size_t)W * 4);
			uint8_t *raw = malloc((size_t)W * H * 4); memcpy(raw, pb, (size_t)W * H * 4);
			ws_surface t2 = { 0 }; t2.w = W; t2.h = H; t2.stride = (size_t)W * 4; t2.px = pb;
			ws_blur_region(&t2, (ws_rect){ 0, 0, W, H }, (ws_rect){ 0, 0, W, H }, g->src_blur / div);
			for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
				int ux = x0 + x - ws_glass_under_x, uy = y0 + y - ws_glass_under_y; int ua = 0;
				if (ux >= 0 && uy >= 0 && ux < ws_glass_under->w && uy < ws_glass_under->h) ua = ws_glass_under->px[(size_t)uy * ws_glass_under->stride + (size_t)ux * 4 + 3];
				uint8_t *o = lv + ((size_t)y * W + x) * 4; const uint8_t *b2 = pb + ((size_t)y * W + x) * 4, *r2 = raw + ((size_t)y * W + x) * 4;
				for (int c = 0; c < 4; c++) { int v = o[c] + (255 - ua) * (b2[c] - r2[c]) / 255; o[c] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }
			}
			free(pb); free(raw);
		} else
		ws_blur_region(&t, (ws_rect){ 0, 0, W, H }, (ws_rect){ 0, 0, W, H }, g->src_blur / div);
	}
	pmwc_texture_replace(src, (uint32_t)W, (uint32_t)H, lv, (uint64_t)W * 4);
	int lw = W, lh = H;
	for (int l = 1; l < levels; l++) {
		int nw = lw > 1 ? lw / 2 : 1, nh = lh > 1 ? lh / 2 : 1;
		/* a 4 x 4 tent (1 3 3 1) around each 2 x 2 block: smoother levels than a plain average (the shader blends between levels for its blur; QuartzCore makes its levels with its own downsample shaders) */
		for (int y = 0; y < nh; y++) for (int x = 0; x < nw; x++) for (int c = 0; c < 4; c++) {
			static const int wt[4] = { 1, 3, 3, 1 }; int acc = 0;
			for (int j = 0; j < 4; j++) { int yy = 2 * y - 1 + j; yy = yy < 0 ? 0 : yy >= lh ? lh - 1 : yy;
				for (int i = 0; i < 4; i++) { int xx = 2 * x - 1 + i; xx = xx < 0 ? 0 : xx >= lw ? lw - 1 : xx; acc += wt[i] * wt[j] * lv[(yy * lw + xx) * 4 + c]; } }
			nx[(y * nw + x) * 4 + c] = (uint8_t)((acc + 32) / 64);
		}
		{ uint8_t *t = lv; lv = nx; nx = t; } lw = nw; lh = nh;
		size_t hd = 8 + sizeof(pmw_region) + 8 + 16; uint8_t *q = malloc(hd + (size_t)lw * lh * 4);
		pmw_region rg = { 0, 0, 0, (uint64_t)lw, (uint64_t)lh, 1 }; uint32_t ls[2] = { (uint32_t)l, 0 }; uint64_t bb[2] = { (uint64_t)lw * 4, 0 };
		memcpy(q, &src, 8); memcpy(q + 8, &rg, sizeof rg); memcpy(q + 8 + sizeof rg, ls, 8); memcpy(q + 16 + sizeof rg, bb, 16); memcpy(q + hd, lv, (size_t)lw * lh * 4);
		pmwc_call(PMW_TEXTURE_REPLACE, q, (uint32_t)(hd + (size_t)lw * lh * 4), NULL, NULL); free(q);
	}

	uint8_t u[320]; ws_glass_block(g, sw, sh, W, H, u); uint8_t *G = u + 48; float hx = sw / 2.0f, hy = sh / 2.0f; (void)G;	/* the uniforms */
	float edr = 1;
	if (getenv("WS_GLASS_SHAPES") && *getenv("WS_GLASS_SHAPES")) { static float lastw[64]; static int cnt; int si = (sx * 7 + sy) & 63; if (lastw[si] != K(g, 0x179, 1) && cnt++ < 400) { lastw[si] = K(g, 0x179, 1); fprintf(stderr, "glass_shape %d,%d %dx%d under %d face w %g b %g s %g tint %g %g %g %g blur %g src %g\n", sx, sy, sw, sh, g->has_under, K(g, 0x179, 1), K(g, 0x176, 0), K(g, 0x178, 1), g->p[0x177 - WS_GLASS_KEY0][0], g->p[0x177 - WS_GLASS_KEY0][1], g->p[0x177 - WS_GLASS_KEY0][2], g->p[0x177 - WS_GLASS_KEY0][3], K(g, 0x164, 30), g->src_blur); } }
	if (getenv("WS_GLASS_DEBUG")) {		/* the keys and what they became, once per shape size */
		static int done; if (done++ < 2) {
			fprintf(stderr, "glass_gpu: shape %dx%d r %d region %dx%d levels %d\n", sw, sh, g->radius, W, H, levels);
			for (int i = 0; i < WS_GLASS_KEYS; i++) if (g->set[i]) fprintf(stderr, "  key %#x = %g %g %g %g\n", WS_GLASS_KEY0 + i, g->p[i][0], g->p[i][1], g->p[i][2], g->p[i][3]);
			for (int o2 = 0; o2 < 272; o2 += 16) { float f[4]; memcpy(f, G + o2, 16); fprintf(stderr, "  u%3d: %g %g %g %g\n", o2, f[0], f[1], f[2], f[3]); }
		}
	}

	/* a quad over the region: clip-space position, sdf_uv = points from the shape's centre, src_uv in the backdrop texture */
	float cx = sx + hx - x0, cy = sy + hy - y0;
	float px[6] = { 0, (float)W, 0, (float)W, (float)W, 0 }, py[6] = { 0, 0, (float)H, 0, (float)H, (float)H }, vx[6][8];
	int flip = getenv("WS_GLASS_FLIP") ? atoi(getenv("WS_GLASS_FLIP")) : 0;
	for (int i = 0; i < 6; i++) { vx[i][0] = px[i] / W * 2 - 1; vx[i][1] = 1 - py[i] / H * 2; vx[i][2] = 0; vx[i][3] = 1;
		vx[i][4] = px[i] - cx; vx[i][5] = py[i] - cy; vx[i][6] = px[i] / W; vx[i][7] = flip ? 1 - py[i] / H : py[i] / H; }
	float mvp[16] = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 }, texmat[4] = { 1, 1, 0, 0 };

	uint64_t field = 0;
	if (grp && fd) {
		pmw_texture_desc tf = { 2, 115 /* RGBA16Float: filterable everywhere (an RGBA32Float field sampled as 0 on lavapipe) */, 1, 0, (uint64_t)W, (uint64_t)H, 1, 1, 1, 1, 0 };
		field = pmwc_texture(&tf);
		if (field) { uint16_t *hf = malloc((size_t)W * H * 8); for (size_t q = 0; q < (size_t)W * H * 4; q++) hf[q] = half_of(fd[q]); pmwc_texture_replace(field, (uint32_t)W, (uint32_t)H, (uint8_t *)hf, (uint64_t)W * 8); free(hf); }
		if (!field) grp = 0;
		for (int i = 0; i < 6; i++) vx[i][5] = vx[i][7], vx[i][4] = vx[i][6];	/* texcoord1: the field covers the region like the backdrop */
	}
	if (getenv("WS_GLASS_DEBUG") && g->nel >= 2) { static int c4; if (c4++ < 6) fprintf(stderr, "glass_gpu: group of %d, smoothness %g, region %dx%d at %d,%d, pipeline %llx field %llx, centre %g\n", g->nel, g->smooth, W, H, x0, y0, (unsigned long long)pso_grp, (unsigned long long)field, fd ? fd[((size_t)(sy - y0 + sh / 2) * W + (sx - x0 + sw / 2)) * 4] : 0.0f); }
	free(fd); fd = NULL;
	pmwc_list L = { 0 };
	pmw_render_pass rp; memset(&rp, 0, sizeof rp);
	rp.color[0].tex = dst; rp.color[0].load = 1; rp.color[0].store = 1;
	pmwc_cmd(&L, PMWC_RENDER_BEGIN, &rp, sizeof rp);
	pmwc_cmd(&L, PMWC_SET_RENDER_PSO, grp ? &pso_grp : fmt == 81 ? &pso_srgb : &pso, 8);
#define BYTES(stage, idx, ptr, len) { uint8_t b[8 + (len)]; uint32_t s2[2] = { stage, idx }; memcpy(b, s2, 8); memcpy(b + 8, ptr, len); pmwc_cmd(&L, PMWC_SET_BYTES, b, (uint16_t)sizeof b); }
	if (grp) { float tm2[8] = { 1, 1, 0, 0, 1, 1, 0, 0 }; BYTES(1, 0, vx, sizeof vx); BYTES(1, 2, mvp, 64); BYTES(1, 3, tm2, 32); BYTES(2, 1, G, 272); BYTES(2, 6, &edr, 4); }
	else { BYTES(1, 0, vx, sizeof vx); BYTES(1, 2, mvp, 64); BYTES(1, 3, texmat, 16); BYTES(2, 1, u, 320); BYTES(2, 6, &edr, 4); }
#undef BYTES
	{ uint8_t b[16]; uint32_t s2[2] = { 2, 3 }; memcpy(b, s2, 8); memcpy(b + 8, &src, 8); pmwc_cmd(&L, PMWC_SET_TEXTURE, b, sizeof b); }
	if (grp) { uint8_t b[16]; uint32_t s2[2] = { 2, 4 }; memcpy(b, s2, 8); memcpy(b + 8, &field, 8); pmwc_cmd(&L, PMWC_SET_TEXTURE, b, sizeof b); }
	{ uint64_t dr[5]; uint32_t pr[2] = { 3, 0 }; memcpy(dr, pr, 8); dr[1] = 0; dr[2] = 6; dr[3] = 1; dr[4] = 0; pmwc_cmd(&L, PMWC_DRAW, dr, sizeof dr); }
	pmwc_cmd(&L, PMWC_END, NULL, 0);
	int ok = pmwc_commit_wait(&L) == 0;
	if (!ok && getenv("WS_GLASS_DEBUG")) fprintf(stderr, "glass_gpu: the command buffer failed\n");
	free(L.b);
	if (ok && pmwc_texture_get(dst, (uint32_t)W, (uint32_t)H, nx, (uint64_t)W * 4) == 0) {
		if (g->has_under && !(getenv("WS_GLASS_NO_UNDER") && *getenv("WS_GLASS_NO_UNDER"))) vibrant_fill(nx, W, H, x0, y0, g, ox, oy, sx, sy, sw, sh);
		for (int y = 0; y < H; y++) memcpy(img->px + (size_t)(y0 + y) * img->stride + (size_t)x0 * 4, nx + (size_t)y * W * 4, (size_t)W * 4);
		if (ci >= 0) for (int i = 0; i < GC_N; i++) if (gc[i].out && gc[i].sx == x0 && gc[i].sy == y0 && gc[i].W == W && gc[i].H == H && gc[i].hin == hin && gc[i].hpar == hpar) {	/* only with WS_GLASS_CACHE_VERIFY */
			int md = 0; for (size_t k = 0; k < (size_t)W * H * 4; k++) { int d = abs((int)gc[i].out[k] - (int)nx[k]); if (d > md) md = d; }
			fprintf(stderr, "glass_gpu: cache verify %d,%d %dx%d: max difference %d\n", sx, sy, sw, sh, md); ci = i; break; }
		if (ci >= 0) { free(gc[ci].out); gc[ci].out = nx; nx = NULL; gc[ci].sx = x0; gc[ci].sy = y0; gc[ci].W = W; gc[ci].H = H; gc[ci].hin = hin; gc[ci].hpar = hpar; gc[ci].age = ++gc_clock; }
	}
	free(lv); free(nx);
	pmwc_release(src); pmwc_release(dst); pmwc_release(field);
	return ok;
}

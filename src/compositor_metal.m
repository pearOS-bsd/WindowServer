/* SPDX-License-Identifier: BSD-2-Clause
 * The window server's Metal compositor (ws_metal.h).  The windows of ws_server_walk are textures, drawn bottom to top into a private
 * target that keeps the last frame; only the damaged rectangle is drawn again and read back.  Liquid Glass of the shapes that carry the
 * parameters of a glassBackground filter is drawn with QuartzCore's own shaders (its default.metallib, as the Mac's render server does;
 * see glass_gpu.c, which does the same through the helper's protocol for the software compositor), in the same command buffer. */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "ws_metal.h"

#define QC_METALLIB "/System/Library/Frameworks/QuartzCore.framework/Versions/A/Resources/default.metallib"
#define GLASS_MARGIN 160		/* the backdrop around a glass shape (glass_gpu.c) */

typedef struct { float pos[2], uv[2]; } vtx;
struct quad_args { float size[2], drawn[2], opacity, radius, brightness, invert; };

struct layer { const uint8_t *px; int w, h; uint32_t buffer_id, gen; uint8_t *sent; };	/* sent: what the texture holds */
struct wtex { ws_wid id; int seen; id<MTLTexture> t[3]; struct layer l[3]; };	/* 0 content, 1 under the glass, 2 shadow */

struct spare { id<MTLTexture> t; MTLPixelFormat f; int w, h, mipmapped; unsigned frame; };

struct ws_metal {
	struct spare *spare; size_t nspare, capspare; unsigned frame;
	id<MTLDevice> dev; id<MTLCommandQueue> queue; id<MTLLibrary> lib, qc;
	id<MTLRenderPipelineState> window, plain_window, fill, copy, blur, under, vibrant, glass, glass_group;
	id<MTLTexture> target; id<MTLBuffer> out; int w, h;
	struct wtex *tex; size_t ntex, captex;
	id<MTLCommandBuffer> cb; id<MTLRenderCommandEncoder> enc; ws_rect clip;
	int stale, failures, glass_tried;
	const char *why; char desc[160];
	struct ws_metal_times times;
};

static double now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }

static id<MTLRenderPipelineState> pipeline(ws_metal *m, id<MTLLibrary> vl, NSString *vs, id<MTLLibrary> fl, NSString *fs, int blend, MTLVertexDescriptor *vd)
{
	MTLRenderPipelineDescriptor *d = [[MTLRenderPipelineDescriptor new] autorelease];
	id<MTLFunction> v = [vl newFunctionWithName:vs], f = [fl newFunctionWithName:fs];
	id<MTLRenderPipelineState> p = nil; NSError *e = nil;
	if (v && f) {
		d.vertexFunction = v; d.fragmentFunction = f; d.vertexDescriptor = vd;
		MTLRenderPipelineColorAttachmentDescriptor *c = d.colorAttachments[0];
		c.pixelFormat = MTLPixelFormatBGRA8Unorm;
		if (blend) {	/* premultiplied source over destination */
			c.blendingEnabled = YES;
			c.sourceRGBBlendFactor = c.sourceAlphaBlendFactor = MTLBlendFactorOne;
			c.destinationRGBBlendFactor = c.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
		}
		p = [m->dev newRenderPipelineStateWithDescriptor:d error:&e];
	}
	if (!p) fprintf(stderr, "WindowServer: Metal pipeline %s / %s: %s\n", vs.UTF8String, fs.UTF8String, e ? e.localizedDescription.UTF8String : "no such function");
	[v release]; [f release];
	return p;
}

/* QuartzCore's shaders, on the first window with glass */
static int glass_ready(ws_metal *m)
{
	if (m->glass_tried) return m->glass != nil;
	m->glass_tried = 1;
	const char *path = getenv("WS_QC_METALLIB") ? getenv("WS_QC_METALLIB") : QC_METALLIB;
	NSError *e = nil;
	m->qc = [m->dev newLibraryWithURL:[NSURL fileURLWithPath:[NSString stringWithUTF8String:path]] error:&e];
	if (!m->qc) { fprintf(stderr, "WindowServer: glass shaders not available (%s)\n", path); return 0; }
	MTLVertexDescriptor *vd = [MTLVertexDescriptor vertexDescriptor];	/* position float4, sdf_uv float2, src_uv float2 */
	vd.attributes[0].format = MTLVertexFormatFloat4; vd.attributes[1].format = vd.attributes[2].format = MTLVertexFormatFloat2;
	vd.attributes[1].offset = 16; vd.attributes[2].offset = 24; vd.layouts[0].stride = 32;
	m->glass = pipeline(m, m->qc, @"sdf_filter_vert_lpf", m->qc, @"glass_background_sdf_lpf", 1, vd);
	m->glass_group = pipeline(m, m->qc, @"variable_blur_vert_lpf", m->qc, @"glass_background_lpf", 1, vd);
	return m->glass != nil;
}

ws_metal *wsm_create(const char *metallib)
{
	@autoreleasepool {
		ws_metal *m = calloc(1, sizeof *m);
		if (!m) return NULL;
		m->dev = MTLCreateSystemDefaultDevice();
		if (!m->dev) { fprintf(stderr, "WindowServer: no Metal device\n"); free(m); return NULL; }
		/* a compiled library (metallib, or compositor.metallib beside the program), else compositor.metal beside it compiled now: the command line tools of a Mac have no offline compiler */
		NSString *dir = [[[NSBundle mainBundle] executablePath] stringByDeletingLastPathComponent];
		NSString *path = metallib ? [NSString stringWithUTF8String:metallib] : [dir stringByAppendingPathComponent:@"compositor.metallib"];
		NSError *e = nil;
		if (metallib || [[NSFileManager defaultManager] fileExistsAtPath:path]) m->lib = [m->dev newLibraryWithURL:[NSURL fileURLWithPath:path] error:&e];
		else {
			path = [dir stringByAppendingPathComponent:@"compositor.metal"];
			NSString *src = [NSString stringWithContentsOfFile:path encoding:NSUTF8StringEncoding error:&e];
			if (src) m->lib = [m->dev newLibraryWithSource:src options:nil error:&e];
		}
		m->queue = [m->dev newCommandQueue];
		if (m->lib && m->queue) {
			m->window = pipeline(m, m->lib, @"quad_vertex", m->lib, @"window_fragment", 1, nil);
			m->fill = pipeline(m, m->lib, @"quad_vertex", m->lib, @"fill_fragment", 0, nil);
			m->copy = pipeline(m, m->lib, @"quad_vertex", m->lib, @"copy_fragment", 0, nil);
			m->blur = pipeline(m, m->lib, @"quad_vertex", m->lib, @"blur_fragment", 0, nil);
			m->under = pipeline(m, m->lib, @"quad_vertex", m->lib, @"under_fragment", 0, nil);
			m->vibrant = pipeline(m, m->lib, @"quad_vertex", m->lib, @"vibrant_fragment", 0, nil);
		} else fprintf(stderr, "WindowServer: %s: %s\n", path.UTF8String, e ? e.localizedDescription.UTF8String : "no command queue");
		if (!m->window || !m->fill || !m->copy || !m->blur || !m->under || !m->vibrant) { wsm_destroy(m); return NULL; }
		snprintf(m->desc, sizeof m->desc, "Metal on %s", m->dev.name.UTF8String);
		m->stale = 1;
		return m;
	}
}

const char *wsm_describe(const ws_metal *m) { return m->desc; }
void wsm_times(const ws_metal *m, struct ws_metal_times *t) { *t = m->times; }
const char *wsm_unsupported(const ws_metal *m) { return m->why ? m->why : ""; }

static void spare_trim(ws_metal *m, unsigned keep);
static void drop(struct wtex *x) { for (int i = 0; i < 3; i++) { [x->t[i] release]; free(x->l[i].sent); } }

void wsm_destroy(ws_metal *m)
{
	if (!m) return;
	spare_trim(m, 0);
	free(m->spare);
	for (size_t i = 0; i < m->ntex; i++) drop(&m->tex[i]);
	free(m->tex);
	[m->target release]; [m->out release];
	[m->window release]; [m->fill release]; [m->copy release]; [m->blur release]; [m->under release]; [m->vibrant release]; [m->glass release]; [m->glass_group release];
	[m->lib release]; [m->qc release]; [m->queue release]; [m->dev release];
	free(m);
}

static id<MTLTexture> new_texture(ws_metal *m, MTLPixelFormat f, int w, int h, int mipmapped, MTLTextureUsage usage, int private)
{
	MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:f width:(NSUInteger)w height:(NSUInteger)h mipmapped:mipmapped ? YES : NO];
	d.usage = usage;
	if (private) d.storageMode = MTLStorageModePrivate;
	double t0 = now_ms();
	id<MTLTexture> t = [m->dev newTextureWithDescriptor:d];
	m->times.new_ms += now_ms() - t0; m->times.news++;
	return t;
}

/* ---- the window textures ---- */
static struct wtex *texture_of(ws_metal *m, ws_wid id)
{
	for (size_t i = 0; i < m->ntex; i++) if (m->tex[i].id == id) return &m->tex[i];
	if (m->ntex == m->captex) {
		size_t cap = m->captex ? m->captex * 2 : 64;
		struct wtex *t = realloc(m->tex, cap * sizeof *t);
		if (!t) return NULL;
		m->tex = t; m->captex = cap;
	}
	struct wtex *x = &m->tex[m->ntex++];
	memset(x, 0, sizeof *x); x->id = id;
	return x;
}

/* The software compositor reads a window's pixels whenever it draws an area again, so a program that changes pixels outside the damage it reported (a picture that arrives late) shows up with the next
 * redraw of that area.  A texture is a copy: it follows when the rows of the window's damage and of the frame's are compared with what was sent, and what differs is sent again.  The whole window is
 * compared when the server marks it as damaged entirely or its buffer is another one (a double buffered window takes turns): most of its pixels are usually the same, and sending them all again cost
 * more than the rest of the frame (a replaceRegion is a copy to the GPU). */
static void send_rows(ws_metal *m, struct wtex *x, int i, const ws_surface *s, int x0, int y0, int x1, int y1)
{
	struct layer *l = &x->l[i];
	double t0 = now_ms();
	[x->t[i] replaceRegion:MTLRegionMake2D((NSUInteger)x0, (NSUInteger)y0, (NSUInteger)(x1 - x0), (NSUInteger)(y1 - y0)) mipmapLevel:0 withBytes:s->px + (size_t)y0 * s->stride + (size_t)x0 * 4 bytesPerRow:s->stride];
	if (l->sent) for (int y = y0; y < y1; y++) memcpy(l->sent + ((size_t)y * s->w + x0) * 4, s->px + (size_t)y * s->stride + (size_t)x0 * 4, (size_t)(x1 - x0) * 4);
	m->times.upload_ms += now_ms() - t0; m->times.uploads++; m->times.upload_bytes += (size_t)(x1 - x0) * (y1 - y0) * 4;
}

#define BAND 64		/* rows compared by one thread at a time */
#define JOIN 16		/* runs of changed rows closer than this are sent together: one request each */
static void upload(ws_metal *m, struct wtex *x, int i, const ws_surface *s, uint32_t buffer_id, uint32_t gen, int all, const ws_rect *damage, const ws_rect *frame)
{
	struct layer *l = &x->l[i];
	if (!s || !s->px || s->w <= 0 || s->h <= 0) return;
	int fresh = 0;
	if (!x->t[i] || l->w != s->w || l->h != s->h) {
		[x->t[i] release];
		x->t[i] = new_texture(m, MTLPixelFormatBGRA8Unorm, s->w, s->h, 0, MTLTextureUsageShaderRead, 0);
		free(l->sent); l->sent = malloc((size_t)s->w * s->h * 4);
		fresh = 1;
	}
	if (l->px != s->px || l->buffer_id != buffer_id || l->gen != gen) all = 1;
	l->px = s->px; l->w = s->w; l->h = s->h; l->buffer_id = buffer_id; l->gen = gen;
	int x0 = 0, y0 = 0, x1 = s->w, y1 = s->h;
	if (fresh || !l->sent) { send_rows(m, x, i, s, x0, y0, x1, y1); return; }
	if (!all) {
		x0 = s->w; y0 = s->h; x1 = 0; y1 = 0;
		for (int k = 0; k < 2; k++) {
			const ws_rect *q = k ? frame : damage;
			if (!q || q->w <= 0 || q->h <= 0) continue;
			if (q->x < x0) x0 = q->x; if (q->y < y0) y0 = q->y;
			if (q->x + q->w > x1) x1 = q->x + q->w; if (q->y + q->h > y1) y1 = q->y + q->h;
		}
		if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > s->w) x1 = s->w; if (y1 > s->h) y1 = s->h;
	}
	if (x1 <= x0 || y1 <= y0) return;
	double c0 = now_ms();
	size_t row = (size_t)(x1 - x0) * 4, rows = (size_t)(y1 - y0);
	uint8_t *changed = calloc(rows, 1);
	if (!changed) { send_rows(m, x, i, s, x0, y0, x1, y1); return; }
	const uint8_t *now = s->px + (size_t)y0 * s->stride + (size_t)x0 * 4, *was = l->sent + ((size_t)y0 * s->w + x0) * 4;
	size_t stride = s->stride, was_stride = (size_t)s->w * 4, bands = (rows + BAND - 1) / BAND;
	void (^band)(size_t) = ^(size_t b) {
		for (size_t y = b * BAND; y < rows && y < (b + 1) * BAND; y++) changed[y] = memcmp(now + y * stride, was + y * was_stride, row) != 0;
	};
	if (bands > 2) dispatch_apply(bands, dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), band);
	else for (size_t b = 0; b < bands; b++) band(b);
	m->times.cmp_ms += now_ms() - c0;
	for (size_t y = 0; y < rows;) {
		if (!changed[y]) { y++; continue; }
		size_t end = y + 1, gap = 0;
		for (size_t q = end; q < rows && gap < JOIN; q++) { if (changed[q]) { end = q + 1; gap = 0; } else gap++; }
		send_rows(m, x, i, s, x0, y0 + (int)y, x1, y0 + (int)end);
		y = end;
	}
	free(changed);
}

/* ---- passes ---- */
static void pass_end(ws_metal *m) { if (m->enc) { [m->enc endEncoding]; m->enc = nil; } }

static void pass_begin(ws_metal *m, id<MTLTexture> t, ws_rect clip)
{
	pass_end(m);
	MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
	rp.colorAttachments[0].texture = t; rp.colorAttachments[0].loadAction = MTLLoadActionLoad; rp.colorAttachments[0].storeAction = MTLStoreActionStore;
	m->enc = [m->cb renderCommandEncoderWithDescriptor:rp];
	[m->enc setScissorRect:(MTLScissorRect){ (NSUInteger)clip.x, (NSUInteger)clip.y, (NSUInteger)clip.w, (NSUInteger)clip.h }];
	float screen[2] = { (float)t.width, (float)t.height };
	[m->enc setVertexBytes:screen length:sizeof screen atIndex:1];
}

static void target_pass(ws_metal *m) { if (!m->enc) pass_begin(m, m->target, m->clip); }

static void quad(ws_metal *m, float x, float y, float w, float h, float u, float v)	/* a rectangle whose source pixels start at (u, v) */
{
	vtx q[6] = { { { x, y }, { u, v } }, { { x + w, y }, { u + w, v } }, { { x, y + h }, { u, v + h } }, { { x + w, y }, { u + w, v } }, { { x + w, y + h }, { u + w, v + h } }, { { x, y + h }, { u, v + h } } };
	[m->enc setVertexBytes:q length:sizeof q atIndex:0];
	[m->enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
}

static void copy_region(ws_metal *m, id<MTLTexture> from, ws_rect r, id<MTLTexture> to)
{
	pass_end(m);
	id<MTLBlitCommandEncoder> b = [m->cb blitCommandEncoder];
	[b copyFromTexture:from sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake((NSUInteger)r.x, (NSUInteger)r.y, 0) sourceSize:MTLSizeMake((NSUInteger)r.w, (NSUInteger)r.h, 1)
	    toTexture:to destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
	[b endEncoding];
}

/* A texture for the time of one frame.  Making one is a round trip to the GPU's side (10 ms a frame for the four glass shapes of a desktop in the VM), and the next frame asks for the same sizes:
 * they are kept.  Whoever takes one writes all of it before reading. */
static id<MTLTexture> scratch(ws_metal *m, MTLPixelFormat f, int w, int h, int mipmapped)
{
	for (size_t i = 0; i < m->nspare; i++) {
		struct spare *p = &m->spare[i];
		if (p->frame != m->frame && p->f == f && p->w == w && p->h == h && p->mipmapped == mipmapped) { p->frame = m->frame; return p->t; }
	}
	id<MTLTexture> t = new_texture(m, f, w, h, mipmapped, MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget, f == MTLPixelFormatBGRA8Unorm);
	if (m->nspare == m->capspare) {
		size_t cap = m->capspare ? m->capspare * 2 : 32;
		struct spare *p = realloc(m->spare, cap * sizeof *p);
		if (!p) return [t autorelease];
		m->spare = p; m->capspare = cap;
	}
	m->spare[m->nspare++] = (struct spare){ t, f, w, h, mipmapped, m->frame };
	return t;
}

/* those not asked for in the last frames go: every one after a frame of another shape would otherwise stay */
static void spare_trim(ws_metal *m, unsigned keep)
{
	for (size_t i = m->nspare; i-- > 0;)
		if (m->frame - m->spare[i].frame >= keep) { [m->spare[i].t release]; m->spare[i] = m->spare[--m->nspare]; }
}

/* the Gaussian of src (w x h) into dst, through a temporary */
static void blur(ws_metal *m, id<MTLTexture> src, id<MTLTexture> dst, int w, int h, float sigma)
{
	id<MTLTexture> tmp = scratch(m, MTLPixelFormatBGRA8Unorm, w, h, 0);
	ws_rect all = { 0, 0, w, h };
	for (int i = 0; i < 2; i++) {
		struct { float step[2], sigma, pad; } b = { { i ? 0.0f : 1.0f, i ? 1.0f : 0.0f }, sigma, 0 };
		pass_begin(m, i ? dst : tmp, all);
		[m->enc setRenderPipelineState:m->blur];
		[m->enc setFragmentTexture:i ? tmp : src atIndex:0];
		[m->enc setFragmentBytes:&b length:sizeof b atIndex:0];
		quad(m, 0, 0, (float)w, (float)h, 0, 0);
	}
	pass_end(m);
}

/* ---- a window's pixels ---- */
struct placed { float x, y, w, h; };

static void draw_layer(ws_metal *m, id<MTLTexture> t, const ws_visit *v, struct placed at, struct quad_args *a, int transformed)
{
	target_pass(m);
	[m->enc setRenderPipelineState:m->window];
	[m->enc setFragmentTexture:t atIndex:0];
	[m->enc setFragmentBytes:a length:sizeof *a atIndex:0];
	if (v->mesh) {		/* SetWindowWarp: srcX srcY dstX dstY per point, y up */
		int cols = v->mcols, rows = v->mrows, n = (cols - 1) * (rows - 1) * 6, k = 0;
		vtx *q = malloc((size_t)(n > 0 ? n : 1) * sizeof *q);
		if (!q || n <= 0) { free(q); return; }
		for (int j = 0; j + 1 < rows; j++) for (int i = 0; i + 1 < cols; i++) {
			static const int c[6][2] = { { 0, 0 }, { 1, 0 }, { 0, 1 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
			for (int p = 0; p < 6; p++, k++) {
				const float *g = v->mesh + 4 * ((size_t)(j + c[p][1]) * cols + i + c[p][0]);
				q[k] = (vtx){ { g[2], (float)m->h - g[3] }, { g[0], at.h - g[1] } };
			}
		}
		id<MTLBuffer> b = [[m->dev newBufferWithBytes:q length:(size_t)n * sizeof *q options:MTLResourceStorageModeShared] autorelease];
		free(q);
		[m->enc setVertexBuffer:b offset:0 atIndex:0];
		[m->enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:(NSUInteger)n];
	} else if (transformed) {	/* SetWindowTransform: a b c d tx ty about the window centre */
		float cx = at.w / 2, cy = at.h / 2;
		vtx q[6];
		static const int c[6] = { 0, 1, 2, 1, 3, 2 };
		for (int p = 0; p < 6; p++) {
			float u = c[p] & 1 ? at.w : 0, w = c[p] & 2 ? at.h : 0, px = u - cx, py = w - cy;
			q[p] = (vtx){ { at.x + v->xf[0] * px + v->xf[2] * py + cx + v->xf[4], at.y + v->xf[1] * px + v->xf[3] * py + cy + v->xf[5] }, { u, w } };
		}
		[m->enc setVertexBytes:q length:sizeof q atIndex:0];
		[m->enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
	} else quad(m, at.x, at.y, at.w, at.h, 0, 0);
}

static struct quad_args args_of(const ws_visit *v, const struct layer *l, int frame_w, int frame_h, struct placed *at)
{
	struct quad_args a = { { (float)l->w, (float)l->h }, { 0, 0 }, 0, (float)v->corner_radius, 1, 0 };
	int o = (int)(v->alpha * 256.0f + 0.5f);
	a.opacity = (float)(o > 256 ? 256 : o < 0 ? 0 : o);
	a.drawn[0] = at->w = (float)(l->w > frame_w ? l->w : frame_w);
	a.drawn[1] = at->h = (float)(l->h > frame_h ? l->h : frame_h);
	if (a.radius > 0 && (a.drawn[0] < 2 * a.radius || a.drawn[1] < 2 * a.radius)) a.radius = 0;
	return a;
}

/* ---- the background blur of a window (SetWindowBackgroundBlurRadius) ---- */
static void backdrop_blur(ws_metal *m, ws_rect f, float sigma)
{
	int pad = (int)ceilf(3.0f * sigma);
	int x0 = f.x - pad < 0 ? 0 : f.x - pad, y0 = f.y - pad < 0 ? 0 : f.y - pad, x1 = f.x + f.w + pad > m->w ? m->w : f.x + f.w + pad, y1 = f.y + f.h + pad > m->h ? m->h : f.y + f.h + pad;
	if (x1 - x0 < 1 || y1 - y0 < 1 || f.w < 1 || f.h < 1 || sigma <= 0) return;
	if (f.x >= m->clip.x + m->clip.w || f.y >= m->clip.y + m->clip.h || f.x + f.w <= m->clip.x || f.y + f.h <= m->clip.y) return;
	ws_rect r = { x0, y0, x1 - x0, y1 - y0 };
	id<MTLTexture> cur = scratch(m, MTLPixelFormatBGRA8Unorm, r.w, r.h, 0), soft = scratch(m, MTLPixelFormatBGRA8Unorm, r.w, r.h, 0);
	copy_region(m, m->target, r, cur);
	blur(m, cur, soft, r.w, r.h, sigma);
	target_pass(m);
	[m->enc setRenderPipelineState:m->copy];
	[m->enc setFragmentTexture:soft atIndex:0];
	quad(m, (float)f.x, (float)f.y, (float)f.w, (float)f.h, (float)(f.x - x0), (float)(f.y - y0));
}

/* ---- Liquid Glass ---- */
static uint16_t half_of(float f)
{
	uint32_t x; memcpy(&x, &f, 4);
	uint32_t s = (x >> 16) & 0x8000; int e = (int)((x >> 23) & 0xff) - 127 + 15; uint32_t n = x & 0x7fffff;
	if (((x >> 23) & 0xff) == 0 || e <= 0) return (uint16_t)s;
	if (e >= 31) return (uint16_t)(s | 0x7c00);
	return (uint16_t)(s | ((uint32_t)e << 10) | (n >> 13));
}

static void vibrant(ws_metal *m, const ws_glass *g, ws_rect region, int ox, int oy)
{
	for (int f = 0; f < g->nfill; f++) {
		struct { float el[8][4], radius[8], row[4][4], bias[4], color[4]; int nel, pad[3]; } a;
		memset(&a, 0, sizeof a);
		a.nel = g->nel >= 2 ? g->nel : 1;
		for (int e = 0; e < a.nel; e++) {
			int group = g->nel >= 2;
			a.el[e][0] = (float)(ox + (group ? g->el[e][0] : g->rect.x)); a.el[e][1] = (float)(oy + (group ? g->el[e][1] : g->rect.y));
			a.el[e][2] = (float)(group ? g->el[e][2] : g->rect.w); a.el[e][3] = (float)(group ? g->el[e][3] : g->rect.h);
			a.radius[e] = (float)(group ? g->el[e][4] : g->radius);
		}
		const float *mx = g->fill[f];
		for (int k = 0; k < 4; k++) { for (int j = 0; j < 4; j++) a.row[k][j] = mx[5 * k + j]; a.bias[k] = mx[5 * k + 4]; a.color[k] = mx[20 + k]; }
		id<MTLTexture> cur = scratch(m, MTLPixelFormatBGRA8Unorm, region.w, region.h, 0);
		copy_region(m, m->target, region, cur);
		target_pass(m);
		[m->enc setRenderPipelineState:m->vibrant];
		[m->enc setFragmentTexture:cur atIndex:0];
		[m->enc setFragmentBytes:&a length:sizeof a atIndex:0];
		quad(m, (float)region.x, (float)region.y, (float)region.w, (float)region.h, 0, 0);
	}
}

/* one shape: ox, oy the window's origin; under / pre: the window's content below its glass and the screen before it was drawn */
static void glass(ws_metal *m, const ws_glass *g, int ox, int oy, id<MTLTexture> under, id<MTLTexture> pre)
{
	int sx = ox + g->rect.x, sy = oy + g->rect.y, sw = g->rect.w, sh = g->rect.h, M = GLASS_MARGIN;
	int x0 = sx - M < 0 ? 0 : sx - M, y0 = sy - M < 0 ? 0 : sy - M, x1 = sx + sw + M > m->w ? m->w : sx + sw + M, y1 = sy + sh + M > m->h ? m->h : sy + sh + M;
	int W = x1 - x0, H = y1 - y0;
	if (W < 8 || H < 8) return;
	ws_rect r = { x0, y0, W, H };
	if (sx - 64 >= m->clip.x + m->clip.w || sy - 64 >= m->clip.y + m->clip.h || sx + sw + 64 <= m->clip.x || sy + sh + 64 <= m->clip.y) return;	/* nothing of it is in the damage */
	id<MTLTexture> back = scratch(m, MTLPixelFormatBGRA8Unorm, W, H, 1);
	if (g->src_blur > 0) {		/* the glass reads its container's gaussianBlur backdrop */
		id<MTLTexture> cur = scratch(m, MTLPixelFormatBGRA8Unorm, W, H, 0);
		copy_region(m, m->target, r, cur);
		if (pre && under) {
			id<MTLTexture> sharp = scratch(m, MTLPixelFormatBGRA8Unorm, W, H, 0), soft = scratch(m, MTLPixelFormatBGRA8Unorm, W, H, 0);
			copy_region(m, pre, r, sharp);
			blur(m, sharp, soft, W, H, g->src_blur / 2);
			float origin[2] = { (float)(x0 - ox), (float)(y0 - oy) };
			pass_begin(m, back, (ws_rect){ 0, 0, W, H });
			[m->enc setRenderPipelineState:m->under];
			[m->enc setFragmentTexture:cur atIndex:0]; [m->enc setFragmentTexture:soft atIndex:1]; [m->enc setFragmentTexture:sharp atIndex:2]; [m->enc setFragmentTexture:under atIndex:3];
			[m->enc setFragmentBytes:origin length:sizeof origin atIndex:0];
			quad(m, 0, 0, (float)W, (float)H, 0, 0);
			pass_end(m);
		} else blur(m, cur, back, W, H, g->src_blur / 2);
	} else copy_region(m, m->target, r, back);
	pass_end(m);
	id<MTLBlitCommandEncoder> b = [m->cb blitCommandEncoder];
	[b generateMipmapsForTexture:back];
	[b endEncoding];

	int group = g->nel >= 2 && m->glass_group;
	id<MTLTexture> field = nil;
	if (group) {
		float *fd = malloc((size_t)W * H * 16);
		field = scratch(m, MTLPixelFormatRGBA16Float, W, H, 0);
		if (fd && field) {
			double t0 = now_ms();
			ws_glass_field(g, ox, oy, x0, y0, W, H, fd);
			uint16_t *hf = (uint16_t *)fd;		/* in place: a half is smaller than the float it replaces */
			for (size_t q = 0; q < (size_t)W * H * 4; q++) hf[q] = half_of(fd[q]);
			[field replaceRegion:MTLRegionMake2D(0, 0, (NSUInteger)W, (NSUInteger)H) mipmapLevel:0 withBytes:hf bytesPerRow:(NSUInteger)W * 8];
			m->times.field_ms += now_ms() - t0;
		} else group = 0;
		free(fd);
	}
	m->times.glass++;
	uint8_t u[320]; ws_glass_block(g, sw, sh, W, H, u);
	float cx = sx + sw / 2.0f - x0, cy = sy + sh / 2.0f - y0, edr = 1;
	float px[6] = { 0, (float)W, 0, (float)W, (float)W, 0 }, py[6] = { 0, 0, (float)H, 0, (float)H, (float)H }, vx[6][8];
	for (int i = 0; i < 6; i++) {
		vx[i][0] = px[i] / W * 2 - 1; vx[i][1] = 1 - py[i] / H * 2; vx[i][2] = 0; vx[i][3] = 1;
		vx[i][4] = group ? px[i] / W : px[i] - cx; vx[i][5] = group ? py[i] / H : py[i] - cy; vx[i][6] = px[i] / W; vx[i][7] = py[i] / H;
	}
	float mvp[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 }, texmat[8] = { 1, 1, 0, 0, 1, 1, 0, 0 };
	target_pass(m);
	[m->enc setViewport:(MTLViewport){ x0, y0, W, H, 0, 1 }];
	[m->enc setRenderPipelineState:group ? m->glass_group : m->glass];
	[m->enc setVertexBytes:vx length:sizeof vx atIndex:0];
	[m->enc setVertexBytes:mvp length:sizeof mvp atIndex:2];
	[m->enc setVertexBytes:texmat length:group ? 32 : 16 atIndex:3];
	[m->enc setFragmentBytes:group ? u + 48 : u length:group ? 272 : 320 atIndex:1];
	[m->enc setFragmentBytes:&edr length:4 atIndex:6];
	[m->enc setFragmentTexture:back atIndex:3];
	if (group) [m->enc setFragmentTexture:field atIndex:4];
	[m->enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
	pass_end(m);
	if (g->has_under) vibrant(m, g, r, ox, oy);
}

/* ---- the frame ---- */
struct frame { ws_metal *m; ws_rect d; const char *why; int grow_only; };

static int translation(const float *xf) { return fabsf(xf[0] - 1) < 1e-3f && fabsf(xf[3] - 1) < 1e-3f && fabsf(xf[1]) < 1e-3f && fabsf(xf[2]) < 1e-3f; }

/* what the frame needs: can it be drawn, and the damage grown by the backdrop of every glass that meets it (the shader reads it) */
static void check(void *ctx, const ws_visit *v)
{
	struct frame *f = ctx;
	for (int i = 0; i < v->nglass; i++) {
		const ws_glass *g = &v->glass[i];
		if (g->mode <= 0 || g->rect.w <= 3 || g->rect.h <= 3 || v->mesh) continue;
		if (!((g->mode == 9 || g->mode == 10) && g->has_params)) { f->why = "a glass material without glassBackground parameters"; return; }
		if (!glass_ready(f->m)) { f->why = "no glass shaders"; return; }
		int x0 = v->frame.x + g->rect.x - GLASS_MARGIN, y0 = v->frame.y + g->rect.y - GLASS_MARGIN, x1 = x0 + g->rect.w + 2 * GLASS_MARGIN, y1 = y0 + g->rect.h + 2 * GLASS_MARGIN;
		ws_rect d = f->d;
		if (x0 < d.x + d.w && d.x < x1 && y0 < d.y + d.h && d.y < y1) {
			if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > f->m->w) x1 = f->m->w; if (y1 > f->m->h) y1 = f->m->h;
			if (x0 < d.x || y0 < d.y || x1 > d.x + d.w || y1 > d.y + d.h) f->grow_only = 1;
			int ex = d.x + d.w, ey = d.y + d.h;
			if (x0 < d.x) d.x = x0; if (y0 < d.y) d.y = y0; if (x1 > ex) ex = x1; if (y1 > ey) ey = y1;
			d.w = ex - d.x; d.h = ey - d.y; f->d = d;
		}
	}
}

static void draw_window_in(void *ctx, const ws_visit *v);
static void draw_window(void *ctx, const ws_visit *v)
{
	double t0 = now_ms();
	draw_window_in(ctx, v);
	((struct frame *)ctx)->m->times.cb_ms += now_ms() - t0;
}
static void draw_window_in(void *ctx, const ws_visit *v)
{
	struct frame *f = ctx; ws_metal *m = f->m;
	struct wtex *x = texture_of(m, v->id);
	if (!x) return;
	x->seen = 1;
	/* the frame's damage in the window's own pixels; a window that a transform or a mesh moves is compared whole */
	ws_rect in = { f->d.x - v->frame.x, f->d.y - v->frame.y, f->d.w, f->d.h };
	if (v->has_xf || v->mesh) in = (ws_rect){ 0, 0, 1 << 15, 1 << 15 };
	upload(m, x, 0, v->pixels, v->buffer_id, 0, v->full_damage, v->has_damage ? &v->damage : NULL, &in);
	if (v->has_under) upload(m, x, 1, v->under, 0, 0, v->full_damage, v->has_damage ? &v->damage : NULL, &in);
	upload(m, x, 2, v->shadow, 0, v->shadow_gen, 0, NULL, NULL);

	int transformed = v->has_xf, moved = v->has_xf && translation(v->xf);
	int gx = (int)floorf(v->frame.x + (moved ? v->xf[4] : 0) + 0.5f), gy = (int)floorf(v->frame.y + (moved ? v->xf[5] : 0) + 0.5f);
	int has_glass = 0;
	for (int i = 0; i < v->nglass; i++) if (v->glass[i].mode > 0 && v->glass[i].rect.w > 3 && v->glass[i].rect.h > 3) has_glass = 1;
	id<MTLTexture> under = v->has_under && v->under ? x->t[1] : nil, pre = nil;
	struct placed at;

	if (under && !v->mesh) {	/* the content below the glass first: the glass reads it */
		int blurred = 0;
		for (int i = 0; i < v->nglass; i++) if (v->glass[i].src_blur > 0) blurred = 1;
		if (has_glass && blurred) { pre = scratch(m, MTLPixelFormatBGRA8Unorm, m->w, m->h, 0); copy_region(m, m->target, (ws_rect){ 0, 0, m->w, m->h }, pre); }
		struct quad_args a = args_of(v, &x->l[1], x->l[1].w, x->l[1].h, &at);
		a.brightness = 1;
		at.x = (float)(has_glass ? gx : v->frame.x); at.y = (float)(has_glass ? gy : v->frame.y);
		draw_layer(m, under, v, at, &a, has_glass ? transformed && !moved : transformed);
	}
	if (!v->mesh && has_glass && (!transformed || moved)) {
		int mixed = 0;		/* regular glass of different layers: the panel first, then each control on its own (ws_glass_regions) */
		for (int i = 0; i < v->nglass; i++) mixed |= v->glass[i].mode == 10 ? 2 : v->glass[i].mode == 9;
		for (int pass = 0; pass < 2; pass++) for (int i = 0; i < v->nglass; i++) {
			const ws_glass *g = &v->glass[i];
			if (g->mode <= 0 || g->rect.w <= 3 || g->rect.h <= 3 || pass != (mixed == 3 && g->mode == 10)) continue;
			glass(m, g, gx, gy, under, pre);
		}
	} else if (!v->mesh && !has_glass && v->blur_radius > 0 && (!transformed || moved))
		backdrop_blur(m, (ws_rect){ gx, gy, v->frame.w, v->frame.h }, ws_blur_sigma(v->blur_radius));

	if (x->t[0] && v->pixels && v->pixels->px) {
		struct quad_args a = args_of(v, &x->l[0], v->mesh ? x->l[0].w : v->frame.w, v->mesh ? x->l[0].h : v->frame.h, &at);
		a.brightness = v->brightness; a.invert = (float)v->invert;
		at.x = (float)v->frame.x; at.y = (float)v->frame.y;
		draw_layer(m, x->t[0], v, at, &a, transformed);
	}
	/* the shadow layer lies above its window; a window zoomed or moved by its transform has none */
	if (x->t[2] && v->shadow && !v->mesh && !(v->has_xf && (fabsf(v->xf[0] - 1) > 0.05f || v->xf[4] != 0 || v->xf[5] != 0))) {
		struct quad_args a = args_of(v, &x->l[2], x->l[2].w, x->l[2].h, &at);
		a.radius = 0;
		at.x = (float)v->shadow_x; at.y = (float)v->shadow_y;
		draw_layer(m, x->t[2], v, at, &a, 0);
	}
}

int wsm_render(ws_metal *m, ws_server *s, ws_surface *screen)
{
	@autoreleasepool {
		m->why = NULL;
		if ((m->why = ws_server_plain(s))) { m->stale = 1; ws_server_force_full(s); return 1; }
		if (m->w != screen->w || m->h != screen->h) {
			[m->target release]; [m->out release];
			m->w = screen->w; m->h = screen->h;
			m->target = new_texture(m, MTLPixelFormatBGRA8Unorm, m->w, m->h, 0, MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead, 1);
			m->out = [m->dev newBufferWithLength:(NSUInteger)m->w * m->h * 4 options:MTLResourceStorageModeShared];
			if (!m->target || !m->out) { m->w = m->h = 0; return -1; }
			m->stale = 1;
		}
		if (m->stale) ws_server_force_full(s);
		ws_rect d;
		double b0 = now_ms();
		if (!ws_server_frame_begin(s, screen, &d)) return 0;
		double b1 = now_ms();
		struct frame f = { m, d, NULL, 0 };
		do { f.grow_only = 0; ws_server_walk(s, check, &f); } while (f.grow_only && !f.why);
		if (f.why) { m->why = f.why; m->stale = 1; ws_server_force_full(s); return 1; }
		d = f.d;

		double t0 = now_ms();
		memset(&m->times, 0, sizeof m->times);
		m->times.begin_ms = b1 - b0; m->times.check_ms = t0 - b1;
		m->frame++;
		spare_trim(m, 8);
		m->cb = [m->queue commandBuffer]; m->enc = nil; m->clip = d;
		for (size_t i = 0; i < m->ntex; i++) m->tex[i].seen = 0;
		float rgb[3]; ws_server_desktop_color(s, rgb);
		float color[4] = { rgb[0], rgb[1], rgb[2], 1 };
		target_pass(m);
		[m->enc setRenderPipelineState:m->fill];
		[m->enc setFragmentBytes:color length:sizeof color atIndex:0];
		quad(m, (float)d.x, (float)d.y, (float)d.w, (float)d.h, 0, 0);
		double w0 = now_ms();
		ws_server_walk(s, draw_window, &f);
		m->times.walk_ms = now_ms() - w0;
		pass_end(m);
		id<MTLBlitCommandEncoder> b = [m->cb blitCommandEncoder];
		[b copyFromTexture:m->target sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake((NSUInteger)d.x, (NSUInteger)d.y, 0) sourceSize:MTLSizeMake((NSUInteger)d.w, (NSUInteger)d.h, 1)
		    toBuffer:m->out destinationOffset:0 destinationBytesPerRow:(NSUInteger)d.w * 4 destinationBytesPerImage:(NSUInteger)d.w * d.h * 4];
		[b endEncoding];
		double t1 = now_ms();
		[m->cb commit];
		[m->cb waitUntilCompleted];
		double t2 = now_ms();
		for (size_t i = m->ntex; i-- > 0;) if (!m->tex[i].seen) { drop(&m->tex[i]); m->tex[i] = m->tex[--m->ntex]; }
		if (m->cb.status != MTLCommandBufferStatusCompleted) {
			fprintf(stderr, "WindowServer: Metal command buffer: %s\n", m->cb.error.localizedDescription.UTF8String);
			m->cb = nil; m->stale = 1; ws_server_force_full(s);
			return -1;
		}
		const uint8_t *from = m->out.contents;
		for (int y = 0; y < d.h; y++) memcpy(screen->px + (size_t)(d.y + y) * screen->stride + (size_t)d.x * 4, from + (size_t)y * d.w * 4, (size_t)d.w * 4);
		double t3 = now_ms();
		m->times.encode_ms = t1 - t0; m->times.wait_ms = t2 - t1; m->times.copy_ms = t3 - t2; m->times.gpu_ms = (m->cb.GPUEndTime - m->cb.GPUStartTime) * 1e3; m->times.w = d.w; m->times.h = d.h;
		m->cb = nil; m->stale = 0;
		ws_server_frame_end(s, screen, d);
		return 0;
	}
}

#include <errno.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
/* wscarender: the CoreAnimation scene of the commits that carender-stub keeps (ca.bin + ca-ool-<n>-<k>.bin), composed and shown in a window of WindowServer.
 * It is the C port of darwinator/tools/ca/{caparse,ca_scene}.py: decode the command stream of the render server protocol (messages 0x9c42..0x9c45), follow the layers,
 * give every Image its pixels from the out-of-line data, paint the tree.  A client of WindowServer for now; the decoder and the painter (everything above main) are meant to move into the
 * render server of WindowServer (CARenderServer) when it takes the commits itself.
 *
 *   usage: wscarender CADIR [x y [level [w h]]]        (CADIR holds ca.bin and the ca-ool files; reloads when ca.bin grows)
 *
 * Painted: background colour and opacity, Image contents (BGRA8 or RGBA half float, first plane), children on top.  Not yet: transforms, masks, filters, object types 2/3/25/160. */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <sys/stat.h>
#include "ca_scene.h"

/* ---- reader ---- */
typedef struct { const uint8_t *b; size_t n, p; int err; } rd;
static uint8_t u8(rd *r) { if (r->p + 1 > r->n) { r->err = 1; return 0; } return r->b[r->p++]; }
static uint16_t u16(rd *r) { uint16_t v = 0; if (r->p + 2 > r->n) { r->err = 1; return 0; } memcpy(&v, r->b + r->p, 2); r->p += 2; return v; }
static uint32_t u32(rd *r) { uint32_t v = 0; if (r->p + 4 > r->n) { r->err = 1; return 0; } memcpy(&v, r->b + r->p, 4); r->p += 4; return v; }
static uint64_t u64(rd *r) { uint64_t v = 0; if (r->p + 8 > r->n) { r->err = 1; return 0; } memcpy(&v, r->b + r->p, 8); r->p += 8; return v; }
static const uint8_t *raw(rd *r, size_t k) { const uint8_t *p = r->b + r->p; if (k > r->n || r->p + k > r->n) { r->err = 1; return NULL; } r->p += k; return p; }

/* ---- the scene ---- */
#define MAXS 64
typedef struct shape shape_t;
struct shape { int nt, np; uint8_t *types; double *pts; float fill[5]; float stroke[5]; double lw; int rule, cap, join; int has_path; };	/* a CAShapeLayer (CA::Render::ShapeLayer 0x33 with a CA::Render::Path 0x26): the path elements (0 move 1 line 2 quad 3 cubic 4 close) and their points, the fill and stroke colours (5 floats like a layer's), the fill rule */
typedef struct { int n; float *v, *loc; double s[2], e[2]; int atom; } grad_t;	/* a CAGradientLayer: n stops (r g b a + 1 float each, premultiplied), locations, start and end points in unit coordinates, the atom of the type */
typedef struct { int w, h, bpp, stride; uint8_t *px; } img_t;       /* stride: bytes of a row (the Image's row bytes: padded, 192 for 42 pixels) */
typedef struct {
	uint64_t id;
	int used;
	double px_, py_, w, h;
	float col[5];
	int any_col;
	uint64_t subs[MAXS]; int nsubs;
	uint64_t img;		/* id of the Image object, 0: none */
	uint64_t bid;			/* a CABackdropLayer: the id of its render BackdropLayer (the luma reports name it) */
	int sdf_kind, sdf_merge; float sdf_smooth, sdf_gauss, sdf_off;	/* an SDFLayer ('S'): its effect kind, mergeElements, smoothness, gaussianRadius, effectOffset */
	uint8_t el_mode, el_op;		/* an SDFElementLayer ('E'): its mode and operation */
	int tracks_luma;		/* its tracksLuma: bit 2 of the BackdropLayer's Object flags (update_backdrop_luma takes only render backdrops whose word at +0xc & 0x4ff is 0x403: type 3 with that bit, moved to 0x400) */
	char cls;			/* the class of the layer by its class object: 0 plain, 'E' CASDFElementLayer (0x2f), 'S' CASDFLayer (0x30), 'B' CABackdropLayer (3) */
	double dd[6]; uint32_t unk[5];	/* the doubles of the record (position, ?, ?, size) and the words between the colour and them */
	double crect[4]; int has_crect;	/* contentsRect (x0, y0, x1, y1 in unit coordinates of the contents): the Vector at index 5 of the extension block's objects */
	double ccenter[4]; int has_ccenter;	/* contentsCenter: the Vector at index 6 of the extension block's objects (Layer::set_contents_center writes ext + 0x30) */
	int32_t shape[4]; int has_shape;	/* the valid part of the Image: (x0, y0, ...) of the shape record */
	float shoff[2], shrad; int has_sh;	/* shadowOffset, shadowRadius */
	float bw, bcol[5];	/* borderWidth and borderColor of the layer (premultiplied, 5 floats like colour) */
	shape_t *pshape;	/* the shape of a CAShapeLayer */
	grad_t *grad;	/* the gradient of a CAGradientLayer */
	float tint[4]; int has_tint;	/* the colour of an Image (see texture_tail) */
	float mult[4]; int has_mult;	/* contentsMultiplyColor (premultiplied), has_mult 0: white, the default */
	int swz;	/* contentsSwizzle "AAAA": the contents are read as (a, a, a, a) */
	float rectA[4], rectB[4]; int has_rects;	/* the two 16 byte records of the extension block (contentsRect / contentsCenter?) */
	float cr;			/* cornerRadius (the record of a layer with an extension block) */
	float (*gp)[4]; unsigned char *gset;
	float gblur;	/* the inputRadius of the layer's gaussianBlur filter (atom 280, key 400), 0 none */	/* the layer's glassBackground filter (a CABackdropLayer of Liquid Glass): key 0x14d + i -> up to 4 numbers (malloc'd) */
	int vcm; float vcmM[20];
	float cmat[20]; int has_cmat;	/* the inputColorMatrix of the layer's colorMatrix filter (key 364), any filter that carries one (the portal of NSScrollPocket's blur mask: alpha' = 1.25 alpha - 0.25) */
	float vbr;	/* the inputRadius of the layer's variableBlur filter (atom 737, key 400), 0 not set */
	double anc[2]; int has_anc, geo_seen;	/* the anchor point of a layer with an extension block (ext + 0xc0: two doubles, the second 16-byte record; CA::Render::Layer::compute_frame_offset and set_anchor_point, disassembled) */
	uint32_t hostctx;	/* a CALayerHost ('H'): the render context whose root layer it shows (the status items that ControlCenter hosts, the wallpaper) */
	int under_glass;	/* a vibrantColorMatrix layer drawn before the glass of its shape: the glass applies it to its backdrop, the painter leaves it out */	/* the layer's vibrantColorMatrix filter (inputColorMatrix, 4 x 5 row-major): what AppKit's glass without the SDF renderer uses (NSGlassEffectView on pearOS) */
	uint32_t ctx;		/* the render context whose commit made the layer: it goes with it (ca_scene_context_release) */
	int plusd;	/* the layer's compositingFilter is plusD (atom 562, plus-darker) */
	int vblur;	/* the layer has a variableBlur filter (atom 737): a CABackdropLayer whose sublayers (NSBlurryAlleywayView's blurMask gradient and its destOut cut-out) only describe where the blur applies, they are not drawn */
	int destout;	/* the layer's compositingFilter is destOut (atom 188 of QuartzCore's alphabetical atom table, read from the Mac with CAInternAtom): it only removes what is below it in its group (AppKit's NSBlurryAlleywayView cuts the sidebar's hole out of its blur backdrop with an opaque black layer); the painter has no group buffers, so the layer is not drawn (drawn as source-over it was a black block under the floating sidebar and darkened the window rim and the glass) */
	int plusl;	/* the layer's compositingFilter is plusL (atom 564, plus-lighter: AppKit's bezels of the toolbar and the buttons): its pixels ADD to what is below */
	int rec;	/* a record of the layer was stored: later records are merged by their group mask (apply_pod) */
	uint64_t portal_src; uint32_t portal_fl; uint64_t portal_flush; int portal_hidden, portal_defer, subgp;	/* a CAPortalLayer (cls 'P'): the render id of its source layer; portal_hidden: this layer is the source of a portal (hidesSourceLayer) */
} layer_t;
typedef struct { uint64_t id; img_t im; uint32_t ctx; } imgent_t;	/* ctx: the render context whose commit sent the image (it goes with it) */
/* Nothing in the scene has a fixed size: a client keeps one render context for every window AppKit makes (the Cocoa Finder: one for each menu, sub-menu and pop-up it opens; docs/development/MENUS.md, 6); the roots,
 * the layers and the images grow with the contexts and go with them (ca_scene_context_release).  Layers and images are kept in chunks that never move, so a pointer to a layer stays valid while the table grows. */
#define LCH 256
#define LAY(s, i) ((s)->lch[(i) >> 8][(i) & 255])
#define IMG(s, i) ((s)->ich[(i) >> 8][(i) & 255])
struct root { uint32_t ctx; uint64_t id; uint8_t used, dirty, cham; int cham_col; };	/* the root layer of a render context (op 7 of its first commit); a free slot (used == 0) is taken by the next context: the windows of the window server are indexed by the slot */
struct scene { layer_t **lch; int nlch; int nlayers; imgent_t **ich; int nich; int nimages; int nskipped; int gc_at; double new_bytes; uint32_t ctx; int nroots, nlive, caproots; struct root *roots; };	/* nroots: the length of the root table (free slots included), nlive: the roots in use */
static struct scene *S, **scenes; static int nscenes, capscenes;		/* S: the scene that is being fed or painted */
static uint32_t cur_ctx;			/* the context whose commit is being decoded: the layers and images it makes are its own */
static int dbg_rec, dbg_ghost, dbg_take;	/* CA_HOST_DEBUG: the layer records of the commit that is being decoded, the ones that went to a ghost, the layers taken over from another context */
#define skipped (S->nskipped)
#define nL (S->nlayers)
#define nIM (S->nimages)
static const char *cadir = ".";
static uint8_t *file_ool(void *ctx, int msg, int desc, size_t *sz)
{
	char nm[512]; snprintf(nm, sizeof nm, "%s/ca-ool-%02d-%d.bin", cadir, msg, desc);
	FILE *f = fopen(nm, "rb"); long n; uint8_t *p;
	(void)ctx;
	if (!f) return NULL;
	fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
	p = malloc(n > 0 ? n : 1);
	if (!p || fread(p, 1, n, f) != (size_t)n) { free(p); fclose(f); return NULL; }
	fclose(f); *sz = (size_t)n; return p;
}
static ca_ool_fn ool_loader = file_ool;
/* image queues: which image (the ImageQueue object's id) of which scene a queue's memory (message, descriptor) feeds */
/* the image queues (the backing stores of AppKit's text and symbols travel as queues): one per layer that has one, for as long as its context lives.  A fixed table of 32 was full after five
 * openings of a menu (an AppKit program keeps the contexts of its menus until the CAContext is released) and the later rows were drawn without their text: it grows now. */
static struct qent { int used, msg, desc; uint64_t imgid; struct scene *scene; uint32_t ctx; } *Q;
static int MAXQ;
static ca_watch_fn queue_watcher;
void ca_set_queue_watcher(ca_watch_fn fn) { queue_watcher = fn; }
static void *ool_ctx;
void ca_set_dir(const char *d) { cadir = d; }
/* CA_RAW=dir: the commits as they arrive (ca.bin: u32 length + message, repeated) and their out-of-line data (ca-ool-<msg>-<desc>.bin) are written to dir, in the form of carender-stub's CARENDER_TRACE capture: tools/caoffline
 * paints them again without a window server (the Cocoa Finder's scroll views were worked out that way).  Read at every commit: with the window server's environment file it is switched on and off at run time. */
static int raw_msg, raw_n;	/* the number of the current message among the dumped ones that carry out-of-line data: caoffline numbers them from 0 */
/* one piece of out-of-line data that was looked at and not taken (surface_of_next_port) */
static struct { int msg, desc; uint8_t *p; size_t sz; } ool_back;
static uint8_t *ool_load_dump(int msg, int desc, size_t *sz)
{
	if (ool_back.p && ool_back.msg == msg && ool_back.desc == desc) { uint8_t *b = ool_back.p; *sz = ool_back.sz; ool_back.p = NULL; return b; }
	uint8_t *p = ool_loader(ool_ctx, msg, desc, sz); const char *d = getenv("CA_RAW");
	if (p && d && *d) { char nm[600]; snprintf(nm, sizeof nm, "%s/ca-ool-%02d-%d.bin", d, raw_msg, desc); FILE *f = fopen(nm, "wb"); if (f) { fwrite(p, 1, *sz, f); fclose(f); } }
	return p;
}
/* the data of a port that is to be the memory of a picture or of a queue: the mark of a surface port (surface_of_next_port) is not memory and counts as a
 * port without data, as such a port did before carender-stub sent the mark.  (Taken as memory it cost the Finder's desktop its icons.) */
static uint8_t *ool_load_memory(int msg, int desc, size_t *sz)
{
	uint8_t *p = ool_load_dump(msg, desc, sz);
	if (p && *sz == 12 && !memcmp(p, "IOSURFID", 8)) { free(p); return NULL; }
	return p;
}
void ca_set_ool_loader(ca_ool_fn fn, void *ctx) { ool_loader = fn ? fn : file_ool; ool_ctx = ctx; }
int ca_nlayers(void) { int n = 0; for (int i = 0; i < nscenes; i++) n += scenes[i]->nlayers; return n; }
int ca_nimages(void) { int n = 0; for (int i = 0; i < nscenes; i++) n += scenes[i]->nimages; return n; }
int ca_nscenes(void) { return nscenes; }
void ca_scene_info(int i, int *nlayers, int *nimages) { *nlayers = i >= 0 && i < nscenes ? scenes[i]->nlayers : 0; *nimages = i >= 0 && i < nscenes ? scenes[i]->nimages : 0; }
uint32_t ca_scene_ctx(int i) { return i >= 0 && i < nscenes ? scenes[i]->ctx : 0; }

static void layer_clear(layer_t *l)		/* a layer that is deleted or taken again: what it owns goes, the slot is free (used == 0) */
{
	free(l->gp); free(l->gset);
	if (l->pshape) { free(l->pshape->types); free(l->pshape->pts); free(l->pshape); }
	if (l->grad) { free(l->grad->v); free(l->grad->loc); free(l->grad); }
	memset(l, 0, sizeof *l);
}
static layer_t *find(uint64_t id) { for (int i = 0; i < nL; i++) { layer_t *l = &LAY(S, i); if (l->used && l->id == id) return l; } return NULL; }
/* set by do_layer while it asks for the layer of a record that brings new contents (an image): see get() */
static int g_rec_contents;
/* does a layer of the context `ctx` still list the layer `id` among its sublayers (the layer is in the context's tree) */
static int ctx_lists(uint32_t ctx, uint64_t id)
{
	for (int i = 0; i < nL; i++) { layer_t *p = &LAY(S, i); if (!p->used || p->ctx != ctx) continue; for (int k = 0; k < p->nsubs && k < MAXS; k++) if (p->subs[k] == id) return 1; }
	return 0;
}
static layer_t *get(uint64_t id)
{
	layer_t *l = find(id);
	if (l) {
		/* a layer that a context commits again belongs to that context from now on.  AppKit moves a layer into a new CAContext (the status items of ControlCenter: the CALayerHost goes from the
		 * context of the item window to the context that the window is bound to next) and releases the old context afterwards, or before: the old context's CASDeleteClient (ca_scene_context_release)
		 * must not delete a layer that the new context has committed since (its host context, position and size went, the text of an item was drawn at the origin of the screen: windows
		 * of the Finder stayed blank, text fields sat at x 0), as the Mac's render server keeps the objects of every context apart.  Whether the release came before the commit or after it
		 * depended on the timing of the client, so one start in two was wrong. */
		if (cur_ctx && l->ctx && cur_ctx < l->ctx && !(g_rec_contents && !ctx_lists(l->ctx, id))) {
			/* an OLDER context (contexts are numbered in the order the client made them) that touches a layer of a newer one: the late commit of a menu that was closed (it hides and unhooks its layers) when
			 * the next menu already has layers with the same ids.  It must not take them back: its operation goes to a layer that nobody sees. */
			static layer_t ghost; static int nghost; if (getenv("CA_HOST_DEBUG") && nghost++ < 500) fprintf(stderr, "ca_scene: layer %llx of context %u touched by the older context %u: ghost (contents %d, listed by its context %d)\n", (unsigned long long)id, (unsigned)l->ctx, (unsigned)cur_ctx, g_rec_contents, g_rec_contents ? ctx_lists(l->ctx, id) : -1);
			layer_clear(&ghost); ghost.used = 1; ghost.id = id; ghost.ctx = cur_ctx; dbg_ghost++;
			return &ghost;
		}
		/* A record that brings contents (a new image) from an OLDER context, for a layer that the newer context does not list among its sublayers any more, is not the late commit of a closed menu: it is a client that
		 * moved a layer into its context, and the layer of the newer context is the one that has to go.  AppKit's automatic focus ring is such a layer: one layer for the process, put into the window that has the first responder.  The ring of the Connect to Server panel
		 * (context 227, 452 x 32 image) was ghosted because the Finder window that had the ring before it (context 240, made later: a 110 x 35 ring of a rename editor) held the layer, so the panel
		 * drew the old ring at the old place (a stray 110 x 35 rectangle over the Favorite Servers list) and never its own (e2e s30 after s25). */
		if (cur_ctx && l->ctx && cur_ctx < l->ctx && g_rec_contents && getenv("CA_HOST_DEBUG")) fprintf(stderr, "ca_scene: layer %llx of context %u taken over by the older context %u (record with contents, not listed any more)\n", (unsigned long long)id, (unsigned)l->ctx, (unsigned)cur_ctx);
		if (cur_ctx && l->ctx && l->ctx != cur_ctx && l->cls != 'H' && !l->hostctx) {
			/* ... but a layer of ANOTHER context that is not a host is the id of a layer that the client freed and the heap gave again (AppKit makes a new window and a new context for every opening of a menu:
			 * the layers of the 5th opening of File had the ids of the 1st: its rows kept the images, order and positions of the old layers, the colour dots came in the wrong order, the later rows were
			 * garbage or empty).  The Mac's render server keeps the objects of every context apart, so the layer starts again with its defaults and the commit tells what it has. */
			uint64_t keep = l->id; dbg_take++; layer_clear(l); l->used = 1; l->id = keep;
		}
		if (cur_ctx) l->ctx = cur_ctx;
		return l;
	}
	for (int i = 0; i < nL && !l; i++) if (!LAY(S, i).used) l = &LAY(S, i);		/* a free slot (a deleted layer, or one of a context that is gone) */
	if (!l) {
		if (nL >= S->nlch * LCH) {		/* the table grows by one chunk; the chunks never move */
			layer_t **t = realloc(S->lch, ((size_t)S->nlch + 1) * sizeof *t); layer_t *c;
			if (!t) return NULL;
			S->lch = t;
			if (!(c = calloc(LCH, sizeof *c))) return NULL;
			S->lch[S->nlch++] = c;
		}
		{ int ix = nL++; l = &LAY(S, ix); }
	}
	layer_clear(l); l->used = 1; l->id = id; l->ctx = cur_ctx;
	return l;
}


/* CA_DUMP_IMG=dir: every image that arrives (A8 or BGRA) is written as <dir>/img-<id>-<n>.pgm (A8) or .ppm (BGRA), RGBAh raw as .rgbah: to see what the render server really got */
static void dump_img(uint64_t id, const img_t *im)
{
	const char *dir = getenv("CA_DUMP_IMG"); static int n; char p[200];
	if (!dir || !im->px || im->w <= 0 || im->h <= 0) return;
	if (im->bpp == 8) {	/* RGBAh (four halves a pixel): the rows as they arrived, after a line "w h stride", to be decoded off line */
		snprintf(p, sizeof p, "%s/img-%llx-%d.rgbah", dir, (unsigned long long)id, n++);
		FILE *f = fopen(p, "wb"); if (!f) return;
		fprintf(f, "%d %d %d\n", im->w, im->h, im->stride); fwrite(im->px, 1, (size_t)im->stride * (im->h - 1) + (size_t)im->w * 8, f); fclose(f);
		return;
	}
	if (im->bpp == 2) {	/* grey + alpha (GA8): the grey channel as .grey.pgm, the alpha channel as .alpha.pgm */
		for (int ch = 0; ch < 2; ch++) {
			snprintf(p, sizeof p, "%s/img-%llx-%d.%s.pgm", dir, (unsigned long long)id, n, ch ? "alpha" : "grey");
			FILE *f = fopen(p, "wb"); if (!f) continue;
			fprintf(f, "P5\n%d %d\n255\n", im->w, im->h);
			for (int y = 0; y < im->h; y++) for (int x = 0; x < im->w; x++) fputc(im->px[(size_t)y * im->stride + (size_t)x * 2 + ch], f);
			fclose(f);
		}
		n++; return;
	}
	snprintf(p, sizeof p, "%s/img-%llx-%d.%s", dir, (unsigned long long)id, n++, im->bpp == 1 ? "pgm" : "ppm");
	FILE *f = fopen(p, "wb"); if (!f) return;
	fprintf(f, "%s\n%d %d\n255\n", im->bpp == 1 ? "P5" : "P6", im->w, im->h);
	for (int y = 0; y < im->h; y++) for (int x = 0; x < im->w; x++) { const uint8_t *q = im->px + (size_t)y * im->stride + (size_t)x * im->bpp; if (im->bpp == 1) fputc(q[0], f); else { fputc(q[2], f); fputc(q[1], f); fputc(q[0], f); } }
	fclose(f);
	if (im->bpp == 4) {	/* and the alpha channel of a BGRA image as a pgm */
		snprintf(p, sizeof p, "%s/img-%llx-%d.alpha.pgm", dir, (unsigned long long)id, n - 1);
		if ((f = fopen(p, "wb")) != NULL) { fprintf(f, "P5\n%d %d\n255\n", im->w, im->h); for (int y = 0; y < im->h; y++) for (int x = 0; x < im->w; x++) fputc(im->px[(size_t)y * im->stride + (size_t)x * 4 + 3], f); fclose(f); }
	}
}
/* the Image record's format byte says in what order a 4 byte pixel is (measured with test/mac/layerorder.m: a CGImage with the alpha last, as AppKit's window buttons: 11; premultiplied first in the
 * default order: 0; 32 bit little endian, BGRA: 1; 2: the first byte is skipped, XRGB, as QuickLookUIService's picture of a PNG without alpha arrives: read as BGRA it showed blue over the
 * background with red and green exchanged).  The compositors work on BGRA, so the others are turned here, once, as they arrive. */
static void to_bgra(img_t *im, int order)
{
	if (im->bpp != 4 || order == 0) return;
	for (int y = 0; y < im->h; y++) {
		uint8_t *q = im->px + (size_t)y * im->stride;
		for (int x = 0; x < im->w; x++, q += 4) {
			uint8_t a = q[0], b = q[1], c = q[2], d = q[3];
			if (order == 1) { q[0] = c; q[2] = a; }				/* RGBA -> BGRA */
			else { q[0] = d; q[1] = c; q[2] = b; q[3] = order == 3 ? 255 : a; }		/* ARGB, XRGB -> BGRA */
		}
	}
}
/* remember the image queue of a layer (a slot of its own image id when it has one, else a free one; the table grows when it is full) */
static void queue_register(uint64_t imgid, int msg, int desc)
{
	int slot = -1;
	for (int q = 0; q < MAXQ; q++) if (Q[q].used && Q[q].imgid == imgid) slot = q;
	for (int q = 0; q < MAXQ && slot < 0; q++) if (!Q[q].used) slot = q;
	if (slot < 0) {
		int nc = MAXQ ? MAXQ * 2 : 64; struct qent *t = realloc(Q, (size_t)nc * sizeof *t);
		if (t) { memset(t + MAXQ, 0, (size_t)(nc - MAXQ) * sizeof *t); slot = MAXQ; Q = t; MAXQ = nc; }
	}
	if (slot >= 0) { Q[slot].used = 1; Q[slot].msg = msg; Q[slot].desc = desc; Q[slot].imgid = imgid; Q[slot].scene = S; Q[slot].ctx = cur_ctx; }
}
static void setimg(uint64_t id, img_t *im)
{
	dump_img(id, im);
	S->new_bytes += (double)im->stride * im->h;
	for (int i = 0; i < nIM; i++) if (IMG(S, i).id == id) { free(IMG(S, i).im.px); IMG(S, i).im = *im; IMG(S, i).ctx = cur_ctx; return; }
	if (nIM >= S->nich * LCH) {		/* the table grows by one chunk; the chunks never move */
		imgent_t **t = realloc(S->ich, ((size_t)S->nich + 1) * sizeof *t); imgent_t *c;
		if (!t) { free(im->px); return; }
		S->ich = t;
		if (!(c = calloc(LCH, sizeof *c))) { free(im->px); return; }
		S->ich[S->nich++] = c;
	}
	{ imgent_t *e = &IMG(S, nIM); e->id = id; e->im = *im; e->ctx = cur_ctx; nIM++; }
}
static img_t *getimg(uint64_t id) { for (int i = 0; i < nIM; i++) if (IMG(S, i).id == id) return &IMG(S, i).im; return NULL; }

/* An image that no layer of the scene shows any more is freed: the Mac's render server keeps an image only as long as an object holds it.  A client that gives a layer a new backing store with a
 * new id for every update (the Dock, the desktop and the status items of a Finder session: a picture of 1280 x 800 is 4 MB, 2.7 MB a second of them in the window server's memory while the
 * screen only changed a little) filled the table for ever (the images of a context went with CASDeleteClient, which AppKit's windows never send), and getimg walks the table for every layer it paints:
 * the window server slowed down with every minute, carender-stub waited for it and its queue (64 messages) overflowed.  Runs when 32 MB of images came since the last time or the table doubled. */
static int cmp_u64(const void *a, const void *b) { uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b; return x < y ? -1 : x > y; }
static void images_gc(void)
{
	if (!S || nIM < 16 || (S->new_bytes < 32.0 * 1024 * 1024 && nIM < S->gc_at)) return;
	uint64_t *ids = malloc(((size_t)nL + 1) * sizeof *ids); int n = 0;
	if (!ids) return;
	for (int i = 0; i < nL; i++) if (LAY(S, i).used && LAY(S, i).img) ids[n++] = LAY(S, i).img;
	qsort(ids, (size_t)n, sizeof *ids, cmp_u64);
	for (int i = 0; i < nIM;) {
		imgent_t *e = &IMG(S, i);
		if (n && bsearch(&e->id, ids, (size_t)n, sizeof *ids, cmp_u64)) { i++; continue; }
		free(e->im.px); *e = IMG(S, nIM - 1); nIM--;
	}
	free(ids);
	while (S->nich > (nIM + LCH - 1) / LCH) free(S->ich[--S->nich]);
	S->new_bytes = 0; S->gc_at = 2 * nIM + 64;
}

/* ---- decoder ---- */
typedef struct { int kind; uint64_t id; int attached; const uint8_t *inl; size_t inl_n; shape_t *pshape; grad_t *grad; int w, h, bpp, stride; uint64_t imgid; char cls; double vec[4]; int nvec; float tint[4]; int has_tint; int32_t shape[4]; int has_shape; int order; int qcap; uint64_t bid; uint32_t bflags; int32_t bint[4]; int sdf_kind, sdf_merge; float sdf_smooth, sdf_gauss, sdf_off; uint8_t el_mode, el_op; uint32_t hostctx; uint64_t psrc; uint32_t pfl; int has_sub; int32_t sub[4]; int shm; int ios; } contents_t;	/* kind: 0 none, 1 image, 2 reference */
static int cur_ool_msg;			/* the file number of the message being read, or -1 */
static int ool_desc[256], n_ool;		/* descriptor indexes of its out-of-line data */
static int ool_taken;
#define MAXPORTD 8192		/* darwinator's bound of the port descriptors of one message: a commit has one memory entry for each image of its layer tree (Font Book's grid: hundreds) */
static int port_desc[MAXPORTD], n_port, port_taken;	/* the descriptors that are ports (the memory entries of shared pixels), in order */

static void skip_obj(rd *r, int depth, contents_t *ct);
/* The Subtextures that were defined (id of the Subtexture -> the id of its texture and the piece): a later layer refers to the Subtexture by its id alone.  Small, kept for the life of the server. */
#define NSUBT 512
static struct { uint64_t id, tex; int32_t sub[4]; } subt[NSUBT]; static int nsubt;
static void sub_remember(uint64_t id, const contents_t *c)
{
	int k; for (k = 0; k < nsubt; k++) if (subt[k].id == id) break;
	if (k == nsubt) { if (nsubt < NSUBT) nsubt++; else k = (int)(id % NSUBT); }
	subt[k].id = id; subt[k].tex = c->imgid; memcpy(subt[k].sub, c->sub, 16);
}
static void sub_lookup(uint64_t id, contents_t *c)
{
	for (int k = 0; k < nsubt; k++) if (subt[k].id == id) { c->imgid = subt[k].tex; c->has_sub = 1; memcpy(c->sub, subt[k].sub, 16); return; }
}
/* the piece of an image as an image of its own (stored under a key made of the texture's id and the piece); the id of it, or the texture's when it cannot be cut */
static uint64_t sub_image(uint64_t tex, const int32_t *sb)
{
	img_t *im = getimg(tex); if (!im || !im->px || sb[2] <= 0 || sb[3] <= 0 || sb[0] < 0 || sb[1] < 0 || sb[0] + sb[2] > im->w || sb[1] + sb[3] > im->h) return tex;
	uint64_t key = tex ^ ((uint64_t)(uint32_t)sb[0] << 48) ^ ((uint64_t)(uint32_t)sb[1] << 32) ^ ((uint64_t)(uint32_t)sb[2] << 16) ^ (uint64_t)(uint32_t)sb[3] ^ 0x5355425400000000ULL;
	img_t *have = getimg(key); if (have && have->w == sb[2] && have->h == sb[3]) return key;
	img_t c; c.w = sb[2]; c.h = sb[3]; c.bpp = im->bpp; c.stride = c.w * c.bpp; c.px = malloc((size_t)c.stride * c.h);
	if (!c.px) return tex;
	for (int y = 0; y < c.h; y++) memcpy(c.px + (size_t)y * c.stride, im->px + (size_t)(sb[1] + y) * im->stride + (size_t)sb[0] * im->bpp, (size_t)c.stride);
	setimg(key, &c);
	return key;
}

/* The colour of an Image (flag 0x1000) is a property of the Image object: a record that refers to an Image sent earlier (0xff id generation) has the same colour.  Kept for the life of the server, like the Subtextures. */
#define NITINT 1024
static struct { uint64_t id; float tint[4]; int has; } itint[NITINT]; static int nitint, itint_next;
static void tint_remember(uint64_t id, const contents_t *c)
{
	int k; for (k = 0; k < nitint; k++) if (itint[k].id == id) break;
	if (k == nitint) { if (!c->has_tint) return; if (nitint < NITINT) nitint++; else k = itint_next++ % NITINT; }
	itint[k].id = id; itint[k].has = c->has_tint; memcpy(itint[k].tint, c->tint, 16);
}
static void tint_lookup(uint64_t id, contents_t *c)
{
	for (int k = 0; k < nitint; k++) if (itint[k].id == id) { c->has_tint = itint[k].has; memcpy(c->tint, itint[k].tint, 16); return; }
}

static uint64_t g_flayer;		/* the layer whose record is being read: its filters (CA::Render::Filter, 0x12) attach to it */
static layer_t *get(uint64_t id);
/* an atom of the stream (CA::Render::Decoder::decode_atom): a byte < 0xfe is the atom, 0xfe a u16 atom, 0xff a string (-1 here); the numbers are CAInternAtom's (vibrantColorMatrix 741, inputColorMatrix 364, measured on macOS 26.7.2) */
static int read_atom(rd *r) { uint8_t b = u8(r); if (b < 0xfe) return b; if (b == 0xfe) return u16(r); { uint64_t n = u64(r); raw(r, n); } return -1; }
static void skip_arr(rd *r, int depth, uint64_t *ids, int *nids)
{
	if (!u8(r)) return;
	uint32_t fl = u32(r), n = u32(r);
	if (fl & 1) { for (uint32_t i = 0; i < n && !r->err; i++) { uint64_t v = u64(r); if (ids && *nids < MAXS) ids[(*nids)++] = v; } }
	else for (uint32_t i = 0; i < n && !r->err; i++) skip_obj(r, depth + 1, NULL);
}
static void skip_atom(rd *r) { uint8_t b = u8(r); if (b < 0xfe) return; if (b == 0xfe) { u16(r); return; } uint64_t n = u64(r); raw(r, n); }
static void skip_obj(rd *r, int depth, contents_t *ct);
static void skip_colorspace(rd *r);
static void skip_cf(rd *r, int depth)
{
	uint8_t t = u8(r);
	if (depth > 20) { r->err = 1; return; }
	switch (t) {
	case 0: break;		/* a null CF object */
	case 1: break;
	case 2: if (u8(r)) { uint64_t n = u64(r); raw(r, n); } break;
	case 3: u8(r); u64(r); break;
	case 4: u8(r); break;
	case 5: { uint64_t n = u64(r); if (n != 0xffffffffULL && n != ~0ULL) raw(r, n); else ool_taken++; break; }	/* a length of all ones: the data is the next out-of-line descriptor (see payload_cf) */
	case 6: { uint64_t n = u64(r); for (uint64_t i = 0; i < n && !r->err; i++) skip_cf(r, depth + 1); break; }
	case 7: { uint64_t n = u64(r); for (uint64_t i = 0; i < n && !r->err; i++) { skip_cf(r, depth + 1); skip_cf(r, depth + 1); } break; }
	case 8: skip_colorspace(r); break;
	case 9: u8(r); skip_obj(r, depth + 1, NULL); break;		/* CGImage: i8 (0x17 or 0x39), the render object */
	case 10: raw(r, 0x14); break;		/* CGColor: five floats */
	case 11: case 13: skip_obj(r, depth + 1, NULL); break;		/* IOSurface (a Surface), CGPath (a Path) */
	case 12: { u8(r); uint64_t n = u64(r); if (n != 0xffffffffULL && n != ~0ULL) raw(r, n); break; }		/* NSValue: i8 the kind of struct, its bytes */
	default: if (getenv("CA_DEBUG")) fprintf(stderr, "ca_scene: unknown object type %#x at %zu\n", t, r->p - 1); r->err = 1;
	}
}
static void do_layer(rd *r, int depth, uint64_t id);
static ca_payload_fn payload_handler;
void ca_set_payload_handler(ca_payload_fn fn) { payload_handler = fn; }
/* command 8 (the payload of the context): a CF dictionary; the data under SLSTxn goes to the payload handler.  Strings are type 2: an encoding byte, a u64 length
 * (with the NUL), the bytes; data is type 5: a u64 length and the bytes (the bytes of a commit captured on pearOS, research/menubar-wire/README.md).  Large data
 * does not come in the stream: the length is all ones and the bytes are the next out-of-line descriptor of the message (CA::Render::Decoder::decode_data,
 * QuartzCore 26.7.2).  A transaction with a window's corner mask or many operations is that large: read as empty it was thrown away with every operation in it,
 * and the window that it ordered in never came to the screen (Quick Look's panel). */
static void payload_cf(rd *r, uint32_t key, uint32_t ctx)
{
	if (r->p >= r->n || r->b[r->p] != 7) { skip_cf(r, 0); return; }
	r->p++;
	uint64_t cnt = u64(r);
	for (uint64_t i = 0; i < cnt && !r->err; i++) {
		int is_txn = 0;
		if (r->p < r->n && r->b[r->p] == 2) {
			r->p++;
			if (u8(r)) { uint64_t n = u64(r); const uint8_t *k = raw(r, n); is_txn = k && n >= 6 && memcmp(k, "SLSTxn", 6) == 0 && (n == 6 || k[6] == 0); }
		} else skip_cf(r, 1);
		if (is_txn && r->p < r->n && r->b[r->p] == 5) {
			r->p++;
			uint64_t n = u64(r);
			if (n != 0xffffffffULL && n != ~0ULL) { const uint8_t *d = raw(r, n); if (d && payload_handler) payload_handler(key, ctx, d, n); }
			else {
				size_t sz = 0; uint8_t *d = cur_ool_msg >= 0 && ool_taken < n_ool ? ool_load_dump(cur_ool_msg, ool_desc[ool_taken++], &sz) : NULL;
				if (d && payload_handler) payload_handler(key, ctx, d, sz);
				else if (!d) fprintf(stderr, "ca_scene: context %u: the out-of-line data of a transaction is missing: its operations are lost\n", (unsigned)ctx);
				free(d);
			}
		} else skip_cf(r, 1);
	}
}
/* CA::Render::Decoder::decode_colorspace (decompiled): i8 kind 0..4; 1: i8 the name of a system colour space; 2, 4: a CF object (ICC data / a property list); 0, 3: nothing more */
static void skip_colorspace(rd *r)
{
	switch (u8(r)) {
	case 0: case 3: break;
	case 1: u8(r); break;
	case 2: case 4: skip_cf(r, 0); break;
	default: r->err = 1;
	}
}
/* CA::Render::Texture::decode (the end of an Image): colorspace, i32, 4 x i16, shape, i32, i32, and 0x14 bytes when the Image flags say so (decompilation of QuartzCore) */
static int32_t tt_shape[4]; static int tt_has_shape;	/* the bounds of the valid part of an Image (the shape of texture_tail, n == -2) */
static float tt_tint[4]; static int tt_has_tint;	/* the 5 floats at the end of an Image with flag 0x1000: (r, g, b, a, 0), the colour of an alpha-only image (white in the dark appearance, black in the light one) */
static uint32_t tt_a, tt_b; static uint16_t tt_h[4];	/* what texture_tail read: the four 16-bit words and the last two 32-bit words (the size of a Surface) */
static void texture_tail(rd *r, uint32_t image_flags)
{
	skip_colorspace(r);
	if (r->err) return;
	u32(r); for (int i = 0; i < 4; i++) tt_h[i] = u16(r);
	{	/* the shape: -2 bounds (4 x i32), 0 none, -1 all, else a list of n words (3 are the header) */
		int32_t n = (int32_t)u32(r);
		tt_has_shape = 0;
		if (n == -2) { for (int i = 0; i < 4; i++) tt_shape[i] = (int32_t)u32(r); tt_has_shape = 1; }
		else if (n != 0 && n != -1) { if (n < 3 || n > 0x20000) { r->err = 1; return; } raw(r, (size_t)(n - 3) * 4); }
	}
	tt_a = u32(r); tt_b = u32(r);
	tt_has_tint = 0;
	if (image_flags & 0x1000) { const uint8_t *tp = raw(r, 0x14); if (tp) { memcpy(tt_tint, tp, 16); tt_has_tint = 1; } }
}

/* ICC matrix/TRC profile (the colourspace of a layer's stream, e.g. the 496-byte "CG Cal RGB" of a commit) to sRGB: the stream's colours are in that space, the display here is sRGB.  Only RGB matrix profiles with 'para' or 'curv' gamma curves (what CoreAnimation writes, measured). */
typedef struct { double m[9]; int ptype; double pp[7]; int ok; } icc_t;
static double be32(const uint8_t *p) { return (double)(uint32_t)(p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]); }
static double s15(const uint8_t *p) { return (double)(int32_t)(p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]) / 65536.0; }
static void icc_parse(const uint8_t *p, size_t n, icc_t *o)
{
	memset(o, 0, sizeof *o);
	if (n < 132 || memcmp(p + 16, "RGB ", 4) || memcmp(p + 20, "XYZ ", 4)) return;
	uint32_t nt = (uint32_t)be32(p + 128); int have = 0; const uint8_t *trc = NULL;
	for (uint32_t k = 0; k < nt && 132 + 12 * (size_t)k + 12 <= n; k++) {
		const uint8_t *t = p + 132 + 12 * k; size_t off = (size_t)be32(t + 4), ln = (size_t)be32(t + 8);
		if (off + ln > n) continue;
		int c = !memcmp(t, "rXYZ", 4) ? 0 : !memcmp(t, "gXYZ", 4) ? 1 : !memcmp(t, "bXYZ", 4) ? 2 : -1;
		if (c >= 0 && ln >= 20) { for (int q = 0; q < 3; q++) o->m[q * 3 + c] = s15(p + off + 8 + 4 * q); have |= 1 << c; }
		if (!memcmp(t, "rTRC", 4) && ln >= 12) trc = p + off;
	}
	if (have != 7 || !trc) return;
	if (!memcmp(trc, "para", 4)) { static const int np_[5] = { 1, 3, 4, 5, 7 }; int ft = trc[8] << 8 | trc[9]; if (ft > 4) return; o->ptype = ft; for (int q = 0; q < np_[ft]; q++) o->pp[q] = s15(trc + 12 + 4 * q); o->ok = 1; }
	else if (!memcmp(trc, "curv", 4) && be32(trc + 8) == 1) { o->ptype = 0; o->pp[0] = (trc[12] << 8 | trc[13]) / 256.0; o->ok = 1; }
}
static double icc_decode(const icc_t *o, double x)	/* encoded -> linear, the parametric curve types 0..4 of the ICC specification */
{
	double g = o->pp[0], a = o->pp[1], b = o->pp[2], c = o->pp[3], d = o->pp[4], e = o->pp[5], f = o->pp[6], ax = x < 0 ? -x : x, y;
	switch (o->ptype) {
	case 0: y = pow(ax, g); break;
	case 1: y = ax >= -b / a ? pow(a * ax + b, g) : 0; break;
	case 2: y = ax >= -b / a ? pow(a * ax + b, g) + c : c; break;
	case 3: y = ax >= d ? pow(a * ax + b, g) : c * ax; break;
	default: y = ax >= d ? pow(a * ax + b, g) + e : c * ax + f; break;
	}
	return x < 0 ? -y : y;
}
static void icc_to_srgb(const icc_t *o, double *rgb)
{
	static const double x2s[9] = { 3.1338561, -1.6168667, -0.4906146, -0.9787684, 1.9161415, 0.0334540, 0.0719453, -0.2289914, 1.4052427 };
	double l[3], xyz[3], out[3];
	for (int i = 0; i < 3; i++) l[i] = icc_decode(o, rgb[i]);
	for (int i = 0; i < 3; i++) xyz[i] = o->m[i * 3] * l[0] + o->m[i * 3 + 1] * l[1] + o->m[i * 3 + 2] * l[2];
	{ static const double d50[3] = { 0.9642, 1.0, 0.8249 }; for (int i = 0; i < 3; i++) { double w = o->m[i * 3] + o->m[i * 3 + 1] + o->m[i * 3 + 2]; if (w > 0.01) xyz[i] *= d50[i] / w; } }	/* the profile's white (R = G = B = 1) maps to the white of the destination (white point compensation) */
	for (int i = 0; i < 3; i++) { double v = x2s[i * 3] * xyz[0] + x2s[i * 3 + 1] * xyz[1] + x2s[i * 3 + 2] * xyz[2]; v = v < 0 ? 0 : v > 1 ? 1 : v; out[i] = v <= 0.0031308 ? 12.92 * v : 1.055 * pow(v, 1 / 2.4) - 0.055; }
	memcpy(rgb, out, sizeof out);
}
static void load_image(layer_t *l, uint64_t id, contents_t *cp);
static int in_anim;		/* inside an animation object: its images are loaded as they are read, no layer record comes for them */
static uint64_t anim_imgid;	/* the id of the Image object definition being read */
/* CA::Render::Decoder::decode_keypath: i16 n, n times i8 "is an index", then i32 or an atom */
static void skip_keypath(rd *r)
{
	uint32_t n = u16(r);
	for (uint32_t i = 0; i < n && !r->err; i++) { if (u8(r)) u32(r); else read_atom(r); }
}
/* CA::Render::InterpolatedFunction::InterpolatedFunction(Decoder*): vm_size_t n, i32 width, i32 flags, n * width floats, n floats (flags 2), 8 (n - 1) floats (flags 4) */
static void skip_interp(rd *r)
{
	uint64_t n = u64(r); uint32_t w = u32(r), fl = u32(r);
	if (!n || r->err) return;
	if (n > 0x100000 || w > 0x100) { r->err = 1; return; }
	raw(r, 4 * n * w); if (fl & 2) raw(r, 4 * n); if (fl & 4) raw(r, 32 * n - 32);
}
/* The animation objects (CA::Render::...Animation::...(Decoder*), QuartzCore 26.7.2, disassembled).  The server shows the model values of the layers, so an animation is only read to its end.
 * Animation: Object flags, the Timing, a Vector, the key (a CF string), five i32.  PropertyAnimation: the key path and the timing function (Function).  BasicAnimation: from, to, by and two i64;
 * SpringAnimation: a BasicAnimation and four i64; KeyframeAnimation: the values (Array), two Vectors, a Path, i8 calculation mode (< 5), three Vectors; GroupAnimation: an array of animations;
 * TransitionAnimation: two atoms, two i32, a Filter, an array; MatchMove and MatchPropertyAnimation: two vm_size_t, i32, a key path (MatchMove: and an object); ExternalAnimation: a property animation and an i64 */
static void skip_animation(rd *r, int depth, uint8_t t)
{
	uint64_t layer = g_flayer; g_flayer = 0; in_anim++;		/* its filters and images are not the layer's */
	u32(r); skip_obj(r, depth + 1, NULL); skip_obj(r, depth + 1, NULL); skip_cf(r, 0); for (int i = 0; i < 5; i++) u32(r);
	if (t == 0x05 || t == 0x35 || t == 0x1b || t == 0x11) { skip_keypath(r); skip_obj(r, depth + 1, NULL); }
	switch (t) {
	case 0x05: case 0x35: for (int i = 0; i < 3; i++) skip_obj(r, depth + 1, NULL); u64(r); u64(r); if (t == 0x35) for (int i = 0; i < 4; i++) u64(r); break;
	case 0x11: u64(r); break;
	case 0x1b: for (int i = 0; i < 4; i++) skip_obj(r, depth + 1, NULL); if (u8(r) >= 5) r->err = 1; for (int i = 0; i < 3 && !r->err; i++) skip_obj(r, depth + 1, NULL); break;
	case 0x15: skip_arr(r, depth, NULL, NULL); break;
	case 0x3d: read_atom(r); read_atom(r); u32(r); u32(r); skip_obj(r, depth + 1, NULL); skip_arr(r, depth, NULL, NULL); break;
	case 0x20: case 0x21: u64(r); u64(r); u32(r); skip_keypath(r); if (t == 0x20) skip_obj(r, depth + 1, NULL); break;
	}
	in_anim--; g_flayer = layer;
}
static void skip_obj_(rd *r, int depth, contents_t *ct);
static void skip_obj(rd *r, int depth, contents_t *ct)
{
	size_t p0 = r->p; int e0 = r->err;
	skip_obj_(r, depth, ct);
	if (!e0 && r->err && getenv("CA_DEBUG")) fprintf(stderr, "ca_scene: object at %zu (type %#x) failed at %zu (depth %d)\n", p0, p0 < r->n ? r->b[p0] : 0, r->p, depth);
}
static void skip_obj_(rd *r, int depth, contents_t *ct)
{
	if (depth > 40) { r->err = 1; return; }
	uint8_t t = u8(r);
	if (r->err) return;
	switch (t) {
	case 0: break;
	/* an Image is identified by its id AND its generation (the u32 after the id): the render server's ids are recycled (the address of the object), the generation tells a new buffer from the old one that other layers still show: 0x9e37... mixes both into one key */
	case 0xff: { uint64_t i = u64(r); i ^= (uint64_t)u32(r) * 0x9e3779b97f4a7c15ULL; if (ct) { ct->kind = 2; ct->imgid = i; tint_lookup(i, ct); sub_lookup(i, ct); } break; }
	case 0xfe: { uint64_t i = u64(r); i ^= (uint64_t)u32(r) * 0x9e3779b97f4a7c15ULL; contents_t in; memset(&in, 0, sizeof in); uint64_t outer = anim_imgid; anim_imgid = i; skip_obj(r, depth + 1, &in); anim_imgid = outer; if (ct) { *ct = in; if (in.has_sub) sub_remember(i, &in); else { ct->imgid = i; if (in.kind == 1) tint_remember(i, &in); } } break; }
	case 0x38: {		/* CA::Render::Subtexture::Subtexture (decompiled, QuartzCore 26.7.2): Object flags, the texture object (an Image, given or referred to), the bounds (4 x i32: x, y, width, height of the piece in the texture).  A small image
		 * that CoreAnimation puts into a shared texture (AppKit's button glyphs: the close and full screen buttons of the Quick Look panel): the layer shows that piece of the image */
		u32(r); contents_t in; memset(&in, 0, sizeof in); skip_obj(r, depth + 1, &in);
		int32_t b[4]; for (int k = 0; k < 4; k++) b[k] = (int32_t)u32(r);
		if (ct) { *ct = in; if (!r->err) { ct->has_sub = 1; memcpy(ct->sub, b, 16); if (in.kind == 1 && in.shm && !in.attached) ct->attached = 2; } }		/* a Surface of an IOSurface (its size is not in the stream): the memory is behind the next port descriptor */
		break; }
	case 0x05: case 0x11: case 0x15: case 0x1b: case 0x20: case 0x21: case 0x35: case 0x3d: skip_animation(r, depth, t); break;
	case 0x01: { uint32_t fl = u32(r), n = u32(r); for (uint32_t i = 0; i < n && !r->err; i++) { if (fl & 1) u64(r); else skip_obj(r, depth + 1, NULL); } break; }		/* Array */
	case 0x13: { uint8_t k = u8(r); if (k == 1) u8(r); else if (k == 2 || k == 3) skip_interp(r); break; }		/* Function: named (the timing functions), interpolated, gradient */
	case 0x1c: skip_keypath(r); skip_obj(r, depth + 1, NULL); break;		/* KeyPathValue */
	case 0x1e: do_layer(r, depth, 0); break;		/* a layer inside an object: decoded, not kept */
	case 0x26: {		/* CA::Render::Path::decode (decompiled): i32 flags, 0x20 bytes (bounds), 0x10 bytes, vm_size_t, i32 element count, i32 point count, i32 (curves), the element bytes, point count x 2 doubles */
		uint32_t flags_ = u32(r); (void)flags_; raw(r, 0x20); raw(r, 0x10); u64(r);
		uint32_t nt = u32(r), np = u32(r); u32(r);
		if (r->err || nt >= 0x1000000 || np >= 0x1000000) { r->err = 1; break; }
		const uint8_t *tp = raw(r, nt); const uint8_t *pp = raw(r, (size_t)np * 16);
		if (!r->err && ct && tp && pp) {
			shape_t *sh = calloc(1, sizeof *sh);
			if (sh) { sh->types = malloc(nt ? nt : 1); sh->pts = malloc(np ? (size_t)np * 16 : 1); if (getenv("CA_DEBUG_EXT")) { fprintf(stderr, "ca_scene: path types:"); for (uint32_t q = 0; q < nt; q++) fprintf(stderr, " %d", tp[q]); fprintf(stderr, " | %u points:", np); for (uint32_t q = 0; q < np && q < 24; q++) { double d2[2]; memcpy(d2, pp + (size_t)q * 16, 16); fprintf(stderr, " (%.3f,%.3f)", d2[0], d2[1]); } fprintf(stderr, "\n"); }
			if (sh->types && sh->pts) { memcpy(sh->types, tp, nt); memcpy(sh->pts, pp, (size_t)np * 16); sh->nt = (int)nt; sh->np = (int)np; sh->has_path = 1; ct->pshape = sh; } else { free(sh->types); free(sh->pts); free(sh); } }
		}
		break; }
	case 0x33: {		/* CA::Render::ShapeLayer (decompiled): Object flags, the Path object (0x26), 0x14 bytes (fill colour), an object (0x27), 0x14 bytes (stroke colour), an object (0x27), 5 doubles (line width, miter limit, dash phase, stroke start, stroke end), the dash Vector (0x3e), i8 fill rule (0..1), i8 line cap (0..2), i8 line join (0..2) */
		contents_t pc; memset(&pc, 0, sizeof pc);
		u32(r); skip_obj(r, depth + 1, &pc);
		const uint8_t *fc = raw(r, 0x14); skip_obj(r, depth + 1, NULL);
		const uint8_t *sc = raw(r, 0x14); skip_obj(r, depth + 1, NULL);
		double lw = 0; { const uint8_t *dp = raw(r, 5 * 8); if (dp) { double dv[5]; memcpy(dv, dp, 40); lw = dv[2]; /* order measured: strokeStart, strokeEnd, lineWidth, miterLimit, lineDashPhase */ if (getenv("CA_DEBUG_EXT")) fprintf(stderr, "ca_scene: shape doubles %g %g %g %g %g\n", dv[0], dv[1], dv[2], dv[3], dv[4]); } }
		skip_obj(r, depth + 1, NULL);
		uint8_t rule = u8(r), cap = u8(r), join = u8(r);
		if (!r->err && pc.pshape) { if (fc) memcpy(pc.pshape->fill, fc, 20); if (sc) memcpy(pc.pshape->stroke, sc, 20); pc.pshape->lw = lw; if (getenv("CA_DEBUG_EXT")) fprintf(stderr, "ca_scene: shape layer: fill %g %g %g %g %g stroke %g %g %g %g %g lw %g rule %d cap %d join %d\n", pc.pshape->fill[0], pc.pshape->fill[1], pc.pshape->fill[2], pc.pshape->fill[3], pc.pshape->fill[4], pc.pshape->stroke[0], pc.pshape->stroke[1], pc.pshape->stroke[2], pc.pshape->stroke[3], pc.pshape->stroke[4], lw, rule, cap, join); pc.pshape->rule = rule; pc.pshape->cap = cap; pc.pshape->join = join; if (ct) ct->pshape = pc.pshape; else { free(pc.pshape->types); free(pc.pshape->pts); free(pc.pshape); } }
		else if (pc.pshape) { free(pc.pshape->types); free(pc.pshape->pts); free(pc.pshape); }
		break; }
	case 0x36: { uint32_t n = u32(r); raw(r, n); break; }
	case 0x3e: { uint32_t n = u32(r); const uint8_t *vp = raw(r, 8ULL * n); if (ct && vp && n >= 4) { memcpy(ct->vec, vp, 32); ct->nvec = 4; } break; }		/* CA::Render::Vector: u32 count, then count doubles */
	case 0x34: { uint32_t fl = u32(r); if ((fl & 3) == 0) { uint64_t n = u64(r); if (n != 0xffffffffULL && n != ~0ULL) { const uint8_t *ip = raw(r, n); if (ct && ip) { ct->inl = ip; ct->inl_n = (size_t)n; } } else if (ct) ct->attached = 1; } else { uint64_t a0 = u64(r), a1 = u64(r); if (getenv("CA_DEBUG")) fprintf(stderr, "ca_scene: object 0x34 flags %#x: %llx %llx\n", fl, (unsigned long long)a0, (unsigned long long)a1); if (ct) ct->attached = 2; } break; }
	case 0x12: {		/* CA::Render::Filter::decode: flags; bit 8: the name atom alone; else a kind (0: a CF object), the name atom, an object and the array of its inputs (KeyValue 0x1d: atom, value) */
		uint32_t fl = u32(r); if ((fl >> 8) & 1) { int nm = read_atom(r); if (nm == 564 && g_flayer) { layer_t *lp = get(g_flayer); if (lp) lp->plusl = 1; } if (nm == 188 && g_flayer) { layer_t *ld = get(g_flayer); if (ld) ld->destout = 1; } if (nm == 562 && g_flayer) { layer_t *lq = get(g_flayer); if (lq) lq->plusd = 1; } if (nm == 737 && g_flayer) { layer_t *lv = get(g_flayer); if (lv) lv->vblur = 1; } if (nm == 283 && g_flayer) { layer_t *lg = get(g_flayer); if (lg && !lg->gp) { lg->gp = calloc(100, sizeof *lg->gp); lg->gset = calloc(100, 1); } } break; }	/* the name alone: a glassBackground with QuartzCore's defaults */
		{ uint8_t kind = u8(r); if (kind == 0) { skip_cf(r, 0); break; } if (kind != 1) { r->err = 1; break; } }
		int name = read_atom(r); skip_obj(r, depth + 1, NULL);
		if (name == 564 && g_flayer) { layer_t *lp = get(g_flayer); if (lp) lp->plusl = 1; }
		if (name == 188 && g_flayer) { layer_t *ld = get(g_flayer); if (ld) ld->destout = 1; }
		if (name == 562 && g_flayer) { layer_t *lq = get(g_flayer); if (lq) lq->plusd = 1; }
		if (name == 737 && g_flayer) { layer_t *lv = get(g_flayer); if (lv) lv->vblur = 1; }
		if (name == 283 && g_flayer) { layer_t *lg = get(g_flayer); if (lg && !lg->gp) { lg->gp = calloc(100, sizeof *lg->gp); lg->gset = calloc(100, 1); } }	/* a glassBackground filter with no inputs set (the Dock's bar) is QuartzCore's defaults: still a glass with parameters (none set) */
		float m[20]; int have = 0;
		if (u8(r)) {
			uint32_t afl = u32(r), n = u32(r);
			if (afl & 1) { for (uint32_t i = 0; i < n && !r->err; i++) u64(r); }
			else for (uint32_t i = 0; i < n && !r->err; i++) {
				if (r->p < r->n && r->b[r->p] == 0x1d) {
					u8(r); int key = read_atom(r);
					if (name == 283 && key >= 0x14d && key < 0x14d + 100 && r->p < r->n && r->b[r->p] == 0x3e && g_flayer) {		/* glassBackground: every value is a Vector (1 number, 2 for a vector, 5 for a colour) */
						u8(r); uint32_t vn = u32(r); const uint8_t *vp = raw(r, 8ULL * vn);
						layer_t *lf = get(g_flayer);
						if (vp && lf) {
							if (!lf->gp) { lf->gp = calloc(100, sizeof *lf->gp); lf->gset = calloc(100, 1); }
							if (lf->gp && lf->gset) { for (uint32_t q = 0; q < vn && q < 4; q++) { double d; memcpy(&d, vp + 8 * q, 8); lf->gp[key - 0x14d][q] = (float)d; if (getenv("CA_DEBUG_GKEYS")) fprintf(stderr, "ca_scene: gkey layer %llx %#x[%u] = %g\n", (unsigned long long)g_flayer, key, q, d); } lf->gset[key - 0x14d] = 1; }
						}
					} else if (name == 280 && key == 400 && r->p < r->n && r->b[r->p] == 0x3e && g_flayer) {		/* gaussianBlur inputRadius */
						u8(r); uint32_t vn = u32(r); const uint8_t *vp = raw(r, 8ULL * vn);
						layer_t *lf = get(g_flayer); if (vp && vn >= 1 && lf) { double d; memcpy(&d, vp, 8); lf->gblur = (float)d; }
					} else if (name == 737 && key == 400 && r->p < r->n && r->b[r->p] == 0x3e && g_flayer) {		/* variableBlur inputRadius */
						u8(r); uint32_t vn = u32(r); const uint8_t *vp = raw(r, 8ULL * vn);
						layer_t *lf = get(g_flayer); if (vp && vn >= 1 && lf) { double d; memcpy(&d, vp, 8); lf->vbr = (float)d; }
					} else if (key == 364 && r->p < r->n && r->b[r->p] == 0x3e) {		/* inputColorMatrix: a Vector of 20 numbers */
						u8(r); uint32_t vn = u32(r); const uint8_t *vp = raw(r, 8ULL * vn);
						if (vp && vn == 20) { for (int q = 0; q < 20; q++) { double d; memcpy(&d, vp + 8 * q, 8); m[q] = (float)d; } have = 1; }
					} else {
						if ((name == 283 || name == 280 || name == 627 || name == 741) && getenv("CA_DEBUG_GLASS") && r->p + 12 <= r->n) { fprintf(stderr, "ca_scene: filter %d of layer %llx key %d (%#x): type %#x bytes", name, (unsigned long long)g_flayer, key, key, r->b[r->p]); for (int q = 1; q < 14 && r->p + q < r->n; q++) fprintf(stderr, " %02x", r->b[r->p + q]); if (r->b[r->p] == 0x3e) { double dv; memcpy(&dv, r->b + r->p + 5, 8); fprintf(stderr, " = %g", dv); } fprintf(stderr, "\n"); }
						skip_obj(r, depth + 1, NULL);
					}
				} else skip_obj(r, depth + 1, NULL);
			}
		}
		if (!r->err && have && g_flayer && name != 741 && name != 742) { layer_t *lm = get(g_flayer); if (lm) { memcpy(lm->cmat, m, sizeof m); lm->has_cmat = 1; } }
		if (!r->err && have && g_flayer && access("/tmp/ca-debug-filters", F_OK) == 0) { FILE *df = fopen("/tmp/ca-filters.log", "a"); if (df) { fprintf(df, "filter atom %d of layer %llx matrix:", name, (unsigned long long)g_flayer); for (int q = 0; q < 20; q++) fprintf(df, " %.4g", m[q]); fprintf(df, "\n"); fclose(df); } }	/* a debugging aid (touch /tmp/ca-debug-filters): which filters carry an inputColorMatrix */
		/* 742 is vibrantColorMatrixSourceOver (the next atom after vibrantColorMatrix, 741, in QuartzCore's alphabetical table: a guess, /tmp/ca-debug-filters tells): the compositingFilter of the unemphasized selection of a source list (NSTableRowSidebarSelectionView: an opaque black layer, the matrix makes the light grey pill of the Mac) */
		if (!r->err && (name == 741 || name == 742) && have && g_flayer) { layer_t *lf = get(g_flayer); if (lf) { lf->vcm = name == 742 ? 2 : 1; memcpy(lf->vcmM, m, sizeof m); }
			if (getenv("CA_DEBUG_VCM")) { fprintf(stderr, "ca_scene: vibrantColorMatrix of %llx:", (unsigned long long)g_flayer); for (int q = 0; q < 20; q++) fprintf(stderr, " %.4g", m[q]); fprintf(stderr, "\n"); } }
		if (getenv("CA_DEBUG_EXT")) fprintf(stderr, "ca_scene: filter atom %d of layer %llx%s\n", name, (unsigned long long)g_flayer, have ? " (colour matrix)" : "");
		break; }
	case 0x2a: { uint32_t pf = u32(r); u64(r); uint64_t ps = u64(r); u32(r); u8(r); skip_arr(r, depth, NULL, NULL); if (ct) { ct->cls = 'P'; ct->psrc = ps; ct->pfl = pf & 0x1ff; } break; }		/* PortalLayer (PortalLayer::PortalLayer(Decoder*) and ::encode, disassembled; -[CAPortalLayer _copyRenderLayer:...] fills it): Object flags (bits 8..16: nine booleans in the order of the getters called by _copyRenderLayer: hidesSourceLayer, matchesOpacity, matchesPosition, matchesTransform, allowsBackdropGroups, crossDisplay, excludeSeparated, allowedInContextTransform, hidesSourceLayerInOtherPortals; checked against the layer dump of the Finder: 0xd = hides + matchesPosition + matchesTransform for the portals of the glass views, 0x1d for NSScrollPocket's, 0x1 / 0 for its replays; the wire word is the nine bits as they are, bit 0 = hidesSourceLayer; kept in portal_fl), the portal's own render id (CA::Layer + slide), the RENDER ID OF THE SOURCE LAYER, i32 the source's context id, i8 the opacity scale, an array of objects */
	case 0x39:		/* Surface in the type table of macOS 26 (Decoder::decode_object): a CAMetalLayer drawable registered with its image queue (CAImageQueueCommit, set_object of the buffer: mode 0, source 1 = an IOSurface port) */
	case 0x53: {		/* CA::Render::Surface::encode (decompiled): the pixels of a CABackingStore, an IOSurface or a shared memory; see docs: SwiftUI/docs/EVIDENCE.md, 54th pass */
		uint8_t mode = u8(r); uint32_t w0 = u32(r); int shm = 0;
		if (mode == 1) {		/* a Surface that wraps another one (WebKit's layer.contents = IOSurface on macOS 26: the page's tiles): the pixels are the inner one's memory or IOSurface port, the next descriptor of the commit */
			contents_t in; memset(&in, 0, sizeof in);
			skip_obj(r, depth + 1, &in); shm = in.shm;
			if ((w0 >> 21) & 1) u8(r);
		}
		else {
			uint8_t src; u32(r); src = u8(r);
			if (src == 2) { u64(r); for (int i = 0; i < 4; i++) u32(r); }
			else if (src == 1 || src == 3) shm = 1;		/* the pixels are in the memory the next port descriptor names */
		}
		for (int i = 0; i < 7; i++) u8(r);
		texture_tail(r, w0);	/* flag 0x1000 of a Surface too: 5 floats (a colour) follow; not skipped, they were read as the rest of the layer record and the commands after it were lost (the Finder's desktop without icons) */
		if (ct) { ct->kind = 1; ct->w = (int)tt_a; ct->h = (int)tt_b; ct->bpp = 4; ct->stride = ((int)tt_a * 4 + 15) & ~15; ct->attached = shm && tt_a && tt_b ? 2 : 0; ct->shm = shm; ct->ios = shm && !(tt_a && tt_b); }	/* a Surface of 0 x 0 has no memory behind it, so no port descriptor belongs to it: the layer of NSScrollPocket's mask carries one (src 1, size 0 x 0); it took the port of the next layer that had pixels, and every picture after it (the labels of the Finder's sidebar, 40 of 72 in a window) went to the layer before its own */
		break; }
	case 0x17: {
		uint32_t flags_i = u32(r); uint8_t fmt = u8(r); uint8_t np = u8(r); uint32_t w = u32(r), h = u32(r); uint64_t row0 = 0;
		for (int i = 0; i < np && !r->err; i++) { uint64_t v = u64(r); if (i == 0) row0 = v; }
		if (getenv("CA_IMG_DEBUG")) fprintf(stderr, "ca_scene: image %ux%u format %u planes %u row bytes %llu\n", w, h, fmt, np, (unsigned long long)row0);
		if (u8(r)) { contents_t in; memset(&in, 0, sizeof in); skip_obj(r, depth + 1, &in); if (ct) { ct->kind = 1; ct->attached = in.attached; ct->inl = in.inl; ct->inl_n = in.inl_n; } }
		else { uint64_t n = u64(r); if (n != 0xffffffffULL && n != ~0ULL) { const uint8_t *ip = raw(r, n); if (ct && ip) { ct->inl = ip; ct->inl_n = (size_t)n; } } else if (ct) { ct->kind = 1; ct->attached = 1; } }
		texture_tail(r, flags_i);
		contents_t own; int anim = in_anim && !ct; if (anim) { memset(&own, 0, sizeof own); own.kind = 1; own.attached = 0; ct = &own; }
		if (ct) ct->order = fmt == 11 ? 1 : fmt == 0 && w ? 2 : fmt == 2 && w ? 3 : 0;
		if (ct) { ct->kind = 1; ct->w = (int)w; ct->h = (int)h; ct->bpp = !w ? 4 : fmt == 1 ? 4 : fmt == 18 ? 2 : (row0 < 2ull * w ? 1 : row0 < 4ull * w ? 2 : row0 < 8ull * w ? 4 : 8);	/* the format byte when it is known (1: BGRA8, the status items' and the magnifier's images; 18: grey + alpha, two bytes a pixel: the text of an NSTextField, 225 pixels in 512 row bytes, read as BGRA it showed twice 128 pixels apart), else the row bytes */ ct->has_tint = tt_has_tint; memcpy(ct->tint, tt_tint, 16); ct->has_shape = tt_has_shape; memcpy(ct->shape, tt_shape, 16); ct->stride = (int)row0;	/* the rows are padded (128 bytes for 33 BGRA pixels, 64 for 34 A8): the pixel size is told by how many row bytes a pixel has at least */ }
		if (anim) {		/* an image that only an animation carries (the from / to of a "contents" animation): read now, the message's out-of-line data and ports are taken in order */
			if (anim_imgid) { static layer_t none; own.imgid = anim_imgid; load_image(&none, 0, &own); }
			else if (own.attached == 1) ool_taken++;
			else if (own.attached == 2) port_taken++;
		}
		break; }
	case 0x1f: { uint32_t hf = u32(r); uint32_t hc = u32(r); uint8_t hb = u8(r); if (getenv("CA_HOST_DEBUG")) fprintf(stderr, "ca_scene: LayerHost flags %#x context %u byte %u (layer %llx, commit of context %u)\n", hf, hc, hb, (unsigned long long)g_flayer, (unsigned)cur_ctx); if (ct) { ct->cls = 'H'; ct->hostctx = hc; } break; }		/* LayerHost (CALayerHost): Object flags, the port of the message (no bytes), i32 the context id it shows, i8 */
	/* the formats below come from the decompilation of QuartzCore (CA::Render::<Class>::<Class>(Decoder*), REA/Ghidra) */
	case 3: {		/* BackdropLayer: Object flags, vm_size_t, String, 4 x i32, 0x20 bytes, i32, 0x20 bytes, i8 enum */
		if (ct) ct->cls = 'B';
		{ uint32_t bf = u32(r); uint64_t bid = u64(r); if (ct) { ct->bid = bid; ct->bflags = bf; } } skip_obj(r, depth + 1, NULL);	/* the vm_size_t: the id the render server reports the backdrop's luma with (BackdropDidChangeLuma: the u64 at +0x10 of the render BackdropLayer; the client looks its CABackdropLayer up by it) */
		for (int i = 0; i < 4; i++) { uint32_t v = u32(r); if (ct) ct->bint[i] = (int32_t)v; }
		raw(r, 0x20); u32(r); raw(r, 0x20); u8(r); break; }
	case 0x2f: { u32(r); uint8_t md = u8(r), op = u8(r); u32(r); u32(r); u32(r); u8(r); if (ct) { ct->cls = 'E'; ct->el_mode = md; ct->el_op = op; } break; }		/* SDFElementLayer: Object flags, i8 mode, i8 operation, i32 contentsZeroValueDistance, i32 contentsOneValueDistance, i32 gradientOvalization, i8 hitTestsAsFill (Solarium docs/RENDER-STREAM.md) */
	case 0x30: {		/* CA::Render::SDFLayer::SDFLayer(Decoder*) (decompiled, 0x7ff80d33016e): Object flags, decode_data of the 0x70 bytes of effect parameters (vm_size_t length, then the bytes), i8 effect kind (0..8),
				 * i32 smoothness, i32 gaussianRadius, i32 effectOffset (float bits), i8 mergeElements, vm_size_t (the element list), a Gradient when the kind is 3 */
		u32(r); uint64_t dl = u64(r); if (dl && dl != 0xffffffffULL && dl != ~0ULL) raw(r, dl);
		uint8_t kind = u8(r); uint32_t sm = u32(r), ga = u32(r), eo = u32(r); uint8_t mg = u8(r); u64(r);
		if (kind == 3) { uint64_t n = u64(r); u32(r); uint32_t fl = u32(r) & 0xff; if (n) { raw(r, 20 * n); if (fl & 2) raw(r, 4 * n); if (fl & 4) raw(r, 0x20 * n - 0x20); } }	/* Gradient: as the GradientLayer's */
		if (ct) { ct->cls = 'S'; ct->sdf_kind = kind; ct->sdf_merge = mg != 0; memcpy(&ct->sdf_smooth, &sm, 4); memcpy(&ct->sdf_gauss, &ga, 4); memcpy(&ct->sdf_off, &eo, 4); }
		break; }
	case 0x40: u32(r); u64(r); skip_cf(r, 0); u8(r); break;		/* SeparatedOptions: i32, i64, a CF dictionary, i8 */
	case 7: u32(r); if (ct) ct->cls = 'C'; break;		/* Object (QuartzCore decode_object: a bare Object: its flags): the render object of a CAChameleonLayer (CA::Render::ChameleonLayer has Object::encode as its encode, type 7; -[CAChameleonLayer _copyRenderLayer:] makes it with a zero colour) */
	case 0x14: {		/* GradientLayer: Object flags, Gradient (vm_size_t n, i32 width = 5, i32 flags, n*5*4 bytes, locations n*4 if flags & 2, interpolations n*0x20-0x20 if flags & 4), 2 x 2 cgfloats, 2 x 2 cgfloats, atom, i32, a texture object if Object flags bit 11, a colorspace */
		uint32_t of = u32(r); uint64_t n = u64(r); u32(r); uint32_t fl = u32(r) & 0xff;
		size_t gv = r->p; if (n) { raw(r, 20 * n); if (fl & 2) raw(r, 4 * n); if ((fl & 4) && n > 0) raw(r, 0x20 * n - 0x20); }
		size_t gp = r->p; raw(r, 16); raw(r, 16); skip_atom(r); u32(r);
		if (ct && !r->err && n && n < 4096) {
			grad_t *g = calloc(1, sizeof *g);
			if (g) { g->n = (int)n; g->v = malloc(20 * n); g->loc = fl & 2 ? malloc(4 * n) : NULL; if (g->v) { memcpy(g->v, r->b + gv, 20 * n); if (g->loc) memcpy(g->loc, r->b + gv + 20 * n, 4 * n); memcpy(g->s, r->b + gp, 16); memcpy(g->e, r->b + gp + 16, 16); g->atom = r->b[gp + 32]; ct->grad = g; if (getenv("CA_DEBUG")) fprintf(stderr, "ca_scene: gradient layer: %d stops, atom %#x, start %g %g end %g %g\n", g->n, g->atom, g->s[0], g->s[1], g->e[0], g->e[1]); } else free(g); }
		}
		if (of & 8) skip_obj(r, depth + 1, NULL);		/* the cached texture of the gradient: Object flags bit 11 (the word on the wire is flags >> 8) */
		size_t csp = r->p;
		skip_colorspace(r);		/* always (GradientLayer::encode and ::GradientLayer(Decoder*), disassembled) */
		if (ct && ct->grad && !r->err) {		/* the stops are in the colourspace of the stream (an ICC matrix profile): convert them to sRGB */
			for (size_t q = csp; q + 24 < r->p && q + 24 < r->n; q++) if (!memcmp(r->b + q + 4, "appl", 4) && !memcmp(r->b + q + 12, "mntrRGB ", 8)) {
				icc_t ic; size_t isz = (size_t)be32(r->b + q); if (q + isz > r->n) break;
				icc_parse(r->b + q, isz, &ic);
				if (ic.ok) for (int k2 = 0; k2 < ct->grad->n; k2++) { float *c = ct->grad->v + 5 * k2; double a = c[3] > 0 ? c[3] : 1, rgb[3] = { c[0] / a, c[1] / a, c[2] / a }; icc_to_srgb(&ic, rgb); c[0] = (float)(rgb[0] * a); c[1] = (float)(rgb[1] * a); c[2] = (float)(rgb[2] * a); }
				break;
			}
		}
		break; }
	case 0x1d: skip_atom(r); skip_obj(r, depth + 1, NULL); break;		/* KeyValue: atom, any object (no Object flags) */
	case 0x3a: u32(r); u32(r); for (int i = 0; i < 5; i++) u64(r); break;	/* Timing: Object flags, i32, 5 x i64 */
	case 0x3f:		/* WindowLayer: Object flags, vm_size_t, i64, i8 enum */
		u32(r); u64(r); u64(r); u8(r); break;
	case 0x19: {		/* ImageQueue::decode (decompiled): Shmem (the queue's memory: a port), i32 capacity, (the client's port: no bytes), i32, i32 */
		contents_t in; memset(&in, 0, sizeof in);
		skip_obj(r, depth + 1, &in); uint32_t cap = u32(r); u32(r); u32(r);
		if (ct && in.attached == 2 && cap > 0 && cap <= 0xffff) { ct->kind = 1; ct->attached = 3; ct->qcap = (int)cap; }
		break; }
	default: r->err = 1;
	}
}
/* What the filters and the compositingFilter of a record put on the layer.  They are three property groups of the record (CA::Render::Layer::copy_properties, disassembled: bit 9 = filters, ext + 0x60; bit 10 =
 * background filters, 0x68; bit 11 = compositingFilter, 0x58): a record with the bit replaces them, also by nothing; without the bit the layer keeps what it had.  Until this was done nothing was ever taken
 * away: after a switch to Dark a layer that went from plusD to plusL had both, and a removed filter stayed (the light material). */
typedef struct { int plusl, plusd, destout, vblur, vcm, has_cmat; float vcmM[20], cmat[20], gblur, vbr; float (*gp)[4]; unsigned char *gset; } filt_t;
static void filt_take(layer_t *l, filt_t *f)		/* moves them out of the layer, before the record is read */
{
	f->plusl = l->plusl; f->plusd = l->plusd; f->destout = l->destout; f->vblur = l->vblur; f->vcm = l->vcm; f->has_cmat = l->has_cmat; f->gblur = l->gblur; f->vbr = l->vbr; f->gp = l->gp; f->gset = l->gset;
	memcpy(f->vcmM, l->vcmM, sizeof f->vcmM); memcpy(f->cmat, l->cmat, sizeof f->cmat);
	l->plusl = l->plusd = l->destout = l->vblur = l->vcm = l->has_cmat = 0; l->gblur = l->vbr = 0; l->gp = NULL; l->gset = NULL;
}
static void filt_merge(layer_t *l, filt_t *f, uint32_t mask, int failed)	/* after the record: the groups it does not carry come back (all of them, under the new ones, when it did not decode) */
{
	int keep_f = failed || !(mask & 0x200), keep_c = failed || !(mask & 0x800);
	if (keep_c) { l->plusl = f->plusl; l->plusd = f->plusd; l->destout = f->destout; }
	/* vcm 1: from the filters, 2: from the compositingFilter (vibrantColorMatrixSourceOver) */
	if (f->vcm && ((f->vcm == 1 && keep_f) || (f->vcm == 2 && keep_c)) && !(failed && l->vcm)) { l->vcm = f->vcm; memcpy(l->vcmM, f->vcmM, sizeof f->vcmM); }
	if (keep_f) {
		l->vblur = f->vblur; l->gblur = f->gblur; l->vbr = f->vbr;
		if (f->has_cmat && !l->has_cmat) { l->has_cmat = 1; memcpy(l->cmat, f->cmat, sizeof f->cmat); }
		if (!l->gp) { l->gp = f->gp; l->gset = f->gset; f->gp = NULL; f->gset = NULL; }
	}
	free(f->gp); free(f->gset);
}
/* A record of a layer that the context has already got is a delta: the u32 after the object is the mask of the property groups the record carries (CA::Render::Context::set_object(id, gen, object, mask) makes
 * the new Layer, then CA::Render::Layer::copy_properties(new, old, mask) takes every group whose bit is CLEAR from the old layer; both disassembled, QuartzCore 26.7.2).  The groups of the 0x58 byte block (pod):
 *   bit 3  (0x8)     opacity (byte 0x14), hidden (bit 0x400 of the word at 0x1c), position (doubles 0, 1)
 *   bit 4  (0x10)    the byte at 0x16, masksToBounds / geometryFlipped / bits 0x2d 0x2e 0x2f 0x33 of the word at 0x1c, the zero anchor flag (0x01000000 of the word at 0x20), bounds (doubles 2 .. 5)
 *   bit 2  (0x4)     the mask layer flag (0x200 of the word at 0x1c)
 *   bit 15 (0x8000)  the background colour (5 floats), the byte at 0x17, the rest of the flag words
 *   bit 13 (0x2000)  the shadow opacity (byte 0x15), the shadow flags (0xff00 of the word at 0x20)
 * The other groups (contents 0x1, sublayers 0x2, transforms, filters, ...) are not in the block.  Bits that no group owns come from the record.  A contents-only record (an implicit animation of "contents": ControlCenter's
 * clock) has mask 1: nothing of the block is taken from it. */
static void apply_pod(layer_t *l, const uint8_t *pod, const double *d, const float *col, uint32_t mask)
{
	uint32_t nu[5]; memcpy(nu, pod + 0x14, 20);
	if (!l->rec) {		/* the first record of the layer: all of it */
		l->rec = 1;
		l->px_ = d[0]; l->py_ = d[1]; l->w = d[4]; l->h = d[5]; memcpy(l->dd, d, 6 * sizeof *d); memcpy(l->unk, nu, 20);
		memcpy(l->col, col, 5 * sizeof *col);
		l->any_col = col[0] != 0 || col[1] != 0 || col[2] != 0 || col[3] != 0 || col[4] != 0;
		return;
	}
	uint32_t old[5] = { 0, 0, 0, 0, 0 };		/* the bits of the block that stay as they are: the groups whose bit is clear */
	if (!(mask & 0x8)) { old[0] |= 0x000000ff; old[2] |= 0x400; }
	if (!(mask & 0x10)) { old[0] |= 0x00ff0000; old[2] |= 0x100 | 0x800 | 0x2000 | 0x4000 | 0x8000 | 0x80000; old[3] |= 0x01000000; }
	if (!(mask & 0x4)) old[2] |= 0x200;
	if (!(mask & 0x8000)) { old[0] |= 0xff000000; old[1] |= 0x7fffffff; old[2] |= 0xf | 0x1000 | 0x70000; old[3] |= 0xfe000000 | 0xff | 0xff0000; }
	if (!(mask & 0x2000)) { old[0] |= 0xff00; old[3] |= 0xff00; }
	for (int k = 0; k < 5; k++) l->unk[k] = (nu[k] & ~old[k]) | (l->unk[k] & old[k]);
	if (mask & 0x8) { l->px_ = d[0]; l->py_ = d[1]; l->dd[0] = d[0]; l->dd[1] = d[1]; }
	if (mask & 0x10) { l->w = d[4]; l->h = d[5]; memcpy(l->dd + 2, d + 2, 4 * sizeof *d); }
	if (mask & 0x8000) { memcpy(l->col, col, 5 * sizeof *col); l->any_col = col[0] != 0 || col[1] != 0 || col[2] != 0 || col[3] != 0 || col[4] != 0; }
}
struct iosurf_open_ws { uint32_t id; int32_t fd; uint32_t width, height, bytes_per_row, pixel_format, bytes_per_element, pad; uint64_t alloc_size; };
#define IOSURF_IOC_OPEN_WS 0xc0285301UL
/* a copy of the pixels of IOSurface `surface`, mapped through darwinator's /dev/iosurface (src/iosurface_dev.h there): 1 with *im filled (im->px malloc'd) */
static int surface_image(uint32_t surface, img_t *im)
{
	static int dfd = -1;
	if (dfd < 0) dfd = open("/dev/iosurface", O_RDWR);
	struct iosurf_open_ws io; memset(&io, 0, sizeof io); io.id = surface;
	if (dfd < 0 || ioctl(dfd, IOSURF_IOC_OPEN_WS, &io) != 0) { if (getenv("CA_DEBUG")) fprintf(stderr, "ca_scene: IOSurface %u: %s\n", surface, strerror(errno)); return 0; }
	size_t len = ((size_t)io.alloc_size + 4095) & ~(size_t)4095;
	uint8_t *m = mmap(NULL, len, PROT_READ, MAP_SHARED, io.fd, 0);
	close(io.fd);
	if (m == MAP_FAILED) return 0;
	int bpp = io.bytes_per_element ? (int)io.bytes_per_element : 4;
	im->w = (int)io.width; im->h = (int)io.height; im->bpp = bpp; im->stride = (int)io.bytes_per_row; im->px = malloc((size_t)im->stride * im->h);
	if (im->px) memcpy(im->px, m, (size_t)im->stride * im->h);
	munmap(m, len);
	if (!im->px) return 0;
	return 1;
}
/* the images that are IOSurfaces: the render server of the Mac reads a surface when it draws, so a client draws into it again (RenderBox's atlas) without
 * sending new contents.  We keep a copy: it is taken again with every record of a layer that shows the image */
static struct { uint64_t img; uint32_t ctx, surface; } surfimg[64];
static int nsurfimg;
static void surface_note(uint64_t img, uint32_t surface)
{
	int k; for (k = 0; k < 64; k++) if (surfimg[k].surface && surfimg[k].img == img && surfimg[k].ctx == cur_ctx) break;
	if (k == 64) k = nsurfimg++ % 64;
	surfimg[k].img = img; surfimg[k].ctx = cur_ctx; surfimg[k].surface = surface;
}
static void surface_refresh(uint64_t img)
{
	for (int k = 0; k < 64; k++) if (surfimg[k].surface && surfimg[k].img == img && surfimg[k].ctx == cur_ctx) {
		img_t im; if (surface_image(surfimg[k].surface, &im)) setimg(img, &im);
		return;
	}
}

/* The IOSurface that the next port of the message names: carender-stub sends "IOSURFID" and the id in the place of the memory of a port that is a surface
 * (IOSurfaceLookupFromMachPort).  Ports before it that have no data are skipped; a port whose data is memory belongs to a later picture and is left (a Surface
 * of size 0 without a port also exists: the mask of NSScrollPocket).  0: none. */
static uint32_t surface_of_next_port(void)
{
	for (int j = port_taken; j < n_port; j++) {
		size_t sz = 0; uint8_t *p = ool_load_dump(cur_ool_msg, port_desc[j], &sz);
		if (!p) continue;
		uint32_t id = 0;
		if (sz == 12 && !memcmp(p, "IOSURFID", 8)) { memcpy(&id, p + 8, 4); free(p); port_taken = j + 1; return id; }
		ool_back.msg = cur_ool_msg; ool_back.desc = port_desc[j]; free(ool_back.p); ool_back.p = p; ool_back.sz = sz;
		return 0;
	}
	return 0;
}
/* the pixels of an Image that came with this message: in the stream, out of line or in shared memory (l: the layer an image queue belongs to) */
static void load_image(layer_t *l, uint64_t id, contents_t *cp)
{
	contents_t ct = *cp;
		if (ct.kind == 1 && ct.attached == 2 && cur_ool_msg >= 0) {		/* shared memory: the next memory-entry port of the message that carender-stub could map */
			uint8_t *px = NULL; size_t sz = 0;
			if (ct.has_sub && ct.w == 0) { if (port_taken < n_port) px = ool_load_memory(cur_ool_msg, port_desc[port_taken++], &sz); }		/* the texture of a Subtexture has the one descriptor that is its own: not the next that can be loaded */
			else while (px == NULL && port_taken < n_port) px = ool_load_memory(cur_ool_msg, port_desc[port_taken++], &sz);
			if (px && ct.has_sub && ct.w == 0) {		/* the texture of a Subtexture is an IOSurface of CoreAnimation (the glyphs of AppKit's buttons: A8): the memory behind the port starts with the header of a CA Shmem (u32: 2, 2, data offset, format 9 = A8, buffer width, buffer height, picture width, height); its size is not in the stream */
				const uint32_t *hd = (const uint32_t *)px; int ok = 0;
				if (sz >= 0x20 && hd[0] == 2 && hd[1] == 2 && hd[2] >= 0x20 && hd[2] < sz && hd[4] > 0 && hd[5] > 0 && hd[4] <= 4096 && hd[5] <= 4096) {
					size_t body = sz - hd[2]; int bw = (int)hd[4], bh = (int)hd[5], bpp = (int)(body / ((size_t)bw * bh)); if (bpp == 3) bpp = 4;
					if ((bpp == 1 || bpp == 2 || bpp == 4 || bpp == 8) && body >= (size_t)bw * bh * bpp) {
						if (getenv("CA_DEBUG")) fprintf(stderr, "ca_scene: layer %llx: texture of a Subtexture %dx%d bpp %d (memory %zu bytes, format %u), piece %d %d %d %d\n", (unsigned long long)id, bw, bh, bpp, sz, hd[3], ct.sub[0], ct.sub[1], ct.sub[2], ct.sub[3]);
						memmove(px, px + hd[2], body); img_t tx; tx.w = bw; tx.h = bh; tx.bpp = bpp; tx.stride = bw * bpp; tx.px = px; setimg(ct.imgid, &tx); ok = 1;
					}
				}
				if (!ok) free(px);
				px = NULL;
			}
			if (px) {
				img_t im; im.w = ct.w; im.h = ct.h; im.bpp = ct.bpp; im.stride = ct.stride > 0 ? ct.stride : ct.w * ct.bpp; im.px = px;
				{	/* a CA::Render::Shmem of an Image starts with a header (u32: 2, 2, data offset 0x100, format, width, height, width, height ...: seen in the memory of SwiftUI's Text, 9 = A8); the pixels follow it */
					const uint32_t *hd = (const uint32_t *)px;
					if (getenv("CA_DEBUG_EXT") && sz >= 0x20) fprintf(stderr, "ca_scene: shm of layer %llx: %zu bytes, header %x %x %x %x %u %u %u %u, record %dx%d stride %d\n", (unsigned long long)id, sz, hd[0], hd[1], hd[2], hd[3], hd[4], hd[5], hd[6], hd[7], ct.w, ct.h, ct.stride);
					if (sz >= 0x20 && hd[0] == 2 && hd[1] == 2 && hd[2] >= 0x20 && hd[2] < sz && hd[6] > 0 && hd[6] <= hd[4] && hd[7] > 0 && hd[7] <= hd[5] && (int)hd[4] <= ct.w + 64 && (int)hd[5] <= ct.h + 64) {
						im.w = (int)hd[6]; im.h = (int)hd[7];		/* the width of the Image record is the width of the buffer (a power of two: 64, 128 for a line of 49 pixels); the header of the memory has the size of the buffer (u32 4, 5) and the size of the picture (u32 6, 7: 64 x 16 buffer, 48 x 16 picture) */
						memmove(px, px + hd[2], sz - hd[2]); sz -= hd[2];
					}
				}
				if (im.h > 0 && sz >= (size_t)im.stride * (im.h - 1) + (size_t)im.w * im.bpp) { to_bgra(&im, ct.order); setimg(ct.imgid, &im); } else free(px);
			}
		} else if (ct.kind == 1 && ct.attached == 3 && cur_ool_msg >= 0) {		/* an image queue: its memory is the next memory-entry port; the side that has it mapped is asked to watch it */
			uint8_t *px = NULL; size_t sz = 0; int desc = -1;
			while (px == NULL && port_taken < n_port) { desc = port_desc[port_taken++]; px = ool_load_memory(cur_ool_msg, desc, &sz); }
			if (px) {
				free(px);
				if (ct.imgid == 0) { ct.imgid = id ^ 0x5149000000000000ULL; l->img = ct.imgid; }	/* an ImageQueue given inline (not an object definition) has no id of its own: the layer's */
				queue_register(ct.imgid, cur_ool_msg, desc);
				int pdesc = port_taken < n_port ? port_desc[port_taken] : -1;	/* ImageQueue::decode reads the client's port after the Shmem: the next port descriptor */
				if (queue_watcher) queue_watcher(cur_ool_msg, desc, ct.qcap, pdesc);
				if (getenv("CA_DEBUG")) fprintf(stderr, "ca_scene: layer %llx image queue %d/%d, capacity %d\n", (unsigned long long)id, cur_ool_msg, desc, ct.qcap);
			}
		} else if (ct.kind == 1 && ct.attached == 0 && ct.inl != NULL && ct.inl_n > 0) {		/* the pixels travel inside the commit stream (a small Image: the label of a Text that changed): a copy of them */
			uint8_t *px = malloc(ct.inl_n); size_t sz = ct.inl_n;
			if (px) {
				memcpy(px, ct.inl, sz);
				img_t im; im.w = ct.w; im.h = ct.h; im.bpp = ct.bpp; im.stride = ct.stride > 0 ? ct.stride : ct.w * ct.bpp; im.px = px;
				if (getenv("CA_DEBUG")) fprintf(stderr, "ca_scene: layer %llx inline image %dx%d bpp %d stride %d: %zu bytes\n", (unsigned long long)id, ct.w, ct.h, ct.bpp, ct.stride, sz);
				if (ct.h > 1 && ct.w > 0 && sz > (size_t)im.stride * (ct.h - 1)) {
					size_t last = sz - (size_t)im.stride * (ct.h - 1);
					if (last % (size_t)ct.w == 0 && (last / ct.w == 1 || last / ct.w == 2 || last / ct.w == 4 || last / ct.w == 8)) im.bpp = (int)(last / ct.w);
				}
				if (ct.h > 0 && sz >= (size_t)im.stride * (ct.h - 1) + (size_t)ct.w * im.bpp) { to_bgra(&im, ct.order); setimg(ct.imgid, &im); } else free(px);
			}
		} else if (ct.kind == 1 && ct.attached && cur_ool_msg >= 0 && ool_taken < n_ool) {
			size_t sz = 0;
			uint8_t *px = ool_load_dump(cur_ool_msg, ool_desc[ool_taken++], &sz);
			if (getenv("CA_DEBUG")) fprintf(stderr, "ca_scene: layer %llx out-of-line image %dx%d bpp %d stride %d: %s, %zu bytes, need %zu\n", (unsigned long long)id, ct.w, ct.h, ct.bpp, ct.stride, px ? "loaded" : "NOT LOADED", sz, (size_t)(ct.stride > 0 ? ct.stride : ct.w * ct.bpp) * (ct.h > 0 ? ct.h - 1 : 0) + (size_t)ct.w * ct.bpp);
			if (px) {
				img_t im; im.w = ct.w; im.h = ct.h; im.bpp = ct.bpp; im.stride = ct.stride > 0 ? ct.stride : ct.w * ct.bpp; im.px = px;
				if (ct.h > 1 && ct.w > 0 && sz > (size_t)im.stride * (ct.h - 1)) {		/* the last row is not padded: its bytes tell the pixel size (66 bytes for 33 pixels: 2 bytes, grey + alpha) */
					size_t last = sz - (size_t)im.stride * (ct.h - 1);
					if (last % (size_t)ct.w == 0 && (last / ct.w == 1 || last / ct.w == 2 || last / ct.w == 4 || last / ct.w == 8)) im.bpp = (int)(last / ct.w);
				}
				if (ct.h > 0 && sz >= (size_t)im.stride * (ct.h - 1) + (size_t)ct.w * im.bpp) { to_bgra(&im, ct.order); setimg(ct.imgid, &im); } else free(px);       /* the last row is not padded: 29 * 192 + 168 = 5736 bytes for 42 x 30 */
			}
		}
	*cp = ct;
}
static void do_layer(rd *r, int depth, uint64_t id)
{
	u32(r);
	const uint8_t *pod = raw(r, 0x58);
	contents_t ct; memset(&ct, 0, sizeof ct);
	uint8_t ctype = r->p < r->n ? r->b[r->p] : 0; size_t cpos = r->p;
	skip_obj(r, depth + 1, &ct);
	if (r->err) return;
	if (getenv("CA_DEBUG") && ctype != 0) { double dd[6]; memcpy(dd, pod + 0x28, sizeof dd); if (dd[4] >= 10) fprintf(stderr, "ca_scene: layer %llx %gx%g contents object type %#x (%zu bytes, kind %d)\n", (unsigned long long)id, dd[4], dd[5], ctype, r->p - cpos, ct.kind); }
	uint64_t subs[MAXS]; int ns = 0, hassubs = 0;
	{ size_t p0 = r->p; skip_arr(r, depth, subs, &ns); hassubs = r->p > p0 + 1; }
	u64(r); skip_obj(r, depth + 1, NULL);
	if (r->err) return;
	if (id == 0 || pod == NULL) return;
	g_rec_contents = ct.kind != 0;
	layer_t *l = get(id);
	g_rec_contents = 0;
	if (!l) return;
	double d[6]; memcpy(d, pod + 0x28, sizeof d);
	float col[5]; memcpy(col, pod, sizeof col);
	if (hassubs) { l->nsubs = ns; memcpy(l->subs, subs, sizeof(uint64_t) * ns); }
	else if (getenv("CA_DEBUG_SUBS") && l->nsubs > 0) fprintf(stderr, "ca_scene: record of layer %llx has no sublayers, the layer has %d (rec %d)\n", (unsigned long long)id, l->nsubs, l->rec);
	if (ct.kind) {
		if (getenv("CA_DEBUG")) fprintf(stderr, "ca_scene: layer %llx contents: kind %d image %llx attached %d %dx%d bpp %d stride %d (ool %d taken %d of %d)\n", (unsigned long long)id, ct.kind, (unsigned long long)ct.imgid, ct.attached, ct.w, ct.h, ct.bpp, ct.stride, cur_ool_msg, ool_taken, n_ool);
		l->img = ct.imgid; l->has_tint = ct.has_tint; memcpy(l->tint, ct.tint, 16); l->has_shape = ct.has_shape; memcpy(l->shape, ct.shape, 16);
		if (ct.has_shape && getenv("CA_DEBUG_EXT")) fprintf(stderr, "ca_scene: layer %llx image %dx%d shape %d %d %d %d\n", (unsigned long long)id, ct.w, ct.h, ct.shape[0], ct.shape[1], ct.shape[2], ct.shape[3]);
		if (ct.kind == 1 && ct.ios && !ct.has_sub && cur_ool_msg >= 0) {		/* contents that are an IOSurface: its size is the surface's, not in the stream */
			uint32_t sid = surface_of_next_port(); img_t im;
			if (sid && surface_image(sid, &im)) { setimg(ct.imgid, &im); surface_note(ct.imgid, sid); if (getenv("CA_DEBUG")) fprintf(stderr, "ca_scene: layer %llx contents: IOSurface %u %dx%d\n", (unsigned long long)id, sid, im.w, im.h); }
		}
		load_image(l, id, &ct);
	}
	if (ct.kind && ct.has_sub) l->img = sub_image(ct.imgid, ct.sub);
	float mult[5] = { 1, 1, 1, 1, 1 }; int swz = 0;	/* contentsMultiplyColor and contentsSwizzle: the defaults of a record without an extension block */
	if (l->img && !(ct.kind == 1 && ct.ios)) surface_refresh(l->img);	/* a record of a layer that shows a surface: a new contentsRect alone comes with no contents */
	double anc_new[2] = { 0.5, 0.5 }; int anc_in = 0;	/* the anchor of this record's extension block: applied at the end, by the group mask of the record */
	filt_t of; filt_take(l, &of);	/* the filters of this record are read into an empty layer and merged by its group mask below */
	uint64_t g_saved = g_flayer; g_flayer = id;
	{
	uint8_t ext = u8(r);
	contents_t cls0; memset(&cls0, 0, sizeof cls0);
	if (ext) {
		{ contents_t cc6, cx[12]; memset(&cc6, 0, sizeof cc6); memset(cx, 0, sizeof cx);
		if (getenv("CA_DEBUG_EXT") && r->p < r->n) fprintf(stderr, "ca_scene: ext of layer %llx: first object type %#x\n", (unsigned long long)id, r->b[r->p]);
		for (int i = 0; i < 1 + 6 + 1 + 4; i++) { if (getenv("CA_DEBUG_EXT") && r->p < r->n) fprintf(stderr, "ca_scene: ext object %d of layer %llx type %#x\n", i, (unsigned long long)id, r->b[r->p]); skip_obj(r, depth + 1, i == 0 ? &cls0 : &cx[i]); if (i == 6) cc6 = cx[6]; }
		if (id && !r->err) { layer_t *lq = get(id); if (lq) { lq->has_crect = cx[5].nvec == 4; if (lq->has_crect) memcpy(lq->crect, cx[5].vec, 32); } }
		if (getenv("CA_DEBUG_EXT")) for (int i = 1; i < 12; i++) if (cx[i].nvec) fprintf(stderr, "ca_scene: ext object %d of layer %llx is a vector: %g %g %g %g\n", i, (unsigned long long)id, cx[i].vec[0], cx[i].vec[1], cx[i].vec[2], cx[i].vec[3]);
		if (cc6.nvec == 4 && id && !r->err) { layer_t *lq = get(id); if (lq) { memcpy(lq->ccenter, cc6.vec, 32); lq->has_ccenter = 1; } } }
		skip_arr(r, depth, NULL, NULL); skip_arr(r, depth, NULL, NULL);
		for (int i = 0; i < 3; i++) skip_obj(r, depth + 1, NULL);
		skip_arr(r, depth, NULL, NULL);
		skip_obj(r, depth + 1, NULL); skip_obj(r, depth + 1, NULL);
		skip_arr(r, depth, NULL, NULL);
		{ const uint8_t *ra = raw(r, 16), *rb = raw(r, 16); if (ra && rb && id && !r->err) { layer_t *lr = get(id); if (lr) { memcpy(lr->rectA, ra, 16); memcpy(lr->rectB, rb, 16); lr->has_rects = 1; memcpy(anc_new, rb, 16); anc_in = anc_new[0] == anc_new[0] && anc_new[1] == anc_new[1]; if (getenv("CA_DEBUG_ANC")) { double a4[4]; memcpy(a4, ra, 16); fprintf(stderr, "ca_scene: ext rects of layer %llx: A %g %g B %g %g\n", (unsigned long long)id, a4[0], a4[1], anc_new[0], anc_new[1]); } } } }
		{ uint64_t e0 = u64(r), e1 = u64(r); const uint8_t *e2 = raw(r, 0x14); if (getenv("CA_DEBUG_EXT") && e2) { double d0, d1; float f[5]; memcpy(&d0, &e0, 8); memcpy(&d1, &e1, 8); memcpy(f, e2, 20); fprintf(stderr, "ca_scene: ext tail of layer %llx: %g %g | %g %g %g %g %g\n", (unsigned long long)id, d0, d1, f[0], f[1], f[2], f[3], f[4]); } }
		const uint8_t *sof = raw(r, 8);
		uint32_t srb = u32(r); if (id && !r->err && sof) { layer_t *ls = get(id); if (ls) { memcpy(ls->shoff, sof, 8); memcpy(&ls->shrad, &srb, 4); ls->has_sh = 1; } }	/* shadowOffset (two floats) and shadowRadius, measured: 4 6 / 8 for .shadow(radius: 8, x: 4, y: 6); the shadow opacity is the byte at pod + 0x15 (0xff = 1.0) */
		{ uint32_t crb = u32(r); float crf; memcpy(&crf, &crb, 4); if (id && !r->err) { layer_t *lc = get(id); if (lc) { lc->cr = crf; lc->cls = cls0.cls; if (cls0.cls == 'P' && cls0.psrc) { lc->portal_src = cls0.psrc; lc->portal_fl = cls0.pfl; if (getenv("CA_PORTAL_DEBUG")) fprintf(stderr, "ca_scene: portal %llx shows layer %llx\n", (unsigned long long)id, (unsigned long long)cls0.psrc); } if (getenv("CA_HOST_DEBUG") && (lc->hostctx || cls0.cls == 'H')) fprintf(stderr, "ca_scene: layer %llx (commit of context %u): host context %u -> %u\n", (unsigned long long)id, (unsigned)cur_ctx, (unsigned)lc->hostctx, (unsigned)(cls0.cls == 'H' ? cls0.hostctx : 0)); lc->hostctx = cls0.cls == 'H' ? cls0.hostctx : 0; if (cls0.cls == 'S') { lc->sdf_kind = cls0.sdf_kind; lc->sdf_merge = cls0.sdf_merge; lc->sdf_smooth = cls0.sdf_smooth; lc->sdf_gauss = cls0.sdf_gauss; lc->sdf_off = cls0.sdf_off; if (getenv("CA_DEBUG_SDF")) fprintf(stderr, "ca_scene: SDF layer %llx %gx%g kind %d merge %d smoothness %g gaussianRadius %g effectOffset %g\n", (unsigned long long)id, lc->w, lc->h, lc->sdf_kind, lc->sdf_merge, lc->sdf_smooth, lc->sdf_gauss, lc->sdf_off); } if (cls0.cls == 'E') { lc->el_mode = cls0.el_mode; lc->el_op = cls0.el_op; if (getenv("CA_DEBUG_SDF")) fprintf(stderr, "ca_scene: SDF element %llx mode %d operation %d\n", (unsigned long long)id, lc->el_mode, lc->el_op); } if (cls0.bid) { lc->bid = cls0.bid; lc->tracks_luma = (cls0.bflags & 4) != 0; if (getenv("CA_DEBUG_BFLAGS")) fprintf(stderr, "ca_scene: backdrop %llx flags %#x ints %d %d %d %d\n", (unsigned long long)cls0.bid, cls0.bflags, cls0.bint[0], cls0.bint[1], cls0.bint[2], cls0.bint[3]); } if (cls0.grad) { if (lc->grad) { free(lc->grad->v); free(lc->grad->loc); free(lc->grad); } lc->grad = cls0.grad; } if (cls0.pshape) { if (lc->pshape) { free(lc->pshape->types); free(lc->pshape->pts); free(lc->pshape); } lc->pshape = cls0.pshape; } } } } u32(r); uint32_t bwb = u32(r);
		{ const uint8_t *bc = raw(r, 0x14); if (id && !r->err && bc) { layer_t *lb = get(id); if (lb) { memcpy(&lb->bw, &bwb, 4); memcpy(lb->bcol, bc, 20); } } }	/* borderWidth (the second word after the corner radius) and the border colour (5 floats), measured against the stream of a SwiftUI stroke: 4.0 and green */
		for (int i = 0; i < 5; i++) u32(r);
		{ const uint8_t *mc = raw(r, 0x14); if (mc) memcpy(mult, mc, 20); }	/* contentsMultiplyColor, ext + 0x134 (-[CALayer _copyRenderLayer:...] converts the CGColor into it, default white; CA::OGL::render_contents_background multiplies the contents colour with it) */
		for (int i = 0; i < 5; i++) u32(r);
		raw(r, 0x14); u32(r); u64(r); skip_obj(r, depth + 1, NULL); skip_obj(r, depth + 1, NULL);	/* rimColor, rimOpacity, ... */
		swz = u8(r) & 1;	/* ext + 0x1a0 bit 0: contentsSwizzle is "AAAA" (Render::Layer::set_contents_swizzle) */
	}
	}
	g_flayer = g_saved;
	uint32_t mask;
	{	/* the record's block goes in last: the u32 after the object (the extension block is behind us) is its group mask; a record that did not decode to its end has no readable mask: with geometry it is a whole record */
		mask = d[4] > 0 && d[5] > 0 ? 0xffffffffu : 0x1u;
		if (!r->err && depth == 0 && r->p + 4 <= r->n) memcpy(&mask, r->b + r->p, 4);
		int first = !l->rec;
		apply_pod(l, pod, d, col, mask);
		filt_merge(l, &of, mask, r->err);
		if (!r->err && (first || (mask & 0x8000))) {	/* both belong to the group of bit 15 (CA::Render::Layer::copy_properties: without the bit the old layer's extension block values stay) */
			l->has_mult = !(mult[0] == 1 && mult[1] == 1 && mult[2] == 1 && mult[3] == 1); memcpy(l->mult, mult, 16); l->swz = swz;
		}
		{	/* The anchor point is part of the geometry group of a record (bit 4 of the u32 after the object; CA::Render::Layer::copy_properties, disassembled, QuartzCore 26.7.2: the group copies the bounds, the flags
		 * of the layer and the anchor of the extension block, and when the new record has no extension block it sets the old one's anchor from the bit 0x01000000 of the flag word, 0 or 0.5).  A record of
		 * another group that has an extension block (a border, a shadow, a corner radius changed) carries the anchor the client's temporary layer was made with, not the layer's: taking it moved the layer
		 * (a border on the panel layer of Spotlight shifted the window by its margin).  A layer's first record is taken whole. */
		layer_t *la = id && !r->err ? find(id) : NULL;
		if (la && ((mask & 0x10) || !la->geo_seen)) { if (mask & 0x10) la->geo_seen = 1; if (anc_in) { memcpy(la->anc, anc_new, 16); la->has_anc = 1; } else if (mask & 0x10) la->has_anc = 0; }
		}
	}
}

/* The next layer record after an object that is not decoded (an animation, an object of a type not known): 02, the id (8 bytes), the generation (4 bytes), 1e (a layer).  The generation is a counter of the
 * client that grows with every object it makes: the first test of this pattern wanted its two high bytes zero (a generation under 65536), so the commits of a Finder that had made 65536 objects lost everything
 * after their first animation ("record ... 48591: animation, next record not found": 126 KB of 175 KB, a new window was a glass frame without content, the cascade of every long e2e run, 66 478 was the first
 * generation of such a window).  The generation of a record is near the one of the record before it, and its id has the high bytes of the other ids of the commit (heap addresses of one process). */
static uint32_t rec_last_gen; static uint64_t rec_last_id; static int rec_have;
static int rec_at(const uint8_t *b, size_t q, size_t n)
{
	if (q + 14 > n || b[q] != 0x02 || b[q + 13] != 0x1e) return 0;
	uint32_t gen; memcpy(&gen, b + q + 9, 4); uint64_t id; memcpy(&id, b + q + 1, 8);
	if (rec_have) return (id >> 32) == (rec_last_id >> 32) && gen + 100 >= rec_last_gen && gen <= rec_last_gen + 1000000u;
	return b[q + 12] == 0;			/* no record seen yet in this commit: a generation under 16 M */
}
int ca_resynced(void) { int n = 0; for (int i = 0; i < nscenes; i++) n += scenes[i]->nskipped; return n; }
static void message(const uint8_t *m, size_t n, int *nmsg)
{
	if (n < 0x1c) return;
	{ const char *d = getenv("CA_RAW"); if (d && *d) { char nm[600]; snprintf(nm, sizeof nm, "%s/ca.bin", d); FILE *f = fopen(nm, "ab"); if (f) { uint32_t n32 = (uint32_t)n, b0; memcpy(&b0, m, 4); if (b0 & 0x80000000u) raw_msg = raw_n++; fwrite(&n32, 4, 1, f); fwrite(m, 1, n, f); fclose(f); } } }
	uint32_t bits; memcpy(&bits, m, 4);
	size_t st = 0x1c;
	n_ool = 0; ool_taken = 0; cur_ool_msg = -1; n_port = 0; port_taken = 0;
	if (bits & 0x80000000u) {
		uint32_t nd; memcpy(&nd, m + 0x18, 4);
		for (uint32_t i = 0; i < nd && st + 12 <= n; i++) {
			if (st + 12 <= n && m[st + 11] == 1) { if (n_ool < 256) ool_desc[n_ool++] = (int)i; st += 16; } else { if (m[st + 11] == 0 && n_port < MAXPORTD) port_desc[n_port++] = (int)i; st += 12; }
		}
		cur_ool_msg = (*nmsg)++;
	}
	uint32_t mid; memcpy(&mid, m + 0x14, 4);
	uint8_t *ool0 = NULL; size_t osz = 0;
	if ((mid == 0x9c43 || mid == 0x9c45) && (bits & 0x80000000u) && n_ool >= 1 && cur_ool_msg >= 0) {	/* a large commit: its command stream is the first out-of-line descriptor, the images follow */
		ool0 = ool_load_dump(cur_ool_msg, ool_desc[0], &osz); ool_taken = 1;
		if (getenv("CA_DEBUG")) fprintf(stderr, "ca_scene: large commit %d: stream %zu bytes (%s), %d out-of-line descriptors\n", cur_ool_msg, osz, ool0 ? "loaded" : "NOT LOADED", n_ool);
		if (ool0 == NULL) return;
	}
	rd r = ool0 ? (rd){ ool0, osz, 0, 0 } : (rd){ m + st, n - st, 0, 0 };
	if (getenv("CA_DUMP")) { static int nd; char nm[64]; snprintf(nm, sizeof nm, "%s/ca-stream-%03d.bin", getenv("CA_DUMP"), nd++); FILE *df = fopen(nm, "wb"); if (df) { fwrite(r.b, 1, r.n, df); fclose(df); } }       /* a debugging aid: every command stream into a file */
	u32(&r); uint32_t msg_ctx = u32(&r); u64(&r); cur_ctx = msg_ctx; dbg_rec = dbg_ghost = dbg_take = 0; rec_have = 0;
	if (getenv("CA_DEBUG")) fprintf(stderr, "ca_scene: commit of context %u: %zu stream bytes\n", (unsigned)msg_ctx, r.n);
	while (!r.err && r.p < r.n) {
		uint8_t op = u8(&r);
		if (getenv("CA_DEBUG") && getenv("CA_DEBUG")[0] == '2') fprintf(stderr, "ca_scene:   ctx %u op %#x at %zu\n", (unsigned)msg_ctx, op, r.p - 1);
		if (op == 0) break;
		else if (op == 1) { uint64_t id = u64(&r); u32(&r); layer_t *l = find(id); if (l && (l->ctx == msg_ctx || l->ctx == 0)) layer_clear(l); }		/* a context deletes its own layers only: the layer that moved to another context (get) is that context's now, and the old context's delete may arrive after the new one's commit */
		else if (op == 2) {
			size_t start = r.p; dbg_rec++;
			uint64_t id = u64(&r); uint32_t gen = u32(&r); uint8_t t = r.b[r.p < r.n ? r.p : 0];
			if (!r.err && t == 0x1e) { rec_last_id = id; rec_last_gen = gen; rec_have = 1; }
			if (t == 0x1e) { r.p++; do_layer(&r, 0, id); } else skip_obj(&r, 0, NULL);
			u32(&r);
			if (r.err && getenv("CA_HOST_DEBUG")) fprintf(stderr, "ca_scene: record of layer %llx (commit of context %u) failed at %zu: resynchronised\n", (unsigned long long)id, (unsigned)msg_ctx, r.p);
			if (r.err) {		/* an object that is not decoded yet (types 3, 25, 63, 160...): go on at the next layer record (02 + id + generation + 0x1e) */
				size_t q;
				for (q = start + 1; q + 14 <= r.n; q++)
					if (rec_at(r.b, q, r.n)) break;
				if (q + 14 > r.n) { static int nlost; if (r.n - r.p > 512 && nlost++ < 50) fprintf(stderr, "ca_scene: context %u: no layer record after the record at %zu of %zu: the rest of the commit is dropped\n", (unsigned)msg_ctx, start, r.n); break; }
				if (getenv("CA_DEBUG")) { fprintf(stderr, "ca_scene: record at %zu failed at %zu (id %llx), next record at %zu of %zu; type %02x; bytes:", start, r.p, (unsigned long long)id, q, r.n, start + 13 < r.n ? r.b[start + 13] : 0); for (size_t z = start; z < start + 80 && z < r.n; z++) fprintf(stderr, " %02x", r.b[z]); fprintf(stderr, "\n"); }
				r.err = 0; r.p = q; skipped++;
			}
		}
		else if (op == 7) {			/* the root layer of the context */
			uint64_t rid = u64(&r); int k;
			if (getenv("CA_DEBUG")) fprintf(stderr, "ca_scene: context %u: root layer %llx\n", (unsigned)msg_ctx, (unsigned long long)rid);
			for (k = 0; k < S->nroots; k++) if (S->roots[k].used && S->roots[k].ctx == msg_ctx) break;
			if (k == S->nroots) for (k = 0; k < S->nroots; k++) if (!S->roots[k].used) break;		/* a free slot of a context that is gone */
			if (k == S->nroots && S->nroots >= S->caproots) {		/* the table grows */
				int nc = S->caproots ? S->caproots * 2 : 16; struct root *nr = realloc(S->roots, (size_t)nc * sizeof *nr);
				if (nr) { memset(nr + S->caproots, 0, (size_t)(nc - S->caproots) * sizeof *nr); S->roots = nr; S->caproots = nc; }
			}
			if (k < S->nroots || S->nroots < S->caproots) {
				if (k == S->nroots) S->nroots++;
				if (!S->roots[k].used) S->nlive++;
				S->roots[k].ctx = msg_ctx; S->roots[k].id = rid; S->roots[k].used = 1; S->roots[k].dirty = 1;
			}
			else fprintf(stderr, "ca_scene: out of memory: the root of context %u of client %u is never painted\n", (unsigned)msg_ctx, (unsigned)S->ctx);
		}
		else if (op == 3 || op == 0x1a || op == 0x1c || op == 0x1d || op == 0x1e || op == 0x26 || op == 0xb || op == 0xc) u64(&r);		/* 0x26: a double like 0x1d and 0x1e (a time), the commit trailer of every small commit seen in captures: 1d + 8 bytes, 26 + 8 bytes, 1e + 8 bytes, 0; it dropped the rest of the commit */
		else if (op == 9) skip_colorspace(&r);			/* set_colorspace */
		else if (op == 8) payload_cf(&r, S ? S->ctx : 0, msg_ctx);
		else if (op == 10) skip_cf(&r, 0);
		else if (op == 0xd) u32(&r);
		else if (op == 0x20) { u32(&r); u8(&r); }
		else if (op == 0x25) ;
		else if (op == 4) {			/* add_animation (layer id, an Animation object): read to its end (skip_animation) */
			u64(&r); size_t start = r.p; skip_obj(&r, 0, NULL);
			if (r.err) {		/* an animation or value that is not decoded: go on at the next layer record */
				size_t q;
				for (q = start; q + 14 <= r.n; q++)
					if (rec_at(r.b, q, r.n)) break;
				static int nlost2; if (nlost2++ < 50) fprintf(stderr, "ca_scene: context %u: animation at %zu of %zu not decoded (type %#x)%s\n", (unsigned)msg_ctx, start, r.n, start < r.n ? r.b[start] : 0, q + 14 > r.n ? ": the rest of the commit is dropped" : "");
				if (q + 14 > r.n) break;
				r.err = 0; r.p = q; skipped++;
			}
		}
		else if (op == 0x1f) u8(&r);
		/* The rest of the command table of the render server (CA::Render::Server::CmdStreamMsg::run of QuartzCore, macOS 26.7.2: the jump table of 41 entries, each case's decode calls disassembled; the
		 * sizes are those of CA::Render::Decoder: vm_size_t and int64 8 bytes, int32 4, int8 1, decode_bytes as many as asked, a CF object as skip_cf).  Until 2026-12-08 only 0..4, 7..0xd, 0x1a..0x1f, 0x20, 0x25 and 0x26 were read, and an
		 * unknown command ended the commit: "unknown command 0x6 / 0x18 / 0x21 ... the rest of the commit is dropped" (0x6 is remove_animation, which AppKit sends for every implicit animation it cancels;
		 * 0x18 the invalidate of an image provider, 0x21 an int32).  A commit that was cut lost the layers after the cut: a window whose first commits were all cut at the start had no content (the cascade
		 * that began after some 16 scenarios of a long e2e run: every window-opening scenario failed on the same stack, none on a fresh one). */
		else if (op == 5) u64(&r);					/* remove_all_animations(layer) */
		else if (op == 6) { u64(&r); skip_cf(&r, 0); }			/* remove_animation(layer, key): the key is a CF string ("opacity") */
		else if (op == 0xf || op == 0x21 || op == 0x23) u32(&r);	/* delete_slot(slot); 0x21 and 0x23 an int32 */
		else if (op == 0x10 || op == 0x12) { u32(&r); u32(&r); }	/* transfer_slot(from, to); flush_image_queue(slot, count) */
		else if (op == 0x11 || op == 0x16) { u64(&r); u32(&r); }	/* an object of the context's table that is looked up (and deleted by 0x11): id, generation */
		else if (op == 0x14) { u64(&r); u32(&r); u32(&r); }		/* ImageProvider::set_image_size(id, w, h) */
		else if (op == 0x17) { u64(&r); u32(&r); u32(&r); u32(&r); skip_obj(&r, 0, NULL); u32(&r); u32(&r); }	/* ImageProvider::set_subimage(id, three int32, object, two int32) */
		else if (op == 0x18) { u64(&r); for (int q = 0; q < 6; q++) u32(&r); }	/* ImageProvider::invalidate(id, six int32: the rectangle and the count) */
		else if (op == 0x1b || op == 0x24) u8(&r);			/* set_frame_stall_skip_request(bool) */
		else if (op == 0x22) raw(&r, 32);				/* set_unobscured_roi(CA::Rect: four doubles) */
		else if (op == 0x28) u64(&r);					/* set_glitch_request(double) */
		else if (op == 0xe) { u32(&r); skip_obj(&r, 0, NULL); }		/* set_slot(slot, object) */
		else if (op == 0x15) { u64(&r); u32(&r); skip_obj(&r, 0, NULL); }	/* ImageProvider::set_fill_color(id, generation, colour object) */
		else if (op == 0x27) skip_obj(&r, 0, NULL);			/* flush_presentation_modifier_shmem(Shmem) */
		else if (op == 0x13) { u64(&r); for (int q = 0; q < 7; q++) u32(&r); u8(&r); for (int q = 0; q < 3; q++) u32(&r); skip_obj(&r, 0, NULL); }	/* ImageProvider::create(id, ..., object) */
		else { static int nunk; if (nunk++ < 200) fprintf(stderr, "ca_scene: context %u: unknown command %#x at %zu of %zu: the rest of the commit is dropped\n", (unsigned)msg_ctx, op, r.p - 1, r.n); if (getenv("CA_DEBUG_UNK")) { for (size_t z = r.p > 16 ? r.p - 16 : 0; z < r.n && z < r.p + 24; z++) fprintf(stderr, " %02x", r.b[z]); fprintf(stderr, "\n"); } break; }
	}
	if (getenv("CA_HOST_DEBUG") && (dbg_ghost || dbg_take || dbg_rec > 20)) fprintf(stderr, "ca_scene: commit of context %u (%zu bytes): %d layer records, %d went to a ghost, %d layers taken over from another context; scene %d layers\n", (unsigned)msg_ctx, r.n, dbg_rec, dbg_ghost, dbg_take, S ? S->nlayers : 0);
	for (int k = 0; S && k < S->nroots; k++) if (S->roots[k].used && S->roots[k].ctx == msg_ctx) S->roots[k].dirty = 1;	/* only the roots whose context committed are painted again (ca_scene_root_take_dirty) */
	images_gc();
	free(ool0);
}

static int g_nmsg;		/* complex messages fed so far: the number of the out-of-line data of the next one */
void ca_set_msg_number(int n) { g_nmsg = n; }
static void scene_free_tables(struct scene *sc)		/* everything a scene owns (not the scene itself) */
{
	struct scene *was = S; S = sc;
	for (int i = 0; i < nL; i++) if (LAY(sc, i).used) layer_clear(&LAY(sc, i));
	for (int i = 0; i < nIM; i++) free(IMG(sc, i).im.px);
	for (int i = 0; i < sc->nlch; i++) free(sc->lch[i]);
	for (int i = 0; i < sc->nich; i++) free(sc->ich[i]);
	free(sc->lch); free(sc->ich); free(sc->roots);
	for (int q = 0; q < MAXQ; q++) if (Q[q].used && Q[q].scene == sc) Q[q].used = 0;
	S = was == sc ? NULL : was;
}
void ca_reset(void)
{
	for (int k = 0; k < nscenes; k++) { scene_free_tables(scenes[k]); free(scenes[k]); }
	free(scenes); scenes = NULL; nscenes = capscenes = 0; S = NULL; g_nmsg = 0; cur_ctx = 0;
}
/* a scene whose client is gone: its layers and images go, its slot stays (the windows of the window server are indexed by the slot) and is taken by the next new client */
void ca_scene_drop(int k)
{
	if (k < 0 || k >= nscenes || !scenes[k]) return;
	scene_free_tables(scenes[k]);
	memset(scenes[k], 0, sizeof *scenes[k]);
	if (S == scenes[k]) S = NULL;
}
/* a render context that is gone (CASDeleteClient, message 0x9d0b: what CA::Context::destroy sends when a CAContext is released, QuartzCore of macOS 26.7.2; the Mac's render server deletes the context with its layer tree):
 * its layers, its images, its image queues and its root go, and what they used is given back.  The root slot stays free for the next context (the windows of the window server are indexed by it).
 * Returns the scene of the client key (-1: none) and, in *root, the slot the context had (-1: it had no root) */
int ca_scene_context_release(uint32_t key, uint32_t ctx, int *root)
{
	struct scene *sc = NULL, *was = S; int idx = -1, slot = -1;
	for (int i = 0; i < nscenes; i++) if (scenes[i]->ctx == key) { sc = scenes[i]; idx = i; break; }
	if (root) *root = -1;
	if (!sc || !ctx) return -1;
	S = sc;
	for (int k = 0; k < sc->nroots; k++) if (sc->roots[k].used && sc->roots[k].ctx == ctx) { slot = k; memset(&sc->roots[k], 0, sizeof sc->roots[k]); sc->nlive--; }
	while (sc->nroots > 0 && !sc->roots[sc->nroots - 1].used) sc->nroots--;
	for (int i = 0; i < nL; i++) if (LAY(sc, i).used && LAY(sc, i).ctx == ctx) layer_clear(&LAY(sc, i));
	for (int i = 0; i < nIM;) {		/* its images, except one that a layer of another context shows (the id is the same object: that context keeps it) */
		imgent_t *e = &IMG(sc, i);
		if (e->ctx != ctx) { i++; continue; }
		layer_t *user = NULL;
		for (int j = 0; j < nL && !user; j++) if (LAY(sc, j).used && LAY(sc, j).img == e->id) user = &LAY(sc, j);
		if (user) { e->ctx = user->ctx; i++; continue; }
		free(e->im.px); *e = IMG(sc, nIM - 1); nIM--;
	}
	for (int q = 0; q < MAXQ; q++) if (Q[q].used && Q[q].scene == sc && Q[q].ctx == ctx) Q[q].used = 0;
	while (nL > 0 && !LAY(sc, nL - 1).used) nL--;		/* the table shrinks with the contexts: the chunks that are empty go back */
	while (sc->nlch > (nL + LCH - 1) / LCH) free(sc->lch[--sc->nlch]);
	while (sc->nich > (nIM + LCH - 1) / LCH) free(sc->ich[--sc->nich]);
	S = was == sc ? NULL : was;
	if (root) *root = slot;
	return idx;
}
/* the scene of a context (made when it is first seen) */
static struct scene *scene_for(uint32_t ctx, int *idx)
{
	for (int i = 0; i < nscenes; i++) if (scenes[i]->ctx == ctx) { *idx = i; return scenes[i]; }
	for (int i = 0; i < nscenes; i++) if (scenes[i]->ctx == 0 && scenes[i]->nlayers == 0) { scenes[i]->ctx = ctx; *idx = i; return scenes[i]; }	/* a dropped slot */
	if (nscenes >= capscenes) {
		int nc = capscenes ? capscenes * 2 : 16; struct scene **t = realloc(scenes, (size_t)nc * sizeof *t);
		if (!t) return NULL;
		scenes = t; capscenes = nc;
	}
	struct scene *n = calloc(1, sizeof *n);
	if (!n) return NULL;
	n->ctx = ctx; scenes[nscenes] = n; *idx = nscenes++;
	return n;
}
/* one commit message; returns the index of the scene it belongs to (the context is the second word of its body), -1 when it was not understood */
int ca_feed_key(uint32_t key, const uint8_t *m, size_t n)
{
	int idx = -1;
	if (n < 0x24) return -1;
	if ((S = scene_for(key, &idx)) == NULL) return -1;
	message(m, n, &g_nmsg);
	return idx;
}
int ca_feed(const uint8_t *m, size_t n)
{
	size_t st = 0x1c; uint32_t bits, ctx = 0;
	if (n < 0x24) return -1;
	memcpy(&bits, m, 4);
	if (bits & 0x80000000u) { uint32_t nd; memcpy(&nd, m + 0x18, 4); for (uint32_t i = 0; i < nd && st + 12 <= n; i++) st += m[st + 11] == 1 ? 16 : 12; }
	if (st + 8 > n) return -1;
	memcpy(&ctx, m + st + 4, 4);
	return ca_feed_key(ctx, m, n);
}
int ca_load_file(const char *path)
{
	FILE *f = fopen(path, "rb");
	if (!f) return -1;
	fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
	uint8_t *d = malloc(sz + 1);
	if (!d || fread(d, 1, sz, f) != (size_t)sz) { fclose(f); free(d); return -1; }
	fclose(f);
	ca_reset();
	for (long p = 0; p + 4 <= sz;) {
		uint32_t n; memcpy(&n, d + p, 4); p += 4;
		if (p + n > (unsigned long)sz) break;
		ca_feed(d + p, n);
		p += n;
	}
	free(d);
	return 0;
}

/* ---- painter ---- */
static float half(uint16_t h)
{
	uint32_t s = (h >> 15) & 1, e = (h >> 10) & 31, m = h & 1023, o;
	if (e == 0) { if (m == 0) o = s << 31; else { e = 1; while (!(m & 1024)) { m <<= 1; e--; } m &= 1023; o = (s << 31) | ((e + 112) << 23) | (m << 13); } }
	else if (e == 31) o = (s << 31) | 0x7f800000 | (m << 13);
	else o = (s << 31) | ((e + 112) << 23) | (m << 13);
	float f; memcpy(&f, &o, 4); return f;
}
typedef struct { uint8_t *px; int w, h, stride; int clip, cx0, cy0, cx1, cy1; int plusl; } ca_canvas;	/* clip: the painting is limited to the rectangle cx0, cy0 .. cx1, cy1 (canvas pixels, rows from the top): the masksToBounds layers on the way down the tree */
static ca_chameleon_fn cham_src; static float cham_rgb[3]; static int cham_have, cham_seen;	/* the colour of the desktop tint (see ca_set_chameleon_source) */
void ca_set_chameleon_source(ca_chameleon_fn fn) { cham_src = fn; }
static void blend(ca_canvas *win, int x, int y, int r, int g, int b, int a)
{
	if (x < 0 || y < 0 || x >= win->w || y >= win->h || a <= 0) return;
	if (win->clip && (x < win->cx0 || x >= win->cx1 || y < win->cy0 || y >= win->cy1)) return;
	uint8_t *p = win->px + (size_t)y * win->stride + x * 4;
	if (a > 255) a = 255;
	if (win->plusl) { int v[4] = { p[0] + b * a / 255, p[1] + g * a / 255, p[2] + r * a / 255, p[3] + a }; for (int q = 0; q < 4; q++) p[q] = (uint8_t)(v[q] > 255 ? 255 : v[q]); return; }
	p[0] = (uint8_t)((p[0] * (255 - a) + b * a) / 255); p[1] = (uint8_t)((p[1] * (255 - a) + g * a) / 255); p[2] = (uint8_t)((p[2] * (255 - a) + r * a) / 255); p[3] = (uint8_t)(a + p[3] * (255 - a) / 255);
}
/* premultiplied source over the canvas (premultiplied BGRA): r, g, b, a in 0..1, the colour already multiplied by the alpha; an alpha of 0 with a colour adds it */
static void blend_pm(ca_canvas *win, int x, int y, double r, double g, double b, double a)
{
	if (x < 0 || y < 0 || x >= win->w || y >= win->h) return;
	if (win->clip && (x < win->cx0 || x >= win->cx1 || y < win->cy0 || y >= win->cy1)) return;
	uint8_t *p = win->px + (size_t)y * win->stride + x * 4;
	double k = win->plusl ? 1.0 : 1.0 - a, v[4] = { p[0] * k + b * 255, p[1] * k + g * 255, p[2] * k + r * 255, p[3] * k + a * 255 };
	for (int q = 0; q < 4; q++) p[q] = (uint8_t)(v[q] > 255 ? 255 : v[q] < 0 ? 0 : v[q] + 0.5);
}
/* plus-darker (compositingFilter plusD, atom 562) of a premultiplied source (colour s, alpha sa, 0..1) at coverage cov over the canvas: D + S - sa per colour channel, floored at 0 (CoreAnimation's CA_FILTER_PLUS_DARKER).  Measured on the traffic lights of the Mac: the 0.5 pt border of ThemeWidgetView in the circle's own colour darkens the rim of the red button from (255, 92, 95) to (253, 50, 55). */
static void blend_plusd(ca_canvas *win, int x, int y, double r, double g, double b, double sa, double cov)
{
	if (x < 0 || y < 0 || x >= win->w || y >= win->h) return;
	if (win->clip && (x < win->cx0 || x >= win->cx1 || y < win->cy0 || y >= win->cy1)) return;
	uint8_t *p = win->px + (size_t)y * win->stride + x * 4;
	double v[3] = { p[0] + (b - sa) * 255 * cov, p[1] + (g - sa) * 255 * cov, p[2] + (r - sa) * 255 * cov };
	for (int q = 0; q < 3; q++) p[q] = (uint8_t)(v[q] > 255 ? 255 : v[q] < 0 ? 0 : v[q] + 0.5);
}
/* the geometry of a layer as CoreAnimation has it (CA::Render::Layer::compute_frame_offset, decompiled): position (dd[0], dd[1]), bounds origin (dd[2], dd[3]), bounds size (dd[4], dd[5]); the anchor point is (0, 0) when bit 0
 * of the byte at offset 0x33 of the object (the high byte of unk[3]) is set, (0.5, 0.5) otherwise.  compute_frame_offset, position - (anchor * size + bounds origin), maps the layer's own space to its parent's; the
 * rectangle of the layer (its bounds, which start at the bounds origin in its own space) is therefore at position - anchor * size in the parent, and a point q of the parent's space is at the parent's frame origin
 * + q - the parent's bounds origin.  (Subtracting the layer's own bounds origin from its frame put AppKit's menu titles, ContentLayer with bounds origin 0,2, two pixels low.)  (A layer with an extension block can have
 * another anchor point: not read yet.) */
/* fills the path of a shape layer: the path is in the layer's own coordinates (y down inside the flipped views of AppKit, as measured: the check mark of the Toggle runs from the top left to the bottom and up to the top right), flattened (cubics and quadratics in 8 steps), filled with the non-zero or even-odd rule by 4 x 4 samples per pixel.  The colour is premultiplied like the layer's colour. */
static void paint_shape(ca_canvas *win, const shape_t *sh, int bx, int by, int iw, int ih, double op)
{
	enum { MAXE = 4096 };
	static double ex0[MAXE], ey0[MAXE], ex1[MAXE], ey1[MAXE]; static char eimp[MAXE];	/* eimp: the edge was added to close a subpath that the path does not close (not stroked) */
	int ne = 0; double cx = 0, cy = 0, sx = 0, sy = 0; size_t pi = 0;
	float a = sh->fill[3], sa = sh->stroke[3]; if (iw <= 0 || ih <= 0 || (a <= 0 && (sa <= 0 || sh->lw <= 0))) return;
	memset(eimp, 0, sizeof eimp);
	for (int e = 0; e < sh->nt && ne < MAXE - 24; e++) {
		int t = sh->types[e]; const double *p = sh->pts + pi * 2;
		int need = t == 1 || t == 2 ? 1 : t == 3 ? 2 : t == 4 ? 3 : 0;	/* the path element codes of the stream: 0 close, 1 move, 2 line, 3 quadratic, 4 cubic (path_counts 0 1 1 2 3: 29 points for the check mark's 14 elements, measured) */
		if (pi + need > (size_t)sh->np) break;
		if (t == 1) { if (ne && (cx != sx || cy != sy)) { ex0[ne] = cx; ey0[ne] = cy; ex1[ne] = sx; ey1[ne] = sy; eimp[ne] = 1; ne++; } cx = sx = p[0]; cy = sy = p[1]; }
		else if (t == 2) { ex0[ne] = cx; ey0[ne] = cy; ex1[ne] = p[0]; ey1[ne] = p[1]; ne++; cx = p[0]; cy = p[1]; }
		else if (t == 3 || t == 4) {
			for (int k = 1; k <= 8; k++) {
				double u = k / 8.0, v = 1 - u, nx, ny;
				if (t == 3) { nx = v * v * cx + 2 * v * u * p[0] + u * u * p[2]; ny = v * v * cy + 2 * v * u * p[1] + u * u * p[3]; }
				else { nx = v * v * v * cx + 3 * v * v * u * p[0] + 3 * v * u * u * p[2] + u * u * u * p[4]; ny = v * v * v * cy + 3 * v * v * u * p[1] + 3 * v * u * u * p[3] + u * u * u * p[5]; }
				static double px, py; (void)px; (void)py;
				ex0[ne] = k == 1 ? cx : ex1[ne - 1]; ey0[ne] = k == 1 ? cy : ey1[ne - 1]; ex1[ne] = nx; ey1[ne] = ny; ne++;
			}
			cx = p[(need - 1) * 2]; cy = p[(need - 1) * 2 + 1];
		} else if (t == 0) { if (cx != sx || cy != sy) { ex0[ne] = cx; ey0[ne] = cy; ex1[ne] = sx; ey1[ne] = sy; ne++; } cx = sx; cy = sy; }
		pi += need;
	}
	if (ne && (cx != sx || cy != sy)) { ex0[ne] = cx; ey0[ne] = cy; ex1[ne] = sx; ey1[ne] = sy; eimp[ne] = 1; ne++; }
	if (a <= 0) goto stroke;
	double ia = 1.0 / a; int fr = (int)(sh->fill[0] * ia * 255 + 0.5), fg = (int)(sh->fill[1] * ia * 255 + 0.5), fb = (int)(sh->fill[2] * ia * 255 + 0.5);
	if (fr > 255) fr = 255; if (fg > 255) fg = 255; if (fb > 255) fb = 255;
	for (int j = 0; j < ih; j++) for (int i = 0; i < iw; i++) {
		int hit = 0;
		for (int sj = 0; sj < 4; sj++) for (int si = 0; si < 4; si++) {
			double x = i + (si + 0.5) / 4, y = j + (sj + 0.5) / 4; int wn = 0;
			for (int e = 0; e < ne; e++) {
				double y0 = ey0[e], y1 = ey1[e];
				if ((y0 <= y && y1 > y) || (y1 <= y && y0 > y)) { double xc = ex0[e] + (y - y0) * (ex1[e] - ex0[e]) / (y1 - y0); if (xc > x) wn += y1 > y0 ? 1 : -1; }
			}
			if (sh->rule ? (wn & 1) : wn != 0) hit++;
		}
		if (hit) blend(win, bx + i, by + j, fr, fg, fb, (int)(a * op * hit / 16.0 * 255));
	}
stroke:
	if (sa > 0 && sh->lw > 0) {		/* the stroke: the coverage of a pixel is how far the centre is inside half the line width of the nearest real edge (round caps and joins for every style: butt/square caps and miter joins are approximated), one pixel of anti-aliasing */
		double hw = sh->lw / 2.0, isa = 1.0 / sa; int sr = (int)(sh->stroke[0] * isa * 255 + 0.5), sg = (int)(sh->stroke[1] * isa * 255 + 0.5), sb = (int)(sh->stroke[2] * isa * 255 + 0.5);
		if (sr > 255) sr = 255; if (sg > 255) sg = 255; if (sb > 255) sb = 255;
		for (int j = 0; j < ih; j++) for (int i = 0; i < iw; i++) {
			double px = i + 0.5, py = j + 0.5, best = 1e30;
			for (int e = 0; e < ne; e++) {
				if (eimp[e]) continue;
				double dx = ex1[e] - ex0[e], dy = ey1[e] - ey0[e], l2 = dx * dx + dy * dy, t = l2 > 0 ? ((px - ex0[e]) * dx + (py - ey0[e]) * dy) / l2 : 0, qx, qy, d;
				t = t < 0 ? 0 : t > 1 ? 1 : t; qx = ex0[e] + t * dx - px; qy = ey0[e] + t * dy - py; d = qx * qx + qy * qy;
				if (d < best) best = d;
			}
			if (best >= 1e29) continue;
			double cov = hw + 0.5 - sqrt(best); cov = cov < 0 ? 0 : cov > 1 ? 1 : cov;
			if (cov > 0) blend(win, bx + i, by + j, sr, sg, sb, (int)(sa * op * cov * 255));
		}
	}
}
/* One pixel of a premultiplied BGRA8 image shown smaller than it is: the mean of the source pixels under it (exact area weights; a footprint beyond 4 pixels is cut to 4 around its centre, to keep
 * the cost down), r, g, b, a in 0..1, colours premultiplied.  The compositor of the Mac minifies with mipmaps (trilinear): taking the nearest source pixel (what the loop below does) made the
 * 128 px icons of the Dock look jagged at 46 to 58 px. */
static void box_px(const img_t *im, int i, int j, int iw, int ih, double *r, double *g, double *b, double *a)
{
	double fx = (double)im->w / iw, fy = (double)im->h / ih, x0 = i * fx, x1 = x0 + fx, y0 = j * fy, y1 = y0 + fy, sr = 0, sg = 0, sb = 0, sa = 0, sw = 0;
	if (fx > 4) { double c = (x0 + x1) / 2; x0 = c - 2; x1 = c + 2; }
	if (fy > 4) { double c = (y0 + y1) / 2; y0 = c - 2; y1 = c + 2; }
	for (int y = (int)floor(y0); y < y1; y++) {
		double wy = fmin(y + 1, y1) - fmax(y, y0); if (wy <= 0) continue;
		int yy = y < 0 ? 0 : y >= im->h ? im->h - 1 : y;
		for (int x = (int)floor(x0); x < x1; x++) {
			double w = wy * (fmin(x + 1, x1) - fmax(x, x0)); if (w <= 0) continue;
			int xx = x < 0 ? 0 : x >= im->w ? im->w - 1 : x;
			const uint8_t *p = im->px + (size_t)yy * im->stride + (size_t)xx * 4;
			sb += w * p[0]; sg += w * p[1]; sr += w * p[2]; sa += w * p[3]; sw += w;
		}
	}
	if (sw <= 0) { *r = *g = *b = *a = 0; return; }
	*r = sr / sw / 255; *g = sg / sw / 255; *b = sb / sw / 255; *a = sa / sw / 255;
}
/* Trilinear filtering as the render server of the Mac does it for a layer whose minificationFilter is trilinear (the Dock's): a pyramid of 2 x 2 means of the premultiplied image, the level
 * chosen by the ratio source : shown (log2, the two levels around it blended), each level sampled bilinearly.  A box filter of the exact area (box_px) is sharper than that and left the
 * hard 1 pixel edges of the Dock's icons (Apple's art has no anti-aliasing at its edge) looking jagged.  Magnified, level 0 is sampled bilinearly. */
static void px_f(const img_t *im, int x, int y, float d[4])
{
	if (im->bpp == 8) { const uint16_t *q = (const uint16_t *)(im->px + (size_t)y * im->stride) + (size_t)x * 4; for (int k = 0; k < 4; k++) { float v = half(q[k]); d[k] = v != v ? 0 : v < 0 ? 0 : v > 1 ? 1 : v; } }
	else { const uint8_t *q = im->px + (size_t)y * im->stride + (size_t)x * 4; d[0] = q[2] / 255.f; d[1] = q[1] / 255.f; d[2] = q[0] / 255.f; d[3] = q[3] / 255.f; }
}
/* The contents colour of a layer as CA::OGL::render_contents_background and its shaders make it: the texture (read as (a, a, a, a) when contentsSwizzle is "AAAA"), times the colour of the Image, times
 * contentsMultiplyColor; all premultiplied.  AppKit tints a template image (black with an alpha) with "AAAA" and the tint as the multiply colour.  A new premultiplied BGRA8 image (the caller frees px),
 * or 0 when the contents are shown as they are (an A8 mask with neither keeps the painter's own rule). */
static int tint_image(const layer_t *l, const img_t *im, img_t *out)
{
	int own = l->has_tint && im->bpp != 1 && !(l->tint[0] == 1 && l->tint[1] == 1 && l->tint[2] == 1 && l->tint[3] == 1);
	if (!l->has_mult && !l->swz && !own) return 0;
	out->w = im->w; out->h = im->h; out->bpp = 4; out->stride = im->w * 4; out->px = malloc((size_t)out->stride * im->h);
	if (!out->px) return 0;
	float m[4] = { 1, 1, 1, 1 };
	if (l->has_tint) memcpy(m, l->tint, 16);
	if (l->has_mult) for (int k = 0; k < 4; k++) m[k] *= l->mult[k];
	for (int y = 0; y < im->h; y++) for (int x = 0; x < im->w; x++) {
		float c[4];
		if (im->bpp == 1) c[0] = c[1] = c[2] = c[3] = im->px[(size_t)y * im->stride + x] / 255.f;
		else if (im->bpp == 2) { const uint8_t *s = im->px + (size_t)y * im->stride + (size_t)x * 2; c[0] = c[1] = c[2] = s[0] / 255.f; c[3] = s[1] / 255.f; }
		else px_f(im, x, y, c);
		if (l->swz) c[0] = c[1] = c[2] = c[3];
		uint8_t *q = out->px + (size_t)y * out->stride + (size_t)x * 4;
		for (int k = 0; k < 4; k++) { float v = c[k] * m[k]; v = v > 0 ? (v < 1 ? v : 1) : 0; q[k == 3 ? 3 : 2 - k] = (uint8_t)(v * 255 + 0.5f); }
	}
	return 1;
}
typedef struct { int n, w[12], h[12]; float *p[12]; } mips_t;
static void mips_build(const img_t *im, mips_t *m, int levels)
{
	memset(m, 0, sizeof *m); if (levels > 12) levels = 12;
	m->w[0] = im->w; m->h[0] = im->h; m->p[0] = malloc((size_t)im->w * im->h * 4 * sizeof(float)); m->n = 1;
	if (!m->p[0]) { m->n = 0; return; }
	for (int y = 0; y < im->h; y++) for (int x = 0; x < im->w; x++) px_f(im, x, y, m->p[0] + ((size_t)y * im->w + x) * 4);
	for (int l = 1; l < levels; l++) {
		int pw = m->w[l - 1], ph = m->h[l - 1], w = (pw + 1) / 2, h = (ph + 1) / 2; if (pw < 2 && ph < 2) break;
		float *d = malloc((size_t)w * h * 4 * sizeof(float)); if (!d) break;
		for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
			float acc[4] = { 0, 0, 0, 0 }; int c = 0;
			for (int dy = 0; dy < 2; dy++) for (int dx = 0; dx < 2; dx++) { int sx = 2 * x + dx, sy = 2 * y + dy; if (sx >= pw || sy >= ph) continue; const float *q = m->p[l - 1] + ((size_t)sy * pw + sx) * 4; for (int k = 0; k < 4; k++) acc[k] += q[k]; c++; }
			for (int k = 0; k < 4; k++) d[((size_t)y * w + x) * 4 + k] = acc[k] / c;
		}
		m->w[l] = w; m->h[l] = h; m->p[l] = d; m->n = l + 1;
	}
}
static void mips_free(mips_t *m) { for (int l = 0; l < m->n; l++) free(m->p[l]); m->n = 0; }
static void mip_bilinear(const mips_t *m, int l, double u, double v, double out[4])
{
	int w = m->w[l], h = m->h[l]; double x = u * w - 0.5, y = v * h - 0.5; int x0 = (int)floor(x), y0 = (int)floor(y); double fx = x - x0, fy = y - y0;
	int xs[2] = { x0 < 0 ? 0 : x0 >= w ? w - 1 : x0, x0 + 1 < 0 ? 0 : x0 + 1 >= w ? w - 1 : x0 + 1 }, ys[2] = { y0 < 0 ? 0 : y0 >= h ? h - 1 : y0, y0 + 1 < 0 ? 0 : y0 + 1 >= h ? h - 1 : y0 + 1 };
	for (int k = 0; k < 4; k++) {
		const float *p = m->p[l]; double a = p[((size_t)ys[0] * w + xs[0]) * 4 + k] * (1 - fx) + p[((size_t)ys[0] * w + xs[1]) * 4 + k] * fx, b = p[((size_t)ys[1] * w + xs[0]) * 4 + k] * (1 - fx) + p[((size_t)ys[1] * w + xs[1]) * 4 + k] * fx;
		out[k] = a * (1 - fy) + b * fy;
	}
}
/* the pixel (i, j) of an image of w x h shown iw x ih, r g b a premultiplied, 0..1 */
static void mip_px(const mips_t *m, int i, int j, int iw, int ih, double out[4])
{
	double ratio = fmax((double)m->w[0] / iw, (double)m->h[0] / ih), lod = ratio > 1 ? log2(ratio) : 0, u = (i + 0.5) / iw, v = (j + 0.5) / ih; int l = (int)floor(lod);
	if (l > m->n - 2) l = m->n - 2; if (l < 0) l = 0; double t = lod - l; if (t > 1) t = 1;
	mip_bilinear(m, l, u, v, out);
	if (t > 0 && l + 1 < m->n) { double o2[4]; mip_bilinear(m, l + 1, u, v, o2); for (int k = 0; k < 4; k++) out[k] = out[k] * (1 - t) + o2[k] * t; }
}
/* Lanczos-3 minification, what the real Dock asks of the render server for its icon layers (read from the Mac VM with lldb: minificationFilter "lanczos", a 128 x 128 image shown 46 x 46):
 * separable, on the premultiplied image, the kernel stretched by the ratio source : shown; returns dw x dh x 4 floats (r g b a premultiplied, clamped to 0 <= colour <= alpha <= 1), or NULL. */
static double lz_kernel(double t) { t = fabs(t); if (t >= 3) return 0; if (t < 1e-9) return 1; double a = M_PI * t; return 3 * sin(a) * sin(a / 3) / (a * a); }
static float *lanczos_resize(const img_t *im, int dw, int dh)
{
	int sw = im->w, sh = im->h; float *src = malloc((size_t)sw * sh * 4 * sizeof(float)), *tmp = malloc((size_t)dw * sh * 4 * sizeof(float)), *out = malloc((size_t)dw * dh * 4 * sizeof(float));
	if (!src || !tmp || !out) { free(src); free(tmp); free(out); return NULL; }
	for (int y = 0; y < sh; y++) for (int x = 0; x < sw; x++) px_f(im, x, y, src + ((size_t)y * sw + x) * 4);
	double rx = (double)sw / dw, sx = rx > 1 ? rx : 1, ry = (double)sh / dh, sy = ry > 1 ? ry : 1;
	for (int y = 0; y < sh; y++) for (int i = 0; i < dw; i++) {
		double c = (i + 0.5) * rx, acc[4] = { 0, 0, 0, 0 }, wt = 0; int x0 = (int)floor(c - 3 * sx), x1 = (int)ceil(c + 3 * sx);
		for (int x = x0; x <= x1; x++) { double w = lz_kernel((x + 0.5 - c) / sx); if (w == 0) continue; int xx = x < 0 ? 0 : x >= sw ? sw - 1 : x; const float *q = src + ((size_t)y * sw + xx) * 4; for (int k = 0; k < 4; k++) acc[k] += w * q[k]; wt += w; }
		for (int k = 0; k < 4; k++) tmp[((size_t)y * dw + i) * 4 + k] = (float)(acc[k] / wt);
	}
	for (int j = 0; j < dh; j++) for (int i = 0; i < dw; i++) {
		double c = (j + 0.5) * ry, acc[4] = { 0, 0, 0, 0 }, wt = 0; int y0 = (int)floor(c - 3 * sy), y1 = (int)ceil(c + 3 * sy);
		for (int y = y0; y <= y1; y++) { double w = lz_kernel((y + 0.5 - c) / sy); if (w == 0) continue; int yy = y < 0 ? 0 : y >= sh ? sh - 1 : y; const float *q = tmp + ((size_t)yy * dw + i) * 4; for (int k = 0; k < 4; k++) acc[k] += w * q[k]; wt += w; }
		float *o = out + ((size_t)j * dw + i) * 4; double a = acc[3] / wt; a = a < 0 ? 0 : a > 1 ? 1 : a; o[3] = (float)a;
		for (int k = 0; k < 3; k++) { double v = acc[k] / wt; o[k] = (float)(v < 0 ? 0 : v > a ? a : v); }
	}
	free(src); free(tmp); return out;
}
static void paint_layer_f(ca_canvas *win, uint64_t id, double ox, double oy, double pbx, double pby, double op, int depth, int pflip, double ph);
static ca_host painted_host[16]; static int npainted_host;	/* see ca_painted_hosts */
/* The picture of each host as the hosted context left it: what differs at the end of the paint was drawn over it by the tree that hosts it (the window server of the Mac takes the unobscured shape of a
 * hosted layer from the render server, layers above it included: development/REMOTE-VIEWS.md) */
static uint8_t *host_snap[16]; static int host_split[16]; static const uint8_t *host_root_px;
int ca_painted_hosts(ca_host *out, int max) { int n = npainted_host < max ? npainted_host : max; memcpy(out, painted_host, (size_t)n * sizeof *out); return n; }
#define DEFER_MAX 64
typedef struct { uint64_t id; double ox, oy, pbx, pby, op; int depth, pflip; double ph; uint64_t flush; int done; } defer_t;
static defer_t defer_q[DEFER_MAX]; static int defer_n, defer_strict; static uint64_t defer_now;	/* sources of portals, drawn after the tree (see paint_layer_f) */
#define PORTAL_HIDES 0x1		/* CAPortalLayer.hidesSourceLayer: the source layer is not drawn where it is, only through the portal */
#define PORTAL_MATCH 0xc		/* matchesPosition | matchesTransform: the portal shows the source at the place and with the transform the source has (the portals of NSGlassEffectView: flags 0xd) */
#define PSRC_MAX 256
static uint64_t psrc_marked[PSRC_MAX]; static int npsrc_marked;
static int portal_gp(uint64_t id, int depth)		/* does the subtree have a layer with glass parameters (post-order, kept in subgp) */
{
	layer_t *l = find(id);
	if (!l || depth > 64) return 0;
	int g = l->gp != NULL;
	for (int i = 0; i < l->nsubs; i++) if (portal_gp(l->subs[i], depth + 1)) g = 1;
	l->subgp = g; return g;
}
/* The portals of the tree and what they show.  A source with hidesSourceLayer is never painted at its own place (CAPortalLayer): the portal paints it, at the place of the source when matchesPosition and
 * matchesTransform are set.  Here a portal is rendered where the picture is known: the portal of an NSGlassEffectView (hides + matches, within three levels of a layer with a glass backdrop) shows the contents
 * of the glass above the backdrop, so its source is queued and painted after the tree.  A matching portal with no glass near it shows the source at the source's own place, so the source is simply painted there.  The portals of NSScrollPocket that match position (the mask of the variable blur, flags 0x1d) take their source as a mask that this painter
 * does not use: the source stays out of the picture (drawn in place its black ShapeView was the block over the top of the sidebar).  The replays of the pocket (flags 0x1 / 0: they do not match the position and show the content
 * of the scroll view, under layers of opacity 0 while the pocket is idle) are left alone: Apple hides a source only while its portal is rendered, and this painter reads the opacity of those layers only from whole records. */
static void portal_scan(uint64_t id, layer_t **anc, int depth)
{
	layer_t *l = find(id);
	if (!l || depth > 64) return;
	if (l->cls == 'P' && l->portal_src && (l->portal_fl & (PORTAL_HIDES | PORTAL_MATCH)) == (PORTAL_HIDES | PORTAL_MATCH) && npsrc_marked < PSRC_MAX) {
		int near_gp = 0; for (int k = 0; k < 3; k++) if (anc[k] && anc[k]->subgp) near_gp = 1;
		layer_t *ps = find(l->portal_src);
		if (getenv("CA_PORTAL_DEBUG")) fprintf(stderr, "portal_scan: portal %llx fl %#x src %llx found %d near_gp %d\n", (unsigned long long)id, l->portal_fl, (unsigned long long)l->portal_src, ps != NULL, near_gp);
		if (ps && (near_gp || (l->portal_fl & 0x10))) { ps->portal_hidden = 1; if (near_gp && !(l->portal_fl & 0x10)) { ps->portal_defer = 1; ps->portal_flush = 0; for (int k = 0; k < 3 && !ps->portal_flush; k++) if (anc[k] && anc[k]->subgp) ps->portal_flush = anc[k]->id; } psrc_marked[npsrc_marked++] = l->portal_src; } }
	layer_t *na[3] = { l, anc[0], anc[1] };
	for (int i = 0; i < l->nsubs; i++) portal_scan(l->subs[i], na, depth + 1);
}
static void paint_layer(ca_canvas *win, uint64_t id, double ox, double oy, double pbx, double pby, double op, int depth) { paint_layer_f(win, id, ox, oy, pbx, pby, op, depth, 0, 0); }
static uint8_t *split_under; static int split_ustride, split_done;	/* ca_paint_root_split: the canvas so far moves there at the first glass backdrop */
/* The flags of a layer, the word at pod offset 8 (unk[2]): the names come from CA::Render::Layer::show (decompiled; it tests the bits of the qword at +0x28 of the layer, the high half is this word): bit 0x28
 * (0x100) masksToBounds, 0x2a (0x400) hidden, 0x2b (0x800) geometryFlipped, 0x30 / 0x32 / 0x33 contentsDither false / contentsAlignsToPixels / contentsOpaque (high word bits 16, 18, 19). */
#define CA_MASKS_TO_BOUNDS 0x100
#define CA_HIDDEN 0x400
#define CA_FLIPPED 0x800
/* The y (from the bottom of the parent, in the parent's frame) of a child whose frame is fy (measured from the top, down) in a parent of height ph whose bounds origin is pby: the child's top is fy - pby below the
 * parent's top (a point of the parent's space is at the parent's frame origin + the point - the parent's bounds origin, here along y downwards: AppKit's scroll views put their clip view's bounds origin at
 * -28 or so for the table header, and the document view then sits that far below the top of the clip view). */
/* a source of a portal: painted by itself at the place it had in the tree (defer_now names it: it is not queued again), where a layer of opacity 0 hides its sublayers (strict: the painter's usual rule hands the
 * parent's opacity on, which showed the black shape of the scroll pockets' PocketMask under its invisible parent) */
static void paint_deferred(ca_canvas *win, defer_t d)
{
	uint64_t sn = defer_now; int ss = defer_strict;
	defer_now = d.id; defer_strict = 1; paint_layer_f(win, d.id, d.ox, d.oy, d.pbx, d.pby, d.op, d.depth, d.pflip, d.ph);
	defer_now = sn; defer_strict = ss;
}
/* ---- NSScrollPocket: the soft edge of macOS 26 (Finder scroll views under the toolbar and at the top of the sidebar) -------------------------------------------------------------------------
 * AppKit puts, over the scroll view, a CABackdropLayer "PocketBlur" (filter variableBlur, inputSourceSublayerName = its sublayer, a CAPortalLayer of the layer "PocketMask" whose colorMatrix is alpha' = 1.25 alpha - 0.25)
 * and a "LuminanceAdjustment" layer (BackgroundReplay opacity 0.85, destIn the same mask).  "PocketMask" is a view whose BlurContainer carries a gaussianBlur filter (inputRadius 20 in the toolbar's pocket, 15 in the sidebar's)
 * over a black ShapeView that covers the upper part of the mask: the blurred rectangle is the gradient (1 at the top, 0 at the bottom, the same width of the layer).  Measured on the Mac (macOS 26.7.2, Finder icon view
 * under the toolbar, Dark, 23 frames of a slow scroll; docs/development/FINDER-PIXEL-DIFF.md "Scroll pocket"): a white icon under the toolbar keeps 1 - 0.86 * Phi((45 - y) / 13.5) of its brightness (y = rows below the top of the window:
 * half way at the middle of the toolbar's lower half, 0.14 left at the top; the replay covers 0.85 of it with the background of the window) and its vertical edges are 0.8 px wide below y = 53 (sharp), 6.2 px (10-90 %) at y = 30: a blur whose
 * radius grows with the mask (sigma 2.4 px at most, sqrt of the sharpened mask).  The gaussianBlur radius 15 of the pocket gives sigma 13.5 in the fit: sigma = 0.9 radius. */
static uint64_t force_op1;	/* the source of a portal is shown with its own opacity ignored (the portal does not match the opacity): the layer whose mask is being painted */
static void layer_frame(layer_t *l, double *fx, double *fy)
{
	double ax = (l->unk[3] >> 24) & 1 ? 0.0 : 0.5, ay = ax;
	if (l->has_anc && !((l->unk[3] >> 24) & 1)) { ax = l->anc[0]; ay = l->anc[1]; }
	*fx = l->dd[0] - ax * l->w; *fy = l->dd[1] - ay * l->h;
}
/* separable gaussian of an interleaved float picture a[h][w][ch] (sigma in pixels); norm: the weights are normalised inside the picture (the edge pixels repeat: inputNormalizeEdges), else the outside is transparent */
static void gauss_f(float *a, int w, int h, int ch, double sg, int norm)
{
	if (sg < 0.05 || w < 1 || h < 1) return;
	int rad = (int)ceil(sg * 3.0); if (rad < 1) rad = 1;
	float *k = malloc((size_t)(2 * rad + 1) * sizeof *k), *t = malloc((size_t)w * h * ch * sizeof *t);
	if (!k || !t) { free(k); free(t); return; }
	double sum = 0; for (int i = -rad; i <= rad; i++) { k[i + rad] = (float)exp(-0.5 * i * i / (sg * sg)); sum += k[i + rad]; }
	for (int i = 0; i < 2 * rad + 1; i++) k[i] = (float)(k[i] / sum);
	for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) for (int c = 0; c < ch; c++) {
		double v = 0, ws = 0;
		for (int i = -rad; i <= rad; i++) { int xx = x + i; if (xx < 0 || xx >= w) continue; v += k[i + rad] * a[((size_t)y * w + xx) * ch + c]; ws += k[i + rad]; }
		t[((size_t)y * w + x) * ch + c] = (float)(norm && ws > 0 ? v / ws : v);
	}
	for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) for (int c = 0; c < ch; c++) {
		double v = 0, ws = 0;
		for (int i = -rad; i <= rad; i++) { int yy = y + i; if (yy < 0 || yy >= h) continue; v += k[i + rad] * t[((size_t)yy * w + x) * ch + c]; ws += k[i + rad]; }
		a[((size_t)y * w + x) * ch + c] = (float)(norm && ws > 0 ? v / ws : v);
	}
	free(k); free(t);
}
/* the layers with a gaussianBlur filter (not the backdrops: their blur feeds the glass): the sublayers are painted into a picture of their own, blurred and put over the canvas */
static void blur_sublayers(ca_canvas *win, layer_t *l, double x, double y, int bx, int by, int iw, int ih, double op2, int depth, int pflip)
{
	double sg = l->gblur * 0.9; int pad = (int)ceil(sg * 3.0) + 1, tw = iw + 2 * pad, th = ih + 2 * pad;
	if (tw * th > 4000000 || tw < 1 || th < 1) return;
	uint8_t *px = calloc((size_t)tw * th, 4); float *f = malloc((size_t)tw * th * 4 * sizeof *f);
	if (!px || !f) { free(px); free(f); return; }
	ca_canvas tc = { px, tw, th, tw * 4, 0, 0, 0, 0, 0, 0 };
	(void)x; (void)y;
	for (int i = 0; i < l->nsubs; i++) paint_layer_f(&tc, l->subs[i], pad, pad, l->dd[2], l->dd[3], 1.0, depth + 1, (depth > 0 && pflip) != ((l->unk[2] & CA_FLIPPED) != 0), l->h);
	for (size_t i = 0; i < (size_t)tw * th * 4; i++) f[i] = px[i] / 255.0f;
	gauss_f(f, tw, th, 4, sg, 0);
	for (int j = 0; j < th; j++) for (int i = 0; i < tw; i++) { const float *q = f + ((size_t)j * tw + i) * 4; blend_pm(win, bx - pad + i, by - pad + j, q[2] * op2, q[1] * op2, q[0] * op2, q[3] * op2); }
	free(px); free(f);
}
/* The mask of a variableBlur backdrop that has a portal sublayer: the source of the portal painted into an alpha picture iw x ih (source at the origin).  Returns the alpha (0..1) in m, and the portal's colour matrix applied in ms. */
static int pocket_mask(layer_t *bl, int iw, int ih, float *m, float *ms)
{
	layer_t *pl = NULL, *src = NULL;
	for (int i = 0; i < bl->nsubs && !src; i++) { layer_t *c = find(bl->subs[i]); if (c && c->cls == 'P' && c->portal_src && (src = find(c->portal_src))) pl = c; }
	if (!src) return 0;
	uint8_t *px = calloc((size_t)iw * ih, 4); if (!px) return 0;
	ca_canvas tc = { px, iw, ih, iw * 4, 0, 0, 0, 0, 0, 0 };
	double fx, fy; layer_frame(src, &fx, &fy);
	uint64_t sf = force_op1, sd = defer_now; force_op1 = src->id; defer_now = src->id;
	paint_layer_f(&tc, src->id, -fx, -fy, 0, 0, 1.0, 1, 0, 0);
	force_op1 = sf; defer_now = sd;
	for (int i = 0; i < iw * ih; i++) {
		float a = px[i * 4 + 3] / 255.0f; m[i] = a;
		float v = pl->has_cmat ? pl->cmat[18] * a + pl->cmat[19] : a; ms[i] = v < 0 ? 0 : v > 1 ? 1 : v;
	}
	free(px); return 1;
}
/* The picture behind the scroll view (BackgroundReplay of the pocket's LuminanceAdjustment: what is behind the scroll view, not its content): the canvas as it was before the scroll view's sublayers were painted */
static uint8_t *pocket_bgpx; static int pocket_bgx, pocket_bgy, pocket_bgw, pocket_bgh;
static int has_pocket(layer_t *l)		/* a child that has a variableBlur backdrop with a portal in it: NSScrollPocket */
{
	for (int i = 0; i < l->nsubs; i++) { layer_t *c = find(l->subs[i]); if (!c) continue;
		for (int k = 0; k < c->nsubs; k++) { layer_t *d = find(c->subs[k]); if (!d || !d->vblur || d->cls != 'B') continue;
			for (int j = 0; j < d->nsubs; j++) { layer_t *p = find(d->subs[j]); if (p && p->cls == 'P' && p->portal_src) return 1; } } }
	return 0;
}
/* What the pocket does to the canvas under it (premultiplied BGRA): the content is blurred with a radius that follows the sharpened mask and covered with the window's background (0.72 times the mask: two replays of opacity 0.85 in a row, measured) */
static void pocket_effect(ca_canvas *win, layer_t *bl, int bx, int by, int iw, int ih, double op)
{
	int x0 = bx < 0 ? 0 : bx, y0 = by < 0 ? 0 : by, x1 = bx + iw > win->w ? win->w : bx + iw, y1 = by + ih > win->h ? win->h : by + ih;
	if (win->clip) { if (x0 < win->cx0) x0 = win->cx0; if (y0 < win->cy0) y0 = win->cy0; if (x1 > win->cx1) x1 = win->cx1; if (y1 > win->cy1) y1 = win->cy1; }
	int w = x1 - x0, h = y1 - y0;
	if (w < 1 || h < 1 || iw * ih > 4000000) return;
	float *m = malloc((size_t)iw * ih * sizeof *m), *ms = malloc((size_t)iw * ih * sizeof *ms);
	if (!m || !ms || !pocket_mask(bl, iw, ih, m, ms)) { free(m); free(ms); return; }
	double smax = 2.6 * (bl->vbr > 0 ? bl->vbr : 1.0);
	enum { NL = 5 };
	float *lv[NL]; size_t n = (size_t)w * h * 4; int ok = 1;
	for (int k = 0; k < NL; k++) lv[k] = NULL;
	for (int k = 0; k < NL && ok; k++) {
		lv[k] = malloc(n * sizeof(float)); if (!lv[k]) { ok = 0; break; }
		for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) { const uint8_t *p = win->px + (size_t)(y0 + j) * win->stride + (size_t)(x0 + i) * 4; float *q = lv[k] + ((size_t)j * w + i) * 4; for (int c = 0; c < 4; c++) q[c] = p[c] / 255.0f; }
		if (k > 0) gauss_f(lv[k], w, h, 4, smax * k / (NL - 1), 1);
	}
	if (ok) for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) {
		size_t mi = (size_t)(y0 - by + j) * iw + (x0 - bx + i);
		double t = sqrt(ms[mi] * op) * (NL - 1); int k0 = (int)t; if (k0 >= NL - 1) k0 = NL - 2; double u = t - k0;
		const float *a = lv[k0] + ((size_t)j * w + i) * 4, *b = lv[k0 + 1] + ((size_t)j * w + i) * 4;
		double kc = 0.72 * m[mi] * op; if (kc > 1) kc = 1;
		uint8_t *p = win->px + (size_t)(y0 + j) * win->stride + (size_t)(x0 + i) * 4;
		const uint8_t *bgp = NULL; { int bx_ = x0 + i - pocket_bgx, by_ = y0 + j - pocket_bgy; if (pocket_bgpx && bx_ >= 0 && by_ >= 0 && bx_ < pocket_bgw && by_ < pocket_bgh) bgp = pocket_bgpx + ((size_t)by_ * pocket_bgw + bx_) * 4; }
		for (int c = 0; c < 4; c++) { double v = ((a[c] + (b[c] - a[c]) * u) * (1.0 - kc) + (bgp ? bgp[c] / 255.0 * kc : 0.0)) * 255.0 + 0.5; p[c] = (uint8_t)(v > 255 ? 255 : v < 0 ? 0 : v); }
	}
	for (int k = 0; k < NL; k++) free(lv[k]);
	free(m); free(ms);
}
static double flipped_y(double ph, double fy, double pby, double h) { return ph - (fy - pby + h); }
/* pflip, ph: the parent has geometryFlipped (bit 0x800 of the word at pod offset 8: NSHostingView's backing layer has it, its children measure y from the top) and this height */
static void host_snapshot(const ca_canvas *win, int n)
{
	ca_host *h = &painted_host[n];
	/* clipped by a masksToBounds layer, outside the canvas, or painted into a picture of its own (a blur): not what the hosted context drew */
	if (win->px != host_root_px || h->w <= 0 || h->h <= 0 || h->x < 0 || h->y < 0 || h->x + h->w > win->w || h->y + h->h > win->h || (win->clip && (h->x < win->cx0 || h->y < win->cy0 || h->x + h->w > win->cx1 || h->y + h->h > win->cy1))) { h->covered = 1; return; }
	if (!(host_snap[n] = malloc((size_t)h->w * h->h * 4))) { h->covered = 1; return; }
	for (int y = 0; y < h->h; y++) memcpy(host_snap[n] + (size_t)y * h->w * 4, win->px + (size_t)(h->y + y) * win->stride + (size_t)h->x * 4, (size_t)h->w * 4);
	host_split[n] = split_done;
}
static void host_compare(const ca_canvas *win)
{
	for (int n = 0; n < npainted_host; n++) {
		ca_host *h = &painted_host[n];
		if (!host_snap[n]) continue;
		int moved = split_under && split_done && !host_split[n];	/* the canvas moved under a glass backdrop after the host was drawn: nothing may have been drawn above it since */
		for (int y = 0; y < h->h && !h->covered; y++) {
			const uint8_t *was = host_snap[n] + (size_t)y * h->w * 4, *now = win->px + (size_t)(h->y + y) * win->stride + (size_t)h->x * 4;
			if (!moved) h->covered = memcmp(was, now, (size_t)h->w * 4) != 0;
			else {
				h->covered = memcmp(was, split_under + (size_t)(h->y + y) * split_ustride + (size_t)h->x * 4, (size_t)h->w * 4) != 0;
				for (int x = 0; x < h->w && !h->covered; x++) h->covered = now[x * 4 + 3] != 0;
			}
		}
		free(host_snap[n]); host_snap[n] = NULL;
	}
}
/* masksToBounds with a cornerRadius: what the layer and its sublayers draw is also cut at the rounded corners (Calculator's content view: a fill through drawRect, cornerRadius 26, masksToBounds; rounded
 * on the Mac).  The four corner squares of the canvas are copied before the layer is painted and mixed back after it by the coverage of the corner circle. */
typedef struct { uint8_t *px; int x, y, w, h, r; } corner_save;
static void corners_save(const ca_canvas *win, corner_save *s, int x, int y, int w, int h, double cr)
{
	s->px = NULL; s->r = (int)ceil(cr); s->x = x; s->y = y; s->w = w; s->h = h;
	if (s->r < 1 || !(s->px = calloc((size_t)s->r * s->r * 4, 4))) return;
	for (int c = 0; c < 4; c++) for (int j = 0; j < s->r; j++) for (int i = 0; i < s->r; i++) {
		int X = c & 1 ? x + w - 1 - i : x + i, Y = c & 2 ? y + h - 1 - j : y + j;
		if (X >= 0 && Y >= 0 && X < win->w && Y < win->h) memcpy(s->px + ((size_t)c * s->r * s->r + (size_t)j * s->r + i) * 4, win->px + (size_t)Y * win->stride + (size_t)X * 4, 4);
	}
}
static void corners_restore(ca_canvas *win, corner_save *s, double cr)
{
	if (!s->px) return;
	for (int c = 0; c < 4; c++) for (int j = 0; j < s->r; j++) for (int i = 0; i < s->r; i++) {
		int X = c & 1 ? s->x + s->w - 1 - i : s->x + i, Y = c & 2 ? s->y + s->h - 1 - j : s->y + j;
		if (X < 0 || Y < 0 || X >= win->w || Y >= win->h) continue;
		double dx = cr - (i + 0.5), dy = cr - (j + 0.5), cov = 1.0;
		if (dx > 0 && dy > 0) { cov = cr - __builtin_sqrt(dx * dx + dy * dy) + 0.5; cov = cov < 0 ? 0 : cov > 1 ? 1 : cov; }
		if (cov >= 1) continue;
		const uint8_t *b = s->px + ((size_t)c * s->r * s->r + (size_t)j * s->r + i) * 4; uint8_t *a = win->px + (size_t)Y * win->stride + (size_t)X * 4;
		for (int k = 0; k < 4; k++) a[k] = (uint8_t)(a[k] * cov + b[k] * (1 - cov) + 0.5);
	}
	free(s->px); s->px = NULL;
}
static void paint_layer_f(ca_canvas *win, uint64_t id, double ox, double oy, double pbx, double pby, double op, int depth, int pflip, double ph)
{
	layer_t *l = find(id);
	int H = win->h;
	if (!l || depth > 64) return;
	int defer_base = defer_n;
	if (depth == 0 && defer_n == 0) {	/* the chameleon colour of this paint: from the window server, or CA_CHAMELEON=r,g,b (0..255) in the offline tools */
		const char *ce = getenv("CA_CHAMELEON"); int r8, g8, b8;
		if (ce && sscanf(ce, "%d,%d,%d", &r8, &g8, &b8) == 3) { cham_rgb[0] = r8 / 255.0f; cham_rgb[1] = g8 / 255.0f; cham_rgb[2] = b8 / 255.0f; cham_have = 1; }
		else cham_have = cham_src ? cham_src(cham_rgb) : 0;
	}
	if (depth == 0 && defer_n == 0) {		/* the portals of the tree are looked at again at every root: what they hide and what is painted after the tree.  On by default; the file /tmp/ca-nodefer (a debugging aid) switches it off */
		for (int k = 0; k < npsrc_marked; k++) { layer_t *pl = find(psrc_marked[k]); if (pl) pl->portal_hidden = pl->portal_defer = 0; }
		npsrc_marked = 0;
		if (access("/tmp/ca-nodefer", F_OK) != 0) { portal_gp(id, 0); layer_t *na0[3] = { NULL, NULL, NULL }; portal_scan(id, na0, 0); }
	}
	if (l->portal_hidden && id != defer_now && depth > 0) {	/* the source of a CAPortalLayer with hidesSourceLayer is not drawn where it is.  The portal of NSGlassEffectView shows it above the glass backdrop: it is drawn after the whole tree, above the glass (left in its place it went under the glass and was blurred with the backdrop: the text of the floating sidebar); the sources of the other portals are not drawn at all (see portal_scan) */
		if (l->portal_defer && defer_n < DEFER_MAX) defer_q[defer_n++] = (defer_t){ id, ox, oy, pbx, pby, op, depth, pflip, ph, l->portal_flush, 0 };
		return; }
	if (l->destout) return;		/* see layer_t.destout */
	if ((l->unk[2] & CA_HIDDEN) && id != force_op1) return;		/* a hidden layer and its sublayers are not drawn (AppKit hides the overlay scrollers' knob slot, the knob of a slider that is not tracked ...) */
	{ static const char *cw; static int cwi = -2; if (cwi == -2) { cw = getenv("CA_TREE_CANVAS"); cwi = cw ? atoi(cw) : -1; }	/* CA_TREE_CANVAS=W: the geometry of the trees painted on a canvas W wide; the file /tmp/ca-tree-canvas (a width, read again at every root) does the same without a restart of the window server */
	  if (depth == 0 && !cw) { FILE *tf = fopen("/tmp/ca-tree-canvas", "r"); int v = 0; if (tf) { if (fscanf(tf, "%d", &v) != 1) v = 0; fclose(tf); } cwi = v > 0 ? v : -1; }
	  if (cwi > 0 && win->w == cwi) fprintf(stderr, "ca_tree: d%d %llx pos %g,%g bounds %g,%g %gx%g anchor %d words %08x %08x %08x %08x %08x pflip %d ph %g canvas %dx%d nsubs %d img %d\n", depth, (unsigned long long)id, l->dd[0], l->dd[1], l->dd[2], l->dd[3], l->w, l->h, l->has_anc, l->unk[0], l->unk[1], l->unk[2], l->unk[3], l->unk[4], pflip, ph, win->w, win->h, l->nsubs, l->img != 0); }
	if (split_under && !split_done && l->gp) {	/* the glass of this backdrop reads what was drawn before it (CABackdropLayer): that is below the glass, the rest above */
		for (int y = 0; y < win->h; y++) { memcpy(split_under + (size_t)y * split_ustride, win->px + (size_t)y * win->stride, (size_t)win->w * 4); memset(win->px + (size_t)y * win->stride, 0, (size_t)win->w * 4); }
		split_done = 1;
	}
	if (getenv("CA_PAINT_DEBUG") && l->nsubs >= 0)	fprintf(stderr, "ca_scene: tree depth %d layer %llx d=%g %g %g %g %g %g unk=%08x %08x %08x %08x %08x nsubs %d cls %c col %g %g %g %g %g any %d cr %g img %d\n", depth, (unsigned long long)id, l->dd[0], l->dd[1], l->dd[2], l->dd[3], l->dd[4], l->dd[5], l->unk[0], l->unk[1], l->unk[2], l->unk[3], l->unk[4], l->nsubs, l->cls ? l->cls : '-', l->col[0], l->col[1], l->col[2], l->col[3], l->col[4], l->any_col, l->cr, l->img != 0);
	if (getenv("CA_PAINT_DEBUG") && depth <= 1) fprintf(stderr, "ca_scene: paint depth %d id %llx at %.1f,%.1f size %.1fx%.1f parent origin %.1f,%.1f nsubs %d\n", depth, (unsigned long long)id, l->px_, l->py_, l->w, l->h, ox, oy, l->nsubs);
	/* the bit 0x01000000 of the fourth flag word says the anchor point is zero; it wins over the extension block's anchor (Spotlight's glass backdrop and SDF layer keep the bit while a later commit
	 * writes 0.5 0.5 into their extension: taken as the anchor, the capsule's glass went 640 x 56 up and left of its window) */
	double ax = (l->unk[3] >> 24) & 1 ? 0.0 : 0.5, ay = ax; if (l->has_anc && !((l->unk[3] >> 24) & 1)) { ax = l->anc[0]; ay = l->anc[1]; } double fx = l->dd[0] - ax * l->w, fy = l->dd[1] - ay * l->h;	/* the frame of the layer in its parent: position - anchor * size (its own bounds origin moves its sublayers, not itself) */
	if (pflip && depth > 0) fy = flipped_y(ph, fy, pby, l->h);
	double x = depth == 0 ? 0 : ox + fx - pbx, y = depth == 0 ? 0 : oy + fy - (pflip ? 0 : pby), o = id == force_op1 ? 1.0 : (l->unk[0] & 0xff) / 255.0, a = l->any_col ? l->col[3] : 0.0;	/* measured against the layer tree of the same window on the Mac (SwiftUI/tests/hello, TREE lines): the opacity is the byte at pod + 0x14 (0xff = 1.0; 0x1a = the CAChameleonLayer's 0.1), the colour floats are the background colour PREMULTIPLIED (white at alpha 0.098 is 0.098 0.098 0.098 0.098) and the fifth float is not the opacity (it is 0 for translucent fills, 1 for opaque ones) */
	double op2 = op * (o > 0 ? (o > 1 ? 1 : o) : 0);
	int saved_pl = win->plusl; if (l->plusl) win->plusl = 1;
	int saved_clip = win->clip, scx0 = win->cx0, scy0 = win->cy0, scx1 = win->cx1, scy1 = win->cy1;
	if ((l->unk[2] & CA_MASKS_TO_BOUNDS) && depth > 0 && l->w > 0 && l->h > 0) {		/* masksToBounds: what this layer and its sublayers draw is cut at its bounds (a scroll view's clip view: the rows scrolled out of view) */
		int x0 = (int)floor(x), y0 = (int)floor(H - (y + l->h)), x1 = (int)ceil(x + l->w), y1 = (int)ceil(H - y);
		if (win->clip) { if (x0 < win->cx0) x0 = win->cx0; if (y0 < win->cy0) y0 = win->cy0; if (x1 > win->cx1) x1 = win->cx1; if (y1 > win->cy1) y1 = win->cy1; }
		win->clip = 1; win->cx0 = x0; win->cy0 = y0; win->cx1 = x1; win->cy1 = y1;
	}
	corner_save corners = { 0 }; double mcr = 0;
	if ((l->unk[2] & CA_MASKS_TO_BOUNDS) && depth > 0 && l->w > 0 && l->h > 0 && l->cr > 0.5) {
		mcr = l->cr; if (mcr > l->w / 2) mcr = l->w / 2; if (mcr > l->h / 2) mcr = l->h / 2;
		corners_save(win, &corners, (int)x, (int)(H - (y + l->h)), (int)l->w, (int)l->h, mcr);
	}
	/* Contents at their natural size on a layer without one: RenderBox's surface layers have bounds 0 x 0 (on the Mac too), a corner contentsGravity and a
	 * contentsRect that picks their piece of the surface.  contentsGravity is bits 12..15 of the second flag word (center 0, top 1, bottom 2, left 3, right 4,
	 * topLeft 5, topRight 6, bottomLeft 7, bottomRight 8, resize 9: compared with the layer tree of the same program on the Mac).  "bottom" is the smaller y of the
	 * layer's own coordinates: seen as the top where those are flipped.  contentsScale is not read yet (taken as 1). */
	if ((l->w <= 0 || l->h <= 0) && op2 > 0) {
		img_t *zi = l->img ? getimg(l->img) : NULL; int grav = (l->unk[1] >> 12) & 0xf;
		if (zi && zi->px && (zi->bpp == 4 || zi->bpp == 8) && grav <= 8) {
			double c0 = l->has_crect ? l->crect[0] : 0, c1 = l->has_crect ? l->crect[1] : 0, c2 = l->has_crect ? l->crect[2] : 1, c3 = l->has_crect ? l->crect[3] : 1;
			int sx0 = (int)lround(c0 * zi->w), sy0 = (int)lround(c1 * zi->h), nw = (int)lround(c2 * zi->w) - sx0, nh = (int)lround(c3 * zi->h) - sy0;
			int flipped = (depth > 0 && pflip) != ((l->unk[2] & CA_FLIPPED) != 0), lf = grav == 3 || grav == 5 || grav == 7, rt = grav == 4 || grav == 6 || grav == 8;
			int miny = grav == 2 || grav == 7 || grav == 8, maxy = grav == 1 || grav == 5 || grav == 6;
			int bx = (int)x - (lf ? 0 : rt ? nw : nw / 2), by = (int)(H - y) - (miny ? (flipped ? 0 : nh) : maxy ? (flipped ? nh : 0) : nh / 2);
			if (getenv("CA_PAINT_DEBUG")) fprintf(stderr, "ca_scene: natural size contents of layer %llx: %dx%d at %d,%d from %d,%d of %dx%d, gravity %d flipped %d\n", (unsigned long long)id, nw, nh, bx, by, sx0, sy0, zi->w, zi->h, grav, flipped);
			if (sx0 >= 0 && sy0 >= 0 && nw > 0 && nh > 0 && sx0 + nw <= zi->w && sy0 + nh <= zi->h)
				for (int j = 0; j < nh; j++) for (int i = 0; i < nw; i++) {
					const uint8_t *q = zi->px + (size_t)(sy0 + j) * zi->stride + (size_t)(sx0 + i) * zi->bpp;	/* a surface's pixels are premultiplied */
					if (zi->bpp == 8) { const uint16_t *f = (const uint16_t *)q; blend_pm(win, bx + i, by + j, half(f[0]) * op2, half(f[1]) * op2, half(f[2]) * op2, half(f[3]) * op2); }
					else blend_pm(win, bx + i, by + j, q[2] / 255.0 * op2, q[1] / 255.0 * op2, q[0] / 255.0 * op2, q[3] / 255.0 * op2);
				}
		}
	}
	if (l->w > 0 && l->h > 0 && op2 > 0) {
		int bx = (int)x, by = (int)(H - (y + l->h)), iw = (int)l->w, ih = (int)l->h;
		if (l->has_sh && (l->unk[0] >> 8 & 0xff) && a > 0) {	/* the shadow: the layer's rectangle blurred (gaussian, sigma = radius / 2), black, drawn under the layer, before its fill */
			double sg = l->shrad > 0.5 ? l->shrad / 2.0 : 0.5, so = ((l->unk[0] >> 8) & 0xff) / 255.0 * a * op2; int m = (int)(sg * 3 + 1);
			for (int j = -m; j < ih + m; j++) for (int i = -m; i < iw + m; i++) {
				double cx_ = i + 0.5 - l->shoff[0], cy_ = j + 0.5 - l->shoff[1];
				double ax = 0.5 * (erf((cx_ - 0) / (sg * 1.41421356)) - erf((cx_ - iw) / (sg * 1.41421356)));
				double ay = 0.5 * (erf((cy_ - 0) / (sg * 1.41421356)) - erf((cy_ - ih) / (sg * 1.41421356)));
				int al = (int)(so * ax * ay * 255); if (al > 0) blend(win, bx + i, by + j, 0, 0, 0, al);
			}
		}
		if (l->cls == 'C') cham_seen = 1;
		int cham_pic = l->cls == 'C' && access("/tmp/ca-cham-picture", F_OK) == 0;
		if (cham_pic && cham_have) {	/* the colour of the desktop picture itself (glass/glassfit; a debugging aid: touch /tmp/ca-cham-picture): on the VM the picture's mean gives Dark 40 / 40 / 41, the Mac 42 / 41 / 42, pixel's neutral level below 42 / 42 / 42.  CAChameleonLayer ('desktop tint' of NSVisualEffectView's materials): CA::OGL::render_subclass(ChameleonLayer) draws a solid background of the render context's chameleon colour (CARenderContextSetChameleonColor: the window server's tint of the desktop picture behind the window) at the layer's opacity, and nothing while the context has none.  Measured on the Mac (Dark, fill 0.1176 + tint at opacity 0.1 over the clouds picture): window background 42 / 41 / 42 = 30 + 0.1 * (the picture's mean 151 / 150 / 154 - 30) */
			int fr = (int)(cham_rgb[0] * 255 + 0.5), fg = (int)(cham_rgb[1] * 255 + 0.5), fb = (int)(cham_rgb[2] * 255 + 0.5), fa = (int)(op2 * 255 + 0.5);
			for (int j = 0; j < ih; j++) for (int i = 0; i < iw; i++) blend(win, bx + i, by + j, fr, fg, fb, fa);
		}
		else if ((l->cls == 'C' && !cham_pic) || (a <= 0 && !l->any_col && !l->vcm && !l->plusl && !l->img && !l->cls && l->nsubs <= 0 && o > 0.04 && o < 0.11 && iw >= 100 && ih >= 40)) {	/* the default: pixel's neutral lift, for a decoded chameleon layer and for one recognised by its shape */
			/* CAChameleonLayer ("desktop tint" of the window material: opacity 0.1, 0.05 in the sidebar and toolbar).  Its colour has alpha 0, so the premultiplied record is all zero: it is recognised as a large leaf with an opacity of 0.05..0.1 and neither colour nor contents.  The render server tints it with the desktop picture; the Mac's
			 * result is a neutral lift: the Dark window fill 30 shows as (42, 41, 42) everywhere (content, toolbar, status strip, list stripes 40 -> 52), the picture's mean level 0.47 at opacity 0.1 (pixel pass, Mac VM 26.7.2). */
			double t = 0.47 * op2;
			for (int j = 0; j < ih; j++) for (int i = 0; i < iw; i++) blend_pm(win, bx + i, by + j, t, t, t, 0);
		}
		if (a > 0) {
			double cr = isnan(l->cr) ? (l->w < l->h ? l->w : l->h) / 2.0 : l->cr > 0 ? l->cr : 0, hm = (l->w < l->h ? l->w : l->h) / 2.0;	/* cornerRadius: the fill is a rounded rectangle (the radius is at most half the short side; NaN, as the legacy scroller knob has it, is a capsule) */
			if (cr > hm) cr = hm;
			for (int j = 0; j < ih; j++) for (int i = 0; i < iw; i++) {
				double cov = 1.0;
				if (cr > 0.5) {		/* distance of the pixel centre from the corner circle: a one pixel wide edge */
					double px_ = i + 0.5, py_ = j + 0.5, cx_ = px_ < cr ? cr : (px_ > iw - cr ? iw - cr : px_), cy_ = py_ < cr ? cr : (py_ > ih - cr ? ih - cr : py_);
					double dx_ = px_ - cx_, dy_ = py_ - cy_, d_ = dx_ * dx_ + dy_ * dy_;
					if (d_ > 0) { double dist = __builtin_sqrt(d_) - cr + 0.5; cov = dist <= 0 ? 1.0 : (dist >= 1 ? 0.0 : 1.0 - dist); }
				}
				if (cov > 0 && l->vcm && l->under_glass) continue;		/* applied by the glass to its backdrop (glass_walk) */
				if (cov > 0 && l->vcm && !(getenv("CA_NO_VCM") && *getenv("CA_NO_VCM"))) {		/* vibrantColorMatrix: the colour goes through the matrix (premultiplied result: an alpha of 0 adds the colour to what is behind, the vibrancy of the Mac) */
					double ia = a > 0 ? 1.0 / a : 0, c4[4] = { l->col[0] * ia, l->col[1] * ia, l->col[2] * ia, a }, o4[4];
					for (int q = 0; q < 4; q++) { const float *m = l->vcmM + 5 * q; o4[q] = m[0] * c4[0] + m[1] * c4[1] + m[2] * c4[2] + m[3] * c4[3] + m[4]; o4[q] = o4[q] < 0 ? 0 : o4[q] > 1 ? 1 : o4[q]; }
					blend_pm(win, bx + i, by + j, o4[0] * cov * op2, o4[1] * cov * op2, o4[2] * cov * op2, o4[3] * cov * op2);
					continue;
				}
				if (cov > 0) { double ia = a > 0 ? 1.0 / a : 0; int fr = (int)(l->col[0] * ia * 255 + 0.5), fg = (int)(l->col[1] * ia * 255 + 0.5), fb = (int)(l->col[2] * ia * 255 + 0.5); blend(win, bx + i, by + j, fr > 255 ? 255 : fr, fg > 255 ? 255 : fg, fb > 255 ? 255 : fb, (int)(a * op2 * cov * 255)); }
			}
		}
		if (l->bw > 0 && access("/tmp/ca-debug-bd", F_OK) == 0) { FILE *df = fopen("/tmp/ca-bd.log", "a"); if (df) { fprintf(df, "layer %llx %gx%g cr %g bw %g bcol %g %g %g %g %g col %g %g %g %g plusd %d plusl %d op %g unk0 %08x\n", (unsigned long long)id, l->w, l->h, l->cr, l->bw, l->bcol[0], l->bcol[1], l->bcol[2], l->bcol[3], l->bcol[4], l->col[0], l->col[1], l->col[2], l->col[3], l->plusd, l->plusl, op2, l->unk[0]); fclose(df); } }
		if (l->bw > 0 && l->bcol[3] > 0 && l->plusd) {		/* a border composited with plus-darker (the rim of the traffic lights: 13.5 x 13.5 at 0.25, 0.5 wide): at its exact, fractional place; the pixel's share of the band is the overlap of the pixel's extent along the edge normal with the band inside the edge.  The Mac's rim is 0.8 of that area (red button: (253, 50, 55) where the area gives (255, 39, 42)) */
			double fx0 = x, fy0 = H - (y + l->h); int px0 = (int)floor(fx0), py0 = (int)floor(fy0); double ox = fx0 - px0, oy = fy0 - py0;
			double hx = l->w / 2.0, hy = l->h / 2.0, cr_ = isnan(l->cr) ? (hx < hy ? hx : hy) : l->cr > 0 ? l->cr : 0;
			if (cr_ > hx) cr_ = hx; if (cr_ > hy) cr_ = hy;
			for (int j = 0; j < (int)ceil(oy + l->h); j++) for (int i = 0; i < (int)ceil(ox + l->w); i++) {
				double qx = fabs(i + 0.5 - ox - hx) - hx + cr_, qy = fabs(j + 0.5 - oy - hy) - hy + cr_, mx = qx > 0 ? qx : 0, my = qy > 0 ? qy : 0;
				double sd = sqrt(mx * mx + my * my) + (qx > qy ? (qx < 0 ? qx : 0) : (qy < 0 ? qy : 0)) - cr_;
				double hi = sd + 0.5 < 0 ? sd + 0.5 : 0, lo = sd - 0.5 > -l->bw ? sd - 0.5 : -l->bw, cv = hi - lo;
				if (cv > 0) blend_plusd(win, px0 + i, py0 + j, l->bcol[0] * op2, l->bcol[1] * op2, l->bcol[2] * op2, l->bcol[3] * op2, cv * 0.8);
			}
		}
		else if (l->bw > 0 && l->bcol[3] > 0) {		/* the border: inside the bounds, along the rounded rectangle (signed distance of the pixel centre to its edge), one pixel of anti-aliasing */
			double cr_ = isnan(l->cr) ? (iw < ih ? iw : ih) / 2.0 : l->cr > 0 ? l->cr : 0, hx = iw / 2.0, hy = ih / 2.0, ia = 1.0 / l->bcol[3];
			if (cr_ > hx) cr_ = hx; if (cr_ > hy) cr_ = hy;
			int br_ = (int)(l->bcol[0] * ia * 255 + 0.5), bg_ = (int)(l->bcol[1] * ia * 255 + 0.5), bb_ = (int)(l->bcol[2] * ia * 255 + 0.5);
			if (br_ > 255) br_ = 255; if (bg_ > 255) bg_ = 255; if (bb_ > 255) bb_ = 255;
			for (int j = 0; j < ih; j++) for (int i = 0; i < iw; i++) {
				double qx = fabs(i + 0.5 - hx) - hx + cr_, qy = fabs(j + 0.5 - hy) - hy + cr_, mx = qx > 0 ? qx : 0, my = qy > 0 ? qy : 0;
				double sd = sqrt(mx * mx + my * my) + (qx > qy ? (qx < 0 ? qx : 0) : (qy < 0 ? qy : 0)) - cr_;
				double c1 = 0.5 - sd, c2 = sd + l->bw + 0.5; c1 = c1 < 0 ? 0 : c1 > 1 ? 1 : c1; c2 = c2 < 0 ? 0 : c2 > 1 ? 1 : c2;
				if (c1 * c2 > 0) blend(win, bx + i, by + j, br_, bg_, bb_, (int)(l->bcol[3] * op2 * c1 * c2 * 255));
			}
		}
		if (l->grad && l->grad->n >= 2 && l->grad->v) {		/* axial gradient, measured: stops are r g b a (premultiplied) + 1 float; start/end are unit coordinates */
			grad_t *g = l->grad; double sx = g->s[0] * iw, sy = (1 - g->s[1]) * ih, dx = (g->e[0] - g->s[0]) * iw, dy = -(g->e[1] - g->s[1]) * ih, dd = dx * dx + dy * dy;
			for (int j = 0; j < ih && dd > 0; j++) for (int i = 0; i < iw; i++) {
				double t;
				if (g->atom == 0xfe) {		/* radial: the end point gives the two radii (|end - start| in unit coordinates, scaled by the layer size), elliptical */
					double rx = fabs(g->e[0] - g->s[0]) * iw, ry = fabs(g->e[1] - g->s[1]) * ih, ux = (i + 0.5 - sx) / (rx > 0 ? rx : 1), uy = (j + 0.5 - sy) / (ry > 0 ? ry : 1);
					t = sqrt(ux * ux + uy * uy);
				} else if (g->atom == 0x80) {		/* conic: the start point is the centre, the end point the direction of the first colour, the gradient turns clockwise */
					double a = atan2(j + 0.5 - sy, i + 0.5 - sx) - atan2(dy, dx);
					while (a < 0) a += 2 * M_PI;
					while (a >= 2 * M_PI) a -= 2 * M_PI;
					t = a / (2 * M_PI);
				} else t = ((i + 0.5 - sx) * dx + (j + 0.5 - sy) * dy) / dd;
				t = t < 0 ? 0 : t > 1 ? 1 : t;
				int k = 0; while (k < g->n - 2 && g->loc && t > g->loc[k + 1]) k++;
				double l0 = g->loc ? g->loc[k] : (double)k / (g->n - 1), l1 = g->loc ? g->loc[k + 1] : (double)(k + 1) / (g->n - 1), u = l1 > l0 ? (t - l0) / (l1 - l0) : 0; u = u < 0 ? 0 : u > 1 ? 1 : u;
				const float *c0 = g->v + 5 * k, *c1 = g->v + 5 * (k + 1); double c[4]; for (int q = 0; q < 4; q++) c[q] = c0[q] + (c1[q] - c0[q]) * u;
				if (c[3] > 0) { int rr = (int)(c[0] / c[3] * 255 + 0.5), gg = (int)(c[1] / c[3] * 255 + 0.5), bb = (int)(c[2] / c[3] * 255 + 0.5); rr = rr > 255 ? 255 : rr; gg = gg > 255 ? 255 : gg; bb = bb > 255 ? 255 : bb; blend(win, bx + i, by + j, rr, gg, bb, (int)(c[3] * op2 * 255)); }
			}
		}
		if (l->pshape && l->pshape->has_path) paint_shape(win, l->pshape, bx, by, iw, ih, op2);
		img_t *im = l->img ? getimg(l->img) : NULL;
		if (im && getenv("CA_PAINT_DEBUG")) fprintf(stderr, "ca_scene: image of layer %llx painted at %d,%d size %dx%d opacity %.2f (canvas %dx%d, depth %d) image %dx%d bpp %d stride %d\n", (unsigned long long)id, bx, by, iw, ih, op2, win->w, H, depth, im->w, im->h, im->bpp, im->stride);
		if (im && im->bpp == 2 && getenv("CA_PAINT_DEBUG")) fprintf(stderr, "ca_scene: ga8 layer %llx image %dx%d in layer %gx%g at %g,%g ccenter %d\n", (unsigned long long)id, im->w, im->h, l->w, l->h, x, y, l->has_ccenter);
		if (im && im->bpp == 1 && getenv("CA_PAINT_DEBUG")) fprintf(stderr, "ca_scene: mask layer %llx %dx%d col %g %g %g %g %g any %d ext_cls %c\n", (unsigned long long)id, im->w, im->h, l->col[0], l->col[1], l->col[2], l->col[3], l->col[4], l->any_col, l->cls ? l->cls : '-');
		if (im && l->has_ccenter && getenv("CA_PAINT_DEBUG")) fprintf(stderr, "ca_scene: contentsCenter of layer %llx img %dx%d: %g %g %g %g\n", (unsigned long long)id, im->w, im->h, l->ccenter[0], l->ccenter[1], l->ccenter[2], l->ccenter[3]);
		if (im && l->has_rects && getenv("CA_PAINT_DEBUG")) fprintf(stderr, "ca_scene: rects of layer %llx img %dx%d: A %g %g %g %g  B %g %g %g %g\n", (unsigned long long)id, im->w, im->h, l->rectA[0], l->rectA[1], l->rectA[2], l->rectA[3], l->rectB[0], l->rectB[1], l->rectB[2], l->rectB[3]);
		if (im && im->w > 0 && im->h > 0) {
			int src_bpp = im->bpp; img_t tinted; int is_tinted = tint_image(l, im, &tinted);	/* contentsMultiplyColor / contentsSwizzle: drawn from a premultiplied copy */
			if (is_tinted) im = &tinted;
			mips_t mp; float *lz = NULL; int use_mip = (src_bpp == 4 || src_bpp == 8) && !l->has_ccenter && iw > 0 && ih > 0 && (im->w != iw || im->h != ih) && (long)im->w * im->h <= (1L << 20);
			if (use_mip && (im->w > iw || im->h > ih)) { lz = lanczos_resize(im, iw, ih); if (!lz) use_mip = 0; }		/* shown smaller: Lanczos */
			else if (use_mip) { mips_build(im, &mp, 2); if (mp.n == 0) use_mip = 0; }									/* shown larger: bilinear */
			for (int j = 0; j < ih; j++) for (int i = 0; i < iw; i++) {
				int sx = (int)((i + 0.5) * im->w / iw), sy = (int)((j + 0.5) * im->h / ih), r, g, b, al;
				if (use_mip) { double o[4]; if (lz) { const float *q = lz + ((size_t)j * iw + i) * 4; for (int k = 0; k < 4; k++) o[k] = q[k]; } else mip_px(&mp, i, j, iw, ih, o); blend_pm(win, bx + i, by + j, o[0] * op2, o[1] * op2, o[2] * op2, o[3] * op2); continue; }
				if (src_bpp == 4 && !l->has_ccenter && (im->w > iw || im->h > ih)) {		/* a large image shown smaller: averaged, not sampled */
					double fr, fg, fb, fa; box_px(im, i, j, iw, ih, &fr, &fg, &fb, &fa); blend_pm(win, bx + i, by + j, fr * op2, fg * op2, fb * op2, fa * op2); continue;
				}
				if (src_bpp == 1 && !l->has_ccenter && (im->w > iw || im->h > ih) && im->w <= iw + 40 && im->h <= ih + 40) { sx = i; sy = j; }	/* an alpha-only text image is larger than its layer (the buffer of CoreAnimation is padded: 64 wide for a 48 wide line): drawn at its own size from the top left, clipped to the layer, not squeezed into it */
				if (l->has_ccenter && (l->ccenter[0] > 0 || l->ccenter[1] > 0 || l->ccenter[2] < 1 || l->ccenter[3] < 1) && l->ccenter[2] > l->ccenter[0] && l->ccenter[3] > l->ccenter[1]) {		/* 9-slice: the corners keep their size, the centre of the image stretches */
					double sc = im->h > ih ? (double)((im->h + ih - 1) / ih) : 1.0, cx0 = l->ccenter[0] * im->w, cw_ = (l->ccenter[2] - l->ccenter[0]) * im->w, cy0 = l->ccenter[1] * im->h, ch_ = (l->ccenter[3] - l->ccenter[1]) * im->h;	/* the vector of the 27 x 27 button image is 0.444 0.444 0.556 0.556: (x0, y0, x1, y1) */
					double dl = cx0 / sc, dr = (im->w - cx0 - cw_) / sc, dt = cy0 / sc, db = (im->h - cy0 - ch_) / sc;
					if (iw - dl - dr > 0 && ih - dt - db > 0) {
						sx = i < dl ? (int)(i * sc) : (i >= iw - dr ? (int)(im->w - (iw - i) * sc) : (int)(cx0 + (i - dl) * cw_ / (iw - dl - dr)));
						sy = j < dt ? (int)(j * sc) : (j >= ih - db ? (int)(im->h - (ih - j) * sc) : (int)(cy0 + (j - dt) * ch_ / (ih - dt - db)));
					}
				}
				if (sx >= im->w) sx = im->w - 1;
				if (sy >= im->h) sy = im->h - 1;
				if (im->bpp == 1) {		/* an alpha-only image (the glyphs of CoreUI, format 80AL / A8): a mask, tinted with the colour of the layer (black when it has none) */
					al = im->px[(size_t)sy * im->stride + sx];
					if (l->has_tint) { r = (int)(l->tint[0] * 255 + 0.5); g = (int)(l->tint[1] * 255 + 0.5); b = (int)(l->tint[2] * 255 + 0.5); if (r > 255) r = 255; if (g > 255) g = 255; if (b > 255) b = 255; al = (int)(al * (l->tint[3] > 1 ? 1 : l->tint[3])); }
					else { r = l->any_col ? (int)(l->col[0] * 255) : 0; g = l->any_col ? (int)(l->col[1] * 255) : 0; b = l->any_col ? (int)(l->col[2] * 255) : 0; }
				} else if (im->bpp == 2) {		/* grey + alpha (CoreUI GA8) */
					const uint8_t *s = im->px + (size_t)sy * im->stride + (size_t)sx * 2;
					r = g = b = s[0]; al = s[1];
				} else if (im->bpp == 8) {
					const uint16_t *s = (const uint16_t *)(im->px + (size_t)sy * im->stride) + (size_t)sx * 4;
					float fr = half(s[0]), fg = half(s[1]), fb = half(s[2]), fa = half(s[3]);
					#define CL(v) ((v) != (v) ? 0 : (v) < 0 ? 0 : (v) > 1 ? 255 : (int)((v) * 255))
					r = CL(fr); g = CL(fg); b = CL(fb); al = CL(fa);
				} else {
					const uint8_t *s = im->px + (size_t)sy * im->stride + (size_t)sx * 4;
					b = s[0]; g = s[1]; r = s[2]; al = s[3];
				}
				if (is_tinted) blend_pm(win, bx + i, by + j, r / 255.0 * op2, g / 255.0 * op2, b / 255.0 * op2, al / 255.0 * op2);	/* the copy is premultiplied */
				else blend(win, bx + i, by + j, r, g, b, (int)(al * op2));
			}
			if (lz) free(lz); else if (use_mip) mips_free(&mp);
			if (is_tinted) free(tinted.px);
		}
	}
	if (l->hostctx && op2 > 0) {		/* a CALayerHost: the root layer of the hosted context, at this layer's origin */
		struct scene *sv = S; uint32_t hc = l->hostctx;
		for (int k = 0; k < nscenes; k++) for (int j = 0; j < scenes[k]->nroots; j++) if (scenes[k]->roots[j].used && scenes[k]->roots[j].ctx == hc && !(scenes[k] == sv && scenes[k]->roots[j].id == id)) {
			S = scenes[k]; int hn = -1; { layer_t *hb = find(S->roots[j].id); if (hb && npainted_host < 16) { hn = npainted_host++; painted_host[hn] = (ca_host){ hc, (int)x, (int)(H - (y + hb->h)), (int)hb->w, (int)hb->h, 0 }; host_snap[hn] = NULL; } }	/* for the events: the pointer and the keyboard over this rectangle belong to the hosted context's program */
			if (getenv("CA_HOST_DEBUG")) { layer_t *hr = find(S->roots[j].id); if (hr) fprintf(stderr, "ca_scene: host %u at %g,%g (layer %gx%g, canvas %dx%d): root %gx%g dd %g %g %g %g unk2 %#x nsubs %d\n", hc, x, y, l->w, l->h, win->w, win->h, hr->w, hr->h, hr->dd[0], hr->dd[1], hr->dd[2], hr->dd[3], hr->unk[2], hr->nsubs); for (int q = 0; q < hr->nsubs && q < 2; q++) { layer_t *hc2 = find(hr->subs[q]); if (hc2) fprintf(stderr, "ca_scene:   sub %gx%g dd %g %g %g %g unk %#x %#x %#x %#x nsubs %d\n", hc2->w, hc2->h, hc2->dd[0], hc2->dd[1], hc2->dd[2], hc2->dd[3], hc2->unk[0], hc2->unk[1], hc2->unk[2], hc2->unk[3], hc2->nsubs); } } paint_layer_f(win, S->roots[j].id, x, y, 0, 0, op2, depth + 1, 0, 0); S = sv;
			if (hn >= 0) host_snapshot(win, hn);
		}
		l = find(id);
		if (!l) { corners_restore(win, &corners, mcr); win->plusl = saved_pl; win->clip = saved_clip; win->cx0 = scx0; win->cy0 = scy0; win->cx1 = scx1; win->cy1 = scy1; return; }
	}
	if (l->vblur && l->cls == 'B' && op2 > 0 && l->w > 0 && l->h > 0 && access("/tmp/ca-nopocket", F_OK) != 0) pocket_effect(win, l, (int)x, (int)(H - (y + l->h)), (int)l->w, (int)l->h, op2);		/* NSScrollPocket's blur: see pocket_effect */
	uint8_t *sv_bgpx = pocket_bgpx; int sv_bgx = pocket_bgx, sv_bgy = pocket_bgy, sv_bgw = pocket_bgw, sv_bgh = pocket_bgh, own_bg = 0;
	if (op2 > 0 && depth > 0 && l->w > 0 && l->h > 0 && has_pocket(l)) {		/* a scroll view with a pocket: its sublayers are painted over the picture that is there now */
		int sx0 = (int)x < 0 ? 0 : (int)x, sy0 = (int)(H - (y + l->h)) < 0 ? 0 : (int)(H - (y + l->h)), sx1 = (int)(x + l->w) > win->w ? win->w : (int)(x + l->w), sy1 = (int)(H - y) > win->h ? win->h : (int)(H - y);
		if (sx1 > sx0 && sy1 > sy0 && (long)(sx1 - sx0) * (sy1 - sy0) <= 4000000) { uint8_t *bp = malloc((size_t)(sx1 - sx0) * (sy1 - sy0) * 4);
			if (bp) { for (int yy = sy0; yy < sy1; yy++) memcpy(bp + (size_t)(yy - sy0) * (sx1 - sx0) * 4, win->px + (size_t)yy * win->stride + (size_t)sx0 * 4, (size_t)(sx1 - sx0) * 4); pocket_bgpx = bp; pocket_bgx = sx0; pocket_bgy = sy0; pocket_bgw = sx1 - sx0; pocket_bgh = sy1 - sy0; own_bg = 1; } }
	}
	int sub_blurred = 0;
	if (l->gblur > 0 && l->cls != 'B' && !l->vblur && l->nsubs > 0 && op2 > 0 && depth > 0 && l->w > 0 && l->h > 0 && l->gblur < 200) { blur_sublayers(win, l, x, y, (int)x, (int)(H - (y + l->h)), (int)l->w, (int)l->h, op2, depth, pflip); sub_blurred = 1; }	/* a gaussianBlur filter of the layer: its sublayers are blurred as one picture */
	for (int i = 0; i < l->nsubs && !l->vblur && !sub_blurred; i++) paint_layer_f(win, l->subs[i], x, y, l->dd[2], l->dd[3], op2, depth + 1, (depth > 0 && pflip) != ((l->unk[2] & CA_FLIPPED) != 0), l->h);	/* the flip accumulates down the tree (each geometryFlipped toggles its sublayers' coordinate system relative to its parent's): the clip view and the document view of a scroll view have none of their own but sit in the flipped scroll view */
	if (own_bg) { free(pocket_bgpx); pocket_bgpx = sv_bgpx; pocket_bgx = sv_bgx; pocket_bgy = sv_bgy; pocket_bgw = sv_bgw; pocket_bgh = sv_bgh; }
	/* the sources queued for the portal of this glass (the layer that holds the portal and the glass backdrop: SwiftUI's SDFLayer) go on top of it, before the layers that come after it in the tree (the traffic lights, the toolbar) */
	for (int k = 0; k < defer_n && depth > 0; k++) if (defer_q[k].flush == id && !defer_q[k].done) { defer_q[k].done = 1; paint_deferred(win, defer_q[k]); }
	if (depth == 0) {		/* the portal sources of this tree that no glass layer took (a source drawn here may name another: the loop runs until the queue is empty) */
		for (int k = defer_base; k < defer_n; k++) if (!defer_q[k].done) { defer_q[k].done = 1; paint_deferred(win, defer_q[k]); }
		defer_now = 0; defer_n = defer_base;
	}
	corners_restore(win, &corners, mcr);
	win->plusl = saved_pl; win->clip = saved_clip; win->cx0 = scx0; win->cy0 = scy0; win->cx1 = scx1; win->cy1 = scy1;
}
static void paint_scene(ca_canvas *win)
{
	uint64_t *roots = malloc(((size_t)nL + 1) * sizeof *roots); int nr = 0;
	if (!roots) return;
	for (int i = 0; i < nL; i++) {
		int child = 0;
		if (!LAY(S, i).used) continue;
		for (int k = 0; k < nL && !child; k++) if (LAY(S, k).used) for (int s = 0; s < LAY(S, k).nsubs; s++) if (LAY(S, k).subs[s] == LAY(S, i).id) { child = 1; break; }
		if (!child) roots[nr++] = LAY(S, i).id;
	}
	for (int i = 0; i < nr; i++) for (int k = i + 1; k < nr; k++) {		/* the biggest root first: the back */
		layer_t *a = find(roots[i]), *b = find(roots[k]);
		if (b->w * b->h > a->w * a->h) { uint64_t t = roots[i]; roots[i] = roots[k]; roots[k] = t; }
	}
	if (getenv("CA_SCENE_DEBUG")) for (int i = 0; i < nr; i++) { layer_t *a = find(roots[i]); int isroot = 0; for (int k = 0; k < S->nroots; k++) if (S->roots[k].used && S->roots[k].id == roots[i]) isroot = 1; fprintf(stderr, "ca_scene: scene root %llx %gx%g at %g,%g nsubs %d cls %c ctxroot %d\n", (unsigned long long)roots[i], a->w, a->h, a->dd[0], a->dd[1], a->nsubs, a->cls ? a->cls : '-', isroot); }
	for (int i = 0; i < nr; i++) paint_layer(win, roots[i], 0, 0, 0, 0, 1.0, 0);
	free(roots);
}
/* The glass of a context: the rectangles of the CASDFElementLayers (the shapes of the Liquid Glass of macOS 26: NSGlassEffectView / SwiftUI glassEffect put them under a CABackdropLayer with the glassBackground filter), in the window of the context (origin at the top left), with their corner radius. */
/* The glass parameters of a shape: the glassBackground filter of the CABackdropLayer drawn before it (SwiftUI puts the backdrop with the filter beside the SDFLayer of the shapes, in front of it in the sublayers) */
static layer_t *glass_vcm;	/* the last vibrantColorMatrix layer met in the walk (drawn before what follows it) */
static struct { layer_t *l; double x, y; int used; } glass_vq[32]; static int glass_nvq;	/* every vibrantColorMatrix layer met, where it is: a shape takes the one at its place (two SwiftUI glass circles have two fills, met before both shapes) */
static uint64_t glass_sdf_id; static float glass_sdf_k;
static double glass_gbr[4];	/* where the last gaussianBlur backdrop met lies (walk coordinates): its blur feeds only the glass inside it (Control Center's panel), not a shape beside it (a window's title bar backdrop) */	/* the CASDFLayer whose subtree the walk is in, and its smoothness */
static int glass_in_host;	/* the walk is inside a hosted context (CALayerHost) */
static void glass_walk(uint64_t id, double ox, double oy, double pbx, double pby, int pflip, double ph, int H, ca_glass *out, int max, int *n, int depth, const layer_t *gl, float gb)
{
	layer_t *l = find(id); if (!l || depth > 64 || (l->unk[2] & CA_HIDDEN)) return;
	/* the frame of the layer as paint_layer_f has it (CA::Render::Layer::compute_frame_offset): position - (anchor * size + bounds origin), in the parent's bounds space, flipped in a flipped parent */
	double ax = (l->unk[3] >> 24) & 1 ? 0.0 : 0.5, ay = ax; if (l->has_anc && !((l->unk[3] >> 24) & 1)) { ax = l->anc[0]; ay = l->anc[1]; } double fx = l->dd[0] - ax * l->w, fy = l->dd[1] - ay * l->h;	/* the frame of the layer in its parent: position - anchor * size (its own bounds origin moves its sublayers, not itself) */
	if (pflip && depth > 0) fy = flipped_y(ph, fy, pby, l->h);
	double x = depth == 0 ? 0 : ox + fx - pbx, y = depth == 0 ? 0 : oy + fy - (pflip ? 0 : pby);
	if (getenv("CA_DEBUG_GLASS") && getenv("CA_DEBUG_GLASS")[0] == '2' && H == 56) fprintf(stderr, "ca_scene: walk %llx depth %d cls %c pos %g,%g bounds %g,%g %gx%g anchor %d %g,%g unk3 %08x unk2 %08x -> %g,%g nsubs %d\n", (unsigned long long)id, depth, l->cls ? l->cls : '-', l->dd[0], l->dd[1], l->dd[2], l->dd[3], l->w, l->h, l->has_anc, ax, ay, l->unk[3], l->unk[2], x, y, l->nsubs);
	if (l->cls == 'E' && getenv("CA_DEBUG_GLASS")) fprintf(stderr, "ca_scene: glass element %llx depth %d pos %g,%g bounds %g,%g %gx%g anchor %d %g,%g unk3 %08x parent origin %g,%g bounds origin %g,%g flip %d -> %g,%g\n", (unsigned long long)id, depth, l->dd[0], l->dd[1], l->dd[2], l->dd[3], l->w, l->h, l->has_anc, ax, ay, l->unk[3], ox, oy, pbx, pby, pflip, x, y);
	if (l->cls == 'E' && l->w > 3 && l->h > 3 && *n < max) { out[*n].x = (int)(x + 0.5); out[*n].y = (int)(H - (y + l->h) + 0.5); out[*n].w = (int)(l->w + 0.5); out[*n].h = (int)(l->h + 0.5); out[*n].radius = (int)(l->cr + 0.5); out[*n].mode = (l->w < 160 || l->h < 160) ? 10 : 9;
		out[*n].p = gl ? (const float (*)[4])gl->gp : NULL; out[*n].set = gl ? gl->gset : NULL; out[*n].src_blur = gb > 0 && x >= glass_gbr[0] - 1 && y >= glass_gbr[1] - 1 && x + l->w <= glass_gbr[0] + glass_gbr[2] + 1 && y + l->h <= glass_gbr[1] + glass_gbr[3] + 1 ? gb : 0;
		out[*n].nel = 0; out[*n].sdf = glass_sdf_id; out[*n].smooth = glass_sdf_k;
		out[*n].nfill = 0; out[*n].backdrop_id = gl && gl->bid && gl->tracks_luma && !glass_in_host ? gl->bid : 0;	/* only a backdrop that tracks its luma is reported (the Now Playing module's does not: its glass keeps the light style over a dark backdrop on the Mac) */
		{	/* the vibrant fills of the shape: every vibrantColorMatrix layer of its size at its place, in the order of the tree (a Control Center tile has two: a grey one with alpha 0 and a
			 * saturating one; SwiftUI's regular glass one white one per element); with none at the place, the one of the same size met last (the older matching) */
			int pick[4], np = 0, best = -1;
			for (int q = 0; q < glass_nvq && np < 4; q++) { layer_t *v = glass_vq[q].l; if (glass_vq[q].used || fabs(v->w - l->w) >= 1 || fabs(v->h - l->h) >= 1) continue; if (fabs(glass_vq[q].x - x) < 1.5 && fabs(glass_vq[q].y - y) < 1.5) pick[np++] = q; else if (best < 0 || glass_vq[q].l == glass_vcm) best = q; }
			if (np == 0 && best >= 0) pick[np++] = best;
			for (int k = 0; k < np; k++) {
				layer_t *v = glass_vq[pick[k]].l; float *fl = out[*n].fill[out[*n].nfill++];
				glass_vq[pick[k]].used = 1; v->under_glass = 1; if (v == glass_vcm) glass_vcm = NULL;
				memcpy(fl, v->vcmM, 20 * sizeof(float));
				for (int c = 0; c < 4; c++) fl[20 + c] = v->any_col ? v->col[c] : 1.0f;
				fl[23] *= (v->unk[0] & 0xff) / 255.0f;	/* the layer's opacity */
				if (getenv("CA_DEBUG_VCM")) fprintf(stderr, "ca_scene: vibrant fill %d of glass %gx%g: colour %g %g %g %g (set %d) opacity %g\n", k, v->w, v->h, v->col[0], v->col[1], v->col[2], v->col[3], v->any_col, (v->unk[0] & 0xff) / 255.0);
			}
		}
		(*n)++; }
	if (l->vcm && getenv("CA_DEBUG_VCM") && getenv("CA_DEBUG_VCM")[0] == '2') fprintf(stderr, "ca_scene: vibrant layer %llx %gx%g at %g,%g m0 %g alpha row %g %g %g %g %g colour %g %g %g %g (set %d)\n", (unsigned long long)id, l->w, l->h, x, y, l->vcmM[0], l->vcmM[15], l->vcmM[16], l->vcmM[17], l->vcmM[18], l->vcmM[19], l->col[0], l->col[1], l->col[2], l->col[3], l->any_col);
	if (l->vcm) { glass_vcm = l; if (glass_nvq < 32) { glass_vq[glass_nvq].l = l; glass_vq[glass_nvq].x = x; glass_vq[glass_nvq].y = y; glass_vq[glass_nvq].used = 0; glass_nvq++; } }
	if (l->gp) gl = l;
	uint64_t sv_id = glass_sdf_id; float sv_k = glass_sdf_k;
	if (l->cls == 'S') { glass_sdf_id = id; glass_sdf_k = l->sdf_smooth; }
	if (l->gblur > 0) { gb = l->gblur; glass_gbr[0] = x; glass_gbr[1] = y; glass_gbr[2] = l->w; glass_gbr[3] = l->h; }
	if (l->hostctx) {	/* a CALayerHost: the glass of the hosted context, placed as the painter places it.  The painter splits the tree at a hosted glass backdrop (a sidebar in the Open panel's service), so its shape has to be found here too */
		struct scene *sv = S; uint32_t hc = l->hostctx;
		for (int k = 0; k < nscenes; k++) for (int j = 0; j < scenes[k]->nroots; j++) if (scenes[k]->roots[j].used && scenes[k]->roots[j].ctx == hc && !(scenes[k] == sv && scenes[k]->roots[j].id == id)) {
			S = scenes[k]; glass_in_host++; glass_walk(S->roots[j].id, x, y, 0, 0, 0, 0, H, out, max, n, depth + 1, gl, gb); glass_in_host--; S = sv; }
	}
	for (int i = 0; i < l->nsubs; i++) { layer_t *c = find(l->subs[i]); glass_walk(l->subs[i], x, y, l->dd[2], l->dd[3], (depth > 0 && pflip) != ((l->unk[2] & CA_FLIPPED) != 0), l->h, H, out, max, n, depth + 1, gl, gb); if (c && c->gp) gl = c; if (c && c->gblur > 0) gb = c->gblur; }
	glass_sdf_id = sv_id; glass_sdf_k = sv_k;
}
/* the elements of one CASDFLayer become one shape when there are two or more (LayerNode::prepare_sublayers_if_needed, decompiled: try_inline_sdf_element_layer inlines only a
 * layer with exactly one analytic union element; any other is an SDFElementGroupNode: the elements are drawn into a distance field with sdf_union (smoothness) and the glass reads it) */
/* Two elements of one CASDFLayer melt only when the smooth union has something to blend: ShaderUtils::sdf_union mixes the two distances where they differ by less than kk <= k, and the
 * smooth minimum lowers the field by at most k / 4 (at the point equidistant from both), so a gap wider than k / 2 stays a gap.  The toolbar of a Liquid Glass window is one
 * NSGlassEffectContainerView (smoothness 0, spacing 0) with a capsule per item group: these are separate glass shapes (Apple's shader each, none of the compositor's melted
 * material), only elements that touch or overlap (or lie within k / 2) are one shape.  Measured on the Finder toolbar: gaps of 8 to 18 points, smoothness 0. */
static double glass_gap(const ca_glass *a, const ca_glass *b)
{
	double gx = fmax(0.0, fmax((double)a->x, (double)b->x) - fmin((double)(a->x + a->w), (double)(b->x + b->w))), gy = fmax(0.0, fmax((double)a->y, (double)b->y) - fmin((double)(a->y + a->h), (double)(b->y + b->h)));
	return sqrt(gx * gx + gy * gy);
}
static int glass_group(ca_glass *out, int n)
{
	int m = 0, comp[256]; if (n > 256) n = 256;
	for (int i = 0; i < n; i++) comp[i] = i;
	for (int i = 0; i < n; i++) if (out[i].sdf) for (int j = 0; j < i; j++) if (out[j].sdf == out[i].sdf && glass_gap(&out[i], &out[j]) <= (double)out[i].smooth * 0.5) {	/* union-find by relabelling */
		int cj = comp[j], ci = comp[i]; for (int q = 0; q < n; q++) if (comp[q] == ci) comp[q] = cj; }
	int rep[256];	/* the output slot of a component (index of the first element in the output), -1 none */
	for (int i = 0; i < n; i++) rep[i] = -1;
	for (int i = 0; i < n; i++) {
		int first = -1;
		if (out[i].sdf && rep[comp[i]] >= 0) first = rep[comp[i]];
		if (first < 0) { ca_glass cur = out[i]; out[m] = cur; if (out[m].sdf) { out[m].nel = 1; out[m].el[0][0] = cur.x; out[m].el[0][1] = cur.y; out[m].el[0][2] = cur.w; out[m].el[0][3] = cur.h; out[m].el[0][4] = cur.radius; rep[comp[i]] = m; } m++; continue; }
		ca_glass *g = &out[first];
		if (g->nel < 8) { int *e = g->el[g->nel++]; e[0] = out[i].x; e[1] = out[i].y; e[2] = out[i].w; e[3] = out[i].h; e[4] = out[i].radius; }
		int x1 = g->x + g->w > out[i].x + out[i].w ? g->x + g->w : out[i].x + out[i].w, y1 = g->y + g->h > out[i].y + out[i].h ? g->y + g->h : out[i].y + out[i].h;
		g->x = g->x < out[i].x ? g->x : out[i].x; g->y = g->y < out[i].y ? g->y : out[i].y; g->w = x1 - g->x; g->h = y1 - g->y;
	}
	for (int i = 0; i < m; i++) if (out[i].nel < 2) out[i].nel = 0;
	return m;
}
int ca_scene_glass(int scene, int root, int height, ca_glass *out, int max)
{
	int n = 0; if (scene < 0 || scene >= nscenes || root < 0 || root >= scenes[scene]->nroots || !scenes[scene]->roots[root].used) return 0;
	S = scenes[scene]; glass_vcm = NULL; glass_nvq = 0; glass_sdf_id = 0; glass_sdf_k = 0; glass_walk(S->roots[root].id, 0, 0, 0, 0, 0, 0, height, out, max, &n, 0, NULL, 0); return glass_group(out, n);
}

/* position and size of the root layer of a root of a scene (the content of the window that its context is bound to: the layer's position is the window's origin in the coordinates of the screen's top-left corner, as far as known) */
int ca_scene_root_geom(int scene, int i, double *x, double *y, double *w, double *h)
{
	layer_t *l;
	if (scene < 0 || scene >= nscenes || i < 0 || i >= scenes[scene]->nroots || !scenes[scene]->roots[i].used) return 0;
	S = scenes[scene];
	if ((l = find(S->roots[i].id)) == NULL) return 0;
	*x = l->px_; *y = l->py_; *w = l->w; *h = l->h;
	return 1;
}
/* the root of a context changed since it was last painted: set by its commit, cleared here.  A scene that has many roots (the Finder keeps one per menu it ever opened) repaints only the ones that changed */
int ca_scene_root_take_dirty(int scene, int i)
{
	if (scene < 0 || scene >= nscenes || i < 0 || i >= scenes[scene]->nroots) return 1;
	struct root *r = &scenes[scene]->roots[i]; int d = r->used && r->dirty; r->dirty = 0;
	if (r->used && r->cham && cham_src) {	/* the tree has a CAChameleonLayer: painted again when the desktop picture's tint changed (the Mac's render server updates the chameleon colour of the contexts; the Dark window background follows the wallpaper) */
		float c[3]; int have = cham_src(c), col = have ? ((int)(c[0] * 255 + 0.5) << 16 | (int)(c[1] * 255 + 0.5) << 8 | (int)(c[2] * 255 + 0.5)) : -1;
		if (col != r->cham_col) d = 1;
	}
	return d;
}
void ca_scene_root_mark_dirty(int scene, int i) { if (scene >= 0 && scene < nscenes && i >= 0 && i < scenes[scene]->nroots && scenes[scene]->roots[i].used) scenes[scene]->roots[i].dirty = 1; }
/* something that is not one context's commit changed the scene (an image queue frame, a hosted scene): every root is painted again */
void ca_scene_dirty_all(int scene) { if (scene >= 0 && scene < nscenes) for (int i = 0; i < scenes[scene]->nroots; i++) if (scenes[scene]->roots[i].used) scenes[scene]->roots[i].dirty = 1; }
int ca_scene_nroots(int scene) { return scene >= 0 && scene < nscenes ? scenes[scene]->nroots : 0; }
int ca_scene_nlive_roots(int scene) { return scene >= 0 && scene < nscenes ? scenes[scene]->nlive : 0; }
int ca_scene_root_used(int scene, int i) { return scene >= 0 && scene < nscenes && i >= 0 && i < scenes[scene]->nroots && scenes[scene]->roots[i].used; }
int ca_scene_hosts(int scene) { if (scene < 0 || scene >= nscenes) return 0; for (int i = 0; i < scenes[scene]->nlayers; i++) if (LAY(scenes[scene], i).used && LAY(scenes[scene], i).hostctx) return 1; return 0; }
int ca_ctx_hosted(uint32_t ctx) { if (!ctx) return 0; for (int k = 0; k < nscenes; k++) for (int i = 0; i < scenes[k]->nlayers; i++) if (LAY(scenes[k], i).used && LAY(scenes[k], i).hostctx == ctx) return 1; return 0; }
uint32_t ca_scene_root_ctx(int scene, int i) { return scene >= 0 && scene < nscenes && i >= 0 && i < scenes[scene]->nroots ? scenes[scene]->roots[i].used ? scenes[scene]->roots[i].ctx : 0 : 0; }
/* the tree of one context (its root layer) on a transparent canvas: the content of the window of that context */
int ca_paint_root_split(int scene, int i, uint8_t *bgra, int w_, int h_, int stride, uint8_t *under, int ustride)
{
	for (int j = 0; j < h_; j++) memset(under + (size_t)j * ustride, 0, (size_t)w_ * 4);
	split_under = under; split_ustride = ustride; split_done = 0;
	ca_paint_root(scene, i, bgra, w_, h_, stride);
	int r = split_done; split_under = NULL; split_done = 0;
	return r;
}
void ca_paint_root(int scene, int i, uint8_t *bgra, int w_, int h_, int stride)
{
	npainted_host = 0;
	ca_canvas cv = { bgra, w_, h_, stride };
	for (int j = 0; j < h_; j++) memset(bgra + (size_t)j * stride, 0, (size_t)w_ * 4);
	if (scene < 0 || scene >= nscenes || i < 0 || i >= scenes[scene]->nroots || !scenes[scene]->roots[i].used) return;
	S = scenes[scene];
	if (getenv("CA_PAINT_DEBUG")) {	/* what the layers of the scene carry */
		int ncol = 0, nvis = 0, nimg = 0, nsized = 0, ncls[3] = { 0, 0, 0 };
		for (int i = 0; i < nL; i++) if (LAY(S, i).used) { if (LAY(S, i).w > 0 && LAY(S, i).h > 0) nsized++; if (LAY(S, i).any_col) { ncol++; if (LAY(S, i).col[3] > 0 && LAY(S, i).col[4] > 0) nvis++; } if (LAY(S, i).cls == 'E') ncls[0]++; else if (LAY(S, i).cls == 'S') ncls[1]++; else if (LAY(S, i).cls == 'B') ncls[2]++;
			if (LAY(S, i).img) { nimg++; img_t *im = getimg(LAY(S, i).img); size_t nzb = 0; if (im && im->px) for (size_t q = 0; q < (size_t)im->stride * im->h; q++) if (im->px[q]) nzb++; int r0 = -1, r1 = -1; if (im && im->px) for (int yy = 0; yy < im->h; yy++) for (int xx = 0; xx < im->stride; xx++) if (im->px[(size_t)yy * im->stride + xx]) { if (r0 < 0) r0 = yy; r1 = yy; break; }
				fprintf(stderr, "ca_scene:   layer %llx cls %c %.0fx%.0f at %.0f,%.0f image %s %dx%d bpp %d stride %d, %zu non-zero bytes, rows %d..%d\n", (unsigned long long)LAY(S, i).id, LAY(S, i).cls ? LAY(S, i).cls : '-', LAY(S, i).w, LAY(S, i).h, LAY(S, i).px_, LAY(S, i).py_, im ? "found" : "MISSING", im ? im->w : 0, im ? im->h : 0, im ? im->bpp : 0, im ? im->stride : 0, nzb, r0, r1); } }
		fprintf(stderr, "ca_scene: scene layers %d: %d sized, %d with a colour (%d visible), %d with an image, %d SDF element, %d SDF, %d backdrop\n", nL, nsized, ncol, nvis, nimg, ncls[0], ncls[1], ncls[2]);
	}
	cham_seen = 0;
	host_root_px = cv.px;
	paint_layer(&cv, S->roots[i].id, 0, 0, 0, 0, 1.0, 0);
	host_compare(&cv); host_root_px = NULL;
	S->roots[i].cham = cham_seen; S->roots[i].cham_col = cham_have ? ((int)(cham_rgb[0] * 255 + 0.5) << 16 | (int)(cham_rgb[1] * 255 + 0.5) << 8 | (int)(cham_rgb[2] * 255 + 0.5)) : -1;
}
/* every scene over a dark background (opaque): for a viewer that shows the whole stream in one picture */
void ca_paint(uint8_t *bgra, int w_, int h_, int stride)
{
	ca_canvas cv = { bgra, w_, h_, stride };
	for (int j = 0; j < h_; j++) for (int i = 0; i < w_; i++) { uint8_t *p = bgra + (size_t)j * stride + i * 4; p[0] = 30; p[1] = 28; p[2] = 28; p[3] = 255; }
	for (int k = 0; k < nscenes; k++) { S = scenes[k]; paint_scene(&cv); }
}
/* one scene on a transparent canvas (premultiplied BGRA): the content of a window of WindowServer */
void ca_paint_scene(int idx, uint8_t *bgra, int w_, int h_, int stride)
{
	ca_canvas cv = { bgra, w_, h_, stride };
	for (int j = 0; j < h_; j++) memset(bgra + (size_t)j * stride, 0, (size_t)w_ * 4);
	if (idx < 0 || idx >= nscenes) return;
	S = scenes[idx]; paint_scene(&cv);
}

/* the newest image of a queue is the IOSurface `surface`: its pixels become the queue's image */
int ca_queue_frame(int msg, int desc, uint32_t surface)
{
	int q;
	for (q = 0; q < MAXQ; q++) if (Q[q].used && Q[q].msg == msg && Q[q].desc == desc) break;
	if (q == MAXQ) return -1;
	img_t im;
	if (!surface_image(surface, &im)) return -1;
	struct scene *was = S; uint32_t was_ctx = cur_ctx; S = Q[q].scene; cur_ctx = Q[q].ctx; setimg(Q[q].imgid, &im); S = was; cur_ctx = was_ctx;
	for (int i = 0; i < nscenes; i++) if (scenes[i] == Q[q].scene) return i;
	return -1;
}

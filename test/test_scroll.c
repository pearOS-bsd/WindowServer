/* test_scroll: the geometry of scroll views as AppKit commits it (measured on the Cocoa Finder's list view, apps/finder-cocoa, /tmp/finder-debug, 2026-12-02):
 *
 *   FCListContent      gf 0
 *     NSScrollView     gf 1   (isFlipped)
 *       NSVisualEffectView gf 1  (not flipped: the flip of the scroll view is undone)
 *       NSClipView     gf 0   (flipped through its parent) bounds origin (0, -28): room for the table header
 *         NSTableView  gf 0   frame 0,0 793x408
 *           NSTableRowView gf 0 at y = 5, 29, 53 ... (from the top, 24 high)
 *             NSTableCellView gf 1 (not flipped: toggles back), its sublayers measure y from the bottom
 *       header clip view gf 0, 0,0 705x28
 *
 * A layer's geometryFlipped toggles the direction of y for its sublayers relative to its parent's; the direction accumulates down the tree.  The bounds origin of a clip view moves its sublayers (a point of
 * the clip view's space is at the clip view's frame origin + the point - the bounds origin) along the same direction as their y: with y downwards a negative bounds origin y moves them DOWN.
 * Includes ca_scene.c for its static painter. */
#include "../src/ca_scene.c"
static int fail;
#define CHECK(c, ...) do { if (!(c)) { fail++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

enum { CW = 720, CH = 436 };
static uint8_t cv[CW * CH * 4];
/* a layer: frame (x, y, w, h) in its parent (anchor point 0, 0: position = frame origin), flip = geometryFlipped, bounds origin (bx, by), colour r g b (opaque) or -1 for none */
static void flags(uint64_t id, uint32_t f) { find(id)->unk[2] |= f; }
static void mk(uint64_t id, uint64_t parent, double x, double y, double w, double h, int flip, double bx, double by, int r, int g, int b)
{
	layer_t *l = get(id);
	l->dd[0] = x; l->dd[1] = y; l->dd[2] = bx; l->dd[3] = by; l->dd[4] = w; l->dd[5] = h; l->w = w; l->h = h;
	l->unk[0] = 0xff; l->unk[2] = flip ? 0x800 : 0; l->unk[3] = 1u << 24;
	if (r >= 0) { l->any_col = 1; l->col[0] = r / 255.0f; l->col[1] = g / 255.0f; l->col[2] = b / 255.0f; l->col[3] = 1; l->col[4] = 1; }
	if (parent) { layer_t *p = find(parent); p->subs[p->nsubs++] = id; }
}
static void paint(void)
{
	if (!scenes) { scenes = calloc(1, sizeof *scenes); capscenes = 1; }
	nscenes = 1; scenes[0] = S;
	ca_paint_scene(0, cv, CW, CH, CW * 4);
}
/* the pixel at x, y counted from the top left of the canvas, as 0xRRGGBB (0 when transparent) */
static uint32_t at(int x, int y) { const uint8_t *p = cv + ((size_t)y * CW + x) * 4; return p[3] ? (uint32_t)p[2] << 16 | p[1] << 8 | p[0] : 0; }
#define RED 0xff0000
#define GREEN 0x00ff00
#define BLUE 0x0000ff
#define YELLOW 0xffff00
#define WHITE 0xffffff

int main(void)
{
	S = calloc(1, sizeof *S);

	/* 1. a plain unflipped parent: y from the bottom; a bounds origin scrolls the children (origin y 10: a child at y 10 sits at the bottom of the parent) */
	mk(1, 0, 0, 0, CW, CH, 0, 0, 0, 255, 255, 255);
	mk(2, 1, 0, 0, 100, 100, 0, 0, 10, 50, 50, 50);		/* a "clip view" scrolled up by 10 */
	mk(3, 2, 0, 10, 20, 20, 0, 0, 0, 255, 0, 0);		/* its content at y 10..30 from the bottom: at the bottom edge of the clip view */
	paint();
	CHECK(at(5, CH - 5) == RED, "unflipped scroll: content at the bottom of the clip view: %06x", at(5, CH - 5));
	CHECK(at(5, CH - 15) == RED && at(5, CH - 25) == 0x323232, "unflipped scroll: content is 20 high: %06x %06x", at(5, CH - 15), at(5, CH - 25));
	
	/* 2. the list view of the Finder, from the dump: the table's rows come out in order from the top, below the header, whatever the bounds origin of the clip view */
	ca_reset(); S = calloc(1, sizeof *S);
	mk(1, 0, 0, 0, CW, CH, 0, 0, 0, 255, 255, 255);					/* FCListContent */
	mk(2, 1, 0, 0, 720, 436, 1, 0, 0, -1, 0, 0);					/* NSScrollView: flipped */
	mk(3, 2, 0, 0, 705, 436, 0, 0, -28, -1, 0, 0);					/* NSClipView: bounds origin (0, -28) */
	mk(4, 3, 0, 0, 793, 408, 0, 0, 0, 220, 220, 220);					/* NSTableView */
	mk(5, 4, 0, 5, 793, 24, 0, 0, 0, 255, 0, 0);					/* row 0 (top), red */
	mk(6, 4, 0, 29, 793, 24, 0, 0, 0, 0, 255, 0);					/* row 1, green */
	mk(7, 4, 0, 53, 793, 24, 0, 0, 0, 0, 0, 255);					/* row 2, blue */
	mk(8, 2, 0, 0, 705, 28, 0, 0, 0, 255, 255, 0);					/* the header clip view: the top 28 pixels, yellow */
	/* a cell: a non-flipped view in the flipped row (gf 1 toggles back), its child 4 from the bottom, 6 high */
	mk(9, 5, 16, 0, 280, 24, 1, 0, 0, -1, 0, 0);
	mk(10, 9, 6, 4, 16, 6, 0, 0, 0, 0, 0, 0);
	paint();
	CHECK(at(300, 10) == YELLOW, "list: header at the top: %06x", at(300, 10));
	CHECK(at(300, 27) == YELLOW, "list: header up to 28: %06x", at(300, 27));
	CHECK(at(300, 28 + 2) == 0xdcdcdc, "list: table background below the header: %06x", at(300, 28 + 2));
	CHECK(at(300, 28 + 5 + 10) == RED, "list: row 0 at 5 below the table's top (33..57): %06x", at(300, 43));
	CHECK(at(300, 28 + 29 + 10) == GREEN, "list: row 1 below row 0: %06x", at(300, 28 + 29 + 10));
	CHECK(at(300, 28 + 53 + 10) == BLUE, "list: row 2 below row 1: %06x", at(300, 28 + 53 + 10));
	CHECK(at(300, 28 + 5 - 1) == 0xdcdcdc, "list: one pixel above row 0 is the table: %06x", at(300, 28 + 4));
	/* the cell's child: the cell is not flipped, y 4 from the cell's bottom: row 0 spans 33..57, so the child is at 57 - 4 - 6 = 47..53 */
	CHECK(at(16 + 6 + 5, 33 + 24 - 4 - 3) == 0x000000, "list: the cell's child is 4 above the row's bottom: %06x", at(27, 50));
	CHECK(at(16 + 6 + 5, 33 + 3) == RED, "list: the top of the row is not the child's: %06x", at(27, 36));

	/* 3. scrolled: the clip view's bounds origin y 100 (scrolled down by 128 from the origin -28): the rows move up */
	find(3)->dd[3] = 100;
	paint();
	/* the table's top is now 100 above the clip view's top: row 2 (53..77 from the table's top) is at 53 - 100 < 0: off; the table's lower part shows */
	CHECK(at(300, 10) == YELLOW, "scrolled: header still at the top (a sibling of the clip view): %06x", at(300, 10));
	CHECK(at(300, 200) == 0xdcdcdc, "scrolled: table background in the middle: %06x", at(300, 200));

	/* 4. the bounds origin of a flipped clip view moves content down when negative, up when positive: a child at y 0 and the origin y 20 is 20 above the top (off), the origin -20 puts it 20 below */
	ca_reset(); S = calloc(1, sizeof *S);
	mk(1, 0, 0, 0, CW, CH, 1, 0, 0, 255, 255, 255);
	mk(2, 1, 0, 0, 100, 100, 0, 0, -20, -1, 0, 0);
	mk(3, 2, 0, 0, 10, 10, 0, 0, 0, 255, 0, 0);
	paint();
	CHECK(at(5, 25) == RED && at(5, 15) != RED, "flipped clip view, origin -20: content 20 below the top: %06x / %06x", at(5, 25), at(5, 15));

	/* 5. a flipped parent at depth 0 (a hosting view's root): children measure from the top */
	ca_reset(); S = calloc(1, sizeof *S);
	mk(1, 0, 0, 0, CW, CH, 1, 0, 0, 255, 255, 255);
	mk(2, 1, 20, 30, 40, 50, 0, 0, 0, 0, 0, 255);
	paint();
	CHECK(at(30, 35) == BLUE && at(30, 25) != BLUE && at(30, 85) != BLUE, "flipped root: child 30 below the top: %06x %06x %06x", at(30, 35), at(30, 25), at(30, 85));

	/* 6. two flips cancel: a flipped child of a flipped parent measures from the bottom again */
	ca_reset(); S = calloc(1, sizeof *S);
	mk(1, 0, 0, 0, CW, CH, 0, 0, 0, 255, 255, 255);
	mk(2, 1, 0, 0, 200, 200, 1, 0, 0, -1, 0, 0);
	mk(3, 2, 0, 0, 100, 100, 1, 0, 0, -1, 0, 0);		/* flipped within flipped: unflipped */
	mk(4, 3, 10, 10, 20, 20, 0, 0, 0, 255, 0, 0);
	paint();
	/* the layer 2 is flipped: its sublayer 3 is at the top of it (canvas rows CH - 200 .. CH - 100); 3 is flipped again, so its child measures from 3's bottom (row CH - 100): 10 .. 30 above, rows CH - 130 .. CH - 110 */
	CHECK(at(15, CH - 120) == RED && at(15, CH - 90) != RED && at(15, CH - 150) != RED, "two flips: child measures from the bottom: %06x %06x %06x", at(15, CH - 120), at(15, CH - 90), at(15, CH - 150));


	/* 7. masksToBounds (bit 0x100 of the flag word): the children of the clip view are cut at its bounds, also a flipped one with a bounds origin; a hidden layer (0x400) and its sublayers are not drawn */
	ca_reset(); S = calloc(1, sizeof *S);
	mk(1, 0, 0, 0, CW, CH, 0, 0, 0, 255, 255, 255);
	mk(2, 1, 0, 0, 300, 200, 1, 0, 0, -1, 0, 0);					/* scroll view */
	mk(3, 2, 0, 0, 300, 172, 0, 0, -28, -1, 0, 0);					/* clip view, bottom 172 of the 200, bounds origin -28 */
	flags(3, 0x100);
	mk(4, 3, 0, 0, 300, 600, 0, 0, 0, 0, 255, 0);					/* a document taller than the clip view, green */
	mk(5, 2, 0, 0, 300, 28, 0, 0, 0, 255, 255, 0);					/* the header on top, yellow */
	paint();
	CHECK(at(100, CH - 200 + 10) == YELLOW, "clip: header: %06x", at(100, CH - 200 + 10));
	/* the clip view's frame is (0,0,300,172) from the top of the scroll view: rows 0..172 of the scroll view's 200 high area; the document starts 28 below the clip's top and is cut at 172 */
	CHECK(at(100, CH - 200 + 100) == GREEN, "clip: document inside: %06x", at(100, CH - 200 + 100));
	CHECK(at(100, CH - 200 + 172 + 5) == 0xffffff, "clip: nothing below the clip view's bounds: %06x", at(100, CH - 200 + 177));
	CHECK(at(100, CH - 5) == 0xffffff, "clip: the document does not run below the scroll view: %06x", at(100, CH - 5));
	/* the same without the flag: the document runs on */
	find(3)->unk[2] &= ~0x100u; paint();
	CHECK(at(100, CH - 200 + 172 + 5) != 0xffffff, "unclipped: the document runs on: %06x", at(100, CH - 200 + 177));
	flags(3, 0x100); flags(4, 0x400); paint();
	CHECK(at(100, CH - 200 + 100) != GREEN, "hidden: the document is not drawn: %06x", at(100, CH - 200 + 100));


	/* 8. the layer tree AppKit committed for the Cocoa Finder's list view (test/data/finder-list-layers.txt: the layers of FCListContent, dumped by the Finder with /tmp/finder-debug: class, frame, bounds, position and
	 * the flags geometryFlipped / masksToBounds / hidden; the anchor point is 0 when the position is the frame's origin, else 0.5): the rows come out in order from the top, below the header, inside the clip view, the
	 * scroll view's content does not run over the header, and the hidden layers do not show.  The rows and some views get a colour so that they can be told apart. */
	{
		FILE *f = fopen("test/data/finder-list-layers.txt", "r"); if (!f) f = fopen("data/finder-list-layers.txt", "r");
		CHECK(f != NULL, "fixture missing");
		if (f) {
			ca_reset(); S = calloc(1, sizeof *S);
			char line[1024]; uint64_t stack[64]; int nrow = 0, nid = 0; uint64_t table = 0, headerclip = 0, firstrow = 0; int rowtop[8];
			static const int pal[6][3] = { { 255, 0, 0 }, { 0, 255, 0 }, { 0, 0, 255 }, { 255, 255, 0 }, { 0, 255, 255 }, { 255, 0, 255 } };
			while (fgets(line, sizeof line, f)) {
				int ind = 0; while (line[ind] == ' ') ind++;
				double fx, fy, fw, fh, bx, by, bw, bh, px, py; int gf, mtb, hid; char *q = strstr(line, "frame={{");
				if (!q || sscanf(q, "frame={{%lf, %lf}, {%lf, %lf}} bounds={{%lf, %lf}, {%lf, %lf}} position={%lf, %lf} gf=%d mtb=%d hidden=%d", &fx, &fy, &fw, &fh, &bx, &by, &bw, &bh, &px, &py, &gf, &mtb, &hid) != 13) continue;
				int depth = ind / 2; uint64_t id = ++nid; layer_t *l = get(id);
				double ax = fw > 0 ? (px - fx) / fw : 0;		/* anchor 0 or 0.5 */
				l->w = fw; l->h = fh; l->dd[0] = px; l->dd[1] = py; l->dd[2] = bx; l->dd[3] = by; l->dd[4] = bw; l->dd[5] = bh;
				l->unk[0] = 0xff; l->unk[2] = (gf ? CA_FLIPPED : 0) | (mtb ? CA_MASKS_TO_BOUNDS : 0) | (hid ? CA_HIDDEN : 0);
				if (ax < 0.25) l->unk[3] = 1u << 24;		/* anchor point 0, 0 */
				if (depth > 0) { layer_t *p = find(stack[depth - 1]); p->subs[p->nsubs++] = id; }
				stack[depth] = id;
				if (strstr(line, "view=NSTableRowView") && nrow < 6) { const int *c = pal[nrow]; l->any_col = 1; l->col[0] = c[0] / 255.0f; l->col[1] = c[1] / 255.0f; l->col[2] = c[2] / 255.0f; l->col[3] = l->col[4] = 1; if (nrow == 0) firstrow = id; rowtop[nrow < 8 ? nrow : 7] = (int)fy; nrow++; }
				if (strstr(line, "view=NSTableView ")) { l->any_col = 1; l->col[0] = l->col[1] = l->col[2] = 0.8f; l->col[3] = l->col[4] = 1; table = id; }
				if (strstr(line, "view=NSClipView") && fh < 40) { l->any_col = 1; l->col[0] = 0.5f; l->col[2] = 0.5f; l->col[3] = l->col[4] = 1; headerclip = id; }
			}
			fclose(f);
			CHECK(nrow == 5 && table && headerclip && firstrow, "fixture: %d rows", nrow);
			layer_t *root = find(1); root->unk[0] = 0xff; root->any_col = 1; root->col[0] = root->col[1] = root->col[2] = 1; root->col[3] = root->col[4] = 1;
			paint();
			/* the canvas is 720 x 436: the scroll view fills it.  The header clip view (705 x 28) is at the top; the table is 28 below it (bounds origin y -28) */
			CHECK(at(300, 10) == 0x800080 || at(300, 10) == 0xff00ff || at(300, 10) == 0x7f007f || at(300, 10) == 0x800080, "list fixture: the header clip view is at the top: %06x", at(300, 10));
			for (int i = 0; i < 5; i++) {
				int y = 28 + rowtop[i] + 12; uint32_t want = ((uint32_t)pal[i][0] << 16) | (pal[i][1] << 8) | pal[i][2];
				CHECK(at(300, y) == want, "list fixture: row %d (frame y %d) at screen y %d is %06x, want %06x", i, rowtop[i], y, at(300, y), want);
			}
			CHECK(at(300, 28 + 5 - 3) == 0xcccccc, "list fixture: the table above the first row: %06x", at(300, 30));
			CHECK(at(300, 28 + rowtop[4] + 24 + 20) == 0xcccccc, "list fixture: the table background below the last row: %06x", at(300, 28 + rowtop[4] + 44));
		}
	}

	if (!fail) printf("scroll: all checks passed\n");
	return fail != 0;
}

/* A window drawn through libwsclient only: the first program of "no Apple byte" (docs: NO-MAC-ROADMAP.md, M1).
 * Plain C on libSystem + libwsclient; no framework.  Draws a panel and the word "pearOS" with a 5x7 block font, then
 * stays until a key is pressed in it or `seconds` (argument, default 30) pass. */
#include "ws_client.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { W = 520, H = 320 };

static void fill(ws_surface *s, int x, int y, int w, int h, uint32_t argb)
{
	for (int j = y; j < y + h && j < s->h; j++) {
		uint32_t *row = (uint32_t *)(s->px + (size_t)j * s->stride);
		for (int i = x; i < x + w && i < s->w; i++) row[i] = argb;
	}
}

/* glyphs of the one word, 5 columns, 7 rows, bit 4 = left */
static const struct { char c; uint8_t r[7]; } font[] = {
	{ 'p', { 0x00, 0x00, 0x1e, 0x11, 0x1e, 0x10, 0x10 } }, { 'e', { 0x00, 0x00, 0x0e, 0x11, 0x1f, 0x10, 0x0e } },
	{ 'a', { 0x00, 0x00, 0x0e, 0x01, 0x0f, 0x11, 0x0f } }, { 'r', { 0x00, 0x00, 0x16, 0x19, 0x10, 0x10, 0x10 } },
	{ 'O', { 0x0e, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0e } }, { 'S', { 0x0f, 0x10, 0x10, 0x0e, 0x01, 0x01, 0x1e } },
};

static void text(ws_surface *s, int x, int y, int k, const char *t, uint32_t argb)
{
	for (; *t; t++, x += 6 * k)
		for (size_t g = 0; g < sizeof font / sizeof *font; g++)
			if (font[g].c == *t)
				for (int r = 0; r < 7; r++)
					for (int c = 0; c < 5; c++)
						if (font[g].r[r] & (0x10 >> c)) fill(s, x + c * k, y + r * k, k, k, argb);
}

int main(int argc, char **argv)
{
	int seconds = argc > 1 ? atoi(argv[1]) : 30;
	ws_conn *c = ws_connect(NULL);
	if (!c) { fprintf(stderr, "pearwindow: no window server (WS_SOCKET)\n"); return 1; }
	ws_win w;
	if (ws_win_create(c, (ws_rect){ 380, 220, W, H }, 0, &w)) { fprintf(stderr, "pearwindow: cannot create a window\n"); return 1; }
	fill(w.px, 0, 0, W, H, 0xfff5f5f7);
	fill(w.px, 0, 0, W, 34, 0xffe4e4e8);
	fill(w.px, 14, 11, 12, 12, 0xffff5f57);
	fill(w.px, 34, 11, 12, 12, 0xfffebc2e);
	fill(w.px, 54, 11, 12, 12, 0xff28c840);
	text(w.px, 86, 110, 10, "pearOS", 0xff1d1d1f);
	fill(w.px, 86, 210, 350, 8, 0xff007aff);
	ws_win_order(c, &w, 1, 0);
	ws_win_shadow(c, &w, 12, 1);
	ws_win_flush(c, &w);
	printf("pearwindow: window %u on screen, pid %d\n", (unsigned)w.id, (int)getpid());
	fflush(stdout);
	for (int i = 0; i < seconds * 10; i++) {
		ws_event e;
		if (ws_conn_next_pushed_event(c, 100, &e) && e.key && e.type == 10) break;
		usleep(100000);
	}
	ws_win_release(c, &w);
	ws_disconnect(c);
	printf("pearwindow: done\n");
	return 0;
}

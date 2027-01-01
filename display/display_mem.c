/* SPDX-License-Identifier: BSD-2-Clause
 * A display in memory for tests of WindowServerDisplay (ws_backend.h): WSD_MEM_SIZE=WxH (1280x800), each present is written to WSD_MEM_DUMP (a PPM file) when set. */
#include "ws_backend.h"
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

struct ws_kms { int p[2]; ws_surface *s; };

ws_kms *ws_kms_open(const char *card, int *w, int *h)
{
	(void)card;
	const char *sz = getenv("WSD_MEM_SIZE");
	ws_kms *k = calloc(1, sizeof *k);
	*w = 1280; *h = 800;
	if (sz) sscanf(sz, "%dx%d", w, h);
	if (!k || pipe(k->p) || !(k->s = ws_surface_new(*w, *h))) { free(k); return NULL; }
	return k;
}
int ws_kms_fd(ws_kms *k) { return k->p[0]; }
void ws_kms_pause(ws_kms *k) { (void)k; }				/* no console to leave */
int ws_kms_resume(ws_kms *k) { (void)k; return 0; }
ws_surface *ws_kms_back(ws_kms *k) { return k->s; }
int ws_kms_present_ready(ws_kms *k) { (void)k; return 1; }
int ws_kms_present_rect(ws_kms *k, int x, int y, int w, int h)
{
	(void)x; (void)y; (void)w; (void)h;
	const char *out = getenv("WSD_MEM_DUMP");
	FILE *f = out ? fopen(out, "wb") : NULL;
	if (!f) return 0;
	fprintf(f, "P6\n%d %d\n255\n", k->s->w, k->s->h);
	for (int r = 0; r < k->s->h; r++)
		for (int c = 0; c < k->s->w; c++) {
			const uint8_t *p = k->s->px + (size_t)r * k->s->stride + (size_t)c * 4;
			uint8_t rgb[3] = { p[2], p[1], p[0] };
			fwrite(rgb, 1, 3, f);
		}
	fclose(f);
	return 0;
}
int ws_kms_present(ws_kms *k) { return ws_kms_present_rect(k, 0, 0, 0, 0); }
int ws_kms_cursor_supported(ws_kms *k) { (void)k; return 0; }
int ws_kms_cursor_set(ws_kms *k, const ws_surface *img, int hx, int hy) { (void)k; (void)img; (void)hx; (void)hy; return -1; }
int ws_kms_cursor_move(ws_kms *k, int x, int y) { (void)k; (void)x; (void)y; return -1; }
int ws_kms_handle_events(ws_kms *k) { (void)k; return 0; }
int ws_kms_poll_mode(ws_kms *k, int *w, int *h) { (void)k; (void)w; (void)h; return 0; }
int ws_kms_set_mode(ws_kms *k, int *w, int *h) { (void)k; (void)w; (void)h; return -1; }
void ws_kms_close(ws_kms *k) { if (!k) return; ws_surface_free(k->s); close(k->p[0]); close(k->p[1]); free(k); }
int ws_kms_flips(ws_kms *k) { (void)k; return 0; }
int ws_kms_buffer(ws_kms *k, int i, int *fd, uint64_t *off, uint64_t *size, uint32_t *stride, int *back) { (void)k; (void)i; (void)fd; (void)off; (void)size; (void)stride; (void)back; return -1; }

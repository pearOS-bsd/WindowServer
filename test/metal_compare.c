/* SPDX-License-Identifier: BSD-2-Clause
 * The Metal compositor against the software compositor on the same scenes, and their frame times.  Runs on macOS (the Mac's GPU) and on pearOS
 * (Metal.framework over PearMetalDriver).   metal_compare OUTDIR [frames]    (compositor.metallib beside the program)
 * Writes OUTDIR/{scene}-sw.ppm and {scene}-metal.ppm; prints the difference per channel of 255 and milliseconds per frame.  The glass scene's
 * software picture uses the helper's shaders only when there is one: compare its metal picture between machines. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include "ws.h"
#include "ws_metal.h"

#define SW 1920
#define SH 1080

static double now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
void ws_glass_luma(int owner, uint64_t id, float luma) { (void)owner; (void)id; (void)luma; }	/* the server sends it to SwiftUI (wsd.c) */

static ws_wid window(ws_server *s, ws_rect f, int kind, int level, int shadow, int radius)
{
	ws_wid id = ws_create_window(s, f);
	ws_surface *b = ws_window_backing(s, id);
	for (int y = 0; y < b->h; y++) for (int x = 0; x < b->w; x++) {
		uint8_t *p = b->px + (size_t)y * b->stride + (size_t)x * 4;
		if (kind == 0) { p[0] = (uint8_t)(x * 255 / b->w); p[1] = (uint8_t)(y * 255 / b->h); p[2] = (uint8_t)((((x / 40) ^ (y / 40)) & 1) ? 220 : 60); p[3] = 255; }	/* a desktop picture */
		else if (kind == 1) { int bar = y < 40, line = !bar && (y / 24) % 2 && x > 30 && x < b->w - 30 && y % 24 < 8; uint8_t v = bar ? 225 : line ? 60 : 250; p[0] = p[1] = p[2] = v; p[3] = 255; }
		else { int a = 40 + x * 200 / b->w; p[0] = (uint8_t)(200 * a / 255); p[1] = (uint8_t)(90 * a / 255); p[2] = (uint8_t)(30 * a / 255); p[3] = (uint8_t)a; }	/* translucent, premultiplied */
	}
	ws_set_window_level(s, id, level);
	if (shadow) ws_set_window_shadow(s, id, radius, 1);
	if (radius) ws_set_window_corner_radius(s, id, radius);
	ws_order_window(s, id, WS_ABOVE, 0);
	ws_window_damage(s, id, NULL);
	return id;
}

struct scene { ws_server *s; ws_wid w[16]; int n; };

static struct scene build(const char *name)
{
	struct scene c = { ws_server_new(SW, SH), { 0 }, 0 };
	c.w[c.n++] = window(c.s, (ws_rect){ 0, 0, SW, SH }, 0, -20, 0, 0);
	if (!strcmp(name, "bench")) {
		for (int i = 0; i < 8; i++) c.w[c.n++] = window(c.s, (ws_rect){ 100 + i * 120, 80 + i * 40, 900, 610 }, 1, 0, 1, 12);
		return c;
	}
	c.w[c.n++] = window(c.s, (ws_rect){ 120, 100, 800, 500 }, 1, 0, 1, 16);
	c.w[c.n++] = window(c.s, (ws_rect){ 500, 320, 760, 460 }, 1, 0, 1, 26);
	c.w[c.n++] = window(c.s, (ws_rect){ 1300, 120, 420, 300 }, 2, 0, 0, 0);
	c.w[c.n++] = window(c.s, (ws_rect){ 1240, 500, 500, 320 }, 1, 0, 1, 10);
	if (!strcmp(name, "plain")) {
		ws_set_window_alpha(c.s, c.w[2], 0.8f);
		ws_set_window_brightness(c.s, c.w[4], 0.6f);
		c.w[c.n++] = window(c.s, (ws_rect){ 200, 700, 300, 200 }, 1, 0, 0, 0);
		const float rot[6] = { 0.9397f, 0.342f, -0.342f, 0.9397f, 40, 10 };
		ws_set_window_transform(c.s, c.w[5], rot);
	} else if (!strcmp(name, "blur")) {	/* SetWindowBackgroundBlurRadius: the kernels differ */
		ws_set_window_blur(c.s, c.w[3], 30, 0, 0);
		ws_move_window(c.s, c.w[3], 700, 380);
	} else {	/* glass: a bar like the Dock's, a panel, and two circles that melt */
		ws_wid d = window(c.s, (ws_rect){ 460, 940, 1000, 100 }, 2, 20, 0, 0);
		memset(ws_window_backing(c.s, d)->px, 0, ws_window_backing(c.s, d)->stride * 100);
		ws_wid p = window(c.s, (ws_rect){ 700, 150, 460, 300 }, 2, 20, 0, 0);
		memset(ws_window_backing(c.s, p)->px, 0, ws_window_backing(c.s, p)->stride * 300);
		static float par[WS_GLASS_KEYS][4]; static unsigned char set[WS_GLASS_KEYS];
		ws_set_window_glass_slot(c.s, d, 0, (ws_rect){ 10, 10, 980, 80 }, 30, 9);
		ws_set_window_glass_params(c.s, d, 0, (const float (*)[4])par, set, 0, 0, NULL, 0, 0);
		ws_set_window_glass_slot(c.s, p, 0, (ws_rect){ 10, 10, 440, 280 }, 34, 9);
		ws_set_window_glass_params(c.s, p, 0, (const float (*)[4])par, set, 20, 0, NULL, 0, 0);
		c.w[c.n++] = d; c.w[c.n++] = p;
	}
	return c;
}

static void compare(const char *scene, const ws_surface *a, const ws_surface *b)
{
	double sum = 0; long over = 0; int max = 0;
	for (int y = 0; y < a->h; y++) for (int x = 0; x < a->w; x++) {
		int worst = 0;
		for (int k = 0; k < 3; k++) { int d = abs((int)a->px[(size_t)y * a->stride + (size_t)x * 4 + k] - (int)b->px[(size_t)y * b->stride + (size_t)x * 4 + k]); sum += d; if (d > worst) worst = d; }
		if (worst > max) max = worst;
		if (worst > 2) over++;
	}
	printf("%s: metal against software: max %d, mean %.4f, %.4f %% of pixels over 2\n", scene, max, sum / (3.0 * a->w * a->h), 100.0 * over / (a->w * (double)a->h));
}

static int cmpd(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }
static double median(double *v, int n) { qsort(v, (size_t)n, sizeof *v, cmpd); return v[n / 2]; }

int main(int argc, char **argv)
{
	if (argc < 2) { fprintf(stderr, "usage: metal_compare OUTDIR [frames]\n"); return 64; }
	int frames = argc > 2 ? atoi(argv[2]) : 100, bad = 0;
	if (frames < 1) frames = 1;
	mkdir(argv[1], 0755);
	ws_metal *m = wsm_create(NULL);
	if (!m) { printf("no Metal compositor\n"); return 1; }
	printf("%s\n", wsm_describe(m));
	const char *names[] = { "plain", "blur", "glass" };
	for (int i = 0; i < 3; i++) {
		struct scene a = build(names[i]);
		ws_surface *sw = ws_surface_new(SW, SH), *mt = ws_surface_new(SW, SH);
		ws_compose_scene_full(a.s, sw);
		int rc = wsm_render(m, a.s, mt);
		char path[1024];
		snprintf(path, sizeof path, "%s/%s-sw.ppm", argv[1], names[i]); ws_write_ppm(sw, path);
		if (rc) { printf("%s: Metal returned %d %s\n", names[i], rc, wsm_unsupported(m)); bad = 1; }
		else {
			snprintf(path, sizeof path, "%s/%s-metal.ppm", argv[1], names[i]); ws_write_ppm(mt, path);
			compare(names[i], sw, mt);
			/* only the damage: a window moves, the frame must be the one drawn in full */
			ws_move_window(a.s, a.w[2], 560, 360);
			ws_compose_scene_full(a.s, sw);
			if (wsm_render(m, a.s, mt) == 0) { printf("after a move, "); compare(names[i], sw, mt); }
			/* pixels that change without reported damage show with the next redraw of that area, as in the software compositor */
			ws_rect r = { 480, 300, 100, 60 };
			ws_fill(ws_window_backing(a.s, a.w[1]), r, 1.0f, 0.0f, 0.0f, 1.0f);
			ws_move_window(a.s, a.w[2], 564, 364);
			ws_compose_scene_full(a.s, sw);
			if (wsm_render(m, a.s, mt) == 0) { printf("pixels without damage, "); compare(names[i], sw, mt); }
		}
		ws_surface_free(sw); ws_surface_free(mt); ws_server_free(a.s);
	}
	/* frame times: 8 windows of 900x610 moving on ellipses; then one window's content changing in a small rectangle; then glass with a window moving under it */
	const char *bn[] = { "8 windows moving", "small damage", "glass, a window moving below" };
	for (int mode = 0; mode < 3; mode++) {
		for (int metal = 0; metal < 2; metal++) {
			struct scene c = build(mode == 2 ? "glass" : "bench");
			ws_surface *scr = ws_surface_new(SW, SH);
			double *t = calloc((size_t)frames, sizeof *t), *wait = calloc((size_t)frames, sizeof *wait), *gpu = calloc((size_t)frames, sizeof *gpu);
			if (metal) wsm_render(m, c.s, scr); else ws_compose_scene(c.s, scr);
			for (int f = 0; f < frames; f++) {
				if (mode == 0) for (int i = 0; i < 8; i++) ws_move_window(c.s, c.w[i + 1], (int)(SW / 2 - 450 + 220 * cos(f * 0.08 + i * 1.6)), (int)(SH / 2 - 305 + 160 * sin(f * 0.06 + i * 1.6)));
				else if (mode == 1) { ws_surface *b = ws_window_backing(c.s, c.w[8]); ws_rect r = { 100, 100 + f % 64, 200, 20 }; ws_fill(b, r, (f & 7) / 8.0f, 0.4f, 0.6f, 1); ws_window_damage(c.s, c.w[8], &r); }
				else ws_move_window(c.s, c.w[2], 500 + (int)(200 * sin(f * 0.1)), 320);
				double t0 = now_ms();
				if (metal) { if (wsm_render(m, c.s, scr) < 0) return 1; struct ws_metal_times mt; wsm_times(m, &mt); wait[f] = mt.wait_ms; gpu[f] = mt.gpu_ms; }
				else ws_compose_scene(c.s, scr);
				t[f] = now_ms() - t0;
			}
			if (metal) printf("%s: Metal %.2f ms (wait %.2f, GPU %.2f)\n", bn[mode], median(t, frames), median(wait, frames), median(gpu, frames));
			else printf("%s: software %.2f ms\n", bn[mode], median(t, frames));
			free(t); free(wait); free(gpu); ws_surface_free(scr); ws_server_free(c.s);
		}
	}
	wsm_destroy(m);
	return bad;
}

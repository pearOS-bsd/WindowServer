/* pws-probe: the Mac (Mach-O) half of the probe.  Window surfaces are IOSurfaces; the display is reached through pws-bridge, which hands
 * over its DRM descriptor so that the scan-out buffers are mapped here too.  The same source builds on macOS, where "bench" (no bridge)
 * gives the comparable CPU numbers.  BSD-2-Clause.
 *   pws-probe bench [n]                         fill, copy and compose on the CPU, no display
 *   pws-probe ping|direct|compose|cpu|gl|socket [n]    n frames through the bridge; PWS_DIRTY=1 redraws every window each frame;
 *                                               PWS_NOFINISH=1: gl without glFinish before the flip;
 *                                               PWS_DUMP=1 writes the last frame to /var/run/pws-bridge.ppm */
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <err.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <CoreFoundation/CoreFoundation.h>
#include <IOSurface/IOSurfaceRef.h>
#include "bridge.h"

#define NWIN 8
#define WW 900
#define WH 610

static int sock = -1, sw = 1920, sh = 1080;
static struct pws_hello hi;
static uint8_t *scan[2];
static IOSurfaceRef win[NWIN];

static uint64_t now_ns(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }

static int cmp(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }

static void report(const char *name, double *v, int n)
{
	double sum = 0;
	if (n <= 0) return;
	for (int i = 0; i < n; i++) sum += v[i];
	qsort(v, n, sizeof *v, cmp);
	printf("  %-22s mean %8.3f  median %8.3f  p95 %8.3f  max %8.3f ms\n", name, sum / n, v[n / 2], v[n * 95 / 100], v[n - 1]);
}

static void set_int(CFMutableDictionaryRef d, CFStringRef k, int v)
{
	CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &v);
	CFDictionarySetValue(d, k, n); CFRelease(n);
}

static IOSurfaceRef surface(int w, int h)
{
	CFMutableDictionaryRef d = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	set_int(d, kIOSurfaceWidth, w); set_int(d, kIOSurfaceHeight, h);
	set_int(d, kIOSurfaceBytesPerElement, 4); set_int(d, kIOSurfacePixelFormat, 'BGRA');
	IOSurfaceRef s = IOSurfaceCreate(d);
	CFRelease(d);
	if (!s) errx(1, "IOSurfaceCreate %dx%d failed", w, h);
	return s;
}

/* a window's picture: a plain body with a title bar, its colour by window and frame (so that a change is visible) */
static void draw(uint8_t *p, size_t stride, int w, int h, int id, int frame)
{
	static const uint32_t col[NWIN] = { 0xffd04848, 0xff48a050, 0xff4868d0, 0xffd0a030, 0xff9050c0, 0xff30a8b0, 0xffd06090, 0xff808890 };
	uint32_t body = col[id % NWIN] + (uint32_t)(frame & 31) * 0x010101u;
	for (int y = 0; y < h; y++) {
		uint32_t *row = (uint32_t *)(p + (size_t)y * stride), c = y < 40 ? 0xfff0f0f0u : body;
		for (int x = 0; x < w; x++) row[x] = c;
	}
}

static void draw_win(int i, int frame)
{
	IOSurfaceLock(win[i], 0, NULL);
	draw(IOSurfaceGetBaseAddress(win[i]), IOSurfaceGetBytesPerRow(win[i]), WW, WH, i, frame);
	IOSurfaceUnlock(win[i], 0, NULL);
}

/* the scene of WindowServer's test/bench_fps.c: windows that move on ellipses */
static void place(struct pws_compose *c, double t)
{
	c->n = NWIN;
	for (int i = 0; i < NWIN; i++) {
		c->layer[i].surface = IOSurfaceGetID(win[i]);
		c->layer[i].x = (int)(sw / 2 - WW / 2 + 220 * cos(t * 1.7 + i * 1.6));
		c->layer[i].y = (int)(sh / 2 - WH / 2 + 160 * sin(t * 1.3 + i * 1.6));
	}
}

static void compose_here(uint8_t *dst, size_t stride, const struct pws_compose *c)
{
	for (int y = 0; y < sh; y++) { uint32_t *row = (uint32_t *)(dst + (size_t)y * stride); for (int x = 0; x < sw; x++) row[x] = 0xff303030u; }
	for (uint32_t i = 0; i < c->n; i++) {
		const uint8_t *src = IOSurfaceGetBaseAddress(win[i]);
		size_t bpr = IOSurfaceGetBytesPerRow(win[i]);
		int x0 = c->layer[i].x, y0 = c->layer[i].y, xs = x0 < 0 ? -x0 : 0, ys = y0 < 0 ? -y0 : 0;
		int w = x0 + WW > sw ? sw - x0 : WW, h = y0 + WH > sh ? sh - y0 : WH;
		for (int y = ys; y < h; y++)
			if (w > xs) memcpy(dst + (size_t)(y0 + y) * stride + (size_t)(x0 + xs) * 4, src + (size_t)y * bpr + (size_t)xs * 4, (size_t)(w - xs) * 4);
	}
}

static void io_all(int wr, void *p, size_t n)
{
	uint8_t *b = p;
	while (n) { ssize_t r = wr ? write(sock, b, n) : read(sock, b, n); if (r <= 0) err(1, "bridge connection"); b += r; n -= r; }
}

static void call(uint32_t op, void *body, uint32_t len, struct pws_done *d)
{
	struct pws_req r = { op, len };
	io_all(1, &r, sizeof r);
	if (len) io_all(1, body, len);
	io_all(0, d, sizeof *d);
	if (d->status) errx(1, "the bridge answered %u (%s)", d->status, strerror(d->status));
}

static void connect_bridge(void)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	strlcpy(a.sun_path, PWS_SOCKET, sizeof a.sun_path);
	sock = socket(AF_UNIX, SOCK_STREAM, 0);
	if (connect(sock, (struct sockaddr *)&a, sizeof a)) err(1, "connect %s", PWS_SOCKET);
	struct pws_req r = { PWS_HELLO, 0 };
	io_all(1, &r, sizeof r);
	union { struct cmsghdr c; char b[CMSG_SPACE(sizeof(int))]; } u;
	struct iovec io = { &hi, sizeof hi };
	struct msghdr m = { .msg_iov = &io, .msg_iovlen = 1, .msg_control = u.b, .msg_controllen = sizeof u.b };
	if (recvmsg(sock, &m, 0) != sizeof hi) err(1, "hello");
	struct cmsghdr *c = CMSG_FIRSTHDR(&m);
	if (!c || c->cmsg_type != SCM_RIGHTS) errx(1, "no descriptor from the bridge");
	int fd; memcpy(&fd, CMSG_DATA(c), sizeof fd);
	sw = hi.width; sh = hi.height;
	for (int i = 0; i < 2; i++) {
		scan[i] = mmap(NULL, hi.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)hi.offset[i]);
		if (scan[i] == MAP_FAILED) err(1, "mmap of scan-out buffer %d", i);
	}
	printf("bridge: %ux%u, GL %s\n", hi.width, hi.height, hi.gl ? hi.renderer : "no");
}

/* CPU costs without any display: the same code on macOS and pearOS */
static void bench(int n)
{
	double *a = calloc(n, sizeof *a), *b = calloc(n, sizeof *b), *c = calloc(n, sizeof *c);
	IOSurfaceRef screen = surface(sw, sh);
	size_t bytes = (size_t)sw * sh * 4;
	uint8_t *copy = malloc(bytes);
	memset(copy, 1, bytes);
	struct pws_compose sc = { 0 };
	for (int i = 0; i < n; i++) {
		place(&sc, i / 60.0);
		IOSurfaceLock(screen, 0, NULL);
		uint8_t *p = IOSurfaceGetBaseAddress(screen);
		size_t bpr = IOSurfaceGetBytesPerRow(screen);
		uint64_t t0 = now_ns(); draw(p, bpr, sw, sh, 0, i);
		uint64_t t1 = now_ns(); memcpy(copy, p, bpr * sh < bytes ? bpr * sh : bytes);
		uint64_t t2 = now_ns(); compose_here(p, bpr, &sc);
		uint64_t t3 = now_ns();
		IOSurfaceUnlock(screen, 0, NULL);
		a[i] = (t1 - t0) / 1e6; b[i] = (t2 - t1) / 1e6; c[i] = (t3 - t2) / 1e6;
	}
	printf("bench: %dx%d, %d frames (copy check %d)\n", sw, sh, n, copy[100]);
	report("fill a frame", a, n);
	report("copy a frame", b, n);
	report("compose 8 windows", c, n);
}

int main(int argc, char **argv)
{
	const char *mode = argc > 1 ? argv[1] : "bench";
	int n = argc > 2 ? atoi(argv[2]) : 600, dirty = getenv("PWS_DIRTY") != NULL;
	for (int i = 0; i < NWIN; i++) { win[i] = surface(WW, WH); draw_win(i, 0); }
	if (!strcmp(mode, "bench")) { bench(n); return 0; }
	connect_bridge();
	double *total = calloc(n, sizeof *total), *drawn = calloc(n, sizeof *drawn), *comp = calloc(n, sizeof *comp), *fl = calloc(n, sizeof *fl), *period = calloc(n, sizeof *period);
	struct pws_done d = { .back = hi.back };
	struct pws_compose sc = { .nofinish = getenv("PWS_NOFINISH") != NULL };
	uint8_t *own = NULL;
	if (!strcmp(mode, "socket")) own = malloc((size_t)sw * sh * 4);
	uint64_t start = now_ns(), last_flip = 0;
	for (int i = 0; i < n; i++) {
		uint64_t t0 = now_ns(), t1;
		place(&sc, (t0 - start) / 1e9);
		if (dirty) for (int w = 0; w < NWIN; w++) draw_win(w, i);
		for (int w = 0; w < NWIN; w++) sc.layer[w].dirty = dirty;
		if (!strcmp(mode, "ping")) { t1 = now_ns(); call(PWS_PING, NULL, 0, &d); }
		else if (!strcmp(mode, "direct")) { draw(scan[d.back], hi.stride, sw, sh, 2, i); t1 = now_ns(); call(PWS_PRESENT, NULL, 0, &d); }
		else if (!strcmp(mode, "compose")) { compose_here(scan[d.back], hi.stride, &sc); t1 = now_ns(); call(PWS_PRESENT, NULL, 0, &d); }
		else if (!strcmp(mode, "socket")) { compose_here(own, (size_t)sw * 4, &sc); t1 = now_ns(); call(PWS_PIXELS, own, sw * sh * 4, &d); }
		else if (!strcmp(mode, "cpu")) { t1 = now_ns(); call(PWS_COMPOSE_CPU, &sc, sizeof sc, &d); }
		else if (!strcmp(mode, "gl")) { t1 = now_ns(); call(PWS_COMPOSE_GL, &sc, sizeof sc, &d); }
		else errx(64, "unknown mode %s", mode);
		uint64_t t2 = now_ns();
		total[i] = (t2 - t0) / 1e6; drawn[i] = (t1 - t0) / 1e6; comp[i] = d.compose_ns / 1e6; fl[i] = d.flip_ns / 1e6;
		if (i) period[i - 1] = (d.flip_time_us - last_flip) / 1e3;
		last_flip = d.flip_time_us;
	}
	double secs = (now_ns() - start) / 1e9;
	printf("%s%s: %d frames in %.2f s = %.1f frames/s\n", mode, dirty ? " (dirty windows)" : "", n, secs, n / secs);
	report("frame (start to flip)", total, n);
	report("client drawing", drawn, n);
	report("bridge drawing", comp, n);
	report("flip (request to event)", fl, n);
	if (strcmp(mode, "ping")) report("flip to flip", period, n - 1);
	if (getenv("PWS_DUMP")) { call(PWS_DUMP, NULL, 0, &d); printf("  dumped /var/run/pws-bridge.ppm\n"); }
	return 0;
}

/* pws-bridge: the FreeBSD half of the probe.  It owns the display (DRM master) and the GPU; a Mach-O client asks it to show frames.
 *  - PRESENT: the client drew into a scan-out buffer itself (it maps the same GEM object: no copy between the processes), page flip.
 *  - COMPOSE_CPU / COMPOSE_GL: window surfaces are IOSurfaces of the client, opened here through /dev/iosurface (the same memory, no
 *    copy), composed into the next scan-out buffer by memcpy or by the GPU (GLES on EGL/GBM; the upload to a texture is a copy).
 *  - PIXELS: the client sends the whole frame through the socket (the copying baseline).
 * BSD-2-Clause. */
#include <sys/types.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <gbm.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include "bridge.h"
#include "iosurface_dev.h"

static int card = -1, iosurf = -1;
static uint32_t crtc, conn;
static drmModeModeInfo mode;
static struct { uint32_t handle, fb, pitch; uint64_t size, offset; uint8_t *map; } dumb[2];
static int back = 1;
static int flip_done; static uint64_t flip_us;

static struct gbm_device *gbm; static struct gbm_surface *gsurf;
static EGLDisplay edpy; static EGLSurface esurf; static EGLContext ectx;
static struct gbm_bo *shown;
static char renderer[96] = "none";

static struct surf { uint32_t id, w, h, bpr; size_t len; uint8_t *map; GLuint tex; } surfs[PWS_MAX_LAYERS * 2];

static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000u + t.tv_nsec; }

static void on_flip(int fd, unsigned seq, unsigned sec, unsigned usec, void *data)
{
	(void)fd; (void)seq; (void)data;
	flip_done = 1; flip_us = (uint64_t)sec * 1000000u + usec;
}

static int flip(uint32_t fb, struct pws_done *d)
{
	drmEventContext ev = { .version = 2, .page_flip_handler = on_flip };
	uint64_t t0 = now_ns();
	flip_done = 0;
	if (drmModePageFlip(card, crtc, fb, DRM_MODE_PAGE_FLIP_EVENT, NULL)) return errno;
	while (!flip_done) {
		struct pollfd p = { .fd = card, .events = POLLIN };
		if (poll(&p, 1, 1000) <= 0) return ETIMEDOUT;
		drmHandleEvent(card, &ev);
	}
	d->flip_ns = now_ns() - t0; d->flip_time_us = flip_us;
	return 0;
}

static void display_open(const char *path)
{
	if ((card = open(path, O_RDWR | O_CLOEXEC)) < 0) err(1, "%s", path);
	if (drmSetMaster(card)) warn("drmSetMaster");
	drmModeRes *res = drmModeGetResources(card);
	if (!res) err(1, "drmModeGetResources");
	drmModeConnector *c = NULL;
	for (int i = 0; i < res->count_connectors && !c; i++) {
		c = drmModeGetConnector(card, res->connectors[i]);
		if (c && (c->connection != DRM_MODE_CONNECTED || !c->count_modes)) { drmModeFreeConnector(c); c = NULL; }
	}
	if (!c) errx(1, "no connected connector");
	conn = c->connector_id; mode = c->modes[0];
	for (int i = 0; i < c->count_modes; i++)
		if (c->modes[i].hdisplay == 1920 && c->modes[i].vdisplay == 1080) { mode = c->modes[i]; break; }
	drmModeEncoder *e = c->encoder_id ? drmModeGetEncoder(card, c->encoder_id) : NULL;
	crtc = e && e->crtc_id ? e->crtc_id : res->crtcs[0];
	for (int i = 0; i < 2; i++) {
		struct drm_mode_create_dumb cd = { .width = mode.hdisplay, .height = mode.vdisplay, .bpp = 32 };
		if (drmIoctl(card, DRM_IOCTL_MODE_CREATE_DUMB, &cd)) err(1, "create dumb");
		dumb[i].handle = cd.handle; dumb[i].size = cd.size; dumb[i].pitch = cd.pitch;
		if (drmModeAddFB(card, cd.width, cd.height, 24, 32, cd.pitch, cd.handle, &dumb[i].fb)) err(1, "addfb");
		struct drm_mode_map_dumb md = { .handle = cd.handle };
		if (drmIoctl(card, DRM_IOCTL_MODE_MAP_DUMB, &md)) err(1, "map dumb");
		dumb[i].offset = md.offset;
		dumb[i].map = mmap(NULL, cd.size, PROT_READ | PROT_WRITE, MAP_SHARED, card, (off_t)md.offset);
		if (dumb[i].map == MAP_FAILED) err(1, "mmap scanout");
		memset(dumb[i].map, 0, cd.size);
	}
	if (drmModeSetCrtc(card, crtc, dumb[0].fb, 0, 0, &conn, 1, &mode)) err(1, "set crtc");
}

static GLuint shader(GLenum type, const char *src)
{
	GLuint s = glCreateShader(type); GLint ok;
	glShaderSource(s, 1, &src, NULL); glCompileShader(s); glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
	if (!ok) errx(1, "shader");
	return s;
}

static GLint u_rect;

static int gl_open(void)
{
	static const char *vs = "#version 300 es\nuniform vec4 r; out vec2 uv;\n"
	    "void main(){ vec2 p = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1)); uv = p; gl_Position = vec4(r.x + p.x * r.z, r.y - p.y * r.w, 0.0, 1.0); }\n";
	static const char *fs = "#version 300 es\nprecision mediump float; uniform sampler2D t; in vec2 uv; out vec4 c;\nvoid main(){ c = texture(t, uv); }\n";
	PFNEGLGETPLATFORMDISPLAYEXTPROC gpd = (void *)eglGetProcAddress("eglGetPlatformDisplayEXT");
	gbm = gbm_create_device(card);
	if (!gbm || !gpd) return -1;
	edpy = gpd(EGL_PLATFORM_GBM_KHR, gbm, NULL);
	if (!eglInitialize(edpy, NULL, NULL)) return -1;
	eglBindAPI(EGL_OPENGL_ES_API);
	EGLint ca[] = { EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 0, EGL_NONE };
	EGLConfig cfg[64]; EGLint n = 0, id = 0; int k;
	if (!eglChooseConfig(edpy, ca, cfg, 64, &n) || !n) return -1;
	for (k = 0; k < n; k++) if (eglGetConfigAttrib(edpy, cfg[k], EGL_NATIVE_VISUAL_ID, &id) && id == GBM_FORMAT_XRGB8888) break;
	if (k == n) return -1;
	gsurf = gbm_surface_create(gbm, mode.hdisplay, mode.vdisplay, GBM_FORMAT_XRGB8888, GBM_BO_USE_SCANOUT | GBM_BO_USE_RENDERING);
	if (!gsurf) return -1;
	esurf = eglCreateWindowSurface(edpy, cfg[k], (EGLNativeWindowType)gsurf, NULL);
	EGLint xa[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
	ectx = eglCreateContext(edpy, cfg[k], EGL_NO_CONTEXT, xa);
	if (esurf == EGL_NO_SURFACE || ectx == EGL_NO_CONTEXT || !eglMakeCurrent(edpy, esurf, esurf, ectx)) return -1;
	snprintf(renderer, sizeof renderer, "%s", glGetString(GL_RENDERER));
	GLuint p = glCreateProgram();
	glAttachShader(p, shader(GL_VERTEX_SHADER, vs)); glAttachShader(p, shader(GL_FRAGMENT_SHADER, fs));
	glLinkProgram(p); glUseProgram(p);
	u_rect = glGetUniformLocation(p, "r");
	return 0;
}

static struct surf *surface(uint32_t id)
{
	struct surf *s = NULL;
	for (size_t i = 0; i < sizeof surfs / sizeof surfs[0]; i++) {
		if (surfs[i].id == id) return &surfs[i];
		if (!surfs[i].id && !s) s = &surfs[i];
	}
	struct iosurf_open o = { .id = id };
	if (!s || (iosurf < 0 && (iosurf = open("/dev/iosurface", O_RDWR)) < 0) || ioctl(iosurf, IOSURF_IOC_OPEN, &o)) return NULL;
	s->len = (o.alloc_size + getpagesize() - 1) & ~(size_t)(getpagesize() - 1);
	s->map = mmap(NULL, s->len, PROT_READ, MAP_SHARED, o.fd, 0);
	close(o.fd);
	if (s->map == MAP_FAILED) return NULL;
	s->id = id; s->w = o.width; s->h = o.height; s->bpr = o.bytes_per_row; s->tex = 0;
	return s;
}

static void forget_surfaces(void)
{
	for (size_t i = 0; i < sizeof surfs / sizeof surfs[0]; i++) if (surfs[i].id) {
		if (surfs[i].tex) glDeleteTextures(1, &surfs[i].tex);
		munmap(surfs[i].map, surfs[i].len); memset(&surfs[i], 0, sizeof surfs[i]);
	}
}

static int compose_cpu(const struct pws_compose *c)
{
	uint8_t *dst = dumb[back].map; int W = mode.hdisplay, H = mode.vdisplay;
	for (int y = 0; y < H; y++) { uint32_t *row = (uint32_t *)(dst + (size_t)y * dumb[back].pitch); for (int x = 0; x < W; x++) row[x] = 0xff303030u; }
	for (uint32_t i = 0; i < c->n && i < PWS_MAX_LAYERS; i++) {
		struct surf *s = surface(c->layer[i].surface);
		if (!s) return ENOENT;
		int x0 = c->layer[i].x, y0 = c->layer[i].y, sx = x0 < 0 ? -x0 : 0, sy = y0 < 0 ? -y0 : 0;
		int w = (int)s->w, h = (int)s->h;
		if (x0 + w > W) w = W - x0;
		if (y0 + h > H) h = H - y0;
		for (int y = sy; y < h; y++)
			if (w > sx) memcpy(dst + (size_t)(y0 + y) * dumb[back].pitch + (size_t)(x0 + sx) * 4, s->map + (size_t)y * s->bpr + (size_t)sx * 4, (size_t)(w - sx) * 4);
	}
	return 0;
}

static int compose_gl(const struct pws_compose *c, struct pws_done *d)
{
	if (!gsurf) return ENOTSUP;
	uint64_t t0 = now_ns(); float W = mode.hdisplay, H = mode.vdisplay;
	glViewport(0, 0, mode.hdisplay, mode.vdisplay);
	glClearColor(0.19f, 0.19f, 0.19f, 1); glClear(GL_COLOR_BUFFER_BIT);
	for (uint32_t i = 0; i < c->n && i < PWS_MAX_LAYERS; i++) {
		struct surf *s = surface(c->layer[i].surface);
		if (!s) return ENOENT;
		int upload = c->layer[i].dirty || !s->tex;
		if (!s->tex) {
			glGenTextures(1, &s->tex); glBindTexture(GL_TEXTURE_2D, s->tex);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
			glTexImage2D(GL_TEXTURE_2D, 0, GL_BGRA_EXT, s->w, s->h, 0, GL_BGRA_EXT, GL_UNSIGNED_BYTE, NULL);
		}
		glBindTexture(GL_TEXTURE_2D, s->tex);
		if (upload) {
			glPixelStorei(GL_UNPACK_ROW_LENGTH, s->bpr / 4);
			glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, s->w, s->h, GL_BGRA_EXT, GL_UNSIGNED_BYTE, s->map);
		}
		glUniform4f(u_rect, c->layer[i].x / W * 2 - 1, 1 - c->layer[i].y / H * 2, s->w / W * 2, s->h / H * 2);
		glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
	}
	if (c->nofinish) glFlush(); else glFinish();	/* nofinish: the page flip waits for the drawing, compose_ns then counts the submission only */
	GLenum e = glGetError();
	if (e) { warnx("GL error 0x%x", e); return EIO; }
	d->compose_ns = now_ns() - t0;
	return 0;
}

static void bo_destroy(struct gbm_bo *bo, void *data) { (void)bo; drmModeRmFB(card, (uint32_t)(uintptr_t)data); }

static int present_gl(struct pws_done *d)
{
	if (!eglSwapBuffers(edpy, esurf)) return EIO;
	struct gbm_bo *bo = gbm_surface_lock_front_buffer(gsurf);
	if (!bo) return EIO;
	uint32_t fb = (uint32_t)(uintptr_t)gbm_bo_get_user_data(bo);
	if (!fb) {
		if (drmModeAddFB(card, mode.hdisplay, mode.vdisplay, 24, 32, gbm_bo_get_stride(bo), gbm_bo_get_handle(bo).u32, &fb)) return errno;
		gbm_bo_set_user_data(bo, (void *)(uintptr_t)fb, bo_destroy);
	}
	int e = flip(fb, d);
	if (shown) gbm_surface_release_buffer(gsurf, shown);
	shown = bo;
	return e;
}

/* the picture now on screen, as a PPM file: CPU buffers from the mapping, GL frames by composing once more and reading back */
static int dump(const struct pws_compose *c, int from_gl)
{
	int W = mode.hdisplay, H = mode.vdisplay;
	uint8_t *rgba = NULL;
	if (from_gl) {
		struct pws_done d;
		if (compose_gl(c, &d)) return EIO;
		rgba = malloc((size_t)W * H * 4);
		glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
	}
	FILE *f = fopen("/var/run/pws-bridge.ppm", "wb");
	if (!f) { free(rgba); return errno; }
	fprintf(f, "P6\n%d %d\n255\n", W, H);
	for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
		uint8_t px[3];
		if (from_gl) memcpy(px, rgba + ((size_t)(H - 1 - y) * W + x) * 4, 3);
		else { const uint8_t *p = dumb[back ^ 1].map + (size_t)y * dumb[back ^ 1].pitch + x * 4; px[0] = p[2]; px[1] = p[1]; px[2] = p[0]; }
		fwrite(px, 1, 3, f);
	}
	fclose(f); free(rgba);
	return 0;
}

static int read_all(int fd, void *p, size_t n)
{
	uint8_t *b = p;
	while (n) { ssize_t r = read(fd, b, n); if (r <= 0) { if (r < 0 && errno == EINTR) continue; return -1; } b += r; n -= r; }
	return 0;
}

static void hello(int fd)
{
	struct pws_hello h = { .width = mode.hdisplay, .height = mode.vdisplay, .stride = dumb[0].pitch, .gl = gsurf != NULL, .size = dumb[0].size,
	    .offset = { dumb[0].offset, dumb[1].offset }, .back = back };
	memcpy(h.renderer, renderer, sizeof h.renderer);
	union { struct cmsghdr c; char b[CMSG_SPACE(sizeof(int))]; } u;
	struct iovec io = { &h, sizeof h };
	struct msghdr m = { .msg_iov = &io, .msg_iovlen = 1, .msg_control = u.b, .msg_controllen = sizeof u.b };
	u.c.cmsg_level = SOL_SOCKET; u.c.cmsg_type = SCM_RIGHTS; u.c.cmsg_len = CMSG_LEN(sizeof(int));
	memcpy(CMSG_DATA(&u.c), &card, sizeof(int));
	if (sendmsg(fd, &m, 0) != sizeof h) warn("sendmsg");
}

static void serve(int fd)
{
	struct pws_req r;
	struct pws_compose last = { 0 }; int last_gl = 0;
	static uint8_t *pixels; static size_t npixels;
	while (!read_all(fd, &r, sizeof r)) {
		struct pws_done d = { 0 };
		struct pws_compose c = { 0 };
		if (r.op == PWS_PIXELS) {
			if (r.len != (uint64_t)mode.hdisplay * mode.vdisplay * 4) return;
			if (npixels < r.len) { pixels = realloc(pixels, r.len); npixels = r.len; }
			if (read_all(fd, pixels, r.len)) return;
		} else {
			if (r.len > sizeof c) return;
			if (r.len && read_all(fd, &c, r.len)) return;
		}
		switch (r.op) {
		case PWS_HELLO: hello(fd); continue;
		case PWS_PING: break;
		case PWS_PRESENT:
			if (!(d.status = flip(dumb[back].fb, &d))) back ^= 1;
			last_gl = 0;
			break;
		case PWS_PIXELS: {
			uint64_t t0 = now_ns();
			for (int y = 0; y < mode.vdisplay; y++) memcpy(dumb[back].map + (size_t)y * dumb[back].pitch, pixels + (size_t)y * mode.hdisplay * 4, mode.hdisplay * 4);
			d.compose_ns = now_ns() - t0;
			if (!(d.status = flip(dumb[back].fb, &d))) back ^= 1;
			last_gl = 0;
			break;
		}
		case PWS_COMPOSE_CPU: {
			uint64_t t0 = now_ns();
			d.status = compose_cpu(&c);
			d.compose_ns = now_ns() - t0;
			if (!d.status && !(d.status = flip(dumb[back].fb, &d))) back ^= 1;
			last_gl = 0;
			break;
		}
		case PWS_COMPOSE_GL:
			if (!(d.status = compose_gl(&c, &d))) d.status = present_gl(&d);
			last = c; last_gl = 1;
			break;
		case PWS_DUMP: d.status = dump(&last, last_gl); break;
		default: return;
		}
		d.back = back;
		if (write(fd, &d, sizeof d) != sizeof d) return;
	}
}

int main(int argc, char **argv)
{
	signal(SIGPIPE, SIG_IGN);
	display_open(argc > 1 ? argv[1] : "/dev/dri/card0");
	if (gl_open()) warnx("no GL: COMPOSE_GL is not available");
	int ls = socket(AF_UNIX, SOCK_STREAM, 0);
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	strlcpy(a.sun_path, PWS_SOCKET, sizeof a.sun_path);
	unlink(PWS_SOCKET);
	if (ls < 0 || bind(ls, (struct sockaddr *)&a, sizeof a) || listen(ls, 1)) err(1, PWS_SOCKET);
	chmod(PWS_SOCKET, 0600);	/* the client gets the display: root only in the probe */
	fprintf(stderr, "pws-bridge: %dx%d, GL %s, socket %s\n", mode.hdisplay, mode.vdisplay, renderer, PWS_SOCKET);
	for (;;) {
		int fd = accept(ls, NULL, NULL);
		if (fd < 0) continue;
		serve(fd);
		close(fd);
		forget_surfaces();
	}
}

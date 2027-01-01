/* The privacy indicator (see ws_indicator.h). */
#include "ws_indicator.h"
#include <string.h>
#include <stdlib.h>
#include <sys/types.h>
#ifdef __FreeBSD__
#include <sys/sysctl.h>
#include <sys/extattr.h>
#include <sys/user.h>
#include <unistd.h>
#elif defined(__APPLE__)
#include <sys/xattr.h>
#include <libproc.h>
#endif

#define MAXOWN 16
static struct { uint32_t owner; int kind; } regs[MAXOWN];
static unsigned gen;

int ws_ind_mask(void) { int m = 0; for (int i = 0; i < MAXOWN; i++) if (regs[i].owner) m |= regs[i].kind; return m; }
unsigned ws_ind_generation(void) { return gen; }

void ws_ind_owner_cleanup(uint32_t owner)
{
	for (int i = 0; i < MAXOWN; i++) if (regs[i].owner == owner) { regs[i].owner = 0; regs[i].kind = 0; gen++; }
}

static int ind_set(uint32_t owner, int kind, int on)
{
	int slot = -1;
	for (int i = 0; i < MAXOWN; i++) {
		if (regs[i].owner == owner && regs[i].kind == kind) { slot = i; break; }
		if (!regs[i].owner && slot < 0) slot = i;
	}
	if (slot < 0) return 0;                                  /* the table is full: refuse */
	if (!on) { if (regs[slot].owner == owner && regs[slot].kind == kind) { regs[slot].owner = 0; regs[slot].kind = 0; gen++; } return 1; }
	if (regs[slot].owner != owner) { regs[slot].owner = owner; regs[slot].kind = kind; gen++; }
	return 1;
}

/* the entitlement is the attribute com.apple.rootless.entitlements of the protected executable (SIP.md): of the system namespace on FreeBSD, an extended attribute of that
 * name for a Mac program (darwinator serves it from there) */
static int default_entitled(int pid, int kind)
{
#if defined(__FreeBSD__) || defined(__APPLE__)
	char val[512];
	ssize_t r;
	if (pid <= 0) return 0;
#ifdef __FreeBSD__
	int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, pid }; char path[1024]; size_t n = sizeof path;
	if (sysctl(mib, 4, path, &n, NULL, 0) != 0) return 0;
	r = extattr_get_file(path, EXTATTR_NAMESPACE_SYSTEM, "com.apple.rootless.entitlements", val, sizeof val - 1);
#else
	char path[PROC_PIDPATHINFO_MAXSIZE];
	if (proc_pidpath(pid, path, sizeof path) <= 0) return 0;
	r = getxattr(path, "com.apple.rootless.entitlements", val, sizeof val - 1, 0, 0);
#endif
	if (r <= 0) return 0;
	val[r] = 0;
	const char *want = kind == WS_IND_CAMERA ? "com.apple.private.camera" : "com.apple.private.microphone";
	size_t wl = strlen(want);
	for (const char *p = val; (p = strstr(p, want)); p += wl)
		if ((p == val || p[-1] == ' ' || p[-1] == ',' || p[-1] == '\n' || p[-1] == '\t') && (p[wl] == 0 || p[wl] == ' ' || p[wl] == ',' || p[wl] == '\n' || p[wl] == '\t')) return 1;
#else
	(void)pid; (void)kind;
#endif
	return 0;
}
int (*ws_ind_entitled)(int, int) = default_entitled;

int ws_ind_request(uint32_t owner, int pid, const uint8_t *buf, size_t len, uint32_t msgh_size)
{
	if (len != 0x28 || msgh_size != 0x28) return -304;
	uint32_t kind, on; memcpy(&kind, buf + 0x20, 4); memcpy(&on, buf + 0x24, 4);
	if ((kind != WS_IND_CAMERA && kind != WS_IND_MIC) || on > 1) return 1001;
	if (!ws_ind_entitled(pid, (int)kind)) return 0x3f2;
	return ind_set(owner, (int)kind, (int)on) ? 0 : 1000;
}

/* the dot: a disc of 5 points radius with a one pixel soft edge; green for the camera (it wins), orange for the microphone */
void ws_ind_draw(ws_surface *dst, int scale)
{
	int m = ws_ind_mask();
	if (!m || !dst || !dst->px || scale < 1) return;
	uint8_t r = 0xff, g = 0x9f, b = 0x0a;                    /* orange */
	if (m & WS_IND_CAMERA) { r = 0x30; g = 0xd1; b = 0x58; } /* green */
	int rad = 5 * scale, cx = dst->w - 24 * scale, cy = 11 * scale;
	for (int y = cy - rad - 1; y <= cy + rad + 1; y++) {
		if (y < 0 || y >= dst->h) continue;
		for (int x = cx - rad - 1; x <= cx + rad + 1; x++) {
			if (x < 0 || x >= dst->w) continue;
			int dx = x - cx, dy = y - cy; int d2 = dx * dx + dy * dy;
			int a = d2 <= (rad - 1) * (rad - 1) ? 255 : d2 >= (rad + 1) * (rad + 1) ? 0 : 255 * ((rad + 1) * (rad + 1) - d2) / (4 * rad);
			if (a <= 0) continue;
			if (a > 255) a = 255;
			uint8_t *p = dst->px + (size_t)y * dst->stride + (size_t)x * 4;
			p[0] = (uint8_t)((b * a + p[0] * (255 - a)) / 255); p[1] = (uint8_t)((g * a + p[1] * (255 - a)) / 255);
			p[2] = (uint8_t)((r * a + p[2] * (255 - a)) / 255); p[3] = 0xff;
		}
	}
}

/* metalcompose: the probe's scene (8 windows of 900x610, IOSurfaces, on a 1920x1080 IOSurface) composed with Metal, off screen.  The same
 * program runs on macOS (the GPU of the Mac) and on pearOS (Apple's Metal.framework, PearMetalDriver, pear-metal-helper, Vulkan).
 * The comparable GPU measure of the probe; it shows nothing on screen.  metalcompose [frames] ; PWS_DIRTY=1 redraws the windows each frame.
 * BSD-2-Clause. */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <IOSurface/IOSurface.h>
#include <math.h>
#include <time.h>

#define NWIN 8
#define WW 900
#define WH 610
#define SW 1920
#define SH 1080

static NSString *src = @"#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct V { float4 pos [[position]]; float2 uv; };\n"
    "vertex V vs(uint i [[vertex_id]], constant float4 &r [[buffer(0)]]) { float2 p = float2(i & 1, i >> 1); V o; o.pos = float4(r.x + p.x * r.z, r.y - p.y * r.w, 0, 1); o.uv = p; return o; }\n"
    "fragment float4 fs(V v [[stage_in]], texture2d<float> t [[texture(0)]]) { constexpr sampler s(filter::nearest); return t.sample(s, v.uv); }\n";

static double now(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6; }
static int cmp(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }

static void report(const char *name, double *v, int n)
{
	double sum = 0;
	for (int i = 0; i < n; i++) sum += v[i];
	qsort(v, n, sizeof *v, cmp);
	printf("  %-22s mean %8.3f  median %8.3f  p95 %8.3f  max %8.3f ms\n", name, sum / n, v[n / 2], v[n * 95 / 100], v[n - 1]);
}

static IOSurfaceRef surface(int w, int h)
{
	NSDictionary *d = @{ (id)kIOSurfaceWidth: @(w), (id)kIOSurfaceHeight: @(h), (id)kIOSurfaceBytesPerElement: @4, (id)kIOSurfacePixelFormat: @((uint32_t)'BGRA') };
	return IOSurfaceCreate((__bridge CFDictionaryRef)d);
}

static void draw(IOSurfaceRef s, int id, int frame)
{
	IOSurfaceLock(s, 0, NULL);
	uint8_t *p = IOSurfaceGetBaseAddress(s);
	size_t bpr = IOSurfaceGetBytesPerRow(s);
	for (int y = 0; y < WH; y++) { uint32_t *row = (uint32_t *)(p + y * bpr), c = y < 40 ? 0xfff0f0f0u : 0xff3060a0u + (uint32_t)(id * 0x180c00 + (frame & 31) * 0x010101); for (int x = 0; x < WW; x++) row[x] = c; }
	IOSurfaceUnlock(s, 0, NULL);
}

int main(int argc, char **argv)
{
	@autoreleasepool {
		int n = argc > 1 ? atoi(argv[1]) : 300, dirty = getenv("PWS_DIRTY") != NULL;
		id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
		if (!dev) { printf("no Metal device\n"); return 1; }
		printf("Metal device: %s\n", dev.name.UTF8String);
		NSError *e = nil;
		id<MTLLibrary> lib = [dev newLibraryWithSource:src options:nil error:&e];
		if (!lib) { printf("library: %s\n", e.description.UTF8String); return 1; }
		MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
		pd.vertexFunction = [lib newFunctionWithName:@"vs"]; pd.fragmentFunction = [lib newFunctionWithName:@"fs"];
		pd.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
		id<MTLRenderPipelineState> ps = [dev newRenderPipelineStateWithDescriptor:pd error:&e];
		if (!ps) { printf("pipeline: %s\n", e.description.UTF8String); return 1; }
		IOSurfaceRef screen = surface(SW, SH), win[NWIN];
		MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:SW height:SH mipmapped:NO];
		td.usage = MTLTextureUsageRenderTarget;
		id<MTLTexture> target = [dev newTextureWithDescriptor:td iosurface:screen plane:0], tex[NWIN];
		td.width = WW; td.height = WH; td.usage = MTLTextureUsageShaderRead;
		for (int i = 0; i < NWIN; i++) { win[i] = surface(WW, WH); draw(win[i], i, 0); tex[i] = [dev newTextureWithDescriptor:td iosurface:win[i] plane:0]; }
		id<MTLCommandQueue> q = [dev newCommandQueue];
		double *wall = calloc(n, sizeof *wall), *gpu = calloc(n, sizeof *gpu), start = now();
		for (int f = 0; f < n; f++) @autoreleasepool {
			double t0 = now(), t = (t0 - start) / 1e3;
			if (dirty) for (int i = 0; i < NWIN; i++) draw(win[i], i, f);
			MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
			rp.colorAttachments[0].texture = target; rp.colorAttachments[0].loadAction = MTLLoadActionClear;
			rp.colorAttachments[0].clearColor = MTLClearColorMake(0.19, 0.19, 0.19, 1); rp.colorAttachments[0].storeAction = MTLStoreActionStore;
			id<MTLCommandBuffer> cb = [q commandBuffer];
			id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
			[enc setRenderPipelineState:ps];
			for (int i = 0; i < NWIN; i++) {
				float x = (int)(SW / 2 - WW / 2 + 220 * cos(t * 1.7 + i * 1.6)), y = (int)(SH / 2 - WH / 2 + 160 * sin(t * 1.3 + i * 1.6));
				float r[4] = { x / SW * 2 - 1, 1 - y / SH * 2, (float)WW / SW * 2, (float)WH / SH * 2 };
				[enc setVertexBytes:r length:sizeof r atIndex:0];
				[enc setFragmentTexture:tex[i] atIndex:0];
				[enc drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
			}
			[enc endEncoding]; [cb commit]; [cb waitUntilCompleted];
			if (cb.status != MTLCommandBufferStatusCompleted) { printf("frame %d: status %d %s\n", f, (int)cb.status, cb.error.description.UTF8String); return 1; }
			wall[f] = now() - t0; gpu[f] = (cb.GPUEndTime - cb.GPUStartTime) * 1e3;
		}
		IOSurfaceLock(screen, kIOSurfaceLockReadOnly, NULL);
		uint32_t mid = *(uint32_t *)((uint8_t *)IOSurfaceGetBaseAddress(screen) + (SH / 2) * IOSurfaceGetBytesPerRow(screen) + SW * 2);
		IOSurfaceUnlock(screen, kIOSurfaceLockReadOnly, NULL);
		printf("metal compose%s: %d frames in %.2f s, centre pixel %08x\n", dirty ? " (dirty windows)" : "", n, (now() - start) / 1e3, mid);
		report("frame (encode to done)", wall, n);
		report("GPU time reported", gpu, n);
	}
	return 0;
}

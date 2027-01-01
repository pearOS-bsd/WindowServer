// SPDX-License-Identifier: BSD-2-Clause
// The shaders of the window server's Metal compositor (compositor_metal.m).  The arithmetic of the window quads is that of the software
// compositor (compositor_sw.c, server.c): bytes, layer opacity in 8.8 fixed point, the corner coverage of round_corners.
#include <metal_stdlib>
using namespace metal;

struct Vertex { float2 pos; float2 uv; };	// pos: screen pixels; uv: pixels of the source
struct Varying { float4 pos [[position]]; float2 uv; };
struct Quad { float2 size; float2 drawn; float opacity; float radius; float brightness; float invert; };

vertex Varying quad_vertex(uint i [[vertex_id]], const device Vertex *v [[buffer(0)]], constant float2 &screen [[buffer(1)]])
{
	Varying o;
	o.pos = float4(v[i].pos.x / screen.x * 2 - 1, 1 - v[i].pos.y / screen.y * 2, 0, 1);
	o.uv = v[i].uv;
	return o;
}

// one window layer: the source read by pixel (beyond its edge the last row or column, the strip of a window that has just grown)
fragment float4 window_fragment(Varying in [[stage_in]], texture2d<float> t [[texture(0)]], constant Quad &q [[buffer(0)]])
{
	uint2 at = uint2(clamp(floor(in.uv), float2(0), q.size - 1));
	float4 c = floor(t.read(at) * 255 + 0.5);
	if (q.invert != 0) c.rgb = c.a - c.rgb;
	if (q.brightness != 1) c.rgb = min(floor((c.rgb * floor(q.brightness * 256 + 0.5) + 128) / 256), float3(c.a));
	if (q.radius > 0) {
		float2 p = floor(in.uv);
		float2 k = float2(p.x < q.radius ? p.x : q.drawn.x - 1 - p.x, p.y < q.radius ? p.y : q.drawn.y - 1 - p.y);
		if (k.x >= 0 && k.y >= 0 && k.x < q.radius && k.y < q.radius) {
			float cov = clamp(0.5 - (length(float2(q.radius) - (k + 0.5)) - q.radius), 0.0, 1.0);
			c = floor(c * cov + 0.5);
		}
	}
	if (q.opacity < 256) c = floor(c * q.opacity / 256);
	return c / 255;
}

fragment float4 fill_fragment(Varying in [[stage_in]], constant float4 &color [[buffer(0)]]) { return color; }

// the scrim of the menu bar is applied by the server to the desktop picture's pixels; this copies a texture as it is
fragment float4 copy_fragment(Varying in [[stage_in]], texture2d<float> t [[texture(0)]])
{
	return t.read(uint2(clamp(floor(in.uv), float2(0), float2(t.get_width() - 1, t.get_height() - 1))));
}

// one direction of a Gaussian: step is (1, 0) or (0, 1)
struct Blur { float2 step; float sigma; float pad; };
fragment float4 blur_fragment(Varying in [[stage_in]], texture2d<float> t [[texture(0)]], constant Blur &b [[buffer(0)]])
{
	float2 hi = float2(t.get_width() - 1, t.get_height() - 1), p = floor(in.uv);
	int n = int(ceil(3 * b.sigma));
	float4 sum = t.read(uint2(p));
	float w = 1;
	for (int i = 1; i <= n; i++) {
		float g = exp(-0.5 * float(i * i) / (b.sigma * b.sigma));
		sum += g * (t.read(uint2(clamp(p + b.step * float(i), float2(0), hi))) + t.read(uint2(clamp(p - b.step * float(i), float2(0), hi))));
		w += 2 * g;
	}
	return sum / w;
}

// a glass whose blur reaches only what lies below its window: source = current + (1 - alpha of the window's content below the glass) * (blurred - sharp)
struct Under { float2 origin; };
fragment float4 under_fragment(Varying in [[stage_in]], texture2d<float> cur [[texture(0)]], texture2d<float> soft [[texture(1)]], texture2d<float> sharp [[texture(2)]],
    texture2d<float> under [[texture(3)]], constant Under &u [[buffer(0)]])
{
	uint2 p = uint2(floor(in.uv));
	int2 q = int2(floor(in.uv + u.origin));
	float a = q.x >= 0 && q.y >= 0 && q.x < int(under.get_width()) && q.y < int(under.get_height()) ? under.read(uint2(q)).a : 0;
	return saturate(cur.read(p) + (1 - a) * (soft.read(p) - sharp.read(p)));
}

// the vibrantColorMatrix fill of a glass shape, over the glass (glass_gpu.c, vibrant_fill): in.uv = pixels of the backdrop copy
struct Fill { float4 el[8]; float4 radius[2]; float4 row[4]; float4 bias; float4 color; int nel; };
fragment float4 vibrant_fragment(Varying in [[stage_in]], texture2d<float> t [[texture(0)]], constant Fill &f [[buffer(0)]])
{
	float4 d = t.read(uint2(floor(in.uv)));
	float cov = 0;
	for (int e = 0; e < f.nel; e++) {
		float2 p = in.pos.xy - f.el[e].xy, size = f.el[e].zw;
		float r = clamp(f.radius[e / 4][e % 4], 0.0, min(size.x, size.y) / 2);
		if (p.x < 0 || p.y < 0 || p.x > size.x || p.y > size.y) continue;
		float dist = length(p - clamp(p, float2(r), size - r)) - r + 0.5;
		cov = max(cov, saturate(1 - dist));
	}
	if (cov <= 0) return d;
	float4 c = d.a > 0 ? float4(d.rgb / d.a, d.a) : float4(0);
	float4 o = saturate(f.color * (float4(dot(f.row[0], c), dot(f.row[1], c), dot(f.row[2], c), dot(f.row[3], c)) + f.bias));
	float a = o.a * cov;
	return saturate(float4(o.rgb * a + c.rgb * d.a * (1 - a), a + d.a * (1 - a)));
}

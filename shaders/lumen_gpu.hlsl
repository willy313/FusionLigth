// Lumen: the lighting pixel shader (Direct3D 11, shader model 4.0 so DirectX 10-class graphics cards work too).
// It is gpuReferencePixel in core/lumen_gpu.hpp, line for line: change both together (the C++ copy is what the tests check).
// Compiled at build time by ci/assemble.py with fxc into lumen_gpu_vs.h / lumen_gpu_ps.h.

cbuffer Frame : register(b0)
{
	float2 gOrigin;        // frame pixel at the output's top-left corner
	float gPixel;          // frame pixels per output pixel
	float gCell;           // obstacle grid cell size
	float gAmbient;        // 0..1
	float gSoft;           // shadow edge fade length
	uint gLightCount;
	uint gTint;            // 0 = every light, its haze and its flares are white
	float3 gAmbientColor;  // the ambient light's colour, 0..1
	float gFrameW;         // Fusion's frame in pixels: light that spreads does not leave it (and gFrameH)
	int4 gMask;            // obstacle mask: x, y (first cell), width, height (cells)
	float gBackdropHeight; // heights: backdrop walls' height in pixels (0 = full height)
	uint gHeights;         // 1 = heights in use: gShortTex and gShortHits hold the short casters and their shadows
	float gFxOn;           // 1 = gFx holds the lights' haze streaks and dust (some light has them)
	float gShortMax;       // heights: the tallest short caster or short backdrop (ShortTopVis)
	uint gFlareCount;      // lens flares in gFlare (0: b6 not bound, nothing read)
	int3 gDepth;           // the walls' depth map: first cell x, y, how many cells deep it looks (0 = not made)
	int gDepthScale;       // ... obstacle grid cells per cell of it, each way
	float gDepthSmooth;    // ... the largest radius its distances are averaged over, pixels (0: gDepthSmoothMap not made)
	int gDither;           // dithering: brightness steps between dark and fully lit (0 = off); one dot per output pixel
	float gFrameH;
};

struct LightData
{
	float4 a;   // x, y, radius (reach), brightness
	float4 b;   // falloff, edge, rays + 4096 x height (LightRays, LightHeight), own object's cells (asuint: OwnCells::pack in
	            // core/lumen_gpu.hpp, four bytes relative to the light's cell + 128; 0 = none; see WalkRay)
	uint4 c;    // colour 0xRRGGBB | soft shadow size in pixels << 24, solid mask (16 bits) | haze 0-255 << 16,
	            // shape (bits 0-2) | how far inside a fill that hides the light outside it, 0-31 (3-7, GpuLight::inFill) | light image record + 1 (8-23, 0 = no images; see gLayers) | fade of the depth into walls in pixels (24-31), edge fade (asfloat)
	float4 d;   // shape: ellipse / rectangle X and Y radius, or cone sin / cos of half its width; then cos / sin of the rotation
};

cbuffer Lights : register(b1)
{
	LightData gLights[1024];
};

// Haze streaks and dust: 4 per light, in gLights' order (GpuLight::fx; the notes above fxHash in core/lumen_gpu.hpp).
// Only bound and read while gFxOn = 1.
cbuffer LightFx : register(b5)
{
	float4 gFx[4096];
};

// Lens flares (Engine::gpuFrame, GpuFlare): the middle of the view, then 2 per flare: x, y, size, strength; colour
// 0xRRGGBB, points, rotation (radians), 0. Only bound and read while gFlareCount > 0.
cbuffer Flares : register(b6)
{
	float4 gFlareView;     // x, y: the middle of the view
	float4 gFlare[32];
};

Texture2D<float> gHits : register(t0);    // one row per light: distance to the first blocking cell, per ray
// Heights (only bound while they are used, gHeights = 1): per cell the short casters (bit k = Lumen layer k, as the mask)
// and the tallest one's height << 16; per ray (as gHits) the short shadow: where it starts, where it ends (see walkRay).
Texture2D<uint> gShortTex : register(t15);
Texture2D<float4> gShortHits : register(t16);
Texture2D<uint> gMaskTex : register(t1);  // 16 bits per cell: bit k = Lumen layer k (above 14 share 14), bit 15 = backdrops
Texture2D<uint4> gDepthMap : register(t17); // the walls' depth map (PSMain: see DepthPoints; DepthRowPS: DepthColumnPS's result)
Texture2D<uint4> gDepthSmoothMap : register(t18); // the smoothed distance to open space: x = 64 x pixels
Texture2D<uint2> gTiles : register(t2);   // per 32 x 32 pixel tile: first entry in gIndex, number of lights
Buffer<uint> gIndex : register(t3);       // light numbers (16-bit), tile after tile
// Light images (lightImageFactor in core/lumen_gpu.hpp). A light with images has a record of 12 entries in gLayers: for
// each of its 4 layers (masks 0, 1; projections 2, 3) entry 3k = (position x, y in the light's widths, cos turn, sin
// turn), 3k + 1 = (flags, mip level, hot spot u, hot spot v), 3k + 2 = (scale x, scale y, -, -); flags: bit 0 there,
// bit 1 tiled, bits 4-6 quality (the array), bits 8-23 slice. The image turns around its hot spot (lightImageUV).
Buffer<float4> gLayers : register(t4);
Texture2DArray<float4> gImg0 : register(t10);   // 32 x 32 images (with smaller copies), one slice per image
Texture2DArray<float4> gImg1 : register(t11);   // 64 x 64
Texture2DArray<float4> gImg2 : register(t12);   // 128 x 128
Texture2DArray<float4> gImg3 : register(t13);   // 256 x 256
Texture2DArray<float4> gImg4 : register(t14);   // 512 x 512
SamplerState gWrapSampler : register(s0);       // linear, between levels, repeating
SamplerState gClampSampler : register(s1);      // linear, between levels, edge pixels carry on (see OutsideImage)
static const float GI_FLOOR = 0.05;           // kGiFloor in core/lumen_gpu.hpp
Texture2D<float4> gGi : register(t5);     // global illumination grid (PSMain: the result; GIStepPS: the previous step)
static const uint TILE = 32;              // kGpuTile in core/lumen_gpu.hpp

static const float PI = 3.14159265358979;
static const float NOHIT = 1e30;

// Global illumination (see gpuReferenceGi in core/lumen_gpu.hpp)
cbuffer GI : register(b3)
{
	int4 gGiRect;   // first cell x, y (in cells of gGiP.x pixels from the frame's corner), width, height
	float4 gGiP;    // cell size in pixels, strength (0 = off), brightness kept per step, per diagonal step
	float4 gGiQ;    // x: depth into walls of the bounced light (pixels); y: brightness kept per knight's move (2 and 1 cells);
	                // z: fade of that depth (pixels)
};

// Area lights (see gpuReferenceArea in core/lumen_gpu.hpp)
cbuffer Area : register(b4)
{
	int4 gArRect;   // first cell x, y (in cells of gArP.x pixels), width, height
	float4 gArP;    // cell size in pixels, fade length in pixels, depth into walls, flags: 1 = spill grid, 2 = area fill, 4 = hide outside it, 8 = cells fading
	float4 gArQ;    // x: the clock (seconds) for the cells' fades (gRegionTime); y: fade of the depth into walls (pixels);
	                // z: 1 = light spill may walk outside the frame
};
Texture2D<float4> gArea : register(t6);   // area light grid (PSMain: the result; AreaStepPS / AreaBlurPS: the previous step)
Texture2D<float4> gRegion : register(t7); // area lights: the fill per cell (rgb); a x 255 = 0 wall, 1 + 254 x hiding cover (made on the processor)
Texture2D<float4> gRegionFrom : register(t8); // per cell: what it fades from (as gRegion; flag 8)
Texture2D<float2> gRegionTime : register(t9); // per cell: fade start (seconds), 1 / fade seconds (0: not fading)

// Ray pass: which rows of the ray texture to recast (one instance per row) and the texture's size.
cbuffer Rays : register(b2)
{
	uint4 gRayInfo;     // x, y: ray texture width, height
	uint4 gRows[256];   // row numbers, 4 per entry (1024 at most)
};

// (1 ray: none, a light behind the walls, which stay dark but for their edges facing it; see WallFacing)
bool LightWallsOnly(LightData L) { return ((uint)L.b.z & 0xFFF) == 1; }
int LightRays(LightData L) { const uint n = (uint)L.b.z & 0xFFF; return n == 1 ? 0 : (int)n; }
float LightHeight(LightData L) { return (float)((uint)L.b.z >> 12); }   // pixels above the floor (0 = none)

// shortShadowVis / gpuShortVis in core/lumen_gpu.hpp: how much the short shadows of the rays around fpos leave at dist
float ShortVis1(float2 s, float dist, float minEndSoft)
{
	if (s.x >= NOHIT || !(s.y > s.x)) return 1;   // (none, or of no length: shortShadowVis)
	const float endSoft = max(minEndSoft, gSoft * min(16.0, max(1.0, s.y / max(s.x, 1.0))));
	return 1 - saturate((dist - s.x) / gSoft) * saturate((s.y - dist) / endSoft);
}
// (both rays with a shadow of the same object in each place: their start and end blended into one edge, else the rays'
// answers, each what both its shadows leave; the far end fading over at least the gap between the rays: gpuShortVis)
float ShortVis(uint row, int rays, float fpos, float dist)
{
	int k0 = (int)floor(fpos);
	const float fr = fpos - (float)k0;
	k0 = k0 % rays; if (k0 < 0) k0 += rays;
	const int k1 = (k0 + 1 == rays) ? 0 : k0 + 1;
	const float4 a = gShortHits.Load(int3(k0, row, 0)), b = gShortHits.Load(int3(k1, row, 0));
	const float gap = dist * 6.2831853 / (float)rays;
	float edge = 1;
	bool same = true;
	[unroll] for (int q = 0; q < 2; ++q)
	{
		const float2 s0 = q == 0 ? a.xy : a.zw, s1 = q == 0 ? b.xy : b.zw;
		const bool h0 = s0.x < NOHIT && s0.y > s0.x, h1 = s1.x < NOHIT && s1.y > s1.x;
		if (!h0 && !h1) continue;
		if (h0 && h1 && abs(s1.x - s0.x) <= 4 * (gap + gCell)) edge *= ShortVis1(s0 + (s1 - s0) * fr, dist, gap);
		else same = false;
	}
	if (same) return edge;
	const float v0 = ShortVis1(a.xy, dist, gap) * ShortVis1(a.zw, dist, gap), v1 = ShortVis1(b.xy, dist, gap) * ShortVis1(b.zw, dist, gap);
	return v0 + (v1 - v0) * fr;
}

// atan2 as C++ has it: 0 at (0, 0). The shader's atan2 gave NaN there, so the one pixel whose center lies exactly on
// a light (a light at an odd position with lightmap pixel size 2) came out black: a dot in the middle of the light.
float Atan2(float y, float x)
{
	if (x == 0 && y == 0) return 0;
	return atan2(y, x);
}

// Lens flares at frame pixel w (gpuFlare in core/lumen_gpu.hpp, line for line): light in the air (AddAir)
void FlareGhost(int k, out float t, out float size, out float amp, out float3 tint)
{
	t = k == 0 ? 0.45 : k == 1 ? 0.75 : k == 2 ? 1.2 : k == 3 ? 1.55 : 2.0;
	size = k == 0 ? 0.22 : k == 1 ? 0.10 : k == 2 ? 0.32 : k == 3 ? 0.16 : 0.45;
	amp = k == 0 ? 0.30 : k == 1 ? 0.45 : k == 2 ? 0.20 : k == 3 ? 0.35 : 0.12;
	tint = k == 0 ? float3(1, 0.8, 0.55) : k == 1 ? float3(0.55, 1, 0.7) : k == 2 ? float3(0.6, 0.7, 1) : k == 3 ? float3(1, 0.55, 0.8) : float3(0.75, 0.8, 1);
}
// gpuAddAir: light in the air (haze, dust, lens flares), h (0..1) of a colour; through is what is left of the picture behind.
void AddAir(float h, float3 rgb, inout float3 through) { through *= 1 - min(1.0, h * (gTint == 0 ? float3(1, 1, 1) : rgb)); }

void Flares(float2 w, inout float3 through)
{
	[loop] for (uint i = 0; i < gFlareCount; ++i)
	{
		const float4 p = gFlare[i * 2], q = gFlare[i * 2 + 1];
		const float S = p.z, A = p.w;
		const uint col = asuint(q.x);
		const float3 c = float3((col >> 16) & 0xFF, (col >> 8) & 0xFF, col & 0xFF) / 255.0;
		const float2 dv = w - p.xy;
		const float r = length(dv);
		float v = 0;
		if (r < 1.5 * S)
		{
			const float g = r / (0.18 * S), ring = (r - 0.75 * S) / (0.04 * S);
			v = 0.9 * exp(-g * g) + 0.12 * exp(-ring * ring);
			if (q.y > 0 && r < S)
			{   // the star: distance (pixels) to the nearest of its rays
				const float a = Atan2(-dv.y, dv.x) - q.z;
				const float n = q.y, k = a * n / (2 * PI), fr = k - floor(k + 0.5);
				const float across = abs(fr) * 2 * PI / n * r, wd = 0.012 * S + 0.75, e = across / wd, fade = 1 - r / S;
				v += 0.7 * exp(-e * e) * fade * fade;
			}
		}
		if (v > 0) AddAir(A * v, c, through);
		const float2 l = gFlareView.xy - p.xy;
		[unroll] for (int k = 0; k < 5; ++k)
		{
			float t, z, amp;
			float3 tint;
			FlareGhost(k, t, z, amp, tint);
			const float d = length(w - (p.xy + l * t)) / (S * z);
			if (d >= 1) continue;
			const float edge = min(1.0, (1 - d) / 0.15);
			const float h = A * amp * edge * edge * (3 - 2 * edge) * (0.55 + 0.45 * d * d);
			AddAir(h, c * tint, through);
		}
	}
}

// lightShapeFactor in core/lumen_gpu.hpp, line for line: the fade from the centre times the fade at the outline.
float LightShape(LightData L, float2 dv, float dist)
{
	const float lx = dv.x * L.d.z - dv.y * L.d.w, ly = dv.x * L.d.w + dv.y * L.d.z;
	const uint shape = L.c.z & 7;
	const float softness = asfloat(L.c.w);
	float t, edge;
	if (shape == 1)
	{
		const float ex = lx / L.d.x, ey = ly / L.d.y;
		t = sqrt(ex * ex + ey * ey); edge = (1 - t) * min(L.d.x, L.d.y);
	}
	else if (shape == 2)
	{
		t = max(abs(lx) / L.d.x, abs(ly) / L.d.y); edge = min(L.d.x - abs(lx), L.d.y - abs(ly));
	}
	else
	{
		t = dist / L.a.z; edge = L.a.z - dist;
		if (shape == 3 && L.d.y > -0.9999)
		{
			const float side = L.d.x * lx - L.d.y * abs(ly);
			if (side < 0 && dist > 0.001) return 0;
			edge = min(edge, side);
		}
	}
	if (t >= 1) return 0;
	const float u = 1 - t;
	const float fade = (L.b.x == 1) ? u : (L.b.x == 2) ? u * u : pow(u, L.b.x);
	const float soft = softness > 0 ? saturate(edge / softness) : 1.0;
	return fade * soft;
}

// sampleLightImage in core/lumen_gpu.hpp: trilinear at level lod, from slice uvs.z of the array of quality q.
float4 SampleLayer(uint q, float3 uvs, float lod, bool wrap)
{
	if (wrap)
	{
		if (q == 0) return gImg0.SampleLevel(gWrapSampler, uvs, lod);
		if (q == 1) return gImg1.SampleLevel(gWrapSampler, uvs, lod);
		if (q == 2) return gImg2.SampleLevel(gWrapSampler, uvs, lod);
		if (q == 3) return gImg3.SampleLevel(gWrapSampler, uvs, lod);
		return gImg4.SampleLevel(gWrapSampler, uvs, lod);
	}
	if (q == 0) return gImg0.SampleLevel(gClampSampler, uvs, lod);
	if (q == 1) return gImg1.SampleLevel(gClampSampler, uvs, lod);
	if (q == 2) return gImg2.SampleLevel(gClampSampler, uvs, lod);
	if (q == 3) return gImg3.SampleLevel(gClampSampler, uvs, lod);
	return gImg4.SampleLevel(gClampSampler, uvs, lod);
}

// An untiled image is transparent outside itself (no mask, no tint).
bool OutsideImage(float u, float v) { return u < 0 || v < 0 || u > 1 || v > 1; }

// lightImageFactor in core/lumen_gpu.hpp: brightness factor of the masks and projections; rgb = projection colour.
float LightImages(LightData L, float2 dv, out float3 rgb)
{
	rgb = float3(1, 1, 1);
	const uint rec = (L.c.z >> 8) & 0xFFFF;
	if (rec == 0) return 1;
	const uint base = (rec - 1) * 12;
	const float lx = dv.x * L.d.z - dv.y * L.d.w, ly = dv.x * L.d.w + dv.y * L.d.z;
	const uint shape = L.c.z & 7;
	const bool box = shape == 1 || shape == 2;
	const float ex = box ? L.d.x : L.a.z, ey = box ? L.d.y : L.a.z;
	const float cu = lx / (2 * ex), cv = ly / (2 * ey);
	float k = 1;
	float3 p = float3(1, 1, 1);
	bool proj = false;
	[unroll] for (uint n = 0; n < 4; ++n)
	{
		const float4 t = gLayers.Load(base + 3 * n), i = gLayers.Load(base + 3 * n + 1), sc = gLayers.Load(base + 3 * n + 2);
		const uint fl = asuint(i.x);
		if ((fl & 1) == 0 || (fl & 4) != 0) continue;   // (4: an emissive light's shape, see Emissive)
		const float dx = (cu - t.x) / sc.x + 0.5 - i.z, dy = (cv - t.y) / sc.y + 0.5 - i.w;   // lightImageUV
		const float u = i.z + dx * t.z - dy * t.w, v = i.w + dx * t.w + dy * t.z;
		const bool wrap = (fl & 2) != 0;
		const float4 s = !wrap && OutsideImage(u, v) ? float4(0, 0, 0, 0) : SampleLayer((fl >> 4) & 7, float3(u, v, (float)((fl >> 8) & 0xFFFF)), i.y, wrap);
		if (n < 2)
		{
			const float lum = (s.r + s.g + s.b) / 3;
			k *= 1 - s.a * (1 - lum);
		}
		else
		{
			p *= float3(1, 1, 1) + (s.rgb - float3(1, 1, 1)) * s.a;
			proj = true;
		}
	}
	if (proj)
	{
		const float m = max(p.r, max(p.g, p.b));
		k *= m;
		if (m > 0) rgb = p / m;
	}
	return k;
}

// emissiveFactor in core/lumen_gpu.hpp: an emissive light (shape 4) at offset dv from its hot spot; its shape image is
// layer 0 of its record (flags bit 2; entry 2 = radius from the shape's edge, frame pixels per unit of distance, glow,
// 1 = each part in its own colour). rgb: that part's colour; on: how much the pixel is on the object itself.
float Emissive(LightData L, float2 dv, out float3 rgb, out float on)
{
	rgb = float3(1, 1, 1); on = 0;
	const uint rec = (L.c.z >> 8) & 0xFFFF;
	if (rec == 0) return 0;
	const uint base = (rec - 1) * 12;
	const float4 i = gLayers.Load(base + 1), e = gLayers.Load(base + 2);
	const uint fl = asuint(i.x);
	if ((fl & 5) != 5 || !(e.x > 0)) return 0;
	const float lx = dv.x * L.d.z - dv.y * L.d.w, ly = dv.x * L.d.w + dv.y * L.d.z;
	const float u = i.z + lx / (2 * L.d.x), v = i.w + ly / (2 * L.d.y);
	const float cu = saturate(u), cv = saturate(v);
	const float2 o = float2((u - cu) * 2 * L.d.x, (v - cv) * 2 * L.d.y);
	const float4 s = SampleLayer((fl >> 4) & 7, float3(cu, cv, (float)((fl >> 8) & 0xFFFF)), i.y, false);
	const float d = length(o) + (1 - s.a) * e.y;
	const float t = d / e.x;
	const float fade = t >= 1 ? 0 : (L.b.x == 1) ? 1 - t : (L.b.x == 2) ? (1 - t) * (1 - t) : pow(1 - t, L.b.x);
	on = saturate(1 - d);
	if (e.w > 0)
	{
		const float m = max(s.r, max(s.g, s.b));
		if (m > 0) rgb = s.rgb / m;
	}
	return fade + (e.z - fade) * on;
}

// One triangle that covers the whole target.
float4 VSMain(uint id : SV_VertexID) : SV_Position
{
	float2 t = float2((id << 1) & 2, id & 2);
	return float4(t.x * 2 - 1, 1 - t.y * 2, 0, 1);
}

// gpuRayAt: the ray of a light's row nearest to fractional position fpos (in rays), wrapping round.
float RayAt(int row, int rays, float fpos)
{
	int k = (int)floor(fpos + 0.5) % rays;
	if (k < 0) k += rays;
	return gHits.Load(int3(k, row, 0));
}

// Is frame pixel w inside a wall that blocks the light (solid mask bits in the low 16 bits)?
bool InWall(float2 w, uint bits)
{
	const int2 c = int2(floor(w / gCell)) - gMask.xy;
	if (c.x < 0 || c.y < 0 || c.x >= gMask.z || c.y >= gMask.w) return false;
	return (gMaskTex.Load(int3(c, 0)) & (bits & 0xFFFF)) != 0;
}

// gpuInAnyWall: frame pixel w is inside a wall of any layer.
bool InAnyWall(float2 w)
{
	const int2 c = int2(floor(w / gCell)) - gMask.xy;
	return c.x >= 0 && c.y >= 0 && c.x < gMask.z && c.y < gMask.w && gMaskTex.Load(int3(c, 0)) != 0;
}

// The walls' depth map (gpuNearestOpen in core/lumen_gpu.hpp), over gDepth.xy: per cell the nearest open cell in each
// quarter: k = 0..3 (bit 0: to the left, bit 1: up), cells across | cells down << 8, 0xFFFF = none within gDepth.z cells.
static const uint DEPTH_NONE = 0xFFFF;
float DepthFade(float d, float depth, float fade)   // gpuDepthFade
{
	if (d > depth) return 0;
	fade = min(fade, depth);
	if (fade <= 0) return 1;
	const float t = min(1.0, (depth - d) / fade);
	return t * t * (3 - 2 * t);
}
// gpuDepthSmooth: the smoothed distance at w (-1 = no smoothing).
float DepthSmoothAt(int2 c) { return (float)gDepthSmoothMap.Load(int3(c, 0)).x / 64.0; }
float DepthSmooth(float2 w)
{
	float v = -1;
	if (gDepthSmooth > 0)
	{
		const float2 u = w / (gCell * gDepthScale) - gDepth.xy - 0.5, b = floor(u), t = u - b;
		const int2 c = int2(b);
		v = lerp(lerp(DepthSmoothAt(c), DepthSmoothAt(c + int2(1, 0)), t.x), lerp(DepthSmoothAt(c + int2(0, 1)), DepthSmoothAt(c + int2(1, 1)), t.x), t.y);
	}
	return v;
}
// gpuFromOpenSpace: the four points the wall point w takes light from, and how much of it is left (0 = none there).
void DepthPoints(float2 w, float depth, float fade, out float4 left, out float2 p[4])
{
	const float size = gCell * gDepthScale;
	const float2 cell = floor(w / size);
	const uint4 q = gDepthMap.Load(int3(int2(cell) - gDepth.xy, 0));
	const float4 ox = float4(q & 0xFF) * float4(1, -1, 1, -1), oy = float4(q >> 8) * float4(1, 1, -1, -1);
	const float4 x0 = (cell.x + ox) * size, y0 = (cell.y + oy) * size;
	const float4 px = clamp(w.x, x0, x0 + size), py = clamp(w.y, y0, y0 + size);
	const float4 d = q != DEPTH_NONE ? sqrt((px - w.x) * (px - w.x) + (py - w.y) * (py - w.y)) : 1e9;
	const float smoothed = DepthSmooth(w);
	const float least = min(min(d.x, d.y), min(d.z, d.w));
	const float more = smoothed >= 0 && fade > 0 && least < 1e8 ? smoothed - least : 0;   // (fade 0: a sharp end)
	left.x = DepthFade(d.x + more, depth, fade); left.y = DepthFade(d.y + more, depth, fade);
	left.z = DepthFade(d.z + more, depth, fade); left.w = DepthFade(d.w + more, depth, fade);
	p[0] = float2(px.x, py.x); p[1] = float2(px.y, py.y); p[2] = float2(px.z, py.z); p[3] = float2(px.w, py.w);
}

// gpuWallStops: is w in a wall that the light stays out of?
bool WallStops(LightData L, float2 w)
{
	const int2 cell = int2(floor(w / gCell)), c = cell - gMask.xy;
	if (c.x < 0 || c.y < 0 || c.x >= gMask.z || c.y >= gMask.w) return false;
	const uint m = gMaskTex.Load(int3(c, 0)) & L.c.y & 0xFFFF, own = asuint(L.b.w);
	const int2 o = cell - int2(floor(L.a.xy / gCell)) + 128;      // (OwnCells::pack)
	const bool mine = own != 0 && o.x >= (int)(own & 0xFF) && o.y >= (int)((own >> 8) & 0xFF) && o.x < (int)((own >> 16) & 0xFF) && o.y < (int)(own >> 24);
	return m != 0 && ((m & 0x8000) != 0 || !mine);
}
// gpuWallFacing: how much of a light in direction t an edge that faces n gets.
float WallFacing(float2 n, float2 t)
{
	const float len = sqrt(dot(n, n) * dot(t, t));
	return len > 0.001 ? saturate(1.6 * dot(n, t) / len) : 0.0;
}
// gpuEdgeOpen: how open it is towards the light (direction t) from p, a point of open space at a wall.
float EdgeOpen(float2 p, float2 t)
{
	const float len = length(t);
	if (len < 0.001) return 1.0;
	float open = 0;
	[loop] for (int k = 0; k < 16; ++k)
	{
		const float a = ((float)k + 0.5) * 6.2831853 / 16.0;
		const float2 d = float2(cos(a), sin(a));
		const float w = dot(d, t) / len;
		if (w <= 0) continue;
		bool hit = false;
		[loop] for (int n = 2; n <= 4 && !hit; ++n)
		{
			const int2 c = int2(floor((p + d * ((float)n * gCell)) / gCell)) - gMask.xy;
			hit = gMaskTex.Load(int3(clamp(c, int2(0, 0), gMask.zw - 1), 0)) != 0;
		}
		if (!hit) open += w * w;
	}
	return open * 4.0 / 16.0;
}
// gpuEdgeLit: how much of a light at l wall point w gets through p, the open space beside it.
float EdgeLit(float2 w, float2 p, float2 l)
{
	const float open = EdgeOpen(p, l - p);
	return max(saturate(3.5 * (open - 0.5)), WallFacing(p - w, l - p) * saturate(4.0 * open - 1.0));
}
// (of gpuEdgeRim: open points p and q of two edges that face a and b)
float EdgeTurned(float2 p, float2 a, float2 q, float2 b) { return dot(q - p, a) > 1.0 || dot(q - p, b) < -1.0 ? 0.0 : saturate(1.1 * (1.0 - dot(a, b)) - 0.1); }

// gpuGiWeights: cubic B-spline weights.
float4 GiWeights(float t)
{
	const float t2 = t * t, t3 = t2 * t;
	return float4((1 - t) * (1 - t) * (1 - t) / 6, (3 * t3 - 6 * t2 + 4) / 6, (-3 * t3 + 3 * t2 + 3 * t + 1) / 6, t3 / 6);
}

// gpuPatchFlood, gpuPatchSide: of the 4 x 4 cells a grid's sample at frame pixel w blends (bit j * 4 + i: cell c0 - 1 + (i, j)
// of a grid that starts at cell g0, cells of `cell` pixels), those of `open` on w's side of a thin wall.
uint PatchFlood(uint m, uint open)
{
	[unroll] for (int k = 0; k < 10; ++k) m |= (((m & 0x7777u) << 1) | ((m >> 1) & 0x7777u) | (m << 4) | (m >> 4)) & open;
	return m;
}
uint PatchSide(uint open, int2 c0, int2 g0, float cell, float2 w)
{
	if (open == 0 || PatchFlood(open & (0u - open), open) == open) return open;   // all of them hang together: no wall between
	const int2 c = clamp(int2(floor(w / cell)) - g0 - c0 + 1, 1, 2);              // w's own cell
	uint from = open & (1u << (uint)(c.y * 4 + c.x));
	if (from == 0)      // a cell with a wall in it: from the cells next to it that w sees
	{
		[loop] for (int n = 0; n < 9; ++n)
		{
			const int2 q = c + int2(n % 3 - 1, n / 3 - 1);
			const uint bit = 1u << (uint)(q.y * 4 + q.x);
			if ((open & bit) == 0) continue;
			const float2 d = (float2(g0 + c0 - 1 + q) + 0.5) * cell - w;
			const int steps = (int)ceil(max(abs(d.x), abs(d.y)) / gCell);
			bool clear = true;
			[loop] for (int s = 1; s < steps && clear; ++s) clear = !InAnyWall(w + d * s / steps);
			if (clear) from |= bit;
		}
	}
	return from != 0 ? PatchFlood(from, open) : open;
}
// The cells of a sample blended with its weights: the ones in `use`, their weights scaled up. cover: their share.
float4 PatchBlend(float4 cells[16], uint use, float4 wx, float4 wy, out float cover)
{
	float4 o = float4(0, 0, 0, 0);
	cover = 0;
	[unroll] for (int k = 0; k < 16; ++k)
	{
		const float wt = ((use >> (uint)k) & 1u) != 0 ? wx[k % 4] * wy[k / 4] : 0;
		cover += wt; o += wt * cells[k];
	}
	return cover > 0.0001 ? o / cover : float4(0, 0, 0, 0);
}

// gpuRegionCell: one cell of the fill as shown (while it fades, what it fades from blended into it).
float4 RegionCell(int x, int y)
{
	const float4 c = gRegion.Load(int3(x, y, 0));
	if (((uint)gArP.w & 8) == 0 || c.a * 255 < 0.5) return c;   // (walls are the fill's own, never blended)
	const float2 tm = gRegionTime.Load(int3(x, y, 0));
	const float k = tm.y > 0 ? saturate((gArQ.x - tm.x) * tm.y) : 1;   // gpuRegionFadeK
	if (k >= 1) return c;
	const float4 p = lerp(gRegionFrom.Load(int3(x, y, 0)), c, k);
	return float4(p.rgb, max(1.0 / 255, p.a));
}

// gpuRegionPatch: the area fill round frame pixel w, blended (a: as gRegion, 0..1). cover 0: only walls there.
float4 RegionSample(float2 w, out float cover)
{
	const float2 u = w / gArP.x - gArRect.xy - 0.5;
	const int2 c0 = int2(floor(u));
	float4 cells[16];
	uint use = 0;
	[unroll] for (int k = 0; k < 16; ++k)
	{
		const int2 c = c0 - 1 + int2(k % 4, k / 4);
		cells[k] = float4(0, 0, 0, 0);
		if (c.x < 0 || c.y < 0 || c.x >= gArRect.z || c.y >= gArRect.w) continue;
		cells[k] = RegionCell(c.x, c.y);
		if (cells[k].a * 255 >= 0.5) use |= 1u << (uint)k;
	}
	return PatchBlend(cells, PatchSide(use, c0, gArRect.xy, gArP.x, w), GiWeights(u.x - c0.x), GiWeights(u.y - c0.y), cover);
}

// gpuRegionValue: the area light fill at frame pixel w (brightness; rgb its colour).
float RegionValue(float2 w, out float3 rgb)
{
	rgb = float3(1, 1, 1);
	float cover;
	const float4 o = RegionSample(w, cover);
	const float m = max(o.r, max(o.g, o.b));
	if (m <= 0) return 0;
	rgb = o.rgb / m;
	return min(1.0, m);
}

// gpuRegionCover: how much of w is inside a fill that hides the light outside it (none: the answer where there are only walls).
float RegionCover(float2 w, float none)
{
	float cover;
	const float a = RegionSample(w, cover).a * 255;
	return cover > 0.0001 ? saturate((a - 1) / 254.0) : none;
}

// gpuLightCover (with gpuWallEntry): how much of a light is seen in the wall at w with an area light that hides the light
// outside its fill: as much as at the place it comes into the wall from (only walls there: as the light itself).
float LightCover(uint row, float2 w, float here)
{
	const LightData L = gLights[row];
	const int rays = LightRays(L);
	if (rays <= 0) return here;
	const float2 dv = w - L.a.xy;
	const float dist = length(dv), k0 = floor((Atan2(dv.y, dv.x) + PI) * rays / (2 * PI));
	const float hit = min(RayAt(row, rays, k0), RayAt(row, rays, k0 + 1));
	const float t = dist > 0 ? max(0.0, min(hit, dist) - gCell * 0.5) / dist : 0;
	return RegionCover(L.a.xy + dv * t, (float)((L.c.z >> 3) & 31) / 31.0);
}

// What cell (x, y) holds for a light of solid mask `bits` (gpuCellFor in core/lumen_gpu.hpp; RayCell: 0 open, 1 object,
// 2 wall, 3 short object, 4 short wall); h: a short one's height.
static const int RAY_OPEN = 0, RAY_OBJECT = 1, RAY_WALL = 2, RAY_SHORT_OBJECT = 3, RAY_SHORT_WALL = 4;
int RayCell(int x, int y, uint bits, out float h)
{
	h = 0;
	const int2 m = int2(x, y) - gMask.xy;
	if (m.x < 0 || m.y < 0 || m.x >= gMask.z || m.y >= gMask.w) return RAY_OPEN;
	const uint w = gMaskTex.Load(int3(m, 0)) & bits;
	const bool obj = (w & 0x7FFF) != 0;
	if ((w & 0x8000) != 0)
	{
		if (gBackdropHeight <= 0) return RAY_WALL;
		if (!obj) { h = gBackdropHeight; return RAY_SHORT_WALL; }
	}
	if (obj) return RAY_OBJECT;
	if (gHeights != 0)
	{
		const uint s = gShortTex.Load(int3(m, 0));
		if ((s & bits & 0x7FFF) != 0) { h = (float)(s >> 16); return RAY_SHORT_OBJECT; }
	}
	return RAY_OPEN;
}

// A point on top of a short object, hp high: what the short shadows leave there (shortTopVis in core/lumen_gpu.hpp: only
// a taller short caster close by towards the light shades it, so the cells that far are walked)
float ShortTopVis(LightData L, float2 w, float hp, float lightHeight)
{
	if (!(gShortMax > hp) || !(lightHeight > hp)) return 1;
	const float2 dv = L.a.xy - w;
	const float d = length(dv);
	if (!(d > 0)) return 1;
	const float2 u = dv / d;
	const float reach = min(d, d * (gShortMax - hp) / (lightHeight - hp));
	const float step = gCell * 0.5;
	const uint bits = L.c.y & 0xFFFF;
	const int lcx = (int)floor(L.a.x / gCell), lcy = (int)floor(L.a.y / gCell);
	const uint ownPacked = asuint(L.b.w);
	const int4 own = ownPacked == 0 ? int4(0, 0, 0, 0)
		: int4(lcx, lcy, lcx, lcy) + int4(ownPacked & 0xFF, (ownPacked >> 8) & 0xFF, (ownPacked >> 16) & 0xFF, ownPacked >> 24) - 128;
	float vis = 1;
	[loop] for (int i = 0; i < 64; ++i)
	{
		const float s = (i + 0.5) * step;
		if (s >= reach) break;
		const float2 q = w + u * s;
		const int cx = (int)floor(q.x / gCell), cy = (int)floor(q.y / gCell);
		if (cx >= own.x && cx < own.z && cy >= own.y && cy < own.w) continue;
		float h;
		const int k = RayCell(cx, cy, bits, h);
		if ((k != RAY_SHORT_OBJECT && k != RAY_SHORT_WALL) || !(h > hp) || !(lightHeight > h)) continue;
		const float lim = d * (h - hp) / (lightHeight - hp);
		vis = min(vis, 1 - saturate((lim - s) / gSoft));
	}
	return vis;
}

// gpuRayEnd: a light's end along a shadow ray, left pixels before it (inside a wall over the depth's fade, gently)
float RayEnd(float left, float fade)
{
	const float t = saturate(left / max(gSoft, fade));
	return fade > gSoft ? t * t * (3 - 2 * t) : t;
}

// gpuLightValue in core/lumen_gpu.hpp: one light's brightness at frame pixel w (shape, shadow, soft shadow, light images)
// and its colour (projection included). row: the light's index (gLights, and its row of rays in gHits).
float LightValue(uint row, float2 w, out float3 rgb)
{
	const LightData L = gLights[row];
	rgb = float3(1, 1, 1);
	const float2 dv = w - L.a.xy;
	const float dist = length(dv);
	if (dist >= L.a.z) return 0;
	float3 erg = float3(1, 1, 1);   // an emissive light: the colour of its shape's part there, and on the object
	float on = 0;
	float shapeV;
	if ((L.c.z & 7) == 4) shapeV = Emissive(L, dv, erg, on);
	else shapeV = LightShape(L, dv, dist);
	if (shapeV <= 0) return 0;
	float vis = 1;
	const int rays = LightRays(L);
	if (rays > 0)
	{
		const float fpos = (Atan2(dv.y, dv.x) + PI) * rays / (2 * PI);
		const float tolEmpty = gSoft, tolSolid = max(gSoft, L.b.y);
		const float edgeFade = (float)(L.c.z >> 24);   // inside walls: over how far the light ends
		const float shadowSoft = (float)(L.c.x >> 24);
		if (shadowSoft > 0)
		{
			// soft shadow: see gpuReferencePixel
			const float perRad = rays / (2 * PI);
			const float W = min(0.6, 2 * shadowSoft / max(dist, 1.0));
			float hb = NOHIT;
			[loop] for (int t = -3; t <= 3; ++t) { const float h = RayAt(row, rays, fpos + t / 3.0 * W * perRad); if (h < dist && h < hb) hb = h; }
			if (hb < NOHIT)
			{
				const float pen = min(W, shadowSoft * (dist - hb) / (max(hb, gCell) * dist));
				const bool inside = InWall(w, L.c.y);
				const float tol = inside ? tolSolid : tolEmpty, fade = inside ? edgeFade : 0;
				float sum = 0;
				[loop] for (int u = 0; u < 8; ++u)
				{
					const float o = (u + 0.5) / 8 * 2 - 1;
					const float h = RayAt(row, rays, fpos + o * pen * perRad);
					sum += RayEnd(h + tol - dist, fade);
				}
				vis = sum / 8;
			}
		}
		else
		{
			int k0 = (int)fpos;
			const float fr = fpos - (float)k0;
			if (k0 >= rays) k0 -= rays; else if (k0 < 0) k0 += rays;
			const int k1 = (k0 + 1 == rays) ? 0 : k0 + 1;
			const float h0 = gHits.Load(int3(k0, row, 0)), h1 = gHits.Load(int3(k1, row, 0));
			if (dist <= min(h0, h1) + tolEmpty - gSoft) vis = 1;
			else if (dist >= max(h0, h1) + tolSolid) vis = 0;
			else
			{
				const bool inside = InWall(w, L.c.y);
				const float tol = inside ? tolSolid : tolEmpty, fade = inside ? edgeFade : 0;
				const float v0 = RayEnd(h0 + tol - dist, fade), v1 = RayEnd(h1 + tol - dist, fade);
				vis = v0 + (v1 - v0) * fr;
			}
		}
		if (gHeights != 0 && LightHeight(L) > 0)
		{   // on top of a short object: ShortTopVis; else the rays' short shadows
			float ph;
			const int kind = RayCell((int)floor(w.x / gCell), (int)floor(w.y / gCell), L.c.y & 0xFFFF, ph);
			if ((kind == RAY_SHORT_OBJECT || kind == RAY_SHORT_WALL) && LightHeight(L) > ph) vis *= ShortTopVis(L, w, ph, LightHeight(L));
			else vis *= ShortVis(row, rays, fpos, dist);
		}
	}
	float3 prgb;
	const float img = LightImages(L, dv, prgb);
	const float v = saturate(L.a.w * shapeV * vis * img);
	rgb = float3((L.c.x >> 16) & 0xFF, (L.c.x >> 8) & 0xFF, L.c.x & 0xFF) / 255.0 * prgb * erg;
	rgb += (float3(1, 1, 1) - rgb) * on;   // the object itself is shown as drawn (its glow, untinted)
	return v;
}

// gpuGiSample: cubic B-spline over the 4 x 4 cells around w; walls and what is behind them left out, the
// others' weights scaled up.
float4 GiSample(float2 w)
{
	const float2 u = w / gGiP.x - gGiRect.xy - 0.5;
	const int2 c0 = int2(floor(u));
	float4 cells[16];
	uint use = 0;
	[unroll] for (int k = 0; k < 16; ++k)
	{
		const int2 c = c0 - 1 + int2(k % 4, k / 4);
		cells[k] = float4(0, 0, 0, 0);
		if (c.x < 0 || c.y < 0 || c.x >= gGiRect.z || c.y >= gGiRect.w) continue;
		cells[k] = gGi.Load(int3(c, 0));
		if (cells[k].a >= 0) use |= 1u << (uint)k;
	}
	float cover;
	const float4 o = PatchBlend(cells, PatchSide(use, c0, gGiRect.xy, gGiP.x, w), GiWeights(u.x - c0.x), GiWeights(u.y - c0.y), cover);
	if (o.a <= GI_FLOOR) return float4(0, 0, 0, 0);
	return o * ((o.a - GI_FLOOR) / (1 - GI_FLOOR) / o.a);
}

// gpuDither: -0.5..0.5 per pixel (interleaved gradient noise).
float Dither(float2 px)
{
	const float t = 0.06711056 * px.x + 0.00583715 * px.y;
	const float a = 52.9829189 * (t - floor(t));
	return a - floor(a) - 0.5;
}

// gpuBayer, gpuDitherStep: brightness t (0..1) as one of gDither steps; the pattern decides which dots get the next higher one.
float Bayer(int2 p)
{
	const int2 a = p & 1, b = (p >> 1) & 1;
	return (((a.x ^ a.y) << 3 | a.y << 2 | (b.x ^ b.y) << 1 | b.y) + 0.5) / 16;
}
float DitherStep(float t, int2 p) { return floor(t * gDither + Bayer(p)) / gDither; }

// gpuAreaValue: the area fill at frame pixel w (brightness; rgb its colour).
float AreaValue(float2 w, out float3 rgb)
{
	rgb = float3(1, 1, 1);
	const float2 u = w / gArP.x - gArRect.xy - 0.5;
	const int2 c0 = int2(floor(u));
	float4 cells[16];
	uint use = 0;
	[unroll] for (int k = 0; k < 16; ++k)
	{
		const int2 c = c0 - 1 + int2(k % 4, k / 4);
		cells[k] = float4(0, 0, 0, 0);
		if (c.x < 0 || c.y < 0 || c.x >= gArRect.z || c.y >= gArRect.w) continue;
		cells[k] = gArea.Load(int3(c, 0));
		if (cells[k].a >= 0) use |= 1u << (uint)k;
	}
	float cover;
	const float4 o = PatchBlend(cells, PatchSide(use, c0, gArRect.xy, gArP.x, w), GiWeights(u.x - c0.x), GiWeights(u.y - c0.y), cover);
	const float m = max(o.r, max(o.g, o.b));
	if (o.a <= 0 || m <= 0) return 0;
	rgb = o.rgb / m;
	return m * min(1.0, o.a / gArP.y);
}

// fillAt in gpuReferencePixel: light spill and area light, the brighter one's colour.
float FillAt(float2 p, out float3 rgb)
{
	float3 c1 = float3(1, 1, 1), c2 = float3(1, 1, 1);
	const uint fl = (uint)gArP.w;
	const float v1 = (fl & 1) ? AreaValue(p, c1) : 0, v2 = (fl & 2) ? RegionValue(p, c2) : 0;
	rgb = v1 >= v2 ? c1 : c2;
	return min(1.0, v1 + v2);
}

// ---------------------------------------------------------------------------------------- haze streaks and dust particles
// fxHash, fxMix, fxNoise, gpuStreaks, gpuDust in core/lumen_gpu.hpp, line for line.
static const int FX_WRAP = 64;   // kFxWrap
uint FxHash(uint a, uint b, uint c)
{
	uint x = (a * 73856093u) ^ (b * 19349663u) ^ (c * 83492791u);
	x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16;
	return x;
}
uint FxMix(uint x) { x ^= x >> 15; x *= 0x2c1b3c6du; x ^= x >> 12; x *= 0x297a2d39u; x ^= x >> 15; return x; }
uint PosMod(int a, int n) { return (uint)(((a % n) + n) % n); }
float FxH(int i, int k, int n) { return (float)(FxHash(PosMod(i, n), PosMod(k, FX_WRAP), (uint)n) & 0xFFFFu) / 65535.0; }
float FxNoise(float u, float t, int n)
{
	const float fu0 = floor(u), ft0 = floor(t);
	const int i0 = (int)fu0, t0 = (int)ft0;
	float fu = u - fu0, ft = t - ft0;
	fu = fu * fu * (3 - 2 * fu); ft = ft * ft * (3 - 2 * ft);
	const float a = FxH(i0, t0, n) + (FxH(i0 + 1, t0, n) - FxH(i0, t0, n)) * fu;
	const float b = FxH(i0, t0 + 1, n) + (FxH(i0 + 1, t0 + 1, n) - FxH(i0, t0 + 1, n)) * fu;
	return a + (b - a) * ft;
}
// the haze at w is multiplied by this (s = the light's streaks, lp = its position)
float Streaks(float s, float t, float2 w, float2 lp)
{
	const float u = (Atan2(w.y - lp.y, w.x - lp.x) / 6.2831853 + 0.5) * 128.0;
	const float p = (FxNoise(u, t, 128) + 0.5 * FxNoise(u * 2, t, 256)) / 1.5;
	return max(0.0, 1 + s * (2 * p - 1) * 1.5);
}
// how much of the light's dust is at w, 0..1
float Dust(uint row, float2 w)
{
	const float4 f0 = gFx[row * 4], f1 = gFx[row * 4 + 1], f2 = gFx[row * 4 + 2], f3 = gFx[row * 4 + 3];
	const float G = f2.z, amp = f3.w;
	float d = 0;
	[loop] for (int k = 0; k < 3; ++k)
	{
		const float2 off = k == 0 ? f1.xy : k == 1 ? f1.zw : f2.xy;
		const float ph = k == 0 ? f3.x : k == 1 ? f3.y : f3.z;
		const float2 q = w - off;
		const int cx = (int)floor(q.x / G), cy = (int)floor(q.y / G);
		[unroll] for (int ny = -1; ny <= 1; ++ny)
		[unroll] for (int nx = -1; nx <= 1; ++nx)
		{
			const int x = cx + nx, y = cy + ny;
			const uint h1 = FxHash(PosMod(x, FX_WRAP), PosMod(y, FX_WRAP), (uint)(k + 1));
			const uint h2 = FxMix(h1);
			const float r0 = (float)(h1 & 0xFFFFu) / 65536.0, r1 = (float)(h1 >> 16) / 65536.0;
			const float r2 = (float)(h2 & 0xFFu) / 256.0, r3 = (float)((h2 >> 8) & 0xFFu) / 256.0;
			const float r4 = (float)((h2 >> 16) & 0xFFu) / 255.0, r5 = (float)(h2 >> 24) / 255.0;
			const float2 p = float2((x + 0.15 + 0.7 * r0) * G + amp * sin(ph + 6.2831853 * r2),
			                        (y + 0.15 + 0.7 * r1) * G + amp * cos(ph + 6.2831853 * r3));
			const float r = 0.5 * (f0.z + (f0.w - f0.z) * r4), re = max(r, 0.75 * gPixel);
			const float a = saturate((re - length(q - p)) / gPixel + 0.5);
			d += a * (r * r) / (re * re) * (0.4 + 0.6 * r5);
		}
	}
	return min(1.0, d);
}

// What a lightmap pixel does to the picture below it (GpuShade in core/lumen_gpu.hpp; shaders/lumen_show.hlsl applies it).
struct Shade
{
	float4 light : SV_Target0;   // rgb: the picture is multiplied by it; a: how dark it is, whatever the colours are
	float4 air : SV_Target1;     // rgb: haze, dust and lens flares, added; a: the most of the three (bound only while something makes any)
};
// gpuEdgeRim: how much of a light at l, behind the walls, wall point w gets.
float EdgeRim(float2 w, float2 l, float depth, float fade, bool cover)
{
	float2 at[3][4], face[3][4];                  // the edges near w, and near two points a depth further along: open point, way it faces
	float dist[3][4], light[3][4], runs[3][4], keep[4];
	float2 from[3]; from[0] = w; from[1] = w; from[2] = w;
	float most = 0, least = 1e9;
	[loop] for (int g = 0; g < 3; ++g)
	{
		float4 left; float2 p[4];
		DepthPoints(from[g], depth, g == 0 ? fade : 0.0, left, p);
		[loop] for (int k = 0; k < 4; ++k)
		{
			const float d = length(p[k] - from[g]);
			at[g][k] = p[k]; dist[g][k] = d; light[g][k] = -1; runs[g][k] = 1;       // (-1: none)
			face[g][k] = d < 0.01 ? float2(0, 0) : (p[k] - from[g]) / d;
			if (g == 0) keep[k] = left[k];
			if (left[k] <= 0 || d < 0.01) continue;
			bool seen = false;
			[loop] for (int j = 0; j < k; ++j) seen = seen || (light[g][j] >= 0 && abs(at[g][j].x - p[k].x) + abs(at[g][j].y - p[k].y) < 1.0);
			if (seen) continue;
			light[g][k] = 0;
			float much = 1;
			if (g > 0)
			{
				float t = 0;
				[loop] for (int i = 0; i < 4; ++i) if (light[0][i] >= 0) t = max(t, EdgeTurned(at[0][i], face[0][i], p[k], face[g][k]));
				const float s = max(0.0, 1.0 - d / depth);
				runs[g][k] = s;
				much = t > 0 ? s : 0.0;
			}
			if (much > 0) light[g][k] = EdgeLit(from[g], p[k], l) * (cover ? RegionCover(p[k], 0) : 1.0);
			if (g == 0)
			{
				most = max(most, light[g][k]);
				if (d < least) { least = d; const float2 n = float2(-face[0][k].y, face[0][k].x) * (depth - 0.37); from[1] = w - n; from[2] = w + n; }
			}
		}
		if (most <= 0) return 0;
	}
	float v = 0;
	[loop] for (int a = 0; a < 4; ++a)
	{
		const float own = light[0][a];
		if (own < 0) continue;
		const float here = own * (1.0 - min(1.0, dist[0][a] / max(depth, 1.0)) * (1.0 - own));
		float more = 0;
		[loop] for (int b = 0; b < 12; ++b) more = max(more, EdgeTurned(at[0][a], face[0][a], at[b >> 2][b & 3], face[b >> 2][b & 3]) * runs[b >> 2][b & 3] * (light[b >> 2][b & 3] - here));
		v = max(v, keep[a] * (here + more * min(1.0, 12.0 * own)));
	}
	return v;
}

// gpuExpose: light brighter than the picture as drawn, as bright as if each channel stopped at 1, in the light's own colour.
float3 Expose(float3 t)
{
	const float3 W = float3(0.3, 0.6, 0.1);
	const float all = dot(t, W), kept = dot(min(1.0, t), W);
	return all > kept ? min(2.0, t * kept / all) : t;
}
// One light's brightness and colour.
void AddLight(float v, float3 rgb, inout float lit, inout float3 sum) { lit += v; sum += v * (gTint == 0 ? float3(1, 1, 1) : rgb); }

Shade PSMain(float4 pos : SV_Position)
{
	const float2 w = gOrigin + (floor(pos.xy) + 0.5) * gPixel;
	float lit = 0;
	float3 sum = float3(0, 0, 0), through = float3(1, 1, 1);   // the light per colour channel; see AddAir
	// An area light may hide the light outside its fill: in open space everything there is scaled by how far it is inside
	// (below), in a wall each light, by the place it comes into the wall from; cover: the open space nearest to the wall point.
	const bool wall = InAnyWall(w), hide = ((uint)gArP.w & 4) != 0, hideInWall = hide && wall;
	float cover = 1;
	if (hideInWall) cover = RegionCover(w, 0);
	if (gArP.w > 0)
	{
		// area lights: their fill, added like one more light, in its colour
		float3 rgb = float3(1, 1, 1);
		float v = 0;
		if (!wall) v = FillAt(w, rgb);
		else if (gArP.z > 0 && gDepth.z > 0)
		{
			float4 left; float2 p[4];
			DepthPoints(w, gArP.z, gArQ.y, left, p);
			[loop] for (int k = 0; k < 4; ++k)
			{
				if (left[k] <= 0) continue;
				float inFill = 1;
				if (hideInWall) inFill = RegionCover(p[k], 0);
				float3 c;
				const float t = FillAt(p[k], c) * left[k] * inFill;
				if (t > v) { v = t; rgb = c; }
				cover = max(cover, inFill);
			}
		}
		if (v > 0) AddLight(v, rgb, lit, sum);
	}
	const uint2 se = gTiles.Load(int3(uint2(pos.xy) / TILE, 0));   // only the lights that reach this tile
	[loop] for (uint q = 0; q < se.y; ++q)
	{
		const uint row = gIndex.Load((int)(se.x + q));
		const LightData L = gLights[row];
		float3 rgb;
		float v = LightValue(row, w, rgb);
		bool rimOnly = false;
		if (v > 0 && wall && LightWallsOnly(L)) rimOnly = WallStops(L, w);
		if (rimOnly)
		{
			// a light behind the walls: only their edges facing it
			v *= L.b.y > 0 && gDepth.z > 0 ? EdgeRim(w, L.a.xy, L.b.y, (float)(L.c.z >> 24), hideInWall) : 0.0;
		}
		else if (v > 0 && hideInWall) v *= LightCover(row, w, cover);
		if (v <= 0) continue;
		AddLight(v, rgb, lit, sum);
		const float haze = (float)((L.c.y >> 16) & 0xFF) / 255.0;
		float4 fx = float4(0, 0, 0, 0);
		if (gFxOn != 0) fx = gFx[row * 4];
		if (haze > 0)
		{
			// haze: lit parts only
			float hv = haze * v;
			if (fx.x > 0) hv *= Streaks(fx.x, gFx[row * 4 + 2].w, w, L.a.xy);   // (an if: ?: would run both sides)
			AddAir(hv, rgb, through);
		}
		if (fx.y > 0) AddAir(fx.y * v * Dust(row, w), rgb, through);   // dust: lit specks
	}
	bool giHere = false;
	if (gGiP.y > 0)
	{
		// bounced light (global illumination): added like one more light, in its colour
		float4 g = float4(0, 0, 0, 0);
		if (!wall) g = GiSample(w);
		else if (gGiQ.x > 0 && gDepth.z > 0)
		{
			// inside a wall: only within the depth into walls of open space, with the bounced light found there
			float4 left; float2 p[4];
			DepthPoints(w, gGiQ.x, gGiQ.z, left, p);
			[loop] for (int k = 0; k < 4; ++k)
			{
				if (left[k] <= 0) continue;
				float4 t = GiSample(p[k]) * left[k];
				if (hideInWall) t *= RegionCover(p[k], 0);
				if (t.a > g.a) g = t;
			}
		}
		if (g.a > 0)
		{
			const float v = min(1.0, gGiP.y * g.a);
			const float3 rgb = g.rgb / g.a;
			AddLight(v, rgb, lit, sum);
			giHere = true;
		}
	}
	if (hide && !wall)
	{
		// an area light hides the light outside its fill (gpuRegionCover)
		const float k = RegionCover(w, 0);
		lit *= k; sum *= k; through = 1 - (1 - through) * k;
	}
	if (gFlareCount > 0) Flares(w, through);   // lens flares: over everything (hidden lights have none)
	if (gDither > 0)
	{
		// the light between the darkness and fully lit in steps, colours as they are; the same for haze and flares
		const int2 p = int2(floor(w / gPixel));
		const float room = 1 - gAmbient;
		if (room > 0 && lit > 0)
		{
			const float t = min(1.0, lit / room), k = DitherStep(t, p) / t;
			lit *= k; sum *= k;
		}
		const float h = 1 - min(through.r, min(through.g, through.b));
		if (h > 0) through = 1 - (1 - through) * (DitherStep(h, p) / h);
	}
	Shade o;
	const float dark = 1 - min(1.0, gAmbient + lit);
	// dither against banding in the soft bounced light, only where something is drawn
	const float grain = giHere && gDither <= 0 && dark > 2 / 255.0 ? Dither(floor(pos.xy)) / 255.0 : 0;
	sum += gAmbient * gAmbientColor;   // the ambient light
	o.light = float4(max(0.0, Expose(sum) - grain) * through, dark);
	o.air = float4(1 - through, 1 - min(through.r, min(through.g, through.b)));
	return o;
}


// ---------------------------------------------------------------------------------------------------- global illumination
// gpuGiSolid / gpuGiSeed / gpuGiStep in core/lumen_gpu.hpp, line for line. The seed pass draws one pixel per grid cell;
// the step pass runs giSteps times, reading the previous step (gGi) and writing the next.
bool GridSolid(int gx, int gy, float cell)
{
	const int4 r = int4(floor(float2(gx, gy) * cell / gCell), ceil(float2(gx + 1, gy + 1) * cell / gCell)) - gMask.xyxy;
	const int4 m = int4(max(r.xy, 0), min(r.zw, gMask.zw));
	[loop] for (int y = m.y; y < m.w; ++y)
		[loop] for (int x = m.x; x < m.z; ++x) if (gMaskTex.Load(int3(x, y, 0)) != 0) return true;
	return false;
}
// gpuGridOutside: the whole cell lies outside Fusion's frame.
bool GridOutside(int gx, int gy, float cell)
{
	return gFrameW > 0 && ((gx + 1) * cell <= 0 || (gy + 1) * cell <= 0 || gx * cell >= gFrameW || gy * cell >= gFrameH);
}
bool GiSolid(int gx, int gy) { return GridSolid(gx, gy, gGiP.x); }

float4 GISeedPS(float4 pos : SV_Position) : SV_Target
{
	const int gx = gGiRect.x + (int)pos.x, gy = gGiRect.y + (int)pos.y;
	if (GridOutside(gx, gy, gGiP.x) || GiSolid(gx, gy)) return float4(0, 0, 0, -1);
	if (!GiSolid(gx - 1, gy) && !GiSolid(gx + 1, gy) && !GiSolid(gx, gy - 1) && !GiSolid(gx, gy + 1)) return float4(0, 0, 0, 0);
	const float2 w = (float2(gx, gy) + 0.5) * gGiP.x;
	float sum = 0;
	float3 c = float3(0, 0, 0);
	[loop] for (uint q = 0; q < gLightCount; ++q)
	{
		float3 rgb;
		const float v = LightValue(q, w, rgb);
		if (v <= 0) continue;
		sum += v; c += v * rgb;
	}
	if (sum <= 0) return float4(0, 0, 0, 0);
	const float k = min(1.0, sum) / sum;
	return float4(c * k, sum * k);
}

// gpuGiOpen: a grid cell inside the grid that is not a wall.
bool GiOpen(int2 c)
{
	return c.x >= 0 && c.y >= 0 && c.x < gGiRect.z && c.y < gGiRect.w && gGi.Load(int3(c, 0)).a >= 0;
}

// gpuGiStep: the brightest of the cell and its 16 neighbours (8 next to it, 8 a knight's move away), each dimmed by its
// distance; a move only through open cells.
float4 GIStepPS(float4 pos : SV_Position) : SV_Target
{
	const int2 p = int2(pos.xy);
	const float4 c = gGi.Load(int3(p, 0));
	if (c.a < 0) return c;
	float4 best = c;
	[unroll] for (int m = 0; m < 16; ++m)
	{
		const int2 d = m == 0 ? int2(1, 0) : m == 1 ? int2(-1, 0) : m == 2 ? int2(0, 1) : m == 3 ? int2(0, -1) :
		               m == 4 ? int2(1, 1) : m == 5 ? int2(1, -1) : m == 6 ? int2(-1, 1) : m == 7 ? int2(-1, -1) :
		               m == 8 ? int2(2, 1) : m == 9 ? int2(2, -1) : m == 10 ? int2(-2, 1) : m == 11 ? int2(-2, -1) :
		               m == 12 ? int2(1, 2) : m == 13 ? int2(-1, 2) : m == 14 ? int2(1, -2) : int2(-1, -2);
		const int2 n = p + d;
		if (n.x < 0 || n.y < 0 || n.x >= gGiRect.z || n.y >= gGiRect.w) continue;
		const float4 nb = gGi.Load(int3(n, 0));
		if (nb.a <= 0) continue;
		float k = gGiP.z;
		if (m >= 8)
		{
			const int2 sg = int2(sign(d.x), sign(d.y));
			const bool wide = abs(d.x) == 2;
			if (wide ? (!GiOpen(int2(p.x + sg.x, p.y)) || !GiOpen(p + sg)) : (!GiOpen(int2(p.x, p.y + sg.y)) || !GiOpen(p + sg))) continue;
			k = gGiQ.y;
		}
		else if (d.x != 0 && d.y != 0)
		{
			if (!GiOpen(int2(n.x, p.y)) && !GiOpen(int2(p.x, n.y))) continue;
			k = gGiP.w;
		}
		if (nb.a * k > best.a) best = nb * k;
	}
	return best;
}

// gpuGiBlur: 3 x 3 tent-weighted average of the open cells around an open cell (walls left out).
float4 GIBlurPS(float4 pos : SV_Position) : SV_Target
{
	const int2 p = int2(pos.xy);
	const float4 c = gGi.Load(int3(p, 0));
	if (c.a < 0) return c;
	float4 acc = float4(0, 0, 0, 0);
	float ws = 0;
	[unroll] for (int dy = -1; dy <= 1; ++dy)
		[unroll] for (int dx = -1; dx <= 1; ++dx)
		{
			const int2 n = p + int2(dx, dy);
			if (n.x < 0 || n.y < 0 || n.x >= gGiRect.z || n.y >= gGiRect.w) continue;
			const float4 nb = gGi.Load(int3(n, 0));
			if (nb.a < 0) continue;
			const float wt = (2 - (dx != 0 ? 1 : 0)) * (2 - (dy != 0 ? 1 : 0));
			acc += wt * nb; ws += wt;
		}
	return acc / ws;
}

// ---------------------------------------------------------------------------------------------------- area lights
// gpuAreaSeed / gpuAreaStep / gpuGridBlur in core/lumen_gpu.hpp, line for line.
float4 AreaSeedPS(float4 pos : SV_Position) : SV_Target
{
	const int gx = gArRect.x + (int)pos.x, gy = gArRect.y + (int)pos.y;
	if ((gArQ.z <= 0 && GridOutside(gx, gy, gArP.x)) || GridSolid(gx, gy, gArP.x)) return float4(0, 0, 0, -1);
	float4 o = float4(0, 0, 0, 0);
	[loop] for (uint q = 0; q < gLightCount; ++q)
	{
		const LightData L = gLights[q];
		const float area = (float)((L.c.y >> 24) & 0xFF) / 255.0;   // light spill
		if (area <= 0) continue;
		if ((int)floor(L.a.x / gArP.x) != gx || (int)floor(L.a.y / gArP.x) != gy) continue;
		if (L.a.z <= o.a) continue;
		const float k = area * min(1.0, L.a.w);
		o = float4(float3((L.c.x >> 16) & 0xFF, (L.c.x >> 8) & 0xFF, L.c.x & 0xFF) / 255.0 * k, L.a.z);
	}
	return o;
}

bool ArOpen(int2 c)
{
	return c.x >= 0 && c.y >= 0 && c.x < gArRect.z && c.y < gArRect.w && gArea.Load(int3(c, 0)).a >= 0;
}

float4 AreaStepPS(float4 pos : SV_Position) : SV_Target
{
	const int2 p = int2(pos.xy);
	const float4 c = gArea.Load(int3(p, 0));
	if (c.a < 0) return c;
	float4 best = c;
	[unroll] for (int m = 0; m < 16; ++m)
	{
		const int2 d = m == 0 ? int2(1, 0) : m == 1 ? int2(-1, 0) : m == 2 ? int2(0, 1) : m == 3 ? int2(0, -1) :
		               m == 4 ? int2(1, 1) : m == 5 ? int2(1, -1) : m == 6 ? int2(-1, 1) : m == 7 ? int2(-1, -1) :
		               m == 8 ? int2(2, 1) : m == 9 ? int2(2, -1) : m == 10 ? int2(-2, 1) : m == 11 ? int2(-2, -1) :
		               m == 12 ? int2(1, 2) : m == 13 ? int2(-1, 2) : m == 14 ? int2(1, -2) : int2(-1, -2);
		const int2 n = p + d;
		if (n.x < 0 || n.y < 0 || n.x >= gArRect.z || n.y >= gArRect.w) continue;
		const float4 nb = gArea.Load(int3(n, 0));
		if (nb.a <= 0) continue;
		float len = gArP.x;
		if (m >= 8)
		{
			const int2 sg = int2(sign(d.x), sign(d.y));
			const bool wide = abs(d.x) == 2;
			if (wide ? (!ArOpen(int2(p.x + sg.x, p.y)) || !ArOpen(p + sg)) : (!ArOpen(int2(p.x, p.y + sg.y)) || !ArOpen(p + sg))) continue;
			len = gArP.x * 2.23606798;
		}
		else if (d.x != 0 && d.y != 0)
		{
			if (!ArOpen(int2(n.x, p.y)) && !ArOpen(int2(p.x, n.y))) continue;
			len = gArP.x * 1.41421356;
		}
		const float left = nb.a - len;
		if (left > best.a) best = float4(nb.rgb, left);
	}
	return best;
}

float4 AreaBlurPS(float4 pos : SV_Position) : SV_Target
{
	const int2 p = int2(pos.xy);
	const float4 c = gArea.Load(int3(p, 0));
	if (c.a < 0) return c;
	float4 acc = float4(0, 0, 0, 0);
	float ws = 0;
	[unroll] for (int dy = -1; dy <= 1; ++dy)
		[unroll] for (int dx = -1; dx <= 1; ++dx)
		{
			const int2 n = p + int2(dx, dy);
			if (n.x < 0 || n.y < 0 || n.x >= gArRect.z || n.y >= gArRect.w) continue;
			const float4 nb = gArea.Load(int3(n, 0));
			if (nb.a < 0) continue;
			const float wt = (2 - (dx != 0 ? 1 : 0)) * (2 - (dy != 0 ? 1 : 0));
			acc += wt * nb; ws += wt;
		}
	return acc / ws;
}

// ---------------------------------------------------------------------------------------- the walls' depth map
// gpuReferenceDepth in core/lumen_gpu.hpp: down each column, then across the rows, then the smoothing.
bool SolidCell(int2 c)   // (any obstacle cell in it; outside the frame: solid)
{
	c = c * gDepthScale - gMask.xy;
	if (c.x < 0 || c.y < 0 || c.x + gDepthScale > gMask.z || c.y + gDepthScale > gMask.w) return true;
	bool solid = false;
	[loop] for (int y = 0; y < gDepthScale && !solid; ++y)
		[loop] for (int x = 0; x < gDepthScale && !solid; ++x)
			solid = gMaskTex.Load(int3(c + int2(x, y), 0)) != 0;
	return solid;
}
bool OpenSource(int2 c)   // gpuOpenSource
{
	if (SolidCell(c)) return false;
	if (SolidCell(c - int2(1, 0)) && SolidCell(c + int2(1, 0))) return false;
	return !(SolidCell(c - int2(0, 1)) && SolidCell(c + int2(0, 1)));
}
// x, y: cells to the nearest open cell down and up this column (DEPTH_NONE = none near enough)
uint4 DepthColumnPS(float4 pos : SV_Position) : SV_Target
{
	const int2 c = gDepth.xy + int2(pos.xy);
	uint4 o = uint4(DEPTH_NONE, DEPTH_NONE, 0, 0);
	[loop] for (int n = 0; n <= gDepth.z; ++n)
	{
		if (o.x == DEPTH_NONE && OpenSource(c + int2(0, n))) o.x = (uint)n;
		if (o.y == DEPTH_NONE && OpenSource(c - int2(0, n))) o.y = (uint)n;
		if (o.x != DEPTH_NONE && o.y != DEPTH_NONE) break;
	}
	return o;
}
uint4 DepthRowPS(float4 pos : SV_Position) : SV_Target
{
	const int2 p = int2(pos.xy);
	uint4 o = uint4(DEPTH_NONE, DEPTH_NONE, DEPTH_NONE, DEPTH_NONE);
	if (!SolidCell(gDepth.xy + p)) return uint4(0, 0, 0, 0);
	int4 best = int4(0x7FFFFFFF, 0x7FFFFFFF, 0x7FFFFFFF, 0x7FFFFFFF);
	[loop] for (int x = 0; x <= gDepth.z; ++x)
	{
		if (x * x >= max(max(best.x, best.y), max(best.z, best.w))) break;
		const uint2 r = gDepthMap.Load(int3(p + int2(x, 0), 0)).xy, l = gDepthMap.Load(int3(p - int2(x, 0), 0)).xy;
		const uint4 y = uint4(r.x, l.x, r.y, l.y);
		const int4 d = x * x + int4(y * y);
		const bool4 nearer = y != DEPTH_NONE && d < best;
		best = nearer ? d : best;
		o = nearer ? ((uint)x | (y << 8)) : o;
	}
	return o;
}

// Pixels from the middle of map cell c to the nearest open cell (at most as far as the map looks).
float DepthDistance(int2 c)
{
	const uint4 v = gDepthMap.Load(int3(c, 0));
	const float4 x = max(0.0, float4(v & 0xFF) - 0.5), y = max(0.0, float4(v >> 8) - 0.5);
	const float4 d = v != DEPTH_NONE ? x * x + y * y : 1e9;
	return min((float)gDepth.z, sqrt(min(min(d.x, d.y), min(d.z, d.w)))) * gCell * gDepthScale;
}
static const int DEPTH_TAPS = 16;          // kDepthTaps
// gpuDepthSmoothed: the distance into a straight wall whose average over a disc round it is a, both in the disc's radius.
float DepthSmoothed(float a)
{
	const float x = max(0.0, (a - 0.2122) / 0.7878);
	return a >= 1 ? a : x * (1.4845 + x * (-0.7964 + x * 0.3119));
}
uint4 DepthSmoothPS(float4 pos : SV_Position) : SV_Target
{
	const int2 p = int2(pos.xy);
	const float size = gCell * gDepthScale, d = DepthDistance(p);
	const float rad = gDepthSmooth / size;
	uint o = 0;
	if (d > 0)
	{
		float sum = 0;
		[loop] for (int i = 0; i < DEPTH_TAPS; ++i)
		{
			const float a = i * 2.3999632, r = rad * sqrt((i + 0.5) / DEPTH_TAPS);
			const int2 q = int2(floor(float2(cos(a), sin(a)) * r + 0.5));
			sum += DepthDistance(p + q) + DepthDistance(p - q);
		}
		o = (uint)(64 * DepthSmoothed(sum / (2 * DEPTH_TAPS) / gDepthSmooth) * gDepthSmooth + 0.5);
	}
	return uint4(o, 0, 0, 0);
}

// ---------------------------------------------------------------------------------------------------- ray pass
// One instance per light to recast; its quad covers that light's row of the ray texture, one pixel per ray. The pixel
// shader walks the obstacle map from the light outward, cell by cell (gpuReferenceRay in core/lumen_gpu.hpp, line for
// line, which the tests check against the processor's Engine::castRay).
struct RayVSOut
{
	float4 pos : SV_Position;
	nointerpolation uint row : ROW;
};

RayVSOut RayVS(uint id : SV_VertexID, uint inst : SV_InstanceID)
{
	const uint row = gRows[inst >> 2][inst & 3];
	const float2 c = float2((id == 1 || id == 4 || id == 5) ? 1.0 : 0.0, (id == 2 || id == 3 || id == 5) ? 1.0 : 0.0);
	const float px = c.x * LightRays(gLights[row]), py = row + c.y;   // only as wide as this light's rays
	RayVSOut o;
	o.pos = float4(-1 + 2 * px / gRayInfo.x, 1 - 2 * py / gRayInfo.y, 0, 1);
	o.row = row;
	return o;
}

// walkRay's enter: short cells from t (sh, s2: the shadows kept, n of them)
int ShortEnter(float4 sh, float2 s2, int n, float t)
{
	const float last = n == 1 ? sh.y : (n == 2 ? sh.w : s2.y);
	return n > 0 && t <= last ? n - 1 : n;        // inside the last shadow: it goes on; past it: a new one
}
// walkRay's close: short cells entered at tIn and left at t, their shadow ending at end; a third one: the two with the
// smallest gap between them become one (walkRay)
void ShortClose(inout float4 sh, inout float2 s2, inout int n, int cur, float tIn, float t, float end, float C)
{
	if (!(end > t)) return;                       // nothing past them (left at once: t can be 0, even -0)
	if (cur == n)
	{
		if (cur == 0) sh.xy = float2(t, end); else if (cur == 1) sh.zw = float2(t, end); else s2 = float2(t, end);
		n = cur + 1;
	}
	else
	{
		float2 o = cur == 0 ? sh.xy : (cur == 1 ? sh.zw : s2);
		o = float2(tIn - o.x <= 2 * C ? t : o.x, max(o.y, end));
		if (cur == 0) sh.xy = o; else if (cur == 1) sh.zw = o; else s2 = o;
	}
	if (n > 2)
	{
		if (sh.z - sh.y <= s2.x - sh.w) sh = float4(sh.x, max(sh.y, sh.w), s2);   // (the first gap the smallest, or as small)
		else sh.w = max(sh.w, s2.y);
		n = 2;
	}
}

// One ray of light `row` (gpuReferenceRay and walkRay in core/lumen_gpu.hpp, line for line): the distance to the first
// full hit, and in sh up to two short shadows (where each starts, where it ends; NOHIT: none).
float WalkRay(uint row, int k, out float4 sh)
{
	sh = float4(NOHIT, NOHIT, NOHIT, NOHIT);
	const LightData L = gLights[row];
	const int rays = LightRays(L);
	if (k >= rays) return NOHIT;
	const float C = gCell;
	const float a = -PI + (2 * PI) * k / rays;
	const float dx = cos(a), dy = sin(a);
	if ((L.c.z & 7) == 3 && L.d.y > -0.9999)      // rayInShape: a cone casts only the rays inside it (plus a margin)
	{
		const float lx = dx * L.d.z - dy * L.d.w, ly = dx * L.d.w + dy * L.d.z;
		const float margin = sin(min(1.5, 4 * 6.2831853 / max(1, rays)));
		if (L.d.x * lx - L.d.y * abs(ly) < -margin) return NOHIT;
	}
	const float maxDist = L.a.z + C + L.b.y;
	const float lightHeight = LightHeight(L);
	const uint bits = L.c.y & 0xFFFF;
	int cx = (int)floor(L.a.x / C), cy = (int)floor(L.a.y / C);
	const int sx = dx > 0 ? 1 : -1, sy = dy > 0 ? 1 : -1;
	const float tdx = dx != 0 ? C / abs(dx) : NOHIT, tdy = dy != 0 ? C / abs(dy) : NOHIT;
	float tmx = dx > 0 ? ((cx + 1) * C - L.a.x) / dx : (dx < 0 ? (cx * C - L.a.x) / dx : NOHIT);
	float tmy = dy > 0 ? ((cy + 1) * C - L.a.y) / dy : (dy < 0 ? (cy * C - L.a.y) / dy : NOHIT);
	// the light's own object's cells, x0 y0 x1 y1 (x1, y1 exclusive; none: an empty rectangle), which never shadow it
	const uint ownPacked = asuint(L.b.w);
	const int4 own = ownPacked == 0 ? int4(0, 0, 0, 0)
		: int4(cx, cy, cx, cy) + int4(ownPacked & 0xFF, (ownPacked >> 8) & 0xFF, (ownPacked >> 16) & 0xFF, ownPacked >> 24) - 128;
	bool inShort = false;   // inside short cells that make the shadow (walkRay: met again inside it they lengthen it)
	float shortH = 0, shortIn = 0;
	int n = 0, cur = 0;
	float2 s2 = float2(NOHIT, NOHIT);   // (a third shadow while it is made)
	const int maxSteps = (int)(2 * maxDist / C) + 4;
	bool startIn = false;   // the start cell is a wall or an object: passed for the first cell length (walkRay)
	{   // the start cell: a light above a short object is in it from the start (walkRay)
		float h0;
		const int c0 = RayCell(cx, cy, bits, h0);
		const bool inOwn0 = cx >= own.x && cx < own.z && cy >= own.y && cy < own.w;
		if (((c0 == RAY_SHORT_OBJECT && !inOwn0) || c0 == RAY_SHORT_WALL) && lightHeight > h0) { cur = ShortEnter(sh, s2, n, 0); inShort = true; shortH = h0; shortIn = 0; }
		startIn = c0 == RAY_WALL || (c0 == RAY_OBJECT && !inOwn0);
	}
	[loop] for (int s = 0; s < maxSteps; ++s)
	{
		float t;
		if (tmx < tmy) { t = tmx; cx += sx; tmx += tdx; } else { t = tmy; cy += sy; tmy += tdy; }
		if (t > maxDist) break;
		float h;
		int c = RayCell(cx, cy, bits, h);
		if ((c == RAY_OBJECT || c == RAY_SHORT_OBJECT) && cx >= own.x && cx < own.z && cy >= own.y && cy < own.w) continue;   // its own object
		if (startIn && t < C && (c == RAY_WALL || c == RAY_OBJECT)) continue;   // still at the face it started in
		if (c == RAY_SHORT_OBJECT || c == RAY_SHORT_WALL)
		{
			if (lightHeight > h)
			{
				if (!inShort) { cur = ShortEnter(sh, s2, n, t); inShort = true; shortH = h; shortIn = t; }
				else shortH = max(shortH, h);
				continue;
			}
			c = c == RAY_SHORT_OBJECT ? RAY_OBJECT : RAY_WALL;          // as tall as the light, or more: a full hit
		}
		if (inShort) { ShortClose(sh, s2, n, cur, shortIn, t, t * lightHeight / (lightHeight - shortH), C); inShort = false; }
		if (c == RAY_OPEN)
		{
			const int2 m = int2(cx, cy) - gMask.xy;   // outside the mask, heading further away: nothing more to meet (walkRay)
			if ((m.x < 0 && dx <= 0) || (m.x >= gMask.z && dx >= 0) || (m.y < 0 && dy <= 0) || (m.y >= gMask.w && dy >= 0)) break;
			continue;
		}
		return t;
	}
	if (inShort) ShortClose(sh, s2, n, cur, shortIn, maxDist, maxDist, C);
	return NOHIT;
}

float RayPS(RayVSOut i) : SV_Target
{
	float4 sh;
	return WalkRay(i.row, (int)i.pos.x, sh);
}

// The ray pass with heights: the short shadows too, into a second target (gShortHits)
struct RayHeightsOut { float hit : SV_Target0; float4 sh : SV_Target1; };
RayHeightsOut RayHeightsPS(RayVSOut i)
{
	RayHeightsOut o;
	o.hit = WalkRay(i.row, (int)i.pos.x, o.sh);
	return o;
}

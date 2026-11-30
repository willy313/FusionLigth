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
	uint gTint;            // 1 = coloured lights tint
	float3 gAmbientColor;  // colour of the darkness, 0..1
	float gPremultiply;    // 1 = output colour multiplied by coverage
	int4 gMask;            // obstacle mask: x, y (first cell), width, height (cells)
};

struct LightData
{
	float4 a;   // x, y, radius (reach), brightness
	float4 b;   // falloff, edge, rays, hits row
	uint4 c;    // colour 0xRRGGBB, solid mask, shape (LightShape), softness (asfloat)
	float4 d;   // shape: ellipse / rectangle X and Y radius, or cone sin / cos of half its width; then cos / sin of the rotation
};

cbuffer Lights : register(b1)
{
	LightData gLights[1024];
};

Texture2D<float> gHits : register(t0);    // one row per light: distance to the first blocking cell, per ray
Texture2D<uint> gMaskTex : register(t1);  // 16 bits per cell: bit k = Lumen layer k (above 14 share 14), bit 15 = backdrops
Texture2D<uint2> gTiles : register(t2);   // per 32 x 32 pixel tile: first entry in gIndex, number of lights
Buffer<uint> gIndex : register(t3);       // light numbers (16-bit), tile after tile (see gpuBuildTiles in core/lumen_gpu.hpp)
static const uint TILE = 32;              // kGpuTile in core/lumen_gpu.hpp

static const float PI = 3.14159265358979;
static const float NOHIT = 1e30;

// Ray pass: which rows of the ray texture to recast (one instance per row) and the texture's size.
cbuffer Rays : register(b2)
{
	uint4 gRayInfo;     // x, y: ray texture width, height
	uint4 gRows[256];   // row numbers, 4 per entry (1024 at most)
};

// lightShapeFactor in core/lumen_gpu.hpp, line for line: the fade from the centre times the fade at the outline.
float LightShape(LightData L, float2 dv, float dist)
{
	const float lx = dv.x * L.d.z - dv.y * L.d.w, ly = dv.x * L.d.w + dv.y * L.d.z;
	const uint shape = L.c.z;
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

// One triangle that covers the whole target.
float4 VSMain(uint id : SV_VertexID) : SV_Position
{
	float2 t = float2((id << 1) & 2, id & 2);
	return float4(t.x * 2 - 1, 1 - t.y * 2, 0, 1);
}

float4 PSMain(float4 pos : SV_Position) : SV_Target
{
	const float2 w = gOrigin + (floor(pos.xy) + 0.5) * gPixel;
	float lit = 0, tw = 0;
	float3 tc = float3(0, 0, 0);
	const uint2 se = gTiles.Load(int3(uint2(pos.xy) / TILE, 0));   // only the lights that reach this tile
	[loop] for (uint q = 0; q < se.y; ++q)
	{
		const LightData L = gLights[gIndex.Load((int)(se.x + q))];
		const float2 dv = w - L.a.xy;
		const float dist = length(dv);
		if (dist >= L.a.z) continue;
		const float shapeV = LightShape(L, dv, dist);
		if (shapeV <= 0) continue;
		float vis = 1;
		const int rays = (int)L.b.z;
		if (rays > 0)
		{
			const float fpos = (atan2(dv.y, dv.x) + PI) * rays / (2 * PI);
			int k0 = (int)fpos;
			const float fr = fpos - (float)k0;
			if (k0 >= rays) k0 -= rays; else if (k0 < 0) k0 += rays;
			const int k1 = (k0 + 1 == rays) ? 0 : k0 + 1;
			const int row = (int)L.b.w;
			const float h0 = gHits.Load(int3(k0, row, 0)), h1 = gHits.Load(int3(k1, row, 0));
			const float tolEmpty = gSoft, tolSolid = max(gSoft, L.b.y);
			if (dist <= min(h0, h1) + tolEmpty - gSoft) vis = 1;
			else if (dist >= max(h0, h1) + tolSolid) vis = 0;
			else
			{
				bool solid = false;
				const int2 c = int2(floor(w / gCell)) - gMask.xy;
				if (c.x >= 0 && c.y >= 0 && c.x < gMask.z && c.y < gMask.w) solid = (gMaskTex.Load(int3(c, 0)) & L.c.y) != 0;
				const float tol = solid ? tolSolid : tolEmpty;
				const float v0 = saturate((h0 + tol - dist) / gSoft), v1 = saturate((h1 + tol - dist) / gSoft);
				vis = v0 + (v1 - v0) * fr;
			}
		}
		const float v = saturate(L.a.w * shapeV * vis);
		lit += v;
		if (gTint != 0 && (L.c.x & 0xFFFFFF) != 0xFFFFFF)
		{
			const float3 rgb = float3((L.c.x >> 16) & 0xFF, (L.c.x >> 8) & 0xFF, L.c.x & 0xFF) / 255.0;
			const float wt = 1 - min(rgb.r, min(rgb.g, rgb.b)), vw = v * wt;
			tw += vw; tc += vw * rgb;
		}
	}
	const float a = 1 - min(1.0, gAmbient + lit);
	float3 col = gAmbientColor;
	float cov = a;
	if (tw > 0)
	{
		const float s = min(1 - a, tw * 0.5);
		cov = a + s;
		if (cov > 0) col = (a * gAmbientColor + s * tc / tw) / cov;
	}
	if (gPremultiply != 0) col *= cov;
	return float4(col, cov);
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
	const float px = c.x * gLights[row].b.z, py = row + c.y;   // only as wide as this light's rays
	RayVSOut o;
	o.pos = float4(-1 + 2 * px / gRayInfo.x, 1 - 2 * py / gRayInfo.y, 0, 1);
	o.row = row;
	return o;
}

bool SolidCell(int x, int y, uint bits)
{
	const int2 m = int2(x, y) - gMask.xy;
	if (m.x < 0 || m.y < 0 || m.x >= gMask.z || m.y >= gMask.w) return false;
	return (gMaskTex.Load(int3(m, 0)) & bits) != 0;
}

float RayPS(RayVSOut i) : SV_Target
{
	const LightData L = gLights[i.row];
	const int rays = (int)L.b.z;
	const int k = (int)i.pos.x;
	if (k >= rays) return NOHIT;
	const float C = gCell;
	const float a = -PI + (2 * PI) * k / rays;
	const float dx = cos(a), dy = sin(a);
	if (L.c.z == 3 && L.d.y > -0.9999)               // rayInShape: a cone casts only the rays inside it (plus a margin)
	{
		const float lx = dx * L.d.z - dy * L.d.w, ly = dx * L.d.w + dy * L.d.z;
		const float margin = sin(min(1.5, 4 * 6.2831853 / max(1, rays)));
		if (L.d.x * lx - L.d.y * abs(ly) < -margin) return NOHIT;
	}
	const float maxDist = L.a.z + C + L.b.y;
	int cx = (int)floor(L.a.x / C), cy = (int)floor(L.a.y / C);
	const int sx = dx > 0 ? 1 : -1, sy = dy > 0 ? 1 : -1;
	const float tdx = dx != 0 ? C / abs(dx) : NOHIT, tdy = dy != 0 ? C / abs(dy) : NOHIT;
	float tmx = dx > 0 ? ((cx + 1) * C - L.a.x) / dx : (dx < 0 ? (cx * C - L.a.x) / dx : NOHIT);
	float tmy = dy > 0 ? ((cy + 1) * C - L.a.y) / dy : (dy < 0 ? (cy * C - L.a.y) / dy : NOHIT);
	bool leaving = SolidCell(cx, cy, L.c.y);
	const int maxSteps = (int)(2 * maxDist / C) + 4;
	[loop] for (int s = 0; s < maxSteps; ++s)
	{
		float t;
		if (tmx < tmy) { t = tmx; cx += sx; tmx += tdx; } else { t = tmy; cy += sy; tmy += tdy; }
		if (t > maxDist) return NOHIT;
		const bool solid = SolidCell(cx, cy, L.c.y);
		if (leaving) { if (!solid) leaving = false; }
		else if (solid) return t;
	}
	return NOHIT;
}

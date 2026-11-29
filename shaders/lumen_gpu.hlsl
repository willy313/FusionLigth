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
	float4 a;   // x, y, radius, brightness
	float4 b;   // falloff, edge, rays, hits row
	uint4 c;    // colour 0xRRGGBB, solid mask, -, -
};

cbuffer Lights : register(b1)
{
	LightData gLights[256];
};

Texture2D<float> gHits : register(t0);    // one row per light: distance to the first blocking cell, per ray
Texture2D<uint> gMaskTex : register(t1);  // one byte per cell: bit k = Lumen layer k, bit 7 = backdrops
Texture2D<uint2> gTiles : register(t2);   // per 16 x 16 pixel tile: first entry in gIndex, number of lights
Buffer<uint> gIndex : register(t3);       // light numbers, tile after tile (see gpuBuildTiles in core/lumen_gpu.hpp)
static const uint TILE = 16;

static const float PI = 3.14159265358979;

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
		const float u = 1 - dist / L.a.z;
		const float shape = (L.b.x == 1) ? u : (L.b.x == 2) ? u * u : pow(u, L.b.x);
		const float v = saturate(L.a.w * shape * vis);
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

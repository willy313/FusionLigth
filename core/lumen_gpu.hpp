// Lumen: GPU drawing (Direct3D 11). The CPU still casts the shadow rays (cheap, and the tested code); the GPU shades every
// lightmap pixel from them: distance, fade, shadow, edge lighting, colour tint and ambient. This header holds what the CPU
// hands over (GpuFrame), the renderer interface, and gpuReferencePixel: the shader's maths in C++, line for line, so the
// data and the formulas are tested on Linux against the CPU result (shaders/lumen_gpu.hlsl must stay in step with it).
// No Fusion or Direct3D types here.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace lumen {

constexpr int kGpuMaxLights = 256;   // lights per frame the shader takes (constant buffer size)
constexpr int kGpuMaxRays = 4096;    // rays per light at most (row width of the hits texture); the setting caps it lower

struct GpuLight {
	int id = 0;
	float x = 0, y = 0, radius = 1, brightness = 1, falloff = 2, edge = 2;
	std::uint32_t color = 0xFFFFFF;      // 0xRRGGBB
	std::uint32_t solidMask = 1;         // bits of the obstacle mask that block this light (rays, and edge lighting inside them)
	int rays = 0;                        // 0 = nothing can block this light
	const float* hits = nullptr;         // distance to the first blocking cell for each ray (rays values)
	std::uint64_t hitsVersion = 0;       // changes whenever hits change, so the renderer uploads only changed rows
};

struct GpuFrame {
	int width = 0, height = 0;           // output size in lightmap pixels
	float originX = 0, originY = 0;      // frame pixel at the output's top-left corner
	float pixel = 2;                     // frame pixels per lightmap pixel (the divisor)
	float cell = 2, soft = 1;            // obstacle grid cell size; the shadow edge's fade length (cell / 2)
	float ambient = 0;                   // 0..1
	std::uint32_t ambientColor = 0;      // 0xRRGGBB, the colour of the darkness
	bool tint = true;                    // coloured lights tint
	bool premultiply = false;            // output colour multiplied by coverage (Direct3D 11 surfaces may expect it)
	// obstacle mask: 16 bits per grid cell, bit k = Lumen layer k (layers above 14 share bit 14), bit 15 = backdrops
	int maskX = 0, maskY = 0, maskW = 0, maskH = 0;   // in cells
	const std::uint16_t* mask = nullptr;
	// Rays cast on the graphics card (GpuLight::hits is then null): the renderer recasts the rows of lights whose
	// hitsVersion changed, walking `mask`, which then covers the whole frame.
	bool raysOnGpu = false;
	std::uint64_t maskVersion = 0;
	// What changed since the previous version (maskVersion - 1): either everything (maskFull) or these boxes, in cells
	// relative to the mask's top-left. A renderer that missed a version uploads everything.
	struct Box { int x, y, w, h; };
	bool maskFull = true;
	std::vector<Box> maskUpdates;
	std::vector<GpuLight> lights;
};

class GpuRenderer {
public:
	virtual ~GpuRenderer() = default;
	// Draws the frame into the render target currently bound on the device context (Fusion's BeginRendering).
	virtual bool render(const GpuFrame& f, std::string& error) = 0;
	virtual std::string describe() const = 0;
	// How long the graphics card took for Lumen's pass, in ms, averaged over recent frames (measured with timestamp queries,
	// read a few frames later so nothing waits for the card). Negative until a measurement arrived.
	virtual double gpuMs() const { return -1; }
	virtual std::string stats() const { return std::string(); }   // upload counts (DebugInfo)
	virtual std::uint64_t lastPassBytes() const { return 0; }      // bytes sent to the graphics card by the last render()
	virtual std::uint64_t memoryBytes() const { return 0; }        // graphics card memory held by the renderer
	virtual bool canCastRays() const { return false; }             // the ray pass is available (GpuFrame::raysOnGpu)
#ifdef _WIN32
	// device: ID3D11Device*, context: ID3D11DeviceContext* (from Fusion's GetDriverInfo). Null + error if it cannot start.
	static std::unique_ptr<GpuRenderer> createD3D11(void* device, void* context, std::string& error);
#endif
};

// Tile culling: the output is cut into kGpuTile x kGpuTile pixel tiles; each tile lists the lights whose circle reaches one
// of its pixel centres, so the shader loops over those only (pixels no light reaches loop over none). A light is left out
// only if every pixel centre of the tile is at least its radius away, where its contribution is exactly zero anyway.
constexpr int kGpuTile = 16;
struct GpuTiles {
	int tilesX = 0, tilesY = 0;
	std::vector<std::uint32_t> ranges;    // per tile (row-major): first index into `indices`, count
	std::vector<std::uint32_t> indices;   // light numbers (positions in GpuFrame::lights)
};
inline void gpuBuildTiles(const GpuFrame& f, GpuTiles& t) {
	t.tilesX = (f.width + kGpuTile - 1) / kGpuTile; t.tilesY = (f.height + kGpuTile - 1) / kGpuTile;
	const size_t nt = (size_t)t.tilesX * t.tilesY;
	std::vector<std::uint32_t> counts(nt, 0);
	const int n = (int)(std::min)((size_t)kGpuMaxLights, f.lights.size());
	struct Span { int tx0, tx1, ty0, ty1; };
	std::vector<Span> spans((size_t)n);
	// pixel centre of output pixel i: originX + (i + 0.5) * pixel
	auto tileOf = [&](float w, float origin) { return (int)std::floor((w - origin) / f.pixel / kGpuTile); };
	for (int k = 0; k < n; ++k) {
		const GpuLight& L = f.lights[k];
		Span sp{ (std::max)(0, tileOf(L.x - L.radius, f.originX)), (std::min)(t.tilesX - 1, tileOf(L.x + L.radius, f.originX)),
		         (std::max)(0, tileOf(L.y - L.radius, f.originY)), (std::min)(t.tilesY - 1, tileOf(L.y + L.radius, f.originY)) };
		spans[(size_t)k] = sp;
		for (int ty = sp.ty0; ty <= sp.ty1; ++ty)
			for (int tx = sp.tx0; tx <= sp.tx1; ++tx) {
				// nearest pixel centre of the tile to the light
				const float cx0 = f.originX + (tx * kGpuTile + 0.5f) * f.pixel, cx1 = f.originX + ((std::min)(f.width, (tx + 1) * kGpuTile) - 0.5f) * f.pixel;
				const float cy0 = f.originY + (ty * kGpuTile + 0.5f) * f.pixel, cy1 = f.originY + ((std::min)(f.height, (ty + 1) * kGpuTile) - 0.5f) * f.pixel;
				const float nx = (std::min)(cx1, (std::max)(cx0, L.x)) - L.x, ny = (std::min)(cy1, (std::max)(cy0, L.y)) - L.y;
				if (std::sqrt(nx * nx + ny * ny) < L.radius + 0.01f) ++counts[(size_t)ty * t.tilesX + tx];
			}
	}
	t.ranges.assign(nt * 2, 0);
	std::uint32_t total = 0;
	for (size_t i = 0; i < nt; ++i) { t.ranges[i * 2] = total; total += counts[i]; }
	t.indices.assign(total, 0);
	std::fill(counts.begin(), counts.end(), 0);
	for (int k = 0; k < n; ++k) {
		const GpuLight& L = f.lights[k];
		const Span& sp = spans[(size_t)k];
		for (int ty = sp.ty0; ty <= sp.ty1; ++ty)
			for (int tx = sp.tx0; tx <= sp.tx1; ++tx) {
				const float cx0 = f.originX + (tx * kGpuTile + 0.5f) * f.pixel, cx1 = f.originX + ((std::min)(f.width, (tx + 1) * kGpuTile) - 0.5f) * f.pixel;
				const float cy0 = f.originY + (ty * kGpuTile + 0.5f) * f.pixel, cy1 = f.originY + ((std::min)(f.height, (ty + 1) * kGpuTile) - 0.5f) * f.pixel;
				const float nx = (std::min)(cx1, (std::max)(cx0, L.x)) - L.x, ny = (std::min)(cy1, (std::max)(cy0, L.y)) - L.y;
				if (!(std::sqrt(nx * nx + ny * ny) < L.radius + 0.01f)) continue;
				const size_t ti = (size_t)ty * t.tilesX + tx;
				t.indices[t.ranges[ti * 2] + counts[ti]++] = (std::uint32_t)k;
			}
	}
	for (size_t i = 0; i < nt; ++i) t.ranges[i * 2 + 1] = counts[i];
}

inline std::uint32_t gpuSolidBits(int layer, bool backdropsBlock) {
	return (1u << (std::min)(14, (std::max)(0, layer))) | (backdropsBlock ? 0x8000u : 0u);
}

// The ray pass, in C++ (shaders/lumen_gpu.hlsl RayPS mirrors it): distance from light L to the first blocking cell along
// ray k of L.rays, walking the mask cell by cell (Engine::castRay's algorithm). 1e30 = nothing within reach.
constexpr float kGpuNoHit = 1e30f;
inline float gpuReferenceRay(const GpuFrame& f, const GpuLight& L, int k) {
	const float kPi = 3.14159265358979f;
	const float C = f.cell;
	const float a = -kPi + (2 * kPi) * k / L.rays;
	const float dx = std::cos(a), dy = std::sin(a);
	const float maxDist = L.radius + C + L.edge;
	auto solidAt = [&](int x, int y) {
		const int mx = x - f.maskX, my = y - f.maskY;
		if (!f.mask || mx < 0 || my < 0 || mx >= f.maskW || my >= f.maskH) return false;
		return (f.mask[(size_t)my * f.maskW + mx] & L.solidMask) != 0;
	};
	int cx = (int)std::floor(L.x / C), cy = (int)std::floor(L.y / C);
	const int sx = dx > 0 ? 1 : -1, sy = dy > 0 ? 1 : -1;
	const float tdx = dx != 0 ? C / std::fabs(dx) : kGpuNoHit, tdy = dy != 0 ? C / std::fabs(dy) : kGpuNoHit;
	float tmx = dx > 0 ? ((cx + 1) * C - L.x) / dx : dx < 0 ? (cx * C - L.x) / dx : kGpuNoHit;
	float tmy = dy > 0 ? ((cy + 1) * C - L.y) / dy : dy < 0 ? (cy * C - L.y) / dy : kGpuNoHit;
	bool leaving = solidAt(cx, cy);
	const int maxSteps = (int)(2 * maxDist / C) + 4;
	for (int i = 0; i < maxSteps; ++i) {
		float t;
		if (tmx < tmy) { t = tmx; cx += sx; tmx += tdx; } else { t = tmy; cy += sy; tmy += tdy; }
		if (t > maxDist) return kGpuNoHit;
		const bool s = solidAt(cx, cy);
		if (leaving) { if (!s) leaving = false; }
		else if (s) return t;
	}
	return kGpuNoHit;
}

// The pixel shader, in C++: lightmap pixel (i, j) as ARGB (alpha = coverage). Mirrors Engine::computeLight and the colour
// composition in Engine::render, in floating point.
// With tiles (as the shader uses them) only the tile's lights are visited; without, every light.
inline std::uint32_t gpuReferencePixel(const GpuFrame& f, int i, int j, const GpuTiles* tiles = nullptr) {
	const float kPi = 3.14159265358979f;
	const float wx = f.originX + (i + 0.5f) * f.pixel, wy = f.originY + (j + 0.5f) * f.pixel;
	float lit = 0, tw = 0, tr = 0, tg = 0, tb = 0;
	std::uint32_t first = 0, count = (std::uint32_t)(std::min)((size_t)kGpuMaxLights, f.lights.size());
	if (tiles) { const size_t ti = (size_t)(j / kGpuTile) * tiles->tilesX + (i / kGpuTile); first = tiles->ranges[ti * 2]; count = tiles->ranges[ti * 2 + 1]; }
	for (std::uint32_t q = 0; q < count; ++q) {
		const GpuLight& L = f.lights[tiles ? tiles->indices[first + q] : q];
		const float dx = wx - L.x, dy = wy - L.y, dist = std::sqrt(dx * dx + dy * dy);
		if (dist >= L.radius) continue;
		float vis = 1;
		if (L.rays > 0) {
			const float fpos = (std::atan2(dy, dx) + kPi) * L.rays / (2 * kPi);
			int k0 = (int)fpos;
			const float fr = fpos - (float)k0;
			if (k0 >= L.rays) k0 -= L.rays; else if (k0 < 0) k0 += L.rays;
			const int k1 = k0 + 1 == L.rays ? 0 : k0 + 1;
			const float h0 = L.hits[k0], h1 = L.hits[k1];
			const float tolEmpty = f.soft, tolSolid = (std::max)(f.soft, L.edge);
			if (dist <= (std::min)(h0, h1) + tolEmpty - f.soft) vis = 1;
			else if (dist >= (std::max)(h0, h1) + tolSolid) vis = 0;
			else {
				bool solid = false;
				const int cx = (int)std::floor(wx / f.cell) - f.maskX, cy = (int)std::floor(wy / f.cell) - f.maskY;
				if (f.mask && cx >= 0 && cy >= 0 && cx < f.maskW && cy < f.maskH) solid = (f.mask[(size_t)cy * f.maskW + cx] & L.solidMask) != 0;
				const float tol = solid ? tolSolid : tolEmpty;
				const float v0 = (std::min)(1.0f, (std::max)(0.0f, (h0 + tol - dist) / f.soft));
				const float v1 = (std::min)(1.0f, (std::max)(0.0f, (h1 + tol - dist) / f.soft));
				vis = v0 + (v1 - v0) * fr;
			}
		}
		const float u = 1 - dist / L.radius;
		const float shape = L.falloff == 1 ? u : L.falloff == 2 ? u * u : std::pow(u, L.falloff);
		const float v = (std::min)(1.0f, (std::max)(0.0f, L.brightness * shape * vis));
		lit += v;
		if (f.tint && (L.color & 0xFFFFFF) != 0xFFFFFF) {
			const float r = ((L.color >> 16) & 0xFF) / 255.0f, g = ((L.color >> 8) & 0xFF) / 255.0f, b = (L.color & 0xFF) / 255.0f;
			const float w = 1 - (std::min)(r, (std::min)(g, b)), vw = v * w;
			tw += vw; tr += vw * r; tg += vw * g; tb += vw * b;
		}
	}
	const float a = 1 - (std::min)(1.0f, f.ambient + lit);
	float cr = ((f.ambientColor >> 16) & 0xFF) / 255.0f, cg = ((f.ambientColor >> 8) & 0xFF) / 255.0f, cb = (f.ambientColor & 0xFF) / 255.0f;
	float cov = a;
	if (tw > 0) {
		const float s = (std::min)(1 - a, tw * 0.5f);
		cov = a + s;
		if (cov > 0) { cr = (a * cr + s * tr / tw) / cov; cg = (a * cg + s * tg / tw) / cov; cb = (a * cb + s * tb / tw) / cov; }
	}
	if (f.premultiply) { cr *= cov; cg *= cov; cb *= cov; }
	auto q = [](float x) { return (std::uint32_t)(std::min)(255.0f, (std::max)(0.0f, x * 255.0f + 0.5f)); };
	return (q(cov) << 24) | (q(cr) << 16) | (q(cg) << 8) | q(cb);
}

} // namespace lumen

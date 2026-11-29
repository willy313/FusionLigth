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
constexpr int kGpuMaxRays = 1024;    // rays per light (row width of the hits texture)

struct GpuLight {
	int id = 0;
	float x = 0, y = 0, radius = 1, brightness = 1, falloff = 2, edge = 2;
	std::uint32_t color = 0xFFFFFF;      // 0xRRGGBB
	std::uint32_t solidMask = 1;         // bits of the obstacle mask that count as "inside something" for edge lighting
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
	// obstacle mask: one byte per grid cell, bit k = Lumen layer k (layers above 6 share bit 6), bit 7 = backdrops
	int maskX = 0, maskY = 0, maskW = 0, maskH = 0;   // in cells
	const std::uint8_t* mask = nullptr;
	std::uint64_t maskVersion = 0;
	std::vector<GpuLight> lights;
};

class GpuRenderer {
public:
	virtual ~GpuRenderer() = default;
	// Draws the frame into the render target currently bound on the device context (Fusion's BeginRendering).
	virtual bool render(const GpuFrame& f, std::string& error) = 0;
	virtual std::string describe() const = 0;
#ifdef _WIN32
	// device: ID3D11Device*, context: ID3D11DeviceContext* (from Fusion's GetDriverInfo). Null + error if it cannot start.
	static std::unique_ptr<GpuRenderer> createD3D11(void* device, void* context, std::string& error);
#endif
};

inline std::uint32_t gpuSolidBits(int layer, bool backdropsBlock) {
	return (1u << (std::min)(6, (std::max)(0, layer))) | (backdropsBlock ? 0x80u : 0u);
}

// The pixel shader, in C++: lightmap pixel (i, j) as ARGB (alpha = coverage). Mirrors Engine::computeLight and the colour
// composition in Engine::render, in floating point.
inline std::uint32_t gpuReferencePixel(const GpuFrame& f, int i, int j) {
	const float kPi = 3.14159265358979f;
	const float wx = f.originX + (i + 0.5f) * f.pixel, wy = f.originY + (j + 0.5f) * f.pixel;
	float lit = 0, tw = 0, tr = 0, tg = 0, tb = 0;
	for (const GpuLight& L : f.lights) {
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

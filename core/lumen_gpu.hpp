// Lumen: GPU drawing (Direct3D 11). The CPU still casts the shadow rays (cheap, and the tested code); the GPU shades every
// lightmap pixel from them: distance, fade, shadow, edge lighting, colour tint and ambient. This header holds what the CPU
// hands over (GpuFrame), the renderer interface, and gpuReferencePixel: the shader's maths in C++, line for line, so the
// data and the formulas are tested on Linux against the CPU result (shaders/lumen_gpu.hlsl must stay in step with it).
// No Fusion or Direct3D types here.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace lumen {

constexpr int kGpuMaxLights = 1024;  // lights per frame the shader takes (constant buffer: 64 bytes each, 64 KB at most)

// Light shapes. The shape is the area the light covers; shadows are always cast from the light's centre.
// SHAPE_EMISSIVE: the light comes from an object's whole shape (emissiveFactor; Direct3D 11 graphics card shading only,
// elsewhere a circle round its center); p0, p1 = half the object's width and height.
enum LightShape { SHAPE_CIRCLE = 0, SHAPE_ELLIPSE = 1, SHAPE_RECTANGLE = 2, SHAPE_CONE = 3, SHAPE_EMISSIVE = 4 };
struct ShapeParams {
	int shape = SHAPE_CIRCLE;
	float radius = 1;           // reach: circle radius, cone length, the farthest point of an ellipse or rectangle
	float p0 = 0, p1 = 0;       // ellipse / rectangle: X and Y radius; cone: sin and cos of half its width
	float cosR = 1, sinR = 0;   // rotation (Fusion: degrees counter-clockwise from the right, screen y down)
	float softness = 0;         // pixels over which the light fades out at its outline (0 = a hard outline)
	float falloff = 2;          // fade from the centre: exponent of (1 - t)
};
inline ShapeParams makeShapeParams(int shape, float radius, float sx, float sy, float rotationDeg, float softness, float falloff) {
	const float kPi = 3.14159265358979f;
	ShapeParams p; p.shape = shape; p.radius = radius; p.softness = softness; p.falloff = falloff;
	const float a = rotationDeg * kPi / 180.0f;
	p.cosR = std::cos(a); p.sinR = std::sin(a);
	if (shape == SHAPE_CONE) { const float half = (std::min)(180.0f, (std::max)(0.5f, sx * 0.5f)) * kPi / 180.0f; p.p0 = std::sin(half); p.p1 = std::cos(half); }
	else { p.p0 = (std::max)(1.0f, sx); p.p1 = (std::max)(1.0f, sy); }
	return p;
}
// How much of the light reaches offset (dx, dy) from its centre (dist = its length), before brightness and shadows:
// the fade from the centre, times the fade at the outline. 0 outside the shape. The shader (LightShape in
// shaders/lumen_gpu.hlsl) is this function line for line.
inline float lightShapeFactor(const ShapeParams& p, float dx, float dy, float dist) {
	const float lx = dx * p.cosR - dy * p.sinR, ly = dx * p.sinR + dy * p.cosR;   // along / across the light's direction
	float t, edge;
	if (p.shape == SHAPE_ELLIPSE) {
		const float ex = lx / p.p0, ey = ly / p.p1;
		t = std::sqrt(ex * ex + ey * ey); edge = (1 - t) * (std::min)(p.p0, p.p1);
	} else if (p.shape == SHAPE_RECTANGLE) {
		t = (std::max)(std::fabs(lx) / p.p0, std::fabs(ly) / p.p1); edge = (std::min)(p.p0 - std::fabs(lx), p.p1 - std::fabs(ly));
	} else {
		t = dist / p.radius; edge = p.radius - dist;
		if (p.shape == SHAPE_CONE && p.p1 > -0.9999f) {   // a cone of less than 360 degrees
			const float side = p.p0 * lx - p.p1 * std::fabs(ly);   // distance to the nearer side (negative = outside)
			if (side < 0 && dist > 0.001f) return 0;
			edge = (std::min)(edge, side);
		}
	}
	if (t >= 1) return 0;
	const float u = 1 - t;
	const float fade = p.falloff == 1 ? u : p.falloff == 2 ? u * u : std::pow(u, p.falloff);
	const float soft = p.softness > 0 ? (std::min)(1.0f, (std::max)(0.0f, edge / p.softness)) : 1.0f;
	return fade * soft;
}
// Light images: masks (block or dim light) and projections (tint it), laid over the light's shape box and turning with
// it. Square, kLightImageSizes[quality] pixels, ARGB (0xAARRGGBB), with smaller copies down to 1 x 1 (mipmaps: a big
// image on a small light is sampled from the copy that fits, so it does not shimmer). The image's right side points along
// the light's direction (rotation 0 = as drawn).
constexpr int kLightImageQualities = 5;
constexpr int kLightImageSizes[kLightImageQualities] = { 32, 64, 128, 256, 512 };
constexpr int kLightImageSize = 128;                 // the size before qualities existed (quality 2)
constexpr int kLightImageLayers = 2;                 // masks per light, and projections per light
inline int lightImageQuality(int size) { for (int q = 0; q < kLightImageQualities; ++q) if (kLightImageSizes[q] == size) return q; return -1; }
struct LightImage {
	int size = kLightImageSize;
	std::vector<std::vector<std::uint32_t>> mips;    // level 0: size x size, then each level half the last, down to 1 x 1
	std::uint64_t uid = 0;                           // unique per image (the graphics card caches by it)
	// the image's hot spot (as set in Fusion's image editor), in image widths from its top-left corner: it sits on the
	// light's center, and the image turns around it
	float hotX = 0.5f, hotY = 0.5f;
	// emissive shape images (makeEmissiveImage): alpha = 1 - distance to the shape / distRange (in pixels of the source
	// image, srcW x srcH), rgb = the colour of the shape's nearest pixel; average = its colour at full strength, 0xRRGGBB
	float distRange = 0;
	int srcW = 0, srcH = 0;
	std::uint32_t average = 0xFFFFFF;
	const std::vector<std::uint32_t>& px() const { return mips[0]; }
	std::size_t bytes() const { std::size_t n = 0; for (const auto& m : mips) n += m.size() * 4; return n; }
	// Makes the smaller copies from level 0 (each pixel the average of the 2 x 2 under it, colour weighted by alpha).
	void buildMips() {
		mips.resize(1);
		for (int s = size; s > 1; s /= 2) {
			const std::vector<std::uint32_t>& a = mips.back();
			const int h = s / 2;
			std::vector<std::uint32_t> b((size_t)h * h);
			for (int y = 0; y < h; ++y)
				for (int x = 0; x < h; ++x) {
					double sa = 0, sr = 0, sg = 0, sb = 0;
					for (int k = 0; k < 4; ++k) {
						const std::uint32_t v = a[(size_t)(2 * y + k / 2) * s + 2 * x + k % 2];
						const double al = (v >> 24) / 255.0;
						sa += al; sr += al * ((v >> 16) & 0xFF); sg += al * ((v >> 8) & 0xFF); sb += al * (v & 0xFF);
					}
					const std::uint32_t A = (std::uint32_t)(sa / 4 * 255 + 0.5);
					const std::uint32_t R = sa > 0 ? (std::uint32_t)(sr / sa + 0.5) : 0, G = sa > 0 ? (std::uint32_t)(sg / sa + 0.5) : 0, B = sa > 0 ? (std::uint32_t)(sb / sa + 0.5) : 0;
					b[(size_t)y * h + x] = (A << 24) | (R << 16) | (G << 8) | B;
				}
			mips.push_back(std::move(b));
		}
	}
};
// One level, bilinear at (u, v), channels 0..1: r, g, b, a. wrap: the image repeats (tiled), else its edge pixels carry on
// (sampleLightImage makes the outside transparent). The graphics card's samplers do the same (linear; wrap, or clamp).
inline void sampleLightImageLevel(const LightImage& im, int level, float u, float v, bool wrap, float out[4]) {
	const int S = (std::max)(1, im.size >> level);
	const std::vector<std::uint32_t>& P = im.mips[(size_t)level];
	const float fx = u * S - 0.5f, fy = v * S - 0.5f;
	const int ix = (int)std::floor(fx), iy = (int)std::floor(fy);
	const float ax = fx - ix, ay = fy - iy;
	auto at = [&](int x, int y) {
		if (wrap) { x %= S; if (x < 0) x += S; y %= S; if (y < 0) y += S; }
		else { x = (std::min)(S - 1, (std::max)(0, x)); y = (std::min)(S - 1, (std::max)(0, y)); }
		return P[(size_t)y * S + x];
	};
	const std::uint32_t p00 = at(ix, iy), p10 = at(ix + 1, iy), p01 = at(ix, iy + 1), p11 = at(ix + 1, iy + 1);
	const int shifts[4] = { 16, 8, 0, 24 };
	for (int c = 0; c < 4; ++c) {
		const int sh = shifts[c];
		const float a = ((p00 >> sh) & 0xFF) / 255.0f, b = ((p10 >> sh) & 0xFF) / 255.0f, cc = ((p01 >> sh) & 0xFF) / 255.0f, d = ((p11 >> sh) & 0xFF) / 255.0f;
		const float top = a + (b - a) * ax, bot = cc + (d - cc) * ax;
		out[c] = top + (bot - top) * ay;
	}
}
// Trilinear: between the two levels around lod (0 = full size), as the graphics card's SampleLevel. An untiled image is
// transparent outside itself (r, g, b, a 0: no mask, no tint), with a sharp edge: blending its edge pixels with the
// transparent outside would let a line of light through a mask that covers the whole light.
inline void sampleLightImage(const LightImage& im, float u, float v, float lod, bool wrap, float out[4]) {
	if (!wrap && (u < 0 || v < 0 || u > 1 || v > 1)) { out[0] = out[1] = out[2] = out[3] = 0; return; }
	const int last = (int)im.mips.size() - 1;
	lod = (std::min)((float)last, (std::max)(0.0f, lod));
	const int l0 = (int)std::floor(lod), l1 = (std::min)(last, l0 + 1);
	const float t = lod - l0;
	sampleLightImageLevel(im, l0, u, v, wrap, out);
	if (t > 0 && l1 != l0) {
		float o2[4]; sampleLightImageLevel(im, l1, u, v, wrap, o2);
		for (int c = 0; c < 4; ++c) out[c] += (o2[c] - out[c]) * t;
	}
}
// One image layer of a light as drawn now: the image, its position (u0, v0: its middle's offset from the light's center,
// in the light's widths), scale (1 = it fills the light), turn (cosA, sinA) about its hot spot (hotX, hotY, in image
// widths), the level to sample (lod) and whether it repeats (tiled). Layers 0 and 1 are the masks, 2 and 3 projections.
struct ImageLayerState {
	const LightImage* img = nullptr;
	float u0 = 0, v0 = 0, cosA = 1, sinA = 0, lod = 0, hotX = 0.5f, hotY = 0.5f, scaleX = 1, scaleY = 1;
	bool wrap = false;
	// an emissive light's shape image (layer 0 of a SHAPE_EMISSIVE light, in place of its first mask; emissiveFactor):
	// its radius (from the shape's edge), frame pixels per unit of distance in the image, glow (0..1: the object itself)
	// and whether each part lights in its own colour
	bool emissive = false, emitPixel = false;
	float emitRadius = 0, emitScale = 0, glow = 0;
};
// Where in a layer's image (u, v, in image widths) a point of the light lands (cu, cv: from the light's center, in the
// light's widths): moved by the position, shrunk by the scale, then turned about the hot spot. (The shader does the same.)
inline void lightImageUV(const ImageLayerState& L, float cu, float cv, float& u, float& v) {
	const float dx = (cu - L.u0) / L.scaleX + 0.5f - L.hotX, dy = (cv - L.v0) / L.scaleY + 0.5f - L.hotY;
	u = L.hotX + dx * L.cosA - dy * L.sinA; v = L.hotY + dx * L.sinA + dy * L.cosA;
}
constexpr int kLightImageSlots = 2 * kLightImageLayers;
// The level that fits: image pixels per output pixel (pixel = frame pixels per lightmap pixel) over the light's box.
inline float lightImageLod(int size, float extentX, float extentY, float pixel) {
	const float e = (std::max)(1.0f, (std::min)(extentX, extentY));
	const float k = size * pixel / (2 * e);
	return k > 1 ? std::log2(k) : 0.0f;
}
// The images' effect at offset (dx, dy): returns the brightness factor (masks, and the projections' brightness) and writes
// the projections' colour (normalised: its brightest channel 1) to rgb. No images: 1 and white. Two layers of a kind
// multiply (two masks both block; two projections are two coloured filters).
inline float lightImageFactor(const ShapeParams& p, const ImageLayerState* layers, float dx, float dy, float rgb[3]) {
	rgb[0] = rgb[1] = rgb[2] = 1;
	bool any = false;
	for (int k = 0; k < kLightImageSlots; ++k) if (layers[k].img && !layers[k].emissive) any = true;
	if (!any) return 1;
	const float lx = dx * p.cosR - dy * p.sinR, ly = dx * p.sinR + dy * p.cosR;
	const bool box = p.shape == SHAPE_ELLIPSE || p.shape == SHAPE_RECTANGLE;
	const float ex = box ? p.p0 : p.radius, ey = box ? p.p1 : p.radius;
	const float cu = lx / (2 * ex), cv = ly / (2 * ey);   // from the light's center, in image widths
	float k = 1, s[4], pr = 1, pg = 1, pb = 1;
	bool proj = false;
	for (int n = 0; n < kLightImageSlots; ++n) {
		const ImageLayerState& L = layers[n];
		if (!L.img || L.emissive) continue;
		float u, v; lightImageUV(L, cu, cv, u, v);
		sampleLightImage(*L.img, u, v, L.lod, L.wrap, s);
		if (n < kLightImageLayers) {     // a mask: transparent and white let light through, black blocks it, grey dims it
			const float lum = (s[0] + s[1] + s[2]) / 3;
			k *= 1 - s[3] * (1 - lum);
		} else {                         // a projection: the colour tints the light; transparent keeps the light's own colour
			pr *= 1 + (s[0] - 1) * s[3]; pg *= 1 + (s[1] - 1) * s[3]; pb *= 1 + (s[2] - 1) * s[3];
			proj = true;
		}
	}
	if (proj) {
		const float m = (std::max)(pr, (std::max)(pg, pb));
		k *= m;
		if (m > 0) { rgb[0] = pr / m; rgb[1] = pg / m; rgb[2] = pb / m; }
	}
	return k;
}
// Emissive light (SHAPE_EMISSIVE): how much of it reaches offset (dx, dy) from its hot spot, before brightness and
// shadows. The distance d to the object's shape (its image laid over it, turning with the light; outside the image the
// distance to it plus the distance at its nearest point) fades as a light's distance to its center does, over
// emitRadius; on the object itself (within a pixel of its edge, `on`) it is the glow. rgb: the colour of the shape's
// nearest part (brightest channel 1) when each part lights in its own colour, else white. No image: no light.
inline float emissiveFactor(const ShapeParams& p, const ImageLayerState& e, float dx, float dy, float rgb[3], float& on) {
	rgb[0] = rgb[1] = rgb[2] = 1; on = 0;
	if (!e.img || !(e.emitRadius > 0)) return 0;
	const float lx = dx * p.cosR - dy * p.sinR, ly = dx * p.sinR + dy * p.cosR;
	const float u = e.hotX + lx / (2 * p.p0), v = e.hotY + ly / (2 * p.p1);
	const float cu = (std::min)(1.0f, (std::max)(0.0f, u)), cv = (std::min)(1.0f, (std::max)(0.0f, v));
	const float ox = (u - cu) * 2 * p.p0, oy = (v - cv) * 2 * p.p1;
	float s[4]; sampleLightImage(*e.img, cu, cv, e.lod, false, s);
	const float d = std::sqrt(ox * ox + oy * oy) + (1 - s[3]) * e.emitScale;
	const float t = d / e.emitRadius;
	const float fade = t >= 1 ? 0.0f : p.falloff == 1 ? 1 - t : p.falloff == 2 ? (1 - t) * (1 - t) : std::pow(1 - t, p.falloff);
	on = (std::min)(1.0f, (std::max)(0.0f, 1 - d));
	if (e.emitPixel) {
		const float m = (std::max)(s[0], (std::max)(s[1], s[2]));
		if (m > 0) { rgb[0] = s[0] / m; rgb[1] = s[1] / m; rgb[2] = s[2] / m; }
	}
	return fade + (e.glow - fade) * on;
}
// An emissive light's shape image from an object's image (argb, 0xAARRGGBB, w x h pixels; hot spot in image widths):
// shrunk to the smallest light image size that holds it (at most maxSize), then for each of its pixels the nearest pixel
// of the shape (alpha at least half), by its distance in source pixels (two sweeps each way that pass the nearest shape
// pixel on: within a pixel or so of exact). Null when nothing of the image is solid.
inline std::shared_ptr<LightImage> makeEmissiveImage(const std::uint32_t* argb, int w, int h, float hotX, float hotY, int maxSize = 256) {
	if (!argb || w <= 0 || h <= 0) return nullptr;
	int T = kLightImageSizes[0];
	while (T < (std::max)(w, h) && T < maxSize && T < kLightImageSizes[kLightImageQualities - 1]) T *= 2;
	std::vector<std::uint32_t> px((size_t)T * T);
	std::vector<int> nearest((size_t)T * T, -1);
	double ar = 0, ag = 0, ab = 0, an = 0;
	for (int ty = 0; ty < T; ++ty) {   // each pixel: the average of the source pixels under it, colour weighted by alpha
		const int y0 = ty * h / T, y1 = (std::max)(y0 + 1, (ty + 1) * h / T);
		for (int tx = 0; tx < T; ++tx) {
			const int x0 = tx * w / T, x1 = (std::max)(x0 + 1, (tx + 1) * w / T);
			double sa = 0, sr = 0, sg = 0, sb = 0; int n = 0;
			for (int y = y0; y < y1 && y < h; ++y)
				for (int x = x0; x < x1 && x < w; ++x) {
					const std::uint32_t c = argb[(size_t)y * w + x];
					const double al = (c >> 24) / 255.0;
					sa += al; sr += al * ((c >> 16) & 0xFF); sg += al * ((c >> 8) & 0xFF); sb += al * (c & 0xFF); ++n;
				}
			const size_t i = (size_t)ty * T + tx;
			if (n && sa / n >= 0.5) {
				const std::uint32_t R = (std::uint32_t)(sr / sa + 0.5), G = (std::uint32_t)(sg / sa + 0.5), B = (std::uint32_t)(sb / sa + 0.5);
				px[i] = (R << 16) | (G << 8) | B; nearest[i] = (int)i;
				ar += sr; ag += sg; ab += sb; an += sa;
			}
		}
	}
	if (an <= 0) return nullptr;
	const float sx = (float)w / T, sy = (float)h / T;   // source pixels per pixel
	auto dist2 = [&](int x, int y, int k) { const float ddx = (x - k % T) * sx, ddy = (y - k / T) * sy; return ddx * ddx + ddy * ddy; };
	auto pass = [&](int x, int y, int nx, int ny, float& best, int& bk) {
		if (nx < 0 || ny < 0 || nx >= T || ny >= T) return;
		const int k = nearest[(size_t)ny * T + nx];
		if (k < 0) return;
		const float d = dist2(x, y, k);
		if (bk < 0 || d < best) { best = d; bk = k; }
	};
	for (int round = 0; round < 2; ++round) {
		for (int y = 0; y < T; ++y)
			for (int x = 0; x < T; ++x) {
				int& k = nearest[(size_t)y * T + x]; float best = k >= 0 ? dist2(x, y, k) : 0;
				pass(x, y, x - 1, y, best, k); pass(x, y, x - 1, y - 1, best, k); pass(x, y, x, y - 1, best, k); pass(x, y, x + 1, y - 1, best, k);
			}
		for (int y = T - 1; y >= 0; --y)
			for (int x = T - 1; x >= 0; --x) {
				int& k = nearest[(size_t)y * T + x]; float best = k >= 0 ? dist2(x, y, k) : 0;
				pass(x, y, x + 1, y, best, k); pass(x, y, x + 1, y + 1, best, k); pass(x, y, x, y + 1, best, k); pass(x, y, x - 1, y + 1, best, k);
			}
	}
	auto out = std::make_shared<LightImage>();
	out->size = T; out->hotX = hotX; out->hotY = hotY; out->srcW = w; out->srcH = h;
	out->distRange = (std::max)(1.0f, std::sqrt((float)w * w + (float)h * h));
	out->mips.assign(1, std::vector<std::uint32_t>((size_t)T * T));
	for (int y = 0; y < T; ++y)
		for (int x = 0; x < T; ++x) {
			const size_t i = (size_t)y * T + x;
			const int k = nearest[i];
			const float d = std::sqrt(dist2(x, y, k));
			const std::uint32_t A = (std::uint32_t)(std::min)(255.0f, (std::max)(0.0f, (1 - d / out->distRange) * 255 + 0.5f));
			out->mips[0][i] = (A << 24) | px[(size_t)k];
		}
	out->buildMips();
	const double m = (std::max)(ar, (std::max)(ag, ab));
	if (m > 0) out->average = ((std::uint32_t)(ar / m * 255 + 0.5) << 16) | ((std::uint32_t)(ag / m * 255 + 0.5) << 8) | (std::uint32_t)(ab / m * 255 + 0.5);
	return out;
}
// Rays that can matter for a cone: within its width plus a margin of a few rays (the rest are not cast).
inline bool rayInShape(const ShapeParams& p, float rdx, float rdy, int rays) {
	if (p.shape != SHAPE_CONE || p.p1 <= -0.9999f) return true;
	const float lx = rdx * p.cosR - rdy * p.sinR, ly = rdx * p.sinR + rdy * p.cosR;
	const float margin = std::sin((std::min)(1.5f, 4 * 6.2831853f / (float)(std::max)(1, rays)));
	return p.p0 * lx - p.p1 * std::fabs(ly) >= -margin;
}
constexpr int kGpuMaxRays = 4095;    // rays per light at most: the shader gets the count in 12 bits (LightRays)
constexpr int kGpuRayRow = 4096;     // row width of the ray textures

// The cells of a light's own object (Engine::ownObjectCells): a rectangle, x0..x1 and y0..y1 exclusive, in grid cells,
// within 127 cells of the light's own cell (the graphics card gets it as four bytes; see LightData.b.w). Empty: none.
// The cells where something can block a ray (x1, y1 exclusive): a ray outside them, heading further away, meets nothing
// more (walkRay stops there instead of stepping on to its reach).
struct CellBox { int x0 = 0, y0 = 0, x1 = 0, y1 = 0; };
struct OwnCells {
	int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
	bool any() const { return x1 > x0 && y1 > y0; }
	bool in(int x, int y) const { return x >= x0 && x < x1 && y >= y0 && y < y1; }
	bool operator==(const OwnCells& o) const { return x0 == o.x0 && y0 == o.y0 && x1 == o.x1 && y1 == o.y1; }
	// packed for the graphics card, relative to cell (lx, ly): (x0, y0, x1, y1) - (lx, ly) + 128, a byte each; 0 = none
	std::uint32_t pack(int lx, int ly) const {
		if (!any()) return 0;
		return (std::uint32_t)(x0 - lx + 128) | (std::uint32_t)(y0 - ly + 128) << 8 | (std::uint32_t)(x1 - lx + 128) << 16 | (std::uint32_t)(y1 - ly + 128) << 24;
	}
};

struct GpuLight {
	int id = 0;
	float x = 0, y = 0, radius = 1, brightness = 1, falloff = 2, edge = 2;
	std::uint32_t color = 0xFFFFFF;      // 0xRRGGBB
	float edgeFade = 0;                  // ... and over its last edgeFade pixels (whole, at most edge) it fades out (0 = a sharp end)
	std::uint32_t solidMask = 1;         // bits of the obstacle mask that block this light (rays, and edge lighting inside them)
	int rays = 0;                        // 0 = nothing can block this light
	bool wallsOnly = false;              // no rays, but walls stay dark but for their edges facing it (gpuWallFacing)
	const float* hits = nullptr;         // distance to the first blocking cell for each ray (rays values)
	std::uint64_t hitsVersion = 0;       // changes whenever hits change, so the renderer uploads only changed rows
	ShapeParams sp;                      // shape, rotation, outline softness (radius and falloff duplicate the fields above)
	// light images as drawn this frame (images owned by the engine's lights; valid for the frame): 0, 1 masks; 2, 3 projections
	ImageLayerState layers[kLightImageSlots];
	float shadowSoft = 0;                // soft shadow: light size in whole pixels, 0..255 (0 = hard)
	float haze = 0;                      // haze veil, 0..1 in steps of 1/255
	float area = 0;                      // area light (the whole enclosed space, filled on the processor), 0..1 in steps of 1/255
	bool areaHide = false;               // area light: all light outside its fill is hidden
	float inFill = 1;                    // with such an area light: how far this light is inside the fill, 0..1 in steps of 1/31
	float spill = 0;                     // light spill (within the radius, by walking), 0..1 in steps of 1/255
	// haze streaks and dust (lightFx in lumen.cpp, notes above fxHash): 16 values, all 0 when the light has neither (the card then skips them)
	float fx[16] = {};
	OwnCells own;                        // rays pass object cells here: the light's own object (Engine::ownObjectCells)
	float height = 0;                    // how high above the floor the light hangs, pixels (0 = no height; see walkRay)
	const float* shortHits = nullptr;    // with heights: per ray its short shadows (kShortFloats: start, end, start, end), else null
};

// A grid read back from the graphics card (Engine::lightLevel): rgba floats per cell, rows of w; x, y = its first cell in
// `cell` pixels; strength and depth: of the bounced light as rendered; fade: the light spill's fade length.
// A 16-bit float (the grids' texture format) as a float.
inline float gpuHalfToFloat(std::uint16_t h) {
	const std::uint32_t s = (h >> 15) & 1, e = (h >> 10) & 0x1F, m = h & 0x3FF;
	float v;
	if (e == 0) v = m * (1.0f / 16777216.0f);                         // subnormal: m x 2^-24
	else if (e == 31) v = m ? 0.0f : 65504.0f;                         // (infinity / not a number: not expected here)
	else v = std::ldexp((float)(m | 0x400), (int)e - 25);
	return s ? -v : v;
}
struct GpuGridCopy { std::vector<float> data; int x = 0, y = 0, w = 0, h = 0; float cell = 8, strength = 0, depth = 0, fade = 32, depthFade = 0; };

// A lens flare as the graphics card draws it this frame (Engine::gpuFrame; gpuFlare draws it).
constexpr int kGpuMaxFlares = 16;     // flares per frame (every pixel looks at each: their ghosts reach across the view)
struct GpuFlare {
	float x = 0, y = 0;                  // the light's middle, frame pixels
	float size = 64;                     // the glare's size in pixels
	float strength = 0;                  // 0..1: the light's setting x how much of it shows x its brightness
	std::uint32_t color = 0xFFFFFF;
	int points = 6;                      // the star's points (0 = none)
	float rotation = 0;                  // radians, counter-clockwise (the light's rotation)
};

// The walls' depth map as the card makes it (tests; gpuReferenceDepth): per cell four packed offsets, and the smoothing.
struct GpuDepthMap { std::vector<std::uint16_t> open, smooth; };

struct GpuFrame {
	int width = 0, height = 0;           // output size in lightmap pixels
	float originX = 0, originY = 0;      // frame pixel at the output's top-left corner
	float pixel = 2;                     // frame pixels per lightmap pixel (the divisor)
	float cell = 2, soft = 1;            // obstacle grid cell size; the shadow edge's fade length (cell / 2)
	float ambient = 0;                   // 0..1
	std::uint32_t ambientColor = 0xFFFFFF;   // 0xRRGGBB: ambient x its colour is the light everywhere, as with any light
	bool tint = true;                    // false: every light, its haze and its flares are white
	// Global illumination: light that hits walls lights the open space around them, up to giReach pixels, never through a
	// wall. Worked out on a coarse grid of giCell pixels over the output plus a margin of giReach (see gpuReferenceGi).
	float giStrength = 0;                // 0 = off, 1 = bounced light as bright as the light hitting the wall
	float giReach = 0, giCell = 8;       // pixels
	int giX = 0, giY = 0, giW = 0, giH = 0;   // the grid: first cell (in giCell units from the frame's corner) and size
	int giSteps = 0;                     // spreading steps, one cell each
	float frameW = 0, frameH = 0;        // Fusion's frame in pixels: light that spreads does not leave it (0 = no such limit)
	float giDecay = 1;                   // brightness kept per step (diagonal steps: giDecay ^ sqrt 2)
	// Area lights: the open space each reaches within its radius by walking (round corners, through openings, never
	// through walls), on a grid like global illumination's over the output plus the largest area light radius.
	int arX = 0, arY = 0, arW = 0, arH = 0;   // the grid: first cell, size (0 = no area lights)
	float arCell = 8;                    // pixels per cell
	int arSteps = 0;                     // spreading steps
	float arFade = 32;                   // the fill fades out over its last arFade pixels of walking distance
	bool arOutside = false;              // light spill may walk outside the frame (a light with spill is there)
	float arDepth = 0;                   // how deep the fill reaches into walls (the area lights' largest depth into walls)
	float arDepthFade = 0;               // over the last arDepthFade pixels of that depth it fades out (0 = a sharp end)
	// Area lights: per grid cell rgb = the fill (colour x strength, faded), a = 0 a wall (left out when sampling), else
	// 1 + 254 x how much of the cell is inside a fill that hides the light outside it. Null when no light uses it;
	// arRegionVersion changes whenever it changes (kept by the engine, shared, never copied).
	std::shared_ptr<const std::vector<float>> arRegion;
	std::uint64_t arRegionVersion = 0;
	// the cells that changed since the previous version (arRegionVersion - 1); arBoxW < 0 = all of it
	int arBoxX = 0, arBoxY = 0, arBoxW = -1, arBoxH = 0;
	bool arHide = false;                 // some area light hides the light outside its fill (gpuRegionCover)
	// fades, per cell (same grid as arRegion, sent with it): arRegionFrom = what the cell fades from (rgba as arRegion),
	// arRegionTime = 2 floats per cell (start seconds, 1 / fade seconds; 0 = not fading); arNow = the clock (only it
	// changes while cells fade); arFading = some cell is still fading
	std::shared_ptr<const std::vector<float>> arRegionFrom, arRegionTime;
	float arNow = 0;
	bool arFading = false;
	float giDepth = 0;                   // how deep bounced light reaches into walls: the lights' depth into walls (the largest)
	int ditherSteps = 0;                 // dithering: brightness steps between dark and fully lit (0 = off); one dot per output pixel
	float giDepthFade = 0;               // over the last giDepthFade pixels of that depth it fades out
	// The walls' depth map (gpuReferenceDepth), worked out by the card for each picture: cells of depthScale x depthScale
	// obstacle grid cells, first cell and size; depthSteps = how many cells deep it looks (0 = no light that fills open
	// space reaches into walls: not made); depthSmooth = the largest radius its distances are averaged over, pixels.
	int depthX = 0, depthY = 0, depthW = 0, depthH = 0, depthSteps = 0, depthScale = 1;
	float depthSmooth = 0;
	mutable std::shared_ptr<const GpuDepthMap> depthRef;   // (gpuReferencePixel's own copy, made when first needed)
	// obstacle mask: 16 bits per grid cell, bit k = Lumen layer k (layers above 14 share bit 14), bit 15 = backdrops
	int maskX = 0, maskY = 0, maskW = 0, maskH = 0;   // in cells
	// Fills w x h cells from (x, y), relative to maskX / maskY, into out (row-major, w per row). Set by the engine, valid
	// for this frame; the mask is not kept as a copy (on a large frame it would be as big as the wall grids).
	std::function<void(int x, int y, int w, int h, std::uint16_t* out)> fillMask;
	std::uint16_t maskAt(int x, int y) const {
		if (!fillMask || x < 0 || y < 0 || x >= maskW || y >= maskH) return 0;
		std::uint16_t v = 0; fillMask(x, y, 1, 1, &v); return v;
	}
	// Rays cast on the graphics card (GpuLight::hits is then null): the renderer recasts the rows of lights whose
	// hitsVersion changed, walking the obstacle mask, which then covers the whole frame.
	bool raysOnGpu = false;
	std::uint64_t maskVersion = 0;
	// What changed since the previous version (maskVersion - 1): either everything (maskFull) or these boxes, in cells
	// relative to the mask's top-left. A renderer that missed a version uploads everything.
	struct Box { int x, y, w, h; };
	bool maskFull = true;
	std::vector<Box> maskUpdates;
	// Heights (see walkRay): the short objects' map, 32 bits per cell over the same cells and boxes as the mask: bit k =
	// a short object on Lumen layer k, the high 16 bits = the tallest short object's height in pixels. heights = some
	// light has a height and something is short (else the map is not used, nor made).
	bool heights = false;
	float backdropHeight = 0;            // backdrop walls' height in pixels (0 = full height)
	float shortMax = 0;                  // the tallest short caster or short backdrop (shortTopVis)
	std::vector<GpuFlare> flares;        // lens flares (at most kGpuMaxFlares; none: the card skips them)
	float viewCX = 0, viewCY = 0;        // the middle of the view, frame pixels (the flares' ghosts line up through it)
	std::function<void(int x, int y, int w, int h, std::uint32_t* out)> fillShort;
	std::uint32_t shortAt(int x, int y) const {
		if (!heights || !fillShort || x < 0 || y < 0 || x >= maskW || y >= maskH) return 0;
		std::uint32_t v = 0; fillShort(x, y, 1, 1, &v); return v;
	}
	std::vector<GpuLight> lights;
};

// Bloom (GpuRenderer::bloom): the bright parts of the finished picture glow.
struct GpuBloom {
	float strength = 0;                 // 0 = off, 1 = as bright as what glows
	float from = 0.7f;                  // the brightness from which the picture glows, 0..1
	float size = 64;                    // how far the glow reaches, window pixels
	float camX = 0, camY = 0, winW = 1, winH = 1;   // the window: frame pixel of its corner, its size
	int ditherSteps = 0, pattern = 1;   // dithering in use: the glow gets it too (GpuFrame::ditherSteps, window pixels per dot)
};
constexpr int kGpuBloomLevels = 6;      // half the picture's size, a quarter, ... 1/64
// How much of each level a glow of `size` pixels takes (the wide ones more, else a small lamp's glow ends far inside its
// size; together kBloomGain, which makes strength 1 a plain but not strong glow); how many it needs.
constexpr float kBloomGain = 1.5f;
inline int gpuBloomWeights(float size, float w[kGpuBloomLevels]) {
	const float n = (std::min)((float)kGpuBloomLevels, (std::max)(1.0f, std::log2((std::max)(1.0f, size) / 4)));
	float sum = 0; int used = 0;
	for (int k = 0; k < kGpuBloomLevels; ++k) { w[k] = (std::min)(1.0f, (std::max)(0.0f, n - k)) * std::pow(1.7f, (float)k); sum += w[k]; if (w[k] > 0) used = k + 1; }
	for (int k = 0; k < kGpuBloomLevels; ++k) w[k] *= kBloomGain / sum;
	return used;
}
// How much of a pixel whose brightest channel is m glows.
inline float gpuBloomKeep(float m, float from) { return (std::min)(1.0f, (std::max)(0.0f, (m - from) / (std::max)(1 - from, 0.01f))); }

// Where the lightmap lies on the frame (GpuRenderer::showLight), in window pixels.
struct GpuPlace {
	float x = 0, y = 0, w = 0, h = 0;   // the lightmap: its top-left corner and size
	float frameW = 1, frameH = 1;       // the size of Fusion's frame in the same pixels
	bool dots = false;                  // every lightmap pixel a sharp square (dithering), else smoothed
};

class GpuRenderer {
public:
	virtual ~GpuRenderer() = default;
	// Works out the lightmap and keeps it (GpuShade per pixel).
	virtual bool render(const GpuFrame& f, std::string& error) = 0;
	virtual std::string describe() const = 0;
	// Drawing on Fusion's frame. noteFrame() remembers the render target bound now and its viewport (false: there is none);
	// showLight() and bloom() draw on it, whatever is bound since, once everything meant for it has been sent to the card
	// (see showLightmap); doneWithFrame() lets it go. showLight: the last lightmap, the picture multiplied by its light.
	// bloom: strength 0 draws nothing and frees what bloom held.
	virtual bool noteFrame() { return false; }
	virtual void doneWithFrame() {}
	virtual bool showLight(const GpuPlace&, std::string& error) { error = "not available"; return false; }
	virtual bool bloom(const GpuBloom&, std::string& error) { error = "not available"; return false; }
	// How long the graphics card took for Lumen's pass, in ms, averaged over recent frames (measured with timestamp queries,
	// read a few frames later so nothing waits for the card). Negative until a measurement arrived.
	virtual double gpuMs() const { return -1; }
	virtual std::string stats() const { return std::string(); }   // upload counts (DebugInformation)
	virtual std::uint64_t lastPassBytes() const { return 0; }      // bytes sent to the graphics card by the last render()
	virtual std::uint64_t memoryBytes() const { return 0; }        // graphics card memory held by the renderer
	virtual bool canCastRays() const { return false; }             // the ray pass is available (GpuFrame::raysOnGpu)
	// Light amounts (Engine::lightLevel) need the bounced light and light spill grids: refreshGridCopies (each frame one was
	// asked for) copies the last pass's grids back, and takeGridCopies hands them over once they have arrived (a frame or
	// so later, never waiting for the card): true when new ones are here (an empty grid: none in that pass).
	virtual void refreshGridCopies() {}
	virtual bool takeGridCopies(GpuGridCopy& gi, GpuGridCopy& spill) { (void)gi; (void)spill; return false; }
	// (Each runtime makes its own: createD3D11Renderer in LumenGfx.hpp for Windows.)
};

// Tile culling: the output is cut into kGpuTile x kGpuTile pixel tiles; each tile lists the lights whose circle reaches one
// of its pixel centres, so the shader loops over those only (pixels no light reaches loop over none). A light is left out
// only if every pixel centre of the tile is at least its radius away, where its contribution is exactly zero anyway.
constexpr int kGpuTile = 32;
struct GpuTiles {
	int tilesX = 0, tilesY = 0;
	std::vector<std::uint32_t> ranges;    // per tile (row-major): first index into `indices`, count
	std::vector<std::uint16_t> indices;   // light numbers (positions in GpuFrame::lights; below kGpuMaxLights, so 16 bits)
};
inline void gpuBuildTiles(const GpuFrame& f, GpuTiles& t) {
	t.tilesX = (f.width + kGpuTile - 1) / kGpuTile; t.tilesY = (f.height + kGpuTile - 1) / kGpuTile;
	const size_t nt = (size_t)t.tilesX * t.tilesY;
	const int n = (int)(std::min)((size_t)kGpuMaxLights, f.lights.size());
	// One pass over (light, tile) pairs inside each light's box: the pairs that pass, in light order, then sorted by tile.
	static thread_local std::vector<std::uint32_t> pairTile;
	static thread_local std::vector<std::uint16_t> pairLight;
	pairTile.clear(); pairLight.clear();
	std::vector<std::uint32_t> counts(nt, 0);
	auto tileOf = [&](float w, float origin) { return (int)std::floor((w - origin) / f.pixel / kGpuTile); };
	for (int k = 0; k < n; ++k) {
		const GpuLight& L = f.lights[k];
		const int tx0 = (std::max)(0, tileOf(L.x - L.radius, f.originX)), tx1 = (std::min)(t.tilesX - 1, tileOf(L.x + L.radius, f.originX));
		const int ty0 = (std::max)(0, tileOf(L.y - L.radius, f.originY)), ty1 = (std::min)(t.tilesY - 1, tileOf(L.y + L.radius, f.originY));
		const float r = L.radius + 0.01f, r2 = r * r;
		for (int ty = ty0; ty <= ty1; ++ty) {
			// nearest pixel centre of the tile to the light, per axis
			const float cy0 = f.originY + (ty * kGpuTile + 0.5f) * f.pixel, cy1 = f.originY + ((std::min)(f.height, (ty + 1) * kGpuTile) - 0.5f) * f.pixel;
			const float ny = (std::min)(cy1, (std::max)(cy0, L.y)) - L.y, ny2 = ny * ny;
			if (ny2 >= r2) continue;
			for (int tx = tx0; tx <= tx1; ++tx) {
				const float cx0 = f.originX + (tx * kGpuTile + 0.5f) * f.pixel, cx1 = f.originX + ((std::min)(f.width, (tx + 1) * kGpuTile) - 0.5f) * f.pixel;
				const float nx = (std::min)(cx1, (std::max)(cx0, L.x)) - L.x;
				if (nx * nx + ny2 >= r2) continue;
				const std::uint32_t ti = (std::uint32_t)ty * t.tilesX + tx;
				pairTile.push_back(ti); pairLight.push_back((std::uint16_t)k);
				++counts[ti];
			}
		}
	}
	t.ranges.assign(nt * 2, 0);
	std::uint32_t total = 0;
	for (size_t i = 0; i < nt; ++i) { t.ranges[i * 2] = total; t.ranges[i * 2 + 1] = counts[i]; total += counts[i]; }
	t.indices.resize(total);
	std::fill(counts.begin(), counts.end(), 0);
	for (size_t p = 0; p < pairTile.size(); ++p) {          // light order is kept within each tile
		const std::uint32_t ti = pairTile[p];
		t.indices[t.ranges[ti * 2] + counts[ti]++] = pairLight[p];
	}
}

// The obstacle map has one bit per Lumen layer (layers above 14 share bit 14) and kGpuBackdropBit for backdrop walls.
constexpr std::uint32_t kGpuBackdropBit = 0x8000u;
inline std::uint32_t gpuSolidBits(int layer, bool backdropsBlock) {
	return (1u << (std::min)(14, (std::max)(0, layer))) | (backdropsBlock ? kGpuBackdropBit : 0u);
}

constexpr float kGpuNoHit = 1e30f;

// What a cell holds for the light: open; something on its Lumen layer; a backdrop wall; or either with a height (a short
// object or short backdrops, see walkRay), h in pixels.
enum RayCell { kRayOpen, kRayObject, kRayWall, kRayShortObject, kRayShortWall };
// What grid cell (cx, cy) holds for light L, from the frame's maps (see RayCell; h: a short one's height).
inline int gpuCellFor(const GpuFrame& f, const GpuLight& L, int cx, int cy, float& h) {
	const int x = cx - f.maskX, y = cy - f.maskY;
	const std::uint32_t m = f.maskAt(x, y) & L.solidMask;
	const bool obj = (m & ~kGpuBackdropBit) != 0;
	if (m & kGpuBackdropBit) {                       // a wall stops even a light leaving its own object; unless it is short
		if (f.backdropHeight <= 0) return kRayWall;
		if (!obj) { h = f.backdropHeight; return kRayShortWall; }
	}
	if (obj) return kRayObject;
	const std::uint32_t s = f.shortAt(x, y);
	if (s & L.solidMask & ~kGpuBackdropBit) { h = (float)(s >> 16); return kRayShortObject; }
	return kRayOpen;
}

// ---- Walking a ray through the wall grid, cell by cell (Amanatides-Woo). One walker for the processor's rays
// (Engine::castRay), the light amount (Engine::levelRay) and the graphics card's (gpuReferenceRay; the shader's RayPS
// mirrors it line for line).
//
// The first full hit along the ray (kGpuNoHit: none within reach) and up to kShortShadows short shadows before it, in
// order along the ray: from where the object ends (shortExit) to where its shadow ends (shortEnd); kGpuNoHit: none.
// Stored per ray as kShortFloats floats: exit, end of the first, exit, end of the second.
constexpr int kShortShadows = 2, kShortFloats = 2 * kShortShadows;
struct RayHit {
	float full = kGpuNoHit;
	float shortExit[kShortShadows] = { kGpuNoHit, kGpuNoHit }, shortEnd[kShortShadows] = { kGpuNoHit, kGpuNoHit };
};
// Height: a light hanging lightHeight above the floor, an object h tall that ends `exit` from the light: its shadow ends
// where the line from the light over the object's top reaches the floor (similar triangles).
inline float shortShadowEnd(float exit, float lightHeight, float h) { return exit * lightHeight / (lightHeight - h); }
// Rules, in order along the ray:
//  - The cell the light starts in is passed (cells are coarse: a light just outside a wall can start in one of its cells).
//    When that cell is a wall or an object (not its own), so are the cells the ray meets in its first cell length: a
//    light at a wall's face starts in the wall's first cell, and a ray's first step can go along the face, into the
//    wall's next cell (at a cell's corner: at once). Only the rays that left sideways first got out: a light pressed
//    against a wall lit one quarter around it, and blinked as it moved a pixel.
//  - Object cells (short ones too) inside `own`, the cells of the light's own object (Engine::ownObjectCells), are passed
//    wherever the ray meets them: its own object casts no shadow on it, whatever the heights. A wall stops it.
//    (Telling its own object by the ray's path, solid cells from the start, failed at coarse staircase edges: a ray left
//    the object, ran beside its edge and touched one of its corner cells further on, a thin dark line from the light.)
//    A light with a height that is not attached to an object has no own object: inside an object of its layer as tall
//    as it, or taller, it is covered: dark.
//  - Short objects cast their shadow even from a light above them (the start cell included): a lamp over a table
//    still shadows a ring of floor around it, as the table's edge hides the floor just past it. (Passing them there
//    made the shadow vanish over the object and flicker ray by ray at its edge: streaks.)
//  - A short object (lower than the light; lightHeight 0 = the light has no height: nothing is short) casts a short
//    shadow, and the ray goes on to the first full hit (a crate before a wall leaves the wall's shadow as it is). Short
//    cells met again inside a shadow lengthen it; met again within 2 cells of where it starts (a notch of a shape's
//    staircase edge, which a ray along it leaves and enters again) they are the same object, so the shadow starts past
//    them. Without that a ray here and there got a shadow far too short: bright streaks through it.
//  - Short cells met past the end of the shadow start a second one (a second object, or another part of the same one:
//    a wizard's staff and body; with one shadow only, the second part cast none on those rays and the shadow tore).
//    Past a second shadow, more short cells are left out.
// cell(cx, cy, h) gives the cell's RayCell and, for the short ones, writes its height.
template <class CellFn>
inline RayHit walkRay(const CellFn& cell, float C, float ox, float oy, float dx, float dy, float maxDist, const OwnCells& own, float lightHeight,
                      const CellBox& box, int maxSteps = 1 << 30) {
	RayHit r;
	int cx = (int)std::floor(ox / C), cy = (int)std::floor(oy / C);
	const int sx = dx > 0 ? 1 : -1, sy = dy > 0 ? 1 : -1;
	const float tdx = dx != 0 ? C / std::fabs(dx) : kGpuNoHit, tdy = dy != 0 ? C / std::fabs(dy) : kGpuNoHit;
	float tmx = dx > 0 ? ((cx + 1) * C - ox) / dx : dx < 0 ? (cx * C - ox) / dx : kGpuNoHit;
	float tmy = dy > 0 ? ((cy + 1) * C - oy) / dy : dy < 0 ? (cy * C - oy) / dy : kGpuNoHit;
	bool inShort = false;       // inside short cells that make the shadow
	float shortH = 0, shortIn = 0;   // the tallest of them, where the ray went in
	// shadows kept (one more while a new one is made: then the two closest together become one); cur: the one these
	// cells make (cur == n: a new one)
	float ex[kShortShadows + 1], en[kShortShadows + 1];
	int n = 0, cur = 0;
	auto enter = [&](float t, float h) {   // short cells from t
		cur = n > 0 && t <= en[n - 1] ? n - 1 : n;           // inside the last shadow: it goes on; past it: a new one
		inShort = true; shortH = h; shortIn = t;
	};
	auto close = [&](float t, float end) {   // leaving them at t
		inShort = false;
		if (!(end > t)) return;                // nothing past them (left at once: t can be 0, even -0, at a cell's edge)
		if (cur == n) { ex[cur] = t; en[cur] = end; n = cur + 1; }
		else { if (shortIn - ex[cur] <= 2 * C) ex[cur] = t; en[cur] = (std::max)(en[cur], end); }
		if (n > kShortShadows) {               // one too many: the two with the smallest gap between them become one.
			// (Near the light a short shadow is short (a quarter of the way to it for an object a fifth as high), so the
			// parts of one sprite with gaps in it (a hat, a staff) each made their own: the outermost, the one seen past
			// the sprite, was left out, and the shadow jumped as the object walked over the light.)
			int j = 0; float best = kGpuNoHit;
			for (int q = 0; q + 1 < n; ++q) if (ex[q + 1] - en[q] < best) { best = ex[q + 1] - en[q]; j = q; }
			en[j] = (std::max)(en[j], en[j + 1]);
			for (int q = j + 1; q + 1 < n; ++q) { ex[q] = ex[q + 1]; en[q] = en[q + 1]; }
			n = kShortShadows;
		}
	};
	auto done = [&]() { for (int q = 0; q < n; ++q) { r.shortExit[q] = ex[q]; r.shortEnd[q] = en[q]; } return r; };
	bool startIn = false;       // the start cell is a wall or an object: passed for the first cell length
	{   // the start cell: a light above a short object is in it from the start
		float h = 0;
		const int k = cell(cx, cy, h);
		if (((k == kRayShortObject && !own.in(cx, cy)) || k == kRayShortWall) && lightHeight > h) enter(0, h);
		startIn = k == kRayWall || (k == kRayObject && !own.in(cx, cy));
	}
	for (int i = 0; i < maxSteps; ++i) {
		float t;
		if (tmx < tmy) { t = tmx; cx += sx; tmx += tdx; } else { t = tmy; cy += sy; tmy += tdy; }
		if (t > maxDist) break;
		float h = 0;
		int k = cell(cx, cy, h);
		if ((k == kRayObject || k == kRayShortObject) && own.in(cx, cy)) continue;   // its own object
		if (startIn && t < C && (k == kRayWall || k == kRayObject)) continue;       // still at the face it started in
		if (k == kRayShortObject || k == kRayShortWall) {
			if (lightHeight > h) {
				if (!inShort) enter(t, h);
				else shortH = (std::max)(shortH, h);
				continue;
			}
			k = k == kRayShortObject ? kRayObject : kRayWall;         // as tall as the light, or more: a full hit
		}
		if (inShort) close(t, shortShadowEnd(t, lightHeight, shortH));
		if (k == kRayOpen) {
			if ((cx < box.x0 && dx <= 0) || (cx >= box.x1 && dx >= 0) || (cy < box.y0 && dy <= 0) || (cy >= box.y1 && dy >= 0)) return done();   // left them
			continue;
		}
		r.full = t;
		return done();
	}
	if (inShort) close(maxDist, maxDist);                         // past the reach: no shadow left to draw
	return done();
}
// How much a short shadow (exit, end) leaves of the light at distance dist from it, with edges `soft` wide. Its far end
// fades over soft times end / exit (at most 16 times): the height stretches the cells' steps by that much there.
// (A shadow of no length leaves all of it: with a fade of 0 or -0 a division made it cover everything past it, a square
// of shadow from a light on a cell's edge.)
// minEndSoft: the far end fades over at least that (gpuShortVis: the gap between two rays there).
inline float shortShadowVis(float exit, float end, float dist, float soft, float minEndSoft = 0) {
	if (exit >= kGpuNoHit || !(end > exit)) return 1;
	const float endSoft = (std::max)(minEndSoft, soft * (std::min)(16.0f, (std::max)(1.0f, end / (std::max)(exit, 1.0f))));
	const float in = (std::min)(1.0f, (std::max)(0.0f, (dist - exit) / soft)) * (std::min)(1.0f, (std::max)(0.0f, (end - dist) / endSoft));
	return 1 - in;
}

// A point on top of a short object, hp high (a short shadow on the rays covers the floor only): what the short shadows
// leave of the light there. Only a taller short caster can shade it, close by towards the light: one hc high, s pixels
// from it along the line to the light (at distance d), shades it while s < d * (hc - hp) / (lightHeight - hp). So it
// is walked that far (at most shortMax high: none when nothing is taller, as with every object one height) instead of
// using the rays' shadows: on a ray one part of a sprite passed inside another's shadow made one shadow over both, and
// it lay across the sprite as a streak. cell: walkRay's cell kinds; own: the light's own object (no shadow on itself).
template <class CellFn>
inline float shortTopVis(const CellFn& cell, float C, float px, float py, float lx, float ly, float lightHeight, float hp, float shortMax,
                         float soft, const OwnCells& own) {
	if (!(shortMax > hp) || !(lightHeight > hp)) return 1;
	const float dx = lx - px, dy = ly - py, d = std::sqrt(dx * dx + dy * dy);
	if (!(d > 0)) return 1;
	const float ux = dx / d, uy = dy / d;
	const float reach = (std::min)(d, d * (shortMax - hp) / (lightHeight - hp));
	const float step = C * 0.5f;
	float vis = 1;
	for (int i = 0; i < 64; ++i) {
		const float s = (i + 0.5f) * step;
		if (s >= reach) break;
		const int cx = (int)std::floor((px + ux * s) / C), cy = (int)std::floor((py + uy * s) / C);
		if (own.in(cx, cy)) continue;
		float h = 0;
		const int k = cell(cx, cy, h);
		if ((k != kRayShortObject && k != kRayShortWall) || !(h > hp) || !(lightHeight > h)) continue;
		const float lim = d * (h - hp) / (lightHeight - hp);
		vis = (std::min)(vis, 1 - (std::min)(1.0f, (std::max)(0.0f, (lim - s) / soft)));
	}
	return vis;
}

// The ray pass, in C++ (shaders/lumen_gpu.hlsl RayPS mirrors it): distance from light L to the first blocking cell along
// ray k of L.rays, walking the mask cell by cell (walkRay); with heights, the short shadows too (kShortFloats, or null).
inline float gpuReferenceRay(const GpuFrame& f, const GpuLight& L, int k, float* shortOut = nullptr) {
	const float kPi = 3.14159265358979f;
	const float C = f.cell;
	const float a = -kPi + (2 * kPi) * k / L.rays;
	const float dx = std::cos(a), dy = std::sin(a);
	if (shortOut) for (int q = 0; q < kShortFloats; ++q) shortOut[q] = kGpuNoHit;
	if (!rayInShape(L.sp, dx, dy, L.rays)) return kGpuNoHit;   // outside a cone: not cast
	const float maxDist = L.radius + C + L.edge;
	const RayHit r = walkRay([&](int cx, int cy, float& h) { return gpuCellFor(f, L, cx, cy, h); }, C, L.x, L.y, dx, dy, maxDist, L.own, L.height,
	                         CellBox{ f.maskX, f.maskY, f.maskX + f.maskW, f.maskY + f.maskH },
	                         (int)(2 * maxDist / C) + 4);
	if (shortOut) for (int q = 0; q < kShortShadows; ++q) { shortOut[q * 2] = r.shortExit[q]; shortOut[q * 2 + 1] = r.shortEnd[q]; }
	return r.full;
}

// Short shadows (heights) at distance dist, between the two rays around fractional position fpos (kShortFloats per ray).
// The far end of a short shadow lies across the rays: blending the two rays' answers drew an object's slanted far side
// as a staircase (each ray's own hard end, faded into the next). So where both rays have a shadow of the same object in
// each place (first and second), their start and end are blended into one edge (a straight line from ray to ray);
// elsewhere (a shadow's sides, different objects) the rays' answers are. Either way the far end fades over at least the
// gap between the rays there. A ray's answer: what both its shadows leave.
inline float gpuShortVis(const float* sh, int rays, float fpos, float dist, float soft, float cell) {
	int k0 = (int)std::floor(fpos);
	const float fr = fpos - (float)k0;
	k0 %= rays; if (k0 < 0) k0 += rays;
	const int k1 = k0 + 1 == rays ? 0 : k0 + 1;
	const float* a = sh + k0 * kShortFloats; const float* b = sh + k1 * kShortFloats;
	const float gap = dist * 6.2831853f / (float)rays;
	float edge = 1; bool same = true;
	for (int q = 0; q < kShortShadows && same; ++q) {
		const float x0 = a[q * 2], y0 = a[q * 2 + 1], x1 = b[q * 2], y1 = b[q * 2 + 1];
		const bool s0 = x0 < kGpuNoHit && y0 > x0, s1 = x1 < kGpuNoHit && y1 > x1;
		if (!s0 && !s1) continue;
		if (s0 && s1 && std::fabs(x1 - x0) <= 4 * (gap + cell)) edge *= shortShadowVis(x0 + (x1 - x0) * fr, y0 + (y1 - y0) * fr, dist, soft, gap);
		else same = false;
	}
	if (same) return edge;
	const float v0 = shortShadowVis(a[0], a[1], dist, soft, gap) * shortShadowVis(a[2], a[3], dist, soft, gap);
	const float v1 = shortShadowVis(b[0], b[1], dist, soft, gap) * shortShadowVis(b[2], b[3], dist, soft, gap);
	return v0 + (v1 - v0) * fr;
}
// Ray k of a light's table nearest to fractional position fpos (in rays), wrapping round (soft shadows sample between rays).
inline float gpuRayAt(const float* hits, int rays, float fpos) {
	int k = (int)std::floor(fpos + 0.5f) % rays;
	if (k < 0) k += rays;
	return hits[k];
}

// A light's end along a shadow ray, `left` pixels before it: over soft pixels, or inside a wall over the depth's fade, then
// starting and ending gently.
inline float gpuRayEnd(float left, float soft, float fade) {
	const float t = (std::min)(1.0f, (std::max)(0.0f, left / (std::max)(soft, fade)));
	return fade > soft ? t * t * (3 - 2 * t) : t;
}
// One light's contribution at frame pixel (wx, wy): its brightness there (0..1, after shape, shadow, soft shadow and light
// images) and its colour (rgb, 0..1, projection included). Shared by the pixel shader and the global illumination seeds.
inline float gpuLightValue(const GpuFrame& f, const GpuLight& L, float wx, float wy, float rgb[3]) {
	const float kPi = 3.14159265358979f;
	const float dx = wx - L.x, dy = wy - L.y, dist = std::sqrt(dx * dx + dy * dy);
	if (dist >= L.radius) return 0;
	float erg[3] = { 1, 1, 1 }, on = 0;            // an emissive light: the colour of its shape's part there, on the object
	const float shape = L.sp.shape == SHAPE_EMISSIVE ? emissiveFactor(L.sp, L.layers[0], dx, dy, erg, on) : lightShapeFactor(L.sp, dx, dy, dist);
	if (shape <= 0) return 0;                       // outside the light's shape (a cone's sides, an ellipse's rim)
	float vis = 1;
	if (L.rays > 0) {
		const float fpos = (std::atan2(dy, dx) + kPi) * L.rays / (2 * kPi);
		const float tolEmpty = f.soft, tolSolid = (std::max)(f.soft, L.edge);
		auto inWall = [&]() {
			const int cx = (int)std::floor(wx / f.cell) - f.maskX, cy = (int)std::floor(wy / f.cell) - f.maskY;
			return (f.maskAt(cx, cy) & L.solidMask) != 0;
		};
		if (L.shadowSoft > 0) {
			// Soft shadow: a light of this size seen from the pixel. First the nearest wall in front of the pixel within
			// a window around its direction; then the penumbra's width at the pixel's distance (similar triangles:
			// size * (distance - wall) / (wall * distance), in radians), and the share of rays across it that reach
			// the pixel. Sharp where a shadow touches its wall, softer further away.
			const float perRad = L.rays / (2 * kPi);
			const float W = (std::min)(0.6f, 2 * L.shadowSoft / (std::max)(dist, 1.0f));
			float hb = kGpuNoHit;
			for (int t = -3; t <= 3; ++t) { const float h = gpuRayAt(L.hits, L.rays, fpos + t / 3.0f * W * perRad); if (h < dist && h < hb) hb = h; }
			if (hb < kGpuNoHit) {
				const float pen = (std::min)(W, L.shadowSoft * (dist - hb) / ((std::max)(hb, f.cell) * dist));
				const bool in = inWall();
				const float tol = in ? tolSolid : tolEmpty, fade = in ? L.edgeFade : 0.0f;
				float sum = 0;
				for (int t = 0; t < 8; ++t) {
					const float o = (t + 0.5f) / 8 * 2 - 1;
					const float h = gpuRayAt(L.hits, L.rays, fpos + o * pen * perRad);
					sum += gpuRayEnd(h + tol - dist, f.soft, fade);
				}
				vis = sum / 8;
			}
		} else {
			int k0 = (int)fpos;
			const float fr = fpos - (float)k0;
			if (k0 >= L.rays) k0 -= L.rays; else if (k0 < 0) k0 += L.rays;
			const int k1 = k0 + 1 == L.rays ? 0 : k0 + 1;
			const float h0 = L.hits[k0], h1 = L.hits[k1];
			if (dist <= (std::min)(h0, h1) + tolEmpty - f.soft) vis = 1;
			else if (dist >= (std::max)(h0, h1) + tolSolid) vis = 0;
			else {
				const bool in = inWall();
				const float tol = in ? tolSolid : tolEmpty, fade = in ? L.edgeFade : 0.0f;
				const float v0 = gpuRayEnd(h0 + tol - dist, f.soft, fade);
				const float v1 = gpuRayEnd(h1 + tol - dist, f.soft, fade);
				vis = v0 + (v1 - v0) * fr;
			}
		}
		if (L.shortHits) {
			float ph = 0;                               // on top of a short object: shortTopVis; else the rays' short shadows
			const int kind = gpuCellFor(f, L, (int)std::floor(wx / f.cell), (int)std::floor(wy / f.cell), ph);
			if ((kind == kRayShortObject || kind == kRayShortWall) && L.height > ph)
				vis *= shortTopVis([&](int cx, int cy, float& h) { return gpuCellFor(f, L, cx, cy, h); }, f.cell, wx, wy, L.x, L.y, L.height, ph, f.shortMax, f.soft, L.own);
			else vis *= gpuShortVis(L.shortHits, L.rays, fpos, dist, f.soft, f.cell);
		}
	}
	float prgb[3];
	const float img = lightImageFactor(L.sp, L.layers, dx, dy, prgb);
	const float v = (std::min)(1.0f, (std::max)(0.0f, L.brightness * shape * vis * img));
	rgb[0] = ((L.color >> 16) & 0xFF) / 255.0f * prgb[0] * erg[0]; rgb[1] = ((L.color >> 8) & 0xFF) / 255.0f * prgb[1] * erg[1]; rgb[2] = (L.color & 0xFF) / 255.0f * prgb[2] * erg[2];
	for (int c = 0; c < 3; ++c) rgb[c] += (1 - rgb[c]) * on;   // the object itself is shown as drawn (its glow, untinted)
	return v;
}

// ---- global illumination (the shader's GISeedPS / GIStepPS and the sampling in PSMain mirror these)
// A grid cell is a wall when any of 4 x 4 points across it is in a wall of any layer (so thin walls stop bounced light).
inline bool gpuGridSolid(const GpuFrame& f, int gx, int gy, float cell) {
	const int x0 = (int)std::floor(gx * cell / f.cell), x1 = (int)std::ceil((gx + 1) * cell / f.cell);
	const int y0 = (int)std::floor(gy * cell / f.cell), y1 = (int)std::ceil((gy + 1) * cell / f.cell);
	for (int y = y0; y < y1; ++y)
		for (int x = x0; x < x1; ++x) if (f.maskAt(x - f.maskX, y - f.maskY) != 0) return true;
	return false;
}
// The whole cell lies outside Fusion's frame: there are no walls to know of there, and light that walked through it came
// back in behind a wall that ends at the frame's edge.
inline bool gpuGridOutside(const GpuFrame& f, int gx, int gy, float cell) {
	return f.frameW > 0 && ((gx + 1) * cell <= 0 || (gy + 1) * cell <= 0 || gx * cell >= f.frameW || gy * cell >= f.frameH);
}
inline bool gpuGiSolid(const GpuFrame& f, int gx, int gy) { return gpuGridSolid(f, gx, gy, f.giCell); }
// Seed of grid cell (x, y): a wall cell is marked a < 0; an open cell next to a wall takes the direct light there (that
// is the light the wall bounces back); other cells start dark. rgb = colour times brightness, a = brightness (at most 1).
inline void gpuGiSeed(const GpuFrame& f, int x, int y, float o[4]) {
	const int gx = f.giX + x, gy = f.giY + y;
	o[0] = o[1] = o[2] = o[3] = 0;
	if (gpuGridOutside(f, gx, gy, f.giCell) || gpuGiSolid(f, gx, gy)) { o[3] = -1; return; }
	if (!gpuGiSolid(f, gx - 1, gy) && !gpuGiSolid(f, gx + 1, gy) && !gpuGiSolid(f, gx, gy - 1) && !gpuGiSolid(f, gx, gy + 1)) return;
	const float wx = (gx + 0.5f) * f.giCell, wy = (gy + 0.5f) * f.giCell;
	float sum = 0, r = 0, g = 0, b = 0;
	const std::uint32_t n = (std::uint32_t)(std::min)((size_t)kGpuMaxLights, f.lights.size());
	for (std::uint32_t q = 0; q < n; ++q) {
		float rgb[3];
		const float v = gpuLightValue(f, f.lights[q], wx, wy, rgb);
		if (v <= 0) continue;
		sum += v; r += v * rgb[0]; g += v * rgb[1]; b += v * rgb[2];
	}
	if (sum <= 0) return;
	const float k = (std::min)(1.0f, sum) / sum;
	o[0] = r * k; o[1] = g * k; o[2] = b * k; o[3] = sum * k;
}
// One spreading step: each open cell keeps the brightest of itself and its neighbours, each dimmed by its distance: the 8
// next to it and the 8 a knight's move away (2 and 1 cells), so the light spreads in near circles, not octagons. A move
// between two cells needs the cells it passes to be open (a diagonal: one of the two; a knight's move: both), so light
// flows round walls, never through them.
inline void gpuGiStep(const GpuFrame& f, const std::vector<float>& in, std::vector<float>& out) {
	out = in;
	const float dd = std::pow(f.giDecay, 1.41421356f), dk = std::pow(f.giDecay, 2.23606798f);
	auto at = [&](int x, int y) { return &in[((size_t)y * f.giW + x) * 4]; };
	auto open = [&](int x, int y) { return x >= 0 && y >= 0 && x < f.giW && y < f.giH && at(x, y)[3] >= 0; };
	static const int mv[16][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 }, { 1, 1 }, { 1, -1 }, { -1, 1 }, { -1, -1 },
	                               { 2, 1 }, { 2, -1 }, { -2, 1 }, { -2, -1 }, { 1, 2 }, { -1, 2 }, { 1, -2 }, { -1, -2 } };
	for (int y = 0; y < f.giH; ++y)
		for (int x = 0; x < f.giW; ++x) {
			const float* c = at(x, y);
			if (c[3] < 0) continue;
			float best[4] = { c[0], c[1], c[2], c[3] };
			for (int m = 0; m < 16; ++m) {
				const int dx = mv[m][0], dy = mv[m][1], nx = x + dx, ny = y + dy;
				if (nx < 0 || ny < 0 || nx >= f.giW || ny >= f.giH) continue;
				const float* nb = at(nx, ny);
				if (nb[3] <= 0) continue;
				float k = f.giDecay;
				if (m >= 8) {                                // knight's move: through the two cells beside its path
					const int sx = dx / (dx < 0 ? -dx : dx), sy = dy / (dy < 0 ? -dy : dy);
					const bool wide = dx == 2 || dx == -2;
					if (wide ? (!open(x + sx, y) || !open(x + sx, y + sy)) : (!open(x, y + sy) || !open(x + sx, y + sy))) continue;
					k = dk;
				} else if (dx && dy) {
					if (!open(nx, y) && !open(x, ny)) continue;   // no slipping between diagonal walls
					k = dd;
				}
				if (nb[3] * k > best[3]) { best[0] = nb[0] * k; best[1] = nb[1] * k; best[2] = nb[2] * k; best[3] = nb[3] * k; }
			}
			float* o = &out[((size_t)y * f.giW + x) * 4];
			o[0] = best[0]; o[1] = best[1]; o[2] = best[2]; o[3] = best[3];
		}
}
// Smoothing after the steps: each open cell becomes the 3 x 3 tent-weighted average of the open cells around it (walls
// left out), which takes the creases out where light from different parts of a wall meets. kGiBlurPasses passes.
constexpr int kGiBlurPasses = 3;
inline void gpuGridBlur(int W, int H, const std::vector<float>& in, std::vector<float>& out) {
	out = in;
	auto at = [&](int x, int y) { return &in[((size_t)y * W + x) * 4]; };
	for (int y = 0; y < H; ++y)
		for (int x = 0; x < W; ++x) {
			if (at(x, y)[3] < 0) continue;
			float acc[4] = { 0, 0, 0, 0 }, ws = 0;
			for (int dy = -1; dy <= 1; ++dy)
				for (int dx = -1; dx <= 1; ++dx) {
					const int nx = x + dx, ny = y + dy;
					if (nx < 0 || ny < 0 || nx >= W || ny >= H) continue;
					const float* nb = at(nx, ny);
					if (nb[3] < 0) continue;
					const float w = (float)((2 - (dx ? 1 : 0)) * (2 - (dy ? 1 : 0)));
					for (int m = 0; m < 4; ++m) acc[m] += w * nb[m];
					ws += w;
				}
			float* o = &out[((size_t)y * W + x) * 4];
			for (int m = 0; m < 4; ++m) o[m] = acc[m] / ws;
		}
}
inline void gpuGiBlur(const GpuFrame& f, const std::vector<float>& in, std::vector<float>& out) { gpuGridBlur(f.giW, f.giH, in, out); }
// The whole grid: seeds, then giSteps steps. Empty when global illumination is off.
inline void gpuReferenceGi(const GpuFrame& f, std::vector<float>& gi) {
	gi.clear();
	if (f.giStrength <= 0 || f.giW <= 0 || f.giH <= 0) return;
	gi.assign((size_t)f.giW * f.giH * 4, 0.0f);
	for (int y = 0; y < f.giH; ++y) for (int x = 0; x < f.giW; ++x) gpuGiSeed(f, x, y, &gi[((size_t)y * f.giW + x) * 4]);
	std::vector<float> next;
	for (int s = 0; s < f.giSteps; ++s) { gpuGiStep(f, gi, next); gi.swap(next); }
	for (int s = 0; s < kGiBlurPasses; ++s) { gpuGiBlur(f, gi, next); gi.swap(next); }
}
// Brightness the spreading leaves at the reach (giDecay ^ giSteps). Sampling maps it to 0, so the bounced light fades out
// smoothly instead of stopping at an edge where the steps run out.
constexpr float kGiFloor = 0.05f;
inline bool gpuInAnyWall(const GpuFrame& f, float wx, float wy) {
	return f.maskAt((int)std::floor(wx / f.cell) - f.maskX, (int)std::floor(wy / f.cell) - f.maskY) != 0;
}
inline bool gpuSolidNear(const GpuFrame& f, float wx, float wy) {   // (outside the map: as at its nearest cell, so walls go on there)
	const int cx = (int)std::floor(wx / f.cell) - f.maskX, cy = (int)std::floor(wy / f.cell) - f.maskY;
	return f.maskAt((std::max)(0, (std::min)(f.maskW - 1, cx)), (std::max)(0, (std::min)(f.maskH - 1, cy))) != 0;
}
// Depth into walls, for light that fills open space (bounced light, area light, light spill). The card first makes the
// walls' depth map: for every wall cell the nearest open cell in each quarter round it, then the smoothed distance to
// open space (gpuReferenceDepth). A point inside a wall takes its light from those cells, fading by its distance.
constexpr float kMaxWallDepth = 256;     // pixels (= kAreaRegionMargin: further out nothing is known of the light)
constexpr int kMaxDepthSteps = 128;      // cells the map looks each way: deeper, its cells are made larger instead
// Smoothing: the distances are averaged over a disc of radius kDepthSmoothShare x the fade (at most kMaxDepthSmooth), open
// space counting as 0, then set right for a straight wall (gpuDepthSmoothed), which keeps its distances. The creases that
// the steps of a stair or the corners of a wall leave in them go.
constexpr float kDepthSmoothShare = 0.7f, kMaxDepthSmooth = 64;
constexpr int kDepthTaps = 16;           // pairs of opposite points averaged
constexpr std::uint16_t kDepthNone = 0xFFFF;
// An open cell light can come from: a gap one cell wide (between two tiles) is none. solid(cx, cy): true outside the frame.
template <class Solid> bool gpuOpenSource(const Solid& solid, int cx, int cy) {
	return !solid(cx, cy) && (!solid(cx - 1, cy) || !solid(cx + 1, cy)) && (!solid(cx, cy - 1) || !solid(cx, cy + 1));
}
// The nearest one (dx, dy cells away, at most steps each way) in the quarter sx, sy (-1 or 1) round cell (cx, cy).
template <class Solid> bool gpuNearestOpen(const Solid& solid, int cx, int cy, int sx, int sy, int steps, int& dx, int& dy) {
	int best = 1 << 30;
	for (int x = 0; x <= steps && x * x < best; ++x)
		for (int y = 0; y <= steps && x * x + y * y < best; ++y)
			if (gpuOpenSource(solid, cx + sx * x, cy + sy * y)) { best = x * x + y * y; dx = x; dy = y; break; }
	return best < (1 << 30);
}
// How much light is left d pixels into a wall: all of it, then none beyond depth, fading out over the last fade pixels
// (starting and ending gently).
inline float gpuDepthFade(float d, float depth, float fade) {
	if (d > depth) return 0;
	fade = (std::min)(fade, depth);
	if (fade <= 0) return 1;
	const float t = (std::min)(1.0f, (depth - d) / fade);
	return t * t * (3 - 2 * t);
}
// Asks at(px, py, how much is left) for the points the wall point (wx, wy) takes light from. nearest(k, dx, dy): the open
// cell in quarter k (bit 0: to the left, bit 1: up); smoothed: the smoothed distance to open space there (below 0: none),
// which the nearest point gets, and the others as much more or less.
template <class Nearest, class At> void gpuFromOpenSpace(float cell, float wx, float wy, float depth, float fade, float smoothed, const Nearest& nearest, const At& at) {
	if (depth <= 0) return;
	const float cx = std::floor(wx / cell), cy = std::floor(wy / cell);
	float px[4], py[4], d[4], least = 1e9f;
	for (int k = 0; k < 4; ++k) {
		int dx = 0, dy = 0;
		d[k] = 1e9f;
		if (!nearest(k, dx, dy)) continue;
		const float x0 = (cx + ((k & 1) ? -dx : dx)) * cell, y0 = (cy + ((k & 2) ? -dy : dy)) * cell;   // (the open cell: its point nearest to w)
		px[k] = (std::min)(x0 + cell, (std::max)(x0, wx)); py[k] = (std::min)(y0 + cell, (std::max)(y0, wy));
		d[k] = std::sqrt((px[k] - wx) * (px[k] - wx) + (py[k] - wy) * (py[k] - wy));
		least = (std::min)(least, d[k]);
	}
	const float more = smoothed >= 0 && fade > 0 ? smoothed - least : 0.0f;   // (fade 0: a sharp end at the true distance)
	for (int k = 0; k < 4; ++k) {
		const float left = d[k] < 1e9f ? gpuDepthFade(d[k] + more, depth, fade) : 0.0f;
		if (left > 0) at(px[k], py[k], left);
	}
}
// A light behind the walls (Light::wallsOnly) lights the walls' edges that face it: how much of a light in direction
// (tx, ty) an edge facing (nx, ny) gets: all of it up to about 50 degrees off, none from the side on.
inline float gpuWallFacing(float nx, float ny, float tx, float ty) {
	const float len = std::sqrt((nx * nx + ny * ny) * (tx * tx + ty * ty));
	return len > 0.001f ? (std::min)(1.0f, (std::max)(0.0f, 1.6f * (nx * tx + ny * ty) / len)) : 0.0f;
}
// How open it is towards the light from (px, py), a point of open space at a wall: 0.5 along a flat wall, 1 straight off it,
// under 0.5 where the wall itself stands in between (in the corner of a floor and a house the light is behind). Looks
// kEdgeSteps cells far in kEdgeRing fixed directions, those near the light's counting most, so it changes smoothly as the
// light moves, and steps and slopes count as they are on the whole.
constexpr int kEdgeRing = 16, kEdgeSteps = 4;
template <class Solid> float gpuEdgeOpen(const Solid& solid, float cell, float px, float py, float tx, float ty) {
	const float len = std::sqrt(tx * tx + ty * ty);
	if (len < 0.001f) return 1.0f;
	float open = 0;
	for (int k = 0; k < kEdgeRing; ++k) {
		const float a = (k + 0.5f) * 6.2831853f / kEdgeRing, c = std::cos(a), s = std::sin(a), w = (c * tx + s * ty) / len;
		if (w <= 0) continue;
		int n = 2;                                  // (the first cell is the step it stands on)
		while (n <= kEdgeSteps && !solid(px + c * n * cell, py + s * n * cell)) ++n;
		if (n > kEdgeSteps) open += w * w;
	}
	return open * 4 / kEdgeRing;                    // (the squares of the cosines over half a turn add up to a quarter of the directions)
}
// How much of a light at (lx, ly) wall point (wx, wy) gets through (px, py), the open space beside it: from how open it is
// there towards the light and how the edge faces it. Both are seen from the open space, not from inside the wall (from
// deeper in, the light stands higher over the edge: the wall lit up from its inside outwards).
template <class Solid> float gpuEdgeLit(const Solid& solid, float cell, float wx, float wy, float px, float py, float lx, float ly) {
	const float open = gpuEdgeOpen(solid, cell, px, py, lx - px, ly - py), facing = gpuWallFacing(px - wx, py - wy, lx - px, ly - py);
	return (std::max)((std::min)(1.0f, (std::max)(0.0f, 3.5f * (open - 0.5f))), facing * (std::min)(1.0f, (std::max)(0.0f, 4 * open - 1)));
}
// How much of a light behind the walls wall point (wx, wy) gets. from(x, y, fade, at): gpuFromOpenSpace there, within depth;
// lit(x, y, px, py): gpuEdgeLit.
//  - A light that only grazes an edge lights its surface first, and reaches further in as the edge turns to face it.
//  - Round a corner the light of the brighter side runs on along the other, if that faces the light at all, and is gone
//    after another depth's length (it ended in a line there). That side's light is found from two points a depth further
//    along the edge, each way.
template <class From, class Lit> float gpuEdgeRim(const From& from, const Lit& lit, float wx, float wy, float depth, float fade) {
	struct Side { float px, py, nx, ny, dist, left, lit, runs; };     // an edge near by: its open point, which way it faces; runs: how much of its light still runs on here
	Side side[12]; int n = 0;
	auto add = [&](float x, float y, float px, float py, float left, int since) {
		const float dx = px - x, dy = py - y, d = std::sqrt(dx * dx + dy * dy);
		if (d < 0.01f) return;
		for (int j = since; j < n; ++j) if (std::fabs(side[j].px - px) + std::fabs(side[j].py - py) < 1) return;   // (two quarters' same point)
		side[n++] = { px, py, dx / d, dy / d, d, left, 0, 1 };
	};
	auto turned = [&](const Side& a, const Side& b) {           // 0: they face the same way, or the corner is an inner one; 1: a right angle or more
		const float x = b.px - a.px, y = b.py - a.py;
		if (x * a.nx + y * a.ny > 1 || x * b.nx + y * b.ny < -1) return 0.0f;
		return (std::min)(1.0f, (std::max)(0.0f, 1.1f * (1 - (a.nx * b.nx + a.ny * b.ny)) - 0.1f));
	};
	from(wx, wy, fade, [&](float px, float py, float k) { add(wx, wy, px, py, k, 0); });
	const int own = n;
	int nearest = 0; float most = 0, v = 0;
	for (int i = 0; i < own; ++i) {
		side[i].lit = lit(wx, wy, side[i].px, side[i].py);
		most = (std::max)(most, side[i].lit);
		if (side[i].dist < side[nearest].dist) nearest = i;
	}
	if (most <= 0) return 0;
	const float along = depth - 0.37f;                          // (a little less: never right on the other side's surface)
	for (int way = -1; way <= 1; way += 2) {
		const float x = wx - side[nearest].ny * along * way, y = wy + side[nearest].nx * along * way;
		const int first = n;
		from(x, y, 0.0f, [&](float px, float py, float) { add(x, y, px, py, 0, first); });
		for (int i = first; i < n; ++i) {
			float t = 0;
			for (int j = 0; j < own; ++j) t = (std::max)(t, turned(side[j], side[i]));
			const float s = (std::max)(0.0f, 1 - side[i].dist / depth);
			side[i].runs = s;
			if (t > 0 && s > 0) side[i].lit = lit(x, y, side[i].px, side[i].py);
		}
	}
	for (int i = 0; i < own; ++i) {
		const float l = side[i].lit, here = l * (1 - (std::min)(1.0f, side[i].dist / (std::max)(depth, 1.0f)) * (1 - l));
		float more = 0;
		for (int j = 0; j < n; ++j) more = (std::max)(more, turned(side[i], side[j]) * side[j].runs * (side[j].lit - here));
		v = (std::max)(v, side[i].left * (here + more * (std::min)(1.0f, 12 * l)));
	}
	return v;
}
// Is the wall point in a wall that light L stays out of? (not on its own object, where no backdrop covers it)
inline bool gpuWallStops(const GpuFrame& f, const GpuLight& L, float wx, float wy) {
	const int cx = (int)std::floor(wx / f.cell), cy = (int)std::floor(wy / f.cell);
	const std::uint32_t m = f.maskAt(cx - f.maskX, cy - f.maskY) & L.solidMask;
	return m != 0 && ((m & kGpuBackdropBit) != 0 || !L.own.in(cx, cy));
}
// The distance into a straight wall whose average over a disc round it (open space: 0) is a, both in the disc's radius.
inline float gpuDepthSmoothed(float a) {
	if (a >= 1) return a;
	const float x = (std::max)(0.0f, (a - 0.2122f) / 0.7878f);
	return x * (1.4845f + x * (-0.7964f + x * 0.3119f));
}
// The walls' depth map as the card makes it, pass by pass (shader: DepthColumnPS, DepthRowPS, DepthSmoothPS).
inline std::shared_ptr<const GpuDepthMap> gpuReferenceDepth(const GpuFrame& f) {
	const int W = f.depthW, H = f.depthH, R = f.depthSteps, K = f.depthScale;
	const float cd = f.cell * K;
	auto out = std::make_shared<GpuDepthMap>();
	std::vector<std::uint16_t> mask((size_t)(std::max)(0, f.maskW) * (std::max)(0, f.maskH));
	if (!mask.empty()) f.fillMask(0, 0, f.maskW, f.maskH, mask.data());
	auto solid = [&](int cx, int cy) {   // any obstacle cell in it; outside the frame: solid
		for (int y = cy * K - f.maskY; y < (cy + 1) * K - f.maskY; ++y)
			for (int x = cx * K - f.maskX; x < (cx + 1) * K - f.maskX; ++x)
				if (x < 0 || y < 0 || x >= f.maskW || y >= f.maskH || mask[(size_t)y * f.maskW + x]) return true;
		return false;
	};
	std::vector<std::uint16_t> col((size_t)W * H * 2, kDepthNone);   // cells to the nearest open one down and up the column
	for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x)
		for (int s = 0; s < 2; ++s)
			for (int n = 0; n <= R; ++n) if (gpuOpenSource(solid, f.depthX + x, f.depthY + y + (s ? -n : n))) { col[((size_t)y * W + x) * 2 + s] = (std::uint16_t)n; break; }
	out->open.assign((size_t)W * H * 4, kDepthNone);
	for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
		std::uint16_t* o = &out->open[((size_t)y * W + x) * 4];
		if (!solid(f.depthX + x, f.depthY + y)) { o[0] = o[1] = o[2] = o[3] = 0; continue; }
		for (int k = 0; k < 4; ++k) {
			int best = 1 << 30;
			for (int n = 0; n <= R && n * n < best; ++n) {
				const int q = x + ((k & 1) ? -n : n);
				const int v = q < 0 || q >= W ? kDepthNone : col[((size_t)y * W + q) * 2 + (k >> 1)];
				if (v != kDepthNone && n * n + v * v < best) { best = n * n + v * v; o[k] = (std::uint16_t)(n | (v << 8)); }
			}
		}
	}
	if (f.depthSmooth <= 0) return out;
	auto dist = [&](int x, int y) {      // pixels from a cell's middle to the nearest open cell
		float best = R * cd;
		if (x < 0 || y < 0 || x >= W || y >= H) return best;
		for (int k = 0; k < 4; ++k) {
			const int v = out->open[((size_t)y * W + x) * 4 + k];
			if (v == kDepthNone) continue;
			const float ax = (std::max)(0.0f, (v & 0xFF) - 0.5f) * cd, ay = (std::max)(0.0f, (v >> 8) - 0.5f) * cd;
			best = (std::min)(best, std::sqrt(ax * ax + ay * ay));
		}
		return best;
	};
	out->smooth.assign((size_t)W * H, 0);
	for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
		const float d = dist(x, y), rad = f.depthSmooth / cd;
		if (d <= 0) continue;
		float sum = 0;
		for (int i = 0; i < kDepthTaps; ++i) {
			const float a = i * 2.3999632f, r = rad * std::sqrt((i + 0.5f) / kDepthTaps);
			const int ox = (int)std::floor(std::cos(a) * r + 0.5f), oy = (int)std::floor(std::sin(a) * r + 0.5f);
			sum += dist(x + ox, y + oy) + dist(x - ox, y - oy);
		}
		const float v = gpuDepthSmoothed(sum / (2 * kDepthTaps) / f.depthSmooth) * f.depthSmooth;
		out->smooth[(size_t)y * W + x] = (std::uint16_t)(64 * v + 0.5f);   // (1/64 pixels)
	}
	return out;
}
// The smoothed distance at frame pixel (wx, wy), between the 4 cells round it (-1 = no smoothing).
inline float gpuDepthSmooth(const GpuFrame& f, float wx, float wy) {
	if (!f.depthRef || f.depthRef->smooth.empty()) return -1;
	const float cd = f.cell * f.depthScale, u = wx / cd - f.depthX - 0.5f, v = wy / cd - f.depthY - 0.5f;
	const int x = (int)std::floor(u), y = (int)std::floor(v);
	auto at = [&](int i, int j) { return i < 0 || j < 0 || i >= f.depthW || j >= f.depthH ? 0.0f : f.depthRef->smooth[(size_t)j * f.depthW + i] / 64.0f; };
	const float fu = u - x, fv = v - y;
	return (at(x, y) * (1 - fu) + at(x + 1, y) * fu) * (1 - fv) + (at(x, y + 1) * (1 - fu) + at(x + 1, y + 1) * fu) * fv;
}
// Bilinear sample of the grid at frame pixel (wx, wy). Wall cells are left out and the weights of the open ones scaled up
// (with big cells, counting them as dark drew a dark rim up to a cell wide round every wall); kGiFloor and below become 0.
// Cubic B-spline weights of the 4 cells around a position t (0..1) past the second: smooth, so the fade has no kinks at
// cell edges (linear blending showed them as bands with big cells).
inline void gpuGiWeights(float t, float w[4]) {
	const float t2 = t * t, t3 = t2 * t;
	w[0] = (1 - t) * (1 - t) * (1 - t) / 6; w[1] = (3 * t3 - 6 * t2 + 4) / 6; w[2] = (-3 * t3 + 3 * t2 + 3 * t + 1) / 6; w[3] = t3 / 6;
}
// The 4 x 4 cells of a grid a sample at frame pixel (wx, wy) blends (bit j * 4 + i: cell x0 - 1 + i, y0 - 1 + j), of which
// `open` are no walls: those on the same side of a thin wall as the point, so that its light does not show through.
inline unsigned gpuPatchFlood(unsigned m, unsigned open) {
	for (int k = 0; k < 10; ++k) m |= (((m & 0x7777u) << 1) | ((m >> 1) & 0x7777u) | (m << 4) | (m >> 4)) & open;
	return m;
}
inline unsigned gpuPatchSide(const GpuFrame& f, unsigned open, int x0, int y0, int gx0, int gy0, float cell, float wx, float wy) {
	if (!open || gpuPatchFlood(open & (0u - open), open) == open) return open;      // all of them hang together: no wall between
	const int cx = (std::min)(2, (std::max)(1, (int)std::floor(wx / cell) - gx0 - x0 + 1)), cy = (std::min)(2, (std::max)(1, (int)std::floor(wy / cell) - gy0 - y0 + 1));   // the point's own cell
	unsigned from = open & (1u << (cy * 4 + cx));
	if (!from)      // a cell with a wall in it: from the cells next to it that the point sees
		for (int j = cy - 1; j <= cy + 1; ++j)
			for (int i = cx - 1; i <= cx + 1; ++i) {
				const unsigned bit = 1u << (j * 4 + i);
				if (!(open & bit)) continue;
				const float dx = (gx0 + x0 - 1 + i + 0.5f) * cell - wx, dy = (gy0 + y0 - 1 + j + 0.5f) * cell - wy;
				const int n = (int)std::ceil((std::max)(std::fabs(dx), std::fabs(dy)) / f.cell);   // (one step per wall cell: no wall is stepped over)
				bool clear = true;
				for (int s = 1; s < n && clear; ++s) clear = f.maskAt((int)std::floor((wx + dx * s / n) / f.cell) - f.maskX, (int)std::floor((wy + dy * s / n) / f.cell) - f.maskY) == 0;
				if (clear) from |= bit;
			}
	return from ? gpuPatchFlood(from, open) : open;
}
// Cubic B-spline sample of a grid (W x H cells of `cell` pixels, first cell at gx0, gy0) at frame pixel (wx, wy); wall
// cells (a < 0) left out and the open ones' weights scaled up.
inline void gpuGridSample(const GpuFrame& f, const std::vector<float>& g, int W, int H, int gx0, int gy0, float cell, float wx, float wy, float o[4]) {
	const float u = wx / cell - gx0 - 0.5f, v = wy / cell - gy0 - 0.5f;
	const int x0 = (int)std::floor(u), y0 = (int)std::floor(v);
	float wxs[4], wys[4];
	gpuGiWeights(u - x0, wxs); gpuGiWeights(v - y0, wys);
	o[0] = o[1] = o[2] = o[3] = 0;
	float tw = 0;
	unsigned use = 0;                                 // the cells that count: no walls, and on the point's side of them
	for (int j = 0; j < 4; ++j)
		for (int i = 0; i < 4; ++i) {
			const int x = x0 - 1 + i, y = y0 - 1 + j;
			if (x >= 0 && y >= 0 && x < W && y < H && g[((size_t)y * W + x) * 4 + 3] >= 0) use |= 1u << (j * 4 + i);
		}
	use = gpuPatchSide(f, use, x0, y0, gx0, gy0, cell, wx, wy);
	for (int j = 0; j < 4; ++j)
		for (int i = 0; i < 4; ++i) {
			if (!(use >> (j * 4 + i) & 1)) continue;
			const float* c = &g[((size_t)(y0 - 1 + j) * W + (x0 - 1 + i)) * 4];
			const float w = wxs[i] * wys[j];
			tw += w;
			for (int m = 0; m < 4; ++m) o[m] += w * c[m];
		}
	if (tw <= 0.0001f) { o[0] = o[1] = o[2] = o[3] = 0; return; }
	for (int m = 0; m < 4; ++m) o[m] /= tw;
}
inline void gpuGiSample(const GpuFrame& f, const std::vector<float>& gi, float wx, float wy, float o[4]) {
	gpuGridSample(f, gi, f.giW, f.giH, f.giX, f.giY, f.giCell, wx, wy, o);
	if (o[3] <= kGiFloor) { o[0] = o[1] = o[2] = o[3] = 0; return; }
	const float k = (o[3] - kGiFloor) / (1 - kGiFloor) / o[3];
	for (int m = 0; m < 4; ++m) o[m] *= k;
}
// A per-pixel offset of -0.5..0.5 (interleaved gradient noise): added to the coverage where bounced light is, so its
// long dark gradients do not show the 8-bit steps of the output.
inline float gpuDither(int i, int j) {
	const float t = 0.06711056f * i + 0.00583715f * j;
	const float a = 52.9829189f * (t - std::floor(t));
	return a - std::floor(a) - 0.5f;
}

// ---- dithering (Engine::setDithering)
constexpr int kMaxDitherSteps = 32;
// The 4 x 4 pattern (Bayer): 16 levels between 0 and 1, spread evenly.
inline float gpuBayer(int x, int y) {
	const int ax = x & 1, ay = y & 1, bx = (x >> 1) & 1, by = (y >> 1) & 1;
	return (((ax ^ ay) << 3 | ay << 2 | (bx ^ by) << 1 | by) + 0.5f) / 16;
}
// Brightness t (0..1) as one of `steps` steps: the pattern decides which dots get the next higher one.
inline float gpuDitherStep(float t, int steps, int x, int y) { return std::floor(t * steps + gpuBayer(x, y)) / steps; }

// ---- area lights (the shader's AreaSeedPS / AreaStepPS / AreaBlurPS and the sampling in PSMain mirror these)
// A cell holds rgb = colour x area strength x brightness of the area light that reaches it furthest, a = walking distance
// still left (pixels; > 0 reached, 0 not, < 0 a wall).
// Seed of cell (x, y): a light with an area strength whose centre is in this cell starts there with its radius to walk.
inline void gpuAreaSeed(const GpuFrame& f, int x, int y, float o[4]) {
	const int gx = f.arX + x, gy = f.arY + y;
	o[0] = o[1] = o[2] = o[3] = 0;
	if ((!f.arOutside && gpuGridOutside(f, gx, gy, f.arCell)) || gpuGridSolid(f, gx, gy, f.arCell)) { o[3] = -1; return; }
	const std::uint32_t n = (std::uint32_t)(std::min)((size_t)kGpuMaxLights, f.lights.size());
	for (std::uint32_t q = 0; q < n; ++q) {
		const GpuLight& L = f.lights[q];
		if (L.spill <= 0) continue;
		if ((int)std::floor(L.x / f.arCell) != gx || (int)std::floor(L.y / f.arCell) != gy) continue;
		if (L.radius <= o[3]) continue;
		const float k = L.spill * (std::min)(1.0f, L.brightness);
		o[0] = ((L.color >> 16) & 0xFF) / 255.0f * k; o[1] = ((L.color >> 8) & 0xFF) / 255.0f * k; o[2] = (L.color & 0xFF) / 255.0f * k;
		o[3] = L.radius;
	}
}
// One step: each open cell takes the neighbour that leaves the most walking distance after the move (the move's length
// in pixels taken off), over the same 16 moves and wall rules as global illumination.
inline void gpuAreaStep(const GpuFrame& f, const std::vector<float>& in, std::vector<float>& out) {
	out = in;
	const int W = f.arW, H = f.arH;
	auto at = [&](int x, int y) { return &in[((size_t)y * W + x) * 4]; };
	auto open = [&](int x, int y) { return x >= 0 && y >= 0 && x < W && y < H && at(x, y)[3] >= 0; };
	static const int mv[16][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 }, { 1, 1 }, { 1, -1 }, { -1, 1 }, { -1, -1 },
	                               { 2, 1 }, { 2, -1 }, { -2, 1 }, { -2, -1 }, { 1, 2 }, { -1, 2 }, { 1, -2 }, { -1, -2 } };
	for (int y = 0; y < H; ++y)
		for (int x = 0; x < W; ++x) {
			const float* c = at(x, y);
			if (c[3] < 0) continue;
			float best[4] = { c[0], c[1], c[2], c[3] };
			for (int m = 0; m < 16; ++m) {
				const int dx = mv[m][0], dy = mv[m][1], nx = x + dx, ny = y + dy;
				if (nx < 0 || ny < 0 || nx >= W || ny >= H) continue;
				const float* nb = at(nx, ny);
				if (nb[3] <= 0) continue;
				float len = f.arCell;
				if (m >= 8) {
					const int sx = dx / (dx < 0 ? -dx : dx), sy = dy / (dy < 0 ? -dy : dy);
					const bool wide = dx == 2 || dx == -2;
					if (wide ? (!open(x + sx, y) || !open(x + sx, y + sy)) : (!open(x, y + sy) || !open(x + sx, y + sy))) continue;
					len = f.arCell * 2.23606798f;
				} else if (dx && dy) {
					if (!open(nx, y) && !open(x, ny)) continue;
					len = f.arCell * 1.41421356f;
				}
				const float left = nb[3] - len;
				if (left > best[3]) { best[0] = nb[0]; best[1] = nb[1]; best[2] = nb[2]; best[3] = left; }
			}
			float* o = &out[((size_t)y * W + x) * 4];
			o[0] = best[0]; o[1] = best[1]; o[2] = best[2]; o[3] = best[3];
		}
}
constexpr int kAreaBlurPasses = 2;
constexpr float kAreaRegionMargin = 256.0f;   // area lights fill this far beyond the window (scrolling shows no edge)
constexpr int kAreaBlock = 32;                 // area grids snap to blocks of this many cells (see Engine::gpuFrame)
inline void gpuReferenceArea(const GpuFrame& f, std::vector<float>& g) {
	g.clear();
	if (f.arW <= 0 || f.arH <= 0) return;
	g.assign((size_t)f.arW * f.arH * 4, 0.0f);
	for (int y = 0; y < f.arH; ++y) for (int x = 0; x < f.arW; ++x) gpuAreaSeed(f, x, y, &g[((size_t)y * f.arW + x) * 4]);
	std::vector<float> next;
	for (int s = 0; s < f.arSteps; ++s) { gpuAreaStep(f, g, next); g.swap(next); }
	for (int s = 0; s < kAreaBlurPasses; ++s) { gpuGridBlur(f.arW, f.arH, g, next); g.swap(next); }
}
// One cell of the area fill as shown: the fill, or while the cell fades, what it fades from blended into it. Walls are
// the fill's own (never blended: space that opened fades in from dark, not from wall); the light and the hiding cover
// blend.
inline float gpuRegionFadeK(float start, float inv, float now) { return inv > 0 ? std::min(1.0f, std::max(0.0f, (now - start) * inv)) : 1.0f; }
inline void gpuRegionCell(const GpuFrame& f, int x, int y, float c[4]) {
	const size_t i = ((size_t)y * f.arW + x) * 4;
	const std::vector<float>& R = *f.arRegion;
	for (int m = 0; m < 4; ++m) c[m] = R[i + m];
	if (!f.arFading || !f.arRegionFrom || !f.arRegionTime || c[3] < 0.5f) return;
	const std::vector<float>& P = *f.arRegionFrom;
	const size_t t = ((size_t)y * f.arW + x) * 2;
	const float k = gpuRegionFadeK((*f.arRegionTime)[t], (*f.arRegionTime)[t + 1], f.arNow);
	if (k >= 1) return;
	for (int m = 0; m < 3; ++m) c[m] = P[i + m] + (R[i + m] - P[i + m]) * k;
	c[3] = std::max(1.0f, P[i + 3] + (R[i + 3] - P[i + 3]) * k);
}
// Area lights: the fill at frame pixel (wx, wy) from arRegion, cubic over the open cells (walls left out).
// The 4 x 4 cells of the area fill a sample blends, and which of them count (gpuPatchSide).
inline unsigned gpuRegionPatch(const GpuFrame& f, int x0, int y0, float wx, float wy, float cells[16][4]) {
	unsigned use = 0;
	for (int k = 0; k < 16; ++k) {
		const int x = x0 - 1 + k % 4, y = y0 - 1 + k / 4;
		if (x < 0 || y < 0 || x >= f.arW || y >= f.arH) continue;
		gpuRegionCell(f, x, y, cells[k]);
		if (cells[k][3] >= 0.5f) use |= 1u << k;      // (else a wall cell)
	}
	return gpuPatchSide(f, use, x0, y0, f.arX, f.arY, f.arCell, wx, wy);
}
inline float gpuRegionValue(const GpuFrame& f, float wx, float wy, float rgb[3]) {
	rgb[0] = rgb[1] = rgb[2] = 1;
	if (!f.arRegion || f.arRegion->empty()) return 0;

	const float u = wx / f.arCell - f.arX - 0.5f, v = wy / f.arCell - f.arY - 0.5f;
	const int x0 = (int)std::floor(u), y0 = (int)std::floor(v);
	float wxs[4], wys[4];
	gpuGiWeights(u - x0, wxs); gpuGiWeights(v - y0, wys);
	float o[3] = { 0, 0, 0 }, tw = 0, cells[16][4];
	const unsigned use = gpuRegionPatch(f, x0, y0, wx, wy, cells);
	for (int j = 0; j < 4; ++j)
		for (int i = 0; i < 4; ++i) {
			if (!(use >> (j * 4 + i) & 1)) continue;
			const float* c = cells[j * 4 + i];
			const float w = wxs[i] * wys[j];
			tw += w; o[0] += w * c[0]; o[1] += w * c[1]; o[2] += w * c[2];
		}
	if (tw <= 0.0001f) return 0;
	const float m = (std::max)(o[0], (std::max)(o[1], o[2])) / tw;
	if (m <= 0) return 0;
	rgb[0] = o[0] / tw / m; rgb[1] = o[1] / tw / m; rgb[2] = o[2] / tw / m;
	return (std::min)(1.0f, m);
}
// How much of frame pixel (wx, wy) is inside a fill that hides the light outside it (0..1): cubic over the open cells,
// walls left out (none: the answer where there are only walls).
inline float gpuRegionCover(const GpuFrame& f, float wx, float wy, float none = 0.0f) {
	if (!f.arRegion || f.arRegion->empty()) return 1;

	const float u = wx / f.arCell - f.arX - 0.5f, v = wy / f.arCell - f.arY - 0.5f;
	const int x0 = (int)std::floor(u), y0 = (int)std::floor(v);
	float wxs[4], wys[4];
	gpuGiWeights(u - x0, wxs); gpuGiWeights(v - y0, wys);
	float o = 0, tw = 0, cells[16][4];
	const unsigned use = gpuRegionPatch(f, x0, y0, wx, wy, cells);
	for (int j = 0; j < 4; ++j)
		for (int i = 0; i < 4; ++i) {
			if (!(use >> (j * 4 + i) & 1)) continue;
			const float a = cells[j * 4 + i][3];
			const float w = wxs[i] * wys[j];
			tw += w; o += w * (a - 1) / 254.0f;
		}
	return tw > 0.0001f ? (std::min)(1.0f, (std::max)(0.0f, o / tw)) : none;
}
// Where a light's way from (lx, ly) towards the wall point (wx, wy), dist away, goes into the wall (hit: where its shadow ray
// ends): the last point before it. The light in that wall is hidden or not as it is there: a wall can have the lit room on
// one side and a hidden one on the other, and each light belongs to the side it comes from.
inline void gpuWallEntry(float lx, float ly, float wx, float wy, float dist, float hit, float cell, float& ex, float& ey) {
	const float t = dist > 0 ? (std::max)(0.0f, (std::min)(hit, dist) - cell * 0.5f) / dist : 0.0f;
	ex = lx + (wx - lx) * t; ey = ly + (wy - ly) * t;
}
// How much of light L is seen in the wall at (wx, wy) with an area light that hides the light outside its fill. here: the
// wall's own answer (gpuReferenceShade), for a light without shadows. Where only walls are round the way into the wall
// (inside the object the light is on, which casts shadows): as much as the light itself is inside the fill.
inline float gpuLightCover(const GpuFrame& f, const GpuLight& L, float wx, float wy, float here) {
	if (L.rays <= 0) return here;
	const float dx = wx - L.x, dy = wy - L.y, kPi = 3.14159265358979f;
	const float fpos = (std::atan2(dy, dx) + kPi) * L.rays / (2 * kPi), k0 = std::floor(fpos);
	float ex, ey;
	gpuWallEntry(L.x, L.y, wx, wy, std::sqrt(dx * dx + dy * dy), (std::min)(gpuRayAt(L.hits, L.rays, k0), gpuRayAt(L.hits, L.rays, k0 + 1)), f.cell, ex, ey);
	return gpuRegionCover(f, ex, ey, L.inFill);
}
// The fill at frame pixel (wx, wy): brightness (0..1) and colour; it fades out over the last arFade pixels of walking.
inline float gpuAreaValue(const GpuFrame& f, const std::vector<float>& g, float wx, float wy, float rgb[3]) {
	float s[4]; gpuGridSample(f, g, f.arW, f.arH, f.arX, f.arY, f.arCell, wx, wy, s);
	rgb[0] = rgb[1] = rgb[2] = 1;
	const float m = (std::max)(s[0], (std::max)(s[1], s[2]));
	if (s[3] <= 0 || m <= 0) return 0;
	rgb[0] = s[0] / m; rgb[1] = s[1] / m; rgb[2] = s[2] / m;
	return m * (std::min)(1.0f, s[3] / f.arFade);
}

// Light in the air (haze, dust, lens flares): h (0..1) of a colour lets 1 - h x colour of what is behind it through and adds
// h x colour ("screen"), per colour channel. through[] is what is left: many of them brighten smoothly, in any order.
inline void gpuAddAir(float h, const float rgb[3], float through[3]) {
	for (int c = 0; c < 3; ++c) through[c] *= 1 - (std::min)(1.0f, h * rgb[c]);
}

// Haze streaks and dust particles (per light, Direct3D 11 only). Their values are worked out once a frame on the processor
// (Engine::gpuFrame, in double precision so that a long run does not lose the time) and handed to the card as 16 floats
// per light (GpuLight::fx; the shader's gFx): [0] streaks 0..1 (0 without haze), [1] dust brightness 0..1 (0 = no dust),
// [2], [3] dust size min / max in pixels, [4..9] the three dust layers' drift (x, y in pixels, wrapped at 64 cells),
// [10] dust cell size G in pixels (one particle per cell per layer), [11] streak time (0..64), [12..14] the layers'
// wobble angles (radians), [15] wobble reach in pixels.
constexpr int kFxWrap = 64;   // dust cells and streak time repeat after this many (the drift wraps there unseen)
inline std::uint32_t fxHash(std::uint32_t a, std::uint32_t b, std::uint32_t c) {
	std::uint32_t x = (a * 73856093u) ^ (b * 19349663u) ^ (c * 83492791u);
	x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16;
	return x;
}
inline std::uint32_t fxMix(std::uint32_t x) { x ^= x >> 15; x *= 0x2c1b3c6du; x ^= x >> 12; x *= 0x297a2d39u; x ^= x >> 15; return x; }
// smooth value noise along the angle (n cells round the circle) and over time (kFxWrap steps), 0..1
inline float fxNoise(float u, float t, int n) {
	const float fu0 = std::floor(u), ft0 = std::floor(t);
	const int i0 = (int)fu0, t0 = (int)ft0;
	float fu = u - fu0, ft = t - ft0;
	fu = fu * fu * (3 - 2 * fu); ft = ft * ft * (3 - 2 * ft);
	auto h = [&](int i, int k) { return (float)(fxHash((std::uint32_t)(((i % n) + n) % n), (std::uint32_t)(((k % kFxWrap) + kFxWrap) % kFxWrap), (std::uint32_t)n) & 0xFFFFu) / 65535.0f; };
	const float a = h(i0, t0) + (h(i0 + 1, t0) - h(i0, t0)) * fu, b = h(i0, t0 + 1) + (h(i0 + 1, t0 + 1) - h(i0, t0 + 1)) * fu;
	return a + (b - a) * ft;
}
// Haze streaks: the haze at (wx, wy) is multiplied by this (rays of thicker and thinner air round the light, drifting).
inline float gpuStreaks(const GpuLight& L, float wx, float wy) {
	const float s = L.fx[0];
	if (s <= 0) return 1;
	const float u = (std::atan2(wy - L.y, wx - L.x) / 6.2831853f + 0.5f) * 128.0f, t = L.fx[11];
	const float p = (fxNoise(u, t, 128) + 0.5f * fxNoise(u * 2, t, 256)) / 1.5f;
	return (std::max)(0.0f, 1 + s * (2 * p - 1) * 1.5f);
}
// Dust: how much of the light's dust is at (wx, wy), 0..1 (times the light's value there and its brightness = its veil).
inline float gpuDust(const GpuLight& L, float wx, float wy, float pixel) {
	if (L.fx[1] <= 0) return 0;
	const float G = L.fx[10], amp = L.fx[15];
	float d = 0;
	for (int k = 0; k < 3; ++k) {
		const float qx = wx - L.fx[4 + 2 * k], qy = wy - L.fx[5 + 2 * k];
		const int cx = (int)std::floor(qx / G), cy = (int)std::floor(qy / G);
		for (int ny = -1; ny <= 1; ++ny)
			for (int nx = -1; nx <= 1; ++nx) {
				const int x = cx + nx, y = cy + ny;
				const std::uint32_t h1 = fxHash((std::uint32_t)(((x % kFxWrap) + kFxWrap) % kFxWrap), (std::uint32_t)(((y % kFxWrap) + kFxWrap) % kFxWrap), (std::uint32_t)(k + 1));
				const std::uint32_t h2 = fxMix(h1);
				const float r0 = (float)(h1 & 0xFFFFu) / 65536.0f, r1 = (float)(h1 >> 16) / 65536.0f;
				const float r2 = (float)(h2 & 0xFFu) / 256.0f, r3 = (float)((h2 >> 8) & 0xFFu) / 256.0f;
				const float r4 = (float)((h2 >> 16) & 0xFFu) / 255.0f, r5 = (float)(h2 >> 24) / 255.0f;
				const float px = (x + 0.15f + 0.7f * r0) * G + amp * std::sin(L.fx[12 + k] + 6.2831853f * r2);
				const float py = (y + 0.15f + 0.7f * r1) * G + amp * std::cos(L.fx[12 + k] + 6.2831853f * r3);
				const float r = 0.5f * (L.fx[2] + (L.fx[3] - L.fx[2]) * r4), re = (std::max)(r, 0.75f * pixel);
				const float dist = std::sqrt((qx - px) * (qx - px) + (qy - py) * (qy - py));
				const float a = (std::min)(1.0f, (std::max)(0.0f, (re - dist) / pixel + 0.5f));
				d += a * (r * r) / (re * re) * (0.4f + 0.6f * r5);
			}
	}
	return (std::min)(1.0f, d);
}

// The pixel shader, in C++: lightmap pixel (i, j) as ARGB (alpha = coverage). Mirrors Engine::computeLight and the colour
// composition in Engine::render, in floating point.
// With tiles (as the shader uses them) only the tile's lights are visited; without, every light.
// Lens flares at frame pixel (wx, wy) (shaders/lumen_gpu.hlsl Flares mirrors it): light in the air (gpuAddAir)
// over everything, as a lens adds it. Each: a glow and a faint ring round the light, a star of thin
// rays (constant width, fading out to the glare's size), and five ghosts along the line from the light through the
// middle of the view, tinted and sized by fixed factors, a little brighter at their rims.
constexpr int kFlareGhosts = 5;
inline void gpuFlareGhost(int k, float& t, float& size, float& amp, float tint[3]) {
	static const float T[kFlareGhosts] = { 0.45f, 0.75f, 1.2f, 1.55f, 2.0f }, Z[kFlareGhosts] = { 0.22f, 0.10f, 0.32f, 0.16f, 0.45f },
	                   A[kFlareGhosts] = { 0.30f, 0.45f, 0.20f, 0.35f, 0.12f };
	static const float C[kFlareGhosts][3] = { { 1, 0.8f, 0.55f }, { 0.55f, 1, 0.7f }, { 0.6f, 0.7f, 1 }, { 1, 0.55f, 0.8f }, { 0.75f, 0.8f, 1 } };
	t = T[k]; size = Z[k]; amp = A[k]; tint[0] = C[k][0]; tint[1] = C[k][1]; tint[2] = C[k][2];
}
inline void gpuFlare(const GpuFrame& f, float wx, float wy, float through[3]) {
	const float kPi = 3.14159265358979f;
	for (const GpuFlare& q : f.flares) {
		const float S = q.size, A = q.strength;
		const std::uint32_t col = f.tint ? q.color : 0xFFFFFF;
		const float rgb[3] = { ((col >> 16) & 0xFF) / 255.0f, ((col >> 8) & 0xFF) / 255.0f, (col & 0xFF) / 255.0f };
		const float dx = wx - q.x, dy = wy - q.y, r = std::sqrt(dx * dx + dy * dy);
		float v = 0;
		if (r < 1.5f * S) {
			const float g = r / (0.18f * S), ring = (r - 0.75f * S) / (0.04f * S);
			v = 0.9f * std::exp(-g * g) + 0.12f * std::exp(-ring * ring);
			if (q.points > 0 && r < S) {   // the star: distance (pixels) to the nearest of its rays
				const float a = std::atan2(-dy, dx) - q.rotation;
				const float n = (float)q.points, k = a * n / (2 * kPi), fr = k - std::floor(k + 0.5f);
				const float across = std::fabs(fr) * 2 * kPi / n * r, w = 0.012f * S + 0.75f, e = across / w, fade = 1 - r / S;
				v += 0.7f * std::exp(-e * e) * fade * fade;
			}
		}
		if (v > 0) gpuAddAir(A * v, rgb, through);
		const float lx = f.viewCX - q.x, ly = f.viewCY - q.y;
		for (int k = 0; k < kFlareGhosts; ++k) {
			float t, z, amp, tint[3];
			gpuFlareGhost(k, t, z, amp, tint);
			const float gs = S * z, ex = wx - (q.x + lx * t), ey = wy - (q.y + ly * t), d = std::sqrt(ex * ex + ey * ey) / gs;
			if (d >= 1) continue;
			const float edge = (std::min)(1.0f, (1 - d) / 0.15f);      // soft rim
			const float h = A * amp * edge * edge * (3 - 2 * edge) * (0.55f + 0.45f * d * d);
			const float c[3] = { rgb[0] * tint[0], rgb[1] * tint[1], rgb[2] * tint[2] };
			gpuAddAir(h, f.tint ? c : rgb, through);
		}
	}
}

// What one lightmap pixel does to the picture below it, per colour channel: picture x mul + add. mul: the light that falls
// there, the ambient light and every light added up in their colours (white light at most 1: the picture as drawn; see
// gpuExpose), dimmed by the light in the air in front of it; add: that light in the air. dark: 0 (lit) to 1 (dark)
// whatever the colours are.
struct GpuShade { float mul[3], add[3], dark; };
// Light brighter than the picture as drawn: as bright as if each colour channel stopped at 1, but in the light's own
// colour. (Stopping each channel alone turned an orange lamp white in its middle, with a pink ring, where there was some
// ambient light, and coloured lights did not show at all in daylight.) One channel can so go over 1, at most to 2.
inline void gpuExpose(float t[3]) {
	static const float W[3] = { 0.3f, 0.6f, 0.1f };      // how bright each channel looks
	float all = 0, kept = 0;
	for (int c = 0; c < 3; ++c) { all += W[c] * t[c]; kept += W[c] * (std::min)(1.0f, t[c]); }
	if (all > kept) for (int c = 0; c < 3; ++c) t[c] = (std::min)(2.0f, t[c] * kept / all);
}
inline GpuShade gpuReferenceShade(const GpuFrame& f, int i, int j, const GpuTiles* tiles = nullptr, const std::vector<float>* gi = nullptr,
                                  const std::vector<float>* area = nullptr) {
	const float wx = f.originX + (i + 0.5f) * f.pixel, wy = f.originY + (j + 0.5f) * f.pixel;
	float lit = 0, sum[3] = { 0, 0, 0 }, through[3] = { 1, 1, 1 };   // brightness, light per colour channel, see gpuAddAir
	const float white[3] = { 1, 1, 1 };
	auto add = [&](float v, const float rgb[3]) {      // one light's brightness and colour
		lit += v;
		for (int c = 0; c < 3; ++c) sum[c] += v * (f.tint ? rgb[c] : 1.0f);
	};
	const bool wall = gpuInAnyWall(f, wx, wy), inside = f.depthSteps > 0 && wall;
	if (inside && !f.depthRef) f.depthRef = gpuReferenceDepth(f);
	const float cd = f.cell * f.depthScale, smooth = inside ? gpuDepthSmooth(f, wx, wy) : -1.0f;
	auto nearestAt = [&](float ax, float ay, int k, int& dx, int& dy) {   // (from the walls' depth map)
		const int x = (int)std::floor(ax / cd) - f.depthX, y = (int)std::floor(ay / cd) - f.depthY;
		if (!inside || x < 0 || y < 0 || x >= f.depthW || y >= f.depthH) return false;
		const int v = f.depthRef->open[((size_t)y * f.depthW + x) * 4 + k];
		dx = v & 0xFF; dy = v >> 8;
		return v != kDepthNone;
	};
	auto nearest = [&](int k, int& dx, int& dy) { return nearestAt(wx, wy, k, dx, dy); };
	auto fillAt = [&](float px, float py, float c[3]) {   // light spill and area light, the brighter one's colour
		float c1[3] = { 1, 1, 1 }, c2[3] = { 1, 1, 1 };
		const float v1 = area && !area->empty() ? gpuAreaValue(f, *area, px, py, c1) : 0.0f, v2 = gpuRegionValue(f, px, py, c2);
		const float* cc = v1 >= v2 ? c1 : c2;
		c[0] = cc[0]; c[1] = cc[1]; c[2] = cc[2];
		return (std::min)(1.0f, v1 + v2);
	};
	// An area light may hide the light outside its fill. In open space everything there is scaled by how far it is inside (see
	// below). In a wall each light is, by the place it comes into the wall from; cover: the open space nearest to it.
	const bool hideInWall = f.arHide && wall;
	float cover = hideInWall ? gpuRegionCover(f, wx, wy) : 1.0f;
	if ((area && !area->empty()) || (f.arRegion && !f.arRegion->empty())) {   // area lights: their fill, added like one more light, in its colour
		float rgb[3] = { 1, 1, 1 }, v = 0;
		if (!wall) v = fillAt(wx, wy, rgb);
		else gpuFromOpenSpace(cd, wx, wy, f.arDepth, f.arDepthFade, smooth, nearest, [&](float px, float py, float k) {
			const float in = hideInWall ? gpuRegionCover(f, px, py) : 1.0f;
			float c[3]; const float t = fillAt(px, py, c) * k * in;
			if (t > v) { v = t; rgb[0] = c[0]; rgb[1] = c[1]; rgb[2] = c[2]; }
			cover = (std::max)(cover, in);
		});
		if (v > 0) add(v, rgb);
	}
	std::uint32_t first = 0, count = (std::uint32_t)(std::min)((size_t)kGpuMaxLights, f.lights.size());
	if (tiles) { const size_t ti = (size_t)(j / kGpuTile) * tiles->tilesX + (i / kGpuTile); first = tiles->ranges[ti * 2]; count = tiles->ranges[ti * 2 + 1]; }
	for (std::uint32_t q = 0; q < count; ++q) {
		const GpuLight& L = f.lights[tiles ? tiles->indices[first + q] : q];
		float rgb[3];
		float v = gpuLightValue(f, L, wx, wy, rgb);
		if (v > 0 && wall && L.wallsOnly && gpuWallStops(f, L, wx, wy)) {   // a light behind the walls: only their edges facing it
			v *= gpuEdgeRim([&](float x, float y, float fade, const auto& at) {
				gpuFromOpenSpace(cd, x, y, L.edge, fade, x == wx && y == wy ? smooth : -1.0f, [&](int k, int& dx, int& dy) { return nearestAt(x, y, k, dx, dy); }, at);
			}, [&](float x, float y, float px, float py) {
				return (hideInWall ? gpuRegionCover(f, px, py) : 1.0f) * gpuEdgeLit([&](float ax, float ay) { return gpuSolidNear(f, ax, ay); }, f.cell, x, y, px, py, L.x, L.y);
			}, wx, wy, L.edge, L.edgeFade);
		} else if (v > 0 && hideInWall) v *= gpuLightCover(f, L, wx, wy, cover);
		if (v <= 0) continue;
		add(v, rgb);
		if (L.haze > 0) gpuAddAir(L.haze * v * gpuStreaks(L, wx, wy), f.tint ? rgb : white, through);              // haze: lit parts only
		if (L.fx[1] > 0) gpuAddAir(L.fx[1] * v * gpuDust(L, wx, wy, f.pixel), f.tint ? rgb : white, through);      // dust: lit specks
	}
	bool giHere = false;
	if (gi && !gi->empty() && f.giStrength > 0) {   // bounced light: added like one more light, in its colour
		float s4[4] = { 0, 0, 0, 0 };
		if (!wall) gpuGiSample(f, *gi, wx, wy, s4);
		else gpuFromOpenSpace(cd, wx, wy, f.giDepth, f.giDepthFade, smooth, nearest, [&](float px, float py, float k) {
			float t4[4]; gpuGiSample(f, *gi, px, py, t4);
			if (hideInWall) k *= gpuRegionCover(f, px, py);
			if (t4[3] * k > s4[3]) for (int c = 0; c < 4; ++c) s4[c] = t4[c] * k;
		});
		if (s4[3] > 0) {
			const float rgb[3] = { s4[0] / s4[3], s4[1] / s4[3], s4[2] / s4[3] };
			add((std::min)(1.0f, f.giStrength * s4[3]), rgb);
			giHere = true;
		}
	}
	if (f.arHide && !wall) {   // an area light hides the light outside its fill: everything lit is scaled by how far it is inside
		const float k = gpuRegionCover(f, wx, wy);
		lit *= k;
		for (int c = 0; c < 3; ++c) { sum[c] *= k; through[c] = 1 - (1 - through[c]) * k; }
	}
	if (!f.flares.empty()) gpuFlare(f, wx, wy, through);   // lens flares: over everything (hidden lights have none)
	if (f.ditherSteps > 0) {   // the light between the darkness and fully lit in steps, colours as they are; the same for haze and flares
		const int px = (int)std::floor(wx / f.pixel), py = (int)std::floor(wy / f.pixel);
		const float room = 1 - f.ambient;
		if (room > 0 && lit > 0) {
			const float t = (std::min)(1.0f, lit / room), k = gpuDitherStep(t, f.ditherSteps, px, py) / t;
			lit *= k;
			for (int c = 0; c < 3; ++c) sum[c] *= k;
		}
		const float t = 1 - (std::min)((std::min)(through[0], through[1]), through[2]);
		if (t > 0) {
			const float k = gpuDitherStep(t, f.ditherSteps, px, py) / t;
			for (int c = 0; c < 3; ++c) through[c] = 1 - (1 - through[c]) * k;
		}
	}
	GpuShade o;
	o.dark = 1 - (std::min)(1.0f, f.ambient + lit);
	// Dither against banding in the soft bounced light, only where something is drawn (none where the scene shows as it is).
	const float grain = giHere && f.ditherSteps <= 0 && o.dark > 2 / 255.0f ? gpuDither(i, j) / 255.0f : 0.0f;
	for (int c = 0; c < 3; ++c) sum[c] += f.ambient * ((f.ambientColor >> (16 - 8 * c)) & 0xFF) / 255.0f;   // the ambient light
	gpuExpose(sum);
	for (int c = 0; c < 3; ++c) {
		o.mul[c] = (std::max)(0.0f, sum[c] - grain) * through[c];
		o.add[c] = 1 - through[c];
	}
	return o;
}
// The same as one number, for tests and Engine::darknessAtWorld: 0xAARRGGBB, RGB = how white graphics come out, AA = how
// dark it is (0 = lit, 255 = dark), haze and flares counted as covering what is behind them.
inline std::uint32_t gpuReferencePixel(const GpuFrame& f, int i, int j, const GpuTiles* tiles = nullptr, const std::vector<float>* gi = nullptr,
                                       const std::vector<float>* area = nullptr) {
	const GpuShade s = gpuReferenceShade(f, i, j, tiles, gi, area);
	auto q = [](float x) { return (std::uint32_t)(std::min)(255.0f, (std::max)(0.0f, x * 255.0f + 0.5f)); };
	const float air = (std::max)((std::max)(s.add[0], s.add[1]), s.add[2]);
	return (q(s.dark + air - s.dark * air) << 24) | (q(s.mul[0] + s.add[0]) << 16) | (q(s.mul[1] + s.add[1]) << 8) | q(s.mul[2] + s.add[2]);
}

} // namespace lumen

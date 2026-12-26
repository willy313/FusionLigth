// Bloom worked out on the processor, step by step as shaders/lumen_bloom.hlsl and extension/lumen_bloom_d3d11.inl do it.
// Only for tests.
#pragma once
#include "lumen_gpu.hpp"   // (core/)
#include <algorithm>
#include <cmath>
#include <vector>

struct BloomPicture {
	int w = 0, h = 0; std::vector<float> c;   // rgb, 0..1
	BloomPicture(int W = 0, int H = 0) : w(W), h(H), c((size_t)W * H * 3) {}
	float* at(int x, int y) { return &c[((size_t)y * w + x) * 3]; }
	const float* at(int x, int y) const { return &c[((size_t)y * w + x) * 3]; }
	void sample(float u, float v, float o[3]) const {   // linear, the edge pixels carry on
		const float x = u * w - 0.5f, y = v * h - 0.5f;
		const int x0 = (int)std::floor(x), y0 = (int)std::floor(y);
		const float fx = x - x0, fy = y - y0;
		auto p = [&](int i, int j) { return at((std::min)(w - 1, (std::max)(0, i)), (std::min)(h - 1, (std::max)(0, j))); };
		const float *a = p(x0, y0), *b = p(x0 + 1, y0), *d = p(x0, y0 + 1), *e = p(x0 + 1, y0 + 1);
		for (int k = 0; k < 3; ++k) o[k] = (a[k] * (1 - fx) + b[k] * fx) * (1 - fy) + (d[k] * (1 - fx) + e[k] * fx) * fy;
	}
	void tent(float u, float v, float o[3]) const {
		static const int kw[3] = { 1, 2, 1 };
		o[0] = o[1] = o[2] = 0;
		for (int j = -1; j <= 1; ++j) for (int i = -1; i <= 1; ++i) {
			float s[3]; sample(u + (float)i / w, v + (float)j / h, s);
			for (int k = 0; k < 3; ++k) o[k] += s[k] * kw[i + 1] * kw[j + 1] / 16;
		}
	}
};

inline BloomPicture bloomReference(const BloomPicture& in, const lumen::GpuBloom& b) {
	float weights[lumen::kGpuBloomLevels];
	int n = lumen::gpuBloomWeights(b.size * in.w / b.winW, weights);
	std::vector<BloomPicture> down;
	for (int k = 0, w = in.w, h = in.h; k < n; ++k) {
		w = (w + 1) / 2; h = (h + 1) / 2;
		if (k && (w < 2 || h < 2)) break;
		const BloomPicture& s = k ? down[(size_t)k - 1] : in;
		BloomPicture o(w, h);
		for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x)
			for (int t = 0; t < 4; ++t) {
				float c[3]; s.sample((x + 0.5f) / w + ((t & 1) ? 1.0f : -1.0f) / s.w, (y + 0.5f) / h + ((t & 2) ? 1.0f : -1.0f) / s.h, c);
				const float keep = k ? 1.0f : lumen::gpuBloomKeep((std::max)(c[0], (std::max)(c[1], c[2])), b.from);
				for (int i = 0; i < 3; ++i) o.at(x, y)[i] += c[i] * keep / 4;
			}
		down.push_back(o);
	}
	n = (int)down.size();
	BloomPicture sum = down[(size_t)n - 1];
	for (int k = n - 2; k >= 0; --k) {
		BloomPicture o(down[k].w, down[k].h);
		for (int y = 0; y < o.h; ++y) for (int x = 0; x < o.w; ++x) {
			float t[3]; sum.tent((x + 0.5f) / o.w, (y + 0.5f) / o.h, t);
			for (int i = 0; i < 3; ++i) o.at(x, y)[i] = down[k].at(x, y)[i] * weights[k] + t[i] * (k == n - 2 ? weights[k + 1] : 1.0f);
		}
		sum = o;
	}
	BloomPicture out = in;
	for (int y = 0; y < in.h; ++y) for (int x = 0; x < in.w; ++x) {
		float u = (x + 0.5f) / in.w, v = (y + 0.5f) / in.h, g[3];
		int dx = 0, dy = 0;
		if (b.ditherSteps > 0) {
			dx = (int)std::floor((u * b.winW + b.camX) / b.pattern); dy = (int)std::floor((v * b.winH + b.camY) / b.pattern);
			u = ((dx + 0.5f) * b.pattern - b.camX) / b.winW; v = ((dy + 0.5f) * b.pattern - b.camY) / b.winH;
		}
		sum.tent(u, v, g);
		for (float& q : g) q = (std::min)(1.0f, q * b.strength);
		const float m = (std::max)(g[0], (std::max)(g[1], g[2]));
		const float keep = b.ditherSteps > 0 && m > 0 ? lumen::gpuDitherStep(m, b.ditherSteps, dx, dy) / m : 1.0f;
		for (int i = 0; i < 3; ++i) { float& p = out.at(x, y)[i]; p += g[i] * keep * (1 - p); }
	}
	return out;
}

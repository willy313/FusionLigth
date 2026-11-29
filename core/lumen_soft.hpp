// Lumen: drawing in Fusion's Standard (software) display mode by blending the lightmap into the frame's pixels directly.
//
// In Standard mode Fusion keeps the finished picture between frames and redraws only the zones that changed, but it calls
// Lumen's draw routine on every frame. Darkening the kept picture again would pile the darkness up, and asking for a full
// redraw every frame is slow. So the compositor keeps its own copy of the scene without Lumen (`clean`) and of what it
// wrote (`last`): a frame pixel that still equals what Lumen wrote was not touched by Fusion, so its clean value is still
// the stored one; any other value was drawn by Fusion since and is the new clean value. Scrolling shifts both copies by the
// camera movement first, so it works whether Fusion redraws the window or moves the old picture.
// No Fusion types here.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <vector>

namespace lumen {

struct SoftTarget {
	std::uint8_t* row0 = nullptr;   // the window's top row in memory
	int pitch = 0;                  // bytes from one row to the next one down (negative for bottom-up buffers)
	int bpp = 3;                    // bytes per pixel: 3 or 4
	int r = 2, g = 1, b = 0;        // byte offsets of the colour channels in a pixel
	int width = 0, height = 0;
};

struct SoftLightmap {
	const std::uint32_t* px = nullptr;   // ARGB, alpha = darkness coverage, rgb = its colour
	int width = 0, height = 0, stride = 0;
	int offX = 0, offY = 0;              // frame pixels from the lightmap's top-left corner to the window's
	int divisor = 1;                     // frame pixels per lightmap pixel
};

class SoftCompositor {
public:
	// Forget everything: the next compose takes the frame as it is as the clean scene (use when Fusion just redrew it all).
	void reset() { valid_ = false; }
	bool valid() const { return valid_; }
	long changedPixels() const { return changed_; }
	long restoredPixels() const { return restored_; }   // of the changed ones: back to the stored clean value
	// Per window row: the columns whose output changed in the last compose ([x0, x1), x1 = 0 when none), for screen updates.
	const std::vector<int>& dirtyX0() const { return dx0_; }
	const std::vector<int>& dirtyX1() const { return dx1_; }

	// camX/camY: the camera now (frame pixels). lightmapSame: the lightmap and its placement are exactly those of the last
	// compose, so pixels Fusion did not touch keep what was written (they are only checked). parallel(count, fn(begin, end))
	// runs fn over row ranges, possibly on threads.
	void compose(const SoftTarget& t, const SoftLightmap& m, int camX, int camY, bool lightmapSame,
		const std::function<void(int, const std::function<void(int, int)>&)>& parallel) {
		const int w = t.width, h = t.height, bpp = t.bpp;
		const size_t rowBytes = (size_t)w * bpp;
		if (!valid_ || w != w_ || h != h_ || bpp != bpp_) {
			w_ = w; h_ = h; bpp_ = bpp;
			clean_.assign(rowBytes * h, 0);
			last_.assign(rowBytes * h, 0);
			known_.assign((size_t)w * h, 0);                 // all unknown: the frame as it is is the clean scene
			rowKnown_.assign((size_t)h, 0);
			lightmapSame = false;
		} else if (camX != camX_ || camY != camY_) {
			shift(camX - camX_, camY - camY_);
			lightmapSame = false;
		}
		camX_ = camX; camY_ = camY;
		valid_ = true;
		std::vector<long> changedPerRow((size_t)h, 0), restoredPerRow((size_t)h, 0);
		dx0_.assign((size_t)h, 0); dx1_.assign((size_t)h, 0);
		col_.resize((size_t)w);
		for (int x = 0; x < w; ++x) col_[(size_t)x] = (std::max)(0, (std::min)(m.width - 1, (x + m.offX) / m.divisor));
		// the lightmap colour bytes in the frame's channel order
		const int sr = 16 - 8 * 0, sg = 8, sb = 0;
		int shiftOf[4] = { 0, 0, 0, 0 };
		shiftOf[t.r] = sr; shiftOf[t.g] = sg; shiftOf[t.b] = sb;
		const bool same = lightmapSame;
		parallel(h, [&](int y0, int y1) {
			for (int y = y0; y < y1; ++y) {
				std::uint8_t* f = t.row0 + (std::ptrdiff_t)t.pitch * y;
				std::uint8_t* c = &clean_[rowBytes * y];
				std::uint8_t* l = &last_[rowBytes * y];
				std::uint8_t* k = &known_[(size_t)w * y];
				const int my = (std::max)(0, (std::min)(m.height - 1, (y + m.offY) / m.divisor));
				const std::uint32_t* lm = m.px + (size_t)my * m.stride;
				long changed = 0;
				if (same) {
					// Only pixels Fusion drew since: everything else already shows the right result.
					if (rowKnown_[(size_t)y] && std::memcmp(f, l, rowBytes) == 0) { changedPerRow[(size_t)y] = 0; continue; }
					for (int x = 0; x < w; ++x) {
						std::uint8_t* fp = f + (size_t)x * bpp; std::uint8_t* lp = l + (size_t)x * bpp;
						if (k[x] && fp[0] == lp[0] && fp[1] == lp[1] && fp[2] == lp[2]) continue;
						std::uint8_t* cp = c + (size_t)x * bpp;
						if (k[x] && fp[0] == cp[0] && fp[1] == cp[1] && fp[2] == cp[2]) ++restoredPerRow[(size_t)y];
						cp[0] = fp[0]; cp[1] = fp[1]; cp[2] = fp[2]; k[x] = 1; ++changed;
						const std::uint32_t v = lm[col_[(size_t)x]], a = v >> 24, ia = 255 - a;
						bool diff = false;
						for (int i = 0; i < 3; ++i) {
							const std::uint32_t z = cp[i] * ia + ((v >> shiftOf[i]) & 0xFF) * a + 128;
							const std::uint8_t o = (std::uint8_t)((z + (z >> 8)) >> 8);
							diff |= o != lp[i];
							fp[i] = lp[i] = o;
						}
						if (diff) { if (dx1_[(size_t)y] == 0) dx0_[(size_t)y] = x; dx1_[(size_t)y] = x + 1; }
					}
					changedPerRow[(size_t)y] = changed;
					rowKnown_[(size_t)y] = 1;
					continue;
				}
				changed = bpp == 3 ? blendRow<3>(f, c, l, k, lm, col_.data(), shiftOf, w, dx0_[(size_t)y], dx1_[(size_t)y], restoredPerRow[(size_t)y])
				                   : blendRow<4>(f, c, l, k, lm, col_.data(), shiftOf, w, dx0_[(size_t)y], dx1_[(size_t)y], restoredPerRow[(size_t)y]);
				changedPerRow[(size_t)y] = changed;
				rowKnown_[(size_t)y] = 1;
			}
		});
		changed_ = 0; restored_ = 0;
		for (long n : changedPerRow) changed_ += n;
		for (long n : restoredPerRow) restored_ += n;
	}

private:
	template <int BPP>
	static long blendRow(std::uint8_t* f, std::uint8_t* c, std::uint8_t* l, std::uint8_t* k, const std::uint32_t* lm,
		const int* col, const int* sh, int w, int& dx0, int& dx1, long& restored) {
		long changed = 0;
		const int s0 = sh[0], s1 = sh[1], s2 = sh[2];
		int lastCol = -1;
		std::uint32_t i = 0, k0 = 0, k1 = 0, k2 = 0;
		for (int x = 0; x < w; ++x, f += BPP, c += BPP, l += BPP) {
			const int cx = col[x];
			if (cx != lastCol) {                         // a new lightmap pixel (they repeat divisor times)
				lastCol = cx;
				const std::uint32_t v = lm[cx], a = v >> 24;
				i = 255 - a; k0 = ((v >> s0) & 0xFF) * a + 128; k1 = ((v >> s1) & 0xFF) * a + 128; k2 = ((v >> s2) & 0xFF) * a + 128;
			}
			const std::uint32_t f0 = f[0], f1 = f[1], f2 = f[2];
			std::uint32_t c0, c1, c2;
			if (k[x] && f0 == l[0] && f1 == l[1] && f2 == l[2]) { c0 = c[0]; c1 = c[1]; c2 = c[2]; }
			else { if (k[x] && f0 == c[0] && f1 == c[1] && f2 == c[2]) ++restored; c0 = f0; c1 = f1; c2 = f2; c[0] = (std::uint8_t)f0; c[1] = (std::uint8_t)f1; c[2] = (std::uint8_t)f2; k[x] = 1; ++changed; }
			const std::uint32_t z0 = c0 * i + k0, z1 = c1 * i + k1, z2 = c2 * i + k2;
			const std::uint8_t o0 = (std::uint8_t)((z0 + (z0 >> 8)) >> 8), o1 = (std::uint8_t)((z1 + (z1 >> 8)) >> 8), o2 = (std::uint8_t)((z2 + (z2 >> 8)) >> 8);
			if (o0 != l[0] || o1 != l[1] || o2 != l[2]) { if (dx1 == 0) dx0 = x; dx1 = x + 1; }
			f[0] = o0; f[1] = o1; f[2] = o2;
			l[0] = o0; l[1] = o1; l[2] = o2;
		}
		return changed;
	}

	// The camera moved by (dx, dy): what was at window pixel (x + dx, y + dy) is now at (x, y). Pixels with nothing to come
	// from are marked unknown, so their frame value is taken as the clean one.
	void shift(int dx, int dy) {
		auto move = [&](std::vector<std::uint8_t>& v, int bpp) {
			const size_t rb = (size_t)w_ * bpp;
			std::vector<std::uint8_t> o(v.size(), 0);
			const int x0 = (std::max)(0, -dx), x1 = (std::min)(w_, w_ - dx);
			if (x1 > x0)
				for (int y = 0; y < h_; ++y) {
					const int sy = y + dy;
					if (sy < 0 || sy >= h_) continue;
					std::memcpy(&o[rb * y + (size_t)x0 * bpp], &v[rb * sy + (size_t)(x0 + dx) * bpp], (size_t)(x1 - x0) * bpp);
				}
			v.swap(o);
		};
		move(clean_, bpp_); move(last_, bpp_); move(known_, 1);
		std::fill(rowKnown_.begin(), rowKnown_.end(), 0);
	}

	std::vector<std::uint8_t> clean_, last_, known_;   // known_: 1 = clean_/last_ hold real values for the pixel
	std::vector<int> col_;
	std::vector<std::uint8_t> rowKnown_;   // 1 = every pixel of the row is known
	int w_ = 0, h_ = 0, bpp_ = 0, camX_ = 0, camY_ = 0;
	bool valid_ = false;
	long changed_ = 0, restored_ = 0;
	std::vector<int> dx0_, dx1_;
};

} // namespace lumen

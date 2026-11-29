// Lumen: turns an image's transparency into a PixelMask (one byte per pixel, 1 = opaque). Header-only, no Fusion types,
// so the decoding is unit-tested on Linux; LumenExt.cpp feeds it the bytes it reads from Fusion's image bank.
#pragma once
#include "lumen.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace lumen {

// Empty and completely opaque masks are returned as null: the bounding box is exactly as good and cheaper. So is a mask
// under 1% opaque: that is a broken read (it would make the object cast no shadow at all), and the box is safer.
inline std::shared_ptr<const PixelMask> finishMask(std::shared_ptr<PixelMask> m) {
	if (!m) return nullptr;
	size_t n = 0;
	for (std::uint8_t v : m->opaque) n += v;
	if (n == 0 || n == m->opaque.size() || n * 100 < m->opaque.size()) return nullptr;
	return m;
}

// An 8-bit alpha plane (rows `pitch` bytes apart). A pixel is opaque when its alpha is at least `threshold`.
inline std::shared_ptr<const PixelMask> maskFromAlpha(const std::uint8_t* alpha, int pitch, int w, int h, int threshold = 1) {
	if (!alpha || w <= 0 || h <= 0 || w > 8192 || h > 8192 || pitch < w) return nullptr;
	auto m = std::make_shared<PixelMask>();
	m->w = w; m->h = h; m->opaque.assign((size_t)w * h, 0);
	for (int y = 0; y < h; ++y) {
		const std::uint8_t* row = alpha + (std::ptrdiff_t)y * pitch;
		for (int x = 0; x < w; ++x) m->opaque[(size_t)y * w + x] = row[x] >= threshold ? 1 : 0;
	}
	return finishMask(m);
}

// Bit layouts a 1-bit mask row can have. (A "low bit first" 16-bit word and a "low bit first" byte are the same thing.)
enum { MASK_WORD_MSB = 0,    // little-endian 16-bit words, leftmost pixel = the word's high bit (first guess; wrong in Fusion)
       MASK_LSB = 1,         // leftmost pixel = the lowest bit
       MASK_BYTE_MSB = 2 };  // leftmost pixel = the high bit of each byte (Windows monochrome bitmap order)

inline bool maskBit(const std::uint8_t* row, int x, int layout) {
	if (layout == MASK_LSB) return (row[x >> 3] >> (x & 7)) & 1;
	if (layout == MASK_BYTE_MSB) return (row[x >> 3] >> (7 - (x & 7))) & 1;
	const size_t o = (size_t)(x >> 4) * 2;                  // MASK_WORD_MSB
	const unsigned word = (unsigned)row[o] | ((unsigned)row[o + 1] << 8);
	return (word >> (15 - (x & 15))) & 1;
}

// Fusion's 1-bit collision mask (the bytes after the sMask header). Rows are `strideBytes` apart. The 16-bit word layout
// needs a stride of whole words; with a narrower stride rows are read as bytes, high bit first. invert: a set bit means
// transparent.
inline std::shared_ptr<const PixelMask> maskFromBits(const std::uint8_t* data, size_t dataBytes, int w, int h, int strideBytes,
	int layout = MASK_BYTE_MSB, bool invert = false) {
	if (!data || w <= 0 || h <= 0 || w > 8192 || h > 8192 || strideBytes < (w + 7) / 8) return nullptr;
	if ((size_t)strideBytes * (size_t)h > dataBytes) return nullptr;
	if (layout == MASK_WORD_MSB && strideBytes < (w + 15) / 16 * 2) layout = MASK_BYTE_MSB;
	auto m = std::make_shared<PixelMask>();
	m->w = w; m->h = h; m->opaque.assign((size_t)w * h, 0);
	for (int y = 0; y < h; ++y) {
		const std::uint8_t* row = data + (size_t)y * strideBytes;
		for (int x = 0; x < w; ++x) m->opaque[(size_t)y * w + x] = (maskBit(row, x, layout) != invert) ? 1 : 0;
	}
	return finishMask(m);
}

// Finds the layout from a mask of a known picture: `expected` lists the only opaque pixels of a w x h image. Returns the
// layout, with *invert set, or -1 if no layout explains the bits.
inline int detectMaskLayout(const std::uint8_t* data, size_t dataBytes, int w, int h, int strideBytes,
	const std::vector<std::pair<int, int>>& expected, bool* invert) {
	if (!data || (size_t)strideBytes * (size_t)h > dataBytes || strideBytes < (w + 7) / 8) return -1;
	for (int inv = 0; inv < 2; ++inv)
		for (int layout : { MASK_BYTE_MSB, MASK_WORD_MSB, MASK_LSB }) {
			if (layout == MASK_WORD_MSB && strideBytes < (w + 15) / 16 * 2) continue;
			bool ok = true;
			for (int y = 0; y < h && ok; ++y)
				for (int x = 0; x < w && ok; ++x) {
					bool want = false;
					for (auto& p : expected) if (p.first == x && p.second == y) want = true;
					if ((maskBit(data + (size_t)y * strideBytes, x, layout) != (inv != 0)) != want) ok = false;
				}
			if (ok) { *invert = inv != 0; return layout; }
		}
	return -1;
}

} // namespace lumen

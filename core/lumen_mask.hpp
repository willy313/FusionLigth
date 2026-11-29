// Lumen: turns an image's transparency into a PixelMask (one byte per pixel, 1 = opaque). Header-only, no Fusion types,
// so the decoding is unit-tested on Linux; LumenExt.cpp feeds it the bytes it reads from Fusion's image bank.
#pragma once
#include "lumen.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>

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

// Fusion's 1-bit collision mask (the bytes after the sMask header). Rows are `strideBytes` apart. With a 16-bit row
// padding (stride >= words * 2, Fusion's documented layout) each row is read as little-endian 16-bit words and the
// leftmost pixel is the high bit of its word (lsbFirst flips that); with a narrower stride the row is read byte by byte.
// invert: a set bit means transparent.
inline std::shared_ptr<const PixelMask> maskFromBits(const std::uint8_t* data, size_t dataBytes, int w, int h, int strideBytes,
	bool lsbFirst = false, bool invert = false) {
	if (!data || w <= 0 || h <= 0 || w > 8192 || h > 8192 || strideBytes < (w + 7) / 8) return nullptr;
	if ((size_t)strideBytes * (size_t)h > dataBytes) return nullptr;
	const bool words = strideBytes >= (w + 15) / 16 * 2;
	auto m = std::make_shared<PixelMask>();
	m->w = w; m->h = h; m->opaque.assign((size_t)w * h, 0);
	for (int y = 0; y < h; ++y) {
		const std::uint8_t* row = data + (size_t)y * strideBytes;
		for (int x = 0; x < w; ++x) {
			bool set;
			if (words) {
				const size_t o = (size_t)(x >> 4) * 2;
				const unsigned word = (unsigned)row[o] | ((unsigned)row[o + 1] << 8);
				set = (word & (lsbFirst ? (1u << (x & 15)) : (0x8000u >> (x & 15)))) != 0;
			} else {
				const unsigned byte = row[x >> 3];
				set = (byte & (lsbFirst ? (1u << (x & 7)) : (0x80u >> (x & 7)))) != 0;
			}
			m->opaque[(size_t)y * w + x] = (set != invert) ? 1 : 0;
		}
	}
	return finishMask(m);
}

} // namespace lumen

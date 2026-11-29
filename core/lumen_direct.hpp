// Lumen: writes the lightmap straight into the memory of a Fusion surface (the "direct" drawing method), instead of
// encoding a PNG for Fusion to load. Header-only and free of Fusion types, so the row and channel handling is tested on
// Linux; LumenExt.cpp measures the surface's layout and supplies the pointers.
#pragma once
#include <cstddef>
#include <cstdint>

namespace lumen {

// How a surface keeps its rows in memory. Row k of the buffer (k * pitch bytes from the start, pitch taken positive)
// is picture row k when topDown, else picture row h - 1 - k (bottom-up, as Windows bitmaps usually are).
struct RowLayout {
	bool topDown = true;
	int pitch = 0;          // bytes from one row to the next, positive
	int bytesPerPixel = 3;  // colour buffers: 3 (24-bit) or 4 (32-bit); alpha planes: 1
	int r = 2, g = 1, b = 0;   // byte offsets of the colour channels inside a pixel (Windows: blue first)
	std::uint8_t* rowAt(std::uint8_t* base, int y, int h) const { return base + (std::size_t)(topDown ? y : h - 1 - y) * pitch; }
};

// Copies the alpha of a w x h block of ARGB pixels (rows `srcStride` pixels apart) into an alpha plane, at (dx, dy).
inline void writeAlphaBlock(std::uint8_t* plane, const RowLayout& L, int planeH, int dx, int dy,
	const std::uint32_t* argb, int srcStride, int w, int h) {
	for (int y = 0; y < h; ++y) {
		std::uint8_t* row = L.rowAt(plane, dy + y, planeH) + dx;
		const std::uint32_t* src = argb + (std::size_t)y * srcStride;
		for (int x = 0; x < w; ++x) row[x] = (std::uint8_t)(src[x] >> 24);
	}
}

// Copies the colour of a w x h block of ARGB pixels into a 24 or 32-bit colour buffer, at (dx, dy).
inline void writeColourBlock(std::uint8_t* buf, const RowLayout& L, int bufH, int dx, int dy,
	const std::uint32_t* argb, int srcStride, int w, int h) {
	for (int y = 0; y < h; ++y) {
		std::uint8_t* row = L.rowAt(buf, dy + y, bufH) + (std::size_t)dx * L.bytesPerPixel;
		const std::uint32_t* src = argb + (std::size_t)y * srcStride;
		for (int x = 0; x < w; ++x) {
			std::uint8_t* p = row + (std::size_t)x * L.bytesPerPixel;
			const std::uint32_t v = src[x];
			p[L.r] = (std::uint8_t)(v >> 16); p[L.g] = (std::uint8_t)(v >> 8); p[L.b] = (std::uint8_t)v;
		}
	}
}

} // namespace lumen

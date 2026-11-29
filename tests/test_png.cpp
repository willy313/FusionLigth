// Writes sample PNGs plus the alpha values they must decode to; tests/check_png.py decodes them with Python's zlib.
#include "../core/lumen_png.hpp"
#include <cstdio>
#include <fstream>
#include <string>

int main(int argc, char** argv) {
	const std::string dir = argc > 1 ? argv[1] : "/tmp/lumen_png";
	struct Size { int w, h; } sizes[] = { { 1, 1 }, { 3, 2 }, { 17, 5 }, { 642, 386 }, { 322, 194 }, { 1282, 770 } };
	for (auto s : sizes) {
		std::vector<std::uint32_t> px((size_t)s.w * s.h);
		for (int y = 0; y < s.h; ++y)
			for (int x = 0; x < s.w; ++x) px[(size_t)y * s.w + x] = (std::uint32_t)((x * 7 + y * 13) & 0xFF) << 24 | 0x00123456;   // rgb must be ignored
		std::vector<std::uint8_t> a(px.size());
		for (size_t i = 0; i < px.size(); ++i) a[i] = (std::uint8_t)(px[i] >> 24);
		for (int fmt = lumen::PNG_RGBA; fmt <= lumen::PNG_PALETTE; ++fmt) {
			auto png = fmt == lumen::PNG_RGBA ? lumen::encodeAlphaPng(px.data(), s.w, s.h)
				: lumen::encodeAlphaPng8(a.data(), s.w, s.h, s.w, fmt);
			const std::string base = dir + "/" + std::to_string(s.w) + "x" + std::to_string(s.h) + "f" + std::to_string(fmt);
			std::ofstream(base + ".png", std::ios::binary).write((const char*)png.data(), (std::streamsize)png.size());
			std::ofstream(base + ".alpha", std::ios::binary).write((const char*)a.data(), (std::streamsize)a.size());
		}
		// with colour (coloured lights): RGBA from ARGB, checked byte for byte
		auto png = lumen::encodeArgbPng(px.data(), s.w, s.h, s.w);
		const std::string base = dir + "/" + std::to_string(s.w) + "x" + std::to_string(s.h) + "c";
		std::ofstream(base + ".png", std::ios::binary).write((const char*)png.data(), (std::streamsize)png.size());
		std::ofstream(base + ".alpha", std::ios::binary).write((const char*)a.data(), (std::streamsize)a.size());
		std::vector<std::uint8_t> rgba(px.size() * 4);
		for (size_t i = 0; i < px.size(); ++i) { rgba[i * 4] = 0x12; rgba[i * 4 + 1] = 0x34; rgba[i * 4 + 2] = 0x56; rgba[i * 4 + 3] = a[i]; }
		std::ofstream(base + ".rgba", std::ios::binary).write((const char*)rgba.data(), (std::streamsize)rgba.size());
	}
	return 0;
}

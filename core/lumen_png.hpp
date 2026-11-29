// Lumen: minimal PNG writer for the darkness mask: 8 bit, colour black, alpha = darkness (RGBA, grey+alpha or palette).
// Uses "stored" (uncompressed) deflate blocks, so encoding is a memcpy plus two cheap checksums and needs no zlib.
// Header-only, no Fusion dependencies.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace lumen {

// CRC-32 (PNG chunks), slice-by-8: eight table lookups per 8 bytes instead of one per byte.
inline std::uint32_t pngCrc32(const std::uint8_t* p, std::size_t n) {
	struct T { std::uint32_t v[8][256]; };
	static const T* table = [] {
		static T t;
		for (std::uint32_t i = 0; i < 256; ++i) {
			std::uint32_t c = i;
			for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
			t.v[0][i] = c;
		}
		for (std::uint32_t i = 0; i < 256; ++i)
			for (int s = 1; s < 8; ++s) t.v[s][i] = (t.v[s - 1][i] >> 8) ^ t.v[0][t.v[s - 1][i] & 0xFF];
		return &t;
	}();
	const auto& v = table->v;
	std::uint32_t crc = 0xFFFFFFFFu;
	while (n >= 8) {
		const std::uint32_t lo = crc ^ ((std::uint32_t)p[0] | ((std::uint32_t)p[1] << 8) | ((std::uint32_t)p[2] << 16) | ((std::uint32_t)p[3] << 24));
		const std::uint32_t hi = (std::uint32_t)p[4] | ((std::uint32_t)p[5] << 8) | ((std::uint32_t)p[6] << 16) | ((std::uint32_t)p[7] << 24);
		crc = v[7][lo & 0xFF] ^ v[6][(lo >> 8) & 0xFF] ^ v[5][(lo >> 16) & 0xFF] ^ v[4][lo >> 24] ^
			v[3][hi & 0xFF] ^ v[2][(hi >> 8) & 0xFF] ^ v[1][(hi >> 16) & 0xFF] ^ v[0][hi >> 24];
		p += 8; n -= 8;
	}
	while (n--) crc = v[0][(crc ^ *p++) & 0xFF] ^ (crc >> 8);
	return crc ^ 0xFFFFFFFFu;
}

// Adler-32, resumable: pass the previous result to continue a stream (start with 1).
inline std::uint32_t pngAdler32(const std::uint8_t* p, std::size_t n, std::uint32_t prev = 1) {
	std::uint32_t a = prev & 0xFFFF, b = prev >> 16;
	while (n > 0) {
		const std::size_t chunk = n < 5552 ? n : 5552;     // largest run before the 32-bit sums can overflow
		for (std::size_t i = 0; i < chunk; ++i) { a += p[i]; b += a; }
		a %= 65521u; b %= 65521u;
		p += chunk; n -= chunk;
	}
	return (b << 16) | a;
}

// Alpha-only pixel layouts (colour black); encodeArgbPng writes RGBA with colour.
//  0 RGBA        colour type 6, 4 bytes per pixel (confirmed to load as a texture with per-pixel alpha in Fusion)
//  1 grey+alpha  colour type 4, 2 bytes per pixel
//  2 palette     colour type 3 with a 256-entry black palette and a tRNS chunk (entry i has alpha i), 1 byte per pixel
enum { PNG_RGBA = 0, PNG_GREY_ALPHA = 1, PNG_PALETTE = 2 };

// The writer behind the encoders: `fillRow(y, px)` writes row y's pixels (bpp bytes each) into px, which starts zeroed.
// format: PNG_RGBA (colour type 6), PNG_GREY_ALPHA (4) or PNG_PALETTE (3, a black palette whose entry i has alpha i).
template<typename FillRow>
inline std::vector<std::uint8_t> encodePngRows(int w, int h, int format, FillRow fillRow) {
	const int bpp = format == PNG_RGBA ? 4 : format == PNG_GREY_ALPHA ? 2 : 1;
	const std::size_t rowBytes = 1 + (std::size_t)w * bpp;              // filter byte 0 + pixels
	const std::size_t rawSize = rowBytes * (std::size_t)h;
	const std::size_t blocks = rawSize / 65535 + 1;
	const std::size_t zSize = 2 + rawSize + blocks * 5 + 4;
	const std::size_t palBytes = format == PNG_PALETTE ? (12 + 768) + (12 + 256) : 0;

	std::vector<std::uint8_t> out;
	out.reserve(8 + 25 + palBytes + 12 + zSize + 12);
	static const std::uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
	out.insert(out.end(), sig, sig + 8);
	auto put32 = [&](std::uint32_t v) { for (int s = 24; s >= 0; s -= 8) out.push_back((std::uint8_t)(v >> s)); };
	auto chunk = [&](const char* type, const std::uint8_t* data, std::size_t n) {
		put32((std::uint32_t)n);
		const std::size_t start = out.size();
		out.insert(out.end(), type, type + 4);
		if (n) out.insert(out.end(), data, data + n);
		put32(pngCrc32(&out[start], n + 4));
	};
	const std::uint8_t ctype = format == PNG_RGBA ? 6 : format == PNG_GREY_ALPHA ? 4 : 3;
	std::uint8_t ihdr[13] = { (std::uint8_t)((std::uint32_t)w >> 24), (std::uint8_t)((std::uint32_t)w >> 16), (std::uint8_t)((std::uint32_t)w >> 8), (std::uint8_t)w,
		(std::uint8_t)((std::uint32_t)h >> 24), (std::uint8_t)((std::uint32_t)h >> 16), (std::uint8_t)((std::uint32_t)h >> 8), (std::uint8_t)h,
		8, ctype, 0, 0, 0 };                                  // 8 bit, deflate, no filter, no interlace
	chunk("IHDR", ihdr, 13);
	if (format == PNG_PALETTE) {
		std::uint8_t pal[768] = { 0 }, trns[256];
		for (int i = 0; i < 256; ++i) trns[i] = (std::uint8_t)i;
		chunk("PLTE", pal, 768);
		chunk("tRNS", trns, 256);
	}

	// IDAT: a zlib stream of stored blocks, written straight into the output one row at a time.
	put32((std::uint32_t)zSize);
	const std::size_t idatStart = out.size();
	out.insert(out.end(), { 'I', 'D', 'A', 'T', 0x78, 0x01 });
	std::uint32_t adler = 1;
	std::size_t left = rawSize, inBlock = 0;
	auto append = [&](const std::uint8_t* p, std::size_t n) {
		adler = pngAdler32(p, n, adler);
		while (n > 0) {
			if (inBlock == 0) {                                // start a stored block
				const std::size_t len = left < 65535 ? left : 65535;
				out.push_back(left <= 65535 ? 1 : 0);
				out.push_back((std::uint8_t)(len & 0xFF)); out.push_back((std::uint8_t)(len >> 8));
				out.push_back((std::uint8_t)(~len & 0xFF)); out.push_back((std::uint8_t)((~len >> 8) & 0xFF));
				inBlock = len;
			}
			const std::size_t m = n < inBlock ? n : inBlock;
			out.insert(out.end(), p, p + m);
			p += m; n -= m; inBlock -= m; left -= m;
		}
	};
	std::vector<std::uint8_t> row(rowBytes, 0);               // filter byte 0, then pixels
	for (int y = 0; y < h; ++y) {
		fillRow(y, row.data() + 1);
		append(row.data(), rowBytes);
	}
	for (int s = 24; s >= 0; s -= 8) out.push_back((std::uint8_t)(adler >> s));
	put32(pngCrc32(&out[idatStart], out.size() - idatStart));
	chunk("IEND", nullptr, 0);
	return out;
}

// alpha: w x h bytes, rows `stride` bytes apart; colour black. Returns the PNG file bytes.
inline std::vector<std::uint8_t> encodeAlphaPng8(const std::uint8_t* alpha, int w, int h, int stride, int format = PNG_RGBA) {
	if (format < PNG_RGBA || format > PNG_PALETTE) format = PNG_RGBA;
	return encodePngRows(w, h, format, [&](int y, std::uint8_t* px) {
		const std::uint8_t* src = alpha + (std::size_t)y * stride;
		if (format == PNG_RGBA) for (int x = 0; x < w; ++x) px[x * 4 + 3] = src[x];   // colour bytes stay 0
		else if (format == PNG_GREY_ALPHA) for (int x = 0; x < w; ++x) px[x * 2 + 1] = src[x];
		else for (int x = 0; x < w; ++x) px[x] = src[x];
	});
}

// argb: w x h pixels, rows `stride` pixels apart; written as RGBA with their colour (coloured lights, ambient colour).
inline std::vector<std::uint8_t> encodeArgbPng(const std::uint32_t* argb, int w, int h, int stride) {
	return encodePngRows(w, h, PNG_RGBA, [&](int y, std::uint8_t* px) {
		const std::uint32_t* src = argb + (std::size_t)y * stride;
		for (int x = 0; x < w; ++x) {
			const std::uint32_t v = src[x];
			px[x * 4] = (std::uint8_t)(v >> 16); px[x * 4 + 1] = (std::uint8_t)(v >> 8); px[x * 4 + 2] = (std::uint8_t)v; px[x * 4 + 3] = (std::uint8_t)(v >> 24);
		}
	});
}

// argb: w*h pixels, alpha in the top byte (only the alpha is used). Returns the PNG file bytes.
inline std::vector<std::uint8_t> encodeAlphaPng(const std::uint32_t* argb, int w, int h, int format = PNG_RGBA) {
	std::vector<std::uint8_t> a((std::size_t)w * h);
	for (std::size_t i = 0; i < a.size(); ++i) a[i] = (std::uint8_t)(argb[i] >> 24);
	return encodeAlphaPng8(a.data(), w, h, w, format);
}

} // namespace lumen

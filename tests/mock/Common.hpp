// Minimal stand-in for the DarkEdif API surface that LumenExt.cpp uses. It proves Lumen's own logic and that
// the generated .inc files agree with the C++; it does NOT prove the real SDK has these signatures.
#pragma once
#include <cstdint>
#include <cwchar>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <fstream>
#include <iterator>
#include <type_traits>
#include <vector>

using TCHAR = wchar_t;
enum class REFLAG { NONE = 0, ONE_SHOT = 1, DISPLAY = 2 };
struct RECT { long left, top, right, bottom; };

enum class OBJ : short { ACTIVE = 2 };
struct rCom {                       // fields of the real rCom that Lumen reads (public: FUSION_INTERNAL_ACCESS)
	int image = 0; float scaleX = 1, scaleY = 1; float rcAngle = 0;
	int get_image() const { return image; } float get_scaleX() const { return scaleX; } float get_scaleY() const { return scaleY; }
};
struct HeaderObject {
	short hoType = 0;
	int x = 0, y = 0; RECT hoRect{ 0, 0, 0, 0 }; int sizeW = 0, sizeH = 0, setSizeCalls = 0;
	int imgW = 0, imgH = 0, spotX = 0, spotY = 0;
	int get_X() const { return x; } int get_Y() const { return y; }
	int get_ImgWidth() const { return imgW; } int get_ImgHeight() const { return imgH; }
	int get_ImgXSpot() const { return spotX; } int get_ImgYSpot() const { return spotY; }
	void SetSize(int w, int h) { sizeW = w; sizeH = h; ++setSizeCalls; }
};
struct RunObject { HeaderObject ho; int fixed = 0; rCom roc; bool hasRoc = false; HeaderObject* get_rHo() { return &ho; } rCom* get_roc() { return hasRoc ? &roc : nullptr; } };
struct RunObjectMultiPlatPtr { RunObject* ro; RunObject* operator->() { return ro; } };   // real one is used as rdPtr->get_rHo()
struct FrameHdr { int Width = 2000, Height = 1500; };
struct Frame { FrameHdr hdr; };
struct RunHeader {
	struct { int rh3WindowSx = 640, rh3WindowSy = 480; } rh3;
	Frame* rhFrame = nullptr;
	int winX = 0, winY = 0;
	int get_WindowX() { return winX; }
	int get_WindowY() { return winY; }
};

class Extension;
namespace DarkEdif {
// Mirrors the real SDK (SurfaceMultiPlat.hpp): Point and Rect reject negatives unless allowNeg; SetPixel takes a Point;
// CreateFromMainWindow returns a reference; Surface is not copyable.
extern int g_negViolations;
struct Point {
	std::int32_t x = 0, y = 0;
	Point() = default;
	Point(std::int32_t x_, std::int32_t y_, bool allowNeg = false) : x(x_), y(y_) { if (!allowNeg && (x < 0 || y < 0)) ++g_negViolations; }
};
struct Rect {
	std::int32_t left = 0, top = 0, right = 0, bottom = 0;
	Rect() = default;
	Rect(std::int32_t r, std::int32_t b) : right(r), bottom(b) {}
	Rect(std::int32_t l, std::int32_t t, std::int32_t r, std::int32_t b, bool allowNeg = false) : left(l), top(t), right(r), bottom(b) {
		if (!allowNeg && (l < 0 || t < 0)) ++g_negViolations;
	}
};
constexpr inline std::uint32_t ColorRGB(std::uint8_t r, std::uint8_t g, std::uint8_t b) { return 0xFF000000u | (b << 16) | (g << 8) | r; }
struct SurfaceFill { std::uint32_t c; static SurfaceFill Solid(std::uint32_t c) { return { c }; } };
enum class BlitOptions { None = 0, AntiAliasing = 1, CopyAlpha = 2 };
inline BlitOptions operator|(BlitOptions a, BlitOptions b) { return (BlitOptions)((int)a | (int)b); }
enum class BlitOperation { Copy, Blend };

struct Blit { int srcW, srcH, dl, dt, dr, db; BlitOperation op; int coef; BlitOptions flags; bool transparent; };
extern std::vector<Blit> g_blits;
extern bool g_blitWhileLocked;
extern std::map<int, std::vector<std::string>> g_imageBank;   // image id -> rows of 'X' (opaque) and '.'
extern int g_imageBankLoads;
extern bool g_failPngLoad;                                     // CreateFromFilePath returns null (e.g. not in a Direct3D display mode)
extern bool g_maskLsbFirst, g_maskInverted;                    // how the mock "Fusion" lays out its 1-bit masks
extern int g_pngLoads;
extern std::wstring g_lastPngPath;
struct Surface;
extern const Surface* g_lastBlitSource;
template<typename T, typename C>
class Holder {            // same shape as the SDK's: not copyable or movable, operator* returns the pointer
	static_assert(std::is_pointer_v<T>, "T must be pointer");
	C* clazz; T ptr; void (*deleter)(C*, T);
public:
	const T& operator*() const { return ptr; }
	Holder(C* c, T p, void (d)(C*, T)) : clazz(c), ptr(p), deleter(d) {}
	Holder(const Holder&&) = delete;
	Holder(const Holder&) = delete;
	~Holder() { deleter(clazz, ptr); ptr = nullptr; }
};
struct CollisionMask {
	int w = 0, h = 0; std::vector<std::uint16_t> bits;
	std::int32_t get_width() const { return w; } std::int32_t get_height() const { return h; }
	std::uint32_t get_widthBytes() const { return (std::uint32_t)((w + 15) / 16 * 2); }
	std::uint16_t* get_data() { return bits.data(); }
};
struct Surface {
	std::vector<std::string> bankRows; std::unique_ptr<CollisionMask> platMask;
	CollisionMask* GetCollisionMask(std::uint32_t) {                  // built from the bank image, like Fusion would
		if (bankRows.empty()) return nullptr;
		platMask = std::make_unique<CollisionMask>();
		platMask->h = (int)bankRows.size(); platMask->w = (int)bankRows[0].size();
		const int lineWords = (platMask->w + 15) / 16;
		platMask->bits.assign((size_t)lineWords * platMask->h, 0);
		for (int y = 0; y < platMask->h; ++y)
			for (int x = 0; x < platMask->w; ++x) {
				bool set = bankRows[y][x] == 'X'; if (g_maskInverted) set = !set;
				if (set) platMask->bits[(size_t)y * lineWords + (x >> 4)] |= g_maskLsbFirst ? (1u << (x & 15)) : (0x8000u >> (x & 15));
			}
		return platMask.get();
	}
	static std::unique_ptr<Surface> CreateFromImageBankID(RunHeader*, std::uint16_t id, bool, bool) {
		auto it = g_imageBank.find(id); if (it == g_imageBank.end()) return nullptr;
		++g_imageBankLoads;
		auto s = std::make_unique<Surface>(nullptr, true, false, it->second[0].size(), it->second.size(), false);
		s->bankRows = it->second; return s;
	}
	std::size_t w, h; bool hasAlpha; long pixelsSet = 0; std::vector<std::uint32_t> pix;
	std::vector<std::uint8_t> alphaPlane; int alphaPitch = 0; bool lockedAlpha = false; int alphaLocks = 0; bool transparencyFromAlpha = false;
	std::uint32_t lastFill = 0;
	Surface* alphaParent = nullptr; std::unique_ptr<Surface> alphaView;
	Surface(RunHeader*, bool, bool, std::size_t w_, std::size_t h_, bool alpha) : w(w_), h(h_), hasAlpha(alpha), pix(w_ * h_, 0) {
		alphaPitch = (int)((w_ + 3) / 4 * 4);                  // rows are padded, like the real alpha plane
		if (alpha) alphaPlane.assign((std::size_t)alphaPitch * h_, 255);   // Fusion starts opaque
	}
	Surface(const Surface&) = delete;
	Surface(Surface&&) = delete;
	bool FillImageWith(const SurfaceFill& f) { lastFill = f.c; return true; }   // colour only: alpha plane untouched
	bool SetTransparencyToColor(std::uint32_t) { return true; }
	void SetTransparencyToAlpha() { transparencyFromAlpha = true; }
	int setAlphaCalls = 0;
	void SetAlpha(const std::byte* bytes, int pitch) {          // copies from the caller's buffer into our own padded layout
		++setAlphaCalls;
		if (!hasAlpha) return;
		for (std::size_t y = 0; y < h; ++y)
			for (std::size_t x = 0; x < w; ++x) alphaPlane[y * alphaPitch + x] = (std::uint8_t)bytes[y * pitch + x];
	}
	bool HasAlpha() const { return hasAlpha; }
	int GetAlphaPitch() const { return alphaPitch; }
	Holder<std::uint8_t*, Surface> GetAlphaBytes() {
		lockedAlpha = true; ++alphaLocks;
		return Holder<std::uint8_t*, Surface>(this, hasAlpha ? alphaPlane.data() : nullptr, [](Surface* s, std::uint8_t*) { s->lockedAlpha = false; });
	}
	Holder<Surface*, Surface> GetAlphaSurface() {
		alphaView = std::make_unique<Surface>(nullptr, true, false, w, h, false);
		alphaView->alphaParent = this;
		return Holder<Surface*, Surface>(this, alphaView.get(), [](Surface*, Surface*) {});
	}
	void SetPixel(Point p, std::uint32_t c, bool includeAlpha = true) {     // moves COLOUR only, like the real one
		++pixelsSet; (void)includeAlpha;
		if (alphaParent) {                                                  // a view of the alpha plane: grey value = alpha
			if (p.x >= 0 && p.y >= 0 && (std::size_t)p.x < w && (std::size_t)p.y < h)
				alphaParent->alphaPlane[(std::size_t)p.y * alphaParent->alphaPitch + p.x] = (std::uint8_t)(c & 0xFF);
			return;
		}
		if (p.x >= 0 && p.y >= 0 && (std::size_t)p.x < w && (std::size_t)p.y < h) pix[(std::size_t)p.y * w + p.x] = c & 0x00FFFFFF;
	}
	bool CopySection(Rect s, Surface&, Rect d, bool transparent = true, BlitOptions f = BlitOptions::CopyAlpha,
		BlitOperation op = BlitOperation::Copy, std::uint8_t coef = 0) const {
		g_blits.push_back({ s.right - s.left, s.bottom - s.top, d.left, d.top, d.right, d.bottom, op, coef, f, transparent });
		g_lastBlitSource = this;
		g_blitWhileLocked = g_blitWhileLocked || lockedAlpha;
		return true;
	}
	// Mirrors CreateFromFilePath: loads a PNG. Decodes the stored-deflate PNGs Lumen writes (CRCs are not checked here;
	// tests/check_png.py does that with a real decoder).
	static std::unique_ptr<Surface> CreateFromFilePath(Extension*, std::wstring path, bool needBitmapFuncs, bool needTextFuncs, bool alpha) {
		++g_pngLoads; g_lastPngPath = path;
		if (g_failPngLoad) return nullptr;
		std::string p(path.begin(), path.end());
		std::ifstream f(p, std::ios::binary);
		std::vector<std::uint8_t> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
		if (d.size() < 45) return nullptr;
		auto u32 = [&](std::size_t o) { return ((std::uint32_t)d[o] << 24) | (d[o + 1] << 16) | (d[o + 2] << 8) | d[o + 3]; };
		std::size_t pos = 8; std::uint32_t w = 0, h = 0; std::vector<std::uint8_t> idat;
		while (pos + 12 <= d.size()) {
			const std::uint32_t n = u32(pos); const std::string type(d.begin() + pos + 4, d.begin() + pos + 8);
			if (type == "IHDR") { w = u32(pos + 8); h = u32(pos + 12); }
			if (type == "IDAT") idat.insert(idat.end(), d.begin() + pos + 8, d.begin() + pos + 8 + n);
			pos += 12 + n;
		}
		std::vector<std::uint8_t> raw; std::size_t z = 2;                     // skip the zlib header
		for (bool last = false; !last && z + 5 <= idat.size();) {
			last = idat[z] & 1; const std::size_t len = idat[z + 1] | (idat[z + 2] << 8); z += 5;
			raw.insert(raw.end(), idat.begin() + z, idat.begin() + z + len); z += len;
		}
		auto s = std::make_unique<Surface>(nullptr, needBitmapFuncs, needTextFuncs, w, h, alpha);
		for (std::uint32_t y = 0; y < h; ++y)
			for (std::uint32_t x = 0; x < w; ++x) s->alphaPlane[(std::size_t)y * s->alphaPitch + x] = raw[(std::size_t)y * (1 + 4 * w) + 1 + 4 * x + 3];
		return s;
	}
	static Surface& CreateFromMainWindow(RunHeader*) { static Surface s(nullptr, false, false, 640, 480, false); return s; }
};
} // namespace DarkEdif

namespace Edif {
struct Runtime {
	int events = 0, generated = 0; std::map<int, RunObject*> objects;
	int posX = -1, posY = -1, posCalls = 0;
	// The real runtime crashed when an action generated an event directly; Lumen queues them (PushEvent).
	void GenerateEvent(int) { ++generated; }
	void PushEvent(int) { ++events; }
	void SetPosition(int x, int y) { posX = x; posY = y; ++posCalls; }
	RunObject* RunObjPtrFromFixed(int f) { auto it = objects.find(f); return it == objects.end() ? nullptr : it->second; }
	int FixedFromRunObjPtr(RunObject* o) { return o ? o->fixed : 0; }
};
}

struct PropsMock {
	bool IsPropChecked(std::string_view) const { return true; }
	std::wstring GetPropertyStr(std::string_view) const { return L"2"; }
};
struct EDITDATA { PropsMock Props; struct { int width = 100, height = 50; } objSize; };
#define LinkAction(id, fn) (void)0
#define LinkCondition(id, fn) (void)0
#define LinkExpression(id, fn) (void)0

#include "LumenState.hpp"
class Extension {
public:
	RunHeader* rhPtr;
	RunObjectMultiPlatPtr rdPtr;
	Edif::Runtime Runtime;
	#include "LumenMembers.inc"
	Extension(RunHeader* rh, RunObject* obj, const EDITDATA* edPtr) : rhPtr(rh), rdPtr{ obj } {
		#include "LumenCtor.inc"
	}
};

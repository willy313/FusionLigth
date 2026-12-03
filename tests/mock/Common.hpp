// Minimal stand-in for the DarkEdif API surface that LumenExt.cpp uses. It proves Lumen's own logic and that
// the generated .inc files agree with the C++; it does NOT prove the real SDK has these signatures.
#pragma once
#include <cstdint>
#include <cstring>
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
using ULONG = std::uint32_t;
using BOOL = int;
#define FALSE 0
#define TRUE 1
enum class REFLAG { NONE = 0, ONE_SHOT = 1, DISPLAY = 2 };
struct RECT { long left, top, right, bottom; };
#define LEF_TOTALCOLMASK 0x00000020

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
struct RunObject { HeaderObject ho; int fixed = 0; rCom roc; bool hasRoc = false;
	std::map<std::pair<int, int>, std::vector<int>> anims;   // (animation, direction) -> image numbers: what Fusion's animation tables hold
	std::vector<std::uint32_t> extMask;   // an extension object's collision mask (sMask header + rows), as its GetRunObjectCollisionMask returns it
	bool extMaskMissing = false;          // the extension has no mask function
 HeaderObject* get_rHo() { return &ho; } rCom* get_roc() { return hasRoc ? &roc : nullptr; } };
struct RunObjectMultiPlatPtr { RunObject* ro; RunObject* operator->() { return ro; } };   // real one is used as rdPtr->get_rHo()
struct FrameHdr { int Width = 2000, Height = 1500; unsigned Flags = 0; };
// Run-time layer (RunFrameLayer): only the scroll coefficients are used.
struct RunFrameLayer { float xCoef = 1.0f, yCoef = 1.0f; };
struct Frame { FrameHdr hdr; int NumberOfLayers = 0; RunFrameLayer* LayerAccess = nullptr; };
// Fusion's background collision mask test (RunHeader4::rh4ColMaskTestRect): frame rectangle x, y, size sx, sy; layer -1 = all.
using ColMaskTestRectFn = BOOL (*)(HeaderObject*, int x, int y, int sx, int sy, int nLayer, int plan);
struct RunHeader {
	struct { int rh3WindowSx = 640, rh3WindowSy = 480; } rh3;
	struct { ColMaskTestRectFn rh4ColMaskTestRect = nullptr; } rh4;
	void* rhIdAppli = nullptr;
	Frame* rhFrame = nullptr;
	short rhNObjects = 0, rhMaxObjects = 500;   // Fusion's object count and its limit
	int winX = 0, winY = 0;
	int get_WindowX() { return winX; }
	int get_WindowY() { return winY; }
};

// ---- Fusion's own image bank and cSurface, as declared in WindowsSurface.hpp (only the members Lumen uses).
// Bank images are rows of 'X' (opaque) and '.' (transparent), with an alpha plane or with a transparent colour.
// Behaviour copied from the first Fusion run: a bank image that is a texture (Direct3D modes) gives a near-empty collision
// mask from its own CreateMask; a memory surface gives the right one.
using COLORREF = std::uint32_t;
#define RGB(r, g, b) ((COLORREF)(((std::uint32_t)(r)) | ((std::uint32_t)(g) << 8) | ((std::uint32_t)(b) << 16)))
struct MockBankImage { std::vector<std::string> rows; bool alpha = true; int type = 0; COLORREF transparent = 0xFF00FF; COLORREF color = 0; int spotX = -1, spotY = -1; };   // color: of the 'X' pixels; spot -1 = the middle
extern std::map<int, MockBankImage> g_bank;
extern int g_bankLocks, g_bankOpen, g_alphaOpen, g_maskCalls, g_copies;
extern int g_maskLayout;                 // how the mock "Fusion" lays out its 1-bit masks (lumen::MASK_*; real Fusion: unknown)
extern bool g_maskInverted;
extern bool g_mockDirect;               // tests: the direct method writes into the mock texture (LUMEN_MOCK_DIRECT)
enum class LockImageSurfaceMode : int { ReadBlitOnly, AllReadAccess, HWACompatible };
enum class SurfaceType : int { Memory, Memory_DeviceContext, Memory_PermanentDeviceContext, DirectDraw_SystemMemory, HWA_Screen,
	HWA_RenderTargetTexture, HWA_UnmanagedTexture, HWA_ManagedTexture };
enum class SurfaceDriver : int { DIB, WinGDI, DirectDraw, Bitmap };
enum BlitMode { BMODE_OPAQUE, BMODE_TRANSP, BMODE_MAX };
enum BlitOp { BOP_COPY, BOP_BLEND };
enum class WinSurf_BlitOptions : ULONG { None = 0, AntiAliasing = 1, CopyAlpha = 2 };
struct sMask {                       // header of a Fusion collision mask; rows of mkWidthBytes bytes follow it
	int mkSize; int mkWidth; int mkHeight; std::uint32_t mkWidthBytes; int mkXSpot; int mkYSpot; std::uint32_t mkFlags; RECT mkRect;
};
class cSurface {
public:
	// Content: 'X' opaque, '.' transparent. alphaRows: 255/0 per pixel when the surface has an alpha plane.
	std::vector<std::string> rows; int type = 0; bool hasAlphaPlane = false, alphaFromImage = false, valid = false;
	COLORREF transparent = 0, pixelKey = 0xFF00FF;    // pixelKey: the colour '.' pixels really have
	COLORREF opaqueColor = 0;                         // the colour 'X' pixels have
	BOOL GetPixel(int x, int y, COLORREF& c) const { c = rows[y][x] == 'X' ? opaqueColor : pixelKey; return TRUE; }
	std::vector<std::uint8_t> alphaPlane; int alphaPitch = 0;
	int GetWidth() const { return rows.empty() ? 0 : (int)rows[0].size(); }
	int GetHeight() const { return (int)rows.size(); }
	int GetType() { return type; }
	BOOL IsValid() { return valid; }
	BOOL HasAlpha() { return hasAlphaPlane; }
	void Delete() { rows.clear(); valid = false; }
	void Create(int w, int h, cSurface* proto) { rows.assign(h, std::string(w, 'X')); type = proto ? proto->type : 0; valid = proto != nullptr; pixelKey = 0; }
	void CreateAlpha() { hasAlphaPlane = true; alphaFromImage = false; }    // "a completely transparent alpha channel"
	void SetTransparentColor(COLORREF c) { transparent = c; }
	BOOL Fill(COLORREF c) { for (auto& r : rows) r.assign(r.size(), '.'); pixelKey = c; return TRUE; }   // '.' pixels have colour pixelKey
	void SetPixel(int x, int y, COLORREF c) { rows[y][x] = c == pixelKey ? '.' : 'X'; }
	COLORREF GetTransparentColor() { return transparent; }
	BOOL Blit(cSurface& d, int, int, BlitMode, BlitOp, long, ULONG flags) const {
		++g_copies;
		d.rows = rows; d.pixelKey = pixelKey; d.opaqueColor = opaqueColor;
		if (d.hasAlphaPlane) d.alphaFromImage = hasAlphaPlane && (flags & (ULONG)WinSurf_BlitOptions::CopyAlpha) != 0;   // else stays transparent
		return TRUE;
	}
	bool opaqueAt(int x, int y) const {
		if (hasAlphaPlane) return alphaFromImage && rows[y][x] == 'X';
		return rows[y][x] == 'X' || pixelKey != transparent;      // colour key: only pixels of the transparent colour are see-through
	}
	std::uint8_t* LockAlpha() {
		if (!hasAlphaPlane) return nullptr;
		alphaPitch = (GetWidth() + 3) / 4 * 4 + 4;               // padded rows, like the real plane
		alphaPlane.assign((size_t)alphaPitch * GetHeight(), 0xEE);   // padding bytes must never be read as pixels
		for (int y = 0; y < GetHeight(); ++y)
			for (int x = 0; x < GetWidth(); ++x) alphaPlane[(size_t)y * alphaPitch + x] = opaqueAt(x, y) ? 255 : 0;
		++g_alphaOpen; return alphaPlane.data();
	}
	void UnlockAlpha() { --g_alphaOpen; }
	int GetAlphaPitch() { return alphaPitch; }
	ULONG CreateMask(sMask* m, unsigned flags) {               // pass null to get the size, like the real one
		(void)flags; if (m) ++g_maskCalls;
		const int w = GetWidth(), h = GetHeight(), wb = (w + 15) / 16 * 2;
		const ULONG size = (ULONG)(sizeof(sMask) + (size_t)wb * h);
		if (!m) return size;
		std::memset((void*)m, 0, size);
		m->mkSize = (int)size; m->mkWidth = w; m->mkHeight = h; m->mkWidthBytes = (std::uint32_t)wb;
		std::uint8_t* bits = reinterpret_cast<std::uint8_t*>(m) + sizeof(sMask);
		const bool texture = type > (int)SurfaceType::Memory_PermanentDeviceContext;
		for (int y = 0; y < h; ++y)
			for (int x = 0; x < w; ++x) {
				bool set = texture ? (x == 0 && y == 0) : opaqueAt(x, y);   // a texture's own mask: almost empty
				if (g_maskInverted) set = !set;
				if (!set) continue;
				std::uint8_t* row = bits + (size_t)y * wb;
				if (g_maskLayout == 1) row[x >> 3] |= (std::uint8_t)(1u << (x & 7));               // low bit first
				else if (g_maskLayout == 2) row[x >> 3] |= (std::uint8_t)(0x80u >> (x & 7));       // high bit of each byte
				else { const unsigned bit = 0x8000u >> (x & 15); row[(x >> 4) * 2] |= (std::uint8_t)(bit & 0xFF); row[(x >> 4) * 2 + 1] |= (std::uint8_t)(bit >> 8); }
			}
		return size;
	}
};
// Fusion's image bank entry header (the fields Lumen reads) and GetImageInfos
struct Img { std::int16_t imgWidth = 0, imgHeight = 0, imgXSpot = 0, imgYSpot = 0; };
inline int GetImageInfos(void*, ULONG id, Img* im) {
	auto it = g_bank.find((int)id); if (it == g_bank.end() || !im) return 0;
	const MockBankImage& b = it->second;
	const int w = b.rows.empty() ? 0 : (int)b.rows[0].size(), h = (int)b.rows.size();
	im->imgWidth = (std::int16_t)w; im->imgHeight = (std::int16_t)h;
	im->imgXSpot = (std::int16_t)(b.spotX < 0 ? w / 2 : b.spotX); im->imgYSpot = (std::int16_t)(b.spotY < 0 ? h / 2 : b.spotY);
	return 1;
}
inline BOOL LockImageSurface(void*, ULONG id, cSurface& cs, int = 0) {
	auto it = g_bank.find((int)id); if (it == g_bank.end()) return FALSE;
	const MockBankImage& b = it->second;
	cs.rows = b.rows; cs.type = b.type; cs.valid = true;
	cs.hasAlphaPlane = b.alpha; cs.alphaFromImage = b.alpha;
	cs.transparent = b.transparent; cs.pixelKey = b.transparent; cs.opaqueColor = b.color;
	++g_bankLocks; ++g_bankOpen; return TRUE;
}
inline void UnlockImageSurface(cSurface&) { --g_bankOpen; }
inline BOOL GetSurfacePrototype(cSurface** proto, int, int st, int) { static cSurface p; p.type = st; *proto = &p; return TRUE; }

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
extern bool g_failPngLoad;
                                     // CreateFromFilePath returns null (e.g. not in a Direct3D display mode)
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
struct Surface {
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
		std::size_t pos = 8; std::uint32_t w = 0, h = 0; int ctype = 6; std::vector<std::uint8_t> idat, trns;
		while (pos + 12 <= d.size()) {
			const std::uint32_t n = u32(pos); const std::string type(d.begin() + pos + 4, d.begin() + pos + 8);
			if (type == "IHDR") { w = u32(pos + 8); h = u32(pos + 12); ctype = d[pos + 8 + 9]; }
			if (type == "tRNS") trns.assign(d.begin() + pos + 8, d.begin() + pos + 8 + n);
			if (type == "IDAT") idat.insert(idat.end(), d.begin() + pos + 8, d.begin() + pos + 8 + n);
			pos += 12 + n;
		}
		const int bpp = ctype == 6 ? 4 : ctype == 4 ? 2 : 1;
		std::vector<std::uint8_t> raw; std::size_t z = 2;                     // skip the zlib header
		for (bool last = false; !last && z + 5 <= idat.size();) {
			last = idat[z] & 1; const std::size_t len = idat[z + 1] | (idat[z + 2] << 8); z += 5;
			raw.insert(raw.end(), idat.begin() + z, idat.begin() + z + len); z += len;
		}
		auto s = std::make_unique<Surface>(nullptr, needBitmapFuncs, needTextFuncs, w, h, alpha);
		for (std::uint32_t y = 0; y < h; ++y)
			for (std::uint32_t x = 0; x < w; ++x) {
				const std::uint8_t* q = &raw[(std::size_t)y * (1 + bpp * w) + 1 + bpp * x];
				const std::uint8_t v = q[bpp - 1];
				s->alphaPlane[(std::size_t)y * s->alphaPitch + x] = ctype == 3 ? (v < trns.size() ? trns[v] : 255) : v;
				if (ctype == 6) s->pix[(std::size_t)y * w + x] = ((std::uint32_t)q[0] << 16) | ((std::uint32_t)q[1] << 8) | q[2];   // 0xRRGGBB
			}
		return s;
	}
	static Surface& CreateFromMainWindow(RunHeader*) { static Surface s(nullptr, false, false, 640, 480, false); return s; }
};
} // namespace DarkEdif

namespace Edif {
struct Runtime {
	int events = 0, generated = 0; std::map<int, RunObject*> objects;
	int posX = -1, posY = -1, posCalls = 0;
	void GenerateEvent(int) { ++generated; }                 // runs the condition at once (crashed when called from an action)
	void PushEvent(int) { ++events; }                        // queues it after the current actions
	void SetPosition(int x, int y) { posX = x; posY = y; ++posCalls; }
	int redisplays = 0;
	void Redisplay() { ++redisplays; }
	RunObject* RunObjPtrFromFixed(int f) { auto it = objects.find(f); return it == objects.end() ? nullptr : it->second; }
	int FixedFromRunObjPtr(RunObject* o) { return o ? o->fixed : 0; }
};
}

// Editor properties by title. Defaults are the generated JSON's defaults, except ambient brightness 0 so tests start dark.
// Tests change g_props to check how the constructor reads them. Reading an unknown name fails a test, as it would in DarkEdif.
extern std::map<std::string, std::wstring> g_props;
extern int g_unknownProps;
struct PropsMock {
	const std::wstring* find(std::string_view n) const { auto it = g_props.find(std::string(n)); if (it == g_props.end()) { ++g_unknownProps; return nullptr; } return &it->second; }
	bool IsPropChecked(std::string_view n) const { auto v = find(n); return v && *v == L"1"; }
	std::wstring GetPropertyStr(std::string_view n) const { auto v = find(n); return v ? *v : std::wstring(); }
	float GetPropertyNum(std::string_view n) const { auto v = find(n); return v ? std::wcstof(v->c_str(), nullptr) : 0.0f; }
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

// Minimal stand-in for the DarkEdif API surface that LumenExt.cpp uses. It proves Lumen's own logic and that
// the generated .inc files agree with the C++; it does NOT prove the real SDK has these signatures.
#pragma once
#include <cstdarg>
#include <cstdint>
#include <cstdlib>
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
	std::vector<long> pushed;             // events queued with RFUNCTION::PUSH_EVENT: the number sent along with each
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
	long rhCurParam[2] = { 0, 0 };             // while a pushed event runs: the number sent along with it
	short rhNObjects = 0, rhMaxObjects = 500;   // Fusion's object count and its limit
	int winX = 0, winY = 0;
	int get_WindowX() { return winX; }
	int get_WindowY() { return winY; }
};

// Fusion's functions for extensions, called through a macro in the real SDK (MMFWindowsMasterHeader.hpp). Only this one is used.
enum class RFUNCTION { PUSH_EVENT = 1 };
#define CallRunTimeFunction2(hoPtr, num, wParam, lParam) ((void)(num), (void)(wParam), (hoPtr)->pushed.push_back((long)(lParam)))

// ---- Fusion's own image bank and cSurface, as declared in WindowsSurface.hpp (only the members Lumen uses).
// Bank images are rows of 'X' (opaque) and '.' (transparent), with an alpha plane or with a transparent colour.
// Behaviour copied from the first Fusion run: a bank image that is a texture (Direct3D modes) gives a near-empty collision
// mask from its own CreateMask; a memory surface gives the right one.
using COLORREF = std::uint32_t;
#define RGB(r, g, b) ((COLORREF)(((std::uint32_t)(r)) | ((std::uint32_t)(g) << 8) | ((std::uint32_t)(b) << 16)))
struct MockBankImage { std::vector<std::string> rows; bool alpha = true; int type = 0; COLORREF transparent = 0xFF00FF; COLORREF color = 0; int spotX = -1, spotY = -1; };   // color: of the 'X' pixels; spot -1 = the middle
extern std::map<int, MockBankImage> g_bank;
extern int g_bankLocks, g_bankOpen, g_alphaOpen, g_bufferOpen, g_maskCalls, g_copies;
extern int g_colourRows;                 // how a surface's colours lie in memory: 0 = top row first, 1 = bottom row first, 2 = cannot be locked
extern int g_pixelReads;                 // GetPixel calls
extern int g_maskLayout;                 // how the mock "Fusion" lays out its 1-bit masks (lumen::MASK_*; real Fusion: unknown)
extern bool g_maskInverted;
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
extern int g_renderBegins, g_renderEnds;
extern bool g_waiting;   // objects' drawing Fusion has collected but not sent to the card yet: BeginRendering sends it
class cSurface {
public:
	// Content: 'X' opaque, '.' transparent. alphaRows: 255/0 per pixel when the surface has an alpha plane.
	std::vector<std::string> rows; int type = 0; bool hasAlphaPlane = false, alphaFromImage = false, valid = false;
	COLORREF transparent = 0, pixelKey = 0xFF00FF;    // pixelKey: the colour '.' pixels really have
	COLORREF opaqueColor = 0;                         // the colour 'X' pixels have
	// Its colours in memory: blue, green, red, rows padded to 4 bytes. Locking makes the bytes from the picture; bytes changed
	// while locked count from then on (GetPixel), as in the real one.
	std::vector<std::uint8_t> bytes; bool bytesUsed = false;
	int GetDepth() const { return 24; }
	int pitchBytes() const { return (GetWidth() * 3 + 3) / 4 * 4; }
	int GetPitch() const { return g_colourRows == 1 ? -pitchBytes() : pitchBytes(); }
	size_t byteAt(int x, int y) const { return (size_t)(g_colourRows == 1 ? GetHeight() - 1 - y : y) * pitchBytes() + (size_t)x * 3; }
	COLORREF colourAt(int x, int y) const { return rows[y][x] == 'X' ? opaqueColor : pixelKey; }
	std::uint8_t* LockBuffer() {
		if (g_colourRows == 2 || rows.empty()) return nullptr;
		if (!bytesUsed) {
			bytes.assign((size_t)pitchBytes() * GetHeight(), 0xEE); bytesUsed = true;
			for (int y = 0; y < GetHeight(); ++y) for (int x = 0; x < GetWidth(); ++x) {
				const COLORREF c = colourAt(x, y); std::uint8_t* p = &bytes[byteAt(x, y)];
				p[0] = (std::uint8_t)(c >> 16); p[1] = (std::uint8_t)(c >> 8); p[2] = (std::uint8_t)c;
			}
		}
		++g_bufferOpen; return bytes.data();
	}
	void UnlockBuffer(std::uint8_t*) { --g_bufferOpen; }
	BOOL GetPixel(int x, int y, COLORREF& c) const {
		++g_pixelReads;
		if (bytesUsed) { const std::uint8_t* p = &bytes[byteAt(x, y)]; c = RGB(p[2], p[1], p[0]); } else c = colourAt(x, y);
		return TRUE;
	}
	std::vector<std::uint8_t> alphaPlane; int alphaPitch = 0;
	int GetWidth() const { return rows.empty() ? 0 : (int)rows[0].size(); }
	int GetHeight() const { return (int)rows.size(); }
	int GetType() { return type; }
	BOOL IsValid() { return valid; }
	BOOL HasAlpha() { return hasAlphaPlane; }
	void Delete() { rows.clear(); valid = false; }
	int GetDriver() const { return 7; }                       // (SurfaceDriver::Direct3D11 in the real SDK)
	int BeginRendering(BOOL, int) { ++g_renderBegins; g_waiting = false; return 1; }
	void EndRendering() { ++g_renderEnds; }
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
class Extension;
namespace DarkEdif {
enum class BlitOptions { None = 0, AntiAliasing = 1, CopyAlpha = 2 };
inline BlitOptions operator|(BlitOptions a, BlitOptions b) { return (BlitOptions)((int)a | (int)b); }
// Mirrors the real SDK (SurfaceMultiPlat.hpp) where Lumen uses it: a wrapper of a cSurface; CreateFromMainWindow returns a
// reference to the frame's; not copyable.
struct Surface {
	cSurface* surf = nullptr;
	explicit Surface(cSurface* s) : surf(s) {}
	Surface(const Surface&) = delete;
	Surface(Surface&&) = delete;
	static Surface& CreateFromMainWindow(RunHeader*) { static cSurface frame; frame.type = (int)SurfaceType::HWA_Screen; frame.valid = true; static Surface s(&frame); return s; }
};
// The number of the event that runs now, -1 = none (the real one reads it from Fusion's run header)
inline int g_eventNumber = -1;
inline int GetCurrentFusionEventNum(const Extension*) { return g_eventNumber; }

// Fusion 2.5+'s debugger: what was sent to its Output window (the real one formats into 1024 characters, and crashes beyond)
struct FusionDebugger {
	std::vector<std::wstring> sent;
	void CF25PlusLog(const TCHAR* f, ...) {
		TCHAR b[1024]; va_list v; va_start(v, f); const TCHAR* s = va_arg(v, const TCHAR*); va_end(v);
		if (std::wcscmp(f, L"%s") != 0 || std::wcslen(s) >= 1024) std::abort();
		std::wcscpy(b, s); sent.push_back(b);
	}
};
} // namespace DarkEdif

namespace Edif {
struct Runtime {
	int events = 0, generated = 0; std::map<int, RunObject*> objects;
	int posX = -1, posY = -1, posCalls = 0;
	void GenerateEvent(int) { ++generated; }                 // runs the condition at once (crashed when called from an action)
	void PushEvent(int) { ++events; }                        // queues it after the current actions
	std::vector<std::unique_ptr<TCHAR[]>> strings;           // memory of its own for each text, as Fusion's
	TCHAR* CopyString(const TCHAR* s) {
		const size_t n = std::wcslen(s) + 1;
		strings.emplace_back(new TCHAR[n]); std::wmemcpy(strings.back().get(), s, n);
		return strings.back().get();
	}
	void SetPosition(int x, int y) { posX = x; posY = y; ++posCalls; }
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
	DarkEdif::FusionDebugger FusionDebugger;
	#include "LumenMembers.inc"
	Extension(RunHeader* rh, RunObject* obj, const EDITDATA* edPtr) : rhPtr(rh), rdPtr{ obj } {
		#include "LumenCtor.inc"
	}
};

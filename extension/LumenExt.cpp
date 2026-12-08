// Lumen: the Fusion-facing layer. Every SDK call here was checked against the SDK headers uploaded from a CI run
// (SurfaceMultiPlat.hpp, MMFWindowsMasterHeader.hpp, Edif.hpp).
#include "Common.hpp"
#if defined(_WIN32) && defined(FUSION_INTERNAL_ACCESS)
#include <tlhelp32.h>       // listing loaded extension DLLs (other extensions' collision masks)
#endif
#ifdef _WIN32
#include <dbghelp.h>        // minidump types only: MiniDumpWriteDump is loaded from dbghelp.dll when a crash report is set up
#endif
#include <deque>
#include "LumenGfx.hpp"
#include "lumen_mask.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <array>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <utility>
#include <vector>
#ifndef _WIN32
#include <unistd.h>
#endif

static_assert(sizeof(TCHAR) == sizeof(wchar_t), "Lumen is built for the Unicode configurations only");

// Surface, SurfaceFill, ColorRGB, BlitOptions, Point and Rect live in the DarkEdif namespace in this SDK.
using namespace DarkEdif;

// The parts, in order (one source file; see each part's first line):
#include "LumenExt_Memory.inl"
#include "LumenExt_Output.inl"
#include "LumenExt_Casters.inl"
#include "LumenExt_LightImages.inl"
#include "LumenExt_Backdrops.inl"
#include "LumenExt_CrashLog.inl"

// ------------------------------------------------------------------ frame loop

static int lumenLayer(int n) { return (std::max)(0, (std::min)(1000, n)); }   // Lumen layers start at 0, the usual one

// Fusion colours (COLORREF) are 0x00BBGGRR; Lumen's are 0xRRGGBB.
static std::uint32_t fromColorRef(std::uint32_t c) { return ((c & 0xFF) << 16) | (c & 0xFF00) | ((c >> 16) & 0xFF); }
static std::uint32_t toColorRef(std::uint32_t c) { return fromColorRef(c); }   // the same swap both ways
static std::uint32_t rgbFrom(int r, int g, int b) {
	auto c = [](int v) { return (std::uint32_t)(std::max)(0, (std::min)(255, v)); };
	return (c(r) << 16) | (c(g) << 8) | c(b);
}

// Editor properties. Combo boxes are read as their item text (DarkEdif's GetPropertyNum does not accept them), so the
// leading number of the text is used ("2 (balanced)" -> 2, "One texture" -> 0).
void Extension::LumenInit(float ambientPercent, int ambientColor,
	bool backdropObstacles, bool exactShapes,
	float pixelSize, float maxRays, float shadowPrecision, bool coloredLights, float frameSkipping, bool globalIllumination, float imageMemoryMB, int objW, int objH) {
#ifdef _WIN32
	{
		TCHAR name[MAX_PATH + 1] = { 0 };
		Runtime.GetApplicationName(name);
		setFileTag(std::wstring(name));
	}
#endif
	crumb("init: begin");
	lumen::Engine::Settings st;
	const int ps = (int)std::lround(pixelSize);
	st.divisor = (ps >= 1 && ps <= 16) ? ps : 2;
	const int mr = (int)std::lround(maxRays);
	st.maxRays = (mr >= 32 && mr <= 4096) ? mr : 1024;
	int fw = 1024, fh = 768;
#ifdef FUSION_INTERNAL_ACCESS
	fw = rhPtr->rhFrame->hdr.Width;
	fh = rhPtr->rhFrame->hdr.Height;
#endif
	crumb("init: frame " + std::to_string(fw) + "x" + std::to_string(fh) + ", pixel size " + std::to_string(st.divisor));
	const int precReq = ((int)std::lround(shadowPrecision) >= 1 && (int)std::lround(shadowPrecision) <= 16) ? (int)std::lround(shadowPrecision) : 2;
	std::string precNote;
	st.cell = cellFor(fw, fh, precReq, 2, &precNote);
	lx = std::make_unique<LumenState>(fw, fh, st);
	lx->precisionRequested = precReq; lx->precisionNote = precNote;
	if (precNote.find("requested") != std::string::npos) lx->lastError = "Shadow " + precNote.substr(7) + ": the finer size needs more memory than Lumen's 64 MB budget for walls on this frame size";
	lx->backdropObstacles = backdropObstacles;
	lx->engine.setAmbient((std::max)(0.0f, (std::min)(100.0f, ambientPercent)) / 100.0f);
	lx->engine.setAmbientColor(fromColorRef((std::uint32_t)ambientColor));
	lx->shapeMode = exactShapes ? 1 : 0;
	lx->engine.setTintEnabled(coloredLights);
	lx->frameSkipMax = (std::max)(0, (std::min)(10, (int)frameSkipping));
	if (globalIllumination) { lx->engine.setGlobalIllumination(0.8f, 512.0f); lx->engine.setGiDepth(0); }   // the property's defaults
	lx->imageCacheLimit = (std::size_t)((imageMemoryMB >= 1 ? (std::min)(4096.0f, imageMemoryMB) : 32.0f) * 1048576.0f);
	crumb("init: ambient " + std::to_string((int)ambientPercent) + "%, fade " + std::to_string(lx->defaultFalloff) + ", edge " + std::to_string(lx->defaultEdge) + ", shape mode " + std::to_string(lx->shapeMode));
	lx->scanner.reset(fw, fh, st.cell);
	int ow = objW, oh = objH;
#ifdef FUSION_INTERNAL_ACCESS
	lx->winW = rhPtr->rh3.rh3WindowSx;
	lx->winH = rhPtr->rh3.rh3WindowSy;
	ow = lx->winW; oh = lx->winH;       // the object always covers the window; no need to size it in the editor
#endif
	// Manual display: without a size Fusion never calls Display() (field notes).
	if (ow > 0 && oh > 0) { rdPtr->get_rHo()->SetSize(ow, oh); lx->objW = ow; lx->objH = oh; }
	crumb("init: done, object size " + std::to_string(ow) + "x" + std::to_string(oh));
}

// Once per frame: what the previous frame cost, and every second the rates and the warnings. A warning appears at the
// front of DebugInformation and in LastErrorMessage: Lumen doing more to the machine than it should (disk writes above all: Lumen
// writes a few kilobytes per run, never per frame).
static void hardwareFrame(LumenState& S) {
	auto& H = S.hw;
	const auto now = std::chrono::steady_clock::now();
	if (H.windowStart == std::chrono::steady_clock::time_point{}) { H.windowStart = now; H.diskAtWindow = g_diskBytes; return; }
	const double cost = S.lastRenderMs + S.drawMs;           // Handle + Display of the previous frame
	H.cpuSum += cost; H.cpuMax = (std::max)(H.cpuMax, cost); ++H.frames;
	const double secs = std::chrono::duration<double>(now - H.windowStart).count();
	if (secs < 1.0) return;
	H.cpuAvg = H.frames ? H.cpuSum / H.frames : 0; H.cpuWorst = H.cpuMax;
	H.gpuMBps = H.gpuWindow / secs / 1e6; H.gpuKBPerPass = H.passesWindow ? H.gpuWindow / 1024.0 / H.passesWindow : 0;
	H.passesPerSec = H.passesWindow / secs;
	H.diskSecond[H.diskIdx] = g_diskBytes - H.diskAtWindow; H.diskAtWindow = g_diskBytes; H.diskIdx = (H.diskIdx + 1) % 60;
	H.diskLastMinute = 0; for (std::uint64_t b : H.diskSecond) H.diskLastMinute += b;
	H.cpuSum = H.cpuMax = 0; H.frames = 0; H.gpuWindow = 0; H.passesWindow = 0; H.windowStart = now;
	++H.windows;
	std::string w;
	char t[256];
	if (H.diskLastMinute > 64 * 1024) {
		std::snprintf(t, sizeof t, "WARNING disk: Lumen wrote %.0f KB in the last minute; it should write a few KB per run. Turn off \"Write log files\" and report this. ", H.diskLastMinute / 1024.0);
		w += t;
	}
	if (H.windows > 3) {                                     // the first seconds include start-up work (shapes, first rays)
		if (H.gpuMBps > 500) {
			std::snprintf(t, sizeof t, "WARNING graphics card: Lumen sends %.0f MB per second. A larger lightmap pixel size or frame skipping lowers it. ", H.gpuMBps);
			w += t;
		}
		if (H.cpuAvg > 4.0) {
			std::snprintf(t, sizeof t, "WARNING processor: Lumen takes %.1f ms per frame. Fewer shadow rays per light, a larger lightmap pixel size or frame skipping lowers it. ", H.cpuAvg);
			w += t;
		}
	}
	if (S.engine.gpuMode() && S.engine.stats().lightsVisible > lumen::kGpuMaxLights) {
		std::snprintf(t, sizeof t, "WARNING lights: %d lights are on screen, the graphics card draws the first %d. ", S.engine.stats().lightsVisible, lumen::kGpuMaxLights);
		w += t;
	}
	if (!w.empty() && w != H.warnings) S.lastError = w;
	H.warnings = w;
}

REFLAG Extension::LumenHandle() {
	if (!lx) return (REFLAG)0;
	LumenState& S = *lx;
	++S.handles;
	{   // the game's clock for fades (area lights)
		const auto now = std::chrono::steady_clock::now();
		if (S.clockAt.time_since_epoch().count()) S.engine.advanceTime((std::min)(0.25, std::chrono::duration<double>(now - S.clockAt).count()));
		S.clockAt = now;
	}
	hardwareFrame(S);
	refreshCrashSnapshot(*this, false);
	static int handleCalls = 0;
	if (handleCalls < 3) crumb("handle #" + std::to_string(++handleCalls));
	const auto t0 = std::chrono::steady_clock::now();
#ifdef FUSION_INTERNAL_ACCESS
	S.winW = rhPtr->rh3.rh3WindowSx;
	S.winH = rhPtr->rh3.rh3WindowSy;
	const int fw = rhPtr->rhFrame->hdr.Width, fh = rhPtr->rhFrame->hdr.Height;
	if (fw != S.frameW || fh != S.frameH) {
		S.frameW = fw; S.frameH = fh;
		S.engine.resizeFrame(fw, fh, cellFor(fw, fh, S.precisionRequested, S.engine.grid().layerCount(), &S.precisionNote));
		for (auto& kv : S.extCasters) { kv.second.tiles.clear(); kv.second.tilesX = kv.second.tilesY = 0; kv.second.read = false; kv.second.solidCells = 0; }
		S.backdropReset = true;                          // the grid was cleared, backdrops included
	}
#endif
	if (S.winW != S.objW || S.winH != S.objH) {   // window size changed: keep the object covering it
		rdPtr->get_rHo()->SetSize(S.winW, S.winH);
		S.objW = S.winW; S.objH = S.winH;
		S.forceRedraw = true;
	}
	lumen::View v;
	v.camX = rhPtr->get_WindowX();
	v.camY = rhPtr->get_WindowY();
	v.width = S.winW;
	v.height = S.winH;

	S.movesAtHandle = S.engine.movesVersion();   // objects or attached lights moved since: never skipped (below)
	S.engine.updateAttachments([this](long o, float& x, float& y) { return objPos(*this, o, x, y); });
	updateLightImages(*this, S);
	if (!S.emitters.empty()) updateEmitters(*this, S);
	updateExtCasters(*this, S);
	S.engine.updateCasters([this, &S](long o, lumen::CasterInfo& ci) { return objCaster(*this, S, o, ci); });
	scanBackdrops(*this, S, v);
	// area lights: backdrop space not read yet counts as closed (the fill grows in as it is read; a new fill needs no wait)
	if (S.backdropObstacles) { const lumen::BackdropScanner* sc = &S.scanner; S.engine.setAreaUnread([sc](int px, int py) { return sc->unread(px, py); }); }
	else S.engine.setAreaUnread(nullptr);
	// a new light waits until the backdrops in its reach are read (else it shines through them for a few frames)
	// (only where backdrops are being read: the readable area is known from the first frame's scan on)
	if (S.backdropObstacles && !S.bdBase.empty()) { LumenState* sp = &S; S.engine.setWallsReady([sp](const lumen::IRect& r) { return sp->scanner.readIn(r, sp->bdBase); }); }
	else S.engine.setWallsReady(nullptr);

	// Light calculation frame skipping: right after an expensive update (calculation + upload), up to frameSkipMax frames
	// neither recalculate nor upload, as long as the last upload still covers the window. Pending changes are kept by the
	// engine and shown at the next frame that runs.
	bool changed = false;
	S.handleView = v; S.handleRendered = false; S.handleSkipped = false;
	// Never while an object casting a shadow or carrying a light moved since the last frame (read just above: Fusion can
	// move objects before this as well as after it), else its shadow stayed behind it for as many frames as were skipped.
	if (S.frameSkipMax > 0 && S.skipLeft > 0 && !S.maskDirty && texMethod(S) && S.gfx && S.gfx->uploaded &&
		S.engine.movesVersion() == S.movesAtHandle && uploadCoversView(S, v.camX, v.camY)) {
		--S.skipLeft; ++S.framesSkipped;
		S.handleSkipped = true;   // the display still catches up with objects that move after this (LumenDisplay)
	} else {
		S.handleRendered = true;
		changed = S.engine.render(v);
		S.lastCalcMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
	}
	if (changed) S.maskDirty = true;
	const bool camMoved = v.camX != S.lastCamX || v.camY != S.lastCamY;
	// Ambient only: the uploaded picture is one colour, so scrolling just moves it to cover the window again (no new
	// lightmap, no upload, no GPU pass).
	if (!changed && camMoved && S.engine.uniformOutput() && S.gfx && S.gfx->uploaded && !S.maskDirty &&
		texMethod(S)) {
		LumenGfx& G = *S.gfx;
		const int d = S.engine.settings().divisor;
		G.texOriginX = v.camX - (G.mw * d - S.winW) / 2;
		G.texOriginY = v.camY - (G.mh * d - S.winH) / 2;
		++S.uniformMoves;
	}
	if (camMoved) Runtime.SetPosition(v.camX, v.camY);   // keeps Fusion treating the object as on screen
	S.lastCamX = v.camX; S.lastCamY = v.camY;
	S.lastRenderMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
	// (Direct3D modes: also whenever objects cast shadows or carry lights, as they may move after this, in the events: the
	// display catches up with them (LumenDisplay), and Fusion redraws the whole window there anyway)
	const bool movers = texMethod(S) && !S.softwareDisplay && (S.engine.casterCount() > 0 || S.engine.lightCount() > 0);
	const bool redraw = changed || camMoved || S.forceRedraw || movers;
	S.forceRedraw = false;
	// Standard display mode: Fusion redraws only the zones that changed (around moving objects) and keeps the rest of the
	// window from the last frame. Lumen darkens the whole window on every draw, so on the kept parts the darkness piled up
	// frame after frame (black screen, lighter boxes around moving objects, stripes where parts were copied to the screen).
	// A full redraw each frame gives Lumen a fresh picture to draw on. Direct3D modes redraw everything anyway.
	S.drawsLastFrame = (int)(S.draws - S.drawsAtHandle);
	S.drawsAtHandle = S.draws;
	// Only on frames where Lumen's picture changes: on the others Fusion has nothing to redraw and keeps the finished frame.
	// If Fusion draws Lumen on such a frame anyway (it does when objects move under it, in some setups), that frame would
	// darken the kept picture once more, so from then on every frame is redrawn.
	if (S.softwareDisplay && S.frameTrace.size() < 150) {   // per frame: A = full redraw asked, then how many draws followed
		S.frameTrace += S.redisplayAsked ? 'A' : '-';
		S.frameTrace += std::to_string(S.drawsLastFrame);
		S.frameTrace += ' ';
	}
	S.askedPrev = S.redisplayAsked;
	S.redisplayAsked = false;
	if (S.softwareDisplay && !S.softActive && (redraw || S.alwaysRedisplay)) { Runtime.Redisplay(); ++S.redisplays; S.redisplayAsked = true; }
	return redraw ? REFLAG::DISPLAY : (REFLAG)0;
}

// Fusion's frame surface. DarkEdif's CreateFromMainWindow wraps it once per run, in a static, and returns that wrapper from
// then on; after "Restart the current frame" nothing was drawn (the scene showed fully lit), which fits a window surface
// that Fusion rebuilt while the static still pointed at the old one. So the current surface is fetched on every draw
// (WinGetSurface, what CreateFromMainWindow itself calls) and wrapped again whenever it changes.
static Surface& frameSurface(Extension& e, LumenState& S) {
	Surface& cached = Surface::CreateFromMainWindow(e.rhPtr);   // still called once: it fills DarkEdif's driver info
#ifdef _WIN32
	cSurface* cur = WinGetSurface((int)Edif::SDK->mV->mvIdEditWin);
	if (cur && cur->IsValid()) {
		// SurfaceDriver is not in version order (DIB, WinGDI, DirectDraw, Bitmap, 3DFX, Direct3D9, Direct3D8, Direct3D11): everything
		// below Direct3D9 is a software mode. (A test "below Direct3D8", as DarkEdif uses, also catches Direct3D 9.)
		S.softwareDisplay = cur->GetDriver() < (int)SurfaceDriver::Direct3D9;
		if (!S.gfx->frame || S.gfx->frameSurf != cur) {
			if (S.gfx->frameSurf && S.gfx->frameSurf != cur) { ++S.frameSurfaceChanges; crumb("display: the frame surface changed, wrapping the new one"); }
			S.gfx->frame = std::make_unique<Surface>(e.rhPtr, cur, true);
			S.gfx->frameSurf = cur;
		}
		return *S.gfx->frame;
	}
#endif
	return cached;
}

// ------------------------------------------------------------------ Standard display mode: Lumen blends into the frame
// Fusion's software blit of a window-sized texture took about 3 ms, and it needed a full redraw every frame (Fusion calls
// Lumen's draw routine every frame without redrawing what is under it). Instead Lumen locks the frame's pixels and blends
// the lightmap in itself, keeping a copy of the scene without Lumen (lumen::SoftCompositor), on its worker threads.
#ifdef _WIN32
// In Standard mode Fusion copies only the zones it knows about from the frame to the screen; whatever Lumen changes
// elsewhere must be added as a zone, or the screen keeps showing the old pixels there. Exported by mmfs2 (_WinAddZone@8),
// not declared by DarkEdif.
extern "C" FusionAPIImport void FusionAPI WinAddZone(int idWin, RECT* rc);

static bool softMeasure(LumenGfx& G, cSurface* fs, int w, int h) {
	// Measured once with probe pixels: known values written at the start of memory rows 0 and (height - 1), read back with
	// GetPixel at the top and bottom of the screen, then the old bytes are put back. (Comparing the picture itself could
	// not decide when the top and bottom rows look the same, and retrying locked the frame on every frame.)
	(void)w; (void)h;
	G.softLayout = -1;                                   // whatever happens below, never measured twice
	const int depth = fs->GetDepth();
	if (depth != 24 && depth != 32) { G.softNote = "colour depth " + std::to_string(depth); return false; }
	const int bpp = depth / 8, P = fs->GetPitch(), sw = fs->GetWidth(), sh = fs->GetHeight();
	if (sw < 1 || sh < 2 || std::abs(P) < sw * bpp) { G.softNote = "pitch too small"; return false; }
	std::uint8_t* buf = fs->LockBuffer();
	if (!buf) { G.softNote = "LockBuffer gave no memory"; return false; }
	std::uint8_t* r0 = buf;
	std::uint8_t* rl = buf + (std::ptrdiff_t)P * (sh - 1);
	std::uint8_t keep0[3], keepL[3];
	std::memcpy(keep0, r0, 3); std::memcpy(keepL, rl, 3);
	r0[0] = 11; r0[1] = 22; r0[2] = 33;
	rl[0] = 44; rl[1] = 55; rl[2] = 66;
	fs->UnlockBuffer(buf);
	COLORREF top = 0, bottom = 0;
	fs->GetPixel(0, 0, top); fs->GetPixel(0, sh - 1, bottom);
	buf = fs->LockBuffer();
	if (buf) { std::memcpy(buf, keep0, 3); std::memcpy(buf + (std::ptrdiff_t)P * (sh - 1), keepL, 3); fs->UnlockBuffer(buf); }
	bool topDown, isBgr;
	if (top == RGB(33, 22, 11) && bottom == RGB(66, 55, 44)) { topDown = true; isBgr = true; }
	else if (top == RGB(11, 22, 33) && bottom == RGB(44, 55, 66)) { topDown = true; isBgr = false; }
	else if (top == RGB(66, 55, 44) && bottom == RGB(33, 22, 11)) { topDown = false; isBgr = true; }
	else if (top == RGB(44, 55, 66) && bottom == RGB(11, 22, 33)) { topDown = false; isBgr = false; }
	else {
		char b[96]; std::snprintf(b, sizeof b, "pixel layout not recognised (top %06lX, bottom %06lX)", (unsigned long)top, (unsigned long)bottom);
		G.softNote = b; crumb(std::string("soft: ") + b); return false;
	}
	G.softTopDown = topDown; G.softR = isBgr ? 2 : 0; G.softG = 1; G.softB = isBgr ? 0 : 2;
	G.softLayout = 1;
	G.softNote = std::string(topDown ? "top-down " : "bottom-up ") + std::to_string(depth) + "-bit " + (isBgr ? "BGR" : "RGB");
	crumb("soft: " + G.softNote);
	return true;
}

static bool drawSoft(Extension& e, LumenState& S, Surface& D) {
	LumenGfx& G = *S.gfx;
	cSurface* fs = D.surf;
	if (!fs || G.softLayout < 0) return false;
	const int sw = fs->GetWidth(), sh = fs->GetHeight();
	const int w = (std::min)(S.winW, sw), h = (std::min)(S.winH, sh);
	const int mw = S.engine.mapWidth(), mh = S.engine.mapHeight();
	const std::vector<std::uint32_t>& px = S.engine.pixels();
	if (w <= 0 || h <= 0 || px.size() != (size_t)mw * mh || mw <= 0) return false;
	if (G.softLayout == 0 && !softMeasure(G, fs, w, h)) return false;
	std::uint8_t* buf = fs->LockBuffer();
	if (!buf) { G.softNote = "LockBuffer gave no memory"; G.softLayout = -1; return false; }
	const int P = fs->GetPitch();
	lumen::SoftTarget t;
	t.row0 = G.softTopDown ? buf : buf + (std::ptrdiff_t)P * (sh - 1);
	t.pitch = G.softTopDown ? P : -P;
	t.bpp = fs->GetDepth() / 8; t.r = G.softR; t.g = G.softG; t.b = G.softB; t.width = w; t.height = h;
	const int camX = e.rhPtr->get_WindowX(), camY = e.rhPtr->get_WindowY();
	lumen::SoftLightmap m;
	m.px = px.data(); m.width = mw; m.height = mh; m.stride = mw; m.divisor = S.engine.settings().divisor;
	m.offX = camX - S.engine.originPxX(); m.offY = camY - S.engine.originPxY();
	const long composes = S.engine.stats().composes;
	G.soft.compose(t, m, camX, camY, G.softComposes == composes,
		[&](int n, const std::function<void(int, int)>& fn) { S.engine.parallelFor(n, 16, fn); });
	fs->UnlockBuffer(buf);
	G.softComposes = composes;
	// Screen update: one zone per band of 16 rows, around the columns whose result changed.
	const std::vector<int>& x0s = G.soft.dirtyX0();
	const std::vector<int>& x1s = G.soft.dirtyX1();
	S.softZones = 0; S.softZonePixels = 0;
	const int idWin = (int)Edif::SDK->mV->mvIdEditWin;
	for (int y0 = 0; y0 < h; y0 += 16) {
		const int y1 = (std::min)(h, y0 + 16);
		int l = w, r = 0;
		for (int y = y0; y < y1; ++y) if (x1s[(size_t)y] > 0) { l = (std::min)(l, x0s[(size_t)y]); r = (std::max)(r, x1s[(size_t)y]); }
		if (r <= l) continue;
		RECT rc = { l, y0, r, y1 };
		if (S.softFullZone) { rc.left = 0; rc.right = w; }
		WinAddZone(idWin, &rc);
		++S.softZones; S.softZonePixels += (long)(rc.right - rc.left) * (y1 - y0);
	}
	return true;
}
#else
static bool drawSoft(Extension&, LumenState&, Surface&) { return false; }
#endif

REFLAG Extension::LumenDisplay() {
	if (!lx) return (REFLAG)0;
	LumenState& S = *lx;
	struct DrawTimer {   // how long Lumen's draw takes (DebugInformation "draw")
		LumenState& S; std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
		~DrawTimer() { S.drawMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); }
	} drawTimer{ S };
	static int displayCalls = 0;
	const bool logIt = displayCalls < 3;
	if (logIt) { ++displayCalls; crumb("display #" + std::to_string(displayCalls) + ": begin"); }
	if (S.engine.mapWidth() <= 0 || (S.engine.pixels().empty() && !S.engine.gpuMode())) return (REFLAG)0;
	if (S.handleRendered || S.handleSkipped) {
		// Catch up with what moved after Handle: Fusion runs the events and the objects' movements after the extensions'
		// Handle, so attached lights and object shadows used the objects' positions from before them (a frame behind,
		// clearly so at low frame rates). Only what changed is worked out again. On a frame whose light calculation is
		// skipped (frame skipping) only objects or attached lights that moved are: else the shadow stayed where the
		// object was, for as many frames as were skipped.
		S.engine.updateAttachments([this](long o, float& x, float& y) { return objPos(*this, o, x, y); });
		S.engine.updateCasters([this, &S](long o, lumen::CasterInfo& ci) { return objCaster(*this, S, o, ci); });
		if ((S.handleRendered || S.engine.movesVersion() != S.movesAtHandle) && S.engine.render(S.handleView)) { S.maskDirty = true; ++S.displayCatchUps; }
		S.handleRendered = S.handleSkipped = false;
	}
	lumenSyncGpuGrids(S);
	if (S.softwareDisplay && S.softDrawing && S.gfx && !S.engine.gpuMode()) {
		Surface& D = frameSurface(*this, S);
		const bool was = S.softActive;
		S.softActive = drawSoft(*this, S, D);
		if (S.softActive) {
			++S.draws; ++S.softDraws;
			S.maskDirty = false;                         // no texture to upload: the pixels are blended straight in
			return (REFLAG)0;
		}
		if (was) { S.gfx->soft.reset(); S.maskDirty = true; S.forceRedraw = true; crumb("soft: stopped (" + S.gfx->softNote + "), Fusion draws again"); }
	}
	if (S.maskDirty) {
		// The optional cap on uploads per second (frame skipping happens in LumenHandle). A deferred upload keeps the old
		// textures, so it only happens while they still cover the window.
		const auto now = std::chrono::steady_clock::now();
		bool defer = false;
		if (texMethod(S) && S.gfx && S.gfx->uploaded && uploadCoversView(S, rhPtr->get_WindowX(), rhPtr->get_WindowY()) &&
			S.maxUploadsPerSec > 0 && std::chrono::duration<double>(now - S.lastUpload).count() < 1.0 / S.maxUploadsPerSec) { defer = true; ++S.uploadsDeferred; }
		if (defer) S.forceRedraw = true;
		else {
			rebuildMask(*this, S); S.maskDirty = false; S.lastUpload = now;
			// frames to skip next: enough to keep calculation + upload near 4 ms per frame on average, at most frameSkipMax
			const double cost = S.lastMaskMs + S.lastCalcMs;
			S.skipLeft = (S.frameSkipMax > 0 && texMethod(S) && S.lastUploads > 0) ? (std::min)(S.frameSkipMax, (int)std::ceil(cost / 4.0) - 1) : 0;
			if (S.skipLeft < 0) S.skipLeft = 0;
		}
	}
	if (!S.gfx || (S.strategy == M_RECTS ? !S.gfx->dot : texMethod(S) ? !S.gfx->uploaded : !S.gfx->mask)) return (REFLAG)0;
	LumenGfx& G = *S.gfx;

	if (logIt) crumb("display: getting frame surface");
	Surface& D = frameSurface(*this, S);
	++S.draws;
	if (S.softwareDisplay) {
		// Standard mode. Fusion also draws Lumen when it redraws a small zone (around an object that moved or changed, an
		// fps counter for example), on frames where Lumen asked for nothing. If it clips drawing to that zone there, the
		// zone was redrawn fresh and drawing over it is right, so no full redraw is needed. If it does not clip, the whole
		// kept picture would be darkened again, so from then on every frame is redrawn.
		int cx = 0, cy = 0, cw = 0, ch = 0;
#ifdef _WIN32
		if (D.surf) D.surf->GetClipRect(cx, cy, cw, ch);
#endif
		char clip[96]; std::snprintf(clip, sizeof clip, "%d,%d %dx%d", cx, cy, cw, ch);
		const bool partial = cw > 0 && ch > 0 && (cw < S.winW || ch < S.winH);
		if (S.redisplayAsked) S.clipFull = clip;
		else {
			S.clipZone = clip;
			if (partial) ++S.zoneDraws;
			// A full redraw asked for in the frame before may arrive one frame late; that draw is on a fresh picture too.
			else if (!S.alwaysRedisplay && S.redisplays > 0 && !S.askedPrev) {
				S.alwaysRedisplay = true;
				crumb(std::string("display: Fusion drew Lumen without a full redraw and without clipping (clip ") + clip + "), redrawing every frame from now on");
			}
		}
		static int clipLogs = 0;
		if (clipLogs < 8) { ++clipLogs; crumb(std::string("display: standard mode, ") + (S.redisplayAsked ? "full redraw" : "unasked") + ", clip " + clip); }
	}
	// Camera read at draw time (no one-tick lag); the lightmap itself was built in Handle().
	const int d = S.engine.settings().divisor;
	const int ox = S.engine.originPxX() - rhPtr->get_WindowX(), oy = S.engine.originPxY() - rhPtr->get_WindowY();
	BlitOptions flags = BlitOptions::None;
	if (optCopyAlpha(S)) flags = flags | BlitOptions::CopyAlpha;
	if (optSmooth(S)) flags = flags | BlitOptions::AntiAliasing;
	if (S.strategy == M_GPU) {
#if defined(_WIN32) && defined(FUSION_INTERNAL_ACCESS)
		const int tx = G.texOriginX - rhPtr->get_WindowX(), ty = G.texOriginY - rhPtr->get_WindowY();
		if (logIt) crumb("display: gpu texture blit " + std::to_string(G.mw) + "x" + std::to_string(G.mh));
		if (G.gpuRT && D.surf)
			G.gpuRT->Stretch(*D.surf, tx, ty, G.mw * d, G.mh * d, 0, 0, G.mw, G.mh,
				optTransparent(S) ? BMODE_TRANSP : BMODE_OPAQUE, BOP_COPY, 0, (ULONG)flags);
#endif
	} else if (S.strategy == M_DIRECT) {
		// the part of the direct texture that was last written (the visible part of the lightmap), stretched over the window
		const int tx = G.texOriginX - rhPtr->get_WindowX(), ty = G.texOriginY - rhPtr->get_WindowY();
		const Rect src(G.directSrcX, G.directSrcY, G.directSrcX + G.mw, G.directSrcY + G.mh);
		const Rect dst(tx, ty, tx + G.mw * d, ty + G.mh * d, true);
		if (logIt) crumb("display: direct texture blit " + std::to_string(G.mw) + "x" + std::to_string(G.mh));
		if (G.directTex) G.directTex->CopySection(src, D, dst, optTransparent(S), flags, BlitOperation::Copy, 0);
	} else if (S.strategy == M_RECTS) {
		if (logIt) crumb("display: rectangles " + std::to_string(G.runs.size()));
		const Rect one(0, 0, 1, 1);
		const BlitOptions rectFlags = flags;
		for (const Run& r : G.runs) {
			const double opacity = (double)r.q / S.levels;
			int coef = (int)std::lround((S.invertBlend ? opacity : 1.0 - opacity) * 128.0);   // Fusion's convention: 0 = opaque
			coef = (std::max)(0, (std::min)(128, coef));
			const Rect dst(ox + r.x0 * d, oy + r.y0 * d, ox + r.x1 * d, oy + r.y1 * d, true);
			G.dot->CopySection(one, D, dst, optTransparent(S), rectFlags, BlitOperation::Blend, (std::uint8_t)coef);
		}
	} else {
		// Rect(l, t, r, b) rejects negative coordinates unless allowNeg is true, and our destination can start off screen.
		const Rect src(0, 0, G.mw, G.mh);
		const Rect dst(ox, oy, ox + S.engine.blitWidth(), oy + S.engine.blitHeight(), true);
		if (logIt) crumb("display: blit " + std::to_string(G.mw) + "x" + std::to_string(G.mh) + " -> (" + std::to_string(ox) + "," + std::to_string(oy) + ") flags " + std::to_string((int)flags));
		G.mask->CopySection(src, D, dst, true, flags, BlitOperation::Copy, 0);
	}
	if (logIt) crumb("display: draw done");
	if (S.shapeState == 1 && S.shapeExtracted) { markShape("ok"); S.shapeState = 2; crumb("shape: confirmed"); }
	if (!S.strategyConfirmed) {   // the method survived a complete draw: remember it
		S.strategyConfirmed = true;
		if (S.forcedStrategy < 0) markMethod("ok", S.strategy);
		crumb(std::string("method: confirmed ") + methodName(S.strategy));
	}
	return (REFLAG)0;
}

#include "LumenExt_Events.inl"

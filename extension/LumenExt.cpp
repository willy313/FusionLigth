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

static_assert(sizeof(TCHAR) == sizeof(wchar_t), "Lumen is built for the Unicode configurations only");
#ifdef _WIN32
// Older .mfa files: DarkEdif moves an object to a new Extension::Version only when EDITDATA can copy what stands before its
// properties (ci/assemble.py adds the function to Common.hpp). Without it those files fail with "EDITDATA upgrade failed".
static_assert(std::is_invocable_r<bool, decltype(EDITDATA::MigrateMiddle), mv*, const EDITDATA* const, EDITDATA* const>::value,
	"EDITDATA needs MigrateMiddle: see ci/assemble.py");
#endif

// Surface and BlitOptions live in the DarkEdif namespace in this SDK.
using namespace DarkEdif;

// Fusion colours (COLORREF) are 0x00BBGGRR; Lumen's are 0xRRGGBB.
static std::uint32_t fromColorRef(std::uint32_t c) { return ((c & 0xFF) << 16) | (c & 0xFF00) | ((c >> 16) & 0xFF); }
static std::uint32_t toColorRef(std::uint32_t c) { return fromColorRef(c); }   // the same swap both ways
static std::uint32_t rgbFrom(int r, int g, int b) {
	auto c = [](int v) { return (std::uint32_t)(std::max)(0, (std::min)(255, v)); };
	return (c(r) << 16) | (c(g) << 8) | c(b);
}

// The parts, in order (one source file; see each part's first line):
#include "LumenExt_Diagnostics.inl"
#include "LumenExt_Output.inl"
#include "LumenExt_Casters.inl"
#include "LumenExt_LightImages.inl"
#include "LumenExt_Backdrops.inl"

// ------------------------------------------------------------------ frame loop

static int lumenLayer(int n) { return (std::max)(0, (std::min)(1000, n)); }   // Lumen layers start at 0, the usual one

// Start of a frame: the editor properties (read by title in the generated LumenCtor.inc), the engine and the object size.
void Extension::LumenInit(float ambientPercent, int ambientColor,
	bool backdropObstacles, bool exactShapes,
	float pixelSize, float maxRays, float shadowPrecision, bool coloredLights, float frameSkipping, float imageMemoryMB,
	bool sendErrorsToOutput, int objW, int objH) {
	crumb("init: begin");
	lumen::Engine::Settings st;
	const int ps = (int)std::lround(pixelSize);
	st.divisor = (ps >= 1 && ps <= 16) ? ps : 2;
	const int mr = (int)std::lround(maxRays);
	st.maxRays = mr >= 32 ? (std::min)(lumen::kGpuMaxRays, mr) : 1024;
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
	lx->sendErrors = sendErrorsToOutput;
	lx->precisionRequested = precReq; lx->precisionNote = precNote;
	if (precNote.find("requested") != std::string::npos) report(*lx, "Shadow " + precNote.substr(7) + ": the finer size needs more memory than Lumen's 64 MB budget for walls on this frame size");
	lx->backdropObstacles = backdropObstacles;
	lx->engine.setAmbient((std::max)(0.0f, (std::min)(100.0f, ambientPercent)) / 100.0f);
	lx->engine.setAmbientColor(fromColorRef((std::uint32_t)ambientColor));
	lx->shapeMode = exactShapes ? 1 : 0;
	lx->engine.setTintEnabled(coloredLights);
	lx->frameSkipMax = (std::max)(0, (std::min)(10, (int)frameSkipping));
	lx->imageCacheLimit = (std::size_t)((imageMemoryMB >= 1 ? (std::min)(4096.0f, imageMemoryMB) : 32.0f) * 1048576.0f);
	crumb("init: ambient " + std::to_string((int)ambientPercent) + " percent, fade " + std::to_string(lx->defaultFalloff) + ", edge " + std::to_string(lx->defaultEdge) + ", shape mode " + std::to_string(lx->shapeMode));
	lx->scanner.reset(fw, fh, st.cell);
	int ow = objW, oh = objH;
#ifdef FUSION_INTERNAL_ACCESS
	lx->winW = rhPtr->rh3.rh3WindowSx;
	lx->winH = rhPtr->rh3.rh3WindowSy;
	ow = lx->winW; oh = lx->winH;       // the object always covers the window; no need to size it in the editor
#endif
	// Manual display: without a size Fusion never calls Display() (field notes).
	if (ow > 0 && oh > 0) { rdPtr->get_rHo()->SetSize(ow, oh); lx->objW = ow; lx->objH = oh; }
	lx->ext = this;
	crumb("init: done, object size " + std::to_string(ow) + "x" + std::to_string(oh));
}

// Once per frame: what the previous frame cost, and every second the rates and the warnings. A warning appears at the
// front of DebugInformation and in LastErrorMessage: Lumen doing more to the machine than it should.
static void hardwareFrame(LumenState& S) {
	auto& H = S.hw;
	const auto now = std::chrono::steady_clock::now();
	if (H.windowStart == std::chrono::steady_clock::time_point{}) { H.windowStart = now; return; }
	const double cost = S.handleMs + S.drawMs;           // Handle + Display of the previous frame
	H.cpuSum += cost; H.cpuMax = (std::max)(H.cpuMax, cost); ++H.frames;
	const double secs = std::chrono::duration<double>(now - H.windowStart).count();
	if (secs < 1.0) return;
	H.cpuAvg = H.frames ? H.cpuSum / H.frames : 0; H.cpuWorst = H.cpuMax;
	H.gpuMBps = H.gpuWindow / secs / 1e6; H.gpuKBPerPass = H.passesWindow ? H.gpuWindow / 1024.0 / H.passesWindow : 0;
	H.passesPerSec = H.passesWindow / secs;
	H.cpuSum = H.cpuMax = 0; H.frames = 0; H.gpuWindow = 0; H.passesWindow = 0; H.windowStart = now;
	++H.windows;
	std::string w, kinds;            // (kinds: which warnings, without their numbers)
	char t[256];
	if (H.windows > 3) {                                     // the first seconds include start-up work (shapes, first rays)
		if (H.gpuMBps > 500) {
			std::snprintf(t, sizeof t, "WARNING graphics card: Lumen sends %.0f MB per second. A larger lightmap pixel size or frame skipping lowers it. ", H.gpuMBps);
			w += t; kinds += "WARNING graphics card ";
		}
		if (H.cpuAvg > 4.0) {
			std::snprintf(t, sizeof t, "WARNING processor: Lumen takes %.1f ms per frame. Fewer shadow rays per light, a larger lightmap pixel size or frame skipping lowers it. ", H.cpuAvg);
			w += t; kinds += "WARNING processor ";
		}
	}
	if (S.engine.stats().lightsVisible > lumen::kGpuMaxLights) {
		std::snprintf(t, sizeof t, "WARNING lights: %d lights are on screen, the graphics card draws the first %d. ", S.engine.stats().lightsVisible, lumen::kGpuMaxLights);
		w += t; kinds += "WARNING lights ";
	}
	if (!w.empty() && w != H.warnings) report(S, w, kinds);
	H.warnings = w;
}

REFLAG Extension::LumenHandle() {
	if (!lx) return (REFLAG)0;
	LumenState& S = *lx;
	const OutsideEvents outside(S);
	++S.handles;
	{   // the game's clock for fades (area lights)
		const auto now = std::chrono::steady_clock::now();
		if (S.clockAt.time_since_epoch().count()) S.engine.advanceTime((std::min)(0.25, std::chrono::duration<double>(now - S.clockAt).count()));
		S.clockAt = now;
	}
	hardwareFrame(S);
	sendErrors(*this, S);
	while (!S.created.empty() && S.created.front().frame + 2 < S.handles) S.created.pop_front();   // (their event has run)
	refreshCrashSnapshot(S, false);
	if ((S.handles & 63) == 0) {   // what was set for objects that are gone by now
		auto exists = [this](long o) { return Runtime.RunObjPtrFromFixed((int)o) != nullptr; };
		S.engine.dropObjectHeights(exists);
		for (auto it = S.objectLayers.begin(); it != S.objectLayers.end();) if (exists(it->first)) ++it; else it = S.objectLayers.erase(it);
	}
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
		extReadAgain(S);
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
	updateExtCasters(*this, S, v);
	S.engine.updateCasters([this, &S](long o, lumen::CasterInfo& ci) { return objCaster(*this, S, o, ci); });
	scanBackdrops(*this, S, v);
	// area lights: backdrop space not read yet counts as closed (the fill grows in as it is read; a new fill needs no wait)
	if (S.backdropObstacles) { const lumen::BackdropScanner* sc = &S.scanner; S.engine.setAreaUnread([sc](int px, int py) { return sc->unread(px, py); }); }
	else S.engine.setAreaUnread(nullptr);
	// a new light waits until the backdrops in its reach are read (else it shines through them for a few frames)
	// (only where backdrops are being read: the readable area is known from the first frame's scan on)
	if (S.backdropObstacles && !S.bdBase.empty()) { LumenState* sp = &S; S.engine.setWallsReady([sp](const lumen::IRect& r) { return sp->scanner.readIn(r, sp->bdBase); }); }
	else S.engine.setWallsReady(nullptr);

	// Light calculation frame skipping: right after an expensive update (calculation + graphics card pass), up to
	// frameSkipMax frames neither calculate nor draw, as long as the last picture still covers the window. Changes are kept
	// by the engine and shown at the next frame that runs. Never while an object casting a shadow or carrying a light moved
	// since the last frame (read just above: Fusion can move objects before this as well as after it), else its shadow
	// stayed behind it for as many frames as were skipped.
	bool changed = false;
	S.handleView = v; S.handleRendered = false; S.handleSkipped = false;
	if (S.frameSkipMax > 0 && S.skipLeft > 0 && !S.lightmapChanged && S.engine.movesVersion() == S.movesAtHandle &&
		drawnCoversView(S, v.camX, v.camY)) {
		--S.skipLeft; ++S.framesSkipped;
		S.handleSkipped = true;   // the display still catches up with objects that move after this (LumenDisplay)
	} else {
		S.handleRendered = true;
		changed = S.engine.render(v);
		S.calcMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
	}
	if (changed) S.lightmapChanged = true;
	const bool camMoved = v.camX != S.lastCamX || v.camY != S.lastCamY;
	// Ambient only: the picture is one colour everywhere, so the engine does not draw it again for a scroll; it is just
	// moved to cover the window again.
	if (!changed && camMoved && S.engine.uniformOutput() && S.gfx && S.gfx->drawn && !S.lightmapChanged) {
		LumenGfx& G = *S.gfx;
		const int d = G.pixel;
		G.texOriginX = v.camX - (G.mw * d - S.winW) / 2;
		G.texOriginY = v.camY - (G.mh * d - S.winH) / 2;
	}
	if (camMoved) Runtime.SetPosition(v.camX, v.camY);   // keeps Fusion treating the object as on screen
	S.lastCamX = v.camX; S.lastCamY = v.camY;
	S.handleMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
	// Also whenever objects cast shadows or carry lights, as they may move after this, in the events: the display catches
	// up with them (LumenDisplay).
	const bool movers = S.engine.casterCount() > 0 || S.engine.lightCount() > 0;
	const bool redraw = changed || camMoved || S.forceRedraw || movers;
	S.forceRedraw = false;
	return redraw ? REFLAG::DISPLAY : (REFLAG)0;
}

REFLAG Extension::LumenDisplay() {
	if (!lx) return (REFLAG)0;
	LumenState& S = *lx;
	const OutsideEvents outside(S);
	struct DrawTimer {   // how long Lumen's draw takes (DebugInformation "draw")
		LumenState& S; std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
		~DrawTimer() { S.drawMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); }
	} drawTimer{ S };
	static int displayCalls = 0;
	if (displayCalls < 3) crumb("display #" + std::to_string(++displayCalls));
	if (S.handleRendered || S.handleSkipped) {
		// Catch up with what moved after Handle: Fusion runs the events and the objects' movements after the extensions'
		// Handle, so attached lights and object shadows used the objects' positions from before them (a frame behind,
		// clearly so at low frame rates). Only what changed is worked out again. On a frame whose light calculation is
		// skipped (frame skipping) only objects or attached lights that moved are: else the shadow stayed where the
		// object was, for as many frames as were skipped.
		S.engine.updateAttachments([this](long o, float& x, float& y) { return objPos(*this, o, x, y); });
		S.engine.updateCasters([this, &S](long o, lumen::CasterInfo& ci) { return objCaster(*this, S, o, ci); });
		if ((S.handleRendered || S.engine.movesVersion() != S.movesAtHandle) && S.engine.render(S.handleView)) { S.lightmapChanged = true; ++S.displayCatchUps; }
		S.handleRendered = S.handleSkipped = false;
	}
	lumenSyncGpuGrids(S);
	if (S.lightmapChanged) {
		S.lightmapChanged = false;
		if (drawLightmap(*this, S)) {
			// frames to skip next: enough to keep calculation + drawing near 4 ms per frame on average, at most frameSkipMax
			const double cost = S.gpuMs + S.calcMs;
			S.skipLeft = S.frameSkipMax > 0 ? (std::max)(0, (std::min)(S.frameSkipMax, (int)std::ceil(cost / 4.0) - 1)) : 0;
		} else if (!S.gfx->failed) S.lightmapChanged = true;   // not drawn this time: again at the next draw
	}
	if (!S.gfx || !S.gfx->drawn) return (REFLAG)0;
	Surface& D = frameSurface(*this, S);
	++S.draws;
	showLightmap(*this, S, D);
	return (REFLAG)0;
}

#include "LumenExt_Events.inl"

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

// ------------------------------------------------------------------ breadcrumbs and method memory
// Lumen writes no files unless the game asks: "Create crash report" (written only at a crash) and "Create log file"
// (written once, when called). Breadcrumbs (the steps of risky paths) are kept in memory for both.
// The older always-on files below are off: their properties were removed (the Direct3D 11 path proved reliable), and
// only the hidden debug actions "Set fall back after a crash" / "Set write log files" turn them on:
//  - "Write log files": Lumen-debug-<game>.log, the first steps of every risky path (bounded to 80 lines per run). A hard
//    crash shows no message; the LAST line is the step that crashed. The run before is kept as Lumen-debug-<game>-previous.log.
//  - "Fall back after a crash": Lumen-method-<game>.txt, which drawing method was tried and which was confirmed, so a
//    method that crashed is skipped on the next start.
// Nothing else is written to disk.
static std::string g_fileTag;              // "-<game name>" (letters, digits, - and _), or "" before the name is known
static bool g_logFiles = false, g_crashMemory = false;
static std::filesystem::path tempDir() {
#ifdef _WIN32
	wchar_t b[MAX_PATH + 2] = { 0 };
	const DWORD n = GetTempPathW(MAX_PATH, b);
	return std::filesystem::path(std::wstring(b, n));
#else
	const char* t = std::getenv("TMPDIR");
	return std::filesystem::path(t ? t : "/tmp");
#endif
}
static std::filesystem::path methodFile() { return tempDir() / ("Lumen-method" + g_fileTag + ".txt"); }
static std::filesystem::path logFile(bool previous) { return tempDir() / ("Lumen-debug" + g_fileTag + (previous ? "-previous" : "") + ".log"); }
#ifdef _WIN32
// The game's name as a file name part: letters and digits kept, anything else becomes '_', at most 40 characters.
static void setFileTag(const std::wstring& name) {
	std::string t;
	for (wchar_t c : name) {
		if (t.size() >= 40) break;
		const bool keep = (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') || c == L'-' || c == L'_';
		t += keep ? (char)c : '_';
	}
	while (!t.empty() && t.back() == '_') t.pop_back();
	g_fileTag = t.empty() ? std::string() : "-" + t;
}
#endif
// Everything Lumen writes to disk is counted here (DebugInfo "disk", and a warning when it is more than it should be).
static std::uint64_t g_diskBytes = 0, g_diskWrites = 0;
static void diskWrote(std::uint64_t bytes) { g_diskBytes += bytes; ++g_diskWrites; }
#ifdef LUMEN_MOCK_DIRECT
void lumenTestFiles(bool on) { g_crashMemory = g_logFiles = on; }   // tests of the old always-on files
#endif
static std::deque<std::string> g_recent;     // the last breadcrumbs, for crash reports and log files
static void crumb(const std::string& msg) {
	g_recent.push_back(msg);
	if (g_recent.size() > 60) g_recent.pop_front();
	static int n = 0;
	if (!g_logFiles || n >= 80) return;
	if (n == 0) {                                    // keep the previous run's log: it is the one that shows a crash
		std::error_code ec;
		const auto size = std::filesystem::file_size(logFile(false), ec);
		if (!ec) {
			std::filesystem::copy_file(logFile(false), logFile(true), std::filesystem::copy_options::overwrite_existing, ec);
			if (!ec) diskWrote(size);
		}
	}
	std::ofstream f(logFile(false), n == 0 ? std::ios::trunc : std::ios::app);
	if (f) { f << msg << "\n"; f.flush(); ++n; diskWrote(msg.size() + 1); }
}

// Method numbers are stored in the method file, so they stay: 3 was the PNG texture method, removed (it rewrote a file in the
// temp folder whenever the lighting changed).
enum { M_ALPHA_LOCK = 0, M_ALPHA_SURFACE = 1, M_RECTS = 2, M_RETIRED_PNG = 3, M_DIRECT = 4, M_GPU = 5, M_COUNT = 6 };
static const char* methodName(int m) {
	return m == M_ALPHA_LOCK ? "alpha lock" : m == M_ALPHA_SURFACE ? "alpha surface" : m == M_RECTS ? "rectangles" : m == M_DIRECT ? "direct" : m == M_GPU ? "gpu" : "unset";
}
static const std::string kBuildId = std::string(__DATE__) + " " + __TIME__;   // a new build forgets old verdicts

// The method file starts with "build <id>"; a different build (or a missing header) starts it again. The first access of a
// run also compacts it to the verdicts that matter (per method: confirmed, or tried and never confirmed = crashed), so it
// does not grow from run to run.
static void ensureStateHeader() {
	static std::filesystem::path compacted;          // the file already compacted in this run
	const std::filesystem::path path = methodFile();
	std::vector<std::string> lines;
	{
		std::ifstream f(path);
		std::string line;
		while (std::getline(f, line)) lines.push_back(line);
	}
	if (lines.empty() || lines[0] != "build " + kBuildId) {
		std::ofstream o(path, std::ios::trunc);
		if (o) { o << "build " << kBuildId << "\n"; diskWrote(kBuildId.size() + 7); }
		compacted = path;
		return;
	}
	if (compacted == path) return;
	compacted = path;
	enum { NONE, TRIED, OK };
	int st[M_COUNT] = { NONE }; bool ok[M_COUNT] = { false };
	int shape = NONE; bool shapeOk = false;
	int gst[2] = { NONE, NONE }; bool gok[2] = { false, false };
	static const char* guards[2] = { "ext", "anim" };
	for (size_t i = 1; i < lines.size(); ++i) {
		const std::string& l = lines[i];
		bool done = false;
		for (int g = 0; g < 2 && !done; ++g) {
			const std::string n = guards[g];
			if (l == n + " tried") { gst[g] = TRIED; done = true; }
			else if (l == n + " ok") { gok[g] = true; done = true; }
			else if (l == n + " clean") { gst[g] = NONE; done = true; }
		}
		if (done) continue;
		if (l == "shape tried") shape = TRIED;
		else if (l == "shape ok") shapeOk = true;
		else if (l == "shape clean") shape = NONE;
		else {
			char w[16] = { 0 }; int m = -1;
			if (std::sscanf(l.c_str(), "%15s %d", w, &m) == 2 && m >= 0 && m < M_COUNT) {
				const std::string ws(w);
				if (ws == "tried") st[m] = TRIED; else if (ws == "ok") ok[m] = true; else if (ws == "clean") st[m] = NONE;
			}
		}
	}
	std::string text = "build " + kBuildId + "\n";
	for (int m = 0; m < M_COUNT; ++m) { if (ok[m]) text += "ok " + std::to_string(m) + "\n"; else if (st[m] == TRIED) text += "tried " + std::to_string(m) + "\n"; }
	if (shapeOk) text += "shape ok\n"; else if (shape == TRIED) text += "shape tried\n";
	for (int g = 0; g < 2; ++g) { if (gok[g]) text += std::string(guards[g]) + " ok\n"; else if (gst[g] == TRIED) text += std::string(guards[g]) + " tried\n"; }
	std::ofstream o(path, std::ios::trunc);
	if (o) { o << text; diskWrote(text.size()); }
}
static void markMethod(const char* what, int m) {
	if (!g_crashMemory) return;
	ensureStateHeader();
	std::ofstream f(methodFile(), std::ios::app);
	if (f) { const std::string l = std::string(what) + " " + std::to_string(m) + "\n"; f << l; f.flush(); diskWrote(l.size()); }
}
// Shadow-shape extraction reads Fusion's image bank and mask generator: unverified code, so it is guarded the same way as
// the drawing methods: "shape tried" is written before the first use and "shape ok" after the first complete draw. A tried
// but unconfirmed shape feature means the app died while using it, and shapes stay off (boxes are used instead).
// A method that reported its failure (no crash): the reason, for DebugInfo of later runs, and "clean", so the next start
// tries it again (it may work in another display mode).
static void markFailed(const char* name, int m, const std::string& why) {
	if (!g_crashMemory) return;
	ensureStateHeader();
	std::ofstream f(methodFile(), std::ios::app);
	if (f) { const std::string l = std::string(name) + " failed: " + why + "\nclean " + std::to_string(m) + "\n"; f << l; f.flush(); diskWrote(l.size()); }
}
// The same guard for other new code that reads Fusion's internals: "ext" (other extensions' collision masks) and "anim"
// (animation tables for light images). "<name> tried" before the first use, "<name> ok" after it worked, "<name> clean"
// on a normal end; tried without ok or clean = the app died while using it, and the feature stays off.
static bool guardDisabled(const char* name) {
	if (!g_crashMemory) return false;
	ensureStateHeader();
	std::ifstream f(methodFile());
	const std::string t = std::string(name) + " tried", o = std::string(name) + " ok", c = std::string(name) + " clean";
	std::string line; bool tried = false, ok = false;
	while (std::getline(f, line)) { if (line == t) tried = true; else if (line == o) ok = true; else if (line == c) tried = false; }
	return tried && !ok;
}
static void markGuard(const char* name, const char* what) {
	if (!g_crashMemory) return;
	ensureStateHeader();
	std::ofstream f(methodFile(), std::ios::app);
	if (f) { const std::string l = std::string(name) + " " + what + "\n"; f << l; f.flush(); diskWrote(l.size()); }
}
static bool shapeDisabledByFile() {
	if (!g_crashMemory) return false;
	ensureStateHeader();
	std::ifstream f(methodFile());
	std::string line; bool tried = false, ok = false;
	// "shape clean": a run that tried shapes ended normally before confirming them (closed quickly): not a crash.
	while (std::getline(f, line)) { if (line == "shape tried") tried = true; else if (line == "shape ok") ok = true; else if (line == "shape clean") tried = false; }
	return tried && !ok;
}
static void markShape(const char* what) {
	if (!g_crashMemory) return;
	ensureStateHeader();
	std::ofstream f(methodFile(), std::ios::app);
	if (f) { const std::string l = std::string("shape ") + what + "\n"; f << l; f.flush(); diskWrote(l.size()); }
}
// A method is "bad" when it was tried but never confirmed (the app died while using it).
static std::string g_directHistory, g_gpuHistory;              // what earlier runs of this build said about the direct method (DebugInfo)
// excluded: bit N set = method N failed earlier in this run and must not be chosen again, even if a file says it worked
// (the GPU method is confirmed in Direct3D 11 but fails in other display modes).
static int chooseMethod(unsigned excluded = 0) {
	bool tried[M_COUNT] = { false }, ok[M_COUNT] = { false };
	std::string directFailed, gpuFailed;
	if (g_crashMemory) {
		ensureStateHeader();
		std::ifstream f(methodFile());
		std::string line;
		std::getline(f, line);                                   // header
		while (std::getline(f, line)) {
			if (line.rfind("direct failed: ", 0) == 0) { directFailed = line.substr(15); continue; }
			if (line.rfind("gpu failed: ", 0) == 0) { gpuFailed = line.substr(12); continue; }
			char w[16] = { 0 }; int m = -1;
			if (std::sscanf(line.c_str(), "%15s %d", w, &m) == 2 && m >= 0 && m < M_COUNT) {
				// "clean N": method N reported its failure without crashing (e.g. the GPU method outside Direct3D 11). That
				// depends on the display mode of that run, so the next run may try it again.
				if (std::string(w) == "clean") { tried[m] = false; if (m == M_GPU) gpuFailed.clear(); if (m == M_DIRECT) directFailed.clear(); }
				else if (std::string(w) == "tried") tried[m] = true;
				else if (std::string(w) == "ok") ok[m] = true;
			}
		}
	}
	// Preference order: the GPU method (Direct3D 11 shader), then direct (pixels written into a memory surface and blitted
	// into a texture), then rectangles (needs no alpha at all), then the two alpha-plane writers, which crashed or raised
	// "Unexpected depth 8" on the tested SDK build and stay available through the debug action.
	static const int order[] = { M_GPU, M_DIRECT, M_RECTS, M_ALPHA_LOCK, M_ALPHA_SURFACE };
	const int nOrder = (int)(sizeof order / sizeof order[0]);
	int pick = -1;
	// The first method in order that is confirmed or not tried yet: a method that only failed cleanly in another display mode
	// (the GPU method in a Standard-mode run) gets its turn again before a slower confirmed one.
	for (int i = 0; i < nOrder && pick < 0; ++i)
		if ((ok[order[i]] || !tried[order[i]]) && !(excluded & (1u << order[i]))) pick = order[i];
	if (pick < 0) pick = M_RECTS;                                                           // everything died: most conservative
	if (pick != M_GPU && tried[M_GPU] && !ok[M_GPU])
		g_gpuHistory = gpuFailed.empty() ? "skipped: an earlier run stopped while using it (see Lumen-debug-previous.log)"
		                                 : "skipped: an earlier run reported " + gpuFailed;
	if (pick != M_DIRECT && tried[M_DIRECT] && !ok[M_DIRECT])
		g_directHistory = directFailed.empty() ? "skipped: an earlier run stopped while using it (see Lumen-debug-previous.log)"
		                                      : "skipped: an earlier run reported " + directFailed;
	crumb(std::string("method: chose ") + methodName(pick));
	markMethod("tried", pick);
	return pick;
}

// ------------------------------------------------------------------ graphics
// Darkness reaches the screen by one of three methods (see chooseMethod):
//  0 alpha lock     one black CPU surface with an alpha plane; darkness written through GetAlphaBytes()
//  1 alpha surface  the same surface; darkness written as grey pixels of GetAlphaSurface()
//  2 rectangles     no alpha plane: runs of equal darkness are drawn as stretched 1x1 black blits with a Blend
//                   coefficient (a 1x1 surface stretched with CopySection is confirmed to fill a rectangle on the frame)
// SetPixel moves colour only, never alpha, and SetAlpha() crashed in testing, so neither is used.

LumenState::~LumenState() {
	// The run ends normally (Fusion destroys the object). Whatever was tried but not yet confirmed, because the application
	// was closed before the first complete draw, did not crash: say so, or the next start would skip it as if it had.
	if (strategy >= 0 && !strategyConfirmed && forcedStrategy < 0) markMethod("clean", strategy);
	if (shapeState == 1) markShape("clean");
	if (extGuard == 1) markGuard("ext", "clean");
	if (animGuard == 1) markGuard("anim", "clean");
	delete gfx;
}

// Obstacle grid cell size: 2 px, so shadows hug their casters (with 4 px cells a round backdrop's shadow stood up to 4 px
// proud of it); a big frame would need hundreds of megabytes per layer, so the cell grows to keep the grid at about
// 4 million cells (a 4000 x 4000 frame still gets 2 px).
// The obstacle cell size ("Shadow precision"): the size asked for, or the next larger one if the wall grids would go over
// the memory budget. A wall grid holds 1 byte per cell for each Lumen layer with walls (at least two counted: one layer
// and backdrops). The graphics card's obstacle map (2 bytes per cell) is filled from these grids as it is sent and lives
// only on the card, so it is not counted here.
// LIMITATION: the budget is fixed (no property, by choice); 1 px on a very large frame (10,240 x 6,000 needs about 117 MB)
// is refused and the next size that fits is used, which DebugInfo and LastError report. The layer count is taken when the
// size is chosen (start, frame resize, Set shadow precision); layers that get walls later are not counted, so a scene
// with many walled Lumen layers can go somewhat over the budget.
constexpr double kWallMemoryBudget = 64.0 * 1024 * 1024;
static std::size_t wallBytes(int frameW, int frameH, int cell, int layers) {
	const double cells = std::ceil((double)(std::max)(1, frameW) / cell) * std::ceil((double)(std::max)(1, frameH) / cell);
	return (std::size_t)(cells * (double)(std::max)(2, layers));
}
static int cellFor(int frameW, int frameH, int requested = 2, int layers = 2, std::string* note = nullptr) {
	requested = (std::max)(1, (std::min)(16, requested));
	int c = requested;
	while (c < 64 && (double)wallBytes(frameW, frameH, c, layers) > kWallMemoryBudget) ++c;
	if (note) {
		*note = c == requested ? "shadow precision " + std::to_string(c) + " px"
		                       : "shadow precision " + std::to_string(requested) + " px requested, " + std::to_string(c) + " px used (memory)";
	}
	return c;
}

// Resolved blit options: the debug action's value, or the method's default.
// The methods that end in one GPU texture drawn over the window.
static bool texMethod(const LumenState& S) { return S.strategy == M_DIRECT || S.strategy == M_GPU; }
static bool optTransparent(const LumenState& S) { return S.optTransparent >= 0 ? S.optTransparent != 0 : texMethod(S); }
static bool optCopyAlpha(const LumenState& S)   { return S.optCopyAlpha >= 0 ? S.optCopyAlpha != 0 : texMethod(S); }   // the flag the notes use for textures
static bool optSmooth(const LumenState& S)      { return S.optSmooth >= 0 ? S.optSmooth != 0 : S.strategy != M_RECTS; }

static void ensureMask(Extension& e, LumenState& S, int mw, int mh) {
	if (!S.gfx) S.gfx = new LumenGfx();
	LumenGfx& G = *S.gfx;
	if (G.mask && G.mw == mw && G.mh == mh) return;
	crumb("mask: create " + std::to_string(mw) + "x" + std::to_string(mh) + " alpha surface");
	G.mask = std::make_unique<Surface>(e.rhPtr, true, false, mw, mh, true);   // alpha = true: per-pixel transparency
	crumb("mask: created, filling RGB black");
	G.mask->FillImageWith(SurfaceFill::Solid(ColorRGB(0, 0, 0)));               // RGB is black everywhere, forever
	G.mw = mw; G.mh = mh;
	crumb(std::string("mask: ready, HasAlpha=") + (G.mask->HasAlpha() ? "1" : "0"));
	S.maskDirty = true;
}

static void ensureDot(Extension& e, LumenState& S) {
	if (!S.gfx) S.gfx = new LumenGfx();
	LumenGfx& G = *S.gfx;
	if (G.dot) return;
	crumb("dot: create 1x1 black surface");
	G.dot = std::make_unique<Surface>(e.rhPtr, true, false, 1, 1, false);
	G.dot->FillImageWith(SurfaceFill::Solid(ColorRGB(1, 1, 1)));   // near-black: safe even if black is a transparent colour key
	crumb("dot: ready");
}

static void buildRuns(LumenState& S) {
	LumenGfx& G = *S.gfx;
	const std::vector<uint32_t>& px = S.engine.pixels();
	const int mw = S.engine.mapWidth(), mh = S.engine.mapHeight();
	const int kLevels = S.levels;
	G.runs.clear();
	std::vector<Run> open;                                   // runs extended by the previous row
	std::map<std::array<int, 3>, size_t> openIdx;
	for (int y = 0; y < mh; ++y) {
		std::vector<Run> next; std::map<std::array<int, 3>, size_t> nextIdx;
		int x = 0;
		while (x < mw) {
			const int a = (int)(px[(size_t)y * mw + x] >> 24);
			const int q = (a * kLevels + 127) / 255;
			int x1 = x + 1;
			while (x1 < mw && ((int)(px[(size_t)y * mw + x1] >> 24) * kLevels + 127) / 255 == q) ++x1;
			if (q > 0) {
				auto it = openIdx.find({ x, x1, q });
				if (it != openIdx.end()) { Run r = open[it->second]; r.y1 = y + 1; open[it->second].q = -1; next.push_back(r); }
				else next.push_back({ x, x1, y, y + 1, q });
				nextIdx[{ x, x1, q }] = next.size() - 1;
			}
			x = x1;
		}
		for (const Run& r : open) if (r.q > 0) G.runs.push_back(r);   // not extended: finished
		open.swap(next); openIdx.swap(nextIdx);
	}
	for (const Run& r : open) G.runs.push_back(r);
	S.runCount = (int)G.runs.size();
}

static void writeAlphaLock(Extension& e, LumenState& S) {
	LumenGfx& G = *S.gfx;
	const std::vector<uint32_t>& px = S.engine.pixels();
	const int mw = G.mw, mh = G.mh;
	static int logged = 0;
	if (logged < 2) { ++logged; crumb("alpha lock: GetAlphaBytes begin"); }
	auto lock = G.mask->GetAlphaBytes();              // locks the alpha plane until `lock` goes out of scope
	std::uint8_t* alpha = *lock;
	const int pitch = G.mask->GetAlphaPitch();
	if (logged <= 2) crumb("alpha lock: locked, pitch " + std::to_string(pitch) + (alpha ? "" : " (NULL pointer)"));
	if (!alpha) { S.lastError = "Lumen could not lock the alpha plane"; return; }
	S.alphaPitch = pitch;
	for (int y = 0; y < mh; ++y) {
		std::uint8_t* row = alpha + (std::ptrdiff_t)y * pitch;
		const uint32_t* src = &px[(size_t)y * mw];
		for (int x = 0; x < mw; ++x) row[x] = (std::uint8_t)(src[x] >> 24);   // 0 = lit (transparent), 255 = opaque black
	}
	if (logged <= 2) crumb("alpha lock: written");
	(void)e;
}

static void writeAlphaSurface(LumenState& S) {
	LumenGfx& G = *S.gfx;
	const std::vector<uint32_t>& px = S.engine.pixels();
	static int logged = 0;
	if (logged < 2) { ++logged; crumb("alpha surface: GetAlphaSurface begin"); }
	auto holder = G.mask->GetAlphaSurface();
	Surface* as = *holder;
	if (logged <= 2) crumb(as ? "alpha surface: got it" : "alpha surface: NULL");
	if (!as) { S.lastError = "Lumen could not get the alpha surface"; return; }
	for (int y = 0; y < G.mh; ++y)
		for (int x = 0; x < G.mw; ++x) {
			const std::uint32_t a = px[(size_t)y * G.mw + x] >> 24;
			as->SetPixel(Point(x, y), (a << 16) | (a << 8) | a, false);   // grey value = alpha
		}
	if (logged <= 2) crumb("alpha surface: written");
}

// One texture for the lightmap, cut down to the part the window shows. The lightmap itself is rounded up to whole tiles
// (128 px: 642 x 386 became 768 x 512), and uploading that padding cost about 60% more pixels on every update. The cut has
// a 2 pixel margin and snaps to a 16 pixel grid, so a camera that moves a little does not force a new upload.
static int floorDivI(int a, int b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }
static void visibleCrop(const LumenState& S, int& x0, int& y0, int& x1, int& y1) {
	const int d = S.engine.settings().divisor, mw = S.engine.mapWidth(), mh = S.engine.mapHeight();
	const int ocx = S.engine.originPxX() / d, ocy = S.engine.originPxY() / d;
	const int K = 16;
	x0 = floorDivI(floorDivI(S.lastCamX, d) - ocx - 2, K) * K;
	y0 = floorDivI(floorDivI(S.lastCamY, d) - ocy - 2, K) * K;
	x1 = (floorDivI(floorDivI(S.lastCamX + S.winW + d - 1, d) - ocx + 2 + K - 1, K)) * K;
	y1 = (floorDivI(floorDivI(S.lastCamY + S.winH + d - 1, d) - ocy + 2 + K - 1, K)) * K;
	x0 = (std::max)(0, (std::min)(mw, x0)); x1 = (std::max)(x0, (std::min)(mw, x1));
	y0 = (std::max)(0, (std::min)(mh, y0)); y1 = (std::max)(y0, (std::min)(mh, y1));
	if (x1 <= x0 || y1 <= y0) { x0 = 0; y0 = 0; x1 = mw; y1 = mh; }
}

// Whether what was uploaded last still covers the window at camera (camX, camY), so the lighting may skip a frame.
static bool uploadCoversView(const LumenState& S, int camX, int camY) {
	const LumenGfx& G = *S.gfx;
	const int d = S.engine.settings().divisor;
	return (G.directTex || G.gpuRT) && camX >= G.texOriginX && camY >= G.texOriginY &&
		camX + S.winW <= G.texOriginX + G.mw * d && camY + S.winH <= G.texOriginY + G.mh * d;
}

// Drops the uploaded texture's record (pixel size changed): the next update uploads again.
static void resetTextures(LumenState& S) {
	if (!S.gfx) return;
	S.gfx->lastFull.clear(); S.gfx->uploaded = false;
}

// ------------------------------------------------------------------ direct method
// The lightmap is written straight into the memory of a Fusion memory surface (colour buffer + alpha plane) and blitted
// into a GPU texture with copy-alpha, which is then drawn over the window. (The removed PNG method encoded, wrote and
// imported a file: in Fusion the import was most of each update, about 7 ms, mostly a fixed cost per texture.)
// Everything except writing into the surface's memory is already used elsewhere (memory surfaces with alpha and Blit
// with copy-alpha for shadow shapes, Fill for the mask-layout measurement, the HWA texture as CreateFromFilePath makes
// it). The memory layout is measured once before use: one byte written at the start of the colour buffer is read back
// with GetPixel at the top and the bottom row (row order, channel order), and one row of alpha at the start of the
// alpha plane is found in Fusion's collision mask of the surface (row order of the alpha plane).
#if defined(_WIN32) && defined(FUSION_INTERNAL_ACCESS)
static void calibrateMaskLayout(LumenState& S);

static bool directMeasure(LumenState& S, cSurface& mem, int w, int h) {
	LumenGfx& G = *S.gfx;
	const int depth = mem.GetDepth();
	if (depth != 24 && depth != 32) { G.directNote = "unexpected colour depth " + std::to_string(depth); return false; }
	lumen::RowLayout c; c.bytesPerPixel = depth / 8; c.pitch = std::abs(mem.GetPitch());
	if (c.pitch < w * c.bytesPerPixel) { G.directNote = "colour pitch too small"; return false; }
	std::uint8_t* buf = mem.LockBuffer();
	if (!buf) { G.directNote = "LockBuffer gave no memory"; return false; }
	buf[0] = 10; buf[1] = 20; buf[2] = 30;
	mem.UnlockBuffer(buf);
	COLORREF top = 0, bottom = 0;
	mem.GetPixel(0, 0, top); mem.GetPixel(0, h - 1, bottom);
	auto order = [&](COLORREF v, bool topDown) {
		if (v == RGB(30, 20, 10)) { c.topDown = topDown; c.r = 2; c.g = 1; c.b = 0; return true; }   // blue byte first
		if (v == RGB(10, 20, 30)) { c.topDown = topDown; c.r = 0; c.g = 1; c.b = 2; return true; }
		return false;
	};
	const bool okColour = order(top, true) || order(bottom, false);
	buf = mem.LockBuffer();
	if (buf) { buf[0] = buf[1] = buf[2] = 0; mem.UnlockBuffer(buf); }
	if (!okColour) { G.directNote = "colour layout not recognised"; return false; }
	G.colourRows = c;

	lumen::RowLayout a; a.bytesPerPixel = 1;
	std::uint8_t* plane = mem.LockAlpha();
	if (!plane) { G.directNote = "LockAlpha gave no memory"; return false; }
	a.pitch = std::abs(mem.GetAlphaPitch());
	if (a.pitch < w) { mem.UnlockAlpha(); G.directNote = "alpha pitch too small"; return false; }
	std::memset(plane, 0, (size_t)a.pitch * h);
	std::memset(plane, 255, (size_t)w);              // buffer row 0 opaque
	mem.UnlockAlpha();
	if (!S.maskCalibrated && S.maskLayoutSetting == 0) calibrateMaskLayout(S);
	bool alphaKnown = false;
	const ULONG n = mem.CreateMask(nullptr, 0);
	if (n > sizeof(sMask) && n < (64u << 20)) {
		std::vector<std::uint32_t> mbuf(n / 4 + 16, 0);
		sMask* m = reinterpret_cast<sMask*>(mbuf.data());
		if (mem.CreateMask(m, 0) == n && m->mkWidth == w && m->mkHeight == h && (size_t)m->mkWidthBytes * h <= n - sizeof(sMask)) {
			const std::uint8_t* bits = reinterpret_cast<const std::uint8_t*>(m) + sizeof(sMask);
			auto rowSet = [&](int y) {
				int cnt = 0;
				for (int x = 0; x < w; ++x) cnt += lumen::maskBit(bits + (size_t)y * m->mkWidthBytes, x, S.maskLayout) != S.maskInvert;
				return cnt * 2 > w;
			};
			const bool t = rowSet(0), b = rowSet(h - 1);
			if (t != b) { a.topDown = t; alphaKnown = true; }
		}
	}
	if (!alphaKnown) a.topDown = c.topDown;         // the mask did not tell (it may not follow alpha): same as the colour rows
	plane = mem.LockAlpha();
	if (plane) { std::memset(plane, 0, (size_t)a.pitch * h); mem.UnlockAlpha(); }
	G.alphaRows = a;
	G.directNote = std::string("colour ") + (c.topDown ? "top-down" : "bottom-up") + " " + std::to_string(depth) + "-bit " +
		(c.r == 2 ? "BGR" : "RGB") + ", alpha " + (a.topDown ? "top-down" : "bottom-up") + (alphaKnown ? " (measured)" : " (assumed)");
	crumb("direct: " + G.directNote);
	return true;
}

static bool directSetup(Extension& e, LumenState& S, int w, int h) {
	LumenGfx& G = *S.gfx;
	if (G.directMem && G.directTex && G.directW == w && G.directH == h) return true;
	G.directMem.reset(); G.directTex.reset();
	if (w < 4 || h < 4) { G.directNote = "lightmap too small"; return false; }
	cSurface* proto = nullptr;
	if (!GetSurfacePrototype(&proto, 24, (int)SurfaceType::Memory, (int)SurfaceDriver::Bitmap) || !proto) { G.directNote = "no memory surface prototype"; return false; }
	std::unique_ptr<cSurface, CSurfaceDelete> mem(new cSurface());
	mem->Create(w, h, proto);
	if (!mem->IsValid()) { G.directNote = "memory surface not created"; return false; }
	mem->CreateAlpha();
	mem->Fill(RGB(0, 0, 0));
	if (!directMeasure(S, *mem, w, h)) return false;
	G.directTex = std::make_unique<Surface>(e.rhPtr, false, false, (std::size_t)w, (std::size_t)h, true);   // as CreateFromFilePath makes it
	if (!G.directTex || !G.directTex->surf) { G.directNote = "texture not created"; return false; }
	G.directMem = std::move(mem);
	G.directW = w; G.directH = h; G.directColour = false;
	return true;
}

// Writes the visible part of the lightmap (cur: w x h ARGB, at lightmap pixel x0, y0; the lightmap is mh high) into the
// memory surface and copies the surface into the texture. Sets encodeMs / loadMs / lastUploadMs.
static bool directUpload(LumenState& S, const std::vector<std::uint32_t>& cur, int x0, int y0, int w, int h, int mh, bool logIt) {
	LumenGfx& G = *S.gfx;
	using clk = std::chrono::steady_clock;
	const auto t0 = clk::now();
	std::uint8_t* plane = G.directMem->LockAlpha();
	if (!plane) { G.directNote = "LockAlpha gave no memory"; return false; }
	lumen::writeAlphaBlock(plane, G.alphaRows, mh, x0, y0, cur.data(), w, w, h);
	G.directMem->UnlockAlpha();
	if (S.engine.colorInUse()) {
		std::uint8_t* buf = G.directMem->LockBuffer();
		if (!buf) { G.directNote = "LockBuffer gave no memory"; return false; }
		lumen::writeColourBlock(buf, G.colourRows, mh, x0, y0, cur.data(), w, w, h);
		G.directMem->UnlockBuffer(buf);
		G.directColour = true;
	} else if (G.directColour) { G.directMem->Fill(RGB(0, 0, 0)); G.directColour = false; }
	const auto t1 = clk::now();
	if (logIt) crumb("direct: written, blitting into the texture");
	// Copy into the texture. The first Fusion test refused the copy of a rectangle (the source-rectangle Blit). DarkEdif
	// copies whole surfaces into textures (its header: "Works with HWA destination"), so whole-surface copies are tried,
	// with copy-alpha first, and the first that Fusion accepts is kept.
	BOOL ok = FALSE;
	for (int tries = 0; tries < 2 && !ok; ++tries) {
		const int mode = G.directBlitMode >= 0 ? G.directBlitMode : tries;
		if (mode == 0) ok = G.directMem->Blit(*G.directTex->surf, 0, 0, BMODE_OPAQUE, BOP_COPY, 0, (ULONG)WinSurf_BlitOptions::CopyAlpha);
		else ok = G.directMem->Blit(*G.directTex->surf);
		if (logIt) crumb(std::string("direct: blit ") + (mode == 0 ? "whole surface with copy-alpha" : "whole surface, plain") + (ok ? ": accepted" : ": refused"));
		if (ok && G.directBlitMode < 0) {
			G.directBlitMode = mode;
			G.directNote += mode == 0 ? ", blit with copy-alpha" : ", plain blit";
		}
		if (G.directBlitMode >= 0) break;                // a mode that worked before: no other tries
	}
	const auto t2 = clk::now();
	if (!ok) { G.directNote = "blit into the texture failed (whole surface, with and without copy-alpha)"; return false; }
	S.encodeMs = std::chrono::duration<double, std::milli>(t1 - t0).count();   // reported as "encode": the memory writes
	S.loadMs = std::chrono::duration<double, std::milli>(t2 - t1).count();     // and as "load": the blit to the GPU
	S.lastUploadMs = S.encodeMs + S.loadMs;
	if (S.measureCosts) S.avgFullMs = S.avgFullMs > 0 ? S.avgFullMs * 0.7 + S.lastUploadMs * 0.3 : S.lastUploadMs;
	return true;
}
#define LUMEN_HAS_DIRECT 1
#elif defined(LUMEN_MOCK_DIRECT)
// Linux tests: the mock has no Fusion memory surfaces, so the pixels go straight into the mock texture. Everything around
// it (crop, unchanged-picture skip, bookkeeping, drawing) is the real code. Off unless a test switches it on.
static bool directSetup(Extension& e, LumenState& S, int w, int h) {
	LumenGfx& G = *S.gfx;
	if (!g_mockDirect) { G.directNote = "not available in this build"; return false; }
	if (G.directTex && G.directW == w && G.directH == h) return true;
	G.directTex = std::make_unique<Surface>(e.rhPtr, false, false, (std::size_t)w, (std::size_t)h, true);
	G.directW = w; G.directH = h; G.directNote = "mock";
	return true;
}
static bool directUpload(LumenState& S, const std::vector<std::uint32_t>& cur, int x0, int y0, int w, int h, int, bool) {
	Surface& t = *S.gfx->directTex;
	for (int y = 0; y < h; ++y)
		for (int x = 0; x < w; ++x) {
			const std::uint32_t v = cur[(size_t)y * w + x];
			t.alphaPlane[(size_t)(y0 + y) * t.alphaPitch + (x0 + x)] = (std::uint8_t)(v >> 24);
			t.pix[(size_t)(y0 + y) * t.w + (x0 + x)] = v & 0xFFFFFF;
		}
	S.encodeMs = S.loadMs = 0; S.lastUploadMs = 0;
	return true;
}
#define LUMEN_HAS_DIRECT 1
#endif

#ifdef LUMEN_HAS_DIRECT
static bool writeDirect(Extension& e, LumenState& S) {
	LumenGfx& G = *S.gfx;
	const int d = S.engine.settings().divisor, mw = S.engine.mapWidth(), mh = S.engine.mapHeight();
	S.encodeMs = S.writeMs = S.loadMs = 0;
	const long uploads0 = S.uploads;
	if (!directSetup(e, S, mw, mh)) return false;
	int x0, y0, x1, y1;
	visibleCrop(S, x0, y0, x1, y1);
	const int w = x1 - x0, h = y1 - y0;
	const int tox = S.engine.originPxX() + x0 * d, toy = S.engine.originPxY() + y0 * d;
	const std::vector<std::uint32_t>& px = S.engine.pixels();
	std::vector<std::uint32_t> cur((size_t)w * h);
	for (int y = 0; y < h; ++y) std::copy_n(&px[(size_t)(y0 + y) * mw + x0], w, &cur[(size_t)y * w]);
	if (G.uploaded && G.lastFull == cur && G.mw == w && G.mh == h && G.texOriginX == tox && G.texOriginY == toy) { ++S.uploadsSkipped; S.lastUploads = 0; return true; }
	static int logged = 0;
	const bool logIt = logged < 3;
	if (logIt) { ++logged; crumb("direct: write " + std::to_string(w) + "x" + std::to_string(h)); }
	if (!directUpload(S, cur, x0, y0, w, h, mh, logIt)) return false;
	++S.uploads; S.uploadedPixels += (long)w * h;
	{   // the whole memory surface is copied into the texture
		const std::uint64_t b = (std::uint64_t)G.directW * G.directH * 4;
		S.hw.gpuBytes += b; S.hw.gpuWindow += b; ++S.hw.passes; ++S.hw.passesWindow;
	}
	G.lastFull.swap(cur);
	G.mw = w; G.mh = h; G.texOriginX = tox; G.texOriginY = toy; G.directSrcX = x0; G.directSrcY = y0;   // drawn from the visible part
	G.uploaded = true;
	G.lastOriginX = S.engine.originPxX(); G.lastOriginY = S.engine.originPxY(); G.lastMw = mw; G.lastMh = mh;
	S.lastUploads = (int)(S.uploads - uploads0);
	return true;
}
#else
static bool writeDirect(Extension&, LumenState& S) { S.gfx->directNote = "not available in this build"; return false; }
#endif

// ------------------------------------------------------------------ GPU method (Direct3D 11)
// The engine casts the shadow rays (GPU mode: no pixel work on the CPU); a pixel shader shades the lightmap into a Fusion
// render-target texture (cSurface of type HWA_RenderTargetTexture, bound with BeginRendering), which is then stretched
// over the window like the other textures. Fusion's device and context come from the frame surface's GetDriverInfo.
static Surface& frameSurface(Extension& e, LumenState& S);
#if defined(_WIN32) && defined(FUSION_INTERNAL_ACCESS)
static bool gpuSetup(Extension& e, LumenState& S, cSurface* fs) {
	LumenGfx& G = *S.gfx;
	if (G.gpu) return true;
	if (!fs) { G.gpuNote = "no frame surface"; return false; }
	// Decided by the version GetDriverInfo reports, as DarkEdif does: the first Fusion test, set to Direct3D 11, did not report
	// SurfaceDriver::Direct3D11 from GetDriver(). Any driver from Direct3D9 up is a Direct3D mode.
	const int drv = fs->GetDriver();
	if (drv < (int)SurfaceDriver::Direct3D9) { G.gpuNote = "not a Direct3D display mode (driver " + std::to_string(drv) + ")"; return false; }
	const ULONG size = fs->GetDriverInfo(nullptr);
	if (size < sizeof(std::uint32_t) * 2 || size > 4096) { G.gpuNote = "no driver information (size " + std::to_string((unsigned long)size) + ")"; return false; }
	std::vector<std::uint8_t> buf((std::max)((size_t)size, sizeof(FusionD3DSurfDriverInfo)), 0);
	FusionD3DSurfDriverInfo* info = reinterpret_cast<FusionD3DSurfDriverInfo*>(buf.data());
	info->surfInfoSize = size;
	fs->GetDriverInfo(info);
	if (info->D3DVersion != 11) { G.gpuNote = "Direct3D " + std::to_string(info->D3DVersion) + " (driver " + std::to_string(drv) + "), the GPU method needs 11"; return false; }
	crumb("gpu: driver " + std::to_string(drv) + ", Direct3D " + std::to_string(info->D3DVersion) + ", info size " + std::to_string((unsigned long)size));
	std::string err;
	G.gpu = lumen::GpuRenderer::createD3D11(info->D3DDevice.D3DGenericDevice, info->D3DContextOrTech.D3DGenericDeviceCtxOrTech, err);
	if (!G.gpu) { G.gpuNote = err; return false; }
	G.gpuNote = G.gpu->describe();
	crumb("gpu: " + G.gpuNote);
	(void)e;
	return true;
}

static bool gpuTarget(LumenState& S, cSurface* fs, int w, int h) {
	LumenGfx& G = *S.gfx;
	if (G.gpuRT && G.gpuW == w && G.gpuH == h) return true;
	G.gpuRT.reset();
	cSurface* proto = nullptr;
	if (!GetSurfacePrototype(&proto, 32, (int)SurfaceType::HWA_RenderTargetTexture, fs->GetDriver()) || !proto) {
		G.gpuNote = "no render target prototype (driver " + std::to_string(fs->GetDriver()) + ")"; return false;
	}
	std::unique_ptr<cSurface, CSurfaceDelete> rt(new cSurface());
	rt->Create(w, h, proto);
	if (!rt->IsValid()) { G.gpuNote = "render target not created"; return false; }
	G.gpuRT = std::move(rt); G.gpuW = w; G.gpuH = h;
	return true;
}

static bool writeGpu(Extension& e, LumenState& S) {
	LumenGfx& G = *S.gfx;
	using clk = std::chrono::steady_clock;
	Surface& D = frameSurface(e, S);
	if (!gpuSetup(e, S, D.surf)) return false;
	// Rays on the graphics card too, when its ray pass started and the frame's obstacle map fits in one texture (8192 cells
	// each way works on every Direct3D 10/11 card); otherwise the processor casts them as before.
	const bool raysOnCard = S.gpuRaysAllowed && G.gpu->canCastRays() &&
		S.engine.grid().cellsWide() <= 8192 && S.engine.grid().cellsHigh() <= 8192;
	if (raysOnCard != S.engine.gpuRays() || !S.engine.gpuMode()) {
		S.engine.setGpuMode(true);
		S.engine.setGpuRays(raysOnCard);
		lumen::View v; v.camX = S.lastCamX; v.camY = S.lastCamY; v.width = S.winW; v.height = S.winH;
		S.engine.render(v);
	}
	if (!S.engine.gpuMode()) {                       // switch the engine over and recalculate this frame at once
		S.engine.setGpuMode(true);
		lumen::View v; v.camX = S.lastCamX; v.camY = S.lastCamY; v.width = S.winW; v.height = S.winH;
		S.engine.render(v);
	}
	const auto tPrep = clk::now();
	lumen::GpuFrame f;
	S.engine.gpuFrame(f);
	f.premultiply = S.gpuPremultiply;
	S.gpuPrepMs = std::chrono::duration<double, std::milli>(clk::now() - tPrep).count();
	if (!gpuTarget(S, D.surf, f.width, f.height)) return false;
	static int logged = 0;
	const bool logIt = logged < 3;
	if (S.sceneCheck && std::chrono::duration<double>(clk::now() - S.sceneCheckAt).count() >= 1.0) {   // Debug: scene colour check
		S.sceneCheckAt = clk::now();
		S.sceneCheckText = G.gpu->probeScene(S.winW, S.winH) + " (camera " + std::to_string(S.lastCamX) + "," + std::to_string(S.lastCamY) + ")";
	}
	const auto t0 = clk::now();
	const int begin = G.gpuRT->BeginRendering(TRUE, 0);
	const auto tb = clk::now();
	if (logIt) { ++logged; crumb("gpu: render " + std::to_string(f.width) + "x" + std::to_string(f.height) + ", " + std::to_string(f.lights.size()) + " lights, BeginRendering " + std::to_string(begin)); }
	std::string err;
	const bool ok = G.gpu->render(f, err);
	const auto te = clk::now();
	G.gpuRT->EndRendering();
	const auto t1 = clk::now();
	S.gpuFusionMs = std::chrono::duration<double, std::milli>((tb - t0) + (t1 - te)).count();   // Fusion's BeginRendering + EndRendering
	S.gpuOwnMs = std::chrono::duration<double, std::milli>(te - tb).count();                   // Lumen's uploads and draw call
	if (logIt) crumb(ok ? "gpu: rendered" : "gpu: " + err);
	if (!ok) { G.gpuNote = err; return false; }
	S.encodeMs = S.writeMs = 0;
	S.loadMs = std::chrono::duration<double, std::milli>(t1 - t0).count();   // reported as "load": the GPU render call
	S.lastUploadMs = S.loadMs; ++S.uploads; S.lastUploads = 1;
	{ const std::uint64_t b = G.gpu->lastPassBytes(); S.hw.gpuBytes += b; S.hw.gpuWindow += b; ++S.hw.passes; ++S.hw.passesWindow; }
	if (S.measureCosts) S.avgFullMs = S.avgFullMs > 0 ? S.avgFullMs * 0.7 + S.lastUploadMs * 0.3 : S.lastUploadMs;
	G.mw = f.width; G.mh = f.height; G.texOriginX = (int)f.originX; G.texOriginY = (int)f.originY;
	G.uploaded = true;
	G.lastOriginX = S.engine.originPxX(); G.lastOriginY = S.engine.originPxY(); G.lastMw = f.width; G.lastMh = f.height;
	return true;
}
#else
static bool writeGpu(Extension&, LumenState& S) { S.gfx->gpuNote = "not available in this build"; return false; }
#endif

static void rebuildMask(Extension& e, LumenState& S) {
	const auto t0 = std::chrono::steady_clock::now();
	const int mw = S.engine.mapWidth(), mh = S.engine.mapHeight();
	if (S.strategy < 0) S.strategy = S.forcedStrategy >= 0 ? S.forcedStrategy : chooseMethod(S.failedMethods);
	if (S.strategy == M_GPU) {
		if (!S.gfx) S.gfx = new LumenGfx();
		if (writeGpu(e, S)) { S.lastMaskMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); return; }
		crumb("gpu: " + S.gfx->gpuNote + ", choosing another method");
		markFailed("gpu", M_GPU, S.gfx->gpuNote);
		S.gfx->gpuNote = "failed: " + S.gfx->gpuNote;
		S.gfx->gpu.reset(); S.gfx->gpuRT.reset();
		S.failedMethods |= 1u << M_GPU;
		S.forcedStrategy = -1; S.strategyConfirmed = false;
		S.strategy = chooseMethod(S.failedMethods);
		if (S.engine.gpuMode()) {                    // back to CPU pixels for the method chosen instead
			S.engine.setGpuMode(false);
			lumen::View v; v.camX = S.lastCamX; v.camY = S.lastCamY; v.width = S.winW; v.height = S.winH;
			S.engine.render(v);
		}
	}
	if (S.engine.pixels().size() != (size_t)mw * mh) return;
	if (S.strategy == M_DIRECT) {
		if (!S.gfx) S.gfx = new LumenGfx();
		if (!writeDirect(e, S)) {
			// Not available or something unexpected: choose again for this run ("tried 4" without "ok 4" also makes the
			// next launch skip it).
			crumb("direct: " + S.gfx->directNote + ", choosing another method");
			markFailed("direct", M_DIRECT, S.gfx->directNote);
			S.gfx->directNote = "failed: " + S.gfx->directNote;
			S.gfx->directMem.reset(); S.gfx->directTex.reset();
			S.failedMethods |= 1u << M_DIRECT;
			S.forcedStrategy = -1; S.strategyConfirmed = false;
			S.strategy = chooseMethod(S.failedMethods);
		}
	}
	if (texMethod(S)) {
		// the texture was written above
	} else if (S.strategy == M_RECTS) {
		ensureDot(e, S);
		buildRuns(S);
	} else {
		ensureMask(e, S, mw, mh);
		if (!S.gfx->mask->HasAlpha()) { S.lastError = "Lumen mask surface has no alpha plane"; return; }
		if (S.strategy == M_ALPHA_LOCK) writeAlphaLock(e, S); else writeAlphaSurface(S);
	}
	S.lastMaskMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

// ------------------------------------------------------------------ objects (HeaderObject coordinates are frame pixels)

static bool objPos(Extension& e, long fixed, float& x, float& y) {
	RunObject* ro = e.Runtime.RunObjPtrFromFixed((int)fixed);
	if (!ro) return false;
	HeaderObject* h = ro->get_rHo();
	x = (float)h->get_X();
	y = (float)h->get_Y();
	return true;
}

// The silhouette of an image, read from Fusion's image bank.
// DarkEdif's Surface::CreateFromImageBankID cannot be used: it copies the image into a surface whose alpha plane it has
// filled opaque and blits without copying alpha, so the transparency is gone before any mask is made; and its CollisionMask
// getters are swapped (get_width() returns the height, get_height() the byte size).
// In Direct3D modes the bank image is a texture, and its own CreateMask gave a near-empty mask (first Fusion run: "mask 1"
// but no shadow at all). So the locked bank image is first copied into a memory surface Lumen owns, with its alpha copied
// (BLTF_COPYALPHA) or, for images without alpha, its transparent colour set; then Fusion's CreateMask runs on that copy,
// the same call DarkEdif makes on its memory surfaces. Sources (DebugShadowSource): 0 = copy + collision mask (default),
// 1 = copy + alpha plane (LockAlpha), 2 = the bank image's own collision mask.
// Null result = "use the box" (no image, empty, completely opaque, under 1% opaque, or anything unexpected).
#ifdef FUSION_INTERNAL_ACCESS
static bool copyToMemory(cSurface& bank, cSurface& mem, bool alpha) {
	cSurface* proto = nullptr;
	if (!GetSurfacePrototype(&proto, 24, (int)SurfaceType::Memory, (int)SurfaceDriver::Bitmap) || !proto) return false;
	mem.Create(bank.GetWidth(), bank.GetHeight(), proto);
	if (!mem.IsValid()) return false;
	if (alpha) mem.CreateAlpha();                         // starts fully transparent; the blit copies the image's alpha in
	else mem.SetTransparentColor(bank.GetTransparentColor());
	return bank.Blit(mem, 0, 0, BMODE_OPAQUE, BOP_COPY, 0, alpha ? (ULONG)WinSurf_BlitOptions::CopyAlpha : 0UL) != FALSE;
}

static std::shared_ptr<const lumen::PixelMask> readCollisionMask(cSurface& surf, LumenState& S, std::string& info) {
	const ULONG n = surf.CreateMask(nullptr, 0);          // first call: the size in bytes
	if (n <= sizeof(sMask) || n >= (64u << 20)) { info += " mask size " + std::to_string((unsigned long)n); return nullptr; }
	std::vector<std::uint32_t> buf(n / 4 + 16, 0);
	sMask* m = reinterpret_cast<sMask*>(buf.data());
	if (surf.CreateMask(m, 0) != n) { info += " mask failed"; return nullptr; }
	const int mw = m->mkWidth, mh = m->mkHeight;
	int stride = (int)m->mkWidthBytes;
	if (mw > 0 && stride < (mw + 7) / 8 && stride * 2 >= (mw + 15) / 16 * 2) stride *= 2;   // a count of 16-bit words
	const std::uint8_t* bits = reinterpret_cast<const std::uint8_t*>(m) + sizeof(sMask);
	info += " mask " + std::to_string(mw) + "x" + std::to_string(mh) + " stride " + std::to_string(stride);
	return lumen::maskFromBits(bits, (size_t)n - sizeof(sMask), mw, mh, stride, S.maskLayout, S.maskInvert);
}

// Measures the bit layout of Fusion's collision masks instead of guessing it: a 32 x 2 memory surface with a transparent
// colour gets two opaque pixels at known places, and the layout is whichever one decodes its mask to exactly those two.
// (The first guess, high bit of a little-endian 16-bit word, split shapes into 8 pixel strips in Fusion.)
static void calibrateMaskLayout(LumenState& S) {
	S.maskCalibrated = true;
	const int w = 32, h = 2;
	const std::vector<std::pair<int, int>> dots = { { 3, 0 }, { 20, 1 } };
	cSurface* proto = nullptr;
	cSurface probe;
	std::string note = "failed";
	if (GetSurfacePrototype(&proto, 24, (int)SurfaceType::Memory, (int)SurfaceDriver::Bitmap) && proto) {
		probe.Create(w, h, proto);
		if (probe.IsValid()) {
			const COLORREF key = RGB(255, 0, 255);
			probe.SetTransparentColor(key);
			probe.Fill(key);
			for (auto& d : dots) probe.SetPixel(d.first, d.second, RGB(0, 0, 0));
			const ULONG n = probe.CreateMask(nullptr, 0);
			if (n > sizeof(sMask) && n < 4096) {
				std::vector<std::uint32_t> buf(n / 4 + 16, 0);
				sMask* m = reinterpret_cast<sMask*>(buf.data());
				if (probe.CreateMask(m, 0) == n && m->mkWidth == w && m->mkHeight == h) {
					bool inv = false;
					const int layout = lumen::detectMaskLayout(reinterpret_cast<const std::uint8_t*>(m) + sizeof(sMask), (size_t)n - sizeof(sMask),
						w, h, (int)m->mkWidthBytes, dots, &inv);
					if (layout >= 0) { S.maskLayout = layout; S.maskInvert = inv; note = "measured"; }
					else note = "no layout matched";
				}
			}
		}
	}
	static const char* names[] = { "word high bit", "low bit", "byte high bit" };
	S.maskLayoutNote = std::string(names[S.maskLayout]) + (S.maskInvert ? " inverted" : "") + " (" + note + ")";
	crumb("shape: mask layout " + S.maskLayoutNote);
}
#endif

static std::shared_ptr<const lumen::PixelMask> maskForImage(Extension& e, LumenState& S, int imageId) {
	auto it = S.maskCache.find(imageId);
	if (it != S.maskCache.end()) return it->second;
	static int logged = 0;
	const bool logIt = logged < 6;
	if (logIt) { ++logged; crumb("shape: image " + std::to_string(imageId) + ": lock image bank"); }
	std::shared_ptr<const lumen::PixelMask> result;
	int source = 0;                                       // 0 box, 1 copy + alpha plane, 2 copy + mask, 3 bank's own mask
	std::string info = "img " + std::to_string(imageId);
#ifdef FUSION_INTERNAL_ACCESS
	if (!S.maskCalibrated && S.maskLayoutSetting == 0) calibrateMaskLayout(S);
	cSurface bank;
	if (LockImageSurface(e.rhPtr->rhIdAppli, (ULONG)imageId, bank, (int)LockImageSurfaceMode::ReadBlitOnly)) {
		const int w = bank.GetWidth(), h = bank.GetHeight(), type = bank.GetType();
		const bool hasAlpha = bank.HasAlpha() != FALSE;
		info += " " + std::to_string(w) + "x" + std::to_string(h) + " type " + std::to_string(type) + " alpha " + (hasAlpha ? "1" : "0");
		bool read = false;
		if (S.shapeSource != 2 && w > 0 && h > 0 && w <= 8192 && h <= 8192) {
			cSurface mem;
			if (copyToMemory(bank, mem, hasAlpha)) {
				if (S.shapeSource == 1 && hasAlpha) {
					std::uint8_t* a = mem.LockAlpha();
					if (a) { result = lumen::maskFromAlpha(a, mem.GetAlphaPitch(), w, h, 1); mem.UnlockAlpha(); read = true; source = 1; info += " via copy alpha"; }
				}
				if (!read) { info += " via copy"; result = readCollisionMask(mem, S, info); read = true; source = 2; }
			} else info += " copy failed";
		}
		if (!read) { info += " via bank"; result = readCollisionMask(bank, S, info); source = 3; }
		UnlockImageSurface(bank);
	} else info += " LockImageSurface failed";
#endif
	if (result) {
		size_t n = 0; for (std::uint8_t v : result->opaque) n += v;
		info += " opaque " + std::to_string(n) + "/" + std::to_string(result->opaque.size());
	} else info += " -> box";
	if (logIt) crumb("shape: " + info);
	S.shapeLast = info;
	++S.shapeFrom[result ? source : 0];
	S.maskCache[imageId] = result;
	S.shapeExtracted = true;
	++S.shapeMasks;
	return result;
}

// Whether silhouettes may be used in this run (see shapeDisabledByFile).
// ------------------------------------------------------------------ other extensions' collision masks
// An extension object made to cast shadows ("Make X cast shadows", like an Active) gives its collision mask: the one Fusion
// asks it for in collisions (GetRunObjectCollisionMask, in Fusion's table of extension entry points). Lumen reads it in
// tiles of 16 x 16 grid cells, so a whole map costs once, and a re-check within a time budget patches tiles that change.
constexpr int kExtTile = 16;
constexpr int kKpxBase = 32;                       // extension objects have hoType >= KPX_BASE

#if defined(_WIN32) && defined(FUSION_INTERNAL_ACCESS)
// Finding another extension's GetRunObjectCollisionMask (the function Fusion calls in collision tests). Every extension has a
// 4-character identifier ("TIMP" for the Tiled map, "LUMN" for Lumen): each object of it carries it in its common data
// (hoCommon->Identifier), and the extension's DLL reports it from its exported GetRunObjectInfos. So the DLLs loaded in the
// process are asked for their identifier, and the one matching the object's gives the mask function. Checked first on
// Lumen itself: its own DLL must report its own object's identifier. (Fusion's table of extension entry points,
// rh4KpxJumps, was tried first: in Fusion it did not hold the DLLs' exported functions.)
using MaskFn = sMask* (FusionAPI*)(HeaderObject*, LPARAM);
using InfosFn = std::int16_t (FusionAPI*)(mv*, kpxRunInfos*);
static DWORD identifierOf(HMODULE m) {
	const InfosFn infos = (InfosFn)GetProcAddress(m, "GetRunObjectInfos");
	if (!infos) return 0;
	alignas(8) unsigned char buf[sizeof(kpxRunInfos) + 64] = { 0 };   // the extension fills it in, nothing else
	kpxRunInfos* ri = reinterpret_cast<kpxRunInfos*>(buf);
	infos(Edif::SDK->mV, ri);
	return (DWORD)ri->Identifier;
}
static std::string idText(DWORD id) {
	std::string t;
	for (int k = 0; k < 4; ++k) { const char c = (char)((id >> (8 * k)) & 0xFF); t += (c >= 32 && c < 127) ? c : '?'; }
	return t;
}
static MaskFn extensionMaskFunction(Extension& e, LumenState& S, HeaderObject* h, std::string& why) {
	const DWORD want = h->hoCommon ? (DWORD)h->hoCommon->Identifier : 0;
	auto cached = S.extMaskFns.find((int)want);
	if (cached != S.extMaskFns.end()) { if (!cached->second) why = S.extMaskWhy[(int)want]; return (MaskFn)cached->second; }
	auto give = [&](void* fn, const std::string& w) { S.extMaskFns[(int)want] = fn; S.extMaskWhy[(int)want] = w; why = w; crumb("extension masks: " + idText(want) + ": " + w); return (MaskFn)fn; };
	if (!want) return give(nullptr, "the object has no extension identifier");
	// Lumen itself first: its DLL must report what its own object carries
	HeaderObject* me = e.rdPtr->get_rHo();
	const DWORD mine = me->hoCommon ? (DWORD)me->hoCommon->Identifier : 0, ownDll = identifierOf(::hInstLib);
	if (!mine || mine != ownDll) {
		S.kpjNote = "identifier check failed (Lumen object " + idText(mine) + ", Lumen DLL " + idText(ownDll) + ")";
		return give(nullptr, S.kpjNote);
	}
	S.kpjNote = "identifier check ok (" + idText(mine) + ")";
	HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
	if (snap == INVALID_HANDLE_VALUE) return give(nullptr, "could not list the loaded extensions");
	MODULEENTRY32W me32 = {}; me32.dwSize = sizeof me32;
	HMODULE found = nullptr; int dlls = 0; std::wstring name;
	for (BOOL ok = Module32FirstW(snap, &me32); ok && !found; ok = Module32NextW(snap, &me32)) {
		if (me32.hModule == ::hInstLib || !GetProcAddress(me32.hModule, "GetRunObjectInfos")) continue;
		++dlls;
		if (identifierOf(me32.hModule) == want) { found = me32.hModule; name = me32.szModule; }
	}
	CloseHandle(snap);
	if (!found) return give(nullptr, "no loaded extension reports " + idText(want) + " (" + std::to_string(dlls) + " extensions looked at)");
	void* fn = (void*)GetProcAddress(found, "GetRunObjectCollisionMask");
	if (!fn) return give(nullptr, "the extension " + idText(want) + " has no collision mask");
	return give(fn, "mask function of " + idText(want) + " (" + std::string(name.begin(), name.end()) + ")");
}
#endif

// The object's collision mask, or null and why.
static const sMask* extensionMask(Extension& e, LumenState& S, RunObject* ro, std::string& why) {
	if (!ro) { why = "no object"; return nullptr; }
	if (S.extGuard == 0) {                                  // first use in this run
		if (guardDisabled("ext")) { S.extGuard = -1; crumb("extension masks: off (an earlier run stopped while reading one)"); }
		else { S.extGuard = 1; markGuard("ext", "tried"); }
	}
	if (S.extGuard < 0) { why = "an earlier run stopped while reading an extension mask"; return nullptr; }
#if defined(_WIN32) && defined(FUSION_INTERNAL_ACCESS)
	HeaderObject* h = ro->get_rHo();
	const MaskFn fn = extensionMaskFunction(e, S, h, why);
	if (!fn) return nullptr;
	const sMask* m = fn(h, 0);                              // 0: the obstacle mask, as Fusion asks for it
	if (!m) why = "the extension returned no mask";
	return m;
#else
	(void)e; (void)S;
	if (ro->extMaskMissing) { why = "the extension has no collision mask"; return nullptr; }
	if (ro->extMask.empty()) { why = "the extension returned no mask"; return nullptr; }
	return reinterpret_cast<const sMask*>(ro->extMask.data());
#endif
}

// Solid cells of one tile, from the mask (a cell is solid when at least half of its pixels are).
static std::array<std::uint64_t, 4> extTileBits(const LumenState& S, const LumenState::ExtCaster& X, const sMask* m, int stride, int tx, int ty) {
	std::array<std::uint64_t, 4> bits{};
	const int C = S.engine.grid().cell();
	const std::uint8_t* rows = reinterpret_cast<const std::uint8_t*>(m) + sizeof(sMask);
	{   // fast path: a tile whose mask bytes are all 0 (or, with the mask inverted, all 0xFF) has no solid cell
		const int px0 = (X.gx0 + tx * kExtTile) * C - X.ox, px1 = (X.gx0 + (tx + 1) * kExtTile) * C - X.ox;
		const int py0 = (X.gy0 + ty * kExtTile) * C - X.oy, py1 = (X.gy0 + (ty + 1) * kExtTile) * C - X.oy;
		const int x0 = (std::max)(0, px0), x1 = (std::min)(X.w, px1);
		if (x1 <= 0 || px0 >= X.w || py1 <= 0 || py0 >= X.h) return bits;
		const int bx0 = x0 / 16 * 2, bytes = (std::min)(stride, (x1 + 15) / 16 * 2) - bx0;   // whole 16-bit words: right for every bit layout
		const std::uint8_t empty = S.maskInvert ? 0xFF : 0x00;
		bool any = false;
		for (int my = (std::max)(0, py0); my < (std::min)(X.h, py1) && !any; ++my) {
			const std::uint8_t* r = rows + (size_t)my * stride + bx0;
			for (int k = 0; k < bytes; ++k) if (r[k] != empty) { any = true; break; }
		}
		if (!any) return bits;
	}
	for (int cy = 0; cy < kExtTile; ++cy)
		for (int cx = 0; cx < kExtTile; ++cx) {
			const int gx = X.gx0 + tx * kExtTile + cx, gy = X.gy0 + ty * kExtTile + cy;
			int solid = 0, total = 0;
			for (int py = gy * C; py < (gy + 1) * C; ++py) {
				const int my = py - X.oy;
				if (my < 0 || my >= X.h) continue;
				const std::uint8_t* row = rows + (size_t)my * stride;
				for (int px = gx * C; px < (gx + 1) * C; ++px) {
					const int mx = px - X.ox;
					if (mx < 0 || mx >= X.w) continue;
					++total;
					if (lumen::maskBit(row, mx, S.maskLayout) != S.maskInvert) ++solid;
				}
			}
			if (total > 0 && solid * 2 >= total) { const int b = cy * kExtTile + cx; bits[(size_t)(b >> 6)] |= 1ull << (b & 63); }
		}
	return bits;
}

static void extTileCells(const LumenState::ExtCaster& X, int tx, int ty, const std::array<std::uint64_t, 4>& bits, std::vector<std::pair<int, int>>& out) {
	out.clear();
	for (int b = 0; b < kExtTile * kExtTile; ++b)
		if (bits[(size_t)(b >> 6)] & (1ull << (b & 63))) out.push_back({ X.gx0 + tx * kExtTile + (b % kExtTile), X.gy0 + ty * kExtTile + (b / kExtTile) });
}

static lumen::IRect extTileRect(const LumenState& S, const LumenState::ExtCaster& X, int tx, int ty) {
	const int C = S.engine.grid().cell();
	const int l = (X.gx0 + tx * kExtTile) * C, t = (X.gy0 + ty * kExtTile) * C;
	return lumen::IRect{ l, t, l + kExtTile * C, t + kExtTile * C };
}

// Takes all of the object's cells out of the obstacle grid (removed, moved, or its mask changed size).
static void extClear(LumenState& S, LumenState::ExtCaster& X) {
	std::vector<std::pair<int, int>> cells;
	for (int ty = 0; ty < X.tilesY; ++ty)
		for (int tx = 0; tx < X.tilesX; ++tx) {
			auto& bits = X.tiles[(size_t)ty * X.tilesX + tx];
			if (!(bits[0] | bits[1] | bits[2] | bits[3])) continue;
			extTileCells(X, tx, ty, bits, cells);
			S.engine.removeLayerCells(X.layer, cells, extTileRect(S, X, tx, ty));
			bits = {};
		}
	X.tiles.clear(); X.tilesX = X.tilesY = 0; X.read = false; X.solidCells = 0;
}

// Once per frame: read new or changed masks, and re-check read ones a little at a time.
static void updateExtCasters(Extension& e, LumenState& S) {
	if (S.extCasters.empty()) return;
	// The masks are in Fusion's own bit layout: measure it first (until now only reading an Active's shape did, so a
	// project without shaped Actives decoded extension masks with the default layout: edges off by up to 7 pixels).
#ifdef FUSION_INTERNAL_ACCESS
	if (!S.maskCalibrated && S.maskLayoutSetting == 0) {
		calibrateMaskLayout(S);
		for (auto& kv : S.extCasters) kv.second.read = false;   // anything read before is read again
	}
#endif
	const auto t0 = std::chrono::steady_clock::now();
	const double dt = S.extLastRecheck.time_since_epoch().count() ? (std::min)(0.25, std::chrono::duration<double>(t0 - S.extLastRecheck).count()) : 0;
	S.extLastRecheck = t0;
	const int C = S.engine.grid().cell();
	std::vector<std::pair<int, int>> oldCells, newCells;
	// Light reach (frame pixels), for the re-check: walls no light reaches cast no shadow anyone sees.
	// With global illumination on, bounced light travels its reach beyond the light: walls there matter too.
	const float gr = S.engine.giStrength() > 0 ? S.engine.giReach() : 0.0f;
	std::vector<lumen::IRect> reach;
	S.scanner.clearUrgent();
	S.engine.forEachEnabledLight([&](const lumen::Light& L) {
		const float R = L.radius + L.edge + gr;   // (its depth into walls too: a new light waits for the walls there)
		reach.push_back(lumen::IRect{ (int)std::floor(L.x - R), (int)std::floor(L.y - R), (int)std::ceil(L.x + R), (int)std::ceil(L.y + R) });
	});
	std::vector<std::uint8_t> nearTile;
	std::vector<int> nearList;
	for (auto it = S.extCasters.begin(); it != S.extCasters.end();) {
		auto& X = it->second;
		RunObject* ro = e.Runtime.RunObjPtrFromFixed((int)it->first);
		if (!ro) { extClear(S, X); it = S.extCasters.erase(it); continue; }   // the object is gone
		std::string why;
		const sMask* m = extensionMask(e, S, ro, why);
		if (!m || m->mkWidth <= 0 || m->mkHeight <= 0 || m->mkWidth > 65536 || m->mkHeight > 65536) {
			if (X.read || !X.tiles.empty()) extClear(S, X);
			X.note = m ? "mask size not usable" : why;
			++it; continue;
		}
		int stride = (int)m->mkWidthBytes;
		if (stride < (m->mkWidth + 7) / 8 && stride * 2 >= (m->mkWidth + 15) / 16 * 2) stride *= 2;   // a count of 16-bit words
		HeaderObject* h = ro->get_rHo();
		const int ox = h->get_X() - h->get_ImgXSpot(), oy = h->get_Y() - h->get_ImgYSpot();
		if (!X.read || ox != X.ox || oy != X.oy || m->mkWidth != X.w || m->mkHeight != X.h) {
			// new, moved, or resized: read everything now
			extClear(S, X);
			X.ox = ox; X.oy = oy; X.w = m->mkWidth; X.h = m->mkHeight;
			X.gx0 = (int)std::floor((double)ox / C); X.gy0 = (int)std::floor((double)oy / C);
			X.tilesX = (int)std::ceil((double)((ox + X.w) / (double)C - X.gx0) / kExtTile);
			X.tilesY = (int)std::ceil((double)((oy + X.h) / (double)C - X.gy0) / kExtTile);
			X.tiles.assign((size_t)X.tilesX * X.tilesY, {});
			for (int ty = 0; ty < X.tilesY; ++ty)
				for (int tx = 0; tx < X.tilesX; ++tx) {
					auto bits = extTileBits(S, X, m, stride, tx, ty);
					if (!(bits[0] | bits[1] | bits[2] | bits[3])) continue;
					X.tiles[(size_t)ty * X.tilesX + tx] = bits;
					extTileCells(X, tx, ty, bits, newCells);
					S.engine.addLayerCells(X.layer, newCells, extTileRect(S, X, tx, ty));
					X.solidCells += (long)newCells.size();
				}
			X.read = true; X.cursor = 0;
			X.note = "mask " + std::to_string(X.w) + "x" + std::to_string(X.h) + " from the extension";
			if (S.extGuard == 1) { S.extGuard = 2; markGuard("ext", "ok"); }
		} else {
			// re-check: the tiles within some light's reach, in turn, paced to go round them once per recheckSweepSec, within
			// the time budget shared by all such objects
			const int total = X.tilesX * X.tilesY, span = kExtTile * C;
			// The tiles in reach are listed (sorted), and the re-check walks that list: walking every tile of the map and
			// skipping the far ones took the whole time budget on a big map (10240 x 6000 is 60,000 tiles), not the reading.
			nearTile.assign((size_t)total, 0); nearList.clear();
			for (const lumen::IRect& q : reach) {
				const int tx0 = (std::max)(0, (int)std::floor((double)(q.l - X.gx0 * C) / span)), tx1 = (std::min)(X.tilesX, (int)std::ceil((double)(q.r - X.gx0 * C) / span));
				const int ty0 = (std::max)(0, (int)std::floor((double)(q.t - X.gy0 * C) / span)), ty1 = (std::min)(X.tilesY, (int)std::ceil((double)(q.b - X.gy0 * C) / span));
				for (int ty = ty0; ty < ty1; ++ty)
					for (int tx = tx0; tx < tx1; ++tx) {
						const int t = ty * X.tilesX + tx;
						if (!nearTile[(size_t)t]) { nearTile[(size_t)t] = 1; nearList.push_back(t); }
					}
			}
			std::sort(nearList.begin(), nearList.end());
			const int nearCount = (int)nearList.size();
			X.nearTiles = nearCount;
			if (nearCount > 0) {
				const double per = S.recheckSweepSec > 0 && dt > 0 ? (std::min)(1.0, dt / S.recheckSweepSec) : 1.0;
				X.quota = (std::min)((double)nearCount, X.quota + nearCount * per);
			}
			std::size_t k = (std::size_t)(std::lower_bound(nearList.begin(), nearList.end(), X.cursor) - nearList.begin());
			for (int n = 0; n < nearCount && X.quota >= 1; ++n, ++k) {
				if (n > 0 && std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() >= S.extRecheckMs) break;
				if (k >= nearList.size()) k = 0;
				const int t = nearList[k]; X.cursor = (t + 1) % total;
				X.quota -= 1;
				const int tx = t % X.tilesX, ty = t / X.tilesX;
				const auto bits = extTileBits(S, X, m, stride, tx, ty);
				auto& old = X.tiles[(size_t)t];
				if (bits == old) continue;
				extTileCells(X, tx, ty, old, oldCells); extTileCells(X, tx, ty, bits, newCells);
				const lumen::IRect r = extTileRect(S, X, tx, ty);
				S.engine.removeLayerCells(X.layer, oldCells, r); S.engine.addLayerCells(X.layer, newCells, r);
				X.solidCells += (long)newCells.size() - (long)oldCells.size();
				old = bits;
			}
		}
		++it;
	}
	S.lastExtMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

// ------------------------------------------------------------------ light images (mask, projection)
// A light image is read from Fusion's image bank (an Active's animation frame), shrunk to 128 x 128 and kept per image
// number. Alpha channel or transparent colour, whichever the image has.
// Lets go of the images used least recently that no light holds, while the cache is over its limit.
static void trimImageCache(LumenState& S) {
	while (S.imageCacheBytes > S.imageCacheLimit) {
		auto victim = S.imageCache.end();
		for (auto it = S.imageCache.begin(); it != S.imageCache.end(); ++it)
			if (it->second.im.use_count() == 1 && (victim == S.imageCache.end() || it->second.used < victim->second.used)) victim = it;
		if (victim == S.imageCache.end()) return;           // every image is in use: kept (over the limit for now)
		S.imageCacheBytes -= victim->second.bytes;
		S.imageCache.erase(victim);
		++S.imagesLetGo;
	}
}
static std::shared_ptr<const lumen::LightImage> lightImageFor(Extension& e, LumenState& S, int imageId, int quality) {
	quality = (std::max)(0, (std::min)(lumen::kLightImageQualities - 1, quality));
	auto it = S.imageCache.find({ imageId, quality });
	if (it != S.imageCache.end()) { it->second.used = ++S.imageTick; return it->second.im; }
	std::shared_ptr<lumen::LightImage> out;
#ifdef FUSION_INTERNAL_ACCESS
	cSurface bank;
	if (imageId > 0 && LockImageSurface(e.rhPtr->rhIdAppli, (ULONG)imageId, bank, (int)LockImageSurfaceMode::ReadBlitOnly)) {
		const int w = bank.GetWidth(), h = bank.GetHeight();
		const bool hasAlpha = bank.HasAlpha() != FALSE;
		const COLORREF key = bank.GetTransparentColor();
		cSurface mem;
		if (w > 0 && h > 0 && w <= 4096 && h <= 4096 && copyToMemory(bank, mem, hasAlpha)) {
			std::vector<std::uint32_t> src((size_t)w * h);
			std::uint8_t* a = hasAlpha ? mem.LockAlpha() : nullptr;
			const int ap = a ? mem.GetAlphaPitch() : 0;
			for (int y = 0; y < h; ++y)
				for (int x = 0; x < w; ++x) {
					COLORREF c = 0; mem.GetPixel(x, y, c);
					const std::uint32_t al = a ? a[(size_t)y * ap + x] : (c == key ? 0u : 255u);
					src[(size_t)y * w + x] = (al << 24) | ((c & 0xFF) << 16) | (c & 0xFF00) | ((c >> 16) & 0xFF);   // COLORREF is 0xBBGGRR
				}
			if (a) mem.UnlockAlpha();
			// shrink (or stretch) to the quality's size, or the smallest size that holds the image if that is less (a small
			// image is not blown up): each target pixel averages the source pixels under it, colour weighted by alpha
			int T = lumen::kLightImageSizes[quality];
			while (T > lumen::kLightImageSizes[0] && T / 2 >= (std::max)(w, h)) T /= 2;
			out = std::make_shared<lumen::LightImage>();
			out->size = T;
			out->mips.assign(1, std::vector<std::uint32_t>((size_t)T * T));
			std::vector<std::uint32_t>& px = out->mips[0];
			for (int ty = 0; ty < T; ++ty) {
				const int y0 = ty * h / T, y1 = (std::max)(y0 + 1, (ty + 1) * h / T);
				for (int tx = 0; tx < T; ++tx) {
					const int x0 = tx * w / T, x1 = (std::max)(x0 + 1, (tx + 1) * w / T);
					double sa = 0, sr = 0, sg = 0, sb = 0; int n = 0;
					for (int y = y0; y < y1 && y < h; ++y)
						for (int x = x0; x < x1 && x < w; ++x) {
							const std::uint32_t v = src[(size_t)y * w + x];
							const double al = (v >> 24) / 255.0;
							sa += al; sr += al * ((v >> 16) & 0xFF); sg += al * ((v >> 8) & 0xFF); sb += al * (v & 0xFF); ++n;
						}
					const std::uint32_t A = n ? (std::uint32_t)(sa / n * 255 + 0.5) : 0;
					const std::uint32_t R = sa > 0 ? (std::uint32_t)(sr / sa + 0.5) : 0, G = sa > 0 ? (std::uint32_t)(sg / sa + 0.5) : 0, B = sa > 0 ? (std::uint32_t)(sb / sa + 0.5) : 0;
					px[(size_t)ty * T + tx] = (A << 24) | (R << 16) | (G << 8) | B;
				}
			}
			out->buildMips();
			out->uid = ++S.imageUid;
			Img info = {};                                    // the hot spot: placed on the light's center, the image turns round it
			if (GetImageInfos(e.rhPtr->rhIdAppli, (ULONG)imageId, &info) && info.imgWidth > 0 && info.imgHeight > 0) {
				out->hotX = (float)info.imgXSpot / info.imgWidth; out->hotY = (float)info.imgYSpot / info.imgHeight;
			}
		}
		UnlockImageSurface(bank);
	}
#else
	(void)e;
#endif
	if (out) {
		LumenState::CachedImage& c = S.imageCache[{ imageId, quality }];
		c.im = out; c.used = ++S.imageTick; c.bytes = out->bytes();
		S.imageCacheBytes += c.bytes;
		trimImageCache(S);
	}
	return out;
}

// The frames of animation `anim`, direction `dir` of an Active (image numbers), from Fusion's animation tables
// (object common data -> AnimHeader -> Animation -> AnimDirection). A missing direction takes the nearest one, as Fusion
// does. False and a reason when the tables cannot be read.
static bool animationFramesRead(RunObject* ro, int anim, int dir, std::vector<int>& ids, std::string& why);
static bool animationFrames(LumenState& S, RunObject* ro, int anim, int dir, std::vector<int>& ids, std::string& why) {
	ids.clear();
	if (!ro) { why = "no object"; return false; }
	if (S.animGuard == 0) {
		if (guardDisabled("anim")) S.animGuard = -1; else { S.animGuard = 1; markGuard("anim", "tried"); }
	}
	if (S.animGuard < 0) { why = "an earlier run stopped while reading animation tables"; return false; }
	struct Ok { LumenState& S; bool* r; ~Ok() { if (*r && S.animGuard == 1) { S.animGuard = 2; markGuard("anim", "ok"); } } };
	bool result = false; Ok okMark{ S, &result };
	result = animationFramesRead(ro, anim, dir, ids, why);
	return result;
}
static bool animationFramesRead(RunObject* ro, int anim, int dir, std::vector<int>& ids, std::string& why) {
#if defined(_WIN32) && defined(FUSION_INTERNAL_ACCESS)
	HeaderObject* h = ro->get_rHo();
	if (!h || h->hoType != (short)OBJ::ACTIVE) { why = "not an Active object"; return false; }
	Objects_Common* oc = h->hoCommon;
	if (!oc || oc->Animations == 0) { why = "the object has no animations"; return false; }
	const AnimHeader* ah = reinterpret_cast<const AnimHeader*>(reinterpret_cast<const char*>(oc) + oc->Animations);
	if (ah->AnimMax == 0 || ah->AnimMax > 1024 || ah->size < sizeof(AnimHeader)) { why = "animation table not recognised"; return false; }
	if (anim < 0 || anim >= (int)ah->AnimMax || ah->OffsetToAnim[anim] < 0) { why = "no animation " + std::to_string(anim); return false; }
	if ((unsigned)ah->OffsetToAnim[anim] >= ah->size) { why = "animation table not recognised"; return false; }
	const Animation* an = reinterpret_cast<const Animation*>(reinterpret_cast<const char*>(ah) + ah->OffsetToAnim[anim]);
	int d = -1;
	for (int k = 0; k < 32 && d < 0; ++k) {                        // the direction, else the nearest one that exists
		const int a = ((dir + k) % 32 + 32) % 32, b = ((dir - k) % 32 + 32) % 32;
		if (an->OffsetToDir[a] >= 0) d = a; else if (an->OffsetToDir[b] >= 0) d = b;
	}
	if (d < 0) { why = "animation " + std::to_string(anim) + " has no directions"; return false; }
	if ((unsigned)(ah->OffsetToAnim[anim] + an->OffsetToDir[d]) >= ah->size) { why = "animation table not recognised"; return false; }
	const AnimDirection* ad = reinterpret_cast<const AnimDirection*>(reinterpret_cast<const char*>(an) + an->OffsetToDir[d]);
	const int n = ad->NumberOfFrame;
	if (n <= 0 || n > 10000) { why = "unexpected frame count " + std::to_string(n); return false; }
	for (int k = 0; k < n; ++k) {
		const int img = ad->Frame[k];
		if (img <= 0 || img > 65535) { why = "unexpected image number"; ids.clear(); return false; }
		ids.push_back(img);
	}
	return true;
#else
	auto it = ro->anims.find({ anim, dir });
	if (it == ro->anims.end()) { for (auto& kv : ro->anims) if (kv.first.first == anim) { it = ro->anims.find(kv.first); break; } }   // nearest direction
	if (it == ro->anims.end()) { why = "no animation " + std::to_string(anim); return false; }
	ids = it->second;
	return !ids.empty();
#endif
}

// slotKey = kind x 2 + slot (kind 0 = mask, 1 = projection)
static void applyLightImage(LumenState& S, int lightId, int slotKey, std::shared_ptr<const lumen::LightImage> im) {
	if (slotKey / 2 == 0) S.engine.setMask(lightId, slotKey % 2, std::move(im)); else S.engine.setProjection(lightId, slotKey % 2, std::move(im));
}

// Once per frame: every light image player shows the frame its own clock is at, or the image its object shows now.
static void updateLightImages(Extension& e, LumenState& S) {
	if (S.imagePlayers.empty()) return;
	const auto now = std::chrono::steady_clock::now();
	for (auto it = S.imagePlayers.begin(); it != S.imagePlayers.end();) {
		auto& P = it->second;
		const int id = it->first.first, kind = it->first.second;
		if (!S.engine.find(id)) { it = S.imagePlayers.erase(it); continue; }   // the light is gone
		if (P.follow) {
			RunObject* ro = e.Runtime.RunObjPtrFromFixed((int)P.objFixed);
			rCom* roc = ro ? ro->get_roc() : nullptr;
			const int img = roc ? (int)roc->get_image() : 0;
			if (img > 0 && img != P.lastImg) {
				P.lastImg = img;
				applyLightImage(S, id, kind, lightImageFor(e, S, img, P.quality));
			}
		} else if (!P.imageIds.empty()) {
			const int n = (int)P.imageIds.size();
			long idx = P.startFrame;
			if (P.fps > 0) idx += (long)std::floor(std::chrono::duration<double>(now - P.start).count() * P.fps);
			idx = P.loop ? ((idx % n) + n) % n : (std::min)((long)n - 1, (std::max)(0L, idx));
			if (idx != P.current) { P.current = (int)idx; applyLightImage(S, id, kind, lightImageFor(e, S, P.imageIds[(size_t)idx], P.quality)); }
		}
		++it;
	}
}

static bool shapeUsable(LumenState& S) {
	if (S.shapeMode == 0 || S.shapeState == 3) return false;
	if (S.shapeState == 0) {
		if (shapeDisabledByFile()) { S.shapeState = 3; crumb("shape: disabled (an earlier run died while using it)"); return false; }
		markShape("tried");
		S.shapeState = 1;
		crumb("shape: first use");
	}
	return true;
}

static bool objCaster(Extension& e, LumenState& S, long fixed, lumen::CasterInfo& ci) {
	RunObject* ro = e.Runtime.RunObjPtrFromFixed((int)fixed);
	if (!ro) return false;
	HeaderObject* h = ro->get_rHo();
	const int left = h->get_X() - h->get_ImgXSpot(), top = h->get_Y() - h->get_ImgYSpot();
	ci.rect = { left, top, left + h->get_ImgWidth(), top + h->get_ImgHeight() };
	ci.mask = nullptr; ci.shapeKey = 0;
	// Silhouette only for plain Active objects: not rotated, not mirrored, and with a current image.
	if (h->hoType == (short)OBJ::ACTIVE && shapeUsable(S)) {
		rCom* roc = ro->get_roc();
		if (roc && roc->get_scaleX() > 0 && roc->get_scaleY() > 0 && std::fabs(roc->rcAngle) < 0.01f) {
			const int img = (int)roc->get_image();
			if (img > 0 && img <= 65535) {
				ci.mask = maskForImage(e, S, img);
				if (ci.mask) ci.shapeKey = ((std::uint64_t)img << 16) | (std::uint64_t)(S.shapeVersion & 0xFFFF);
			}
		}
	}
	return true;
}

// ------------------------------------------------------------------ backdrops
// Backdrop obstacles come from Fusion's own background collision mask, through the run header's rh4ColMaskTestRect
// (the routine behind "test position against backdrop"): it answers whether a frame rectangle touches an obstacle on a
// layer (-1 = all layers) in the obstacle (0) or platform (1) plane. BackdropScanner turns those answers into grid cells.
// Unless the frame has "Total collision mask" set, Fusion keeps the mask only around the window, so only tiles completely
// inside the window are read; scrolling reveals and reads more. Backdrops that appear later need RescanBackdrops.
#ifdef FUSION_INTERNAL_ACCESS
// The Fusion layers whose backdrops cast shadows. "All layers" leaves out layers that do not scroll with the frame (a
// scroll coefficient other than 1, as parallax backgrounds have): their backdrops are not where the frame's walls are,
// and as the window scrolls they slide past the walls, so the re-check kept finding them moved (many tiles "changed"
// every second, each recasting the lights near it). A layer picked by number is always read.
static std::vector<int> backdropLayers(Extension& e, const LumenState& S, std::string& note) {
	if (S.backdropFusionLayer >= 0) {
		note = "Fusion layer " + std::to_string(S.backdropFusionLayer + 1);
		const auto* fr = e.rhPtr->rhFrame;
		if (fr && fr->LayerAccess && S.backdropFusionLayer < fr->NumberOfLayers) {
			const auto& L = fr->LayerAccess[S.backdropFusionLayer];
			if (std::fabs(L.xCoef - 1.0f) > 1e-4f || std::fabs(L.yCoef - 1.0f) > 1e-4f) note += " (a parallax layer: its shadows slide as the window scrolls)";
		}
		return { S.backdropFusionLayer };
	}
	const auto* fr = e.rhPtr->rhFrame;
	if (!fr || !fr->LayerAccess || fr->NumberOfLayers <= 0) { note = "all layers"; return { -1 }; }
	std::vector<int> out;
	std::string skipped;
	for (int i = 0; i < fr->NumberOfLayers; ++i) {
		const auto& L = fr->LayerAccess[i];
		if (std::fabs(L.xCoef - 1.0f) <= 1e-4f && std::fabs(L.yCoef - 1.0f) <= 1e-4f) out.push_back(i);
		else skipped += (skipped.empty() ? "" : ", ") + std::to_string(i + 1);
	}
	if (skipped.empty()) { note = "all layers"; return { -1 }; }   // one test covers them all
	note = "all layers but parallax layer" + std::string(skipped.find(',') != std::string::npos ? "s " : " ") + skipped;
	return out;
}
#endif

static void scanBackdrops(Extension& e, LumenState& S, const lumen::View& v) {
	if (!S.backdropObstacles) return;
#ifdef FUSION_INTERNAL_ACCESS
	{   // which layers: checked every frame (cheap); a change reads the backdrops again
		std::string note;
		std::vector<int> layers = backdropLayers(e, S, note);
		if (layers != S.bdLayers) { if (!S.bdLayers.empty()) S.backdropReset = true; S.bdLayers = std::move(layers); }
		S.bdLayerNote = note;
	}
#endif
	if (S.backdropReset) {
		S.engine.clearBackdrops();
		S.scanner.reset(S.frameW, S.frameH, S.engine.grid().cell());
		S.backdropReset = false;
		S.bdTrueMeans = S.backdropMeaning == 1 ? 1 : S.backdropMeaning == 2 ? -1 : 0;
	}
#ifdef FUSION_INTERNAL_ACCESS
	auto test = e.rhPtr->rh4.rh4ColMaskTestRect;
	if (!test) { S.backdropStatus = "no mask test routine"; return; }
	HeaderObject* ho = e.rdPtr->get_rHo();
	if (S.bdLayers.empty()) { S.backdropStatus = "no layer scrolls with the frame"; return; }
	const int layer = S.bdLayers[0];                 // for working out what TRUE means
	const std::vector<int>& layers = S.bdLayers;
	const bool total = (e.rhPtr->rhFrame->hdr.Flags & LEF_TOTALCOLMASK) != 0;
	const lumen::IRect win{ (std::max)(0, v.camX), (std::max)(0, v.camY), (std::min)(S.frameW, v.camX + v.width), (std::min)(S.frameH, v.camY + v.height) };
	if ((S.bdTrueMeans == 0 || S.bdTrueMeans == -2) && S.backdropMeaning == 0 && !win.empty() && S.scanner.tilesDone() == 0) {
		// What does TRUE mean? The SDK header does not say, and the first Fusion run showed TRUE for FREE space (nearly every
		// empty cell came out solid). Rectangle answers are monotonic, which tells the two apart: with "TRUE = obstacle" a
		// window that answers TRUE can contain points that answer FALSE, never the other way round; with "TRUE = free" a
		// window that answers FALSE can contain points that answer TRUE. A uniform window decides nothing; then the observed
		// meaning (TRUE = free) is assumed and checked again at the next reset.
		const bool wAns = test(ho, win.l, win.t, win.r - win.l, win.b - win.t, layer, 0) != FALSE;
		bool anyT = false, anyF = false;
		for (int j = 0; j < 16; ++j)
			for (int i = 0; i < 24; ++i) {
				const int x = win.l + (int)((win.r - win.l - 2) * (i + 0.5) / 24), y = win.t + (int)((win.b - win.t - 2) * (j + 0.5) / 16);
				if (test(ho, x, y, 2, 2, layer, 0)) anyT = true; else anyF = true;
			}
		if (wAns && anyF) { S.bdTrueMeans = 1; S.bdMeaningNote = "TRUE = obstacle (detected)"; }
		else if (!wAns && anyT) { S.bdTrueMeans = -1; S.bdMeaningNote = "TRUE = free (detected)"; }
		else { S.bdTrueMeans = -2; S.bdMeaningNote = "TRUE = free (assumed)"; }
		crumb("backdrops: window answers " + std::string(wAns ? "TRUE" : "FALSE") + ", points " + (anyT ? "some TRUE " : "") + (anyF ? "some FALSE" : "") + ": " + S.bdMeaningNote);
	} else if (S.backdropMeaning == 1) S.bdMeaningNote = "TRUE = obstacle (set)";
	else if (S.backdropMeaning == 2) S.bdMeaningNote = "TRUE = free (set)";
	// Only where some light reaches: backdrops elsewhere cannot shadow anything, so with no lights nothing is tested. A light
	// that appears later gets its area scanned then (its shadows fill in over the next frames, as at the start).
	const lumen::IRect base = total ? lumen::IRect{ 0, 0, S.frameW, S.frameH } : win;
	S.bdBase = base;
	const int tile = S.engine.grid().cell() * 16;
	// With global illumination on, bounced light travels its reach beyond the light: backdrops there are read too (else
	// they count as open space and the bounced light lights them up). Off: only the lights' own reach, as before.
	const float gr = S.engine.giStrength() > 0 ? S.engine.giReach() : 0.0f;
	std::vector<lumen::IRect> reach;
	S.engine.forEachEnabledLight([&](const lumen::Light& L) {
		const float R = L.radius + L.edge + gr;   // (its depth into walls too: a new light waits for the walls there)
		const int l = (int)std::floor((L.x - R) / tile) * tile, t = (int)std::floor((L.y - R) / tile) * tile;
		const int r = (int)std::ceil((L.x + R) / tile) * tile, b = (int)std::ceil((L.y + R) / tile) * tile;
		const lumen::IRect box{ (std::max)(base.l, l), (std::max)(base.t, t), (std::min)(base.r, r), (std::min)(base.b, b) };
		// (a light not drawn yet waits for these walls: read them first, see below)
		if (!box.empty()) { S.scanner.request(box, !S.engine.lightShown(L.id)); reach.push_back(box); }
	});
	{   // area lights fill the whole enclosed space round the window: its walls are read wherever Fusion has them
		bool anyArea = false;
		S.engine.forEachEnabledLight([&](const lumen::Light& L) { if (L.area > 0) anyArea = true; });
		if (anyArea) {
			const int M = (int)lumen::kAreaRegionMargin;
			// (the fill's grid reaches a little further, snapped to blocks: what is not read there counts as closed)
			const lumen::IRect a{ win.l - M, win.t - M, win.r + M, win.b + M };
			const lumen::IRect box{ (std::max)(base.l, (int)std::floor((float)a.l / tile) * tile), (std::max)(base.t, (int)std::floor((float)a.t / tile) * tile),
			                        (std::min)(base.r, (int)std::ceil((float)a.r / tile) * tile), (std::min)(base.b, (int)std::ceil((float)a.b / tile) * tile) };
			if (!box.empty()) { S.scanner.request(box); reach.push_back(box); }
		}
	}
	const bool trueIsObstacle0 = S.bdTrueMeans > 0;
	const bool platforms0 = S.backdropPlatforms;
	auto hitTest = [&](int x, int y, int w, int h) {
		auto obstacle = [&](int plane) {
			for (int l : layers) if ((test(ho, x, y, w, h, l, plane) != FALSE) == trueIsObstacle0) return true;
			return false;
		};
		return obstacle(0) || (platforms0 && obstacle(1));
	};
	if (S.scanner.idle()) {
		// Everything in reach has been read: look again, a little per frame within a time budget, so backdrops added or
		// removed while the frame runs show in the shadows by themselves (Fusion does not tell extensions about them).
		if (S.backdropRecheckMs > 0 && !reach.empty()) {
			const auto now = std::chrono::steady_clock::now();
			const double dt = S.bdLastRecheck.time_since_epoch().count() ? std::chrono::duration<double>(now - S.bdLastRecheck).count() : 0;
			S.bdLastRecheck = now;
			const auto rc = S.scanner.recheck(S.engine, hitTest, reach, S.backdropRecheckMs, dt, S.recheckSweepSec);
			S.bdRecheckMs = rc.ms;
			if (rc.tests > 0) S.bdTestUs = S.bdTestUs > 0 ? S.bdTestUs * 0.8 + rc.ms * 1000.0 / rc.tests * 0.2 : rc.ms * 1000.0 / rc.tests;
		} else S.bdRecheckMs = 0;
		return;
	}
	static int logged = 0;
	if (logged < 2) { ++logged; crumb("backdrops: scanning, " + std::to_string(S.scanner.tilesQueued()) + " tiles queued, total mask " + (total ? "1" : "0")); }
	const bool trueIsObstacle = S.bdTrueMeans > 0;
	const bool platforms = S.backdropPlatforms;
	const lumen::BackdropScanner::HitTest hit = [&](int x, int y, int w, int h) {
		auto obstacle = [&](int plane) {
			for (int l : layers) if ((test(ho, x, y, w, h, l, plane) != FALSE) == trueIsObstacle) return true;
			return false;
		};
		return obstacle(0) || (platforms && obstacle(1));
	};
	// The walls of new lights (they wait for them) are read now, within a time limit, not a little per frame: with a
	// big light at a low frame rate that took up to a second. The rest goes on at the usual pace.
	if (S.scanner.hasUrgent()) {
		const auto tu = std::chrono::steady_clock::now();
		while (S.scanner.hasUrgent() && std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tu).count() < 8.0)
			S.scanner.step(S.engine, hit, 5000);
	}
	S.scanner.step(S.engine, hit, S.backdropBudget);
	S.backdropStatus = S.scanner.idle() ? "ok" : "scanning";
	if (logged < 3 && S.scanner.idle()) { ++logged; crumb("backdrops: done, cells " + std::to_string(S.scanner.cellsFound()) + ", tests " + std::to_string(S.scanner.tests())); }
#else
	(void)e; (void)v;
	S.backdropStatus = "not available in this build";
#endif
}

// ------------------------------------------------------------------ crash report and log file
// "Create crash report" sets a path and asks Windows to call Lumen when the program crashes (any part of it: the report
// says which DLL). Nothing is written before that. At the crash, the report text is already in memory (refreshed about
// once a second while armed), so the handler only writes it out with plain Windows calls, then a minidump next to it
// (.dmp), then hands the crash on to whatever handler was there before. Crashes that cannot be caught this way: stack
// overflow in some cases, heavy memory corruption, a hung graphics driver, the process being killed.
static std::wstring g_crashPath, g_dumpPath;   // set by Create crash report; empty = not armed
static char g_crashSnap[2][32768];             // report text, double-buffered: the handler reads the one not being written
static volatile long g_crashSnapIdx = 0;
static std::chrono::steady_clock::time_point g_crashSnapAt{};
static long g_crashReports = 0;               // reports written (by Debug: crash now in tests the handler is not used)
#ifdef _WIN32
typedef BOOL (WINAPI* MiniDumpWriteDumpFn)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, PMINIDUMP_EXCEPTION_INFORMATION, PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);
static MiniDumpWriteDumpFn g_miniDump = nullptr;
static LPTOP_LEVEL_EXCEPTION_FILTER g_prevFilter = nullptr;
static bool g_filterSet = false;
static LONG WINAPI lumenCrashFilter(EXCEPTION_POINTERS* ep) {
	static volatile LONG once = 0;
	if (InterlockedExchange(&once, 1) == 0 && !g_crashPath.empty()) {
		char head[1400];
		const void* addr = ep && ep->ExceptionRecord ? ep->ExceptionRecord->ExceptionAddress : nullptr;
		const DWORD code = ep && ep->ExceptionRecord ? ep->ExceptionRecord->ExceptionCode : 0;
		HMODULE mod = nullptr; char modName[MAX_PATH] = "unknown";
		if (addr && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)addr, &mod) && mod)
			GetModuleFileNameA(mod, modName, MAX_PATH);
		const unsigned long long off = mod ? (unsigned long long)((const char*)addr - (const char*)mod) : 0;
		const int n = wsprintfA(head, "Lumen crash report\r\nException 0x%08lX at %p in %s (offset 0x%I64X)\r\nThread %lu\r\n\r\n",
			(unsigned long)code, addr, modName, off, GetCurrentThreadId());
		HANDLE h = CreateFileW(g_crashPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (h != INVALID_HANDLE_VALUE) {
			DWORD w = 0;
			WriteFile(h, head, (DWORD)n, &w, nullptr);
			const char* snap = g_crashSnap[g_crashSnapIdx & 1];
			WriteFile(h, snap, (DWORD)lstrlenA(snap), &w, nullptr);
			CloseHandle(h);
		}
		if (g_miniDump) {
			HANDLE d = CreateFileW(g_dumpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (d != INVALID_HANDLE_VALUE) {
				MINIDUMP_EXCEPTION_INFORMATION mei = { GetCurrentThreadId(), ep, FALSE };
				g_miniDump(GetCurrentProcess(), GetCurrentProcessId(), d, (MINIDUMP_TYPE)(MiniDumpNormal | MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo),
					ep ? &mei : nullptr, nullptr, nullptr);
				CloseHandle(d);
			}
		}
	}
	return g_prevFilter ? g_prevFilter(ep) : EXCEPTION_CONTINUE_SEARCH;
}
#endif
static std::string ascii(const TCHAR* t) { std::string o; if (t) for (; *t; ++t) o += (*t > 0 && *t < 128) ? (char)*t : '?'; return o; }
// Lumen's state as text (each part copied before the next: the expressions share one text buffer).
static std::string stateText(Extension& e, const char* nl) {
	const std::string method = ascii(e.RenderMethod());
	const std::string info = ascii(e.DebugInfo());
	const std::string mem = ascii(e.MemoryUsage());
	const std::string err = ascii(e.LastError());
	std::string steps; for (const auto& l : g_recent) steps += std::string("  ") + l + nl;
	return std::string("Lumen build ") + kBuildId + nl + "Render method: " + method + nl + nl + "DebugInfo:" + nl + info + nl + nl + mem + nl + nl +
		"Recent steps:" + nl + steps + nl + "Last error: " + err + nl;
}
// The report text kept ready for a crash: Lumen's state now, and its recent steps.
static void refreshCrashSnapshot(Extension& e, bool force) {
	if (g_crashPath.empty()) return;
	const auto now = std::chrono::steady_clock::now();
	if (!force && std::chrono::duration<double>(now - g_crashSnapAt).count() < 1.0) return;
	g_crashSnapAt = now;
	const std::string t = stateText(e, "\r\n");
	const long next = (g_crashSnapIdx + 1) & 1;
	char* dst = g_crashSnap[next];
	const size_t len = (std::min)(t.size(), sizeof g_crashSnap[0] - 1);
	std::memcpy(dst, t.data(), len); dst[len] = 0;
	g_crashSnapIdx = next;                       // the handler now reads the new text
}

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
// front of DebugInfo and in LastError: Lumen doing more to the machine than it should (disk writes above all: Lumen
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

	S.engine.updateAttachments([this](long o, float& x, float& y) { return objPos(*this, o, x, y); });
	updateLightImages(*this, S);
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
	S.handleView = v; S.handleRendered = false;
	if (S.frameSkipMax > 0 && S.skipLeft > 0 && !S.maskDirty && texMethod(S) && S.gfx && S.gfx->uploaded &&
		uploadCoversView(S, v.camX, v.camY)) {
		--S.skipLeft; ++S.framesSkipped;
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
	const bool redraw = changed || camMoved || S.forceRedraw;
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

// Blend test: 4 rows x 9 columns of stretched 1x1 blits over the window, columns with Blend coefficient 0, 16 ... 128.
// By the SDK header coefficient 0 is solid black and 128 is invisible. Each row uses another flag combination, so one
// screenshot shows which combination really blends:
//   row 1: transparent=false, flags None        (the rectangles method's default)
//   row 2: transparent=true,  flags None
//   row 3: transparent=true,  flags CopyAlpha   (the SDK's default flags)
//   row 4: transparent=false, flags CopyAlpha
static void drawBlendTest(Extension& e, LumenState& S, Surface& D) {
	ensureDot(e, S);
	Surface& dot = *S.gfx->dot;
	const Rect one(0, 0, 1, 1);
	for (int row = 0; row < 4; ++row) {
		const bool transparent = (row == 1 || row == 2);
		const BlitOptions flags = (row >= 2) ? BlitOptions::CopyAlpha : BlitOptions::None;
		for (int col = 0; col <= 8; ++col) {
			const int x = 20 + col * 70, y = 20 + row * 60;
			dot.CopySection(one, D, Rect(x, y, x + 60, y + 50), transparent, flags, BlitOperation::Blend, (std::uint8_t)(col * 16));
		}
	}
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
	struct DrawTimer {   // how long Lumen's draw takes (DebugInfo "draw")
		LumenState& S; std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
		~DrawTimer() { S.drawMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); }
	} drawTimer{ S };
	static int displayCalls = 0;
	const bool logIt = displayCalls < 3;
	if (logIt) { ++displayCalls; crumb("display #" + std::to_string(displayCalls) + ": begin"); }
	if (S.engine.mapWidth() <= 0 || (S.engine.pixels().empty() && !S.engine.gpuMode())) return (REFLAG)0;
	if (S.handleRendered) {
		// Catch up with what moved after Handle: Fusion runs the events and the objects' movements after the extensions'
		// Handle, so attached lights and object shadows used the objects' positions from before them (a frame behind,
		// clearly so at low frame rates). Only what changed is worked out again.
		S.handleRendered = false;
		S.engine.updateAttachments([this](long o, float& x, float& y) { return objPos(*this, o, x, y); });
		S.engine.updateCasters([this, &S](long o, lumen::CasterInfo& ci) { return objCaster(*this, S, o, ci); });
		if (S.engine.render(S.handleView)) { S.maskDirty = true; ++S.displayCatchUps; }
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
	if (S.testPattern) { drawBlendTest(*this, S, D); return (REFLAG)0; }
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

// ------------------------------------------------------------------ helpers

static void fail(LumenState& S, const char* what, int id) {
	char b[96]; std::snprintf(b, sizeof b, "%s (light %d)", what, id); S.lastError = b;
}
static const TCHAR* text(LumenState& S, const std::string& s) {
	S.scratchW.assign(s.begin(), s.end());   // ASCII only
	return (const TCHAR*)S.scratchW.c_str();
}


// ------------------------------------------------------------------ actions

// Brightness is 0 to 100 in events and properties (the engine works in 0 to 1). Above 100 is allowed: extra-bright lights.
void Extension::SetAmbient(float p0) { lx->engine.setAmbient(p0 / 100.0f); }

// A new light takes the defaults (colour, fade from center, edge lighting); updating an existing light changes its
// position, radius, brightness and Lumen layer and keeps the rest.
void Extension::CreateLight(int p0, float p1, float p2, float p3, float p4, int p5) {
	LumenState& S = *lx;
	int id = p0;
	if (id < 0) { while (S.engine.find(S.nextAutoId)) ++S.nextAutoId; id = S.nextAutoId++; }
	const lumen::Light* ex = S.engine.find(id);
	const bool isNew = ex == nullptr;
	lumen::Light l;
	if (ex) l = *ex;
	else { l.color = S.defaultColor; l.falloff = S.defaultFalloff; l.edge = S.defaultEdge; }
	l.layer = lumenLayer(p5);
	l.id = id; l.x = p1; l.y = p2;
	l.radius = (std::max)(1.0f, p3);
	l.brightness = (std::max)(0.0f, p4 / 100.0f);
	if (!S.engine.setLight(l)) { S.lastError = "Light limit reached (" + std::to_string(S.engine.settings().maxLights) + " lights per Lumen object)"; return; }
	S.lastLightId = id;
	// Condition 0, On light created, is queued to run after the current event's actions. Generating it here (GenerateEvent)
	// re-enters the event loop from inside an action, which DarkEdif calls unintended use; it crashed the runtime at random
	// when lights were created at Start of Frame (reported in pull request 1).
	if (isNew) Runtime.PushEvent(0);
}

void Extension::DeleteLight(int p0) { if (!lx->engine.removeLight(p0)) fail(*lx, "Delete: no such light", p0); }
void Extension::DeleteAllLights() { lx->engine.clearLights(); }
void Extension::SetLightPosition(int p0, float p1, float p2) { if (!lx->engine.setPosition(p0, p1, p2)) fail(*lx, "Move: no such light", p0); }
void Extension::SetLightBrightness(int p0, float p1) { if (!lx->engine.setBrightness(p0, p1 / 100.0f)) fail(*lx, "Brightness: no such light", p0); }
void Extension::SetLightFalloff(int p0, float p1) { if (!lx->engine.setFalloff(p0, p1)) fail(*lx, "Falloff: no such light", p0); }
void Extension::SetLightEnabled(int p0, int p1) { if (!lx->engine.setEnabled(p0, p1 != 0)) fail(*lx, "Enable: no such light", p0); }

// Object parameters: Fusion calls these once for every selected instance of the chosen object.
void Extension::CreateLightOnObject(int p0, RunObject* p1, float p2, float p3, int p4, float p5, float p6) {
	if (!p1) return;
	const long fixed = Runtime.FixedFromRunObjPtr(p1);
	float ox = 0, oy = 0;
	if (!objPos(*this, fixed, ox, oy)) { lx->lastError = "Create light on object: object not found"; return; }
	if (p0 < 0) {
		// A new light (ID -1) the same as one this object already has is not added again. When Fusion cannot create an
		// object (its object limit reached), the next action runs for every instance of the object instead of the new
		// one: each time, every instance got one more light (tens of thousands, all drawn on top of each other).
		const int same = lx->engine.findAttached(fixed, p5, p6, (std::max)(1.0f, p2), lumenLayer(p4));
		if (same >= 0) { lx->lastLightId = same; return; }
	}
	CreateLight(p0, ox + p5, oy + p6, p2, p3, p4);
	lx->engine.attach(lx->lastLightId, fixed, p5, p6, true);   // follows the object; deleted when the object is destroyed
}

void Extension::AttachLightToObject(int p0, RunObject* p1, float p2, float p3) {
	if (!p1) return;
	if (!lx->engine.attach(p0, Runtime.FixedFromRunObjPtr(p1), p2, p3, true)) fail(*lx, "Attach: no such light", p0);
}

void Extension::DetachLight(int p0) { if (!lx->engine.detach(p0)) fail(*lx, "Detach: no such light", p0); }

void Extension::AddObstacleRect(int p0, int p1, int p2, int p3, int p4) {
	lx->engine.addObstacle(lumenLayer(p4), lumen::IRect{ p0, p1, p0 + p2, p1 + p3 });
}
void Extension::ClearObstacles(int p0) { if (p0 < 0) lx->engine.clearAllObstacles(); else lx->engine.clearObstacles(lumenLayer(p0)); }   // -1 = every layer
void Extension::RemoveObstacleRect(int p0, int p1, int p2, int p3) {
	if (!lx->engine.removeObstacleAnyLayer(lumen::IRect{ p0, p1, p0 + p2, p1 + p3 }))
		lx->lastError = "Remove shadow at custom rectangle: no rectangle with exactly that position and size";
}
void Extension::RemoveAllShadowCasterObjects() {
	for (auto& kv : lx->extCasters) extClear(*lx, kv.second);
	lx->extCasters.clear();
	lx->engine.clearCasters();
}

void Extension::SetAmbientColor(int p0, int p1, int p2) { lx->engine.setAmbientColor(rgbFrom(p0, p1, p2)); }
void Extension::SetLightColor(int p0, int p1, int p2, int p3) {
	if (!lx->engine.setColor(p0, rgbFrom(p1, p2, p3))) fail(*lx, "Color: no such light", p0);
}

// Another extension's object (a map, for example) casts shadows through its collision mask; anything else as before.
static bool isOtherExtension(Extension& e, RunObject* ro) {
	return ro && ro->get_rHo()->hoType >= kKpxBase && ro->get_rHo() != e.rdPtr->get_rHo();   // not Lumen itself
}
void Extension::AddShadowCasterObject(RunObject* p0, int p1) {
	if (!p0) { lx->extLastNote = "the action got no object"; return; }
	const long fixed = Runtime.FixedFromRunObjPtr(p0);
	HeaderObject* h = p0->get_rHo();
	const int type = h->hoType, mine = rdPtr->get_rHo()->hoType;
	const std::string who = "object type " + std::to_string(type) + " (Lumen " + std::to_string(mine) + "), rectangle " +
		std::to_string(h->get_ImgWidth()) + "x" + std::to_string(h->get_ImgHeight());
	if (isOtherExtension(*this, p0)) {
		std::string why;
		if (const sMask* m = extensionMask(*this, *lx, p0, why)) {
			auto& X = lx->extCasters[fixed];
			if (X.layer != lumenLayer(p1)) { extClear(*lx, X); X.layer = lumenLayer(p1); }
			lx->extLastNote = who + ": mask " + std::to_string(m->mkWidth) + "x" + std::to_string(m->mkHeight) + " from the extension";
			return;
		}
		lx->lastError = "Extension mask not used (" + why + "): its rectangle casts the shadow";
		lx->extLastNote = who + ": " + why + ", using its rectangle";
	} else lx->extLastNote = who + (type < kKpxBase ? ": a built-in object, not an extension" : ": Lumen itself");
	lx->engine.addCaster(fixed, lumenLayer(p1));
}
void Extension::RemoveShadowCasterObject(RunObject* p0) {
	if (!p0) return;
	const long fixed = Runtime.FixedFromRunObjPtr(p0);
	auto it = lx->extCasters.find(fixed);
	if (it != lx->extCasters.end()) { extClear(*lx, it->second); lx->extCasters.erase(it); }
	lx->engine.removeCaster(fixed);
}

void Extension::SetQuality(int p0) { lx->engine.setDivisor(p0); resetTextures(*lx); lx->maskDirty = true; lx->forceRedraw = true; }

void Extension::SetRenderOptions(int p0, int p1, int p2, int p3, int p4, int p5) {
	lx->forcedStrategy = (p0 >= 0 && p0 < M_COUNT && p0 != M_RETIRED_PNG) ? p0 : -1;
	lx->strategy = lx->forcedStrategy;               // -1 = choose again automatically
	lx->strategyConfirmed = lx->forcedStrategy >= 0; // forced methods are not remembered
	lx->levels = (std::max)(4, (std::min)(64, p1));
	lx->invertBlend = p2 != 0;
	lx->optTransparent = p3 < 0 ? -1 : (p3 != 0);
	lx->optCopyAlpha = p4 < 0 ? -1 : (p4 != 0);
	lx->optSmooth = p5 < 0 ? -1 : (p5 != 0);
	lx->maskDirty = true;
	lx->forceRedraw = true;
}

void Extension::SetShadowShape(int p0) {
	lx->shapeMode = p0 != 0 ? 1 : 0;
	++lx->shapeVersion;                          // casters are stamped again with or without silhouettes
}

void Extension::DebugShadowMask(int p0, int p1) {
	// 0 = measure (default); 1 = low bit first; 2 = high bit of a little-endian 16-bit word; 3 = high bit of each byte
	LumenState& S = *lx;
	S.maskLayoutSetting = (p0 >= 0 && p0 <= 3) ? p0 : 0;
	if (S.maskLayoutSetting == 0) { S.maskCalibrated = false; S.maskLayout = lumen::MASK_BYTE_MSB; S.maskInvert = false; }
	else {
		S.maskLayout = S.maskLayoutSetting == 1 ? lumen::MASK_LSB : S.maskLayoutSetting == 2 ? lumen::MASK_WORD_MSB : lumen::MASK_BYTE_MSB;
		S.maskInvert = p1 != 0;
		S.maskLayoutNote = "set by Debug: shadow mask bit layout";
	}
	lx->maskCache.clear();                       // masks are read again with the new layout
	++lx->shapeVersion;
}


void Extension::RescanBackdrops() { lx->backdropReset = true; }

// Lumen layers are always a parameter of the action that needs one, never a hidden default: Fusion runs object actions for
// the second and later instances AFTER the rest of the event's actions, so a default changed around an object action only
// reached the first instance.
void Extension::SetObjectShadowLayer(RunObject* p0, int p1) {
	if (!p0) return;
	auto it = lx->extCasters.find(Runtime.FixedFromRunObjPtr(p0));
	if (it != lx->extCasters.end()) { if (it->second.layer != lumenLayer(p1)) { extClear(*lx, it->second); it->second.layer = lumenLayer(p1); } return; }
	lx->engine.setCasterLayer(Runtime.FixedFromRunObjPtr(p0), lumenLayer(p1));
}
void Extension::SetLightShadowLayer(int p0, int p1) { if (!lx->engine.setLayer(p0, lumenLayer(p1))) fail(*lx, "Lumen layer: no such light", p0); }
void Extension::SetLightShapeCircle(int p0, float p1) { if (!lx->engine.setShape(p0, lumen::SHAPE_CIRCLE, p1)) fail(*lx, "Circle: no such light", p0); }
void Extension::SetLightShapeEllipse(int p0, float p1, float p2) { if (!lx->engine.setShape(p0, lumen::SHAPE_ELLIPSE, p1, p2)) fail(*lx, "Ellipse: no such light", p0); }
void Extension::SetLightShapeRectangle(int p0, float p1, float p2) { if (!lx->engine.setShape(p0, lumen::SHAPE_RECTANGLE, p1, p2)) fail(*lx, "Rectangle: no such light", p0); }
void Extension::SetLightShapeCone(int p0, float p1, float p2) { if (!lx->engine.setShape(p0, lumen::SHAPE_CONE, p1, p2)) fail(*lx, "Cone: no such light", p0); }
void Extension::SetLightRotation(int p0, float p1) { if (!lx->engine.setRotation(p0, p1)) fail(*lx, "Rotation: no such light", p0); }
void Extension::SetLightSoftness(int p0, float p1) { if (!lx->engine.setSoftness(p0, p1)) fail(*lx, "Softness: no such light", p0); }
// Light images. kind 0 = mask, 1 = projection.
static void setImageAnimation(Extension& e, LumenState& S, int kind, int id, RunObject* obj, int anim, int dir, float fps, int loop, int startFrame, int slot, int quality) {
	if (!S.engine.find(id)) { fail(S, kind ? "Projection: no such light" : "Mask: no such light", id); return; }
	if (slot < 0 || slot >= lumen::kLightImageLayers) { fail(S, kind ? "Projection: the slot is 0 or 1, not" : "Mask: the slot is 0 or 1, not", slot); return; }
	std::vector<int> ids; std::string why;
	auto& P = S.imagePlayers[{ id, kind * 2 + slot }];
	P = LumenState::ImagePlayer{};
	P.quality = (std::max)(0, (std::min)(lumen::kLightImageQualities - 1, quality));
	if (!animationFrames(S, obj, anim, dir, ids, why)) {
		// tables not readable: follow the object's own image instead (Fusion plays it), and say why
		S.imageNote = "animation not read (" + why + "): following the object's image instead";
		S.lastError = S.imageNote;
		P.follow = true; P.objFixed = obj ? e.Runtime.FixedFromRunObjPtr(obj) : 0;
		updateLightImages(e, S);
		return;
	}
	P.imageIds = ids;                                      // (frames are read when first shown)
	P.fps = (std::max)(0.0f, fps); P.loop = loop != 0;
	const int n = (int)ids.size();
	if (startFrame < 0) {                                  // random: lights sharing an animation do not move in step
		static std::uint32_t seed = 0x9E3779B9u;
		seed = seed * 1664525u + 1013904223u + (std::uint32_t)id * 2654435761u;
		P.startFrame = (int)((seed >> 8) % (std::uint32_t)n);
	} else P.startFrame = (std::min)(n - 1, startFrame);
	P.start = std::chrono::steady_clock::now();
	S.imageNote = "playing " + std::to_string(n) + " frames";
	updateLightImages(e, S);
}
void Extension::SetLightMaskAnimation(int p0, RunObject* p1, int p2, int p3, float p4, int p5, int p6, int p7, int p8) { setImageAnimation(*this, *lx, 0, p0, p1, p2, p3, p4, p5, p6, p7, p8); }
void Extension::SetLightProjectionAnimation(int p0, RunObject* p1, int p2, int p3, float p4, int p5, int p6, int p7, int p8) { setImageAnimation(*this, *lx, 1, p0, p1, p2, p3, p4, p5, p6, p7, p8); }
// Light image position, rotation and scale (kind 0 = mask, 1 = projection). Percent of the light's size -> its widths.
static bool imageSlotOk(LumenState& S, int kind, int slot, const char* what) {
	if (slot >= 0 && slot < lumen::kLightImageLayers) return true;
	fail(S, (std::string(kind ? "Projection " : "Mask ") + what + ": the slot is 0 or 1, not").c_str(), slot);
	return false;
}
static void noImageNote(LumenState& S, int kind, int id, int slot, const char* what) {   // (kept for when an image is set)
	const lumen::Light* l = S.engine.find(id);
	if (l && !(kind ? l->projs[slot] : l->masks[slot]).img)
		S.lastError = std::string(kind ? "Projection " : "Mask ") + what + ": slot " + std::to_string(slot) + " of light " + std::to_string(id) +
			" holds no " + (kind ? "projection" : "mask") + " yet (kept for when one is added)";
}
static void imagePosition(LumenState& S, int kind, int id, int slot, float x, float y, float sx, float sy) {
	if (!imageSlotOk(S, kind, slot, "position")) return;
	if (!S.engine.setImagePosition(id, kind, slot, x / 100.0f, y / 100.0f, sx / 100.0f, sy / 100.0f)) { fail(S, kind ? "Projection position: no such light" : "Mask position: no such light", id); return; }
	noImageNote(S, kind, id, slot, "position");
}
static void imageRotation(LumenState& S, int kind, int id, int slot, float angle, float speed) {
	if (!imageSlotOk(S, kind, slot, "rotation")) return;
	if (!S.engine.setImageRotation(id, kind, slot, angle, speed)) { fail(S, kind ? "Projection rotation: no such light" : "Mask rotation: no such light", id); return; }
	noImageNote(S, kind, id, slot, "rotation");
}
static void imageScale(LumenState& S, int kind, int id, int slot, float sx, float sy, int tile) {
	if (!imageSlotOk(S, kind, slot, "scale")) return;
	if (!S.engine.setImageScale(id, kind, slot, sx, sy, tile != 0)) { fail(S, kind ? "Projection scale: no such light" : "Mask scale: no such light", id); return; }
	noImageNote(S, kind, id, slot, "scale");
}
void Extension::SetLightMaskPosition(int p0, int p1, float p2, float p3, float p4, float p5) { imagePosition(*lx, 0, p0, p1, p2, p3, p4, p5); }
void Extension::SetLightProjectionPosition(int p0, int p1, float p2, float p3, float p4, float p5) { imagePosition(*lx, 1, p0, p1, p2, p3, p4, p5); }
void Extension::SetLightMaskRotation(int p0, int p1, float p2, float p3) { imageRotation(*lx, 0, p0, p1, p2, p3); }
void Extension::SetLightProjectionRotation(int p0, int p1, float p2, float p3) { imageRotation(*lx, 1, p0, p1, p2, p3); }
void Extension::SetLightMaskScale(int p0, int p1, float p2, float p3, int p4) { imageScale(*lx, 0, p0, p1, p2, p3, p4); }
void Extension::SetLightProjectionScale(int p0, int p1, float p2, float p3, int p4) { imageScale(*lx, 1, p0, p1, p2, p3, p4); }
void Extension::SetLightImageMemory(float p0) {
	lx->imageCacheLimit = (std::size_t)((std::max)(1.0f, (std::min)(4096.0f, p0)) * 1048576.0f);
	trimImageCache(*lx);
}
static void removeImage(LumenState& S, int kind, int id, int slot) {
	for (int k = 0; k < lumen::kLightImageLayers; ++k) if (slot < 0 || slot == k) S.imagePlayers.erase({ id, kind * 2 + k });
	const int sl = slot < 0 ? -1 : (std::min)(lumen::kLightImageLayers - 1, slot);
	if (!(kind ? S.engine.setProjection(id, sl, nullptr) : S.engine.setMask(id, sl, nullptr))) fail(S, kind ? "Remove projection: no such light" : "Remove mask: no such light", id);
}
void Extension::RemoveLightMask(int p0, int p1) { removeImage(*lx, 0, p0, p1); }
void Extension::RemoveLightProjection(int p0, int p1) { removeImage(*lx, 1, p0, p1); }

void Extension::SetLightEdge(int p0, float p1) { if (!lx->engine.setEdge(p0, p1)) fail(*lx, "Edge lighting: no such light", p0); }

void Extension::SetFrameSkipping(int p0) { lx->frameSkipMax = (std::max)(0, (std::min)(10, p0)); if (lx->skipLeft > lx->frameSkipMax) lx->skipLeft = lx->frameSkipMax; }

void Extension::SetColoredLights(int p0) { lx->engine.setTintEnabled(p0 != 0); }

void Extension::SetBackdropShadowsOn(int p0, int p1) {
	LumenState& S = *lx;
	S.backdropObstacles = p0 != 0;
	S.engine.setBackdropTarget(p1 >= 0 ? p1 : -1);      // -1 = lights of every Lumen layer
	S.backdropReset = true;
	if (!S.backdropObstacles) { S.engine.clearBackdrops(); S.backdropStatus = "off"; }
}
void Extension::SetBackdropPlatformShadows(int p0) {
	LumenState& S = *lx;
	if (S.backdropPlatforms == (p0 != 0)) return;
	S.backdropPlatforms = p0 != 0;
	S.backdropReset = true;
}
void Extension::SetBackdropFusionLayer(int p0) {
	LumenState& S = *lx;
	const int l = p0 > 0 ? p0 - 1 : -1;                 // Fusion layers are 1-based here; 0 = every layer that scrolls with the frame
	if (S.backdropFusionLayer == l) return;
	S.backdropFusionLayer = l;
	S.backdropReset = true;
}


void Extension::SetMaxRays(int p0) { lx->engine.setMaxRays(p0); }

void Extension::SetShadowPrecision(int p0) {
	LumenState& S = *lx;
	S.precisionRequested = (std::max)(1, (std::min)(16, p0));
	const int c = cellFor(S.frameW, S.frameH, S.precisionRequested, S.engine.grid().layerCount(), &S.precisionNote);
	if (S.precisionNote.find("requested") != std::string::npos) S.lastError = "Shadow " + S.precisionNote.substr(7) + ": the finer size needs more memory than Lumen's 64 MB budget for walls on this frame size";
	if (c == S.engine.grid().cell()) return;
	// a new grid: walls are read again (backdrops, other extensions' masks; objects and rectangles are stamped again)
	S.engine.resizeFrame(S.frameW, S.frameH, c);
	S.backdropReset = true;
	for (auto& kv : S.extCasters) { kv.second.tiles.clear(); kv.second.tilesX = kv.second.tilesY = 0; kv.second.read = false; kv.second.solidCells = 0; }
	S.maskDirty = true; S.forceRedraw = true;
}

void Extension::CreateCrashReport(const TCHAR* p0) {
	const std::wstring w = p0 ? std::wstring(p0) : std::wstring();
	if (w.empty()) { lx->lastError = "Create crash report: no file path"; return; }
	std::filesystem::path path(w);
	// Can the file be written there? Checked now, not at the crash: open it for appending (an existing file is kept as it
	// is), and take a file this check created away again.
	std::error_code ec;
	const bool existed = std::filesystem::exists(path, ec);
	{ std::ofstream f(path, std::ios::app); if (!f) { lx->lastError = "Create crash report: cannot write to " + path.string(); return; } }
	if (!existed) std::filesystem::remove(path, ec);
	std::filesystem::path dump = path; dump.replace_extension(".dmp");
	g_crashPath = path.wstring(); g_dumpPath = dump.wstring();
#ifdef _WIN32
	if (!g_miniDump) { HMODULE dh = LoadLibraryW(L"dbghelp.dll"); if (dh) g_miniDump = (MiniDumpWriteDumpFn)GetProcAddress(dh, "MiniDumpWriteDump"); }
	if (!g_filterSet) { g_prevFilter = SetUnhandledExceptionFilter(lumenCrashFilter); g_filterSet = true; }
#endif
	crumb("crash report armed: " + path.string());
	refreshCrashSnapshot(*this, true);
}
void Extension::CreateLogFile(const TCHAR* p0) {
	const std::wstring w = p0 ? std::wstring(p0) : std::wstring();
	if (w.empty()) { lx->lastError = "Create log file: no file path"; return; }
	std::filesystem::path path(w);
	const std::string t = "Lumen log\n" + stateText(*this, "\n");
	std::ofstream f(path, std::ios::trunc);
	if (!f) { lx->lastError = "Create log file: cannot write to " + path.string(); return; }
	f << t; diskWrote(t.size()); ++lx->logFilesWritten;
}
void Extension::DebugSceneCheck(int p0) { lx->sceneCheck = p0 != 0; if (!lx->sceneCheck) lx->sceneCheckText = "off"; }
void Extension::DebugCrashNow() {
	crumb("Debug: crash now");
	refreshCrashSnapshot(*this, true);
	volatile int* p = nullptr;
	*p = 0x4C554D4E;                             // a deliberate access violation (tests Create crash report)
}
void Extension::SetGlobalIllumination(float p0, float p1, float p2) { lx->engine.setGlobalIllumination(p0 / 100.0f, p1 > 0 ? p1 : 160.0f); lx->engine.setGiDepth(p2); }
float Extension::GlobalIlluminationDepth() { return lx->engine.giDepth(); }
float Extension::GlobalIllumination() { return lx->engine.giStrength() * 100.0f; }
float Extension::GlobalIlluminationReach() { return lx->engine.giReach(); }
void Extension::SetLightSoftShadow(int p0, float p1) { if (!lx->engine.setShadowSoftness(p0, p1)) fail(*lx, "Soft shadow: no such light", p0); }
void Extension::SetLightSpill(int p0, float p1) { if (!lx->engine.setSpill(p0, p1 / 100.0f)) fail(*lx, "Light spill: no such light", p0); }
float Extension::LightSpill(int p0) { auto* l = lx->engine.find(p0); return l ? l->spill * 100.0f : 0.0f; }
void Extension::SetLightArea(int p0, float p1, float p2, int p3, int p4) {
	if (!lx->engine.setArea(p0, p1 / 100.0f) || !lx->engine.setAreaFill(p0, p2, p3 != 0, p4 != 0)) fail(*lx, "Area light: no such light", p0);
}
float Extension::LightArea(int p0) { auto* l = lx->engine.find(p0); return l ? l->area * 100.0f : 0.0f; }
void Extension::SetLightHaze(int p0, float p1) { if (!lx->engine.setHaze(p0, p1 / 100.0f)) fail(*lx, "Haze: no such light", p0); }
float Extension::LightSoftShadow(int p0) { auto* l = lx->engine.find(p0); return l ? l->shadowSoftness : 0.0f; }
float Extension::LightHaze(int p0) { auto* l = lx->engine.find(p0); return l ? l->haze * 100.0f : 0.0f; }

void Extension::SetMaxTextureUpdates(int p0) { lx->maxUploadsPerSec = (std::max)(0, p0); }

void Extension::DebugStandardDrawing(int p0) {
	lx->softDrawing = p0 == 1;
	if (!lx->softDrawing && lx->softActive) { lx->softActive = false; lx->maskDirty = true; lx->forceRedraw = true; }
	if (lx->gfx) lx->gfx->soft.reset();
}

void Extension::DebugGpuRays(int p0) { lx->gpuRaysAllowed = p0 != 0; lx->maskDirty = true; lx->forceRedraw = true; }

void Extension::DebugGpuPremultiply(int p0) { lx->gpuPremultiply = p0 != 0; lx->maskDirty = true; lx->forceRedraw = true; }

void Extension::DebugBackdropMeaning(int p0) {
	lx->backdropMeaning = (p0 >= 0 && p0 <= 2) ? p0 : 0;
	lx->backdropReset = true;
}

void Extension::DebugShadowSource(int p0) {
	lx->shapeSource = (p0 >= 0 && p0 <= 2) ? p0 : 0;
	lx->maskCache.clear();
	++lx->shapeVersion;
}

void Extension::ShowBlendTest(int p0) {
	lx->testPattern = p0 != 0;
	lx->forceRedraw = true;
}

// ------------------------------------------------------------------ conditions

bool Extension::OnLightCreated() { return true; }
bool Extension::LightExists(int p0) { return lx->engine.find(p0) != nullptr; }
// The light's center is in a wall cell that blocks it: its own Lumen layer's walls, or backdrops when they block that layer.
bool Extension::LightInsideObstacle(int p0) {
	const lumen::Light* l = lx->engine.find(p0);
	if (!l) return false;
	const auto& g = lx->engine.grid();
	const int c = g.cell(), cx = (int)std::floor(l->x / c), cy = (int)std::floor(l->y / c);
	return g.solid(l->layer, cx, cy) || (lx->engine.backdropAffects(l->layer) && g.solid(lumen::kBackdropLayer, cx, cy));
}

// ------------------------------------------------------------------ light levels
// Light levels: the bounced light and light spill come from the graphics card. In each frame one was asked for, the last
// pass's grids are copied back if they are not yet (also when nothing is drawn: a still scene is not drawn again), and
// handed to the engine once they have arrived (a frame later; nothing waits for the card). Called from LumenDisplay.
void lumenSyncGpuGrids(LumenState& S) {
	if (!S.gfx || !S.gfx->gpu || !S.engine.gpuMode()) return;
	if (S.engine.takeLevelAsked()) S.gfx->gpu->refreshGridCopies();
	lumen::GpuGridCopy gi, sp;
	if (S.gfx->gpu->takeGridCopies(gi, sp)) { S.engine.setGiReadback(std::move(gi)); S.engine.setSpillReadback(std::move(sp)); }
}

// How lit one instance is, 0 to 100 (where: 0 = hot spot, 1 = the middle of its box, 2 = the most lit of its box's corners
// and middle). Its own shape does not shadow it (a shadow-casting player would otherwise always be in its own shadow).
static float objectLevel(Extension& e, LumenState& S, RunObject* ro, int where, int onlyLight) {
	HeaderObject* h = ro->get_rHo();
	const float x = (float)h->get_X(), y = (float)h->get_Y();
	const long fixed = (long)e.Runtime.FixedFromRunObjPtr(ro);
	auto at = [&](float px, float py) { return S.engine.lightLevel(px, py, onlyLight, fixed); };
	if (where == 0) return at(x, y) * 100.0f;
	const float l = x - (float)h->get_ImgXSpot(), t = y - (float)h->get_ImgYSpot(), w = (float)h->get_ImgWidth(), hh = (float)h->get_ImgHeight();
	const float cx = w > 0 ? l + w * 0.5f : x, cy = hh > 0 ? t + hh * 0.5f : y;
	float best = at(cx, cy);
	if (where >= 2 && w > 2 && hh > 2) {           // (corners one pixel inside the box)
		const float r = l + w - 1, b = t + hh - 1;
		best = (std::max)(best, (std::max)((std::max)(at(l + 1, t + 1), at(r, t + 1)), (std::max)(at(l + 1, b), at(r, b))));
	}
	return best * 100.0f;
}

// Keeps the instances of a condition's object (oiList) that pass, as Fusion's own object conditions do (negated: those that
// do not pass). True when some are kept: Fusion turns a negated condition's answer round, so it is turned round here first.
template <class Pass> static bool keepInstances(Extension& e, int oiList, Pass pass) {
#if defined(_WIN32) && defined(FUSION_INTERNAL_ACCESS)
	// Negated? The condition's event header sits just before its first parameter (Runtime.ParamZero). (Not
	// Runtime.CurrentEvent(): it reads param1, which for a condition whose first parameter is an object points at an
	// object, so it read the wrong memory and crashed at the first frame.)
	bool negated = false;
	if (const EventParam* p0 = e.Runtime.ParamZero) negated = (((const event2*)((const char*)p0 - CND_SIZE))->evtFlags2 & EVFLAG2_NOT) != 0;
	std::vector<objInfoList*> types;                // (a qualifier holds several object types)
	for (auto oil : DarkEdif::QualifierOIListIterator(e.rhPtr, (short)oiList, DarkEdif::Selection::Implicit)) types.push_back(oil);
	std::map<objInfoList*, std::vector<RunObject*>> kept;
	bool any = false;
	for (RunObject* ro : DarkEdif::ObjectIterator(e.rhPtr, (short)oiList, DarkEdif::Selection::Implicit)) {
		if (pass(ro) == negated) continue;
		kept[ro->get_rHo()->get_OiList()].push_back(ro); any = true;
	}
	for (objInfoList* oil : types) {                 // the selection: the kept instances of each type, chained
		const std::vector<RunObject*>& v = kept[oil];
		oil->set_NumOfSelected((int)v.size()); oil->set_EventCount(e.rhPtr->GetRH2EventCount());
		if (v.empty()) { oil->set_ListSelected(-1); continue; }
		short prev = v[0]->get_rHo()->get_Number();
		oil->set_ListSelected(prev);
		for (size_t i = 1; i < v.size(); ++i) {
			const short cur = v[i]->get_rHo()->get_Number();
			e.rhPtr->GetObjectListOblOffsetByIndex(prev)->get_rHo()->set_NextSelected(cur);
			prev = cur;
		}
		e.rhPtr->GetObjectListOblOffsetByIndex(prev)->get_rHo()->set_NextSelected(-1);
	}
	return any != negated;
#else
	RunObject* ro = e.Runtime.RunObjPtrFromFixed(oiList);   // (the mock: oiList is one object's fixed value)
	return ro && pass(ro);
#endif
}

bool Extension::ObjectIsLit(int p0, float p1, int p2) { return keepInstances(*this, p0, [&](RunObject* ro) { return objectLevel(*this, *lx, ro, p2, -1) >= p1; }); }
bool Extension::ObjectIsLitBy(int p0, int p1, float p2, int p3) { return keepInstances(*this, p0, [&](RunObject* ro) { return objectLevel(*this, *lx, ro, p3, p1 < 0 ? 0 : p1) >= p2; }); }
bool Extension::PointIsLit(float p0, float p1, float p2) { return lx->engine.lightLevel(p0, p1) * 100.0f >= p2; }
bool Extension::PointIsLitBy(int p0, float p1, float p2, float p3) { return lx->engine.lightLevel(p1, p2, p0 < 0 ? 0 : p0) * 100.0f >= p3; }
float Extension::LightLevelAt(float p0, float p1) { return lx->engine.lightLevel(p0, p1) * 100.0f; }
float Extension::LightLevelFromLight(int p0, float p1, float p2) { return lx->engine.lightLevel(p1, p2, p0 < 0 ? 0 : p0) * 100.0f; }
float Extension::LightLevelAtObject(int p0, int p1) {
	RunObject* ro = Runtime.RunObjPtrFromFixed(p0);
	return ro ? objectLevel(*this, *lx, ro, p1, -1) : -1.0f;
}
float Extension::LightLevelAtObjectFromLight(int p0, int p1, int p2) {
	RunObject* ro = Runtime.RunObjPtrFromFixed(p1);
	return ro ? objectLevel(*this, *lx, ro, p2, p0 < 0 ? 0 : p0) : -1.0f;
}

// ------------------------------------------------------------------ expressions

int Extension::LightCount() { return (int)lx->engine.lightCount(); }
// Lights whose circle reaches the window (with the lightmap's small margin), as of the last update.
int Extension::LightsOnScreen() { return lx->engine.stats().lightsVisible; }
const TCHAR* Extension::LightShape(int p0) {
	static const char* names[] = { "circle", "ellipse", "rectangle", "cone" };
	auto* l = lx->engine.find(p0);
	return text(*lx, l && l->shape >= 0 && l->shape <= 3 ? names[l->shape] : "");
}
float Extension::LightRotation(int p0) { auto* l = lx->engine.find(p0); return l ? l->rotation : 0.0f; }
float Extension::LightRadiusX(int p0) {
	auto* l = lx->engine.find(p0);
	return !l ? 0.0f : (l->shape == lumen::SHAPE_ELLIPSE || l->shape == lumen::SHAPE_RECTANGLE) ? l->sx : l->radius;
}
float Extension::LightRadiusY(int p0) {
	auto* l = lx->engine.find(p0);
	return !l ? 0.0f : (l->shape == lumen::SHAPE_ELLIPSE || l->shape == lumen::SHAPE_RECTANGLE) ? l->sy : l->radius;
}
float Extension::LightConeWidth(int p0) { auto* l = lx->engine.find(p0); return l && l->shape == lumen::SHAPE_CONE ? l->sx : 0.0f; }
static const lumen::LightLayer* imageLayer(LumenState& S, int id, int kind, int slot) {
	const lumen::Light* l = S.engine.find(id);
	if (!l || slot < 0 || slot >= lumen::kLightImageLayers) return nullptr;
	const lumen::LightLayer& L = kind ? l->projs[slot] : l->masks[slot];
	return L.img ? &L : nullptr;
}
static int imageFrame(LumenState& S, int id, int kind, int slot) {
	if (!imageLayer(S, id, kind, slot)) return -1;
	auto it = S.imagePlayers.find({ id, kind * 2 + slot });
	return (it != S.imagePlayers.end() && !it->second.follow && it->second.current >= 0) ? it->second.current : 0;
}
// where a light image is now: what 0 = X, 1 = Y (percent of the light's size), 2 = angle (degrees), 3 = scale X, 4 = scale Y
static float imagePlace(LumenState& S, int id, int kind, int slot, int what) {
	const lumen::LightLayer* L = imageLayer(S, id, kind, slot);
	if (!L) return what >= 3 ? 1.0f : 0.0f;
	float x, y, r; L->at(S.engine.clock(), x, y, r);
	return what == 0 ? x * 100.0f : what == 1 ? y * 100.0f : what == 2 ? r : what == 3 ? L->scaleX : L->scaleY;
}
int Extension::LightMaskFrame(int p0, int p1) { return imageFrame(*lx, p0, 0, p1); }
int Extension::LightProjectionFrame(int p0, int p1) { return imageFrame(*lx, p0, 1, p1); }
float Extension::LightMaskX(int p0, int p1) { return imagePlace(*lx, p0, 0, p1, 0); }
float Extension::LightMaskY(int p0, int p1) { return imagePlace(*lx, p0, 0, p1, 1); }
float Extension::LightMaskAngle(int p0, int p1) { return imagePlace(*lx, p0, 0, p1, 2); }
float Extension::LightMaskScaleX(int p0, int p1) { return imagePlace(*lx, p0, 0, p1, 3); }
float Extension::LightMaskScaleY(int p0, int p1) { return imagePlace(*lx, p0, 0, p1, 4); }
float Extension::LightProjectionX(int p0, int p1) { return imagePlace(*lx, p0, 1, p1, 0); }
float Extension::LightProjectionY(int p0, int p1) { return imagePlace(*lx, p0, 1, p1, 1); }
float Extension::LightProjectionAngle(int p0, int p1) { return imagePlace(*lx, p0, 1, p1, 2); }
float Extension::LightProjectionScaleX(int p0, int p1) { return imagePlace(*lx, p0, 1, p1, 3); }
float Extension::LightProjectionScaleY(int p0, int p1) { return imagePlace(*lx, p0, 1, p1, 4); }
float Extension::LightFalloff(int p0) { auto* l = lx->engine.find(p0); return l ? l->falloff : 0.0f; }
int Extension::LightEnabled(int p0) { auto* l = lx->engine.find(p0); return l && l->enabled ? 1 : 0; }
float Extension::LightDepthIntoWalls(int p0) { auto* l = lx->engine.find(p0); return l ? l->edge : 0.0f; }
int Extension::LightLumenLayer(int p0) { auto* l = lx->engine.find(p0); return l ? l->layer : 0; }
float Extension::LightSoftness(int p0) { auto* l = lx->engine.find(p0); return l ? l->softness : 0.0f; }
int Extension::LastLightID() { return lx->lastLightId; }
float Extension::LightX(int p0) { auto* l = lx->engine.find(p0); return l ? l->x : 0.0f; }
float Extension::LightY(int p0) { auto* l = lx->engine.find(p0); return l ? l->y : 0.0f; }
float Extension::LightRadius(int p0) { auto* l = lx->engine.find(p0); return l ? l->radius : 0.0f; }
float Extension::LightBrightness(int p0) { auto* l = lx->engine.find(p0); return l ? l->brightness * 100.0f : 0.0f; }
float Extension::Ambient() { return lx->engine.ambient() * 100.0f; }
int Extension::AmbientColor() { return (int)toColorRef(lx->engine.ambientColor()); }
int Extension::LightColor(int p0) { auto* l = lx->engine.find(p0); return l ? (int)toColorRef(l->color) : 0; }
// The drawing method in use: "gpu", "direct", "rectangles", "alpha lock", "alpha surface", or "none" before the first draw.
// What Lumen holds in memory, by part: processor memory first, then the graphics card's.
const TCHAR* Extension::MemoryUsage() {
	LumenState& S = *lx;
	const auto m = S.engine.memory();
	const double MB = 1048576.0;
	std::size_t images = S.imageCacheBytes, ext = 0;
	for (const auto& kv : S.extCasters) ext += kv.second.tiles.capacity() * sizeof(kv.second.tiles[0]);
	std::size_t gpu = 0, cpuTex = 0;
	if (const LumenGfx* G = S.gfx) {
		gpu += (std::size_t)G->directW * G->directH * 4;          // direct method: the texture
		cpuTex += (std::size_t)G->directW * G->directH * 5;       // ... and its memory surface (colour + alpha)
		cpuTex += G->lastFull.capacity() * 4;
#if defined(_WIN32) && defined(FUSION_INTERNAL_ACCESS)
		if (G->gpu) gpu += (std::size_t)G->gpu->memoryBytes() + (std::size_t)G->gpuW * G->gpuH * 4;
#endif
	}
	const std::size_t cpu = m.wallGrids + m.lightCaches + m.lightmap + images + ext + cpuTex;
	char b[640];
	std::snprintf(b, sizeof b,
		"Lumen memory: %.1f MB in total. Processor: wall grids %.1f MB (%d layers, %d px cells; %s), light data %.1f MB, "
		"lightmap %.1f MB, light images %.1f MB (%d pictures), extension masks %.1f MB, "
		"textures %.1f MB. Graphics card: %.1f MB.",
		(cpu + gpu) / MB, m.wallGrids / MB, m.wallLayers, S.engine.grid().cell(), S.precisionNote.c_str(), m.lightCaches / MB,
		m.lightmap / MB, images / MB, (int)S.imageCache.size(), ext / MB, cpuTex / MB, gpu / MB);
	return text(S, b);
}

const TCHAR* Extension::RenderMethod() { return text(*lx, lx->strategy < 0 ? std::string("none") : std::string(methodName(lx->strategy))); }

const TCHAR* Extension::DebugInfo() {
	LumenState& S = *lx;
	int effSoft = 0, effHaze = 0;
	int effArea = 0, effSpill = 0;
	const auto& af = S.engine.areaFades();
	const std::string fadeText = af.entered + af.opened + af.shut == 0 ? std::string() :
		" (fades started: " + std::to_string(af.entered) + " entering an area, " + std::to_string(af.opened) + " opening (a door), " + std::to_string(af.shut) + " closing)";
	S.engine.forEachEnabledLight([&](const lumen::Light& L) { effSoft += L.shadowSoftness > 0; effHaze += L.haze > 0; effArea += L.area > 0; effSpill += L.spill > 0; });
	char giText[64] = "off";
	if (S.engine.giStrength() > 0) std::snprintf(giText, sizeof giText, "%.0f%%, reach %.0f px, depth %.0f", S.engine.giStrength() * 100.0f, S.engine.giReach(), S.engine.giDepth());
	const lumen::Stats& st = S.engine.stats();
	const LumenGfx* G = S.gfx;
	std::string gpuText = (G && G->gpuNote == "not used" && !g_gpuHistory.empty()) ? g_gpuHistory : G ? G->gpuNote : "-";
	std::string extText = S.extCasters.empty() ? std::string("none") : std::to_string(S.extCasters.size()) + " objects";
	extText += " [last request: " + S.extLastNote + "; " + S.kpjNote + "]";
	for (const auto& kv : S.extCasters) { extText += "; " + kv.second.note + ", solid cells " + std::to_string(kv.second.solidCells) + " on Lumen layer " + std::to_string(kv.second.layer) + ", " + std::to_string(kv.second.nearTiles) + " tiles in light reach"; break; }
#if defined(_WIN32) && defined(FUSION_INTERNAL_ACCESS)
	if (G && G->gpu) {
		char t[160];
		std::snprintf(t, sizeof t, ", prepare %.3f ms, send and draw %.3f ms (Fusion's render target %.3f, Lumen's uploads and draw %.3f)", S.gpuPrepMs, S.loadMs, S.gpuFusionMs, S.gpuOwnMs); gpuText += t;
		if (G->gpu->gpuMs() >= 0) { std::snprintf(t, sizeof t, ", card time %.3f ms per pass", G->gpu->gpuMs()); gpuText += t; }
		const std::string st = G->gpu->stats();
		if (!st.empty()) gpuText += ", " + st;
	}
#endif
	char b[4096];
	std::snprintf(b, sizeof b,
		"lights %d (visible %d, rebuilt %d%s), rays %ld on the processor, %ld on the graphics card, composes %d, lightmap %dx%d at pixel size %d, "
		"window %dx%d, handle %.2f ms, mask write %.2f ms, method %s%s (blits %d, levels %d), transparent %d, copyalpha %d, smooth %d, "
		"shadow shape mode %d state %d masks %d (copy alpha %d, copy mask %d, bank mask %d, box %d), last [%s], mask layout %s, "
		"gpu: %s, direct: %s, color %s, last update %d uploads, write %.2f upload %.2f ms, "
		"uploads %ld skipped %ld deferred %ld, frame skipping up to %d (skipped %ld, calculation %.2f ms on %d threads, upload cost %.1f ms), "
		"backdrops %s (%s, %s, %s): tiles %d queued %d, cells %ld, tests %ld, re-check %.3f ms per frame (%d tiles in reach, round every %.1f s; %ld tiles checked, %ld changed, %.2f us per Fusion test), "
		"extension masks: %s (%.3f ms per frame), light images: %s (%d playing, %d cached, %.1f of %.0f MB%s), scene check: %s, effects: soft shadow on %d lights, haze on %d, area light on %d%s, light spill on %d, global illumination %s (Direct3D 11 GPU method only), files: crash report %s, log files written %ld, crash fallback %s, always-on log %s (%s), handles %ld draws %ld (last frame %d) frame surface changes %d, display %s (full redraws %ld%s, zone draws %ld, clip at full redraw %s, at zone draw %s, draw %.2f ms, frames [%s]), standard drawing %s (%s, %ld draws, last frame: %ld pixels redrawn by Fusion, %ld of them back to the scene, %d screen zones, %ld pixels), ambient-only scrolls %ld",
		st.lightsTotal, st.lightsVisible, st.lightsRecomputed, S.engine.lightsWaiting() ? (", waiting for walls to be read " + std::to_string(S.engine.lightsWaiting())).c_str() : "", st.raysCast, st.raysGpu, st.composes,
		S.engine.mapWidth(), S.engine.mapHeight(), S.engine.settings().divisor,
		S.winW, S.winH, S.lastRenderMs, S.lastMaskMs, methodName(S.strategy), S.strategyConfirmed ? " (confirmed)" : "",
		S.runCount, S.levels, optTransparent(S) ? 1 : 0, optCopyAlpha(S) ? 1 : 0, optSmooth(S) ? 1 : 0,
		S.shapeMode, S.shapeState, S.shapeMasks, S.shapeFrom[1], S.shapeFrom[2], S.shapeFrom[3], S.shapeFrom[0], S.shapeLast.c_str(), S.maskLayoutNote.c_str(),
		gpuText.c_str(),
		(G && G->directNote == "not used" && !g_directHistory.empty()) ? g_directHistory.c_str() : G ? G->directNote.c_str() : "-", S.engine.colorInUse() ? (S.engine.tintEnabled() ? "on" : "on (ambient only, colored lights off)") : (S.engine.tintEnabled() ? "off" : "off (colored lights off)"),
		S.lastUploads, S.encodeMs + S.writeMs, S.loadMs,
		S.uploads, S.uploadsSkipped, S.uploadsDeferred, S.frameSkipMax, S.framesSkipped, S.lastCalcMs, S.engine.threads() + 1, S.avgFullMs,
		S.backdropObstacles ? "on" : "off", S.backdropStatus.c_str(), S.bdMeaningNote.c_str(), S.bdLayerNote.c_str(), S.scanner.tilesDone(), S.scanner.tilesQueued(),
		S.scanner.cellsFound(), S.scanner.tests(), S.bdRecheckMs, S.scanner.sweepTiles(), S.recheckSweepSec, S.scanner.tilesRechecked(), S.scanner.tilesChanged(), S.bdTestUs, extText.c_str(), S.lastExtMs, S.imageNote.c_str(), (int)S.imagePlayers.size(), (int)S.imageCache.size(), S.imageCacheBytes / 1048576.0, S.imageCacheLimit / 1048576.0, S.imagesLetGo ? (", let go " + std::to_string(S.imagesLetGo)).c_str() : "", S.sceneCheckText.c_str(), effSoft, effHaze, effArea, fadeText.c_str(), effSpill, giText, g_crashPath.empty() ? std::string("not set up").c_str() : ("armed (" + std::filesystem::path(g_crashPath).string() + ")").c_str(), S.logFilesWritten, g_crashMemory ? "on" : "off", g_logFiles ? "on" : "off", ("Lumen-*" + g_fileTag).c_str(), S.handles, S.draws, S.drawsLastFrame, S.frameSurfaceChanges,
		S.softwareDisplay ? "standard" : "direct3d", S.redisplays, S.alwaysRedisplay ? ", every frame" : ", only on changes", S.zoneDraws, S.clipFull.c_str(), S.clipZone.c_str(), S.drawMs, S.frameTrace.c_str(),
		!S.softDrawing ? "fusion" : S.softActive ? "lumen (experimental)" : "fusion", G ? G->softNote.c_str() : "-", S.softDraws, G ? G->soft.changedPixels() : 0L, G ? G->soft.restoredPixels() : 0L, S.softZones, S.softZonePixels, S.uniformMoves);
	// What Lumen costs the machine (last full second), first, after any warning.
	std::uint64_t gmem = 0;
	if (G) {
		gmem += (std::uint64_t)G->directW * G->directH * 4;            // direct method texture
#if defined(_WIN32) && defined(FUSION_INTERNAL_ACCESS)
		if (G->gpu) gmem += G->gpu->memoryBytes() + (std::uint64_t)G->gpuW * G->gpuH * 4;
#endif
	}
	const auto& H = S.hw;
	char hwb[512];
	std::snprintf(hwb, sizeof hwb,
		"hardware: processor %.3f ms per frame (worst %.3f), graphics card %.2f MB/s sent (%.1f KB per pass, %.0f passes/s), "
		"graphics memory %.1f MB, disk %llu bytes in %llu writes this run (%llu in the last minute), %s. ",
		H.cpuAvg, H.cpuWorst, H.gpuMBps, H.gpuKBPerPass, H.passesPerSec, gmem / 1048576.0,
		(unsigned long long)g_diskBytes, (unsigned long long)g_diskWrites, (unsigned long long)H.diskLastMinute, S.precisionNote.c_str());
	return text(S, H.warnings + hwb + b);
}

const TCHAR* Extension::LastError() { return text(*lx, lx->lastError); }

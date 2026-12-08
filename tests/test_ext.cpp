#include "Common.hpp"
#include "LumenGfx.hpp"
#include "lumen_mask.hpp"
#include <cmath>
#include <map>
#include <vector>
#include <cstdlib>
#include <filesystem>
#include <sstream>
#include <cstdio>
#include <chrono>
#include <cstring>
#include <algorithm>
#include <fstream>
#include <iterator>
#include <string>

bool g_mockDirect = false;
namespace DarkEdif { std::vector<Blit> g_blits; int g_negViolations = 0; bool g_blitWhileLocked = false; int g_pngLoads = 0; std::wstring g_lastPngPath;
	bool g_failPngLoad = false; const Surface* g_lastBlitSource = nullptr; }
std::map<int, MockBankImage> g_bank; int g_bankLocks = 0, g_bankOpen = 0, g_alphaOpen = 0, g_maskCalls = 0, g_copies = 0;
int g_maskLayout = 2; bool g_maskInverted = false;
static const std::map<std::string, std::wstring> kDefaultProps = {
	{ "Ambient brightness (%)", L"0" }, { "Ambient color", L"0" }, { "Backdrops cast shadows", L"1" },
	{ "Use exact object shapes for shadows", L"1" }, { "Lightmap pixel size", L"2" },
	{ "Colored lights", L"1" }, { "Light calculation frame skipping", L"0" }, { "Global illumination (DX11)", L"0" }, { "Light image memory limit (MB)", L"32" },
	{ "Shadow rays per light", L"1024" }, { "Shadow precision (px)", L"2" } };
std::map<std::string, std::wstring> g_props = kDefaultProps;
int g_unknownProps = 0;
using DarkEdif::g_blits;
using DarkEdif::BlitOperation;
using DarkEdif::BlitOptions;
static int g_checks = 0, g_fail = 0;
static const int CELL = 2;   // obstacle grid cell of the test frames (2000 x 1500 and smaller)
#define CHECK(c) do { ++g_checks; if (!(c)) { ++g_fail; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

// A stand-in for the Direct3D 11 renderer: counts the light amount copies asked for and hands back a bounced light grid.
struct FakeGpu : lumen::GpuRenderer {
	int refreshes = 0; bool ready = false;
	bool render(const lumen::GpuFrame&, std::string&) override { return false; }
	std::string describe() const override { return "fake"; }
	void refreshGridCopies() override { ++refreshes; ready = true; }
	bool takeGridCopies(lumen::GpuGridCopy& gi, lumen::GpuGridCopy& spill) override {
		if (!ready) return false;
		ready = false;
		gi = lumen::GpuGridCopy(); gi.w = gi.h = 4; gi.cell = 1000; gi.strength = 0.8f; gi.data.assign(4 * 4 * 4, 1.0f);   // bounced light everywhere
		spill = lumen::GpuGridCopy();
		return true;
	}
};
// The backdrop options in one go (the three actions that set them)
static void backdropShadows(Extension& x, int on, int fusionLayer, int lumenLayer, int platforms) {
	x.SetBackdropFusionLayer(fusionLayer); x.SetBackdropPlatformShadows(platforms); x.SetBackdropObstacleShadows(on, lumenLayer);
}
static RunObject makeObj(int fixed, int x, int y, int w, int h, int sx, int sy) {
	RunObject o; o.fixed = fixed; o.ho.x = x; o.ho.y = y; o.ho.imgW = w; o.ho.imgH = h; o.ho.spotX = sx; o.ho.spotY = sy; return o;
}

static std::string slurp(const std::string& p) { std::ifstream f(p); return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>()); }
static std::string makeDir(const char* name) {
	std::string d = (std::filesystem::temp_directory_path() / name).string();
	std::filesystem::remove_all(d); std::filesystem::create_directories(d); return d;
}

static std::vector<std::string> diamondRows(int n) {
	std::vector<std::string> rows(n, std::string(n, '.')); const int c = n / 2;
	for (int y = 0; y < n; ++y) for (int x = 0; x < n; ++x) if (std::abs(x - c) + std::abs(y - c) <= c) rows[y][x] = 'X';
	return rows;
}
static std::vector<std::string> triangleRows(int n) {               // asymmetric: lower-left half filled
	std::vector<std::string> rows(n, std::string(n, '.'));
	for (int y = 0; y < n; ++y) for (int x = 0; x <= y; ++x) rows[y][x] = 'X';
	return rows;
}
// Fusion's background collision mask, as rh4ColMaskTestRect sees it: obstacle (plane 0) and platform (plane 1) backdrops
// on Fusion layer indexes. Fusion keeps the mask only around the window unless "Total collision mask" is set, so a test
// outside the current mask area counts as a mistake and finds nothing.
struct MockBd { int l, t, r, b, layer, plane; };
static std::vector<MockBd> g_backdrops;
static int g_maskL = 0, g_maskT = 0, g_maskR = 640, g_maskB = 480, g_colMaskOutside = 0;
static long g_colMaskCalls = 0;
static bool g_colMaskFree = false;    // true: answers TRUE when the rectangle is free (what Fusion did on the first real run)
static BOOL mockColMask(HeaderObject*, int x, int y, int sx, int sy, int layer, int plan) {
	++g_colMaskCalls;
	if (x < g_maskL || y < g_maskT || x + sx > g_maskR || y + sy > g_maskB) { ++g_colMaskOutside; return FALSE; }
	bool hit = false;
	for (auto& b : g_backdrops)
		if ((layer < 0 || layer == b.layer) && plan == b.plane && x < b.r && b.l < x + sx && y < b.b && b.t < y + sy) hit = true;
	return hit != g_colMaskFree;
}

static RunObject makeActive(int fixed, int x, int y, int w, int h, int image) {
	RunObject o = makeObj(fixed, x, y, w, h, w / 2, h / 2);
	o.ho.hoType = (short)OBJ::ACTIVE; o.hasRoc = true; o.roc.image = image; return o;
}

// The full-texture upload holds the visible part of the lightmap: compare it with that part, pixel by pixel.
// The direct method's texture holds the whole lightmap; the visible part (G.mw x G.mh at G.directSrcX/Y) is what was written.
static bool texMatchesLightmap(const Extension& x, const DarkEdif::Surface* tex, bool colour = false) {
	if (!tex || !x.lx->gfx) return false;
	const LumenGfx& G = *x.lx->gfx;
	const int d = x.lx->engine.settings().divisor, mw = x.lx->engine.mapWidth();
	const int x0 = (G.texOriginX - x.lx->engine.originPxX()) / d, y0 = (G.texOriginY - x.lx->engine.originPxY()) / d;
	if (x0 != G.directSrcX || y0 != G.directSrcY || x0 < 0 || y0 < 0 || tex->w < (size_t)(x0 + G.mw) || tex->h < (size_t)(y0 + G.mh)) return false;
	const auto& px = x.lx->engine.pixels();
	for (int y = 0; y < G.mh; ++y)
		for (int xx = 0; xx < G.mw; ++xx) {
			const std::uint32_t v = px[(size_t)(y0 + y) * mw + x0 + xx];
			if (tex->alphaPlane[(size_t)(y0 + y) * tex->alphaPitch + x0 + xx] != (v >> 24)) return false;
			if (colour && tex->pix[(size_t)(y0 + y) * tex->w + x0 + xx] != (v & 0xFFFFFF)) return false;
		}
	return true;
}

void lumenTestFiles(bool on);
int main() {
	lumenTestFiles(true);                // most tests below check the old always-on files: switched on for them
	const std::string dir1 = makeDir("lumen_t1");
	setenv("TMPDIR", dir1.c_str(), 1);
	Frame frame; RunHeader rh; rh.rhFrame = &frame;
	EDITDATA ed;
	RunObject self; HeaderObject& ho = self.ho;
	Extension e(&rh, &self, &ed);

	e.SetRenderOptions(0, 16, 0, -1, -1, -1);                  // this flow checks the alpha-lock method; auto-selection is tested below
	// constructed from properties: "Pixel size" = 2
	CHECK(e.lx && e.lx->engine.settings().divisor == 2 && e.lx->winW == 640);
	// manual display: the object is sized to the window (not the editor size) so Fusion calls Display()
	CHECK(ho.sizeW == 640 && ho.sizeH == 480 && ho.setSizeCalls == 1);

	e.SetAmbientBrightness(0);
	e.CreateLightAtPosition(1, 200, 150, 100, 100);
	CHECK(e.Runtime.events == 1 && e.LastCreatedLightID() == 1 && e.NumberOfLights() == 1);
	CHECK(e.Runtime.generated == 0);                           // queued, never generated from inside the action
	e.CreateLightAtPosition(1, 210, 150, 100, 100);                 // update: no second event
	CHECK(e.Runtime.events == 1 && e.LightX(1) == 210.0f);
	e.CreateLightAtPosition(-1, 400, 300, 60, 50);                  // auto id
	CHECK(e.LastCreatedLightID() != 1 && e.NumberOfLights() == 2 && e.Runtime.events == 2);
	CHECK(e.LightExists(1) && !e.LightExists(77));

	CHECK(e.LumenHandle() == REFLAG::DISPLAY);
	CHECK(e.Runtime.posCalls == 1 && e.Runtime.posX == 0 && e.Runtime.posY == 0);   // object moved to the window origin
	g_blits.clear();
	CHECK(e.LumenDisplay() == REFLAG(0));

	// one blit of one per-pixel-alpha surface; alpha is applied (not copied) and edges are smoothed
	CHECK(g_blits.size() == 1);
	const auto& b0 = g_blits[0];
	CHECK(b0.op == BlitOperation::Copy);
	CHECK(b0.flags == BlitOptions::AntiAliasing);
	CHECK(b0.srcW == e.lx->engine.mapWidth() && b0.srcH == e.lx->engine.mapHeight());
	CHECK(b0.dr - b0.dl == e.lx->engine.blitWidth() && b0.db - b0.dt == e.lx->engine.blitHeight());
	CHECK(e.lx->strategy == 0 && e.lx->strategyConfirmed);     // forced methods are not written to the method file
	const DarkEdif::Surface* mask = DarkEdif::g_lastBlitSource;
	CHECK(mask && mask->hasAlpha && mask->w == (size_t)e.lx->engine.mapWidth());
	CHECK(!mask->transparencyFromAlpha && mask->setAlphaCalls == 0);   // neither SetTransparencyToAlpha nor SetAlpha (SetAlpha crashed)
	CHECK(mask->alphaLocks >= 1);                              // alpha plane written through the lock
	CHECK(mask->pixelsSet == 0);                               // SetPixel moves colour only, so it is never used
	CHECK(!DarkEdif::g_blitWhileLocked && !mask->lockedAlpha); // alpha plane unlocked before the blit
	CHECK(mask->lastFill == DarkEdif::ColorRGB(0, 0, 0));      // RGB is black
	// the ALPHA PLANE holds the darkness (rows are padded: index with the pitch, not the width)
	CHECK(mask->alphaPitch % 4 == 0);
	auto A = [&](int wx, int wy) {
		const int gx = wx / 2 - e.lx->engine.originPxX() / 2, gy = wy / 2 - e.lx->engine.originPxY() / 2;
		return (unsigned)mask->alphaPlane[(size_t)gy * mask->alphaPitch + gx];
	};
	CHECK(A(210, 150) < 20);                                   // bright at the light
	CHECK(A(0, 0) == 255);                                     // fully dark far away
	CHECK((int)A(210, 150) == e.lx->engine.darknessAtWorld(210, 150));
	for (std::size_t y = 0; y < mask->h; ++y)                  // padding bytes after each row are never written
		for (int x = (int)mask->w; x < mask->alphaPitch; ++x) CHECK(mask->alphaPlane[y * mask->alphaPitch + x] == 255);
	CHECK(e.LumenHandle() == REFLAG(0));                       // nothing changed

	rh.winX = 3;                                               // camera moved: redraw requested
	CHECK(e.LumenHandle() == REFLAG::DISPLAY);
	CHECK(e.Runtime.posCalls == 2 && e.Runtime.posX == 3);
	g_blits.clear(); e.LumenDisplay();
	CHECK(g_blits.size() == 1 && g_blits[0].dl == e.lx->engine.originPxX() - 3);   // camera read at draw time
	rh.winX = 5;                                               // scrolled again before drawing: no lag
	g_blits.clear(); e.LumenDisplay();
	CHECK(g_blits.size() == 1 && g_blits[0].dl == e.lx->engine.originPxX() - 5);
	rh.winX = 3;
	rh.rh3.rh3WindowSx = 800;                                  // window resized: object follows
	CHECK(e.LumenHandle() == REFLAG::DISPLAY && ho.sizeW == 800 && ho.setSizeCalls == 2);
	rh.rh3.rh3WindowSx = 640; e.LumenHandle();

	// ambient lifts darkness
	e.SetAmbientBrightness(100);
	CHECK(e.LumenHandle() == REFLAG::DISPLAY);
	g_blits.clear(); e.LumenDisplay();
	CHECK(DarkEdif::g_lastBlitSource->alphaPlane[0] == 0);     // fully lit: transparent mask
	e.SetAmbientBrightness(0); e.LumenHandle();

	// obstacle rectangles and layers
	e.AddShadowAtRectangle(230, 100, 16, 100, 0);
	CHECK(e.LumenHandle() == REFLAG::DISPLAY);
	e.RemoveShadowsAtAllRectangles(0);
	CHECK(e.LumenHandle() == REFLAG::DISPLAY);

	// render options + quality + errors
	e.SetRenderOptions(0, 16, 0, -1, 1, -1); g_blits.clear(); e.LumenDisplay();
	CHECK(g_blits.size() == 1 && g_blits[0].flags == (BlitOptions::AntiAliasing | BlitOptions::CopyAlpha));
	e.SetRenderOptions(0, 16, 0, -1, 0, -1); g_blits.clear(); e.LumenDisplay();
	CHECK(g_blits[0].flags == BlitOptions::AntiAliasing);
	e.SetLightmapPixelSize(4); CHECK(e.LumenHandle() == REFLAG::DISPLAY && e.lx->engine.settings().divisor == 4);
	e.LumenDisplay();
	e.SetLightShapeCircle(999, 10);
	CHECK(std::wcsstr(e.LastErrorMessage(), L"no such light") != nullptr);
	CHECK(std::wcsstr(e.DebugInformation(), L"lights 2") != nullptr);
	e.RemoveLight(1); CHECK(e.NumberOfLights() == 1);
	e.RemoveAllLights(); CHECK(e.NumberOfLights() == 0);

	// ---- objects (Object parameters: the action receives each RunObject*)
	e.SetLightmapPixelSize(2); e.LumenHandle();
	RunObject player = makeObj(0x10001, 300, 200, 32, 32, 16, 16);
	e.Runtime.objects[player.fixed] = &player;
	e.CreateLightAtObject(5, &player, 90, 100, 0, -10);
	CHECK(e.LightExists(5) && e.LightX(5) == 300.0f && e.LightY(5) == 190.0f);
	player.ho.x = 350; e.LumenHandle();
	CHECK(e.LightX(5) == 350.0f);                              // follows the object
	e.CreateLightAtObject(-1, nullptr, 90, 100, 0, 0);     // null object: ignored, no crash
	CHECK(e.NumberOfLights() == 1);
	{   // a new light (-1) like one the object already has is not added again (Fusion's object limit: the action runs for
		// every instance each time); a different one is
		e.CreateLightAtObject(-1, &player, 60, 100, 0, 0); CHECK(e.NumberOfLights() == 2);
		const int first = e.lx->lastLightId;
		for (int k = 0; k < 5; ++k) e.CreateLightAtObject(-1, &player, 60, 100, 0, 0);
		CHECK(e.NumberOfLights() == 2 && e.lx->lastLightId == first);
		e.CreateLightAtObject(-1, &player, 60, 100, 8, 0); CHECK(e.NumberOfLights() == 3);   // another offset: a new light
		e.RemoveLight(first); e.RemoveLight(e.lx->lastLightId); CHECK(e.NumberOfLights() == 1);
		// Fusion at its object limit (the object was not created; the action runs for every instance): an object that
		// has a light gets no new one, whatever its radius; one without a light still gets one
		RunObject other = makeObj(0x10003, 100, 100, 16, 16, 8, 8);
		e.Runtime.objects[other.fixed] = &other;
		e.rhPtr->rhNObjects = e.rhPtr->rhMaxObjects;
		for (int k = 0; k < 5; ++k) { e.CreateLightAtObject(-1, &player, 60.0f + k, 100, 0, 0); e.CreateLightAtObject(-1, &other, 60.0f + k, 100, 0, 0); }
		CHECK(e.NumberOfLights() == 2 && e.lx->engine.lightOn(other.fixed) >= 0);
		e.rhPtr->rhNObjects = 10;
		e.CreateLightAtObject(-1, &player, 70, 100, 0, 0); CHECK(e.NumberOfLights() == 3);   // below the limit: added
		e.RemoveLight(e.lx->lastLightId); e.RemoveLight(e.lx->engine.lightOn(other.fixed)); e.Runtime.objects.erase(other.fixed);
		CHECK(e.NumberOfLights() == 1);
	}

	RunObject wall = makeObj(0x10002, 420, 200, 20, 100, 10, 50);   // frame rect: x 410..430, y 150..250
	e.Runtime.objects[wall.fixed] = &wall;
	e.AddShadowAtObject(&wall);
	e.LumenHandle();
	CHECK(e.lx->engine.grid().solid(0, 410 / CELL + 1, 200 / CELL));  // object bounds became obstacle cells
	e.CreateLightAtPosition(6, 380, 200, 120, 100);                  // light left of the wall
	e.LumenHandle();
	CHECK(e.lx->engine.darknessAtWorld(480, 200) == 255);       // shadow behind the wall
	CHECK(e.lx->engine.darknessAtWorld(400, 200) < 255);        // lit in front of it
	{   // Height (z-axis): a light above the wall shines over it; the expressions read the heights back
		e.SetLightHeight(6, 100); e.SetObjectHeight(&wall, 50); e.LumenHandle();
		CHECK(e.LightHeight(6) == 100 && e.ObjectHeight(wall.fixed) == 50 && e.ObjectHeight(12345) == 0);
		CHECK(e.lx->engine.darknessAtWorld(480, 200) < 255);    // its shadow ends 50 * 100 / 50 = 100 px from the light: x 480 is past it
		CHECK(e.lx->engine.darknessAtWorld(440, 200) == 255);   // inside its short shadow
		e.SetBackdropHeight(40); CHECK(e.BackdropHeight() == 40);
		e.SetBackdropHeight(0); e.SetObjectHeight(&wall, 0); e.SetLightHeight(6, 0); e.LumenHandle();
		CHECK(e.lx->engine.darknessAtWorld(480, 200) == 255 && e.LightHeight(6) == 0);
		e.SetLightHeight(999, 10); CHECK(std::wcsstr(e.LastErrorMessage(), L"Light height: no such light") != nullptr);
	}
	wall.ho.y = 800; e.LumenHandle();                           // wall moves away: caster follows
	CHECK(e.lx->engine.darknessAtWorld(480, 200) < 255);
	{   // moved after Handle (by the events or its movement): Display catches up, so its shadow is not a frame behind
		wall.ho.y = 200; e.LumenHandle();
		CHECK(e.lx->engine.grid().solid(0, 410 / CELL + 1, 200 / CELL));
		wall.ho.y = 500;                                          // the events move it
		e.LumenDisplay();
		CHECK(!e.lx->engine.grid().solid(0, 410 / CELL + 1, 200 / CELL) && e.lx->engine.grid().solid(0, 410 / CELL + 1, 500 / CELL));
		CHECK(e.lx->engine.darknessAtWorld(480, 200) < 255 && e.lx->displayCatchUps > 0);   // lit where it was
	}
	e.RemoveShadowAtObject(&wall); e.LumenHandle();
	CHECK(!e.lx->engine.grid().solid(0, 410 / CELL + 1, 800 / CELL));
	e.Runtime.objects.erase(player.fixed); e.LumenHandle();
	CHECK(!e.LightExists(5));                                  // deleted with the object
	e.AttachLightToObject(6, &player, 0, 0);                   // attach (object registered again below)
	e.Runtime.objects[player.fixed] = &player; player.ho.x = 100; player.ho.y = 100;
	e.AttachLightToObject(6, &player, 5, 5); e.LumenHandle();
	CHECK(e.LightX(6) == 105.0f && e.LightY(6) == 105.0f);
	e.DetachLight(6); player.ho.x = 500; e.LumenHandle();
	CHECK(e.LightX(6) == 105.0f);                              // detached lights stay where they are

	// ---- method 1: grey pixels of the alpha surface
	{
		e.CreateLightAtPosition(30, 200, 150, 100, 100); e.LumenHandle();
		e.SetRenderOptions(1, 16, 0, -1, -1, -1); g_blits.clear(); e.LumenHandle(); e.LumenDisplay();
		const DarkEdif::Surface* m = DarkEdif::g_lastBlitSource;
		CHECK(g_blits.size() == 1 && g_blits[0].op == BlitOperation::Copy && m->alphaView);
		const int gx = 200 / 2 - e.lx->engine.originPxX() / 2, gy = 150 / 2 - e.lx->engine.originPxY() / 2;
		CHECK(m->alphaPlane[(size_t)gy * m->alphaPitch + gx] < 20 && m->alphaPlane[0] == 255);
		CHECK(e.lx->strategy == 1 && e.lx->strategyConfirmed);
	}
	// ---- method 2: rectangles, each lit cell covered exactly once, coefficient follows Fusion's convention
	for (int levels : { 16, 32 }) for (int invert = 0; invert < 2; ++invert) {
		e.SetRenderOptions(2, levels, invert, -1, -1, -1); g_blits.clear(); e.LumenHandle(); e.LumenDisplay();
		CHECK(!g_blits.empty() && (int)g_blits.size() == e.lx->runCount);
		const int d = e.lx->engine.settings().divisor, mw = e.lx->engine.mapWidth(), mh = e.lx->engine.mapHeight();
		const int ox = e.lx->engine.originPxX() - rh.get_WindowX(), oy = e.lx->engine.originPxY() - rh.get_WindowY();
		std::vector<int> cover((size_t)mw * mh, 0), level((size_t)mw * mh, 0);
		bool shape = true;
		for (auto& b : g_blits) {
			if (b.op != BlitOperation::Blend || b.srcW != 1 || b.srcH != 1 || b.flags != BlitOptions::None) shape = false;
			const int q = (int)std::lround(32.0 * (invert ? (b.coef / 128.0) : (1.0 - b.coef / 128.0)) * levels / 32.0);
			for (int cy = (b.dt - oy) / d; cy < (b.db - oy) / d; ++cy)
				for (int cx = (b.dl - ox) / d; cx < (b.dr - ox) / d; ++cx) { ++cover[(size_t)cy * mw + cx]; level[(size_t)cy * mw + cx] = q; }
		}
		CHECK(shape);
		bool exact = true;
		for (int y = 0; y < mh; ++y) for (int x = 0; x < mw; ++x) {
			const int a = (int)(e.lx->engine.pixels()[(size_t)y * mw + x] >> 24);
			const int q = (a * levels + 127) / 255;
			if (cover[(size_t)y * mw + x] != (q > 0 ? 1 : 0) || (q > 0 && level[(size_t)y * mw + x] != q)) exact = false;
		}
		CHECK(exact);
	}
	e.SetRenderOptions(0, 16, 0, -1, -1, -1);

	// ---- self-healing method choice: a method that was tried but never confirmed (the app died) is skipped next launch
	{
		auto launch = [&](const char* name, const std::string& content) {
			const std::string d = makeDir(name);
			std::ofstream(d + "/Lumen-method.txt") << content;
			setenv("TMPDIR", d.c_str(), 1);
			Frame fr; RunHeader r2; r2.rhFrame = &fr; EDITDATA ed2; RunObject so;
			Extension x(&r2, &so, &ed2);
			x.CreateLightAtPosition(1, 100, 100, 60, 100); x.LumenHandle(); x.LumenDisplay();
			const int m = x.lx->strategy;
			return std::make_pair(m, slurp(d + "/Lumen-method.txt"));
		};
		{ Frame f0; RunHeader r0; r0.rhFrame = &f0; EDITDATA e0; RunObject s0; Extension x0(&r0, &s0, &e0); CHECK(std::wcscmp(x0.RenderMethod(), L"none") == 0); }
		auto first = launch("lumen_t0", "");                                           // fresh launch creates the file
		CHECK(first.first == 2);                                                       // GPU and direct are not in this build: rectangles
		const std::string header = first.second.substr(0, first.second.find('\n') + 1);   // "build <id>\n"
		CHECK(header.rfind("build ", 0) == 0 && first.second.find("tried 2\n") != std::string::npos && first.second.find("ok 2\n") != std::string::npos);
		CHECK(first.second.find("tried 5\n") < first.second.find("tried 4\n") && first.second.find("tried 4\n") < first.second.find("tried 2\n"));   // GPU, direct, rectangles
		CHECK(first.second.find("direct failed: not available in this build\nclean 4\n") != std::string::npos);   // reported, not a crash
		CHECK(first.second.find("png") == std::string::npos && first.second.find("tried 3") == std::string::npos);   // no PNG method any more
		CHECK(launch("lumen_t2", header + "tried 2\n").first == 0);                    // rectangles died -> alpha lock
		CHECK(launch("lumen_t3", header + "tried 2\ntried 0\n").first == 1);           // ... then alpha surface
		CHECK(launch("lumen_t3b", header + "tried 2\ntried 0\ntried 1\n").first == 2); // all died: most conservative
		CHECK(launch("lumen_t5", header + "tried 2\ntried 0\nok 0\n").first == 0);    // a confirmed method wins
		CHECK(launch("lumen_t6", header + "tried 2\nok 2\n").first == 2);
		CHECK(launch("lumen_t7", "build some other build\ntried 2\ntried 0\n").first == 2);     // old build's verdicts are forgotten
		CHECK(launch("lumen_t4", header + "tried 3\nok 3\n").first == 2);             // the removed PNG method is never chosen
		{   // the file is compacted at the first access of a run: one verdict per method, so it does not grow from run to run
			const auto c = launch("lumen_t13", header + "tried 2\nok 2\ntried 0\nclean 0\ntried 1\nshape tried\nshape clean\ndirect failed: x\nclean 4\n");
			CHECK(c.second.find("ok 2\n") != std::string::npos && c.second.find("tried 1\n") != std::string::npos);
			CHECK(c.second.find("tried 0") == std::string::npos && c.second.find("shape") == std::string::npos && c.second.find("failed: x") == std::string::npos);
		}
		{   // a method confirmed in an earlier run (GPU in Direct3D 11) that fails now (another display mode) is not chosen
			// again and again: the run moves on to a method that can draw
			const std::string d10 = makeDir("lumen_t10");
			std::ofstream(d10 + "/Lumen-method.txt") << header << "tried 5\nok 5\n";
			setenv("TMPDIR", d10.c_str(), 1);
			Frame fr10; RunHeader r10; r10.rhFrame = &fr10; EDITDATA e10; RunObject s10;
			Extension x10(&r10, &s10, &e10);
			x10.CreateLightAtPosition(1, 100, 100, 60, 100); x10.LumenHandle(); g_blits.clear(); x10.LumenDisplay();
			CHECK(x10.lx->strategy == 2 && !g_blits.empty() && (x10.lx->failedMethods & (1u << 5)));
			x10.SetLightPosition(1, 120, 100); x10.LumenHandle(); g_blits.clear(); x10.LumenDisplay();
			CHECK(x10.lx->strategy == 2 && !g_blits.empty());                      // and stays there
		}
		{   // a later run says why the direct method is skipped: it crashed (tried, never confirmed or reported)
			const std::string d9 = makeDir("lumen_t9");
			std::ofstream(d9 + "/Lumen-method.txt") << header << "tried 4\ntried 2\nok 2\n";
			setenv("TMPDIR", d9.c_str(), 1);
			Frame fr9; RunHeader r9; r9.rhFrame = &fr9; EDITDATA e9; RunObject s9;
			Extension x9(&r9, &s9, &e9);
			x9.CreateLightAtPosition(1, 100, 100, 60, 100); x9.LumenHandle(); x9.LumenDisplay();
			CHECK(x9.lx->strategy == 2 && std::wcsstr(x9.DebugInformation(), L"direct: skipped: an earlier run stopped while using it") != nullptr);
		}
		{   // every run tries the best method again if it only fell back cleanly before (GPU outside Direct3D 11), even when a
			// slower method was confirmed since
			const std::string d11 = makeDir("lumen_t11");
			std::ofstream(d11 + "/Lumen-method.txt") << header << "tried 5\ngpu failed: not a Direct3D display mode (driver 0)\nclean 5\ntried 4\nok 4\n";
			setenv("TMPDIR", d11.c_str(), 1);
			Frame fr11; RunHeader r11; r11.rhFrame = &fr11; EDITDATA e11; RunObject s11;
			Extension x11(&r11, &s11, &e11);
			x11.CreateLightAtPosition(1, 100, 100, 60, 100); x11.LumenHandle(); x11.LumenDisplay();
			const std::string st = slurp(d11 + "/Lumen-method.txt");
			CHECK((x11.lx->failedMethods & (1u << 5)) != 0);                   // GPU was tried in this run
			CHECK(st.find("tried 5", st.find("ok 4")) != std::string::npos);    // after direct had been confirmed
		}
		{   // closed before the first complete draw: a normal end, not a crash, so the next start tries the same again
			const std::string d12 = makeDir("lumen_t12");
			std::ofstream(d12 + "/Lumen-method.txt") << header << "tried 2\nshape tried\n";
			setenv("TMPDIR", d12.c_str(), 1);
			{
				Frame fr12; RunHeader r12; r12.rhFrame = &fr12; EDITDATA e12; RunObject s12;
				Extension x12(&r12, &s12, &e12);
				x12.lx->strategy = 2; x12.lx->strategyConfirmed = false; x12.lx->shapeState = 1;
			}                                                                  // Fusion destroys the object: the run ends
			const std::string st = slurp(d12 + "/Lumen-method.txt");
			CHECK(st.find("clean 2\n") != std::string::npos && st.find("shape clean\n") != std::string::npos);
			CHECK(launch("lumen_t12b", st).first == 2);                       // rectangles chosen again, not skipped
		}
		auto r = launch("lumen_t8", header + "tried 0\n");
		CHECK(r.second.find("tried 2\n") != std::string::npos && r.second.find("ok 2\n") != std::string::npos);
		setenv("TMPDIR", dir1.c_str(), 1);
	}
	// ---- emissive light: the light comes from an object's whole shape (its image, size and angle followed every frame)
	{
		Frame fr; RunHeader r4; r4.rhFrame = &fr; EDITDATA ed4; RunObject self4;
		Extension x(&r4, &self4, &ed4);
		g_bank[7] = MockBankImage{ diamondRows(21), true, 0 };
		RunObject obj = makeActive(0x30001, 300, 200, 21, 21, 7);
		x.Runtime.objects[obj.fixed] = &obj;
		x.CreateEmissiveLightAtObject(4, &obj, 40, 100, 50, 0);
		const lumen::Light* L = x.lx->engine.find(4);
		CHECK(L && L->shape == lumen::SHAPE_EMISSIVE && L->emitImg && L->glow == 0.5f && L->emitRadius == 40 && L->attachedObj == obj.fixed);
		CHECK(L && L->emitImg && L->color == L->emitImg->average);            // 0: the object's average colour
		CHECK(std::wcscmp(x.LightShape(4), L"emissive") == 0 && x.LightRadiusX(4) == 40.0f);
		obj.roc.rcAngle = 45; obj.ho.x = 320; x.LumenHandle();
		CHECK(x.LightX(4) == 320.0f && x.lx->engine.find(4)->rotation == 45.0f);   // follows the object and turns with it
		x.CreateEmissiveLightAtObject(4, &obj, 60, 100, 100, 1);             // updated: radius, glow, each part its own colour
		L = x.lx->engine.find(4);
		CHECK(L->emitRadius == 60 && L->glow == 1.0f && L->emitPerPixel && L->color == 0xFFFFFF && x.NumberOfLights() == 1);
		x.SetLightColor(4, 255, 0, 0); x.CreateEmissiveLightAtObject(4, &obj, 60, 100, 100, 2);   // 2: no colour (white)
		L = x.lx->engine.find(4);
		CHECK(!L->emitPerPixel && L->color == 0xFFFFFF);
		x.SetLightColor(4, 255, 128, 0); x.LumenHandle();
		CHECK(x.lx->engine.find(4)->color == 0xFF8000);                      // and Set light colour sets it (kept)
		x.SetLightShapeCircle(4, 30); x.LumenHandle();
		CHECK(x.lx->engine.find(4)->shape == lumen::SHAPE_CIRCLE && x.lx->emitters.empty());   // a plain light again
		x.CreateEmissiveLightAtObject(-1, nullptr, 60, 100, 100, 0);         // null object: ignored
		CHECK(x.NumberOfLights() == 1);
	}
	// ---- shadow shapes: casters follow the object's transparency
	{
		const std::string dirS = makeDir("lumen_shape");
		setenv("TMPDIR", dirS.c_str(), 1);
		Frame fr; RunHeader r3; r3.rhFrame = &fr; EDITDATA ed3; RunObject self3;
		Extension x(&r3, &self3, &ed3);
		CHECK(x.lx->engine.grid().cell() == 2);
		g_bank[5] = MockBankImage{ diamondRows(21), true, 0 };          // alpha channel: read from the alpha plane
		g_bank[6] = MockBankImage{ triangleRows(16), false, 0 };        // transparent colour: read from Fusion's collision mask
		RunObject obj = makeActive(0x20001, 300, 200, 21, 21, 5);       // rect x 290..311, y 190..211
		x.Runtime.objects[obj.fixed] = &obj;
		x.AddShadowAtObject(&obj);
		const int loads0 = g_bankLocks, maskCalls0 = g_maskCalls;
		x.LumenHandle();
		CHECK(x.ObjectLumenLayer((int)obj.fixed) == 0 && x.ObjectLumenLayer(0x7777) == -1);   // its Lumen layer; -1 = casts no shadow
		const auto& g = x.lx->engine.grid();
		CHECK(g.solid(0, 300 / CELL, 200 / CELL));                                   // centre
		CHECK(!g.solid(0, 291 / CELL, 191 / CELL) && !g.solid(0, 309 / CELL, 209 / CELL)); // corners of the bounding box are see-through
		CHECK(g.solid(0, 300 / CELL, 192 / CELL) && g.solid(0, 292 / CELL, 200 / CELL));   // the diamond's tips
		CHECK(g_bankLocks == loads0 + 1 && x.lx->shapeState == 1);
		CHECK(g_maskCalls == maskCalls0 + 2 && x.lx->shapeFrom[2] == 1);     // layout measured once, then the copy's collision mask
		CHECK(g_bankOpen == 0 && g_alphaOpen == 0);                            // bank image and alpha plane unlocked again
		x.LumenHandle(); x.LumenHandle();
		CHECK(g_bankLocks == loads0 + 1);                       // the mask is cached per image
		x.LumenDisplay();
		{
			const std::string st = slurp(dirS + "/Lumen-method.txt");
			CHECK(st.find("shape tried\n") != std::string::npos && st.find("shape ok\n") != std::string::npos && x.lx->shapeState == 2);
		}
		// box mode and back
		x.SetExactObjectShapes(0); x.LumenHandle();
		CHECK(g.solid(0, 291 / CELL, 191 / CELL));
		x.SetExactObjectShapes(1); x.LumenHandle();
		CHECK(!g.solid(0, 291 / CELL, 191 / CELL) && g_bankLocks == loads0 + 1);
		// moving: the silhouette moves with the object
		obj.ho.x = 400; x.LumenHandle();
		CHECK(g.solid(0, 400 / CELL, 200 / CELL) && !g.solid(0, 300 / CELL, 200 / CELL));
		obj.ho.x = 300; x.LumenHandle();
		// scaled 2x: the mask is stretched over the bigger rectangle
		obj.roc.scaleX = obj.roc.scaleY = 2; obj.ho.imgW = obj.ho.imgH = 42; obj.ho.spotX = obj.ho.spotY = 21;   // rect 279..321
		x.LumenHandle();
		CHECK(g.solid(0, 300 / CELL, 200 / CELL) && !g.solid(0, 282 / CELL, 182 / CELL) && g.solid(0, 300 / CELL, 183 / CELL));
		obj.roc.scaleX = obj.roc.scaleY = 1; obj.ho.imgW = obj.ho.imgH = 21; obj.ho.spotX = obj.ho.spotY = 10; x.LumenHandle();
		// fall back to the box for rotated, mirrored, non-Active objects and objects without rCom
		obj.roc.rcAngle = 30; x.LumenHandle();
		CHECK(g.solid(0, 291 / CELL, 191 / CELL));
		obj.roc.rcAngle = 0; obj.roc.scaleX = -1; x.LumenHandle();
		CHECK(g.solid(0, 291 / CELL, 191 / CELL));
		obj.roc.scaleX = 1; obj.hasRoc = false; x.LumenHandle();
		CHECK(g.solid(0, 291 / CELL, 191 / CELL));
		obj.hasRoc = true; obj.ho.hoType = 3; x.LumenHandle();
		CHECK(g.solid(0, 291 / CELL, 191 / CELL));
		obj.ho.hoType = (short)OBJ::ACTIVE; x.LumenHandle();
		CHECK(!g.solid(0, 291 / CELL, 191 / CELL));
		// an image without a mask (missing in the bank) falls back to the box
		obj.roc.image = 99; x.LumenHandle();
		CHECK(g.solid(0, 291 / CELL, 191 / CELL));
		obj.roc.image = 5; x.LumenHandle();

		// mask bit layout options: a lower-left triangle must stay lower-left whatever the (unknown) layout is
		RunObject tri = makeActive(0x20002, 500, 100, 16, 16, 6);        // rect 492..508, 92..108
		x.Runtime.objects[tri.fixed] = &tri; x.AddShadowAtObject(&tri);
		auto lowerLeft = [&] { return g.solid(0, 494 / CELL, 106 / CELL) && !g.solid(0, 506 / CELL, 94 / CELL) && !g.solid(0, 506 / CELL, 106 / CELL - 0 * 1) == false; };
		(void)lowerLeft;
		auto isTriangleOk = [&] { return g.solid(0, 493 / CELL, 106 / CELL) && !g.solid(0, 506 / CELL, 94 / CELL) && !g.solid(0, 506 / CELL, 98 / CELL); };
		x.LumenHandle(); CHECK(isTriangleOk());                            // the layout was measured, not assumed
		CHECK(x.lx->shapeFrom[2] == 2 && g_bankOpen == 0);                 // colour key copied with its transparent colour, bank unlocked
		CHECK(std::wcsstr(x.DebugInformation(), L"mask layout byte high bit (measured)") != nullptr);
		// whatever layout this "Fusion" uses, measuring finds it and the asymmetric triangle stays the right way round
		for (int layout = 0; layout < 3; ++layout)
			for (int inv = 0; inv < 2; ++inv) {
				g_maskLayout = layout; g_maskInverted = inv != 0;
				x.DebugShadowMask(0, 0); x.LumenHandle();                     // 0 = measure again
				CHECK(isTriangleOk() && x.lx->maskLayout == layout && x.lx->maskInvert == (inv != 0));
			}
		g_maskLayout = 0; g_maskInverted = false;                          // the first guess (16-bit word) read a byte-order mask...
		x.DebugShadowMask(3, 0); x.LumenHandle(); CHECK(!isTriangleOk());  // ...forced the wrong way: the shape breaks up
		x.DebugShadowMask(2, 0); x.LumenHandle(); CHECK(isTriangleOk());   // forced right
		g_maskLayout = 2; x.DebugShadowMask(0, 0); x.LumenHandle();
		CHECK(isTriangleOk() && std::wcsstr(x.DebugInformation(), L"shadow shape mode 1 state 2") != nullptr);

		// a bank image that is a texture (Direct3D modes): its own collision mask is near-empty (first Fusion run), the memory
		// copy gives the real silhouette
		g_bank[7] = MockBankImage{ diamondRows(21), true, (int)SurfaceType::HWA_ManagedTexture };
		{
			const int f0 = x.lx->shapeFrom[0], f1 = x.lx->shapeFrom[1], f2 = x.lx->shapeFrom[2], f3 = x.lx->shapeFrom[3];
			obj.roc.image = 7; x.LumenHandle();
			CHECK(x.lx->shapeFrom[2] == f2 + 1 && !g.solid(0, 291 / CELL, 191 / CELL) && g.solid(0, 300 / CELL, 200 / CELL));
			CHECK(std::wcsstr(x.DebugInformation(), L"last [img 7 21x21 type 7 alpha 1 via copy mask 21x21 stride 4 opaque ") != nullptr);
			x.DebugShadowSource(2); x.LumenHandle();                          // the bank image's own mask: near-empty...
			CHECK(x.lx->shapeFrom[0] == f0 + 1 && x.lx->shapeFrom[3] == f3 + 1);   // ...so the box is used (triangle: bank mask fine)
			CHECK(g.solid(0, 291 / CELL, 191 / CELL));                               // a box shadow, never no shadow at all
			x.DebugShadowSource(1); x.LumenHandle();                          // copy + alpha plane
			CHECK(x.lx->shapeFrom[1] == f1 + 1 && !g.solid(0, 291 / CELL, 191 / CELL) && g.solid(0, 300 / CELL, 200 / CELL));
			x.DebugShadowSource(0); obj.roc.image = 5; x.LumenHandle();
			CHECK(g_bankOpen == 0 && g_alphaOpen == 0);
		}

		// removed object: silhouette dropped
		x.Runtime.objects.erase(obj.fixed); x.LumenHandle();
		CHECK(!g.solid(0, 300 / CELL, 200 / CELL));

		// a crash while shapes were in use (tried, never confirmed) turns shapes off on the next launch
		const std::string header = slurp(dirS + "/Lumen-method.txt").substr(0, slurp(dirS + "/Lumen-method.txt").find('\n') + 1);
		const std::string dirC = makeDir("lumen_shape_crash");
		std::ofstream(dirC + "/Lumen-method.txt") << header << "shape tried\n";
		setenv("TMPDIR", dirC.c_str(), 1);
		Frame fr2; RunHeader r4; r4.rhFrame = &fr2; EDITDATA ed4; RunObject self4;
		Extension y(&r4, &self4, &ed4);
		RunObject obj2 = makeActive(0x20003, 300, 200, 21, 21, 5);
		y.Runtime.objects[obj2.fixed] = &obj2; y.AddShadowAtObject(&obj2);
		const int loads1 = g_bankLocks;
		y.LumenHandle();
		CHECK(y.lx->shapeState == 3 && g_bankLocks == loads1);   // no image-bank access at all
		CHECK(y.lx->engine.grid().solid(0, 291 / CELL, 191 / CELL));                  // box instead
		// ...and once shapes were confirmed ("shape ok") they stay on
		const std::string dirK = makeDir("lumen_shape_ok");
		std::ofstream(dirK + "/Lumen-method.txt") << header << "shape tried\nshape ok\n";
		setenv("TMPDIR", dirK.c_str(), 1);
		Frame fr3; RunHeader r5; r5.rhFrame = &fr3; EDITDATA ed5; RunObject self5;
		Extension z(&r5, &self5, &ed5);
		z.Runtime.objects[obj2.fixed] = &obj2; z.AddShadowAtObject(&obj2); z.LumenHandle();
		CHECK(z.lx->shapeState != 3 && !z.lx->engine.grid().solid(0, 291 / CELL, 191 / CELL));
		setenv("TMPDIR", dir1.c_str(), 1);
	}
	// ---- backdrops: read from Fusion's background collision mask through rh4ColMaskTestRect
	{
		const std::string dirB = makeDir("lumen_backdrops"); setenv("TMPDIR", dirB.c_str(), 1);
		Frame fr; RunHeader r; r.rhFrame = &fr; EDITDATA ed6; RunObject so;
		g_backdrops = { { 300, 200, 340, 260, 0, 0 }, { 1200, 900, 1240, 960, 0, 0 }, { 500, 100, 520, 140, 0, 1 }, { 100, 300, 120, 340, 2, 0 } };
		g_maskL = 0; g_maskT = 0; g_maskR = 640; g_maskB = 480; g_colMaskOutside = 0;
		r.rh4.rh4ColMaskTestRect = &mockColMask;
		Extension x(&r, &so, &ed6);
		const int Bd = lumen::kBackdropLayer;
		const auto& g = x.lx->engine.grid();
		x.LumenHandle();
		CHECK(g_colMaskCalls == 0 || !g.hasLayer(Bd));                   // no lights: no backdrop is read
		const long noLightCalls = g_colMaskCalls;
		x.CreateLightAtPosition(1, 264, 230, 200, 100);                           // (its depth into walls reaches into the next tile)
		x.LumenHandle();
		CHECK(x.lx->engine.lightsWaiting() == 0 && x.lx->engine.darknessAtWorld(280, 230) < 255);   // a new light: drawn at once
		CHECK(!g.solid(Bd, 510 / CELL, 120 / CELL));                       // out of every light's reach: not read
		x.CreateLightAtPosition(2, 560, 160, 120, 100);                           // a light that reaches it
		x.CreateLightAtPosition(3, 1220, 980, 120, 100);                          // and one outside the window
		x.LumenHandle();
		CHECK(g.solid(Bd, 320 / CELL, 230 / CELL));
		CHECK(x.lx->engine.darknessAtWorld(400, 230) == 255);        // shadow behind the backdrop
		CHECK(x.lx->engine.darknessAtWorld(280, 230) < 255);         // lit in front of it
		CHECK(g.solid(Bd, 510 / CELL, 120 / CELL));                        // platform backdrops too, by default
		CHECK(g.solid(Bd, 110 / CELL, 320 / CELL));                        // all Fusion layers, by default
		CHECK(!g.solid(Bd, 1220 / CELL, 930 / CELL));                      // outside the window: not read yet
		CHECK(!g.solid(Bd, 260 / CELL, 230 / CELL) && !g.solid(Bd, 345 / CELL, 230 / CELL));   // exact to the cell
		const long calls = g_colMaskCalls;
		CHECK(calls > noLightCalls && calls < 320 * 240 / CELL);                   // far fewer tests than cells in the window
		x.lx->backdropRecheckMs = 0; x.LumenHandle(); CHECK(g_colMaskCalls == calls);   // read once; only the re-check looks again
		x.lx->backdropRecheckMs = 0.25;
		r.winX = 1000; r.winY = 800; g_maskL = 1000; g_maskT = 800; g_maskR = 1640; g_maskB = 1280;
		x.LumenHandle();                                              // scrolled there: that part is read now
		CHECK(g.solid(Bd, 1220 / CELL, 930 / CELL));
		CHECK(g_colMaskOutside == 0);                                // never asked where Fusion has no mask
		r.winX = r.winY = 0; g_maskL = 0; g_maskT = 0; g_maskR = 640; g_maskB = 480;
		backdropShadows(x, 1, 1, -1, 0); x.LumenHandle();           // Fusion layer 1 only, no platforms
		CHECK(g.solid(Bd, 320 / CELL, 230 / CELL) && !g.solid(Bd, 510 / CELL, 120 / CELL) && !g.solid(Bd, 110 / CELL, 320 / CELL));
		backdropShadows(x, 1, 3, -1, 1); x.LumenHandle();           // Fusion layer 3 (index 2)
		CHECK(!g.solid(Bd, 320 / CELL, 230 / CELL) && g.solid(Bd, 110 / CELL, 320 / CELL));
		backdropShadows(x, 1, 0, 1, 1); x.LumenHandle();           // they block only the lights of Lumen layer 1...
		CHECK(g.solid(Bd, 320 / CELL, 230 / CELL) && x.lx->engine.darknessAtWorld(400, 230) < 255);   // ...and light 1 is on layer 1
		backdropShadows(x, 0, 0, -1, 1); x.LumenHandle();
		CHECK(!g.hasLayer(Bd) && std::wcsstr(x.DebugInformation(), L"backdrops off") != nullptr);
		backdropShadows(x, 1, 0, -1, 1); x.LumenHandle();
		CHECK(x.lx->engine.darknessAtWorld(400, 230) == 255);
		x.lx->recheckSweepSec = 0;                                     // frames here are microseconds apart: no pacing
		g_backdrops.push_back({ 400, 380, 440, 420, 0, 0 });            // a backdrop added at run time...
		for (int i = 0; i < 200 && !g.solid(Bd, 420 / CELL, 400 / CELL); ++i) x.LumenHandle();
		CHECK(g.solid(Bd, 420 / CELL, 400 / CELL) && x.lx->scanner.tilesChanged() > 0);   // ...is found by itself
		g_backdrops.pop_back();                                         // and when it goes away again, so do its cells
		for (int i = 0; i < 200 && g.solid(Bd, 420 / CELL, 400 / CELL); ++i) x.LumenHandle();
		CHECK(!g.solid(Bd, 420 / CELL, 400 / CELL));
		x.lx->recheckSweepSec = 0.5;
		g_backdrops.push_back({ 400, 380, 440, 420, 0, 0 });
		x.RefreshBackdropShadows(); x.LumenHandle();                         // "Update shadows on backdrops" still reads everything at once
		CHECK(g.solid(Bd, 420 / CELL, 400 / CELL));
		fr.hdr.Flags = LEF_TOTALCOLMASK; g_maskR = 2000; g_maskB = 1500;   // Total collision mask: the whole frame is read
		x.RefreshBackdropShadows();
		x.lx->backdropBudget = 200;                                   // spread over several ticks
		x.LumenHandle();
		CHECK(!x.lx->scanner.idle());
		for (int i = 0; i < 400 && !x.lx->scanner.idle(); ++i) x.LumenHandle();
		CHECK(x.lx->scanner.idle() && g.solid(Bd, 1220 / CELL, 930 / CELL) && g_colMaskOutside == 0);
		CHECK(std::wcsstr(x.DebugInformation(), L"backdrops on (ok, TRUE = obstacle (detected), all layers)") != nullptr);
		fr.hdr.Width = 2400; x.LumenHandle();                        // frame resized: grid cleared, backdrops read again
		for (int i = 0; i < 400 && !x.lx->scanner.idle(); ++i) x.LumenHandle();
		CHECK(g.solid(Bd, 320 / CELL, 230 / CELL));
		{   // parallax layers (scroll coefficient not 1) are left out of "all layers": their backdrops slide past the walls
			CHECK(g.solid(Bd, 110 / CELL, 320 / CELL));
			RunFrameLayer lay[3]; lay[2].xCoef = 0.5f; fr.LayerAccess = lay; fr.NumberOfLayers = 3;
			x.LumenHandle(); for (int i = 0; i < 400 && !x.lx->scanner.idle(); ++i) x.LumenHandle();
			CHECK(!g.solid(Bd, 110 / CELL, 320 / CELL) && g.solid(Bd, 320 / CELL, 230 / CELL));
			CHECK(std::wcsstr(x.DebugInformation(), L"all layers but parallax layer 3)") != nullptr);
			const long c0 = x.lx->scanner.tilesChanged();
			for (int i = 0; i < 50; ++i) x.LumenHandle();
			CHECK(x.lx->scanner.tilesChanged() == c0);
			backdropShadows(x, 1, 3, -1, 1); x.LumenHandle();       // picked by number: read, with a note
			for (int i = 0; i < 400 && !x.lx->scanner.idle(); ++i) x.LumenHandle();
			CHECK(g.solid(Bd, 110 / CELL, 320 / CELL) && std::wcsstr(x.DebugInformation(), L"Fusion layer 3 (a parallax layer") != nullptr);
			backdropShadows(x, 1, 0, -1, 1);
			lay[2].xCoef = 1.0f; x.LumenHandle();                     // the layer scrolls normally again: read again
			for (int i = 0; i < 400 && !x.lx->scanner.idle(); ++i) x.LumenHandle();
			CHECK(g.solid(Bd, 110 / CELL, 320 / CELL) && std::wcsstr(x.DebugInformation(), L", all layers)") != nullptr);
			fr.LayerAccess = nullptr; fr.NumberOfLayers = 0; x.LumenHandle();
		}
		fr.hdr.Flags = 0;
		r.rh4.rh4ColMaskTestRect = nullptr; x.RefreshBackdropShadows(); x.LumenHandle();   // no routine: no crash, a status instead
		CHECK(std::wcsstr(x.DebugInformation(), L"no mask test routine") != nullptr);
		// Fusion answering TRUE for FREE space (what the first real run showed): detected, and the same cells come out
		r.rh4.rh4ColMaskTestRect = &mockColMask; fr.hdr.Width = 2000; g_maskR = 640; g_maskB = 480; x.lx->backdropBudget = 20000;
		g_colMaskFree = true; x.RefreshBackdropShadows(); x.LumenHandle();
		CHECK(g.solid(Bd, 320 / CELL, 230 / CELL) && !g.solid(Bd, 345 / CELL, 230 / CELL) && !g.solid(Bd, 260 / CELL, 230 / CELL) && !g.solid(Bd, 20 / CELL, 20 / CELL));
		CHECK(x.lx->scanner.cellsFound() < 3000);                     // never "everything is solid"
		CHECK(std::wcsstr(x.DebugInformation(), L"TRUE = free (detected)") != nullptr);
		const long cellsFree = x.lx->scanner.cellsFound();
		g_colMaskFree = false; x.RefreshBackdropShadows(); x.LumenHandle();
		CHECK(x.lx->scanner.cellsFound() == cellsFree);
		x.DebugBackdropMeaning(2); x.LumenHandle();                   // forced the wrong way round: nearly all cells solid
		for (int i = 0; i < 50 && !x.lx->scanner.idle(); ++i) x.LumenHandle();
		CHECK(x.lx->scanner.cellsFound() > 10000 && std::wcsstr(x.DebugInformation(), L"TRUE = free (set)") != nullptr);
		x.DebugBackdropMeaning(0); x.LumenHandle();
		for (int i = 0; i < 50 && !x.lx->scanner.idle(); ++i) x.LumenHandle();
		CHECK(x.lx->scanner.cellsFound() == cellsFree);
		// a window with no backdrops at all decides nothing: "free" is assumed, and nothing is found either way
		r.winX = 640; r.winY = 1000; g_maskL = 640; g_maskT = 1000; g_maskR = 1280; g_maskB = 1480;
		g_colMaskFree = true; x.RefreshBackdropShadows(); x.LumenHandle();
		CHECK(std::wcsstr(x.DebugInformation(), L"TRUE = free (assumed)") != nullptr && x.lx->scanner.cellsFound() == 0);
		g_colMaskFree = false; r.winX = r.winY = 0; g_maskL = g_maskT = 0; g_maskR = 640; g_maskB = 480;
		setenv("TMPDIR", dir1.c_str(), 1);
	}
	// ---- direct method (mock texture): visible part only, unchanged pictures skipped, capped updates
	{
		const std::string dirP = makeDir("lumen_direct"); setenv("TMPDIR", dirP.c_str(), 1);
		g_mockDirect = true;
		Frame fr; fr.hdr.Width = 4000; fr.hdr.Height = 4000; RunHeader r; r.rhFrame = &fr; EDITDATA ed7; RunObject so;
		Extension x(&r, &so, &ed7);
		x.SetAmbientBrightness(20);
		x.CreateLightAtPosition(1, 300, 200, 60, 100);
		x.LumenHandle(); g_blits.clear(); x.LumenDisplay();
		CHECK(x.lx->strategy == 4 && x.lx->strategyConfirmed);       // GPU not in this build: direct is next
		CHECK(std::wcscmp(x.RenderMethod(), L"direct") == 0);
		const int d = x.lx->engine.settings().divisor;
		const LumenGfx& G = *x.lx->gfx;
		CHECK(g_blits.size() == 1 && g_blits[0].op == BlitOperation::Copy && g_blits[0].srcW == G.mw && g_blits[0].dr - g_blits[0].dl == G.mw * d);
		CHECK(G.mw <= x.lx->engine.mapWidth() && G.texOriginX <= r.get_WindowX() && G.texOriginX + G.mw * d >= r.get_WindowX() + 640);   // the visible part
		CHECK(G.texOriginY <= r.get_WindowY() && G.texOriginY + G.mh * d >= r.get_WindowY() + 480);
		CHECK(texMatchesLightmap(x, DarkEdif::g_lastBlitSource));
		const long skipped0 = x.lx->uploadsSkipped, up2 = x.lx->uploads;
		x.CreateLightAtPosition(2, 3000, 3000, 50, 100); x.LumenHandle(); x.LumenDisplay();   // far off screen: same picture
		CHECK(x.lx->uploads == up2);
		x.CreateLightAtPosition(3, 200, 150, 40, 100); x.RemoveLight(3); x.LumenHandle(); x.LumenDisplay();   // recomposed, identical
		CHECK(x.lx->uploads == up2 && x.lx->uploadsSkipped > skipped0);
		// cap on updates per second: a second change right after an upload is deferred, and a redraw is requested again
		x.SetMaxLightmapUpdates(1);
		x.SetLightPosition(1, 350, 200); x.LumenHandle(); x.LumenDisplay();
		const long up3 = x.lx->uploads, def0 = x.lx->uploadsDeferred;
		x.SetLightPosition(1, 352, 200); x.LumenHandle(); x.LumenDisplay();
		CHECK(x.lx->uploads == up3 && x.lx->uploadsDeferred == def0 + 1 && x.lx->maskDirty);
		CHECK(x.LumenHandle() == REFLAG::DISPLAY);                    // asks to be drawn again so the update happens later
		r.winX = 300; x.LumenHandle(); x.LumenDisplay();              // the window moved: never deferred
		CHECK(x.lx->uploads > up3 && !x.lx->maskDirty);
		x.SetMaxLightmapUpdates(0);
		// light calculation frame skipping: after an expensive update (here: as if 2 frames were earned) the next frames
		// neither recalculate nor upload while the last upload still covers the window; a camera move past it never skips
		x.SetFrameSkipping(3); r.winX = 0; x.LumenHandle(); x.LumenDisplay();
		{
			x.lx->measureCosts = false;
			const long up = x.lx->uploads, sk = x.lx->framesSkipped;
			x.lx->skipLeft = 2;
			x.SetLightPosition(1, 360, 200);
			const int comp0 = x.lx->engine.stats().composes;
			x.LumenHandle(); x.LumenDisplay();
			CHECK(x.lx->uploads == up && x.lx->framesSkipped == sk + 1 && x.lx->engine.stats().composes == comp0);   // nothing recalculated
			x.LumenHandle(); x.LumenDisplay();
			CHECK(x.lx->uploads == up && x.lx->framesSkipped == sk + 2);
			CHECK(x.LumenHandle() == REFLAG::DISPLAY); x.LumenDisplay();              // the kept change shows at the next frame
			CHECK(x.lx->uploads == up + 1 && x.lx->engine.stats().composes > comp0);
			x.lx->skipLeft = 0;
			x.lx->skipLeft = 2; x.SetLightPosition(1, 362, 200);
			r.winX = 900; x.LumenHandle(); x.LumenDisplay();                           // the window moved past the texture: no skip
			CHECK(x.lx->uploads == up + 2);
			r.winX = 0; x.LumenHandle(); x.LumenDisplay();
			x.lx->skipLeft = 2; x.SetFrameSkipping(0);                                 // 0 = never skip
			CHECK(x.lx->skipLeft == 0);
			x.SetLightPosition(1, 364, 200); x.LumenHandle(); x.LumenDisplay();
			CHECK(x.lx->uploads == up + 4 && std::wcsstr(x.DebugInformation(), L"frame skipping up to 0") != nullptr);
			x.SetFrameSkipping(25); CHECK(x.lx->frameSkipMax == 10);                   // clamped to 0..10
			x.SetFrameSkipping(3); CHECK(std::wcsstr(x.DebugInformation(), L"frame skipping up to 3") != nullptr);
			// an object that moves after Handle (the events, its movement) on a skipped frame: its shadow moves with it
			// that frame (it stayed behind for as many frames as were skipped: a wizard a frame ahead of his shadow)
			RunObject crate = makeObj(0x10007, 330, 200, 10, 10, 5, 5);   // x 325..335, y 195..205, right of light 1
			x.Runtime.objects[crate.fixed] = &crate;
			x.AddShadowAtObject(&crate); x.LumenHandle(); x.LumenDisplay();
			CHECK(x.lx->engine.grid().solid(0, 330 / x.lx->engine.grid().cell(), 200 / x.lx->engine.grid().cell()));
			const long up5 = x.lx->uploads, sk5 = x.lx->framesSkipped;
			x.lx->skipLeft = 2;
			CHECK(x.LumenHandle() == REFLAG::DISPLAY);                                 // skipped, still drawn (objects may move)
			crate.ho.y = 230;                                                          // the events move it
			x.LumenDisplay();
			const int gc = x.lx->engine.grid().cell();
			CHECK(x.lx->framesSkipped == sk5 + 1 && x.lx->uploads == up5 + 1);
			CHECK(!x.lx->engine.grid().solid(0, 330 / gc, 200 / gc) && x.lx->engine.grid().solid(0, 330 / gc, 230 / gc));
			x.lx->skipLeft = 1; x.LumenHandle(); x.LumenDisplay();                     // skipped, nothing moved: nothing done
			CHECK(x.lx->framesSkipped == sk5 + 2 && x.lx->uploads == up5 + 1);
			// moved before Handle (Fusion moves objects there too): not skipped, its shadow moves at once
			x.lx->skipLeft = 2; crate.ho.y = 260;
			x.LumenHandle(); x.LumenDisplay();
			CHECK(x.lx->framesSkipped == sk5 + 2 && x.lx->uploads == up5 + 2);
			CHECK(!x.lx->engine.grid().solid(0, 330 / gc, 230 / gc) && x.lx->engine.grid().solid(0, 330 / gc, 260 / gc));
			x.RemoveShadowAtObject(&crate); x.Runtime.objects.erase(crate.fixed); x.lx->skipLeft = 0; x.LumenHandle(); x.LumenDisplay();
		}
		CHECK(std::wcsstr(x.DebugInformation(), L"frame surface changes 0") != nullptr);
		g_mockDirect = false;
		setenv("TMPDIR", dir1.c_str(), 1);
	}
	// ---- global illumination: backdrops are read out to the light's radius plus the bounced light's reach
	{
		const std::string dirG2 = makeDir("lumen_gi"); setenv("TMPDIR", dirG2.c_str(), 1);
		Frame fr; fr.hdr.Flags = LEF_TOTALCOLMASK; RunHeader r; r.rhFrame = &fr; r.rh4.rh4ColMaskTestRect = &mockColMask; EDITDATA e; RunObject so;
		const auto savedBd = g_backdrops; const int sl = g_maskL, st = g_maskT, sr = g_maskR, sb = g_maskB; const bool sf = g_colMaskFree;
		g_backdrops = { { 700, 200, 740, 240, 0, 0 } }; g_maskL = 0; g_maskT = 0; g_maskR = 2000; g_maskB = 1500; g_colMaskFree = false;
		Extension x(&r, &so, &e);
		const int Bd = lumen::kBackdropLayer;
		x.CreateLightAtPosition(1, 200, 220, 100, 100);
		for (int i = 0; i < 60; ++i) x.LumenHandle();
		CHECK(!x.lx->engine.grid().solid(Bd, 710 / CELL, 220 / CELL));     // beyond the light's radius: not read
		x.SetGlobalIllumination(40, 600, -1);
		for (int i = 0; i < 400 && !x.lx->engine.grid().solid(Bd, 710 / CELL, 220 / CELL); ++i) x.LumenHandle();
		CHECK(x.lx->engine.grid().solid(Bd, 710 / CELL, 220 / CELL));      // within radius + reach: read
		g_backdrops = savedBd; g_maskL = sl; g_maskT = st; g_maskR = sr; g_maskB = sb; g_colMaskFree = sf;
		setenv("TMPDIR", dir1.c_str(), 1);
	}
	// ---- area light: backdrops are read over the whole fill area (window and margin), not only within the light's radius
	{
		const std::string dirA = makeDir("lumen_area"); setenv("TMPDIR", dirA.c_str(), 1);
		Frame fr; fr.hdr.Flags = LEF_TOTALCOLMASK; RunHeader r; r.rhFrame = &fr; r.rh4.rh4ColMaskTestRect = &mockColMask; EDITDATA e; RunObject so;
		const auto savedBd = g_backdrops; const int sl = g_maskL, st = g_maskT, sr = g_maskR, sb = g_maskB; const bool sf = g_colMaskFree;
		g_backdrops = { { 800, 300, 840, 340, 0, 0 } }; g_maskL = 0; g_maskT = 0; g_maskR = 2000; g_maskB = 1500; g_colMaskFree = false;
		Extension x(&r, &so, &e);
		const int Bd = lumen::kBackdropLayer;
		x.CreateLightAtPosition(1, 200, 220, 100, 100);
		for (int i = 0; i < 60; ++i) x.LumenHandle();
		CHECK(!x.lx->engine.grid().solid(Bd, 810 / CELL, 320 / CELL));     // beyond the light's radius: not read
		x.SetLightArea(1, 50, 0, 0, 0);
		for (int i = 0; i < 400 && !x.lx->engine.grid().solid(Bd, 810 / CELL, 320 / CELL); ++i) x.LumenHandle();
		CHECK(x.lx->engine.grid().solid(Bd, 810 / CELL, 320 / CELL));      // within the window + 256: read
		g_backdrops = savedBd; g_maskL = sl; g_maskT = st; g_maskR = sr; g_maskB = sb; g_colMaskFree = sf;
		setenv("TMPDIR", dir1.c_str(), 1);
	}
	// ---- files: by default Lumen writes nothing; the hidden debug actions still turn the old files on
	{
		lumenTestFiles(false);
		const std::string dirN = makeDir("lumen_nofiles"); setenv("TMPDIR", dirN.c_str(), 1);
		{
			Frame fr; RunHeader r; r.rhFrame = &fr; EDITDATA edn; RunObject so;
			Extension x(&r, &so, &edn);
			x.CreateLightAtPosition(1, 200, 150, 100, 100); x.LumenHandle(); g_blits.clear(); x.LumenDisplay();
			CHECK(!g_blits.empty() && std::wcsstr(x.DebugInformation(), L"files: crash report not set up, log files written 0, crash fallback off, always-on log off") != nullptr);
		}
		CHECK(std::filesystem::is_empty(dirN));                         // nothing at all
		{
			Frame fr; RunHeader r; r.rhFrame = &fr; EDITDATA edn; RunObject so;
			Extension x(&r, &so, &edn);
			x.CreateLightAtPosition(1, 200, 150, 100, 100); x.LumenHandle(); x.LumenDisplay();
			// Create log file: written once, where asked, with the state and recent steps
			const std::string logPath = dirN + "/sub/lumen-log.txt";
			x.CreateLogFile(std::wstring(logPath.begin(), logPath.end()).c_str());
			CHECK(std::wcsstr(x.LastErrorMessage(), L"Create log file: cannot write") != nullptr);   // the folder does not exist
			std::filesystem::create_directories(dirN + "/sub");
			x.lx->lastError.clear();
			x.CreateLogFile(std::wstring(logPath.begin(), logPath.end()).c_str());
			const std::string log = slurp(logPath);
			CHECK(log.rfind("Lumen log\n", 0) == 0 && log.find("DebugInformation:") != std::string::npos && log.find("Lumen memory: ") != std::string::npos);
			CHECK(log.find("Recent steps:") != std::string::npos && log.find("init: begin") != std::string::npos && x.lx->logFilesWritten == 1);
			// Create crash report: checks the path at once, writes nothing until a crash, and keeps the report text ready
			const std::string bad = dirN + "/missing/crash.txt", good = dirN + "/sub/crash.txt";
			x.CreateCrashReport(std::wstring(bad.begin(), bad.end()).c_str());
			CHECK(std::wcsstr(x.LastErrorMessage(), L"Create crash report: cannot write") != nullptr && std::wcsstr(x.DebugInformation(), L"crash report not set up") != nullptr);
			x.CreateCrashReport(std::wstring(good.begin(), good.end()).c_str());
			CHECK(!std::filesystem::exists(good) && std::wcsstr(x.DebugInformation(), L"crash report armed (") != nullptr);
			x.SetLightPosition(1, 210, 150); x.LumenHandle(); x.LumenDisplay();
			CHECK(!std::filesystem::exists(good));                       // still nothing written
		}
		lumenTestFiles(true);
		g_props = kDefaultProps;
		setenv("TMPDIR", dir1.c_str(), 1);
	}
	// ---- light counts: no practical limit on lights created; NumberOfLightsOnScreen counts those reaching the window
	{
		Frame fr; fr.hdr.Width = 20000; fr.hdr.Height = 2000; RunHeader r; r.rhFrame = &fr; EDITDATA edl; RunObject so;
		Extension x(&r, &so, &edl);
		for (int i = 0; i < 3000; ++i) x.CreateLightAtPosition(-1, 50.0f + (i % 100) * 190.0f, 100.0f + (i / 100) * 50.0f, 40, 100);
		CHECK(x.NumberOfLights() == 3000 && std::wcslen(x.LastErrorMessage()) == 0);   // far beyond the old 512 / 1024
		x.LumenHandle();
		const int on = x.NumberOfLightsOnScreen();
		CHECK(on > 0 && on < 3000);                                    // only the ones near the 640 x 480 window
		r.winX = 10000; x.LumenHandle();
		CHECK(x.NumberOfLightsOnScreen() > 0 && x.lx->engine.stats().lightsTotal == 3000);
	}
	// ---- light shapes through the actions and expressions
	{
		Frame fr; RunHeader r; r.rhFrame = &fr; EDITDATA eds; RunObject so;
		Extension x(&r, &so, &eds);
		x.CreateLightAtPosition(1, 200, 200, 120, 100);
		CHECK(std::wcscmp(x.LightShape(1), L"circle") == 0 && x.LightRadiusX(1) == 120.0f && x.LightConeWidth(1) == 0.0f);
		x.SetLightShapeCone(1, 180, 50); x.SetLightRotation(1, 450); x.SetLightEdgeFade(1, 10);
		CHECK(std::wcscmp(x.LightShape(1), L"cone") == 0 && x.LightReach(1) == 180.0f && x.LightConeWidth(1) == 50.0f);
		CHECK(x.LightRotation(1) == 90.0f && x.LightEdgeFade(1) == 10.0f);
		x.LumenHandle();
		CHECK(x.lx->engine.darknessAtWorld(200, 120) < 250 && x.lx->engine.darknessAtWorld(200, 280) == 255);   // pointing up
		x.SetLightShapeEllipse(1, 90, 30);
		CHECK(std::wcscmp(x.LightShape(1), L"ellipse") == 0 && x.LightRadiusX(1) == 90.0f && x.LightRadiusY(1) == 30.0f && x.LightReach(1) == 90.0f);
		x.SetLightShapeRectangle(1, 40, 20); CHECK(std::wcscmp(x.LightShape(1), L"rectangle") == 0 && x.LightRadiusY(1) == 20.0f);
		x.SetLightShapeCircle(1, 60); CHECK(std::wcscmp(x.LightShape(1), L"circle") == 0 && x.LightRadiusY(1) == 60.0f);
		x.SetLightShapeCone(99, 10, 10); CHECK(std::wcsstr(x.LastErrorMessage(), L"no such light") != nullptr);
		CHECK(std::wcscmp(x.LightShape(99), L"") == 0);
	}
	// ---- light images: read from an Active's frames, each light playing its own copy, or following the object's image
	{
		Frame fr; RunHeader r; r.rhFrame = &fr; EDITDATA edi; RunObject so;
		g_bank[501] = MockBankImage{ { "XXXX", "XXXX", "XXXX", "XXXX" }, false, 0, 0xFF00FF, RGB(255, 0, 0) };   // solid red
		g_bank[502] = MockBankImage{ { "X..X", "X..X", "X..X", "X..X" }, false, 0, 0xFF00FF, RGB(0, 0, 255) };   // blue sides, transparent middle
		g_bank[503] = MockBankImage{ { "....", "....", "....", "...." }, false, 0, 0xFF00FF, 0 };
		Extension x(&r, &so, &edi);
		RunObject holder = makeObj(0x20001, 50, 50, 4, 4, 0, 0); holder.hasRoc = true; holder.roc.image = 501; holder.ho.hoType = 2;
		holder.anims[{ 0, 0 }] = { 501, 502, 503 };
		x.Runtime.objects[holder.fixed] = &holder;
		x.CreateLightAtPosition(1, 200, 150, 100, 100); x.CreateLightAtPosition(2, 400, 150, 100, 100);
		CHECK(x.LightMaskFrame(1, 0) == -1 && x.LightProjectionFrame(1, 0) == -1);
		x.AddLightProjection(1, &holder, 0, 0, 10, 1, 0, 0, 2);
		CHECK(x.LightProjectionFrame(1, 0) == 0 && x.lx->engine.find(1)->projs[0].img != nullptr);
		{
			const auto& im = *x.lx->engine.find(1)->projs[0].img;
			CHECK(im.size == 32 && im.px().size() == 32u * 32 && im.px()[0] == 0xFFFF0000u && im.uid > 0 && im.mips.size() == 6);   // red, opaque (a 4 x 4 picture: the smallest size)
		}
		auto& P = x.lx->imagePlayers[{ 1, 2 }];
		P.start -= std::chrono::milliseconds(250); x.LumenHandle();                   // 10 frames per second: 0.25 s -> frame 2
		CHECK(x.LightProjectionFrame(1, 0) == 2);
		{
			const auto& im = *x.lx->engine.find(1)->projs[0].img;
			CHECK((im.px()[0] >> 24) == 0);                                              // image 503: transparent (its transparent colour)
		}
		P.start -= std::chrono::milliseconds(200); x.LumenHandle();                   // 0.45 s -> frame 4 -> loops to 1
		CHECK(x.LightProjectionFrame(1, 0) == 1);
		{
			const auto& im = *x.lx->engine.find(1)->projs[0].img;
			const int S = im.size;
			CHECK(im.px()[0] == 0xFF0000FFu && (im.px()[(size_t)(S / 2)] >> 24) == 0);    // blue at the side, transparent in the middle
		}
		x.AddLightMask(2, &holder, 0, 0, 0, 1, -1, 0, 2);                          // random start, standing still
		CHECK(x.LightMaskFrame(2, 0) >= 0 && x.LightMaskFrame(2, 0) < 3 && x.lx->engine.find(2)->masks[0].img != nullptr);
		CHECK(x.lx->imageCache.size() == 3);                                          // each frame read once, shared
		x.AddLightMask(2, &holder, 7, 0, 5, 1, 0, 0, 2);                           // no animation 7: follows the object's image
		CHECK(std::wcsstr(x.LastErrorMessage(), L"following the object's image") != nullptr && x.lx->engine.find(2)->masks[0].img == x.lx->imageCache[std::make_pair(501, 2)].im);
		holder.roc.image = 502; x.LumenHandle();
		CHECK(x.lx->engine.find(2)->masks[0].img == x.lx->imageCache[std::make_pair(502, 2)].im && x.LightMaskFrame(2, 0) == 0);
		holder.roc.image = 501; x.LumenHandle();                                      // follows it
		CHECK(x.lx->engine.find(2)->masks[0].img == x.lx->imageCache[std::make_pair(501, 2)].im);
		x.RemoveLightMask(2, -1); x.RemoveLightProjection(1, -1); x.LumenHandle();
		CHECK(x.LightMaskFrame(2, 0) == -1 && x.LightProjectionFrame(1, 0) == -1 && x.lx->imagePlayers.empty());
		x.AddLightProjection(99, &holder, 0, 0, 0, 1, 0, 0, 2); CHECK(std::wcsstr(x.LastErrorMessage(), L"no such light") != nullptr);
		x.AddLightMask(1, &holder, 0, 0, 10, 1, 0, 0, 2); x.RemoveLight(1); x.LumenHandle();
		CHECK(x.lx->imagePlayers.empty());                                            // players of deleted lights go
		CHECK(std::wcsstr(x.DebugInformation(), L"light images: ") != nullptr);
		// quality: the size asked for, or the smallest that holds the picture (a small one is not blown up)
		{
			std::vector<std::string> rows(300, std::string(300, 'X'));
			g_bank[510] = MockBankImage{ rows, false, 0, 0xFF00FF, RGB(255, 255, 255) };
			RunObject big = makeObj(0x20005, 50, 50, 300, 300, 0, 0); big.hasRoc = true; big.roc.image = 510; big.ho.hoType = 2;
			big.anims[{ 0, 0 }] = { 510 };
			x.Runtime.objects[big.fixed] = &big;
			x.CreateLightAtPosition(3, 300, 300, 100, 100);
			x.AddLightMask(3, &big, 0, 0, 0, 1, 0, 0, 4); CHECK(x.lx->engine.find(3)->masks[0].img->size == 512);
			CHECK(x.lx->engine.find(3)->masks[0].img->hotX == 0.5f);   // the image's hot spot (the mock's: the middle)
			g_bank[511] = MockBankImage{ rows, false, 0, 0xFF00FF, RGB(255, 255, 255), 75, 0 };
			big.anims[{ 1, 0 }] = { 511 };
			x.AddLightMask(3, &big, 1, 0, 0, 1, 0, 0, 2);
			CHECK(x.lx->engine.find(3)->masks[0].img->hotX == 0.25f && x.lx->engine.find(3)->masks[0].img->hotY == 0);
			x.AddLightMask(3, &big, 0, 0, 0, 1, 0, 0, 3); CHECK(x.lx->engine.find(3)->masks[0].img->size == 256);
			x.AddLightMask(3, &big, 0, 0, 0, 1, 0, 0, 0); CHECK(x.lx->engine.find(3)->masks[0].img->size == 32);
			x.AddLightMask(3, &big, 0, 0, 0, 1, 0, 0, 9); CHECK(x.lx->engine.find(3)->masks[0].img->size == 512);   // (clamped)
			x.AddLightMask(3, &holder, 0, 0, 0, 1, 0, 0, 4); CHECK(x.lx->engine.find(3)->masks[0].img->size == 32);   // 4 x 4: smallest
			// slot 1, and removing one slot or both
			x.AddLightMask(3, &big, 0, 0, 0, 1, 0, 1, 2);
			CHECK(x.LightMaskFrame(3, 1) == 0 && x.LightMaskFrame(3, 0) == 0 && x.lx->engine.find(3)->masks[1].img != nullptr);
			x.AddLightMask(3, &big, 0, 0, 0, 1, 0, 2, 2); CHECK(std::wcsstr(x.LastErrorMessage(), L"slot is 0 or 1") != nullptr);
			x.RemoveLightMask(3, 1); CHECK(x.LightMaskFrame(3, 1) == -1 && x.LightMaskFrame(3, 0) == 0);
			x.AddLightProjection(3, &big, 0, 0, 0, 1, 0, 1, 1); CHECK(x.LightProjectionFrame(3, 1) == 0 && x.LightProjectionFrame(3, 0) == -1);
			// position (pixels from the light's center), angle and motion; read back
			x.SetLightMaskPosition(3, 0, 25, 10); x.SetLightMaskRotation(3, 0, 30); x.SetLightMaskMotion(3, 0, 50, 0, 90);
			CHECK(std::fabs(x.LightMaskX(3, 0) - 25) < 0.01f && std::fabs(x.LightMaskY(3, 0) - 10) < 0.01f && std::fabs(x.LightMaskAngle(3, 0) - 30) < 0.01f);
			CHECK(x.LightMaskSpeedX(3, 0) == 50 && x.LightMaskSpeedY(3, 0) == 0 && x.LightMaskTurnSpeed(3, 0) == 90);
			x.lx->engine.advanceTime(0.5);
			CHECK(std::fabs(x.LightMaskX(3, 0) - 50) < 0.01f && std::fabs(x.LightMaskAngle(3, 0) - 75) < 0.01f);
			x.SetLightMaskPosition(3, 0, 0, 0);                            // set while moving: jumps there, keeps moving
			x.lx->engine.advanceTime(0.5); CHECK(std::fabs(x.LightMaskX(3, 0) - 25) < 0.01f && std::fabs(x.LightMaskAngle(3, 0) - 120) < 0.01f);
			x.SetLightMaskMotion(3, 0, 0, 0, 0);                           // motion 0: stops where it is
			x.lx->engine.advanceTime(1); CHECK(std::fabs(x.LightMaskX(3, 0) - 25) < 0.01f && std::fabs(x.LightMaskAngle(3, 0) - 120) < 0.01f);
			x.SetLightMaskScale(3, 0, 2, 0.5f, 1);
			CHECK(x.LightMaskScaleX(3, 0) == 2 && x.LightMaskScaleY(3, 0) == 0.5f && x.lx->engine.find(3)->masks[0].tile);
			x.SetLightMaskScale(3, 0, 0, 1, 0); CHECK(x.LightMaskScaleX(3, 0) == 0.01f);   // (never 0)
			x.SetLightMaskScale(3, 0, -0.5f, -3, 0);                       // below 0: the smallest, as Fusion's scale (no mirror)
			CHECK(x.LightMaskScaleX(3, 0) == 0.01f && x.LightMaskScaleY(3, 0) == 0.01f);
			x.AddLightMask(3, &big, 0, 0, 0, 1, 0, 0, 2);          // another image in the slot: place and motion kept
			CHECK(std::fabs(x.LightMaskX(3, 0) - 25) < 0.01f && std::fabs(x.LightMaskAngle(3, 0) - 120) < 0.01f && x.lx->engine.find(3)->masks[0].tile == false);
			x.SetLightProjectionPosition(3, 1, 10, 0); x.SetLightProjectionMotion(3, 1, -20, 0, 0); x.lx->engine.advanceTime(1);
			CHECK(std::fabs(x.LightProjectionX(3, 1) + 10) < 0.01f && x.LightProjectionSpeedX(3, 1) == -20);   // (moves on past the middle)
			CHECK(x.LightMaskX(3, 1) == 0 && x.LightMaskX(99, 0) == 0 && x.LightMaskScaleX(99, 0) == 1 && x.LightMaskSpeedX(99, 0) == 0);   // (empty slot, no light)
			x.SetLightMaskRotation(3, 5, 0); CHECK(std::wcsstr(x.LastErrorMessage(), L"slot is 0 or 1") != nullptr);
			x.SetLightMaskMotion(99, 0, 1, 1, 1); CHECK(std::wcsstr(x.LastErrorMessage(), L"Mask motion: no such light") != nullptr);
			x.SetLightMaskScale(99, 0, 1, 1, 0); CHECK(std::wcsstr(x.LastErrorMessage(), L"no such light") != nullptr);
			x.SetLightMaskPosition(3, 1, 0, 0); CHECK(std::wcsstr(x.LastErrorMessage(), L"holds no mask yet") != nullptr);
			// the memory limit: the least recently used images no light holds are let go; images in use are kept
			const std::size_t inUse = x.lx->engine.find(3)->masks[0].img->bytes();
			x.SetLightImageMemoryLimit(1);
			CHECK(x.lx->engine.find(3)->masks[0].img != nullptr && x.lx->imageCacheBytes >= inUse);
			CHECK(x.lx->imagesLetGo > 0);
			x.RemoveLightMask(3, -1); x.RemoveLightProjection(3, -1); x.LumenHandle();
			x.SetLightImageMemoryLimit(1);                                  // nothing in use now: down to the limit
			CHECK(x.lx->imageCacheBytes <= ((std::size_t)1 << 20));
			x.AddLightMask(3, &big, 0, 0, 0, 1, 0, 0, 2); CHECK(x.LightMaskFrame(3, 0) == 0);   // read again when needed
			CHECK(std::wcsstr(x.DebugInformation(), L"of 1 MB") != nullptr);
			x.Runtime.objects.erase(big.fixed);
		}
	}
	// ---- another extension's object casts shadows through its collision mask (like a Tiled map), patched as it changes
	{
		Frame fr; RunHeader r; r.rhFrame = &fr; EDITDATA edx; RunObject so;
		Extension x(&r, &so, &edx);
		x.lx->maskLayout = lumen::MASK_LSB; x.lx->maskInvert = false; x.lx->maskCalibrated = true;
		// a 400 x 300 map at (100, 100): solid where the rectangle (300..320, 150..250) is, one bit per pixel, low bit first
		const int MW = 400, MH = 300, WB = (MW + 7) / 8;
		RunObject map = makeObj(0x30001, 100, 100, MW, MH, 0, 0); map.ho.hoType = 40;
		auto setMask = [&](int x0, int y0, int x1, int y1) {
			map.extMask.assign((sizeof(sMask) + (size_t)WB * MH) / 4 + 2, 0);
			sMask* m = reinterpret_cast<sMask*>(map.extMask.data());
			m->mkWidth = MW; m->mkHeight = MH; m->mkWidthBytes = WB;
			std::uint8_t* bits = reinterpret_cast<std::uint8_t*>(m) + sizeof(sMask);
			for (int y = y0 - 100; y < y1 - 100; ++y) for (int xx = x0 - 100; xx < x1 - 100; ++xx) bits[(size_t)y * WB + (xx >> 3)] |= (std::uint8_t)(1u << (xx & 7));
		};
		setMask(300, 150, 320, 250);
		x.Runtime.objects[map.fixed] = &map;
		x.CreateLightAtPosition(1, 200, 200, 250, 100);
		x.AddShadowAtObject(&map);                                // the same action as for an Active
		x.LumenHandle();
		const auto& g = x.lx->engine.grid();
		CHECK(g.solid(0, 310 / CELL, 200 / CELL) && !g.solid(0, 290 / CELL, 200 / CELL) && !g.solid(0, 330 / CELL, 200 / CELL));
		CHECK(x.lx->engine.darknessAtWorld(380, 200) == 255 && x.lx->engine.darknessAtWorld(280, 200) < 255);   // shadow behind it
		CHECK(std::wcsstr(x.DebugInformation(), L"from the extension") != nullptr);
		setMask(300, 150, 320, 250); { sMask* m = reinterpret_cast<sMask*>(map.extMask.data()); std::uint8_t* bits = reinterpret_cast<std::uint8_t*>(m) + sizeof(sMask);
			for (int y = 0; y < MH; ++y) for (int xx = 0; xx < MW; ++xx) bits[(size_t)y * WB + (xx >> 3)] &= (std::uint8_t)~(1u << (xx & 7));
			for (int y = 50; y < 150; ++y) for (int xx = 140; xx < 160; ++xx) bits[(size_t)y * WB + (xx >> 3)] |= (std::uint8_t)(1u << (xx & 7)); }   // the wall moved to x 240..260
		x.lx->recheckSweepSec = 0;                                     // frames here are microseconds apart: no pacing
		for (int i = 0; i < 400 && g.solid(0, 310 / CELL, 200 / CELL); ++i) x.LumenHandle();   // the re-check finds it
		CHECK(!g.solid(0, 310 / CELL, 200 / CELL) && g.solid(0, 250 / CELL, 200 / CELL));
		{   // only tiles some light reaches are re-checked
			auto& X = x.lx->extCasters.begin()->second;
			CHECK(X.nearTiles > 0);
			x.SetLightEnabled(1, 0); x.LumenHandle();
			const int cur = X.cursor; x.LumenHandle();
			CHECK(X.nearTiles == 0 && X.cursor == cur);
			x.SetLightEnabled(1, 1);
		}
		x.lx->recheckSweepSec = 0.5;
		map.ho.x = 150; x.LumenHandle();                                // the object moves: read again at its new place
		CHECK(g.solid(0, 300 / CELL, 200 / CELL) && !g.solid(0, 250 / CELL, 200 / CELL));
		x.SetObjectLumenLayer(&map, 2); x.LumenHandle();
		CHECK(!g.solid(0, 300 / CELL, 200 / CELL) && g.solid(2, 300 / CELL, 200 / CELL));
		{   // a height: its cells move to the short grid layer of that height, and back
			const int sl = lumen::shortLayerId(2, 30);
			x.SetObjectHeight(&map, 30); x.LumenHandle();
			CHECK(x.ObjectHeight(map.fixed) == 30 && !g.solid(2, 300 / CELL, 200 / CELL) && g.solid(sl, 300 / CELL, 200 / CELL));
			x.SetObjectHeight(&map, 0); x.LumenHandle();
			CHECK(g.solid(2, 300 / CELL, 200 / CELL) && !g.solid(sl, 300 / CELL, 200 / CELL));
		}
		x.RemoveShadowAtObject(&map); x.LumenHandle();
		CHECK(!g.solid(2, 300 / CELL, 200 / CELL) && x.lx->extCasters.empty());
		// no mask from the extension: its rectangle casts the shadow, and LastErrorMessage says why
		RunObject other = makeObj(0x30002, 500, 500, 40, 40, 0, 0); other.ho.hoType = 41; other.extMaskMissing = true;
		x.Runtime.objects[other.fixed] = &other;
		x.AddShadowAtObject(&other); x.LumenHandle();
		CHECK(std::wcsstr(x.LastErrorMessage(), L"has no collision mask") != nullptr && g.solid(0, 520 / CELL, 520 / CELL));
		x.AddShadowAtObject(&map); x.LumenHandle(); CHECK(g.solid(0, 300 / CELL, 200 / CELL));
		x.Runtime.objects.erase(map.fixed); x.LumenHandle();             // the object is destroyed: its cells go
		CHECK(!g.solid(0, 300 / CELL, 200 / CELL) && x.lx->extCasters.empty());
	}
	{   // nothing measured yet: reading an extension mask measures Fusion's bit layout first (low bit first here)
		const int savedLayout = g_maskLayout; g_maskLayout = lumen::MASK_LSB;
		Frame fr; RunHeader r; r.rhFrame = &fr; EDITDATA edc; RunObject so;
		Extension x(&r, &so, &edc);
		CHECK(!x.lx->maskCalibrated);
		const int MW = 64, MH = 16, WB = 8;
		RunObject map = makeObj(0x30004, 0, 0, MW, MH, 0, 0); map.ho.hoType = 40;
		map.extMask.assign((sizeof(sMask) + (size_t)WB * MH) / 4 + 2, 0);
		{ sMask* m = reinterpret_cast<sMask*>(map.extMask.data()); m->mkWidth = MW; m->mkHeight = MH; m->mkWidthBytes = WB;
		  std::uint8_t* bits = reinterpret_cast<std::uint8_t*>(m) + sizeof(sMask);
		  for (int y = 0; y < MH; ++y) bits[(size_t)y * WB] = 0x0F; }               // pixels 0..3 solid, low bit first
		x.Runtime.objects[map.fixed] = &map;
		x.AddShadowAtObject(&map); x.LumenHandle();
		CHECK(x.lx->maskCalibrated && x.lx->maskLayout == lumen::MASK_LSB);
		CHECK(x.lx->engine.grid().solid(0, 0, 4) && x.lx->engine.grid().solid(0, 1, 4) && !x.lx->engine.grid().solid(0, 3, 4));   // pixels 0..3 = cells 0, 1
		g_maskLayout = savedLayout;
	}
	{   // crash guard: a run that stopped while reading an extension mask -> the next one uses the rectangle and says why
		const std::string dirG = makeDir("lumen_extguard"); setenv("TMPDIR", dirG.c_str(), 1);
		Frame fr; RunHeader r; r.rhFrame = &fr; EDITDATA edg; RunObject so;
		RunObject map = makeObj(0x30003, 100, 100, 8, 8, 0, 0); map.ho.hoType = 40; map.extMask.assign(64, 0);
		{ sMask* m = reinterpret_cast<sMask*>(map.extMask.data()); m->mkWidth = 8; m->mkHeight = 8; m->mkWidthBytes = 1; }
		{
			Extension a(&r, &so, &edg); a.Runtime.objects[map.fixed] = &map;
			a.AddShadowAtObject(&map); a.LumenHandle();
			const std::string st = slurp(dirG + "/Lumen-method.txt");
			CHECK(st.find("ext tried\n") != std::string::npos && st.find("ext ok\n") != std::string::npos);
		}
		{ std::ofstream f(dirG + "/Lumen-method.txt", std::ios::app); f << "ext tried\n"; }   // as if the next run died in there
		std::string st = slurp(dirG + "/Lumen-method.txt");
		const std::string hdr = st.substr(0, st.find('\n') + 1);
		{ std::ofstream f(dirG + "/Lumen-method.txt", std::ios::trunc); f << hdr << "ext tried\n"; }
		Extension b(&r, &so, &edg); b.Runtime.objects[map.fixed] = &map;
		b.AddShadowAtObject(&map);
		CHECK(std::wcsstr(b.LastErrorMessage(), L"an earlier run stopped while reading an extension mask") != nullptr && b.lx->extCasters.empty());
		setenv("TMPDIR", dir1.c_str(), 1);
	}
	// ---- hardware report and warnings
	{
		Frame fr; RunHeader r; r.rhFrame = &fr; EDITDATA edh; RunObject so;
		Extension x(&r, &so, &edh);
		x.CreateLightAtPosition(1, 200, 150, 100, 100); x.LumenHandle(); x.LumenDisplay();
		CHECK(std::wcsstr(x.DebugInformation(), L"hardware: processor") != nullptr && std::wcsstr(x.DebugInformation(), L"WARNING") == nullptr);
		auto& H = x.lx->hw;
		H.windows = 5; H.windowStart = std::chrono::steady_clock::now() - std::chrono::seconds(2);
		x.lx->lastRenderMs = 9.0; x.lx->drawMs = 1.0;             // as if the last frame cost 10 ms
		x.LumenHandle();
		{ const std::wstring info = x.DebugInformation(); CHECK(H.cpuAvg >= 9.9 && info.rfind(L"WARNING processor", 0) == 0); }   // first in the text
		CHECK(std::wcsstr(x.LastErrorMessage(), L"WARNING processor") != nullptr);
		H.windowStart = std::chrono::steady_clock::now() - std::chrono::seconds(2);
		x.lx->lastRenderMs = 0.1; x.lx->drawMs = 0.0; x.LumenHandle();
		CHECK(std::wcsstr(x.DebugInformation(), L"WARNING") == nullptr);   // gone when it is fine again
	}
	// ---- editor properties, colour and the new shadow actions
	{
		const std::string dirQ = makeDir("lumen_props"); setenv("TMPDIR", dirQ.c_str(), 1);
		g_props = kDefaultProps;
		g_props["Ambient brightness (%)"] = L"25"; g_props["Ambient color"] = std::to_wstring(0x804020);   // COLORREF: B=0x80 G=0x40 R=0x20
		g_props["Use exact object shapes for shadows"] = L"0"; g_props["Lightmap pixel size"] = L"4";
		g_props["Backdrops cast shadows"] = L"0";
		Frame fr; RunHeader r; r.rhFrame = &fr; EDITDATA edq; RunObject so;
		const int unknown0 = g_unknownProps;
		Extension x(&r, &so, &edq);
		CHECK(g_unknownProps == unknown0);                                // every name read exists
		CHECK(std::fabs(x.AmbientBrightness() - 25.0f) < 1e-4f && x.lx->engine.ambientColor() == 0x204080 && x.AmbientColor() == 0x804020);
		CHECK(x.lx->shapeMode == 0 && x.lx->engine.settings().divisor == 4 && x.lx->engine.settings().align == 1);
		CHECK(!x.lx->backdropObstacles && x.lx->engine.tintEnabled());
		g_props["Colored lights"] = L"0"; g_props["Light calculation frame skipping"] = L"7";
		{ Extension x3(&r, &so, &edq); CHECK(!x3.lx->engine.tintEnabled() && x3.lx->frameSkipMax == 7); }
		g_props["Light calculation frame skipping"] = L"0";
		CHECK(x.lx->frameSkipMax == 0);
		g_props["Colored lights"] = L"1";
		// new lights start white, center fade 1, depth into walls 16 (no properties for them any more)
		CHECK(x.lx->defaultColor == 0xFFFFFF && x.lx->defaultFalloff == 1.0f && x.lx->defaultEdge == 16.0f);
		{
			x.CreateLightAtPosition(1, 100, 100, 80, 50);
			const lumen::Light* L = x.lx->engine.find(1);
			CHECK(L && L->color == 0xFFFFFF && L->falloff == 1.0f && L->edge == 16.0f && L->layer == 0 && std::fabs(L->brightness - 0.5f) < 1e-6f);
			CHECK(std::fabs(x.LightBrightness(1) - 50.0f) < 1e-4f);
			x.RemoveLight(1);
		}
		g_props["Use exact object shapes for shadows"] = L"1"; g_props["Lightmap pixel size"] = L"3";
		{ Extension x2(&r, &so, &edq); CHECK(x2.lx->shapeMode == 1 && x2.lx->engine.settings().divisor == 3); }   // any whole number
		g_props["Lightmap pixel size"] = L"16";
		{ Extension x5(&r, &so, &edq); CHECK(x5.lx->engine.settings().divisor == 16); }
		g_props["Lightmap pixel size"] = L"40";
		{ Extension x6(&r, &so, &edq); CHECK(x6.lx->engine.settings().divisor == 2); }   // out of range: the default
		g_props = kDefaultProps;

		// colour: the texture carries the darkness colour and the light's tint
		g_mockDirect = true; x.SetRenderOptions(4, 16, 0, -1, -1, -1);   // the direct method's texture carries the colour
		x.SetAmbientBrightness(0); x.SetAmbientColor(0, 0, 80);
		x.CreateLightAtPosition(1, 300, 200, 120, 100);
		x.SetLightColor(1, 255, 0, 0);
		CHECK(x.LightColor(1) == 0x0000FF);                              // Fusion colour value of red
		x.SetLightColor(77, 1, 2, 3); CHECK(std::wcsstr(x.LastErrorMessage(), L"no such light") != nullptr);
		x.LumenHandle(); g_blits.clear(); x.LumenDisplay();
		CHECK(x.lx->engine.colorInUse() && std::wcsstr(x.DebugInformation(), L"color on") != nullptr);
		{
			CHECK(texMatchesLightmap(x, DarkEdif::g_lastBlitSource, true));   // colour and coverage survive encode + decode
			const auto& px = x.lx->engine.pixels(); const int mw = x.lx->engine.mapWidth();
			const int d = x.lx->engine.settings().divisor;
			const std::uint32_t far = px[0], mid = px[(size_t)(200 / d - x.lx->engine.originPxY() / d) * mw + (301 / d - x.lx->engine.originPxX() / d)];
			CHECK((far & 0xFFFFFF) == 0x000050 && (far >> 24) == 255);       // darkness in the ambient colour
			CHECK(((mid >> 16) & 0xFF) > 200 && (mid >> 24) > 60);           // red tint at the light
		}
		x.SetColoredLights(0); x.LumenHandle(); x.LumenDisplay();
		CHECK(std::wcsstr(x.DebugInformation(), L"color on (ambient only, colored lights off)") != nullptr && (x.lx->engine.pixels()[0] & 0xFFFFFF) == 0x000050);
		x.SetColoredLights(1);
		x.SetLightColor(1, 255, 255, 255); x.SetAmbientColor(0, 0, 0); x.LumenHandle(); x.LumenDisplay();
		CHECK(!x.lx->engine.colorInUse() && std::wcsstr(x.DebugInformation(), L"color off") != nullptr);

		// shadow rectangles: removed by exact values; all at once; all object shadows at once
		const auto& g = x.lx->engine.grid();
		x.AddShadowAtRectangle(360, 150, 20, 100, 0); x.AddShadowAtRectangle(360, 150, 20, 100, 1);
		x.RemoveShadowAtRectangle(360, 150, 20, 99);
		CHECK(std::wcsstr(x.LastErrorMessage(), L"no rectangle with exactly that position") != nullptr && x.lx->engine.obstacleCount() == 2);
		x.RemoveShadowAtRectangle(360, 150, 20, 100);                             // the first match: the layer 1 rectangle
		CHECK(x.lx->engine.obstacleCount() == 1 && !g.solid(0, 370 / CELL, 200 / CELL) && g.solid(1, 370 / CELL, 200 / CELL));
		x.RemoveShadowsAtAllRectangles(-1); CHECK(x.lx->engine.obstacleCount() == 0 && !g.solid(1, 370 / CELL, 200 / CELL));
		RunObject a = makeObj(0x30001, 300, 300, 20, 20, 10, 10), b = makeObj(0x30002, 340, 300, 20, 20, 10, 10);
		x.Runtime.objects[a.fixed] = &a; x.Runtime.objects[b.fixed] = &b;
		x.AddShadowAtObject(&a); x.AddShadowAtObject(&b); x.LumenHandle();
		CHECK(x.lx->engine.casterCount() == 2 && g.solid(0, 300 / CELL, 300 / CELL));
		x.RemoveShadowsAtAllObjects(); x.LumenHandle();
		CHECK(x.lx->engine.casterCount() == 0 && !g.solid(0, 300 / CELL, 300 / CELL) && !g.solid(0, 340 / CELL, 300 / CELL));
		// defaults for new lights; new lights and shadow casters are on Lumen layer 0, the layer actions change that
		x.lx->defaultColor = 0x00FF00; x.lx->defaultFalloff = 3; x.lx->defaultEdge = 5;
		x.CreateLightAtPosition(20, 500, 500, 60, 80);
		{
			const lumen::Light* L = x.lx->engine.find(20);
			CHECK(L && L->color == 0x00FF00 && L->falloff == 3.0f && L->edge == 5.0f && L->layer == 0);
			x.SetLightLumenLayer(20, 1);
			x.CreateLightAtPosition(20, 510, 500, 70, 40);                        // updating keeps colour, fade, edge and Lumen layer
			L = x.lx->engine.find(20);
			CHECK(L->x == 510 && L->radius == 70 && L->color == 0x00FF00 && L->falloff == 3.0f && L->edge == 5.0f && L->layer == 1);
			x.SetLightDepthIntoWalls(20, 9); x.SetLightLumenLayer(20, 3);
			L = x.lx->engine.find(20); CHECK(L->edge == 9.0f && L->layer == 3);
			x.SetLightDepthIntoWalls(99, 1); CHECK(std::wcsstr(x.LastErrorMessage(), L"Edge lighting: no such light") != nullptr);
			x.SetLightLumenLayer(99, 1); CHECK(std::wcsstr(x.LastErrorMessage(), L"Lumen layer: no such light") != nullptr);
			RunObject c2 = makeObj(0x30003, 600, 600, 20, 20, 10, 10); x.Runtime.objects[c2.fixed] = &c2;
			x.AddShadowAtObject(&c2); x.SetObjectLumenLayer(&c2, 1); x.AddShadowAtRectangle(700, 700, 10, 10, 1); x.LumenHandle();
			CHECK(g.solid(1, 600 / CELL, 600 / CELL) && !g.solid(0, 600 / CELL, 600 / CELL) && g.solid(1, 705 / CELL, 705 / CELL));   // on Lumen layer 1
			// Fusion runs object actions for every instance: each instance gets the layer
			RunObject d1 = makeObj(0x30004, 800, 600, 20, 20, 10, 10), d2 = makeObj(0x30005, 860, 600, 20, 20, 10, 10);
			x.Runtime.objects[d1.fixed] = &d1; x.Runtime.objects[d2.fixed] = &d2;
			x.AddShadowAtObject(&d1); x.AddShadowAtObject(&d2); x.SetObjectLumenLayer(&d1, 1); x.SetObjectLumenLayer(&d2, 1); x.LumenHandle();
			CHECK(g.solid(1, 800 / CELL, 600 / CELL) && g.solid(1, 860 / CELL, 600 / CELL) && !g.solid(0, 860 / CELL, 600 / CELL));
			x.SetObjectLumenLayer(&d2, 0); x.LumenHandle();                                    // moved back to the usual layer
			CHECK(g.solid(0, 860 / CELL, 600 / CELL) && !g.solid(1, 860 / CELL, 600 / CELL));
			RunObject d3 = makeObj(0x30006, 900, 600, 20, 20, 10, 10); x.Runtime.objects[d3.fixed] = &d3;
			x.SetObjectLumenLayer(&d3, 2); x.LumenHandle();                                   // not casting yet: starts casting on that layer
			CHECK(g.solid(2, 900 / CELL, 600 / CELL) && x.lx->engine.casterCount() == 4);
			x.SetObjectLumenLayer(nullptr, 2);                                                // no crash
			x.AddShadowAtObject(&d3); x.LumenHandle();                                 // added again: keeps its layer
			CHECK(g.solid(2, 900 / CELL, 600 / CELL));
			x.SetObjectLumenLayer(&d3, -5); x.LumenHandle();                              // negative: clamped to 0
			CHECK(g.solid(0, 900 / CELL, 600 / CELL));
			x.RemoveShadowsAtAllRectangles(1); x.RemoveShadowsAtAllObjects(); x.LumenHandle();
			x.lx->defaultColor = 0xFFFFFF; x.lx->defaultFalloff = 2; x.lx->defaultEdge = 2; x.RemoveLight(20);
		}
		// brightness is 0 to 100 everywhere
		x.SetAmbientBrightness(30); CHECK(std::fabs(x.AmbientBrightness() - 30.0f) < 1e-4f && std::fabs(x.lx->engine.ambient() - 0.3f) < 1e-6f);
		x.SetLightBrightness(1, 150); CHECK(std::fabs(x.LightBrightness(1) - 150.0f) < 1e-3f);   // above 100: extra bright
		x.SetAmbientBrightness(0);
		// simple backdrop switch keeps the other backdrop options
		backdropShadows(x, 1, 2, 2, 0);
		x.SetBackdropObstacleShadows(0, 2); CHECK(!x.lx->backdropObstacles && std::wcsstr(x.DebugInformation(), L"backdrops off") != nullptr);
		x.SetBackdropObstacleShadows(1, 3); CHECK(x.lx->backdropObstacles && x.lx->backdropFusionLayer == 1 && !x.lx->backdropPlatforms && x.lx->engine.backdropTarget() == 3);
		// the split backdrop actions: platforms, Fusion layer, and the Lumen layer with on/off
		x.SetBackdropPlatformShadows(1); CHECK(x.lx->backdropPlatforms && x.lx->backdropFusionLayer == 1);
		x.SetBackdropFusionLayer(0); CHECK(x.lx->backdropFusionLayer == -1 && x.lx->backdropPlatforms);
		x.SetBackdropFusionLayer(3); CHECK(x.lx->backdropFusionLayer == 2);
		x.SetBackdropObstacleShadows(1, -1); CHECK(x.lx->engine.backdropTarget() == -1);
		// light inside an obstacle: its center in a wall that blocks it
		x.CreateLightAtPosition(77, 505, 505, 60, 100); x.SetLightLumenLayer(77, 4);
		CHECK(!x.LightIsInsideObstacle(77) && !x.LightIsInsideObstacle(12345));
		x.AddShadowAtRectangle(500, 500, 20, 20, 4); x.LumenHandle();
		CHECK(x.LightIsInsideObstacle(77));
		x.SetLightLumenLayer(77, 5); CHECK(!x.LightIsInsideObstacle(77));   // a wall on another Lumen layer does not block it
		x.SetLightLumenLayer(77, 4);
		x.RemoveShadowsAtAllRectangles(-1); x.LumenHandle(); CHECK(!x.LightIsInsideObstacle(77));   // -1 = every layer
		// per light effects: soft shadow (pixels) and haze (0 to 100) round-trip through the expressions
		x.SetLightSoftShadow(77, 24); x.SetLightHaze(77, 35, 0);
		CHECK(std::fabs(x.LightSoftShadow(77) - 24) < 1e-4f && std::fabs(x.LightHaze(77) - 35) < 1e-3f);
		CHECK(std::wcsstr(x.DebugInformation(), L"effects: soft shadow on 1 lights, haze on 1 (streaks on 0), dust on 0") != nullptr);
		x.SetLightSoftShadow(12345, 3); CHECK(std::wcsstr(x.LastErrorMessage(), L"Soft shadow: no such light") != nullptr);
		// haze streaks (percent) and dust (density, sizes, speeds, direction, brightness in percent)
		x.SetLightHaze(77, 35, 40); CHECK(std::fabs(x.LightHazeStreaks(77) - 40) < 1e-3f && std::fabs(x.LightHaze(77) - 35) < 1e-3f);
		x.SetLightDust(77, 3, 1, 2, 5, 9, -1, 50);
		{ const auto* d = x.lx->engine.find(77); CHECK(std::fabs(x.LightDustDensity(77) - 3) < 1e-4f && d->dustSizeMax == 2 && d->dustSpeedMax == 9 && d->dustDirection < 0 && std::fabs(d->dustBrightness - 0.5f) < 1e-6f); }
		x.SetLightDust(12345, 1, 1, 1, 1, 1, 0, 1); CHECK(std::wcsstr(x.LastErrorMessage(), L"Dust particles: no such light") != nullptr);
		x.SetLightDust(77, 0, 1, 2, 5, 9, -1, 50); x.SetLightHaze(77, 35, 0);
		// performance: memory in MB (everything, and the light images of it) and the processor time of a frame
		CHECK(x.TotalMemoryUse() > 0 && x.LightImageMemoryUse() >= 0 && x.LightImageMemoryUse() <= x.TotalMemoryUse() && x.ProcessingTimePerFrame() >= 0);
		x.SetLightArea(77, 60, 0.3f, 0, 0); CHECK(std::fabs(x.LightArea(77) - 60) < 1e-3f && std::wcsstr(x.DebugInformation(), L"area light on 1") != nullptr);
		x.SetLightArea(77, 500, 0.5f, 1, 1); CHECK(x.lx->engine.find(77)->areaHide); CHECK(x.lx->engine.find(77)->areaShadows && std::fabs(x.lx->engine.find(77)->areaFade - 0.5f) < 1e-6f);
		x.SetLightSpill(77, 30); CHECK(std::fabs(x.LightSpill(77) - 30) < 1e-3f && std::wcsstr(x.DebugInformation(), L"light spill on 1") != nullptr); x.SetLightSpill(77, 0); CHECK(std::fabs(x.LightArea(77) - 100) < 1e-3f);
		x.SetLightArea(12345, 3, 0, 0, 0); CHECK(std::wcsstr(x.LastErrorMessage(), L"Area light: no such light") != nullptr);
		x.SetLightSpill(12345, 3); CHECK(std::wcsstr(x.LastErrorMessage(), L"Light spill: no such light") != nullptr);
		// global illumination: 0 to 100 and a reach, read back by the expressions
		CHECK(x.GlobalIllumination() == 0 && std::wcsstr(x.DebugInformation(), L"global illumination off") != nullptr);
		x.SetGlobalIllumination(40, 240, -1);
		CHECK(std::fabs(x.GlobalIllumination() - 40) < 1e-3f && x.GlobalIlluminationReach() == 240 && x.GlobalIlluminationDepth() == -1 && std::wcsstr(x.DebugInformation(), L"global illumination 40%, reach 240 px, depth -1") != nullptr);
		x.SetGlobalIllumination(40, 240, 6); CHECK(x.GlobalIlluminationDepth() == 6);
		x.SetGlobalIllumination(40, 240, -7); CHECK(x.GlobalIlluminationDepth() == -1);
		x.SetGlobalIllumination(0, 240, -1);
		x.RemoveLight(77);
		setenv("TMPDIR", dir1.c_str(), 1);
	}
	// ---- review fixes
	{
		// 2. shadow precision: the cell size asked for (2 by default), coarser only when the walls would need over 64 MB
		Frame small; small.hdr.Width = 1280; small.hdr.Height = 768;
		Frame huge; huge.hdr.Width = 20000; huge.hdr.Height = 20000;
		RunHeader rs, rh2; rs.rhFrame = &small; rh2.rhFrame = &huge; EDITDATA es, eh; RunObject os, oh;
		Extension xs(&rs, &os, &es), xh(&rh2, &oh, &eh);
		auto wallMB = [](int w, int h, int c) { return std::ceil((double)w / c) * std::ceil((double)h / c) * 2.0 / 1048576.0; };   // 1 byte per cell for each of two layer grids (the GPU map lives only on the card)
		CHECK(xs.lx->engine.grid().cell() == 2 && std::wcsstr(xs.MemoryReport(), L"2 px cells") != nullptr);
		const int ch = xh.lx->engine.grid().cell();
		CHECK(ch > 2 && wallMB(20000, 20000, ch) <= 64.0 && wallMB(20000, 20000, ch - 1) > 64.0);   // the finest that fits
		CHECK(std::wcsstr(xh.LastErrorMessage(), L"2 px requested") != nullptr && std::wcsstr(xh.DebugInformation(), L"") != nullptr);
		{ const std::wstring mu = xh.MemoryReport(); CHECK(mu.find(L"2 px requested") != std::wstring::npos && mu.find(L"Lumen memory: ") == 0); }
		{   // a 10,240 x 6,000 map: 2 px cells fit the budget (1 byte per wall cell), 1 px does not
			Frame fm; fm.hdr.Width = 10240; fm.hdr.Height = 6000; RunHeader rm; rm.rhFrame = &fm; EDITDATA em; RunObject om;
			g_props["Shadow precision (px)"] = L"1";
			Extension xm(&rm, &om, &em);
			CHECK(xm.lx->engine.grid().cell() == 2 && std::wcsstr(xm.LastErrorMessage(), L"1 px requested, 2 px used") != nullptr);
			g_props = kDefaultProps;
		}
		small.hdr.Width = 20000; small.hdr.Height = 20000; xs.LumenHandle();         // the frame is resized at run time
		CHECK(xs.lx->engine.grid().cell() == ch);
		// the property and the action
		g_props["Shadow precision (px)"] = L"1";
		{ Frame f1; RunHeader r1; r1.rhFrame = &f1; f1.hdr.Width = 640; f1.hdr.Height = 480; EDITDATA e1; RunObject o1;
		  Extension x1(&r1, &o1, &e1); CHECK(x1.lx->engine.grid().cell() == 1);
		  x1.AddShadowAtRectangle(100, 100, 3, 3, 0); x1.LumenHandle(); CHECK(x1.lx->engine.grid().solid(0, 102, 102));
		  x1.SetShadowPrecision(4); x1.LumenHandle();
		  CHECK(x1.lx->engine.grid().cell() == 4 && x1.lx->engine.grid().solid(0, 101 / 4, 101 / 4));   // rectangles stamped again
		  CHECK(std::wcsstr(x1.MemoryReport(), L"4 px cells") != nullptr); }
		g_props = kDefaultProps;

		setenv("TMPDIR", dir1.c_str(), 1);
	}
	{   // light amounts: conditions and expressions; the object's own shadow; the global illumination property
		Frame fl; RunHeader rl; rl.rhFrame = &fl; fl.hdr.Width = 800; fl.hdr.Height = 600; EDITDATA el; RunObject ol;
		Extension x(&rl, &ol, &el);
		x.SetAmbientBrightness(10);
		x.CreateLightAtPosition(1, 100, 200, 150, 100);
		x.AddShadowAtRectangle(200, 0, 16, 600, 0);                    // a wall: lit side | dark side
		RunObject guard = makeObj(0x20001, 150, 200, 32, 40, 16, 20), thief = makeObj(0x20002, 300, 200, 32, 40, 16, 20);
		x.Runtime.objects[guard.fixed] = &guard; x.Runtime.objects[thief.fixed] = &thief;
		x.AddShadowAtObject(&guard);                        // the guard casts shadows itself
		x.LumenHandle();
		CHECK(x.ObjectIsLit(guard.fixed, 30, 0) && !x.ObjectIsLit(thief.fixed, 30, 0));   // (its own shape does not shadow it)
		CHECK(x.ObjectIsLit(thief.fixed, 10, 0) && !x.ObjectIsLit(thief.fixed, 11, 0));   // in the shadows: the ambient 10
		CHECK(x.ObjectIsLitBy(guard.fixed, 1, 30, 1) && !x.ObjectIsLitBy(thief.fixed, 1, 1, 1));
		CHECK(x.PointIsLit(120, 200, 30) && !x.PointIsLit(150, 200, 30) /* inside the guard: a wall for points */ && !x.PointIsLit(300, 200, 11) && x.PointIsLitBy(1, 120, 200, 30) && !x.PointIsLitBy(1, 300, 200, 1));
		CHECK(std::fabs(x.LightAmountAtPosition(300, 200) - 10) < 0.5f && x.LightAmountAtPosition(120, 200) > 30 && x.LightAmountAtPositionFromLight(1, 300, 200) == 0);
		CHECK(x.LightAmountAtPositionFromLight(1, 120, 200) < x.LightAmountAtPosition(120, 200));   // (no ambient from one light)
		// where to check: an arm in the light counts with 2 (the most lit of its box's corners and middle)
		RunObject edge = makeObj(0x20003, 240, 260, 60, 20, 50, 10);   // box 190..250: hot spot and middle behind the wall, left corners in the light
		x.Runtime.objects[edge.fixed] = &edge;
		CHECK(!x.ObjectIsLit(edge.fixed, 15, 0) && !x.ObjectIsLit(edge.fixed, 15, 1) && x.ObjectIsLit(edge.fixed, 15, 2));
		CHECK(!x.ObjectIsLit(0x7777, 0, 0));                       // no such object
		// the same by fixed value, as numbers (per instance with Fixed( in an object's action)
		CHECK(x.LightAmountAtObject(guard.fixed, 0) > 30 && std::fabs(x.LightAmountAtObject(thief.fixed, 0) - 10) < 0.5f);
		CHECK(x.LightAmountAtObject(edge.fixed, 0) < 15 && x.LightAmountAtObject(edge.fixed, 2) > 15);
		CHECK(x.LightAmountAtObjectFromLight(1, guard.fixed, 0) > 20 && x.LightAmountAtObjectFromLight(1, thief.fixed, 1) == 0);
		CHECK(x.LightAmountAtObject(0x7777, 0) == -1 && x.LightAmountAtObjectFromLight(1, 0x7777, 0) == -1);   // no such object
		// bounced light from the graphics card: copied back when a level was asked for, also in a frame with nothing drawn
		{
			if (!x.lx->gfx) x.lx->gfx = new LumenGfx();
			auto fake = std::make_unique<FakeGpu>(); FakeGpu* fg = fake.get(); x.lx->gfx->gpu = std::move(fake);
			x.lx->engine.setGpuMode(true);
			const float before = x.LightAmountAtPosition(300, 200);              // (asks: the next Display gets the grids)
			lumenSyncGpuGrids(*x.lx);                                   // (what LumenDisplay does each frame)
			CHECK(fg->refreshes == 1);
			CHECK(x.LightAmountAtPosition(300, 200) > before + 30);             // the bounced light counts now
			lumenSyncGpuGrids(*x.lx); lumenSyncGpuGrids(*x.lx);         // (asked once more above: one more copy, then none)
			CHECK(fg->refreshes == 2);
			x.lx->gfx->gpu.reset(); x.lx->engine.setGpuMode(false);
		}
		// the property: global illumination on at strength 80, reach 512, depth 0 (the action changes them later)
		g_props["Global illumination (DX11)"] = L"1";
		{ Frame fg; RunHeader rg; rg.rhFrame = &fg; EDITDATA eg; RunObject og; Extension xg(&rg, &og, &eg);
		  CHECK(std::fabs(xg.GlobalIllumination() - 80) < 0.01f && xg.GlobalIlluminationReach() == 512 && xg.GlobalIlluminationDepth() == 0);
		  xg.SetGlobalIllumination(30, 200, -1);
		  CHECK(std::fabs(xg.GlobalIllumination() - 30) < 0.01f && xg.GlobalIlluminationReach() == 200 && xg.GlobalIlluminationDepth() == -1); }
		g_props = kDefaultProps;
		{ Frame fg; RunHeader rg; rg.rhFrame = &fg; EDITDATA eg; RunObject og; Extension xg(&rg, &og, &eg); CHECK(xg.GlobalIllumination() == 0); }
		g_props["Light image memory limit (MB)"] = L"8";
		{ Frame fg; RunHeader rg; rg.rhFrame = &fg; EDITDATA eg; RunObject og; Extension xg(&rg, &og, &eg); CHECK(xg.lx->imageCacheLimit == ((std::size_t)8 << 20)); }
		g_props = kDefaultProps;
		CHECK(g_unknownProps == 0);
	}
	{   // breadcrumb log written for diagnosing hard crashes
		std::string all = slurp(dir1 + "/Lumen-debug.log");
		CHECK(all.find("init: begin") != std::string::npos && all.find("alpha lock: written") != std::string::npos && all.find("display: draw done") != std::string::npos);
		CHECK(std::count(all.begin(), all.end(), '\n') <= 80);
	}
	CHECK(DarkEdif::g_negViolations == 0);                     // negative rect origins are always passed with allowNeg
	std::printf("%d checks, %d failed\n", g_checks, g_fail);
	return g_fail ? 1 : 0;
}

#include "../core/lumen.hpp"
#include "../core/lumen_mask.hpp"
#include "bloom_reference.hpp"
#include <array>
#include <cstring>
#include <functional>
#include <chrono>
#include <vector>
#include <memory>
#include <cstdio>
#include <cmath>
#include <limits>
#include <cstdlib>
using namespace lumen;

static int g_checks = 0, g_fail = 0;
#define CHECK(c) do { ++g_checks; if (!(c)) { ++g_fail; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static Light mk(int id, float x, float y, float r, int layer = 0, float b = 1) {
	Light l; l.id = id; l.x = x; l.y = y; l.radius = r; l.layer = layer; l.brightness = b; return l;
}
static const View V{ 0, 0, 400, 400 };

static Engine::Settings S(int div = 2) { Engine::Settings s; s.divisor = div; s.cell = 8; return s; }
// The lightmap pixel at frame point (x, y) as the graphics card shades it (gpuReferencePixel: the shader's maths): ARGB,
// alpha = how much the overlay covers, rgb = its colour.
static std::uint32_t pixelAt(Engine& e, float x, float y) {
	GpuFrame f; e.gpuFrame(f);
	return gpuReferencePixel(f, (int)std::floor((x - f.originX) / f.pixel), (int)std::floor((y - f.originY) / f.pixel));
}

static void test_grid_counting() {
	ObstacleGrid g(100, 100, 8);
	g.addRect(0, { 0, 0, 16, 16 });
	g.addRect(0, { 8, 8, 24, 24 });
	CHECK(g.solid(0, 0, 0) && g.solid(0, 1, 1) && g.solid(0, 2, 2));
	g.removeRect(0, { 0, 0, 16, 16 });
	CHECK(!g.solid(0, 0, 0));
	CHECK(g.solid(0, 1, 1));            // still covered by the second rect
	CHECK(g.solid(0, 2, 2));
	g.removeRect(0, { 8, 8, 24, 24 });
	CHECK(!g.solid(0, 1, 1));
	CHECK(!g.solid(1, 0, 0));           // other layer
	CHECK(!g.solid(0, -1, 0) && !g.solid(0, 999, 0));
	g.addRect(0, { 95, 95, 500, 500 }); // clipped to frame, must not crash
	CHECK(g.solid(0, 12, 12));
	CHECK(g.takeDirty().size() >= 5);
	CHECK(g.takeDirty().empty());
}

// Wall cells count overlapping obstacles in one byte: saturating at 255 instead of wrapping to 0 (see ObstacleGrid::Count).
static void test_grid_count_saturates() {
	ObstacleGrid g(100, 100, 2);
	for (int i = 0; i < 300; ++i) g.addRect(0, IRect{ 10, 10, 12, 12 });
	CHECK(g.solid(0, 5, 5) && g.layerData(0)[5 * g.cellsWide() + 5] == 255);   // stuck at 255, never wrapped to empty
	for (int i = 0; i < 254; ++i) g.removeRect(0, IRect{ 10, 10, 12, 12 });
	CHECK(g.solid(0, 5, 5));
	g.removeRect(0, IRect{ 10, 10, 12, 12 });
	CHECK(!g.solid(0, 5, 5));                                 // the documented edge case: empty after 255 removals, not 300
	CHECK(g.bytes() == (size_t)g.cellsWide() * g.cellsHigh());   // one byte per cell
}

static void test_open_light() {
	Engine e(400, 400, S());
	e.setLight(mk(1, 200, 200, 100));
	CHECK(e.render(V));
	CHECK(e.darknessAtWorld(200, 200) <= 12);                // centre (cell centre is ~1px off the light)
	CHECK(e.darknessAtWorld(200, 150) > e.darknessAtWorld(200, 200));
	CHECK(e.darknessAtWorld(200, 150) < 255);
	CHECK(e.darknessAtWorld(200, 330) == 255);               // outside radius = full darkness
	CHECK(e.darknessAtWorld(10, 10) == 255);
	CHECK(std::abs(e.darknessAtWorld(149, 200) - e.darknessAtWorld(251, 200)) <= 2); // symmetric
	CHECK(e.stats().lightsVisible == 1 && e.stats().lightsRecomputed == 1);
}

static void test_ambient() {
	Engine e(400, 400, S());
	e.setAmbient(0.5f);
	e.render(V);
	CHECK(e.darknessAtWorld(10, 10) >= 126 && e.darknessAtWorld(10, 10) <= 129);
	e.setLight(mk(1, 200, 200, 100));
	e.render(V);
	CHECK(e.darknessAtWorld(200, 200) == 0);                 // ambient + light clamp
	CHECK(e.darknessAtWorld(10, 10) >= 126 && e.darknessAtWorld(10, 10) <= 129);
}

static void test_shadow() {
	Engine e(400, 400, S());
	e.addObstacle(0, { 240, 100, 256, 300 });                // wall right of the light
	e.setLight(mk(1, 200, 200, 150));
	e.render(V);
	CHECK(e.darknessAtWorld(230, 200) < 160);                // in front of wall: lit
	CHECK(e.darknessAtWorld(300, 200) == 255);               // behind wall: shadow
	CHECK(e.darknessAtWorld(300, 130) == 255);               // behind wall, off-axis
	CHECK(e.darknessAtWorld(200, 150) < 200);                // unaffected direction
	CHECK(e.darknessAtWorld(100, 200) < 255);                // opposite side lit
	// No-wall reference is lit at the same spot
	Engine f(400, 400, S());
	f.setLight(mk(1, 200, 200, 150));
	f.render(V);
	CHECK(f.darknessAtWorld(300, 200) < 255);
	CHECK(e.stats().raysCast > 0 && f.stats().raysCast == 0); // no-obstacle fast path
}

static void test_layers() {
	Engine e(400, 400, S());
	e.addObstacle(2, { 240, 100, 256, 300 });
	e.setLight(mk(1, 200, 200, 150, 1));
	e.render(V);
	CHECK(e.darknessAtWorld(300, 200) < 255);                // layer 2 wall ignored by layer 1 light
	Engine g(400, 400, S());
	g.addObstacle(2, { 240, 100, 256, 300 });
	g.setLight(mk(1, 200, 200, 150, 2));
	g.render(V);
	CHECK(g.darknessAtWorld(300, 200) == 255);               // same layer blocks
}

static void test_light_inside_caster() {
	Engine e(400, 400, S());
	e.addObstacle(0, { 190, 190, 210, 210 });                // light sits inside a shadow caster of its layer
	e.setLight(mk(1, 200, 200, 100));
	e.render(V);
	CHECK(e.darknessAtWorld(260, 200) == 255 && e.darknessAtWorld(200, 200) == 255);   // covered: no light at all
	CHECK(e.stats().lightsVisible == 0 && e.lightLevel(260, 200, -1, 0) == 0);
	e.setLight(mk(1, 230, 200, 100)); e.render(V);
	CHECK(e.darknessAtWorld(260, 200) < 255);                // out of it: lit again
}

// An object walking into a wall must not shine through it (rays leave the light's start cell, and its own object, only).
static void test_light_against_wall() {
	{   // a backdrop wall at y 160..184; the light's center 1 pixel into it
		Engine e(400, 400, S(2));
		std::vector<std::pair<int, int>> cells;
		for (int cx = 100 / 8; cx < 300 / 8; ++cx) for (int cy = 160 / 8; cy < 184 / 8; ++cy) cells.push_back({ cx, cy });
		e.addBackdropCells(cells, IRect{ 100, 160, 300, 184 });
		e.setLight(mk(1, 200, 183, 120));
		e.render(V);
		CHECK(e.darknessAtWorld(200, 230) < 255);           // lights its side
		CHECK(e.darknessAtWorld(200, 130) == 255);          // not the other side
		CHECK(e.lightLevel(200, 130, -1, 0) == 0);
		// deep inside it: no light at all, not even the glow its depth into walls lit around it
		Light deep = mk(1, 200, 172, 120); deep.edge = 5; e.setLight(deep);
		CHECK(e.render(V));
		CHECK(e.stats().lightsVisible == 0 && e.darknessAtWorld(200, 172) == 255 && e.darknessAtWorld(200, 230) == 255);
		// with backdrops 40 high: a light higher than them shines over them; one as high is still covered
		e.setBackdropHeight(40); deep.height = 60; e.setLight(deep); e.render(V);
		CHECK(e.stats().lightsVisible == 1 && e.darknessAtWorld(200, 230) < 255);
		deep.height = 40; e.setLight(deep); e.render(V);
		CHECK(e.stats().lightsVisible == 0);
	}
	{   // a light at a wall's face, in its first cell (whole pixel positions, shadow precision 1 to 8): it lights its whole
		// side, above and below (only the rays leaving sideways first got out: one quarter lit, blinking as it moved)
		for (int cell : { 1, 4, 8 }) {
			Engine::Settings st = S(2); st.cell = cell;
			Engine e(800, 600, st);
			std::vector<std::pair<int, int>> cells;
			for (int cy = 200 / cell; cy < 600 / cell; ++cy) for (int cx = 400 / cell; cx < 480 / cell; ++cx) cells.push_back({ cx, cy });
			e.addBackdropCells(cells, IRect{ 400, 200, 480, 600 }, true);
			for (float lx : { 398.0f, 399.0f, 400.0f }) {
				e.setLight(mk(1, lx, 300, 500)); e.render(View{ 0, 0, 800, 600 });
				CHECK(e.darknessAtWorld(250, 150) < 255 && e.darknessAtWorld(250, 450) < 255);   // up-left and down-left
				CHECK(std::abs(e.darknessAtWorld(250, 150) - e.darknessAtWorld(250, 450)) <= 3);
				CHECK(e.darknessAtWorld(600, 300) == 255);                                      // not through the wall
			}
		}
	}
	{   // attached to its own shadow caster, pushed against a wall on the same Lumen layer
		Engine e(400, 400, S(2));
		e.addObstacle(0, { 100, 140, 300, 184 });
		e.addCaster(9, 0); e.updateCastersRects([](long, IRect& r) { r = { 190, 184, 210, 204 }; return true; });
		e.setLight(mk(1, 0, 0, 120)); e.attach(1, 9, 0, 0, true);
		e.updateAttachments([](long, float& x, float& y) { x = 200; y = 194; return true; });
		e.render(V);
		CHECK(e.darknessAtWorld(240, 194) < 255);           // out of its own object
		CHECK(e.darknessAtWorld(200, 120) == 255);          // not through the wall
	}
}

// Heights (z-axis): a light above a crate casts a short shadow (from the crate's far side to where the line over its top
// reaches the floor) and the wall behind keeps its full shadow; without heights nothing changes.
static void test_two_short_shadows() {
	// Two parts of a low object (or two objects) one behind the other, the second past the first one's shadow: each casts
	// its shadow (one shadow per ray tore a wizard's shadow: past his staff's shadow his body cast none on those rays).
	for (int gpu = 0; gpu < 2; ++gpu) {
		Engine::Settings s = S(2); s.cell = 2;
		Engine e(800, 400, s);
		auto m = std::make_shared<PixelMask>(); m->w = 10; m->h = 40; m->opaque.assign(400, 1);
		e.addCaster(5, 0); e.addCaster(6, 0); e.setObjectHeight(5, 20); e.setObjectHeight(6, 20);
		e.updateCasters([&](long o, CasterInfo& ci) {
			ci.rect = o == 5 ? IRect{ 150, 180, 160, 220 } : IRect{ 250, 180, 260, 220 }; ci.mask = m; ci.shapeKey = 1; return true; });
		Light l = mk(1, 100, 200, 600); l.height = 50; l.edge = 0; l.falloff = 0.1f; e.setLight(l);
 e.setGpuRays(gpu != 0); e.render(View{ 0, 0, 800, 400 });
		GpuFrame f; e.gpuFrame(f);
		std::vector<float> hits, sh;
		if (gpu) {   // the card's rays: the reference ray pass
			GpuLight& L = f.lights[0]; hits.resize(L.rays); sh.resize((size_t)L.rays * kShortFloats);
			for (int k = 0; k < L.rays; ++k) hits[k] = gpuReferenceRay(f, L, k, &sh[(size_t)k * kShortFloats]);
			L.hits = hits.data(); L.shortHits = sh.data();
		}
		auto cov = [&](float wx) { return (int)(gpuReferencePixel(f, (int)((wx - f.originX) / f.pixel), (int)((200 - f.originY) / f.pixel)) >> 24); };
		// first object: exit 60 from the light, its shadow to 100 (x 200); the second from x 250, exit 160, shadow to 267 (x 367)
		const int open = cov(140), first = cov(180), between = cov(230), second = cov(300), past = cov(400);
		CHECK(first > open + 20);                                  // the first one's shadow
		CHECK(std::abs(between - open) < 15);                      // lit between them
		CHECK(second > open + 20);                                 // the second one's shadow too (was lit)
		CHECK(past < second - 20);                                 // and lit again past it
	}
}

static void test_short_shadow_gaps() {
	// A low sprite with gaps in it right next to a light (its parts each cast a shadow a quarter of their way long, so on
	// one ray they made more shadows than are kept): its shadow past it stays (it was left out, and the wizard's shadow
	// jumped as he walked over a light).
	for (int gpu = 0; gpu < 2; ++gpu) {
		Engine::Settings s = S(2); s.cell = 2;
		Engine e(400, 400, s);
		auto m = std::make_shared<PixelMask>(); m->w = 36; m->h = 20; m->opaque.assign(36 * 20, 0);
		for (int y = 0; y < 20; ++y) for (int x = 0; x < 36; ++x) if (x % 10 < 4) m->opaque[y * 36 + x] = 1;   // 4 bands, gaps of 6
		e.addCaster(5, 0); e.setObjectHeight(5, 1);
		e.updateCasters([&](long, CasterInfo& ci) { ci.rect = IRect{ 104, 190, 140, 210 }; ci.mask = m; ci.shapeKey = 1; return true; });
		Light l = mk(1, 100, 200, 300); l.height = 5; l.edge = 0; l.falloff = 0.1f; e.setLight(l);
 e.setGpuRays(gpu != 0); e.render(View{ 0, 0, 400, 400 });
		GpuFrame f; e.gpuFrame(f);
		std::vector<float> hits, sh;
		if (gpu) {
			GpuLight& L = f.lights[0]; hits.resize(L.rays); sh.resize((size_t)L.rays * kShortFloats);
			for (int k = 0; k < L.rays; ++k) hits[k] = gpuReferenceRay(f, L, k, &sh[(size_t)k * kShortFloats]);
			L.hits = hits.data(); L.shortHits = sh.data();
		}
		auto cov = [&](float wx) { return (int)(gpuReferencePixel(f, (int)((wx - f.originX) / f.pixel), (int)((200 - f.originY) / f.pixel)) >> 24); };
		// the last band leaves at 38 from the light: its shadow to 47.5 (x 147.5)
		const int open = cov(90), past = cov(144), beyond = cov(160);
		CHECK(past > open + 20);                                   // the shadow seen past the sprite (was lit)
		CHECK(std::abs(beyond - open) < 15);                       // and lit past its end
	}
}

static void test_short_shadow_on_top() {
	// A point on top of a short object: its other parts (as high) cast no shadow on it (a staff's shadow lay across a
	// wizard's body as a streak); a taller short object close by towards the light does.
	for (int gpu = 0; gpu < 2; ++gpu) {
		for (int scene = 0; scene < 2; ++scene) {
			Engine::Settings s = S(2); s.cell = 2;
			Engine e(400, 400, s);
			auto m = std::make_shared<PixelMask>(); m->w = 40; m->h = 20; m->opaque.assign(40 * 20, 0);
			for (int y = 0; y < 20; ++y) for (int x = 0; x < 40; ++x) if (x < 4 || x >= 10) m->opaque[y * 40 + x] = 1;   // a staff, a gap, a body
			if (scene == 0) { e.addCaster(5, 0); e.setObjectHeight(5, 1); }
			else { e.addCaster(6, 0); e.setObjectHeight(6, 2); e.addCaster(7, 0); e.setObjectHeight(7, 1); }
			e.updateCasters([&](long o, CasterInfo& ci) {
				if (o == 5) { ci.rect = IRect{ 120, 190, 160, 210 }; ci.mask = m; }
				else if (o == 6) { ci.rect = IRect{ 200, 190, 208, 210 }; ci.mask = nullptr; }   // a crate 2 high
				else { ci.rect = IRect{ 210, 190, 236, 210 }; ci.mask = nullptr; }            // a box 1 high beyond it
				ci.shapeKey = (std::uint64_t)o; return true; });
			Light l = mk(1, 100, 200, 300); l.height = scene == 0 ? 5.0f : 10.0f; l.edge = 0; l.falloff = 0.1f; e.setLight(l);
 e.setGpuRays(gpu != 0); e.render(View{ 0, 0, 400, 400 });
			GpuFrame f; e.gpuFrame(f);
			std::vector<float> hits, sh;
			if (gpu) {
				GpuLight& L = f.lights[0]; hits.resize(L.rays); sh.resize((size_t)L.rays * kShortFloats);
				for (int k = 0; k < L.rays; ++k) hits[k] = gpuReferenceRay(f, L, k, &sh[(size_t)k * kShortFloats]);
				L.hits = hits.data(); L.shortHits = sh.data();
			}
			auto cov = [&](float wx) { return (int)(gpuReferencePixel(f, (int)((wx - f.originX) / f.pixel), (int)((200 - f.originY) / f.pixel)) >> 24); };
			const int open = cov(110);
			if (scene == 0) {
				CHECK(cov(127) > open + 20);                       // the floor in the gap: the staff's shadow (24 to 30 from the light)
				CHECK(std::abs(cov(140) - open) < 15);             // the body's top: lit (the staff's shadow lay over it)
			} else {
				// the crate leaves at 108: on the box (1 high) its shadow reaches 108 * (10 - 1) / (10 - 2) = 121.5 from the light
				CHECK(cov(215) > open + 20);
				CHECK(std::abs(cov(229) - open) < 15);
			}
		}
	}
}

static void test_heights() {
	const IRect crate{ 200, 180, 240, 220 };              // ends 140 px from the light; 50 high under a light 100 high:
	auto build = [&](Engine& e, float lightH, float crateH) {   // its shadow ends 140 * 100 / (100 - 50) = 280 px away (x 380)
		e.addObstacle(0, { 600, 0, 616, 600 });             // a full height wall
		e.addCaster(5, 0); e.setObjectHeight(5, crateH);
		e.updateCastersRects([&](long, IRect& r) { r = crate; return true; });
		Light l = mk(1, 100, 200, 800); l.height = lightH; e.setLight(l);
		e.render(V);
	};
	auto lit = [](Engine& e, float x) { return e.lightLevel(x, 200, 1, 0); };
	{
		Engine e(1200, 600, S(2)); build(e, 100, 50);
		CHECK(lit(e, 160) > 0.5f && lit(e, 220) > 0.3f);   // before the crate, and its top
		CHECK(lit(e, 260) < 0.02f && lit(e, 370) < 0.02f);  // its shadow
		CHECK(lit(e, 390) > 0.2f && lit(e, 590) > 0.05f);   // past it: lit again up to the wall
		CHECK(lit(e, 650) == 0);                             // the wall's shadow stays
		CHECK(e.darknessAtWorld(300, 200) == 255 && e.darknessAtWorld(390, 200) < 255);   // the processor's lightmap agrees
		CHECK(e.objectHeight(5) == 50 && e.grid().layerCount() == 2);
		// a lower light: a longer shadow (140 * 80 / 30 = 373: x 473)
		e.setLightHeight(1, 80); e.render(V);
		CHECK(lit(e, 460) < 0.02f && lit(e, 490) > 0.1f && e.darknessAtWorld(460, 200) == 255);
		// changing the height moves it to another grid layer and frees the old one
		e.setObjectHeight(5, 60); e.updateCastersRects([&](long, IRect& r) { r = crate; return true; }); e.render(V);
		CHECK(e.grid().layerCount() == 2 && lit(e, 390) < 0.02f);   // 140 * 80 / 20 = 560
		// full height again: a full shadow
		e.setObjectHeight(5, 0); e.updateCastersRects([&](long, IRect& r) { r = crate; return true; }); e.render(V);
		CHECK(e.grid().layerCount() == 1 && lit(e, 590) == 0 && e.darknessAtWorld(590, 200) == 255);
	}
	{ Engine e(1200, 600, S(2)); build(e, 0, 50); CHECK(lit(e, 390) == 0 && lit(e, 160) > 0.5f); }     // no light height: full
	{ Engine e(1200, 600, S(2)); build(e, 40, 50); CHECK(lit(e, 390) == 0); }                         // as tall as the light, or more: full
	{   // a light above the crate: the crate's top is lit, and the floor around it is shadowed in a ring (its edge, 20 px
		// away, hides the floor up to 20 * 100 / 50 = 40 px away), as from a light beside it: no jump at its edge
		Engine e(1200, 600, S(2)); build(e, 100, 50); e.setPosition(1, 220, 200); e.render(V);
		CHECK(lit(e, 230) > 0.3f && lit(e, 250) < 0.02f && lit(e, 300) > 0.3f && lit(e, 190) < 0.02f && lit(e, 120) > 0.3f);
		e.setPosition(1, 238, 200); e.render(V); const float in = lit(e, 180);   // just inside its right edge, and just outside:
		e.setPosition(1, 242, 200); e.render(V); const float out = lit(e, 180);  // the same shadow behind it
		CHECK(in < 0.02f && out < 0.02f && lit(e, 300) > 0.3f);
	}
	{   // short backdrops: a backdrop wall 50 high under the light, then the full wall
		Engine e(1200, 600, S(2));
		std::vector<std::pair<int, int>> cells;
		for (int cx = 200 / 8; cx < 240 / 8; ++cx) for (int cy = 0; cy < 600 / 8; ++cy) cells.push_back({ cx, cy });
		e.addBackdropCells(cells, IRect{ 200, 0, 240, 600 });
		Light l = mk(1, 100, 200, 800); l.height = 100; e.setLight(l);
		e.render(V);
		CHECK(lit(e, 390) == 0);                             // full height backdrops by default
		e.setBackdropHeight(50); e.render(V);
		CHECK(e.backdropHeight() == 50 && lit(e, 300) < 0.02f && lit(e, 390) > 0.2f);
	}
	{   // the graphics card's rays (gpuReferenceRay over the short map) match the processor's, short shadows too
		Engine cpu(1200, 600, S(2)), gpu(1200, 600, S(2));
 gpu.setGpuRays(true);
		build(cpu, 100, 50); build(gpu, 100, 50);
		GpuFrame fc, fg; cpu.gpuFrame(fc); gpu.gpuFrame(fg);
		CHECK(fc.heights && fg.heights && fg.fillShort && fc.lights.size() == 1 && fg.lights.size() == 1);
		if (fc.lights.size() != 1 || fg.lights.size() != 1) return;
		const GpuLight &Lc = fc.lights[0], &Lg = fg.lights[0];
		CHECK(Lc.shortHits != nullptr && Lg.height == 100);
		if (!Lc.shortHits) return;
		std::vector<float> hits((size_t)Lg.rays), shorts((size_t)Lg.rays * kShortFloats);
		int differ = 0, withShort = 0;
		for (int k = 0; k < Lg.rays; ++k) {
			hits[(size_t)k] = gpuReferenceRay(fg, Lg, k, &shorts[(size_t)k * kShortFloats]);
			auto near = [](float a, float b) { return std::fabs(a - b) <= 1e-3f * std::max(1.0f, b); };
			bool same = near(hits[(size_t)k], Lc.hits[k]);
			for (int q = 0; q < kShortFloats; ++q) same = same && near(shorts[(size_t)k * kShortFloats + q], Lc.shortHits[(size_t)k * kShortFloats + q]);
			if (!same) ++differ;
			if (shorts[(size_t)k * kShortFloats] < 1e29f) ++withShort;
		}
		CHECK(differ == 0 && withShort > 0);
		GpuFrame shade = fg;
		shade.lights[0].hits = hits.data(); shade.lights[0].shortHits = shorts.data();
		int worst = 0;
		for (int j = 0; j < shade.height; ++j)
			for (int i = 0; i < shade.width; ++i)
				worst = std::max(worst, std::abs((int)(gpuReferencePixel(shade, i, j) >> 24) - (int)(gpuReferencePixel(fc, i, j) >> 24)));
		CHECK(worst <= 1);
		// the shader's shading shows the short shadow where the processor's lightmap has it
		Engine p(1200, 600, S(2)); build(p, 100, 50);
		const int px = (int)((300 - fc.originX) / fc.pixel), py = (int)((200 - fc.originY) / fc.pixel);
		CHECK(p.darknessAtWorld(300, 200) == 255 && (gpuReferencePixel(fc, px, py) >> 24) >= 250);
	}
	{   // a diamond (staircase edges): a ray along an edge leaves it at a notch and enters again; that is the same object, so
		// no ray's shadow is much shorter than its neighbours' (that showed as bright streaks through the shadow)
		Engine::Settings s2 = S(2); s2.cell = 2;
		Engine e(1200, 800, s2);
		auto m = std::make_shared<PixelMask>(); m->w = 32; m->h = 32; m->opaque.assign(1024, 0);
		for (int y = 0; y < 32; ++y) for (int x = 0; x < 32; ++x) if (std::fabs(x - 15.5f) + std::fabs(y - 15.5f) < 16) m->opaque[(size_t)y * 32 + x] = 1;
		e.addCaster(5, 0); e.setObjectHeight(5, 32);
		e.updateCasters([&](long, CasterInfo& ci) { ci.rect = { 460, 380, 492, 412 }; ci.mask = m; ci.shapeKey = 1; return true; });
		Light l = mk(1, 540, 400, 500); l.height = 60; e.setLight(l);
 e.render(View{ 0, 0, 1200, 800 });
		GpuFrame f; e.gpuFrame(f);
		CHECK(f.lights.size() == 1 && f.lights[0].shortHits);
		if (f.lights.size() == 1 && f.lights[0].shortHits) {
			const GpuLight& L = f.lights[0];
			int streaks = 0, shadowed = 0;
			for (int k = 0; k < L.rays; ++k) {
				const float* a = &L.shortHits[((k + L.rays - 1) % L.rays) * kShortFloats]; const float* b = &L.shortHits[k * kShortFloats]; const float* c = &L.shortHits[((k + 1) % L.rays) * kShortFloats];
				if (b[0] >= 1e29f) continue;
				++shadowed;
				if (a[0] < 1e29f && c[0] < 1e29f && b[1] < std::min(a[1], c[1]) - 20) ++streaks;   // far shorter than both neighbours
			}
			CHECK(shadowed > 20 && streaks == 0);
		}
	}
	{   // a light on a cell's edge inside a short object: rays that leave it at once (at -0) cast no shadow (a fade of -0
		// made them shadow everything past them: a square of shadow beside the light)
		Engine::Settings s1 = S(1); s1.cell = 1;
		auto m = std::make_shared<PixelMask>(); m->w = 32; m->h = 32; m->opaque.assign(1024, 0);
		for (int y = 0; y < 32; ++y) for (int x = 0; x < 32; ++x) if (std::fabs(x - 15.5f) + std::fabs(y - 15.5f) < 16) m->opaque[(size_t)y * 32 + x] = 1;
		// (a light just above the object, 33 over 32, stretches its shadow 33 times: a cell's step in its outline moves the
		// shadow's end by up to 33 px; compared with the geometry at 40, where that is 5 px)
		int bad = 0, dark = 0;
		for (float H : { 33.0f, 40.0f })
		for (int lx = 478; lx < 494; lx += 3)
			for (int ly = 384; ly < 400; ly += 1) {
				Engine e(800, 600, s1); e.addCaster(5, 0); e.setObjectHeight(5, 32);
				e.updateCasters([&](long, CasterInfo& ci) { ci.rect = { 460, 380, 492, 412 }; ci.mask = m; ci.shapeKey = 1; return true; });
				Light l = mk(1, (float)lx, (float)ly, 160); l.height = H; e.setLight(l);
 e.setGpuRays(true); e.render(View{ 0, 0, 800, 600 });
				GpuFrame f; e.gpuFrame(f);
				const GpuLight& L = f.lights[0];
				for (int k = 0; k < L.rays; ++k) { float sh[kShortFloats]; gpuReferenceRay(f, L, k, sh); if (sh[0] < 1e29f && !(sh[1] > sh[0])) ++bad; }
				// against the geometry itself: the line from the light down to a floor point passes over the diamond (32 high) or
				// not; points near a shadow's edge (it differs a little way to either side) are left out
				auto inDiamond = [](float x, float y) { return std::fabs(x - 476) + std::fabs(y - 396) < 16; };
				auto litTrue = [&](float px, float py) {
					const float D = std::hypot(px - lx, py - ly);
					for (float d = 0; d < D; d += 0.25f) {
						const float x = lx + (px - lx) * d / D, y = ly + (py - ly) * d / D;
						if (inDiamond(x, y) && H * (1 - d / D) <= 32) return false;
					}
					return true;
				};
				for (int a = 0; a < 16 && H == 40; ++a) {
					const float ang = a * 0.3927f, px = lx + 100 * std::cos(ang), py = ly + 100 * std::sin(ang);
					const bool want = litTrue(px, py);
					if (want != litTrue(px + 6, py) || want != litTrue(px, py + 6) || want != litTrue(px - 6, py) || want != litTrue(px, py - 6)) continue;
					if ((e.lightLevel(px, py, 1, 0) > 0.1f) != want) ++dark;
				}
			}
		CHECK(bad == 0 && dark == 0);
		if (bad || dark) std::printf("light on a cell edge: %d bad rays, %d dark spots\n", bad, dark);
		CHECK(shortShadowVis(-0.0f, -0.0f, 50, 2) == 1 && shortShadowVis(0, 0, 50, 2) == 1);
	}
	{   // nothing about heights reaches the graphics card when none are used
		Engine e(1200, 600, S(2)); build(e, 100, 0);
		GpuFrame f; e.gpuFrame(f);
		CHECK(!f.heights && !f.fillShort && f.lights.size() == 1 && f.lights[0].shortHits == nullptr);
	}
}

static void test_culling_and_cache() {
	Engine e(2000, 2000, S());
	e.setLight(mk(1, 200, 200, 100));
	e.setLight(mk(2, 1500, 1500, 100));                      // far outside the view
	CHECK(e.render(V));
	CHECK(e.stats().lightsTotal == 2 && e.stats().lightsVisible == 1 && e.stats().lightsRecomputed == 1);
	CHECK(!e.render(V));                                     // nothing changed
	CHECK(e.stats().lightsRecomputed == 0);
	// sub-cell camera move: same lightmap window, no work
	View v1 = V; v1.camX = 1;
	CHECK(!e.render(v1));
	CHECK(e.stats().lightsRecomputed == 0 && e.originPxX() <= -32);   // margin on the left too
	// whole-cell scroll: the lightmap window moves but the light's rays are NOT recast
	View v2 = V; v2.camX = 20;
	CHECK(e.render(v2));
	CHECK(e.stats().lightsRecomputed == 0);
	CHECK(e.darknessAtWorld(200, 200) <= 12);
	// scroll the far light into view: only it is computed
	View v3{ 1400, 1400, 400, 400 };
	CHECK(e.render(v3));
	CHECK(e.stats().lightsVisible == 1 && e.stats().lightsRecomputed == 1);
	CHECK(e.darknessAtWorld(1500, 1500) <= 12);
	CHECK(e.darknessAtWorld(200, 200) == 255);
}

static void test_selective_invalidation() {
	Engine e(2000, 400, S());
	e.setLight(mk(1, 200, 200, 100));
	e.setLight(mk(2, 900, 200, 100));
	View wide{ 0, 0, 1200, 400 };
	e.render(wide);
	CHECK(e.stats().lightsRecomputed == 2);
	e.addObstacle(0, { 240, 150, 256, 250 });                // touches light 1 only
	CHECK(e.render(wide));
	CHECK(e.stats().lightsRecomputed == 1);
	CHECK(e.darknessAtWorld(300, 200) == 255);
	e.addObstacle(1, { 240, 150, 256, 250 });                // other layer: no light uses it
	CHECK(!e.render(wide));
	CHECK(e.stats().lightsRecomputed == 0);
}

static void test_upsert_and_limits() {
	Engine::Settings s = S(); s.maxLights = 2;
	Engine e(400, 400, s);
	CHECK(e.setLight(mk(1, 100, 100, 50)));
	CHECK(e.setLight(mk(2, 200, 100, 50)));
	CHECK(!e.setLight(mk(3, 300, 100, 50)));                 // limit
	CHECK(e.setLight(mk(2, 210, 100, 50)));                  // update existing is fine
	e.render(V);
	CHECK(!e.render(V));
	e.setLight(mk(2, 210, 100, 50));                         // identical -> no work
	CHECK(!e.render(V) && e.stats().lightsRecomputed == 0);
	CHECK(e.setBrightness(2, 0.5f));
	CHECK(e.render(V) && e.stats().lightsRecomputed == 1);
	CHECK(e.setEnabled(1, false));
	e.render(V);
	CHECK(e.darknessAtWorld(100, 100) == 255);
	CHECK(e.setEnabled(1, true));
	e.render(V);
	CHECK(e.darknessAtWorld(100, 100) <= 20);
	CHECK(e.removeLight(1) && !e.removeLight(1) && e.lightCount() == 1);
	e.render(V);
	CHECK(e.darknessAtWorld(100, 100) == 255);
	CHECK(!e.setRadius(99, 10));                             // unknown id
	e.clearLights();
	CHECK(e.lightCount() == 0);
	{   // graphics card: lights on screen past the ones it draws are not prepared either
		Engine g(400, 400, S());
		for (int k = 0; k < kGpuMaxLights + 50; ++k) g.setLight(mk(k, 50.0f + k % 300, 50.0f + k / 300 * 20, 20));
		g.render(V);
		GpuFrame f; g.gpuFrame(f);
		CHECK(g.stats().lightsVisible == kGpuMaxLights + 50 && g.stats().lightsRecomputed == kGpuMaxLights && (int)f.lights.size() == kGpuMaxLights);
	}
}

static void test_brightness_sum_clamps() {
	Engine e(400, 400, S());
	for (int i = 0; i < 5; ++i) e.setLight(mk(i, 200, 200, 100, 0, 1));
	e.render(V);
	CHECK(e.darknessAtWorld(200, 200) == 0);                 // no overflow, clamps to full light
	CHECK(e.darknessAtWorld(10, 10) == 255);
}

// A light inside an object of its layer: attached to it, the object never shadows it (no streaks from rays leaving at a
// notch of its staircase edge and meeting it again); not attached, it is covered: dark (unless it is higher than it).
static void test_covered_light() {
	Engine::Settings s2 = S(2); s2.cell = 2;
	auto m = std::make_shared<PixelMask>(); m->w = 32; m->h = 32; m->opaque.assign(1024, 0);
	for (int y = 0; y < 32; ++y) for (int x = 0; x < 32; ++x) if (std::fabs(x - 15.5f) + std::fabs(y - 15.5f) < 16) m->opaque[(size_t)y * 32 + x] = 1;
	// lights around the diamond's middle (476, 396), on and off the cells' edges, and near its tips
	const float spots[][2] = { { 476, 396 }, { 477.3f, 395.1f }, { 470, 396 }, { 476, 386.5f }, { 483.7f, 399.2f }, { 466, 397 } };
	auto run = [&](float objH, float lightH, bool attached, int& darkSpots, int& litSpots) {
		darkSpots = litSpots = 0;
		for (const auto& p : spots) {
			Engine e(1200, 800, s2);
			e.addCaster(5, 0); e.setObjectHeight(5, objH);
			e.updateCasters([&](long, CasterInfo& ci) { ci.rect = { 460, 380, 492, 412 }; ci.mask = m; ci.shapeKey = 1; return true; });
			Light l = mk(1, p[0], p[1], 400); l.height = lightH; e.setLight(l);
			if (attached) {
				e.attach(1, 5, 0, 0, false);
				e.updateAttachments([&](long obj, float& x, float& y) { if (obj != 5) return false; x = p[0]; y = p[1]; return true; });
			}
			e.render(View{ 0, 0, 1200, 800 });
			int dark = 0, lit = 0;
			for (int a = 0; a < 360; ++a) {   // a ring 100 px around the light: no light, or all of it, all the way round
				const float r = a * 3.14159265f / 180;
				const float v = e.lightLevel(p[0] + 100 * std::cos(r), p[1] + 100 * std::sin(r), 1, 0);
				if (v == 0) ++dark; else if (v > 0.1f) ++lit;
			}
			if (dark == 360) ++darkSpots;
			if (lit == 360) ++litSpots;
		}
	};
	const int n = (int)(sizeof(spots) / sizeof(spots[0]));
	int dark, lit;
	run(32, 32, false, dark, lit); CHECK(dark == n);   // the same height: covered
	run(32, 20, false, dark, lit); CHECK(dark == n);   // lower
	run(0, 50, false, dark, lit); CHECK(dark == n);    // inside a full height object
	run(32, 32, true, dark, lit); CHECK(lit == n);     // attached: its own object never shadows it
	run(32, 60, true, dark, lit); CHECK(lit == n);     //   not even with a ring when the light is higher
	run(0, 50, true, dark, lit); CHECK(lit == n);
	run(0, 0, false, dark, lit); CHECK(dark == n);     // no heights at all: covered too
	run(32, 0, false, dark, lit); CHECK(dark == n);    // the light has no height: the object's height does not matter
	run(32, 33, false, dark, lit); CHECK(lit == 0);    // just higher: not covered, but its ring shadow reaches far
	run(32, 200, false, dark, lit); CHECK(dark == 0);              // well above it: a ring shadow, light beyond
	{   // an object moving onto a light covers it at once, and moving off lights it again
		Engine e(1200, 800, s2);
		e.addCaster(5, 0);
		auto place = [&](int l) { e.updateCasters([&](long, CasterInfo& ci) { ci.rect = { l, 380, l + 32, 412 }; ci.mask = m; ci.shapeKey = 1; return true; }); };
		e.setLight(mk(1, 476, 396, 400));
		place(600); e.render(View{ 0, 0, 1200, 800 }); CHECK(e.stats().lightsVisible == 1);
		place(460); CHECK(e.render(View{ 0, 0, 1200, 800 })); CHECK(e.stats().lightsVisible == 0 && e.lightLevel(300, 396, -1, 0) == 0);
		place(600); CHECK(e.render(View{ 0, 0, 1200, 800 })); CHECK(e.stats().lightsVisible == 1 && e.lightLevel(300, 396, -1, 0) > 0);
	}

	// Every ray the graphics card casts (exactly up, down and sideways too), 2 px cells, the light at whole pixels all over
	// the diamond: no ray may stop. (A ray leaving the coarse staircase edge, running beside it and touching a corner cell
	// further on was taken for another object: thin dark lines from the light.)
	// (the diamond of the report: 544 opaque pixels of 32 x 32)
	auto m5 = std::make_shared<PixelMask>(); m5->w = 32; m5->h = 32; m5->opaque.assign(1024, 0);
	for (int y = 0; y < 32; ++y) for (int x = 0; x < 32; ++x) if (std::fabs(x - 15.5f) + std::fabs(y - 15.5f) < 16.5f) m5->opaque[(size_t)y * 32 + x] = 1;
	for (int mode = 1; mode < 3; ++mode) {   // attached, the same height; attached, no heights (not attached: covered)
		int blocked = 0, tried = 0;
		for (int my = 0; my < 32; my += 2) for (int mx = 1; mx < 32; mx += 2) {
			if (!m5->at(mx, my)) continue;
			const int l = 500 - mx, t = 300 - my;
			Engine e(1000, 600, s2);
			e.addCaster(5, 0);
			if (mode == 1) e.setObjectHeight(5, 32);
			e.updateCasters([&](long, CasterInfo& ci) { ci.rect = { l, t, l + 32, t + 32 }; ci.mask = m5; ci.shapeKey = 1; return true; });
			Light L = mk(1, 500, 300, 700); if (mode == 1) L.height = 32; e.setLight(L);
			if (mode > 0) { e.attach(1, 5, mx - 16.0f, my - 16.0f, false); e.updateAttachments([&](long, float& x, float& y) { x = l + 16.0f; y = t + 16.0f; return true; }); }
 e.setGpuRays(true); e.render(View{ 0, 0, 1000, 600 });
			GpuFrame f; e.gpuFrame(f);
			if (f.lights.size() != 1) { ++blocked; continue; }
			++tried;
			for (int k = 0; k < f.lights[0].rays; ++k) if (gpuReferenceRay(f, f.lights[0], k) < 600) { ++blocked; break; }
		}
		CHECK(tried > 50 && blocked == 0);
	}
}

static void test_attachment() {
	Engine e(400, 400, S());
	Light l = mk(1, 0, 0, 80);
	e.setLight(l);
	CHECK(e.attach(1, 77, 10, -5, true));
	float ox = 100, oy = 120; bool alive = true;
	auto res = [&](long obj, float& x, float& y) { if (!alive || obj != 77) return false; x = ox; y = oy; return true; };
	e.updateAttachments(res);
	CHECK(e.find(1)->x == 110 && e.find(1)->y == 115);
	e.render(V);
	CHECK(e.darknessAtWorld(110, 115) <= 12);
	ox = 200; oy = 200;
	e.updateAttachments(res);
	CHECK(e.render(V) && e.stats().lightsRecomputed == 1);
	CHECK(e.darknessAtWorld(210, 195) <= 12 && e.darknessAtWorld(110, 115) == 255);
	e.updateAttachments(res);
	CHECK(!e.render(V));                                     // object did not move: no work
	alive = false;
	e.updateAttachments(res);
	CHECK(e.lightCount() == 0);                              // deleteWithObject
	e.setLight(mk(2, 50, 50, 40));
	e.attach(2, 77, 0, 0, false);
	e.updateAttachments(res);
	CHECK(e.lightCount() == 1 && e.find(2)->attachedObj == 0); // kept, detached
	CHECK(e.detach(2));
}

static void test_dynamic_caster() {
	Engine e(400, 400, S());
	e.setLight(mk(1, 100, 200, 200));
	IRect box{ 160, 180, 180, 220 };
	bool alive = true;
	auto res = [&](long, IRect& r) { if (!alive) return false; r = box; return true; };
	e.addCaster(5, 0);
	e.updateCastersRects(res);
	e.render(V);
	CHECK(e.darknessAtWorld(240, 200) == 255);               // shadowed by the caster
	box = { 80, 300, 120, 340 };                             // caster moves below the light
	e.updateCastersRects(res);
	CHECK(e.render(V) && e.stats().lightsRecomputed == 1);
	CHECK(e.darknessAtWorld(240, 200) < 255);
	CHECK(e.darknessAtWorld(100, 380) == 255);               // and shades the area behind its new spot
	e.addObstacle(0, { 80, 300, 120, 340 });                 // static wall overlapping the caster
	box = { 0, 0, 8, 8 };
	e.updateCastersRects(res);
	e.render(V);
	CHECK(e.grid().solid(0, 12, 40));                        // static cell survived caster removal
	alive = false;
	e.updateCastersRects(res);                                    // object destroyed: caster dropped
	e.removeCaster(5);                                       // idempotent
	e.render(V);
	CHECK(!e.grid().solid(0, 0, 0));
}

static void test_clear_obstacles_and_resize() {
	Engine e(400, 400, S());
	e.addObstacle(0, { 240, 100, 256, 300 });
	e.setLight(mk(1, 200, 200, 150));
	e.render(V);
	CHECK(e.darknessAtWorld(300, 200) == 255);
	e.clearObstacles(0);
	CHECK(e.render(V));
	CHECK(e.darknessAtWorld(300, 200) < 255);
	e.addObstacle(0, { 240, 100, 256, 300 });
	e.render(V);
	e.resizeFrame(800, 600);
	e.render(V);
	CHECK(e.darknessAtWorld(300, 200) == 255);               // user rectangles survive a frame resize
	CHECK(e.removeObstacle(0, { 240, 100, 256, 300 }) && !e.removeObstacle(0, { 240, 100, 256, 300 }));   // exact match, once
	e.render(V); CHECK(e.darknessAtWorld(300, 200) < 255);
	// overlapping rectangles and object shadows on the same layer: removing one rectangle keeps the rest
	e.addObstacle(0, { 240, 100, 256, 300 }); e.addObstacle(0, { 240, 100, 256, 300 }); e.addObstacle(1, { 240, 100, 256, 300 });
	e.addCaster(9, 0); e.updateCastersRects([](long, IRect& r) { r = { 240, 180, 256, 220 }; return true; });
	CHECK(!e.removeObstacle(0, { 240, 100, 256, 301 }) && e.obstacleCount() == 2);   // not an exact match: nothing removed
	// (the same rectangle twice on a layer is one: an add action that runs every frame does not pile them up)
	e.addObstacle(2, { 240, 100, 256, 300 }); CHECK(e.obstacleCount() == 3);
	e.removeObstacle(2, { 240, 100, 256, 300 }); e.render(V);
	CHECK(e.darknessAtWorld(300, 200) == 255);               // the object shadow and layer 0's rectangle still block
	e.clearObstacles(0); e.render(V);
	CHECK(e.obstacleCount() == 1 && e.grid().solid(0, 248 / 8, 200 / 8) && !e.grid().solid(0, 248 / 8, 120 / 8));   // the object shadow stays
	e.clearAllObstacles(); CHECK(e.obstacleCount() == 0 && !e.grid().solid(1, 248 / 8, 120 / 8));
	e.clearCasters(); CHECK(e.casterCount() == 0 && !e.grid().solid(0, 248 / 8, 200 / 8));
}

static void test_edge_lighting() {
	Engine::Settings st = S(1); st.cell = 2;
	Engine e(400, 400, st);
	e.addObstacle(0, { 240, 100, 280, 300 });                  // a wall from x = 240
	Light l = mk(1, 200, 200, 150); l.edge = 0; e.setLight(l);
	e.render(V);
	const int at241 = e.darknessAtWorld(241, 200), at247 = e.darknessAtWorld(247, 200);
	CHECK(at241 >= 250 && at247 == 255);                       // edge 0: the wall's face is dark
	CHECK(e.setEdge(1, 8)); e.render(V);
	CHECK(e.darknessAtWorld(241, 200) < 200 && e.darknessAtWorld(245, 200) < 220);   // edge 8: lit 8 px into the wall
	CHECK(e.darknessAtWorld(252, 200) == 255);                 // ...and dark beyond
	CHECK(e.stats().lightsRecomputed == 1);                    // an edge change rebuilds the light
	CHECK(e.darknessAtWorld(235, 200) < at241);                // in front of the wall: lit either way
	// a thin object (4 px) with a large edge value: its face is lit, but the light does not pass through it
	Engine f(400, 400, st);
	f.addObstacle(0, { 240, 100, 244, 300 });
	Light t = mk(1, 200, 200, 150); t.edge = 14; f.setLight(t);
	f.render(V);
	CHECK(f.darknessAtWorld(241, 200) < 200);                  // inside the object: lit
	CHECK(f.darknessAtWorld(247, 200) == 255 && f.darknessAtWorld(252, 200) == 255);   // right behind it: shadow
	CHECK(e.setLayer(1, 1)); e.render(V);
	CHECK(e.darknessAtWorld(300, 200) < 255);                  // moved to layer 1: the layer 0 wall no longer blocks it
}

static void test_colour() {
	Engine e(400, 400, S());
	e.setLight(mk(1, 200, 200, 150));
	e.render(V);
	auto at = [&](float x, float y) { return pixelAt(e, x, y); };
	CHECK(!e.colorInUse() && (at(10, 10) & 0xFFFFFF) == 0);   // white light, black darkness: alpha only
	e.setAmbient(0.25f); e.setAmbientColor(0x4080FF);       // dark blue night: a quarter of the blue
	CHECK(e.render(V) && e.colorInUse());
	CHECK((at(10, 10) & 0xFFFFFF) == 0x102040 && (at(10, 10) >> 24) == 191);
	CHECK((at(200, 200) >> 24) < 20);                       // lit centre: hardly covered
	const uint32_t before = at(200, 200) >> 24;
	CHECK(e.setColor(1, 0xFF0000));                         // a red light tints what it lights
	CHECK(e.render(V));
	const uint32_t c = at(201, 201);
	CHECK((c >> 24) < 20);                                  // as lit as before
	CHECK(((c >> 16) & 0xFF) > 240 && ((c >> 8) & 0xFF) <= 0x21 && (c & 0xFF) <= 0x41);   // ... in red, over the dark blue of the night
	CHECK((at(380, 200) & 0xFFFFFF) == 0x102040 && (at(380, 200) >> 24) == 191);   // outside the light: the ambient light
	CHECK(e.stats().lightsRecomputed == 0);                 // a colour change recomposes, it does not recompute the light
	e.setTintEnabled(false); CHECK(e.render(V));
	CHECK((at(200, 200) >> 24) == before && (at(380, 200) & 0xFFFFFF) == 0x102040);   // colours off: no tint, ambient colour stays
	e.setTintEnabled(true); e.render(V);
	CHECK(((at(201, 201) >> 16) & 0xFF) > 240 && ((at(201, 201) >> 8) & 0xFF) <= 0x21);
	e.setColor(1, 0xFFFFFF); e.render(V);
	CHECK((at(200, 200) >> 24) == before);                  // back to white: no tint
	e.setAmbient(0); e.render(V); CHECK((at(10, 10) & 0xFFFFFF) == 0 && !e.colorInUse());   // no brightness: black, whatever the colour
	e.setAmbient(1); e.render(V); CHECK((at(10, 10) & 0xFFFFFF) == 0x4080FF);   // all of it: the colour itself
	e.setAmbientColor(0); e.render(V); CHECK((at(10, 10) & 0xFFFFFF) == 0);     // a black light is none
	e.setAmbientColor(0xFFFFFF); e.render(V); CHECK((at(10, 10) & 0xFFFFFF) == 0xFFFFFF && !e.colorInUse());
	e.setAmbient(0); e.setColor(1, 0xFFFFC0); e.render(V);                    // a pale colour tints only a little
	CHECK((at(201, 201) & 0xFF) > 180 && (at(201, 201) & 0xFF) < 205 && ((at(201, 201) >> 16) & 0xFF) > 240);
}

static void test_divisors() {
	for (int d : { 1, 2, 4, 8 }) {
		Engine e(400, 400, S(d));
		e.addObstacle(0, { 240, 100, 256, 300 });
		e.setLight(mk(1, 200, 200, 150));
		e.render(V);
		CHECK(e.darknessAtWorld(200, 200) <= 12 + 4 * d);
		CHECK(e.darknessAtWorld(300, 200) == 255);
		const int m = std::max(1, (32 + d - 1) / d);                 // at least 32 px of margin on every side
		CHECK(e.mapWidth() == (400 + d - 1) / d + 2 * m + 2 && e.originPxX() == -m * d);
	}
}

static void test_set_divisor() {
	Engine e(400, 400, S(2));
	e.addObstacle(0, { 240, 100, 256, 300 });
	e.setLight(mk(1, 200, 200, 150));
	e.render(V);
	const int w2 = e.mapWidth();
	e.setPixelSize(4);
	CHECK(e.render(V));
	CHECK(e.mapWidth() < w2 && e.settings().divisor == 4);
	CHECK(e.stats().lightsRecomputed == 1);
	CHECK(e.darknessAtWorld(300, 200) == 255 && e.darknessAtWorld(200, 200) <= 30);
	e.setPixelSize(4);                                         // same value: no-op
	CHECK(!e.render(V));
}

// Changes to lights off screen do not draw the picture again; a light coming into view or leaving it does.
static void test_offscreen_changes() {
	Engine e(3000, 3000, S(2));
	e.setLight(mk(1, 200, 200, 100));
	CHECK(e.render(V));
	e.setLight(mk(2, 2500, 2500, 100)); CHECK(!e.render(V));           // added off screen
	e.setPosition(2, 2600, 2500); e.setColor(2, 0xFF0000); e.setHaze(2, 0.5f); e.setBrightness(2, 0.3f);
	CHECK(!e.render(V));
	e.setEnabled(2, false); CHECK(!e.render(V));
	e.setEnabled(2, true); e.setPosition(2, 300, 300); CHECK(e.render(V));   // into view
	e.setColor(2, 0x00FF00); CHECK(e.render(V));                        // changed on screen
	e.setPosition(2, 2500, 2500); CHECK(e.render(V));                   // out of view: drawn without it
	e.removeLight(2); CHECK(!e.render(V));                              // removed off screen
	Light m = mk(3, 2500, 200, 100); e.setLight(m); e.render(V);
	e.setDust(3, 20, 1, 2, 5, 10, 0, 1); CHECK(!e.render(V));           // drifting dust off screen: nothing to draw
	e.advanceTime(0.1); CHECK(!e.render(V));
	e.setDust(1, 20, 1, 2, 5, 10, 0, 1); e.render(V);                   // on screen: drawn every frame
	e.advanceTime(0.1); CHECK(e.render(V));
}

static void test_huge_radius() {
	Engine e(2000, 1500, S(2));
	e.setLight(mk(1, 200, 200, 4000, 0, 0.5f));               // far bigger than the window
	e.setAmbient(0.5f);
	auto t0 = std::chrono::steady_clock::now();
	e.render(V);
	const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
	CHECK(ms < 400);                                           // was seconds: the buffer is clipped to the view plus a margin
	CHECK(e.stats().lightsRecomputed == 1);
	// ambient 0.5 + light 0.5 * (1 - d/4000)^2: nearly fully lit near the light, still bright far away
	CHECK(e.darknessAtWorld(200, 200) <= 4);
	const float lit = 0.5f + 0.5f * (1 - 150.0f / 4000) * (1 - 150.0f / 4000);
	CHECK(std::abs(e.darknessAtWorld(350, 200) - (255 - (int)(lit * 255))) <= 3);
	// scrolling far away keeps the rays (they do not depend on the view) and stays correct
	View far{ 1500, 1000, 400, 400 };
	e.render(far);
	CHECK(e.stats().lightsRecomputed == 0);
	const float lit2 = 0.5f + 0.5f * std::pow(1 - std::sqrt(1600.0f * 1600 + 1000.0f * 1000) / 4000, 2.0f);
	CHECK(std::abs(e.darknessAtWorld(1800, 1200) - (255 - (int)(lit2 * 255))) <= 3);
	// a small scroll inside the margin does not recompute
	View near{ 1510, 1000, 400, 400 };
	e.render(near);
	CHECK(e.stats().lightsRecomputed == 0);
}

static std::shared_ptr<PixelMask> diamond(int n) {          // n x n silhouette: |x-c| + |y-c| <= c
	auto m = std::make_shared<PixelMask>(); m->w = n; m->h = n; m->opaque.assign((size_t)n * n, 0);
	const int c = n / 2;
	for (int y = 0; y < n; ++y) for (int x = 0; x < n; ++x) if (std::abs(x - c) + std::abs(y - c) <= c) m->opaque[(size_t)y * n + x] = 1;
	return m;
}

static void test_shaped_casters() {
	Engine::Settings st = S(2); st.cell = 2;                         // fine grid: a 41 px diamond needs it
	const int C = 2;
	Engine e(400, 400, st);
	auto m = diamond(41);
	CasterInfo ci; ci.rect = { 180, 180, 221, 221 }; ci.mask = m; ci.shapeKey = 1;     // 41x41 diamond centred on (200,200)
	e.addCaster(7, 0);
	e.updateCasters([&](long, CasterInfo& out) { out = ci; return true; });
	// the centre is solid, the corners of the bounding box are not
	CHECK(e.grid().solid(0, 200 / C, 200 / C));
	CHECK(!e.grid().solid(0, 182 / C, 182 / C));
	CHECK(!e.grid().solid(0, 218 / C, 182 / C));
	CHECK(!e.grid().solid(0, 182 / C, 218 / C));
	// the diamond's tips are solid
	CHECK(e.grid().solid(0, 200 / C, 182 / C) && e.grid().solid(0, 182 / C, 200 / C) && e.grid().solid(0, 218 / C, 200 / C));
	// a light to the left: a rectangle would shadow the whole band behind it; the diamond leaves the band's edges lit
	e.setLight(mk(1, 100, 200, 300));
	e.render(V);
	const int shadowCentre = e.darknessAtWorld(260, 200);
	// light at (100,200): a box's top-left corner (180,180) shades up to y=160 at x=260; the diamond's top tip (200,180) only to y=168
	const int besideCorner = e.darknessAtWorld(260, 164);
	CHECK(shadowCentre == 255);
	CHECK(besideCorner < 255);
	Engine box(400, 400, st);                                   // same scene with a plain rectangle shadows the corner region too
	box.addCaster(7, 0);
	box.updateCastersRects([&](long, IRect& r) { r = ci.rect; return true; });
	box.setLight(mk(1, 100, 200, 300));
	box.render(V);
	CHECK(box.darknessAtWorld(260, 164) == 255);                  // the rectangle shades that point, the silhouette does not

	// unchanged shape/rect: no re-stamp, no light work; a new shapeKey (animation frame) re-stamps
	e.render(V);
	e.updateCasters([&](long, CasterInfo& out) { out = ci; return true; });
	CHECK(!e.render(V) && e.stats().lightsRecomputed == 0);
	auto m2 = diamond(21); CasterInfo cj = ci; cj.mask = m2; cj.shapeKey = 2;   // other image, stretched over the same rect
	e.updateCasters([&](long, CasterInfo& out) { out = cj; return true; });
	CHECK(e.render(V) && e.stats().lightsRecomputed == 1);
	CHECK(e.grid().solid(0, 200 / C, 200 / C) && !e.grid().solid(0, 182 / C, 182 / C));

	// moving the object moves the silhouette, nothing is left behind
	cj.rect = { 280, 280, 321, 321 }; cj.shapeKey = 3;
	e.updateCasters([&](long, CasterInfo& out) { out = cj; return true; });
	CHECK(!e.grid().solid(0, 200 / C, 200 / C) && e.grid().solid(0, 300 / C, 300 / C));
	// scaling: the same 21x21 mask over a 84x84 rect covers the same relative shape
	CasterInfo big; big.rect = { 100, 100, 184, 184 }; big.mask = m2; big.shapeKey = 4;
	e.updateCasters([&](long, CasterInfo& out) { out = big; return true; });
	CHECK(e.grid().solid(0, 142 / C, 142 / C) && !e.grid().solid(0, 104 / C, 104 / C));
	// overlapping a static obstacle: removing the caster keeps the static cells
	e.addObstacle(0, { 136, 136, 150, 150 });
	e.removeCaster(7);
	CHECK(e.grid().solid(0, 140 / C, 140 / C) && !e.grid().solid(0, 100 / C + 1, 100 / C + 1));
	// resolver says the object is gone: silhouette dropped
	e.addCaster(8, 0);
	e.updateCasters([&](long o, CasterInfo& out) { if (o == 8) { out = ci; return true; } return false; });
	CHECK(e.grid().solid(0, 200 / C, 200 / C));
	e.updateCasters([&](long, CasterInfo&) { return false; });
	CHECK(!e.grid().solid(0, 200 / C, 200 / C));
	// an empty / null mask falls back to the rectangle
	e.addCaster(9, 0);
	CasterInfo none; none.rect = { 20, 20, 60, 60 };
	e.updateCasters([&](long, CasterInfo& out) { out = none; return true; });
	CHECK(e.grid().solid(0, 22 / C, 22 / C) && e.grid().solid(0, 58 / C, 58 / C));
}

static void test_resize_changes_cell() {
	Engine e(400, 400, S(2));
	CHECK(e.grid().cell() == 8);
	CasterInfo ci; ci.rect = { 100, 100, 140, 140 };
	e.addCaster(1, 0);
	e.updateCasters([&](long, CasterInfo& out) { out = ci; return true; });
	CHECK(e.grid().solid(0, 100 / 8, 100 / 8));
	e.resizeFrame(4000, 4000, 16);
	CHECK(e.grid().cell() == 16 && e.settings().cell == 16 && e.grid().cellsWide() == 250);
	e.updateCasters([&](long, CasterInfo& out) { out = ci; return true; });     // casters are stamped again at the new size
	CHECK(e.grid().solid(0, 100 / 16, 100 / 16) && !e.grid().solid(0, 200 / 16, 200 / 16));
	e.resizeFrame(4000, 4000);                                                  // no cell argument: unchanged
	CHECK(e.grid().cell() == 16);
}

static void bench() {
	Engine::Settings s; s.divisor = 4; s.cell = 8; s.maxLights = 500;
	Engine e(4000, 4000, s);
	srand(1);
	for (int i = 0; i < 300; ++i) {
		int x = rand() % 3800, y = rand() % 3800;
		e.addObstacle(0, { x, y, x + 8 + rand() % 120, y + 8 + rand() % 24 });
	}
	View v{ 0, 0, 1280, 720 };
	for (int i = 0; i < 100; ++i) e.setLight(mk(i, (float)(rand() % 1280), (float)(rand() % 720), 200));
	auto t0 = std::chrono::steady_clock::now();
	e.render(v);
	auto t1 = std::chrono::steady_clock::now();
	const int firstRecomputed = e.stats().lightsRecomputed;
	long rays = e.stats().raysCast;
	for (int i = 0; i < 20; ++i) { e.setPosition(0, 600.0f + i, 300); e.render(v); }   // one moving light
	auto t2 = std::chrono::steady_clock::now();
	for (int i = 0; i < 20; ++i) { View s2 = v; s2.camX = 4 * (i + 1); e.render(s2); } // pure scroll
	auto t3 = std::chrono::steady_clock::now();
	auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
	std::printf("BENCH 1280x720, divisor 4, 100 lights r=200, 300 obstacles\n");
	std::printf("  full rebuild (%d lights, %ld rays): %.1f ms\n", firstRecomputed, rays, ms(t0, t1));
	std::printf("  one moving light: %.2f ms/frame\n", ms(t1, t2) / 20);
	std::printf("  scrolling (all cached): %.2f ms/frame\n", ms(t2, t3) / 20);
}


// ---- backdrops: quadtree scan over a hit test, a shared grid layer, targeting
struct BdRect { int l, t, r, b; };
static bool bdHit(const std::vector<BdRect>& rs, int x, int y, int w, int h, long* calls) {
	if (calls) ++*calls;
	for (auto& r : rs) if (x < r.r && r.l < x + w && y < r.b && r.t < y + h) return true;
	return false;
}

static void test_backdrop_scanner_matches_brute_force() {
	const std::vector<BdRect> rs = { { 100, 100, 140, 180 }, { 3, 5, 4, 6 }, { 250, 0, 400, 12 }, { 390, 290, 400, 300 } };
	Engine e(400, 300, S(2));                 // cell 8
	BackdropScanner sc; sc.reset(400, 300, e.grid().cell());
	CHECK(sc.tileSize() == 128);
	sc.request(IRect{ 0, 0, 400, 300 });
	long calls = 0;
	while (!sc.idle()) sc.step(e, [&](int x, int y, int w, int h) { return bdHit(rs, x, y, w, h, &calls); }, 50);
	bool same = true;
	const int C = e.grid().cell();
	for (int cy = 0; cy < e.grid().cellsHigh(); ++cy)
		for (int cx = 0; cx < e.grid().cellsWide(); ++cx) {
			// solid when at least half of a 3 x 3 grid of pixels in the cell is inside a backdrop
			const int l = cx * C, t = cy * C, w = std::min(C, 400 - l), h = std::min(C, 300 - t);
			const int nx = std::min(3, w), ny = std::min(3, h);
			int hits = 0;
			for (int sy = 0; sy < ny; ++sy) for (int sx = 0; sx < nx; ++sx) {
				const int px = nx == 1 ? l : l + ((w - 1) * sx) / (nx - 1), py = ny == 1 ? t : t + ((h - 1) * sy) / (ny - 1);
				if (bdHit(rs, px, py, 1, 1, nullptr)) ++hits;
			}
			const bool want = hits * 2 >= nx * ny;
			if (want != e.grid().solid(kBackdropLayer, cx, cy)) same = false;
		}
	CHECK(same);
	CHECK(calls == sc.tests() && calls < 50L * 38);          // fewer tests than one per cell (50 x 38 cells)
	CHECK(sc.tilesDone() == 12 && sc.cellsFound() > 0);
	sc.request(IRect{ 0, 0, 400, 300 }); CHECK(sc.idle());  // scanned tiles are never queued again
}

static void test_backdrop_scanner_window_only() {
	Engine e(1000, 1000, S(2));
	BackdropScanner sc; sc.reset(1000, 1000, 8);
	sc.request(IRect{ 10, 10, 400, 300 });                     // only tiles completely inside the window
	CHECK(sc.tilesQueued() == 2);                             // tiles (1,1) and (2,1)... x 128..384, y 128..256
	const std::vector<BdRect> rs = { { 600, 600, 700, 700 }, { 200, 200, 220, 220 } };
	sc.step(e, [&](int x, int y, int w, int h) { return bdHit(rs, x, y, w, h, nullptr); }, 1000000);
	CHECK(e.grid().solid(kBackdropLayer, 210 / 8, 210 / 8) && !e.grid().solid(kBackdropLayer, 650 / 8, 650 / 8));
	sc.request(IRect{ 512, 512, 1000, 1000 });                // scrolled there
	sc.step(e, [&](int x, int y, int w, int h) { return bdHit(rs, x, y, w, h, nullptr); }, 1000000);
	CHECK(e.grid().solid(kBackdropLayer, 650 / 8, 650 / 8));
	// the budget: one tile per step when each tile costs more than the budget
	BackdropScanner s2; s2.reset(1000, 1000, 8); s2.request(IRect{ 0, 0, 1000, 1000 });
	const int q = s2.tilesQueued();
	s2.step(e, [](int, int, int, int) { return true; }, 1);
	CHECK(s2.tilesQueued() == q - 1);
}

// Backdrops added or removed while the frame runs are found by the background re-check, without any action.
static void test_backdrop_recheck() {
	Engine e(1000, 1000, S(2));
	BackdropScanner sc; sc.reset(1000, 1000, 8);
	std::vector<BdRect> rs = { { 200, 200, 260, 220 } };
	auto test = [&](int x, int y, int w, int h) { return bdHit(rs, x, y, w, h, nullptr); };
	sc.request(IRect{ 0, 0, 1000, 1000 });
	sc.step(e, test, 100000000);
	CHECK(e.grid().solid(kBackdropLayer, 210 / 8, 210 / 8) && !e.grid().solid(kBackdropLayer, 610 / 8, 610 / 8));
	const std::vector<IRect> all = { IRect{ 0, 0, 1000, 1000 } };
	auto r0 = sc.recheck(e, test, all, 1e9);                 // nothing changed: every tile checked, none patched
	CHECK(r0.tilesChecked > 0 && r0.tilesChanged == 0);
	const View near{ 500, 500, 400, 400 };
	e.setLight(mk(1, 620, 560, 100)); e.render(near); e.render(near);
	CHECK(e.stats().lightsRecomputed == 0);
	rs.push_back({ 600, 600, 640, 616 });                     // a backdrop appears...
	rs.erase(rs.begin());                                     // ...and one disappears
	auto r1 = sc.recheck(e, test, all, 1e9);
	CHECK(r1.tilesChanged >= 2);
	CHECK(e.grid().solid(kBackdropLayer, 610 / 8, 610 / 8) && !e.grid().solid(kBackdropLayer, 210 / 8, 210 / 8));
	e.render(near);
	CHECK(e.stats().lightsRecomputed == 1);                   // the light next to the new backdrop recasts its rays
	// the result equals a fresh full read
	Engine fresh(1000, 1000, S(2)); BackdropScanner s2; s2.reset(1000, 1000, 8); s2.request(IRect{ 0, 0, 1000, 1000 });
	s2.step(fresh, test, 100000000);
	int differ = 0;
	for (int cy = 0; cy < 125; ++cy) for (int cx = 0; cx < 125; ++cx)
		if (e.grid().solid(kBackdropLayer, cx, cy) != fresh.grid().solid(kBackdropLayer, cx, cy)) ++differ;
	CHECK(differ == 0);
	// only tiles inside the regions are checked; a zero budget checks one tile and stops
	auto r2 = sc.recheck(e, test, { IRect{ 0, 0, 128, 128 } }, 1e9);   // tiles are 16 cells = 128 px here
	CHECK(r2.tilesChecked == 1);
	auto r3 = sc.recheck(e, test, all, 0.0);
	CHECK(r3.tilesChecked == 1);
	// paced: tiles in reach go round once per half second, however much time the budget would allow
	BackdropScanner sp; sp.reset(1000, 1000, 8); sp.request(IRect{ 0, 0, 1000, 1000 }); sp.step(e, test, 100000000);
	CHECK(sp.sweepTiles() == -1);
	auto q0 = sp.recheck(e, test, all, 1e9, 1.0 / 60);       // no sweep finished yet: the budget alone
	CHECK(q0.tilesChecked == 64);
	auto q1 = sp.recheck(e, test, all, 1e9, 1.0 / 60);       // the first sweep counted 64 tiles: 64 / 30 per 60 Hz frame
	CHECK(sp.sweepTiles() == 64 && q1.tilesChecked == 2);
	int sum = q1.tilesChecked;
	for (int i = 1; i < 30; ++i) sum += sp.recheck(e, test, all, 1e9, 1.0 / 60).tilesChecked;
	CHECK(sum >= 63 && sum <= 65);                              // half a second: one sweep (fractions carried)
	auto q2 = sp.recheck(e, test, all, 1e9, 5.0);              // a long pause does not make one frame do more than a sweep
	CHECK(q2.tilesChecked <= 64);
	auto q3 = sp.recheck(e, test, { IRect{ 0, 0, 128, 128 } }, 1e9, 1.0 / 60);   // the sweep shrinks with the reach
	for (int i = 0; i < 70; ++i) sp.recheck(e, test, { IRect{ 0, 0, 128, 128 } }, 1e9, 1.0 / 60);
	CHECK(q3.tilesChecked <= 2 && sp.sweepTiles() == 1);
}

static void test_backdrop_layer_blocks_lights() {
	Engine e(400, 400, S(2));
	e.setLight(mk(1, 200, 200, 150, 0));
	e.setLight(mk(2, 200, 200, 150, 1));
	e.render(V);
	CHECK(e.darknessAtWorld(300, 200) < 255);
	std::vector<std::pair<int, int>> cells;
	for (int cy = 160 / 8; cy < 240 / 8; ++cy) cells.push_back({ 240 / 8, cy });   // a wall at x 240..248
	e.addBackdropCells(cells, IRect{ 240, 160, 248, 240 });
	CHECK(e.render(V));
	CHECK(e.darknessAtWorld(300, 200) == 255);               // both lights (layers 0 and 1) are blocked
	e.removeLight(2); e.render(V);
	CHECK(e.darknessAtWorld(300, 200) == 255);
	e.setBackdropTarget(1);                                   // backdrops only block shadow layer 1 now
	CHECK(e.render(V) && e.darknessAtWorld(300, 200) < 255);
	e.setBackdropTarget(0);
	CHECK(e.render(V) && e.darknessAtWorld(300, 200) == 255);
	e.clearBackdrops();
	CHECK(e.render(V) && e.darknessAtWorld(300, 200) < 255);
	e.clearObstacles(0);                                      // user obstacles and backdrops are separate
	e.setBackdropTarget(-1);
	e.addBackdropCells(cells, IRect{ 240, 160, 248, 240 }); e.clearObstacles(0); e.render(V);
	CHECK(e.darknessAtWorld(300, 200) == 255);
}

// The GPU path (rays from the engine in GPU mode + the shader's maths in gpuReferencePixel) must match the CPU picture.
// Tiles at the edges of the output (partial tiles) and lights far outside it, with many lights.
static void test_gpu_tiles_edges() {
	GpuFrame f; f.width = 77; f.height = 41; f.originX = -13; f.originY = 7; f.pixel = 3; f.cell = 2; f.soft = 1; f.ambient = 0.1f;
	std::vector<float> hits(64, 1e9f);
	for (int k = 0; k < 40; ++k) {
		GpuLight L; L.id = k; L.x = -100.0f + (k * 37) % 400; L.y = -60.0f + (k * 53) % 250; L.radius = 10.0f + (k * 7) % 60;
		L.rays = 0; L.sp = makeShapeParams(SHAPE_CIRCLE, L.radius, 0, 0, 0, 0, L.falloff); f.lights.push_back(L);
	}
	GpuTiles t; gpuBuildTiles(f, t);
	int diff = 0;
	for (int j = 0; j < f.height; ++j) for (int i = 0; i < f.width; ++i) if (gpuReferencePixel(f, i, j, &t) != gpuReferencePixel(f, i, j)) ++diff;
	CHECK(diff == 0 && t.tilesX == (77 + kGpuTile - 1) / kGpuTile && t.tilesY == (41 + kGpuTile - 1) / kGpuTile);
}

// Rays cast on the graphics card: the C++ copy of the ray pass gives the processor's rays, over a whole-frame map.
static void test_gpu_rays() {
	auto build = [](Engine& e) {
		e.addObstacle(0, { 240, 100, 256, 300 });
		e.addObstacle(1, { 100, 60, 140, 100 });
		std::vector<std::pair<int, int>> bd; for (int cy = 280 / 8; cy < 300 / 8; ++cy) for (int cx = 60 / 8; cx < 120 / 8; ++cx) bd.push_back({ cx, cy });
		e.addBackdropCells(bd, IRect{ 60, 280, 120, 300 });
		Light a = mk(1, 200, 200, 150); a.edge = 6; e.setLight(a);
		Light b = mk(2, 120, 150, 110, 1, 0.8f); e.setLight(b);
		Light c = mk(3, 330, 330, 90); e.setLight(c);
		Light far = mk(4, 700, 200, 400); e.setLight(far);          // off screen, its light reaches in: rays past the window
		e.addObstacle(0, { 560, 180, 600, 220 });                  // an obstacle outside the window that shadows it
		e.setAmbient(0.1f);
	};
	Engine cpu(1000, 1000, S(2)), gpu(1000, 1000, S(2));
	build(cpu); build(gpu);
                                          // processor rays, GPU shading: the reference rays
 gpu.setGpuRays(true);
	cpu.render(V); gpu.render(V);
	GpuFrame fc, fg; cpu.gpuFrame(fc); gpu.gpuFrame(fg);
	CHECK(fg.raysOnGpu && !fc.raysOnGpu && gpu.stats().raysCast == 0 && gpu.stats().raysGpu > 0);
	CHECK(!gpu.colorInUse());
	{ Light t = *gpu.find(2); t.color = 0xFF2000; gpu.setLight(t); gpu.render(V); CHECK(gpu.colorInUse()); t.color = 0xFFFFFF; gpu.setLight(t); gpu.render(V); }
	CHECK(fg.maskX == 0 && fg.maskY == 0 && fg.maskW == 1000 / 8 && fg.maskH == 1000 / 8 && fg.maskFull);   // the whole frame
	CHECK(fg.lights.size() == fc.lights.size() && fg.lights.size() == 4);
	if (fg.lights.size() != 4 || fc.lights.size() != 4) return;
	int raysDiffer = 0, raysTotal = 0;
	std::vector<std::vector<float>> hits(fg.lights.size());
	for (size_t i = 0; i < fg.lights.size(); ++i) {
		const GpuLight& L = fg.lights[i];
		CHECK(L.hits == nullptr && L.rays == fc.lights[i].rays && L.rays > 0);
		hits[i].resize((size_t)L.rays);
		for (int k = 0; k < L.rays; ++k) {
			hits[i][(size_t)k] = gpuReferenceRay(fg, L, k);
			++raysTotal;
			if (std::fabs(hits[i][(size_t)k] - fc.lights[i].hits[k]) > 1e-3f * std::max(1.0f, fc.lights[i].hits[k])) ++raysDiffer;
		}
	}
	CHECK(raysDiffer == 0);
	if (raysDiffer) std::printf("gpu rays: %d of %d differ\n", raysDiffer, raysTotal);
	// the far light's rays hit the obstacle outside the window
	{
		const GpuLight& F = fg.lights[3];
		int hitsFar = 0; for (float h : hits[3]) if (h < 1e29f) ++hitsFar;
		CHECK(F.x == 700 && hitsFar > 0);
	}
	// shading with those rays matches shading with the processor's
	GpuFrame shade = fg;
	for (size_t i = 0; i < shade.lights.size(); ++i) shade.lights[i].hits = hits[i].data();
	int worst = 0;
	for (int j = 0; j < shade.height; ++j)
		for (int i = 0; i < shade.width; ++i)
			worst = std::max(worst, std::abs((int)(gpuReferencePixel(shade, i, j) >> 24) - (int)(gpuReferencePixel(fc, i, j) >> 24)));
	CHECK(worst <= 1);
	// a light that moves gets new rays (its version changes); the others keep theirs
	const auto v0 = fg.lights[0].hitsVersion, v1 = fg.lights[1].hitsVersion;
	gpu.setPosition(1, 205, 200); gpu.render(V);
	GpuFrame fg2; gpu.gpuFrame(fg2);
	CHECK(fg2.lights[0].hitsVersion != v0 && fg2.lights[1].hitsVersion == v1 && gpu.stats().raysCast == 0);
	// obstacle changes patch the whole-frame map
	gpu.addObstacle(0, { 500, 500, 520, 520 }); gpu.render(V);
	GpuFrame fg3; gpu.gpuFrame(fg3);
	CHECK(!fg3.maskFull && fg3.maskUpdates.size() == 1 && fg3.maskUpdates[0].x == 500 / 8 && fg3.maskW == 1000 / 8);
	CHECK((fg3.maskAt(510 / 8, 510 / 8) & 1) != 0);
	gpu.setGpuRays(false); gpu.render(V);
	GpuFrame fg4; gpu.gpuFrame(fg4);
	CHECK(!fg4.raysOnGpu && fg4.lights[0].hits != nullptr && gpu.stats().raysCast > 0);   // back to processor rays
}

// Light shapes: cone, ellipse, rectangle, rotation, outline softness, on the processor and in the shader's C++ copy.
static void test_light_shapes() {
	const View W{ 0, 0, 400, 400 };
	auto lit = [&](Engine& e, float x, float y) { return e.darknessAtWorld(x, y) < 250; };
	{   // cone facing right, 60 degrees wide
		Engine e(400, 400, S(2)); Light L = mk(1, 200, 200, 150); e.setLight(L);
		CHECK(e.setShape(1, SHAPE_CONE, 150, 60)); e.render(W);
		CHECK(lit(e, 300, 200) && lit(e, 300, 225));             // ahead, and 14 degrees off
		CHECK(!lit(e, 100, 200) && !lit(e, 200, 300) && !lit(e, 300, 270));   // behind, below, 35 degrees off
		CHECK(e.setRotation(1, 90)); e.render(W);                 // facing up (screen y goes down)
		CHECK(lit(e, 200, 100) && !lit(e, 300, 200) && !lit(e, 200, 300));
		CHECK(e.find(1)->radius == 150 && e.find(1)->sx == 60 && e.find(1)->rotation == 90);
		e.setRotation(1, -90); CHECK(e.find(1)->rotation == 270);
	}
	{   // ellipse 150 x 50, then turned 90 degrees
		Engine e(400, 400, S(2)); e.setLight(mk(1, 200, 200, 10));
		e.setShape(1, SHAPE_ELLIPSE, 150, 50); e.render(W);
		CHECK(e.find(1)->radius == 150 && lit(e, 300, 200) && lit(e, 200, 232) && !lit(e, 200, 260) && !lit(e, 290, 240));
		e.setRotation(1, 90); e.render(W);
		CHECK(lit(e, 200, 300) && !lit(e, 300, 200));
		e.setRadius(1, 75); CHECK(e.find(1)->sx == 75 && e.find(1)->sy == 25);   // keeps its proportions
	}
	{   // rectangle 100 x 40: its corners are lit, beyond its sides not
		Engine e(400, 400, S(2)); e.setLight(mk(1, 200, 200, 10));
		e.setShape(1, SHAPE_RECTANGLE, 100, 40); e.render(W);
		CHECK(lit(e, 270, 225) && !lit(e, 200, 250) && !lit(e, 310, 200));
		CHECK(std::fabs(e.find(1)->radius - std::sqrt(100.0f * 100 + 40 * 40)) < 0.01f);
	}
	{   // softness: the outline fades over that many pixels
		Engine hard(400, 400, S(2)), soft(400, 400, S(2));
		hard.setLight(mk(1, 200, 200, 150)); soft.setLight(mk(1, 200, 200, 150)); soft.setSoftness(1, 60);
		hard.render(W); soft.render(W);
		CHECK(soft.darknessAtWorld(320, 200) > hard.darknessAtWorld(320, 200));   // near the rim: dimmer
		CHECK(soft.darknessAtWorld(210, 200) == hard.darknessAtWorld(210, 200));  // near the centre: the same
		soft.setShape(1, SHAPE_CIRCLE, 150); CHECK(soft.find(1)->shape == SHAPE_CIRCLE && soft.find(1)->softness == 60);
	}
	{   // a cone casts only the rays inside it, and the graphics card's ray copy skips the same rays
		Engine gpu(400, 400, S(2));
		auto build = [](Engine& e) {
			e.addObstacle(0, { 260, 150, 270, 260 });
			e.setLight(mk(1, 200, 200, 150)); e.setShape(1, SHAPE_CONE, 150, 70); e.setRotation(1, 10); e.setSoftness(1, 12);
			e.setLight(mk(2, 120, 120, 10)); e.setShape(2, SHAPE_ELLIPSE, 90, 40); e.setRotation(2, 30);
			e.setLight(mk(3, 300, 320, 10)); e.setShape(3, SHAPE_RECTANGLE, 70, 30); e.setSoftness(3, 8);
		};
		build(gpu);
		gpu.render(W);
		GpuFrame f; gpu.gpuFrame(f);
		int skipped = 0; for (int k = 0; k < f.lights[0].rays; ++k) if (f.lights[0].hits[k] >= 1e29f && !rayInShape(f.lights[0].sp, std::cos(-3.14159265f + 6.2831853f * k / f.lights[0].rays), std::sin(-3.14159265f + 6.2831853f * k / f.lights[0].rays), f.lights[0].rays)) ++skipped;
		CHECK(skipped > f.lights[0].rays / 2);                   // a 70 degree cone leaves most rays out
		// with the card casting the rays, the ray copy skips the same rays
		Engine g2(400, 400, S(2)); build(g2); g2.setGpuRays(true); g2.render(W);
		GpuFrame fr; g2.gpuFrame(fr);
		int differ = 0;
		for (int k = 0; k < fr.lights[0].rays; ++k) if (std::fabs(gpuReferenceRay(fr, fr.lights[0], k) - f.lights[0].hits[k]) > 1e-3f * std::max(1.0f, f.lights[0].hits[k])) ++differ;
		CHECK(differ == 0);
	}
}

// Light images: a mask (black blocks, transparent passes) and a projection (tints), turning with the light.
static void test_area_light() {
	// A closed room (walls 8 px thick round 100..300) with a pillar; the light is inside, left of the pillar.
	auto build = [](Engine& e, float area, bool door) {
		e.addObstacle(0, { 100, 100, 300, 108 }); e.addObstacle(0, { 100, 292, 300, 300 }); e.addObstacle(0, { 100, 100, 108, 300 });
		if (door) { e.addObstacle(0, { 292, 100, 300, 180 }); e.addObstacle(0, { 292, 240, 300, 300 }); }   // a gap 180..240
		else e.addObstacle(0, { 292, 100, 300, 300 });
		e.addObstacle(0, { 210, 190, 240, 220 });          // the pillar
		Light L = mk(1, 150, 200, 260); L.edge = 0; L.falloff = 0.5f; e.setLight(L);
		e.setSpill(1, area); e.render(V);
	};
	auto cov = [](const GpuFrame& f, const std::vector<float>& ar, float wx, float wy) {
		const int i = (int)((wx - f.originX) / f.pixel), j = (int)((wy - f.originY) / f.pixel);
		return (int)(gpuReferencePixel(f, i, j, nullptr, nullptr, ar.empty() ? nullptr : &ar) >> 24);
	};
	Engine off(400, 400, S(2)), on(400, 400, S(2));
	build(off, 0, false); build(on, 0.5f, false);
	GpuFrame f0, f1; off.gpuFrame(f0); on.gpuFrame(f1);
	CHECK(f0.arW == 0 && f1.arW > 0 && f1.arSteps > 0 && f1.lights[0].spill > 0.49f && f1.lights[0].spill < 0.51f);
	std::vector<float> a0, a1; gpuReferenceArea(f0, a0); gpuReferenceArea(f1, a1);
	CHECK(a0.empty() && a1.size() == (size_t)f1.arW * f1.arH * 4);
	CHECK(cov(f0, a0, 270, 205) == 255);                       // behind the pillar: no direct light
	CHECK(cov(f1, a1, 270, 205) < 160);                        // the room's fill lights it
	CHECK(cov(f1, a1, 350, 205) == 255 && cov(f0, a0, 350, 205) == 255);   // outside the closed room: nothing
	{ float c[3]; const float v1 = gpuAreaValue(f1, a1, 270, 205, c), v2 = gpuAreaValue(f1, a1, 130, 280, c), v3 = gpuAreaValue(f1, a1, 150, 200, c);
	  CHECK(v1 > 0.45f && std::fabs(v1 - v2) < 0.02f && std::fabs(v1 - v3) < 0.02f); }   // evenly: the fill is the same everywhere in the room
	// the door opens: the fill flows out through it (and only within the radius, by walking)
	Engine door(400, 400, S(2)); build(door, 0.5f, true);
	GpuFrame fd; door.gpuFrame(fd); std::vector<float> ad; gpuReferenceArea(fd, ad);
	CHECK(cov(fd, ad, 320, 210) < 200);                        // just outside the door
	CHECK(cov(fd, ad, 320, 120) < cov(fd, ad, 390, 390) || cov(fd, ad, 390, 390) == 255);   // fades with walking distance
	// a wall too thick to walk round within the radius keeps it out
	Engine far(400, 400, S(2));
	far.addObstacle(0, { 0, 196, 400, 204 });                // a wall across the whole frame
	{ Light L = mk(1, 200, 100, 150); L.edge = 0; far.setLight(L); far.setSpill(1, 1); far.render(V); }
	GpuFrame ff; far.gpuFrame(ff); std::vector<float> af; gpuReferenceArea(ff, af);
	CHECK(cov(ff, af, 200, 230) == 255 && cov(ff, af, 200, 150) < 255);
	CHECK(on.setSpill(1, 7) && on.find(1)->spill == 1 && !on.setSpill(99, 0.5f) && !on.setArea(99, 0.5f));

	// area light: the whole enclosed space, however far; a door opening fades the next room in over the fade time
	{
		auto rooms = [](Engine& e, bool open) {          // room A 0..200, room B 216..400 (x), a wall between with a door at y 180..220
			e.addObstacle(0, { 200, 0, 216, 180 }); e.addObstacle(0, { 200, 220, 216, 400 });
			if (!open) e.addObstacle(0, { 200, 180, 216, 220 });
		};
		Engine e(400, 400, S(2));
		rooms(e, false);
		Light L = mk(1, 60, 60, 60); L.edge = 0; e.setLight(L);  // a small radius: mode 0 would not reach far
		e.setArea(1, 0.5f); e.setAreaFill(1, 0.5f); e.render(V);
		{ GpuFrame f0; e.gpuFrame(f0); float c0[3]; CHECK(gpuRegionValue(f0, 180, 380, c0) < 0.05f); }   // a new fill fades in from nothing
		e.advanceTime(1); e.render(V);
		GpuFrame f; e.gpuFrame(f);
		CHECK(f.arRegion && !f.arRegion->empty() && f.arSteps == 0);   // no light spill: no walking steps on the card
		{ std::vector<float> g; gpuReferenceArea(f, g); float c2[3]; CHECK(g.empty() || gpuAreaValue(f, g, 60, 60, c2) == 0); }   // and no spill from it
		float c[3];
		CHECK(gpuRegionValue(f, 180, 380, c) > 0.45f);           // room A's far corner, far beyond the radius
		CHECK(gpuRegionValue(f, 300, 200, c) == 0);              // room B: closed off
		e.removeObstacle(0, { 200, 180, 216, 220 }); e.render(V);   // the door opens
		GpuFrame f2; e.gpuFrame(f2);
		CHECK(gpuRegionValue(f2, 300, 200, c) < 0.05f && gpuRegionValue(f2, 180, 380, c) > 0.45f);   // the new room: not yet
		e.advanceTime(0.25); e.render(V);
		GpuFrame f3; e.gpuFrame(f3);
		const float half = gpuRegionValue(f3, 300, 200, c);
		CHECK(half > 0.15f && half < 0.35f && gpuRegionValue(f3, 180, 380, c) > 0.45f);   // half way; room A as it was
		CHECK(f3.arRegionVersion == f2.arRegionVersion && f3.arRegion == f2.arRegion);   // fading: the fill is not made or sent again
		e.advanceTime(0.3); e.render(V);
		GpuFrame f4; e.gpuFrame(f4);
		CHECK(gpuRegionValue(f4, 300, 200, c) > 0.45f && gpuRegionValue(f4, 180, 380, c) > 0.45f && !f4.arFading);   // both lit
		e.addObstacle(0, { 200, 180, 216, 220 }); e.render(V); { GpuFrame fc; e.gpuFrame(fc); }   // the door closes: room B fades out
		e.advanceTime(0.25); e.render(V);
		GpuFrame f4b; e.gpuFrame(f4b);
		const float closing = gpuRegionValue(f4b, 300, 200, c);
		CHECK(closing > 0.15f && closing < 0.35f && gpuRegionValue(f4b, 180, 380, c) > 0.45f);
		CHECK(e.areaFades().opened == 1 && e.areaFades().shut == 1 && e.areaFades().entered == 1);   // (DebugInformation: by cause)
		e.advanceTime(0.5); e.removeObstacle(0, { 200, 180, 216, 220 }); e.render(V); { GpuFrame fo; e.gpuFrame(fo); }
		e.advanceTime(1); e.render(V); { GpuFrame fo; e.gpuFrame(fo); }   // (open again)
		{   // the light's own object (its shadow caster) walking through a doorway it fills: no wall for its own fill, so
			// no closing and opening fades, and both rooms stay lit
			Engine p(400, 400, S(2));
			rooms(p, true);
			float ox = 150;
			auto box = [&](long, IRect& r) { r = { (int)ox - 12, 176, (int)ox + 12, 224 }; return true; };
			auto at = [&](long, float& x, float& y) { x = ox; y = 200; return true; };
			p.addCaster(5, 0); p.updateCastersRects(box);
			Light P = mk(1, 0, 0, 60); P.edge = 0; p.setLight(P); p.attach(1, 5, 0, 0, true); p.updateAttachments(at);
			p.setArea(1, 0.5f); p.setAreaFill(1, 0.5f);
			p.render(V); { GpuFrame g; p.gpuFrame(g); }
			p.advanceTime(1); p.render(V); { GpuFrame g; p.gpuFrame(g); }
			bool bothLit = true;
			for (ox = 150; ox <= 270; ox += 4) {
				p.updateCastersRects(box); p.updateAttachments(at); p.advanceTime(1.0 / 60); p.render(V);
				GpuFrame g; p.gpuFrame(g); float cc[3];
				if (gpuRegionValue(g, 60, 300, cc) < 0.45f || gpuRegionValue(g, 340, 300, cc) < 0.45f) bothLit = false;
			}
			CHECK(p.areaFades().shut == 0 && p.areaFades().opened == 0 && bothLit);
		}
		{   // a door opening next to the light's own object, which walks through, then the door closing behind it: the room
			// it left fades out evenly (its object moving in that frame is no door: it left a dark patch of its shape)
			Engine p(400, 400, S(2));
			rooms(p, false);
			float ox = 100;
			auto box = [&](long, IRect& r) { r = { (int)ox - 12, 188, (int)ox + 12, 212 }; return true; };
			auto at = [&](long, float& x, float& y) { x = ox; y = 200; return true; };
			p.addCaster(5, 0); p.updateCastersRects(box);
			Light P = mk(1, 0, 0, 400, 0, 0.2f); P.edge = 0; p.setLight(P); p.attach(1, 5, 0, 0, true); p.updateAttachments(at);
			p.setArea(1, 1); p.setAreaFill(1, 1.0f, true);
			p.render(V); { GpuFrame g; p.gpuFrame(g); }
			p.advanceTime(2); p.render(V); { GpuFrame g; p.gpuFrame(g); }
			float spread = 0;
			for (ox = 104; ox <= 300; ox += 4) {
				if (ox == 176) p.removeObstacle(0, { 200, 180, 216, 220 });
				if (ox == 252) p.addObstacle(0, { 200, 180, 216, 220 });
				p.updateCastersRects(box); p.updateAttachments(at); p.advanceTime(1.0 / 60); p.render(V);
				GpuFrame g; p.gpuFrame(g);
				if (ox <= 252) continue;
				float lo = 2, hi = -1;
				for (int x = 20; x < 196; x += 4) { const float cv = gpuRegionCover(g, (float)x, 200); lo = std::min(lo, cv); hi = std::max(hi, cv); }
				spread = std::max(spread, hi - lo);
			}
			CHECK(p.areaFades().opened == 1 && p.areaFades().shut == 1 && spread < 0.02f);
		}
		// a fade time of 0: at once; and a small change (a caster moving in the room) never fades
		e.setAreaFill(1, 0); e.addObstacle(0, { 200, 180, 216, 220 }); e.render(V);
		GpuFrame f5; e.gpuFrame(f5);
		CHECK(gpuRegionValue(f5, 300, 200, c) == 0);
		e.setAreaFill(1, 0.5f); e.addObstacle(0, { 100, 300, 108, 308 }); e.render(V);
		GpuFrame f6; e.gpuFrame(f6);
		CHECK(gpuRegionValue(f6, 150, 300, c) > 0.45f);          // still lit straight away
		// the pixel shader adds it: behind a wall in room A, where no ray reaches
		e.addObstacle(0, { 100, 0, 108, 150 }); e.render(V);
		GpuFrame f7; e.gpuFrame(f7);
		const int i = (int)((150 - f7.originX) / f7.pixel), j = (int)((40 - f7.originY) / f7.pixel);
		CHECK((int)(gpuReferencePixel(f7, i, j) >> 24) < 160);
		// nothing changed: the same fill, not made again
		e.advanceTime(1); e.render(V); GpuFrame f8; e.gpuFrame(f8);   // (after any fade has finished)
		GpuFrame f9; e.render(V); e.gpuFrame(f9);
		CHECK(f9.arRegion == f8.arRegion && f9.arRegionVersion == f8.arRegionVersion);
		// setting the effect is drawn at once (the light does not have to move)
		e.setArea(1, 0.2f); CHECK(e.render(V));
	}
	{   // the area grid snaps to blocks of cells: scrolling a little keeps the same grid, so the fill and walls are not made again
		Engine e(400, 400, S(2));
		e.addObstacle(0, { 200, 0, 216, 400 });
		Light L = mk(1, 60, 200, 50); L.edge = 0; e.setLight(L);
		e.setArea(1, 0.5f); e.setAreaFill(1, 0);
		View v = V; e.render(v); GpuFrame f0; e.gpuFrame(f0);
		CHECK(f0.arX % kAreaBlock == 0 && f0.arY % kAreaBlock == 0 && f0.arW % kAreaBlock == 0 && f0.arH % kAreaBlock == 0);
		int same = 0;
		for (int k = 1; k <= 8; ++k) {
			v.camX = k * 4; e.advanceTime(1.0 / 60); e.render(v);
			GpuFrame f1; e.gpuFrame(f1);
			same += f1.arX == f0.arX && f1.arW == f0.arW && f1.arRegionVersion == f0.arRegionVersion;
		}
		CHECK(same >= 7);
	}
	{   // walls not read yet count as closed: the fill never leaks round a room through them, and grows in once read
		Engine e(400, 400, S(2));
		e.addObstacle(0, { 200, 0, 216, 300 });                   // room A | room B; the wall's lower part (y 300..400) not read yet
		bool readAll = false;
		e.setAreaUnread([&](int px, int py) { return !readAll && py >= 300 && px >= 0 && px < 400 && py < 400; });
		Light L = mk(1, 60, 100, 50); L.edge = 0; e.setLight(L);
		e.setArea(1, 0.5f); e.setAreaFill(1, 0); e.render(V);
		GpuFrame f0; e.gpuFrame(f0); float c[3];
		CHECK(gpuRegionValue(f0, 100, 150, c) > 0.45f && gpuRegionValue(f0, 330, 150, c) == 0);   // room B stays dark
		e.addObstacle(0, { 200, 300, 216, 400 });                 // now read: the rest of the wall, and the space below
		readAll = true; e.areaTileRead({ 0, 300, 400, 400 }); CHECK(e.render(V));
		GpuFrame f1; e.gpuFrame(f1);
		CHECK(gpuRegionValue(f1, 100, 350, c) > 0.45f && gpuRegionValue(f1, 330, 150, c) == 0);
	}
	{   // a fade running while the grid moves (scrolled into the next block): its start moves with the grid
		Engine e(2000, 400, S(2));
		e.addObstacle(0, { 0, 196, 2000, 204 });                  // a long corridor wall
		Light L = mk(1, 200, 100, 300); L.edge = 0; e.setLight(L);
		e.setArea(1, 0.5f); e.setAreaFill(1, 1.0f);
		View v = V; e.render(v); GpuFrame f0; e.gpuFrame(f0);   // a new fill: fading in
		e.advanceTime(0.5); v.camX = 300; e.render(v); GpuFrame f1; e.gpuFrame(f1);
		CHECK(f1.arX != f0.arX && f1.arFading);
		float c[3];
		const float mid = gpuRegionValue(f1, 450, 100, c);       // half way everywhere: shown at the same place as before
		CHECK(mid > 0.15f && mid < 0.35f && gpuRegionValue(f1, 450, 300, c) == 0);
		const float edge = (f0.arX + f0.arW) * f0.arCell + 40;    // space that came into the grid during the fade: fading too
		const float late = gpuRegionValue(f1, edge, 100, c);
		CHECK(late > 0.15f && late < 0.35f);
	}
	{   // scrolling fast, walls read as the window moves: space read or scrolled in is part of the area as it is (in step
		// with its fade while it fades in, lit at once after); only entering another area fades
		const int FW = 4000, FH = 800;
		Engine e(FW, FH, S(1));
		std::vector<IRect> walls = { { 0, 0, FW, 40 }, { 0, FH - 40, FW, FH }, { 1000, 300, 1100, 600 }, { 2500, 100, 2600, 400 } };
		BackdropScanner sc; sc.reset(FW, FH, 8);
		auto hit = [&](int x, int y, int w, int h) { IRect r{ x, y, x + w, y + h }; for (auto& q : walls) if (q.intersects(r)) return true; return false; };
		e.setAreaUnread([&](int px, int py) { return sc.unread(px, py); });
		View v{ 0, 0, 800, 400 };
		float worstFirst = 0; int fadingLater = 0;
		auto frame = [&](int camX, float& lo, float& hi, GpuFrame& f) {
			v.camX = camX;
			sc.request(IRect{ v.camX - 256, -256, v.camX + 800 + 256, 400 + 256 });
			sc.step(e, hit, 100000);
			Light L = mk(1, v.camX + 300.0f, 70, 50); L.edge = 0; e.setLight(L);   // (above the walls: never inside one)
			e.setArea(1, 0.5f); e.setAreaFill(1, 1.0f);
			e.advanceTime(1.0 / 60); e.render(v);
			e.gpuFrame(f);
			lo = 9; hi = -1;
			if (!f.arRegion) return;
			GpuFrame g = f; g.arFading = false;
			for (int y = 60; y < 380; y += 40)
				for (int x = v.camX + 20; x < v.camX + 800; x += 40) {
					float c[3]; const float full = gpuRegionValue(g, (float)x, (float)y, c);
					if (full < 0.4f) continue;
					const float shown = gpuRegionValue(f, (float)x, (float)y, c) / full;
					lo = std::min(lo, shown); hi = std::max(hi, shown);
				}
		};
		for (int fr = 0; fr < 100; ++fr) {
			float lo, hi; GpuFrame f; frame(std::min(FW - 800, fr * 40), lo, hi, f);
			if (hi < 0) continue;
			if (fr < 58) worstFirst = std::max(worstFirst, hi - lo);   // the first second: one fade
			else if (fr > 62 && (lo < 0.99f || f.arFading)) ++fadingLater;   // later: space read or scrolled in is lit at once
		}
		CHECK(worstFirst < 0.05f);
		CHECK(fadingLater == 0);
		float lo, hi; GpuFrame f;
		for (int k = 0; k < 90; ++k) frame(FW - 800, lo, hi, f);     // stay: every fade ends
		CHECK(!f.arFading && lo > 0.99f);
		frame(FW - 1600, lo, hi, f);                               // back along the same area: no fade
		CHECK(lo > 0.99f && !f.arFading);
	}
	{   // entering another area: the old one fades out while the new one fades in, every time (back again too)
		Engine e(400, 400, S(2));
		e.addObstacle(0, { 200, 0, 216, 400 });                   // room A | room B, no way between

		auto at = [&](float x) { Light L = mk(1, x, 200, 40); L.edge = 0; e.setLight(L); e.setArea(1, 0.5f); e.setAreaFill(1, 0.5f); };
		auto show = [&](float wx, float wy) { e.render(V); GpuFrame f; e.gpuFrame(f); float c[3]; return gpuRegionValue(f, wx, wy, c); };
		at(100); show(0, 0); e.advanceTime(1);
		CHECK(show(60, 300) > 0.45f && show(330, 300) == 0);
		for (int k = 0; k < 2; ++k) {                               // into B and back into A, twice
			const float to = 300, from = 100;
			at(to); show(0, 0); e.advanceTime(0.25);
			const float in = show(to, 350), out = show(from, 350);
			CHECK(in > 0.15f && in < 0.35f && out > 0.15f && out < 0.35f);   // half way: in coming up, out going down
			e.advanceTime(0.5);
			CHECK(show(to, 350) > 0.45f && show(from, 350) == 0);
			at(from); show(0, 0); e.advanceTime(0.25);
			const float back = show(from, 350);
			CHECK(back > 0.15f && back < 0.35f);                    // back to where it was: fades again
			e.advanceTime(0.5); show(0, 0);
		}
	}
	{   // a sliding door (a caster moving a little every frame): the room behind it fades in once, smoothly
		Engine e(400, 400, S(2));
		e.addObstacle(0, { 200, 0, 216, 160 }); e.addObstacle(0, { 200, 240, 216, 400 });
		int dy = 0; e.addObstacle(0, { 200, 160, 216, 240 });     // the door
		Light L = mk(1, 60, 200, 40); L.edge = 0; e.setLight(L);
		e.setArea(1, 0.5f); e.setAreaFill(1, 1.0f);
		auto frame = [&](GpuFrame& f) { e.render(V); e.gpuFrame(f); };
		GpuFrame f; frame(f); e.advanceTime(2); frame(f);
		float last = 0; bool drop = false, popped = false;
		for (int k = 0; k < 60; ++k) {
			if (dy < 80) { e.removeObstacle(0, { 200, 160 - dy, 216, 240 - dy }); dy += 4; e.addObstacle(0, { 200, 160 - dy, 216, 240 - dy }); }
			e.advanceTime(1.0 / 60); frame(f);
			float c[3]; const float b = gpuRegionValue(f, 330, 300, c);
			if (b < last - 0.01f) drop = true;
			if (last < 0.05f && b > 0.2f) popped = true;
			last = b;
		}
		CHECK(!drop && !popped && last > 0.45f);
	}
	{   // a door opened, then (while the room behind it fades in) the light goes to another area: the room goes on
		// from as lit as it was, the rest of the area as well (no restart)
		Engine e(600, 400, S(2));
		e.addObstacle(0, { 200, 0, 216, 160 }); e.addObstacle(0, { 200, 240, 216, 400 });
		e.addObstacle(0, { 200, 160, 216, 240 });                 // the door: room A (0..200) | room Q (216..400)
		e.addObstacle(0, { 400, 0, 416, 400 });                   // room Q | area B (416..600), no way between

		auto at = [&](float x) { Light L = mk(1, x, 200, 40); L.edge = 0; e.setLight(L); e.setArea(1, 0.5f); e.setAreaFill(1, 1.0f); };
		const View V2{ 0, 0, 600, 400 };
		auto show = [&](float wx, float wy) { e.render(V2); GpuFrame f; e.gpuFrame(f); float c[3]; return gpuRegionValue(f, wx, wy, c); };
		at(100); show(0, 0); e.advanceTime(2); show(0, 0);
		e.removeObstacle(0, { 200, 160, 216, 240 }); show(0, 0);  // the door opens: Q fades in
		e.advanceTime(0.4);
		const float a0 = show(100, 350), q0 = show(300, 350);
		CHECK(a0 > 0.45f && q0 > 0.15f && q0 < 0.25f);
		at(500);                                                    // into area B
		const float a1 = show(100, 350), q1 = show(300, 350);
		CHECK(std::fabs(a1 - a0) < 0.02f && std::fabs(q1 - q0) < 0.02f);   // as they were
		e.advanceTime(0.3);
		const float a2 = show(100, 350), q2 = show(300, 350);
		CHECK(a2 < a1 - 0.05f && q2 < q1 && q2 > 0);              // both fading out from there
	}
	{   // turning back before a fade has finished: the new fade starts from what shows (no jump)
		Engine e(400, 400, S(2));
		e.addObstacle(0, { 200, 0, 216, 400 });                   // room A | room B

		auto at = [&](float x) { Light L = mk(1, x, 200, 40); L.edge = 0; e.setLight(L); e.setArea(1, 0.5f); e.setAreaFill(1, 1.0f); };
		auto show = [&](float wx, float wy) { e.render(V); GpuFrame f; e.gpuFrame(f); float c[3]; return gpuRegionValue(f, wx, wy, c); };
		at(100); show(0, 0); e.advanceTime(2);
		at(300); show(0, 0); e.advanceTime(0.3);                  // into B: 30 percent of the way
		const float a0 = show(100, 350), b0 = show(300, 350);
		CHECK(a0 > 0.3f && a0 < 0.4f && b0 > 0.1f && b0 < 0.2f);
		at(100);                                                    // back into A before it finished
		const float a1 = show(100, 350), b1 = show(300, 350);
		CHECK(std::fabs(a1 - a0) < 0.02f && std::fabs(b1 - b0) < 0.02f);   // the same as a moment ago
		GpuFrame g1; e.render(V); e.gpuFrame(g1); e.advanceTime(0.5);
		GpuFrame g2; e.render(V); e.gpuFrame(g2);
		CHECK(g1.arFading && g2.arFading && g2.arRegionVersion == g1.arRegionVersion && g2.arRegionFrom == g1.arRegionFrom && g2.arNow > g1.arNow);   // fading: only the clock moves
		const float a2 = show(100, 350), b2 = show(300, 350);
		CHECK(a2 > a1 + 0.05f && b2 < b1 - 0.02f);                // and on from there: A comes back, B goes
		e.advanceTime(1); CHECK(show(100, 350) > 0.45f && show(300, 350) == 0);
	}
	{   // back and forth before the fades finish, then scrolling fast: space scrolled in fades at its area's rate
		const int FW = 6000, FH = 800;
		Engine e(FW, FH, S(2));
		e.addObstacle(0, { 0, 0, FW, 40 }); e.addObstacle(0, { 0, FH - 40, FW, FH });
		e.addObstacle(0, { 600, 0, 616, FH });                    // room A (0..600) | room B (616..6000, long)

		View v{ 200, 0, 800, 400 };
		auto at = [&](float x) { Light L = mk(1, x, 200, 40); L.edge = 0; e.setLight(L); e.setArea(1, 0.5f); e.setAreaFill(1, 5.0f); };
		auto frame = [&](GpuFrame& f) { e.render(v); e.gpuFrame(f); };
		GpuFrame f;
		at(400); frame(f); e.advanceTime(6); frame(f);
		for (int k = 0; k < 3; ++k) {                              // B, A, B: each before the last fade finished
			at(k % 2 ? 400.0f : 800.0f); frame(f); e.advanceTime(0.7); frame(f);
		}
		float worst = 0;
		for (int fr = 0; fr < 60; ++fr) {                           // scroll right through B fast while it fades in
			v.camX = std::min(FW - 800, 200 + fr * 60);
			at(v.camX + 400.0f); e.advanceTime(1.0 / 60); frame(f);
			GpuFrame g = f; g.arFading = false;
			float lo = 9, hi = -1;
			for (int y = 60; y < 360; y += 40)
				for (int x = std::max(v.camX, 640) + 20; x < v.camX + 800; x += 40) {
					float c[3]; const float full = gpuRegionValue(g, (float)x, (float)y, c);
					if (full < 0.4f) continue;
					const float shown = gpuRegionValue(f, (float)x, (float)y, c) / full;
					lo = std::min(lo, shown); hi = std::max(hi, shown);
				}
			if (hi >= 0) worst = std::max(worst, hi - lo);
		}
		CHECK(worst < 0.05f);
	}
	{   // a light inside a wall while the grid scrolls gives no light (it is covered); coming out into another room fades
		// as entering it (once it kept its old area while there, read with the new grid's width: striped light, a crash)
		Engine e(3000, 400, S(2));
		e.addObstacle(0, { 0, 0, 3000, 40 }); e.addObstacle(0, { 0, 360, 3000, 400 });
		e.addObstacle(0, { 1000, 0, 1200, 400 });                 // a thick wall: room A (left), room B (right)

		auto at = [&](float x) { Light L = mk(1, x, 200, 40); L.edge = 0; e.setLight(L); e.setArea(1, 0.5f); e.setAreaFill(1, 0.5f); };
		View v{ 0, 0, 800, 400 };
		auto show = [&](float wx, float wy) { e.render(v); GpuFrame f; e.gpuFrame(f); float c[3]; return gpuRegionValue(f, wx, wy, c); };
		at(500); show(0, 0); e.advanceTime(1); CHECK(show(300, 200) > 0.45f);
		at(1100);                                                   // inside the wall
		for (int k = 0; k <= 12; ++k) { v.camX = 500 + k * 40; e.advanceTime(1.0 / 60); show(0, 0); }   // the grid moves on
		CHECK(show(900, 200) == 0 && show(1300, 200) == 0);       // covered: no light anywhere
		at(1400); show(0, 0); e.advanceTime(0.25);                 // out into room B
		const float in = show(1500, 200), out = show(900, 200);
		CHECK(in > 0.15f && in < 0.35f && out == 0);
	}
	{   // the wall grids move with the area grid as it scrolls (only the cells that came in are made): the same fill as
		// made afresh there, and the grid keeps one size
		auto scene = [](Engine& e) {
			e.addObstacle(0, { 0, 0, 3000, 40 }); e.addObstacle(0, { 0, 560, 3000, 600 });
			e.addObstacle(0, { 700, 100, 760, 600 }); e.addObstacle(0, { 1500, 0, 1560, 450 }); e.addObstacle(0, { 2200, 200, 2400, 260 });

		};
		auto light = [](Engine& e, float x) { Light L = mk(1, x, 300, 40); L.edge = 0; e.setLight(L); e.setArea(1, 0.5f); e.setAreaFill(1, 0); };
		Engine e(3000, 600, S(2)); scene(e);
		View v{ 0, 0, 800, 600 }; GpuFrame f; int sizes = 0, lastW = -1;
		for (int k = 0; k <= 40; ++k) {
			v.camX = k * 50; light(e, v.camX + 400.0f); e.render(v); e.gpuFrame(f);
			if (f.arW && f.arW != lastW) { ++sizes; lastW = f.arW; }   // (none while the light is inside a wall: covered)
		}
		Engine g(3000, 600, S(2)); scene(g); light(g, v.camX + 400.0f); g.render(v); GpuFrame gf; g.gpuFrame(gf);
		CHECK(f.arX == gf.arX && f.arW == gf.arW && f.arRegion && gf.arRegion && *f.arRegion == *gf.arRegion);
		CHECK(sizes == 1);
	}
	{   // urgent tiles (the walls of a light that waits for them) are read before the rest of the queue
		Engine e(4000, 400, S(2));
		BackdropScanner sc; sc.reset(4000, 400, 8);
		long tests = 0;
		auto hit = [&](int, int, int, int) { ++tests; return false; };
		sc.request(IRect{ 0, 0, 3000, 400 });                       // a lot queued first
		sc.request(IRect{ 3200, 0, 3456, 256 }, true);              // then the new light's reach, urgent
		CHECK(sc.hasUrgent() && !sc.readIn(IRect{ 3200, 0, 3456, 256 }, IRect{ 0, 0, 4000, 400 }));
		sc.step(e, hit, 4);                                          // a few tests: the urgent tiles only
		CHECK(!sc.hasUrgent() && sc.readIn(IRect{ 3200, 0, 3456, 256 }, IRect{ 0, 0, 4000, 400 }) && !sc.readIn(IRect{ 0, 0, 128, 128 }, IRect{ 0, 0, 4000, 400 }));
		sc.request(IRect{ 0, 0, 3000, 400 }, true); sc.clearUrgent(); CHECK(!sc.hasUrgent());
		while (!sc.idle()) sc.step(e, hit, 1000);
		CHECK(sc.readIn(IRect{ 0, 0, 2944, 400 }, IRect{ 0, 0, 4000, 400 }));   // (whole tiles inside the request)
	}
	{   // a new light waits until the walls in its reach are read (it never shines through walls not read yet)
		Engine e(400, 400, S(2));
		bool ready = false; int asked = 0;
		e.setWallsReady([&](const IRect& r) { ++asked; return ready && r.l <= 100 && r.r >= 300; });
		e.setLight(mk(1, 200, 200, 100));
		e.render(V);
		CHECK(e.lightsWaiting() == 1 && e.darknessAtWorld(200, 200) == 255 && asked > 0);   // not drawn yet
		ready = true; CHECK(e.render(V));
		CHECK(e.lightsWaiting() == 0 && e.darknessAtWorld(200, 200) < 255);
		ready = false; e.render(V); CHECK(e.darknessAtWorld(200, 200) < 255);   // once shown it stays
		e.setLight(mk(2, 60, 60, 40)); int frames = 0;           // walls never read: drawn after kMaxWallWait frames anyway
		while (e.lightsWaiting() > 0 || frames == 0) { e.render(V); if (++frames > 100) break; }
		CHECK(frames >= Engine::kMaxWallWait && frames <= Engine::kMaxWallWait + 2 && e.darknessAtWorld(60, 60) < 255);
	}
	{   // light amount at a point (Engine::lightLevel): the brightness the overlay shows there (0..1)
		Engine e(400, 400, S(2));
		e.setAmbient(0.1f);
		e.addObstacle(0, { 200, 0, 216, 400 });                   // a wall: the light's side | behind it
		Light L = mk(1, 100, 200, 150); L.edge = 0; e.setLight(L);
		Light M = mk(2, 300, 60, 80); M.edge = 0; e.setLight(M);   // another light, behind the wall
		e.render(V);
		auto overlay = [&](float wx, float wy) {                    // what the CPU twin of the shader draws there (1 - coverage)
 e.render(V); GpuFrame f; e.gpuFrame(f);
			const int i = (int)((wx - f.originX) / f.pixel), j = (int)((wy - f.originY) / f.pixel);
			return 1 - (gpuReferencePixel(f, i, j) >> 24) / 255.0f;
		};
		CHECK(std::fabs(e.lightLevel(380, 380) - 0.1f) < 0.01f);  // nothing reaches it: ambient
		CHECK(e.lightLevel(150, 200) > 0.3f && e.lightLevel(300, 200) < 0.11f);   // lit; behind the wall: ambient only
		for (float px : { 60.0f, 150.0f, 190.0f, 250.0f, 300.0f })   // as the screen shows it
			CHECK(std::fabs(e.lightLevel(px, 200) - overlay(px, 200)) < 0.03f);
		CHECK(std::fabs(e.lightLevel(300, 60) - overlay(300, 60)) < 0.03f);
		// one light only: no ambient, no other light
		CHECK(e.lightLevel(380, 380, 1) == 0 && e.lightLevel(300, 200, 1) == 0 && e.lightLevel(300, 60, 1) == 0);
		CHECK(e.lightLevel(300, 60, 2) > 0.5f && e.lightLevel(150, 200, 2) == 0);
		// an object's own shape does not shadow it (the player as a shadow caster): its hot spot lit, unless ignored
		e.addCaster(7, 0);
		e.updateCastersRects([](long, IRect& r) { r = { 140, 180, 172, 220 }; return true; });
		e.render(V);
		CHECK(e.lightLevel(156, 200, -1) < 0.11f);                 // inside the caster: its own shadow
		CHECK(e.lightLevel(156, 200, -1, 7) > 0.3f);               // ignoring itself: lit
		CHECK(e.lightLevel(190, 200) < 0.11f);                     // behind it: its shadow
		// a disabled light gives nothing
		Light Lo = L; Lo.enabled = false; e.setLight(Lo); e.render(V);
		CHECK(e.lightLevel(150, 200, 1) == 0);
	}
	// 16-bit floats read back from the card
	CHECK(gpuHalfToFloat(0x3C00) == 1.0f && gpuHalfToFloat(0x0000) == 0.0f && gpuHalfToFloat(0xC000) == -2.0f && gpuHalfToFloat(0x3555) > 0.333f && gpuHalfToFloat(0x3555) < 0.3334f);
	CHECK(gpuHalfToFloat(0x0001) > 5.9e-8f && gpuHalfToFloat(0x0001) < 6.0e-8f && gpuHalfToFloat(0x7BFF) == 65504.0f);
	{   // light amount with the area fill, light spill and bounced light (read back from the card) as the screen shows it
		Engine e(400, 400, S(2));
		e.addObstacle(0, { 200, 0, 216, 400 }); e.addObstacle(0, { 100, 100, 140, 140 });
		Light L = mk(1, 60, 200, 60); L.edge = 0; e.setLight(L);
		e.setArea(1, 0.4f); e.setAreaFill(1, 0); e.setSpill(1, 0.3f);
		e.setGlobalIllumination(0.8f, 160); e.render(V);
		GpuFrame f; e.gpuFrame(f);
		std::vector<float> gi, area; gpuReferenceGi(f, gi); gpuReferenceArea(f, area);
		Engine::GridCopy g; g.data = gi; g.x = f.giX; g.y = f.giY; g.w = f.giW; g.h = f.giH; g.cell = f.giCell; g.strength = f.giStrength; g.depth = f.giDepth;
		e.setGiReadback(g);
		Engine::GridCopy a; a.data = area; a.x = f.arX; a.y = f.arY; a.w = f.arW; a.h = f.arH; a.cell = f.arCell; a.fade = f.arFade;
		e.setSpillReadback(a);
		CHECK(e.takeLevelAsked() == false);
		int n = 0;
		for (float wx : { 30.0f, 90.0f, 150.0f, 180.0f, 250.0f })
			for (float wy : { 40.0f, 160.0f, 300.0f, 370.0f }) {
				const int i = (int)((wx - f.originX) / f.pixel), j = (int)((wy - f.originY) / f.pixel);
				const float screen = 1 - (gpuReferencePixel(f, i, j, nullptr, &gi, &area) >> 24) / 255.0f;
				CHECK(std::fabs(e.lightLevel(wx, wy) - screen) < 0.04f); ++n;
			}
		CHECK(n == 20 && e.takeLevelAsked() && !e.takeLevelAsked());   // (the renderer reads the grids back after a question)
		// soft shadows: the penumbra as the screen shows it
		Engine s2(400, 400, S(2));
		s2.addObstacle(0, { 150, 180, 170, 220 });
		{ Light K = mk(1, 60, 200, 300); K.edge = 0; s2.setLight(K); }
		s2.setShadowSoftness(1, 40); s2.render(V);
		GpuFrame sf; s2.gpuFrame(sf);
		for (float wy : { 170.0f, 180.0f, 190.0f, 200.0f, 230.0f, 250.0f }) {
			const int i = (int)((300 - sf.originX) / sf.pixel), j = (int)((wy - sf.originY) / sf.pixel);
			const float screen = 1 - (gpuReferencePixel(sf, i, j) >> 24) / 255.0f;
			CHECK(std::fabs(s2.lightLevel(300, wy) - screen) < 0.06f);
		}
		CHECK(e.lightLevel(150, 300) > e.lightLevel(150, 300, 1));     // the fill counts for all lights, not one
	}
	{   // a light without shadows: shines through a wall and from inside it, casts no rays; its area fill still stops there
		auto run = [](bool shadows, float lx, float area, float wx, float wy, float* level, int* rays, float height = 0) {
			Engine e(400, 400, S(2));
			e.addObstacle(0, { 180, 0, 260, 400 });
			Light L = mk(1, lx, 200, 200); L.edge = 0; L.falloff = 0.5f; L.height = height; e.setLight(L);
			if (area > 0) { e.setArea(1, area); e.setAreaFill(1, 0); }
			e.setShadows(1, shadows); e.render(V);
			GpuFrame f; e.gpuFrame(f);
			if (level) *level = e.lightLevel(wx, wy);
			if (rays) *rays = f.lights.empty() ? 0 : f.lights[0].rays;
			return (int)(gpuReferencePixel(f, (int)((wx - f.originX) / f.pixel), (int)((wy - f.originY) / f.pixel)) >> 24);
		};
		float lv; int rays;
		CHECK(run(true, 150, 0, 300, 200, &lv, &rays) == 255 && lv == 0 && rays > 0);
		CHECK(run(false, 150, 0, 300, 200, &lv, &rays) < 200 && lv > 0.2f && rays == 0);      // behind the wall
		CHECK(run(false, 150, 0, 220, 200, &lv, nullptr) < 200 && lv > 0.2f);                 // in the wall
		CHECK(run(false, 150, 0, 300, 200, &lv, &rays, 20) < 200 && lv > 0.2f && rays == 0);  // with a height too
		CHECK(run(true, 220, 0, 300, 200, &lv, nullptr) == 255 && lv == 0);                   // a light inside the wall
		CHECK(run(false, 220, 0, 300, 200, &lv, nullptr) < 200 && lv > 0.2f);
		CHECK(run(false, 150, 0.4f, 390, 20, &lv, nullptr) == 255 && run(false, 150, 0.4f, 10, 390, nullptr, nullptr) < 200);   // the fill, out of reach
		Engine e(400, 400, S(2));                                // switched while running: drawn again, both ways
		e.addObstacle(0, { 180, 0, 260, 400 });
		Light L = mk(1, 150, 200, 200); L.edge = 0; e.setLight(L); e.render(V);
		CHECK(e.darknessAtWorld(300, 200) == 255);
		CHECK(e.setShadows(1, false) && e.render(V) && e.darknessAtWorld(300, 200) < 255);
		CHECK(!e.render(V));
		CHECK(e.setShadows(1, true) && e.render(V) && e.darknessAtWorld(300, 200) == 255);
		CHECK(!e.setShadows(9, true));
		e.setWallsReady([](const IRect&) { return false; });     // new lights wait for unread walls, but not without shadows
		Light M = mk(2, 60, 60, 50); e.setLight(M); M.id = 3; M.shadows = false; e.setLight(M); e.render(V);
		CHECK(!e.lightShown(2) && e.lightShown(3));
	}
	{   // walls only: walls stay dark but for the edges that face the light; it casts no shadow and no rays, and never goes out
		auto at = [](Engine& e, float wx, float wy) {        // light on the picture (ambient 0) and the level there, alike
			GpuFrame f; e.gpuFrame(f);
			const float v = 1 - (gpuReferencePixel(f, (int)((wx - f.originX) / f.pixel), (int)((wy - f.originY) / f.pixel)) >> 24) / 255.0f;
			CHECK(f.lights.size() == 1 && f.lights[0].rays == 0 && f.lights[0].wallsOnly && std::fabs(e.lightLevel(wx, wy) - v) < 0.08f);
			return v;
		};
		auto make = [](Engine& e, float lx) { Light L = mk(1, lx, 200, 250); L.edge = 20; L.edgeFade = 0; L.falloff = 0.5f; e.setLight(L); CHECK(e.setShadows(1, 2)); };
		Engine e(400, 400, S(2));
		e.addObstacle(0, { 180, 0, 260, 400 });
		make(e, 120); e.render(V);
		CHECK(at(e, 150, 200) > 0.5f && at(e, 300, 200) > 0.3f);          // open space on both sides of the wall
		CHECK(at(e, 190, 200) > 0.4f && at(e, 220, 200) == 0 && at(e, 250, 200) == 0);   // its edge facing the light, its middle, its back
		make(e, 220); e.render(V);                                       // behind the wall: both sides lit, the wall dark
		CHECK(e.stats().lightsVisible == 1 && at(e, 150, 200) > 0.4f && at(e, 300, 200) > 0.4f);
		CHECK(at(e, 190, 200) == 0 && at(e, 220, 200) == 0 && at(e, 250, 200) == 0);
		make(e, 320); e.render(V);                                       // past it: the other edge
		CHECK(at(e, 190, 200) == 0 && at(e, 250, 200) > 0.4f && at(e, 150, 200) > 0.2f);
		CHECK(!e.render(V));
		e.addObstacle(0, { 290, 0, 400, 400 }); CHECK(e.render(V) && at(e, 350, 200) == 0);   // a new wall is dark, drawn at once
		e.setEdge(1, 0, 0); e.render(V); CHECK(at(e, 250, 200) == 0 && at(e, 150, 200) > 0.2f);   // depth 0: no lit edges
		e.setLayer(1, 2); e.render(V); CHECK(at(e, 220, 200) > 0.2f);     // walls of another Lumen layer are none for it
		e.setLensFlare(1, 1, 64, 6); { GpuFrame f; e.render(V); e.gpuFrame(f); CHECK(f.flares.size() == 1); }
		e.setLayer(1, 0); { GpuFrame f; e.render(V); e.gpuFrame(f); CHECK(f.flares.empty()); }   // its flare hides behind a wall
	}
	{   // ... on an object that casts shadows itself: that is lit, a wall it goes behind is not
		Engine e(400, 400, S(2));
		e.addBackdropCells({ { 30, 24 }, { 31, 24 }, { 30, 25 }, { 31, 25 }, { 30, 26 }, { 31, 26 } }, IRect{ 240, 192, 256, 216 });
		auto box = [](long, IRect& r) { r = { 180, 180, 260, 220 }; return true; };
		e.addCaster(7, 0); e.updateCastersRects(box);
		Light L = mk(1, 200, 200, 250); L.edge = 2; L.falloff = 0.5f; L.attachedObj = 7; e.setLight(L); e.setShadows(1, 2); e.render(V);
		CHECK(e.lightLevel(190, 200) > 0.5f && e.darknessAtWorld(190, 200) < 128);
		CHECK(e.lightLevel(250, 205) == 0 && e.darknessAtWorld(250, 205) == 255);
	}
	{   // ... where a house stands on a floor: with the light behind the house, its dark side is dark down to the floor
		Engine e(400, 400, S(2));
		std::vector<std::pair<int, int>> cells;
		const int c = S(2).cell;
		for (int y = 0; y < 400 / c; ++y) for (int x = 0; x < 400 / c; ++x) if (y * c >= 320 || (x * c >= 160 && x * c < 280 && y * c >= 120)) cells.push_back({ x, y });
		e.addBackdropCells(cells, IRect{ 0, 0, 400, 400 });
		Light L = mk(1, 60, 60, 700); L.edge = 16; L.falloff = 0.5f; e.setLight(L); e.setShadows(1, 2); e.render(V);
		CHECK(e.lightLevel(165, 140) > 0.2f && e.lightLevel(165, 300) > 0.1f && e.lightLevel(165, 324) > 0.1f);
		L.x = 300; e.setLight(L); e.setShadows(1, 2); e.render(V);
		for (int y = 140; y < 340; y += 4) CHECK(e.lightLevel(165, (float)y) < 0.01f && e.darknessAtWorld(165, (float)y) > 250);
		CHECK(e.lightLevel(220, 125) > 0.2f);
	}
	{   // ... and a light that rises over a roof lights it from the top inwards, never from inside
		Engine e(400, 400, S(2));
		std::vector<std::pair<int, int>> cells;
		const int c = S(2).cell;
		for (int y = 200 / c; y < 400 / c; ++y) for (int x = 40 / c; x < 200 / c; ++x) cells.push_back({ x, y });
		e.addBackdropCells(cells, IRect{ 0, 0, 400, 400 });
		float last = 0;
		for (int up = -40; up <= 160; up += 10) {
			Light L = mk(1, 300, 200.0f - up, 700); L.edge = 20; L.edgeFade = 0; L.falloff = 0.5f; e.setLight(L); e.setShadows(1, 2); e.render(V);
			for (float x : { 70.0f, 120.0f, 170.0f }) for (float y = 203; y < 216; y += 4) CHECK(e.lightLevel(x, y) >= e.lightLevel(x, y + 4) - 0.005f);
			if (up <= 0) CHECK(e.lightLevel(120, 205) < 0.01f);
			CHECK(e.lightLevel(120, 205) >= last - 0.02f); last = e.lightLevel(120, 205);
		}
		CHECK(last > 0.3f);
	}
	{   // ... and at a corner of a wall the lit strip on one side turns into the dark one without a line
		Engine e(400, 400, S(2));
		std::vector<std::pair<int, int>> cells;
		const int c = S(2).cell;
		for (int y = 200 / c; y < 400 / c; ++y) for (int x = 40 / c; x < 200 / c; ++x) cells.push_back({ x, y });
		e.addBackdropCells(cells, IRect{ 0, 0, 400, 400 });
		Light L = mk(1, 225, 60, 700); L.edge = 32; L.edgeFade = 0; L.falloff = 0.5f; e.setLight(L); e.setShadows(1, 2); e.render(V);
		CHECK(e.lightLevel(120, 228) > 0.3f && e.lightLevel(190, 300) < 0.25f && e.lightLevel(190, 203) > 0.3f);
		for (float x : { 178.0f, 186.0f, 194.0f }) for (float y = 204; y < 260; y += 2) { const float a = e.lightLevel(x, y), b = e.lightLevel(x, y + 2); CHECK(std::fabs(a - b) < 0.12f); }
	}
	{   // radius 0: nothing of the light is drawn; each shape gets it, and a later radius brings the shape back
		Engine e(400, 400, S(2));
		Light L = mk(1, 200, 200, 50); e.setLight(L);
		CHECK(e.setShape(1, SHAPE_RECTANGLE, 90, 30) && e.setRadius(1, 0) && e.find(1)->radius == 0);
		e.render(V); CHECK(e.darknessAtWorld(200, 200) == 255 && e.stats().lightsVisible == 0 && e.lightLevel(200, 200) == 0);
		e.setRadius(1, std::sqrt(9000.0f)); CHECK(std::fabs(e.find(1)->sx - 90) < 0.01f && std::fabs(e.find(1)->sy - 30) < 0.01f);
		for (int s : { (int)SHAPE_CIRCLE, (int)SHAPE_ELLIPSE, (int)SHAPE_RECTANGLE, (int)SHAPE_CONE }) {
			CHECK(e.setShape(1, s, 0, 0) && e.find(1)->radius == 0);
			e.render(V); CHECK(e.darknessAtWorld(200, 200) == 255);
			e.setRadius(1, 40); e.render(V); CHECK(e.find(1)->radius == 40 && (s == SHAPE_CONE || e.darknessAtWorld(202, 200) < 255));
		}
		CHECK(e.setShape(1, SHAPE_ELLIPSE, 0, 50) && e.find(1)->radius == 50);   // one radius 0: a line, as before
		e.setShape(1, SHAPE_CIRCLE, 0, 0); e.setArea(1, 0.5f); e.setAreaFill(1, 0); e.setPosition(1, -100, 200); e.render(V);
		CHECK(e.stats().lightsVisible == 1);                     // just off screen: its fill still counts
		e.setPosition(1, -300, 200); e.render(V); CHECK(e.stats().lightsVisible == 0);
	}
	{   // radius 0: only the even fill shows (the light itself is not drawn); else the fill plus the light
		auto run = [](bool light, float wx, float wy) {
			Engine e(400, 400, S(2));
			e.addObstacle(0, { 200, 0, 216, 400 });                // a wall: the room is 0..200
			e.addObstacle(0, { 120, 180, 140, 220 });              // a pillar
			Light L = mk(1, 60, 200, 300); L.edge = 0; L.falloff = 0.5f; e.setLight(L);
			e.setArea(1, 0.4f); e.setAreaFill(1, 0); if (!light) e.setRadius(1, 0); e.render(V);
			GpuFrame f; e.gpuFrame(f);
			return (int)(gpuReferencePixel(f, (int)((wx - f.originX) / f.pixel), (int)((wy - f.originY) / f.pixel)) >> 24);
		};
		CHECK(std::abs(run(false, 170, 200) - run(false, 60, 120)) <= 2);   // even: behind the pillar as in the open
		CHECK(run(true, 60, 120) < run(false, 60, 120) - 30);            // with the light itself: brighter near it
		CHECK(run(true, 170, 200) == run(false, 170, 200));             // in the pillar's shadow: the fill alone either way
		CHECK(run(false, 300, 200) == 255 && run(true, 300, 200) == 255);   // the room next door: dark either way
	}
	{   // a small wall change (a caster moving in the room) changes only its cells: sent alone, same as a full fill
		auto scene = [](Engine& e, int px) {
			e.addObstacle(0, { 200, 0, 216, 400 });
			e.addObstacle(0, { px, 100, px + 16, 116 });            // the "caster"
			Light L = mk(1, 60, 200, 50); L.edge = 0; e.setLight(L);
			e.setArea(1, 0.5f); e.setAreaFill(1, 0); e.render(V);
		};
		Engine e(400, 400, S(2)); scene(e, 100);
		GpuFrame f0; e.gpuFrame(f0);
		e.removeObstacle(0, { 100, 100, 116, 116 }); e.addObstacle(0, { 120, 100, 136, 116 }); e.render(V);
		GpuFrame f1; e.gpuFrame(f1);
		CHECK(f1.arRegionVersion == f0.arRegionVersion + 1 && f1.arBoxW > 0 && f1.arBoxW < f1.arW / 4 && f1.arBoxH < f1.arH / 4);
		Engine fresh(400, 400, S(2)); scene(fresh, 120);
		GpuFrame ff; fresh.gpuFrame(ff);
		CHECK(ff.arRegion && f1.arRegion && *ff.arRegion == *f1.arRegion);
		// in a small room, a caster moving every frame never starts a fade (only the cells round it change)
		Engine sm(400, 400, S(2));
		sm.addObstacle(0, { 0, 120, 120, 128 }); sm.addObstacle(0, { 120, 0, 128, 128 });   // a 120 x 120 room in the corner
		sm.addObstacle(0, { 30, 40, 46, 88 });                    // the caster (2 x 6 cells)
		{ Light L = mk(1, 20, 20, 50); L.edge = 0; sm.setLight(L); }
		sm.setArea(1, 0.5f); sm.setAreaFill(1, 0.5f); sm.render(V);
		{ GpuFrame t0; sm.gpuFrame(t0); }                          // the fill appears (fading in)
		sm.advanceTime(1); sm.render(V); GpuFrame s0; sm.gpuFrame(s0);
		int px = 30, partial = 0;
		for (int i = 0; i < 10; ++i) {                            // jumping 5 cells each frame: about 60 cells change
			sm.removeObstacle(0, { px, 40, px + 16, 88 }); px = px == 30 ? 70 : 30; sm.addObstacle(0, { px, 40, px + 16, 88 });
			sm.advanceTime(1.0 / 60); sm.render(V);
			GpuFrame s1; sm.gpuFrame(s1); partial += s1.arBoxW > 0;
			float c[3]; CHECK(gpuRegionValue(s1, 100, 100, c) > 0.45f);   // the room stays fully lit: no fade restarted
		}
		CHECK(partial >= 9);
		// a light right against a wall (its cell counts as wall): the fill starts beside it, and stays put frame after frame
		Engine wl(400, 400, S(2));
		wl.addObstacle(0, { 200, 0, 216, 400 });
		{ Light L = mk(1, 198, 200, 50); L.edge = 0; wl.setLight(L); }   // 2 px from the wall: its 8 px cell touches it
		wl.setArea(1, 0.5f); wl.setAreaFill(1, 0); wl.render(V);
		GpuFrame w0; wl.gpuFrame(w0); float c[3];
		CHECK(gpuRegionValue(w0, 100, 200, c) > 0.45f && gpuRegionValue(w0, 300, 200, c) == 0);
		std::uint64_t ver = w0.arRegionVersion;
		for (int i = 0; i < 5; ++i) { wl.advanceTime(1.0 / 60); wl.render(V); GpuFrame w1; wl.gpuFrame(w1); CHECK(w1.arRegionVersion == ver); }
		// and a light inside a wall (no open cell near): no fill, and nothing made again frame after frame
		Engine in(400, 400, S(2));
		in.addObstacle(0, { 100, 100, 300, 300 });
		{ Light L = mk(1, 200, 200, 50); L.edge = 0; in.setLight(L); }
		in.setArea(1, 0.5f); in.setAreaFill(1, 0.3f); in.render(V);
		GpuFrame n0; in.gpuFrame(n0);
		for (int i = 0; i < 5; ++i) { in.advanceTime(1.0 / 60); in.render(V); GpuFrame n1; in.gpuFrame(n1); CHECK(n1.arRegionVersion == n0.arRegionVersion); }
	}
	{   // depth into walls lights the walls as deep as asked: also with the rest hidden and in a narrow room
		auto run = [](float depth, bool hide, int roomH, float wx, float wy) {
			Engine e(600, 600, S(2));
			e.addObstacle(0, { 0, 0, 600, 200 }); e.addObstacle(0, { 0, 200 + roomH, 600, 600 });   // a corridor from y 200
			Light L = mk(1, 200, 200 + roomH * 0.5f, 100, 0, 0.7f); L.edge = depth; e.setLight(L); e.setRadius(1, 0);
			e.setArea(1, 1); e.setAreaFill(1, 0, hide); e.render({ 0, 0, 600, 600 });
			GpuFrame f; e.gpuFrame(f);
			const int c = (int)(gpuReferencePixel(f, (int)((wx - f.originX) / f.pixel), (int)((wy - f.originY) / f.pixel)) >> 24);
			CHECK(std::fabs(e.lightLevel(wx, wy) - (1 - c / 255.0f)) < 0.03f);   // the light amount agrees
			return c;
		};
		for (bool hide : { false, true })
			for (int roomH : { 96, 40, 24 }) {
				for (float d : { 4.0f, 20.0f, 40.0f, 60.0f }) CHECK(run(64, hide, roomH, 200, 200.0f + roomH + d) < 100);
				CHECK(run(64, hide, roomH, 200, 200.0f + roomH + 72) == 255);
				CHECK(run(24, hide, roomH, 200, 200.0f + roomH + 16) < 100 && run(24, hide, roomH, 200, 200.0f + roomH + 32) == 255);
				CHECK(run(0, hide, roomH, 200, 200.0f + roomH + 30) == 255);
			}
	}
	{   // fade of the depth into walls: full, then falling to nothing at the depth; round the corners; the same for all lights
		struct Out { int c; float level; };
		auto run = [](int kind, float depth, float fade, float wx, float wy, float tol = 0.05f) {   // kind 0: area light, 1: hides the rest, 2: the light itself
			Engine e(400, 400, S(2));
			e.addObstacle(0, { 0, 200, 400, 400 }); e.addObstacle(0, { 200, 0, 400, 200 });   // a room 0..200 x 0..200: a corner at 200, 200
			Light L = mk(1, 104, 104, 400, 0, 0.7f); L.falloff = 0; e.setLight(L); CHECK(e.setEdge(1, depth, fade));
			if (kind < 2) { e.setRadius(1, 0); e.setArea(1, 1); e.setAreaFill(1, 0, kind == 1); }
			e.render(V); GpuFrame f; e.gpuFrame(f);
			Out o; o.c = (int)(gpuReferencePixel(f, (int)((wx - f.originX) / f.pixel), (int)((wy - f.originY) / f.pixel)) >> 24);
			o.level = e.lightLevel(wx, wy);
			CHECK(std::fabs(o.level - (1 - o.c / 255.0f)) < tol);              // the light amount agrees
			return o;
		};
		for (int kind : { 0, 1, 2 }) {
			const float full = run(kind, 64, 0, 105, 205).level;
			CHECK(std::fabs(full - 0.7f) < 0.03f && std::fabs(run(kind, 64, 0, 105, 255).level - full) < 0.03f);   // no fade: a sharp end
			CHECK(std::fabs(run(kind, 64, 32, 105, 225).level - full) < 0.03f);                                  // before the fade
			CHECK(std::fabs(run(kind, 64, 32, 105, 249).level - full * 0.45f) < 0.06f);                          // the middle of it
			CHECK(run(kind, 64, 32, 105, 237).level > full * 0.86f && run(kind, 64, 32, 105, 259).level < full * 0.14f);   // a gentle start and end
			CHECK(run(kind, 64, 32, 105, 262).level < 0.08f && run(kind, 64, 32, 105, 275).level == 0);
			CHECK(std::fabs(run(kind, 64, 64, 105, 233).level - full * 0.48f) < 0.06f);                          // fade = depth: from the surface
			CHECK(std::fabs(run(kind, 32, 64, 105, 217).level - run(kind, 32, 32, 105, 217).level) < 1e-6f);     // more than the depth: as the depth
			CHECK(run(kind, 256, 0, 105, 395).level > full - (kind == 2 ? 0.1f : 0.03f));                        // as deep as 256
			CHECK(std::fabs(run(kind, 256, 256, 105, 329).level - full * 0.5f) < 0.07f);
		}
		// no fade: the true distance round a corner, not a square step; a fade rounds the corner off a little more
		CHECK(run(0, 64, 0, 241, 241).level > 0.6f && run(0, 64, 0, 251, 251).level == 0);
		CHECK(run(0, 64, 64, 223, 223, 0.2f).c >= run(0, 64, 64, 105, 233).c - 8);
	}
	{   // fade of the depth into walls: the steps of a stair melt into one slope
		auto ripple = [](float fade, float below) {   // the largest difference along a line below the steps, 0..255
			Engine e(800, 800, S(2));
			for (int i = 0; i < 16; ++i) e.addObstacle(0, { i * 32, 200 + i * 32, (i + 1) * 32, 800 });
			Light L = mk(1, 500, 100, 100, 0, 1.0f); e.setLight(L); e.setRadius(1, 0); e.setEdge(1, 64, fade); e.setArea(1, 1); e.setAreaFill(1, 0, true);
			e.render({ 0, 0, 800, 800 }); GpuFrame f; e.gpuFrame(f);
			int lo = 255, hi = 0;
			for (int i = 0; i < 64; i += 2) {
				const int c = (int)(gpuReferencePixel(f, (int)((200 + i - f.originX) / f.pixel), (int)((400 + i + below - f.originY) / f.pixel)) >> 24);
				lo = std::min(lo, c); hi = std::max(hi, c);
			}
			CHECK(lo > 10 && hi < 250);
			return hi - lo;
		};
		CHECK(ripple(64, 20) <= 14 && ripple(64, 40) <= 14 && ripple(64, 50) <= 14);
		// a straight wall keeps its distances
		CHECK(gpuDepthSmoothed(1) == 1 && std::fabs(gpuDepthSmoothed(0.2122f)) < 1e-3f && std::fabs(gpuDepthSmoothed(0.5401f) - 0.5f) < 0.01f);
	}
	{
		Engine e(400, 400, S(2)); Light L = mk(1, 100, 100, 100); L.edge = 20; e.setLight(L); e.render(V);
		CHECK(e.setEdge(1, 20, 10) && e.render(V) && !e.render(V) && e.find(1)->edgeFade == 10);                 // a new fade is drawn
		CHECK(e.setEdge(1, 1e30f, 1e30f) && e.find(1)->edge == kMaxWallDepth && e.find(1)->edgeFade == kMaxWallDepth);
		GpuFrame f; e.gpuFrame(f); CHECK(f.depthSteps == 0);                     // nothing fills open space: no depth map
	}
	{   // an area light reaches the frame's edges as bright as the middle (it had a dark rim there)
		for (bool hide : { false, true })
			for (int div : { 1, 2, 4 }) {
				Engine e(400, 400, S(div));
				Light L = mk(1, 200, 200, 100, 0, 0.7f); e.setLight(L); e.setRadius(1, 0); e.setArea(1, 1); e.setAreaFill(1, 0, hide);
				e.render(V); GpuFrame f; e.gpuFrame(f);
				auto at = [&](float wx, float wy) { return (int)(gpuReferencePixel(f, (int)((wx - f.originX) / f.pixel), (int)((wy - f.originY) / f.pixel)) >> 24); };
				const int m = at(200, 200);
				CHECK(m < 90);
				for (float k : { -2.0f, 1.0f, 5.0f, 9.0f, 20.0f })   // (just outside too: the picture is smoothed when shown larger)
					CHECK(std::abs(at(k, 200) - m) <= 1 && std::abs(at(399 - k, 200) - m) <= 1 && std::abs(at(200, k) - m) <= 1 && std::abs(at(200, 399 - k) - m) <= 1 && std::abs(at(k, k) - m) <= 1);
			}
	}
	{   // the walls' depth map: the shader's two passes find what gpuNearestOpen finds
		const int N = 40, R = 8; std::vector<int> g((size_t)N * N); unsigned s = 7;
		for (int& c : g) { s = s * 1103515245u + 12345u; c = (s >> 16) % 100 < 80; }
		auto solid = [&](int x, int y) { return x < 0 || y < 0 || x >= N || y >= N || g[(size_t)y * N + x] != 0; };
		auto column = [&](int x, int y, int sy) { for (int n = 0; n <= R; ++n) if (gpuOpenSource(solid, x, y + sy * n)) return n; return 0xFFFF; };
		bool same = true; int found = 0;
		for (int y = 0; y < N; ++y) for (int x = 0; x < N; ++x) for (int k = 0; k < 4; ++k) {
			const int sx = (k & 1) ? -1 : 1, sy = (k & 2) ? -1 : 1;
			long best = 0x7FFFFFFF; int bx = -1, by = -1, dx = -1, dy = -1;
			for (int n = 0; n <= R && n * n < best; ++n) { const int c = column(x + sx * n, y, sy); if (c != 0xFFFF && n * n + c * c < best) { best = n * n + c * c; bx = n; by = c; } }
			const bool any = gpuNearestOpen(solid, x, y, sx, sy, R, dx, dy);
			if (any != (bx >= 0) || (any && (dx != bx || dy != by))) same = false;
			found += any;
		}
		CHECK(same && found > 1000);
	}
	{   // hide lights not in the fill: a light in the room next door goes dark; the lit room and its walls keep theirs
		auto run = [](bool hide, float wx, float wy) {
			Engine e(400, 400, S(2));
			e.addObstacle(0, { 200, 0, 216, 400 });                // room A 0..200, room B 216..400
			Light A = mk(1, 60, 200, 100); A.edge = 0; e.setLight(A);
			Light B = mk(2, 300, 200, 150); B.edge = 0; e.setLight(B);
			e.setArea(1, 0.4f); e.setAreaFill(1, 0, hide); e.render(V);
			GpuFrame f; e.gpuFrame(f);
			CHECK(f.arHide == hide);
			return (int)(gpuReferencePixel(f, (int)((wx - f.originX) / f.pixel), (int)((wy - f.originY) / f.pixel)) >> 24);
		};
		CHECK(run(false, 300, 200) < 100 && run(true, 300, 200) == 255);   // light B: shown, or hidden
		CHECK(run(true, 60, 200) == run(false, 60, 200));                   // room A: the same
		CHECK(run(true, 100, 300) == run(false, 100, 300));                 // room A's fill: the same
	}
	{   // walls read after the fill was made (far from the light) are drawn at once, and the fill follows them
		Engine e(400, 400, S(2));
		Light L = mk(1, 60, 200, 50); L.edge = 0; e.setLight(L);
		e.setArea(1, 0.5f); e.setAreaFill(1, 0); e.render(V);
		GpuFrame f0; e.gpuFrame(f0); float c[3];
		CHECK(gpuRegionValue(f0, 330, 200, c) > 0.45f);
		e.addObstacle(0, { 200, 0, 216, 400 });                  // far beyond the light's radius
		CHECK(e.render(V));                                       // drawn again
		GpuFrame f1; e.gpuFrame(f1);
		CHECK(gpuRegionValue(f1, 330, 200, c) == 0 && gpuRegionValue(f1, 100, 200, c) > 0.45f);
	}
}

static void test_global_illumination() {
	// A wall from the top down to y 300 with a gap below; the light is left of it. Right of the wall, near the gap, no
	// direct light arrives, but light bounced off the wall's lit side comes round its end. A closed room gets none.
	auto build = [](Engine& e, float strength) {
		e.addObstacle(0, { 200, 0, 216, 300 });
		e.addObstacle(0, { 296, 16, 384, 24 }); e.addObstacle(0, { 296, 96, 384, 104 });   // a closed room: 296..384 x 16..104
		e.addObstacle(0, { 296, 16, 304, 104 }); e.addObstacle(0, { 376, 16, 384, 104 });
		Light L = mk(1, 100, 150, 320); L.edge = 0; L.falloff = 0.5f; e.setLight(L);
		e.setGlobalIllumination(strength, 200);
 e.render(V);
	};
	Engine off(400, 400, S(2)), on(400, 400, S(2));
	build(off, 0); build(on, 0.8f);
	GpuFrame f0, f1; off.gpuFrame(f0); on.gpuFrame(f1);
	CHECK(f0.giStrength == 0 && f0.giW == 0 && f1.giStrength > 0.79f && f1.giW > 0 && f1.giSteps == 200 / 8 && f1.giCell == 8);
	CHECK(f1.giX * f1.giCell <= f1.originX - 200 && (f1.giX + f1.giW) * f1.giCell >= f1.originX + f1.width * f1.pixel + 200);
	std::vector<float> gi0, gi1; gpuReferenceGi(f0, gi0); gpuReferenceGi(f1, gi1);
	CHECK(gi0.empty() && gi1.size() == (size_t)f1.giW * f1.giH * 4);
	auto cov = [](const GpuFrame& f, const std::vector<float>& gi, float wx, float wy) {
		const int i = (int)((wx - f.originX) / f.pixel), j = (int)((wy - f.originY) / f.pixel);
		return (int)(gpuReferencePixel(f, i, j, nullptr, gi.empty() ? nullptr : &gi) >> 24);
	};
	CHECK(cov(f0, gi0, 260, 280) == 255);                    // in the wall's shadow: no direct light
	CHECK(cov(f1, gi1, 260, 280) < 235);                     // bounced light came round the end of the wall
	CHECK(cov(f1, gi1, 340, 60) == 255 && cov(f0, gi0, 340, 60) == 255);   // nothing gets into the closed room
	CHECK(cov(f1, gi1, 150, 150) <= cov(f0, gi0, 150, 150) + 1); // in the light it only adds (dither: 1 step)
	for (int x = 150; x < 200; x += 2) CHECK(cov(f1, gi1, (float)x, 150) <= cov(f0, gi0, (float)x, 150) + 1);   // no dark rim beside the wall
	CHECK(cov(f1, gi1, 392, 130) >= 248);                    // about the reach round the corner: faded out
	// a long reach takes bigger cells, so the light always fades out within the steps (no edge where they run out)
	{
		on.setGlobalIllumination(0.8f, 1024); on.render(V);
		GpuFrame f; on.gpuFrame(f);
		CHECK(f.giSteps <= 48 && f.giCell == 24 && std::fabs(std::pow(f.giDecay, f.giReach / f.giCell) - kGiFloor) < 1e-3f);
		on.setGlobalIllumination(5, 99999); CHECK(on.giStrength() == 1 && on.giReach() == 2048);
		on.setGlobalIllumination(0.8f, 200); on.render(V);
	}
	{   // sampling maps the brightness left at the reach to 0, and grows smoothly above it
		GpuFrame f; f.giW = 1; f.giH = 1; f.giCell = 8; f.giX = 0; f.giY = 0;
		std::vector<float> g = { kGiFloor, kGiFloor, kGiFloor, kGiFloor };
		float o[4]; gpuGiSample(f, g, 4, 4, o); CHECK(o[3] == 0);
		g = { 0.1f, 0.1f, 0.1f, 0.1f }; gpuGiSample(f, g, 4, 4, o); CHECK(o[3] > 0.04f && o[3] < 0.06f && std::fabs(o[0] - o[3]) < 1e-6f);
		g = { 1, 1, 1, 1 }; gpuGiSample(f, g, 4, 4, o); CHECK(std::fabs(o[3] - 1) < 1e-6f);
	}
	{   // bounced light at low precision (almost white, almost 1) leaves a fully lit picture as it is
		GpuFrame f; f.width = f.height = 4; f.pixel = 2; f.giW = f.giH = 4; f.giCell = 8; f.giStrength = 1;
		std::vector<float> g;
		for (int k = 0; k < 16; ++k) { g.push_back(0.996f); g.push_back(1); g.push_back(0.998f); g.push_back(1); }
		const std::uint32_t p = gpuReferencePixel(f, 1, 1, nullptr, &g);
		CHECK((p >> 24) == 0 && ((p >> 16) & 0xFF) >= 253 && ((p >> 8) & 0xFF) >= 254 && (p & 0xFF) >= 254);
		f.ambient = 0.5f; g.assign(64, 0);
		for (int k = 0; k < 16; ++k) { g[k * 4] = 0.2f; g[k * 4 + 1] = 0.25f; g[k * 4 + 2] = 0.25f; g[k * 4 + 3] = 0.25f; }   // a real tint still tints
		const std::uint32_t q = gpuReferencePixel(f, 1, 1, nullptr, &g);
		CHECK((q >> 24) > 0 && ((q >> 16) & 0xFF) < ((q >> 8) & 0xFF));
	}
	{   // inside a thick wall the bounced light reaches the lights' depth into walls from its open side, not deeper
		Engine t(400, 400, S(2)), t0(400, 400, S(2));
		for (Engine* e : { &t, &t0 }) {
			e->addObstacle(0, { 250, 100, 350, 300 });
			e->addObstacle(0, { 100, 330, 350, 340 });          // a floor below: lit, it bounces light at the block's lower part
			Light L = mk(1, 150, 200, 320); L.edge = 16; e->setLight(L);
		}
		t.setGlobalIllumination(1, 200); t.render(V); t0.render(V);
		GpuFrame f, g0; t.gpuFrame(f); t0.gpuFrame(g0); std::vector<float> gi, none; gpuReferenceGi(f, gi);
		CHECK(cov(f, gi, 300, 200) == cov(g0, none, 300, 200));   // 50 px deep: nothing
		CHECK(cov(f, gi, 300, 290) < cov(g0, none, 300, 290));    // 10 px above the open space under it: lit
		CHECK(f.giDepth == 16);
		t.setEdge(1, 4); t0.setEdge(1, 4); t.render(V); t0.render(V);   // a shallower depth into walls: bounced light follows it
		GpuFrame f2, g2; t.gpuFrame(f2); t0.gpuFrame(g2); gpuReferenceGi(f2, gi);
		CHECK(f2.giDepth == 4 && cov(f2, gi, 300, 290) == cov(g2, none, 300, 290));   // 10 px is deeper than 4
		t.setGiDepth(12); t.render(V); { GpuFrame f3; t.gpuFrame(f3); CHECK(f3.giDepth == 12); }   // its own depth instead of the lights'
		t.setGiDepth(-1); t.render(V);
		CHECK(cov(f2, gi, 300, 302) < cov(g2, none, 300, 302));   // 2 px inside the wall (cells of 8 px end at 304): lit
	}
	{   // the spreading is nearly round: from one bright cell, the brightness at the same distance hardly depends on direction
		GpuFrame f; f.giW = f.giH = 81; f.giCell = 8; f.giSteps = 40; f.giDecay = std::exp(std::log(0.05f) / 40);
		std::vector<float> g((size_t)81 * 81 * 4, 0.0f), next;
		g[((size_t)40 * 81 + 40) * 4 + 3] = 1; g[((size_t)40 * 81 + 40) * 4 + 0] = 1;
		for (int s2 = 0; s2 < f.giSteps; ++s2) { gpuGiStep(f, g, next); g.swap(next); }
		auto dist = [&](int x, int y) { const float a = g[((size_t)y * 81 + x) * 4 + 3]; return std::log(a) / std::log(f.giDecay); };   // in cells
		const float d0 = dist(40 + 24, 40), d45 = dist(40 + 17, 40 + 17), d27 = dist(40 + 21, 40 + 11);   // all about 24 cells away
		CHECK(std::fabs(d45 - d0) / d0 < 0.05f && std::fabs(d27 - d0) / d0 < 0.05f);
	}
	{   // the fade has no kinks at cell edges: its slope changes smoothly along a line
		Engine t(400, 400, S(2));
		t.addObstacle(0, { 0, 0, 400, 16 });
		Light L = mk(1, 200, 60, 50); L.edge = 0; t.setLight(L); t.setGlobalIllumination(1, 300); t.render(V);
		GpuFrame f; t.gpuFrame(f); std::vector<float> gi; gpuReferenceGi(f, gi);
		float prev = -1, prevSlope = 0, worst = 0;
		for (int y = 120; y < 300; y += 2) {
			float s4[4]; gpuGiSample(f, gi, 200, (float)y, s4);
			if (prev >= 0) { const float slope = s4[3] - prev; if (y > 124) worst = std::max(worst, std::fabs(slope - prevSlope)); prevSlope = slope; }
			prev = s4[3];
		}
		CHECK(worst < 0.004f);
	}
	// walls stop the spreading even where they are thinner than a grid cell
	{
		Engine t(400, 400, S(2));
		t.addObstacle(0, { 200, 0, 202, 400 });             // 2 px thick, from top to bottom
		Light L = mk(1, 100, 200, 320); L.edge = 0; t.setLight(L); t.setGlobalIllumination(1, 200); t.render(V);
		GpuFrame f; t.gpuFrame(f); std::vector<float> gi; gpuReferenceGi(f, gi);
		CHECK(cov(f, gi, 250, 200) == 255);
	}
}

static void test_dust_and_streaks() {
	// Haze streaks and dust (graphics card shading only): their values, their look in gpuReferencePixel, redrawing.
	Engine e(800, 800, S(2));
	Light L = mk(1, 400, 400, 300); L.edge = 0; L.falloff = 0.1f; e.setLight(L);
	e.render(View{ 0, 0, 800, 800 });
	GpuFrame f0; e.gpuFrame(f0);
	bool zero = true; for (float v : f0.lights[0].fx) zero = zero && v == 0;
	CHECK(zero);                                                         // neither: nothing for the card (it skips them)
	e.advanceTime(0.1); CHECK(!e.render(View{ 0, 0, 800, 800 }));       // and no redrawing for the time
	// streaks need haze: without it they send nothing
	e.setHazeStreaks(1, 0.8f); e.render(View{ 0, 0, 800, 800 });
	GpuFrame f1; e.gpuFrame(f1); CHECK(f1.lights[0].fx[0] == 0);
	e.setHaze(1, 0.5f); e.render(View{ 0, 0, 800, 800 });
	GpuFrame f2; e.gpuFrame(f2); CHECK(f2.lights[0].fx[0] > 0.79f && f2.lights[0].fx[1] == 0);
	{   // streaks: the haze thicker and thinner round the light, about as much in all
		const GpuLight& G = f2.lights[0];
		float lo = 9, hi = 0, sum = 0; const int n = 720;
		for (int k = 0; k < n; ++k) {
			const float a = k * 6.2831853f / n, m = gpuStreaks(G, 400 + 100 * std::cos(a), 400 + 100 * std::sin(a));
			lo = std::min(lo, m); hi = std::max(hi, m); sum += m;
		}
		CHECK(lo < 0.5f && hi > 1.5f && std::fabs(sum / n - 1) < 0.2f);
		GpuLight flat = G; flat.fx[0] = 0; CHECK(gpuStreaks(flat, 450, 420) == 1);
	}
	e.advanceTime(0.1); CHECK(e.render(View{ 0, 0, 800, 800 }));        // streaks drift: drawn again as time passes
	GpuFrame f3; e.gpuFrame(f3); CHECK(f3.lights[0].fx[11] != f2.lights[0].fx[11]);
	e.setHaze(1, 0); e.setHazeStreaks(1, 0);
	// dust: 2 per 100 x 100 pixels, 3 pixels, drifting right at 10 px/s
	CHECK(e.setDust(1, 2, 3, 3, 10, 10, 0, 1.0f) && !e.setDust(99, 2, 3, 3, 10, 10, 0, 1));
	e.render(View{ 0, 0, 800, 800 });
	GpuFrame fa; e.gpuFrame(fa);
	const GpuLight& D = fa.lights[0];
	CHECK(D.fx[1] == 1 && D.fx[2] == 3 && D.fx[3] == 3 && std::fabs(D.fx[10] - 100 * std::sqrt(1.5f)) < 0.01f);
	{   // about the density asked for: summed coverage over 600 x 600 pixels = particles x their area x their brightness
		float sum = 0;
		for (int y = 100; y < 700; ++y) for (int x = 100; x < 700; ++x) sum += gpuDust(D, x + 0.5f, y + 0.5f, 1.0f);
		const float expect = 2 * 36 * 3.14159f * 1.5f * 1.5f * 0.7f;   // 72 particles, radius 1.5, brightness 0.4..1
		CHECK(sum > expect * 0.6f && sum < expect * 1.4f);
	}
	{   // the same size whatever the light's size, and lit only where the light reaches
		Light big = mk(1, 400, 400, 390); big.edge = 0; big.falloff = 0.1f; e.setLight(big);
		e.setDust(1, 2, 3, 3, 10, 10, 0, 1.0f);
		e.render(View{ 0, 0, 800, 800 }); GpuFrame fb; e.gpuFrame(fb);
		CHECK(fb.lights[0].fx[10] == D.fx[10] && fb.lights[0].fx[2] == 3);
		e.addObstacle(0, { 500, 300, 520, 500 });                       // a wall: its shadow to the right
		e.render(View{ 0, 0, 800, 800 }); GpuFrame fw; e.gpuFrame(fw);
		GpuFrame plain = fw; for (auto& g : plain.lights) for (float& v : g.fx) v = 0;
		int litDiff = 0, shadowDiff = 0, outDiff = 0;
		for (int j = 0; j < 400; ++j) for (int i = 0; i < 400; ++i) {
			const float wx = fw.originX + (i + 0.5f) * fw.pixel, wy = fw.originY + (j + 0.5f) * fw.pixel;
			if (gpuReferencePixel(fw, i, j) == gpuReferencePixel(plain, i, j)) continue;
			const float dx = wx - 400, dy = wy - 400;
			if (dx * dx + dy * dy > 395.0f * 395.0f) ++outDiff;
			else if (wx > 540 && std::fabs(wy - 400) < 60) ++shadowDiff;
			else ++litDiff;
		}
		CHECK(litDiff > 50 && shadowDiff == 0 && outDiff == 0);
	}
	{   // drifting right: the layers' offsets grow along x, none along y
		e.advanceTime(2); e.render(View{ 0, 0, 800, 800 }); GpuFrame fd; e.gpuFrame(fd);
		CHECK(fd.lights[0].fx[4] > 0 && std::fabs(fd.lights[0].fx[5]) < 1e-3f && fd.lights[0].fx[4] < fd.lights[0].fx[8] + 1e-3f);
		// no direction: they float about where they are (no drift, the wobble turns)
		e.setDust(1, 2, 3, 3, 10, 10, -1, 1.0f); e.render(View{ 0, 0, 800, 800 }); GpuFrame fn; e.gpuFrame(fn);
		CHECK(fn.lights[0].fx[4] == 0 && fn.lights[0].fx[5] == 0 && fn.lights[0].fx[12] != 0);
	}
	{   // after hours of play the values stay small (wrapped), so the card's floats keep their precision
		e.advanceTime(36000); e.setDust(1, 2, 3, 3, 50, 80, 45, 1.0f); e.render(View{ 0, 0, 800, 800 }); GpuFrame fh; e.gpuFrame(fh);
		CHECK(std::fabs(fh.lights[0].fx[8]) <= fh.lights[0].fx[10] * kFxWrap && fh.lights[0].fx[12] >= 0 && fh.lights[0].fx[12] < 6.3f);
	}
	// values kept in range
	e.setDust(1, -5, 9, 2, 30, 10, 90, 2.0f);
	const Light* q = e.find(1);
	CHECK(q->dust == 0 && q->dustSizeMin == 2 && q->dustSizeMax == 9 && q->dustSpeedMin == 10 && q->dustSpeedMax == 30 && q->dustBrightness == 1);
	CHECK(!q->effectsMove());                                            // no density: nothing moves
}

static void test_light_effects() {
	// Soft shadow and haze, in the graphics card's shading (gpuReferencePixel; the shader mirrors it line for line).
	auto frameFor = [](float soft, float haze, GpuFrame& f, Engine& e) {
		e.addObstacle(0, { 190, 150, 210, 170 });                // a small block right of the light: a shadow behind it
		Light L = mk(1, 120, 160, 300); L.edge = 0; L.falloff = 0.1f; e.setLight(L);   // nearly flat: shadows show clearly
		e.setShadowSoftness(1, soft); e.setHaze(1, haze);
 e.render(V); e.gpuFrame(f);
	};
	auto cov = [](const GpuFrame& f, float wx, float wy) {   // darkness coverage (0..255) at a frame pixel
		const int i = (int)((wx - f.originX) / f.pixel), j = (int)((wy - f.originY) / f.pixel);
		return (int)(gpuReferencePixel(f, i, j) >> 24);
	};
	Engine hard(400, 400, S(2)), soft(400, 400, S(2));
	GpuFrame fh, fs; frameFor(0, 0, fh, hard); frameFor(12, 0, fs, soft);
	CHECK(fs.lights.size() == 1 && fs.lights[0].shadowSoft == 12 && fh.lights[0].shadowSoft == 0);
	// far behind the block, across the shadow's edge: hard jumps from lit to dark, soft passes through shades between
	int hardMid = 0, softMid = 0;
	for (int y = 70; y <= 250; y += 2) {   // the block fills cells 184..216 x 144..176: at x 330 its shadow spans y 107..213
		const int a = cov(fh, 330, (float)y), b = cov(fs, 330, (float)y);
		if (a > 40 && a < 215) ++hardMid;
		if (b > 40 && b < 215) ++softMid;
	}
	CHECK(softMid > hardMid + 4);
	CHECK(cov(fs, 330, 160) > 200);                          // the middle of the shadow stays dark
	CHECK(std::abs(cov(fs, 150, 100) - cov(fh, 150, 100)) <= 1);   // open ground with no wall near: unchanged
	// right behind the block the edge stays sharp (it widens with the distance from the wall)
	int nearMidSoft = 0, farMidSoft = 0;
	for (int y = 110; y <= 210; y += 2) { const int b = cov(fs, 222, (float)y); if (b > 40 && b < 215) ++nearMidSoft; }
	for (int y = 70; y <= 250; y += 2) { const int b = cov(fs, 330, (float)y); if (b > 40 && b < 215) ++farMidSoft; }
	CHECK(nearMidSoft < farMidSoft);
	// haze: a veil of the light's colour over lit parts (more coverage, its colour), none over the shadow
	Engine hz(400, 400, S(2)); GpuFrame fz; frameFor(0, 0.6f, fz, hz);
	CHECK(fz.lights[0].haze > 0.59f && fz.lights[0].haze < 0.61f);
	CHECK(cov(fz, 150, 160) > cov(fh, 150, 160) + 40);       // near the light: veiled
	CHECK(std::abs(cov(fz, 330, 160) - cov(fh, 330, 160)) <= 1);   // in the shadow: unchanged
	{   // the veil takes the light's colour
		Engine hc(400, 400, S(2)); hc.addObstacle(0, { 190, 150, 210, 170 });
		Light L = mk(1, 120, 160, 260); L.edge = 0; L.color = 0xFF2000; hc.setLight(L); hc.setHaze(1, 0.8f); hc.render(V);
		GpuFrame f; hc.gpuFrame(f);
		const std::uint32_t p = gpuReferencePixel(f, (int)((140 - f.originX) / f.pixel), (int)((160 - f.originY) / f.pixel));
		CHECK(((p >> 16) & 0xFF) > ((p >> 8) & 0xFF) + 60);    // red over green
	}
	// the setters clamp
	CHECK(soft.setShadowSoftness(1, 999) && soft.find(1)->shadowSoftness == 255 && soft.setHaze(1, -2) && soft.find(1)->haze == 0);
	CHECK(!soft.setShadowSoftness(42, 5) && !soft.setHaze(42, 0.5f));
}

static void test_light_images() {
	const View W{ 0, 0, 400, 400 };
	auto img = [](auto fn, int size = kLightImageSize) { auto im = std::make_shared<LightImage>(); im->size = size;
		im->mips.assign(1, std::vector<std::uint32_t>((size_t)size * size));
		for (int y = 0; y < size; ++y) for (int x = 0; x < size; ++x) im->mips[0][(size_t)y * size + x] = fn(x * kLightImageSize / size, y * kLightImageSize / size);
		im->buildMips();
		static std::uint64_t uid = 1; im->uid = uid++; return std::shared_ptr<const LightImage>(im); };
	auto bar = img([](int x, int) { return (x >= 56 && x < 72) ? 0xFF000000u : 0x00FFFFFFu; });   // a black vertical bar, transparent around
	auto red = img([](int, int) { return 0xFFFF0000u; });
	auto lit = [&](Engine& e, float x, float y) { return e.darknessAtWorld(x, y) < 200; };
	{   // a black mask that covers the light blocks it right up to the image's edge, at every level (no line of light)
		auto black = img([](int, int) { return 0xFF000000u; });
		for (float lod : { 0.0f, 2.0f, 5.0f }) for (float u : { 0.001f, 0.999f }) {
			float s[4]; sampleLightImage(*black, u, 0.5f, lod, false, s); CHECK(s[3] > 0.99f);
			sampleLightImage(*black, 0.5f, u, lod, false, s); CHECK(s[3] > 0.99f);
		}
		float s[4]; sampleLightImage(*black, 1.01f, 0.5f, 0, false, s); CHECK(s[3] == 0);   // outside: transparent
	}
	{
		Engine e(400, 400, S(2)); e.setLight(mk(1, 200, 200, 150));
		CHECK(e.setMask(1, 0, bar)); e.render(W);
		CHECK(!lit(e, 200, 140) && !lit(e, 200, 260) && lit(e, 140, 200) && lit(e, 260, 200));   // the bar runs up and down
		e.setRotation(1, 90); e.render(W);                                          // turned: the bar lies across
		CHECK(lit(e, 200, 140) && !lit(e, 140, 200) && !lit(e, 260, 200));
		e.setMask(1, 0, nullptr); e.render(W);
		CHECK(lit(e, 140, 200) && lit(e, 200, 140));
	}
	{
		Engine e(400, 400, S(2)); e.setLight(mk(1, 200, 200, 150));
		e.setProjection(1, 0, red); e.render(W);
		CHECK(e.colorInUse());
		const uint32_t px = pixelAt(e, 210, 210);
		CHECK(((px >> 16) & 0xFF) > 150 && (px & 0xFF) < 60);                       // red where the light falls
	}
	{   // a new image needs no new rays on the card
		Engine gpu(400, 400, S(2));
		gpu.addObstacle(0, { 260, 150, 270, 260 });
		gpu.setLight(mk(1, 200, 200, 150)); gpu.setMask(1, 0, bar); gpu.setRotation(1, 30);
		gpu.setLight(mk(2, 120, 300, 100)); gpu.setProjection(2, 0, red); gpu.setShape(2, SHAPE_CONE, 100, 120);
		gpu.render(W);
		GpuFrame f; gpu.gpuFrame(f);
		CHECK(f.lights[0].layers[0].img == bar.get() && f.lights[1].layers[2].img == red.get());
		const auto v0 = f.lights[0].hitsVersion;
		gpu.setMask(1, 0, red); CHECK(gpu.render(W));                                // picture changed...
		GpuFrame f2; gpu.gpuFrame(f2);
		CHECK(f2.lights[0].hitsVersion == v0 && f2.lights[0].layers[0].img == red.get());   // ...rays kept
	}
	auto hbar = img([](int, int y) { return (y >= 56 && y < 72) ? 0xFF000000u : 0x00FFFFFFu; });   // across
	{   // two masks multiply: both bars block
		Engine e(400, 400, S(2)); e.setLight(mk(1, 200, 200, 150));
		e.setMask(1, 0, bar); e.setMask(1, 1, hbar); e.render(W);
		CHECK(!lit(e, 200, 140) && !lit(e, 140, 200) && lit(e, 160, 160));
		e.setMask(1, 1, nullptr); e.render(W);                                    // slot 1 removed: the first stays
		CHECK(!lit(e, 200, 140) && lit(e, 140, 200));
		e.setMask(1, 1, hbar); e.setMask(1, -1, nullptr); e.render(W);            // -1: both removed
		CHECK(lit(e, 200, 140) && lit(e, 140, 200));
		CHECK(!e.setMask(9, 0, bar) && !e.setImagePosition(9, 0, 0, 1, 0) && !e.setImageRotation(9, 0, 0, 0) && !e.setImageMotion(9, 0, 0, 1, 0, 0) && !e.setImageScale(9, 0, 0, 1, 1) && !e.setImageTiling(9, 0, 0, true));
	}
	{   // position (pixels), rotation and scale; over time with motion. Tiling off: one image, transparent around it
		Engine e(400, 400, S(2)); e.setLight(mk(1, 200, 200, 150));
		e.setMask(1, 0, bar); e.setImageTiling(1, 0, 0, false);
		e.setImagePosition(1, 0, 0, -75, 0); e.render(W);                         // a quarter of the light to the left
		CHECK(lit(e, 200, 140) && !lit(e, 125, 140));                             // (300 px light: a quarter = 75 px)
		e.setImagePosition(1, 0, 0, 0, 0); e.setImageMotion(1, 0, 0, 150, 0, 0); e.render(W);   // from the middle, half the light per second
		CHECK(!lit(e, 200, 140));
		e.advanceTime(0.5); CHECK(e.render(W));                                   // a moving image keeps being drawn
		CHECK(lit(e, 200, 140) && !lit(e, 275, 140));                             // moved a quarter to the right
		float x, y, r; e.find(1)->masks[0].at(e.clock(), x, y, r);
		CHECK(std::fabs(x - 75) < 0.01f && y == 0 && r == 0);
		e.setImageMotion(1, 0, 0, 150, 0, 90);                                    // turning 90 per second too: the position stays
		e.find(1)->masks[0].at(e.clock(), x, y, r); CHECK(std::fabs(x - 75) < 0.01f);
		e.setImagePosition(1, 0, 0, 0, 0); e.setImageMotion(1, 0, 0, 0, 0, 90); e.advanceTime(1.0); e.render(W);   // back in the middle, turned 90: across
		CHECK(lit(e, 200, 140) && !lit(e, 140, 200));
		GpuFrame q; e.render(W); e.gpuFrame(q);
		CHECK(!q.lights[0].layers[0].wrap && std::fabs(q.lights[0].layers[0].sinA - 1) < 1e-3f);
		e.setImageRotation(1, 0, 0, 0); e.setImageMotion(1, 0, 0, 0, 0, 0);
		e.setImageScale(1, 0, 0, 0.25f, 0.25f); e.render(W);               // a quarter the size, one image: one bar
		CHECK(!lit(e, 200, 170) && lit(e, 150, 170) && lit(e, 250, 170));       // (the image: 162 to 238)
		e.setImageTiling(1, 0, 0, true); CHECK(e.render(W));                // tiled: a bar every quarter of the light
		CHECK(!lit(e, 200, 170) && !lit(e, 125, 170) && !lit(e, 275, 170) && lit(e, 160, 170));
		e.setImageScale(1, 0, 0, 2, 2); e.render(W);                       // twice the size: the bar twice as wide
		CHECK(!lit(e, 225, 170) && lit(e, 270, 170));
	}
	{   // tiled by default: a red projection that moves and turns covers the whole light, no plain light at its edges
		for (int shape : { SHAPE_CIRCLE, SHAPE_RECTANGLE }) for (int slot : { 0, 1 }) {
			Engine e(400, 400, S(2)); e.setLight(mk(1, 200, 200, 150)); if (shape == SHAPE_RECTANGLE) e.setShape(1, shape, 150, 90);
			e.setProjection(1, slot, red); e.setImageMotion(1, 1, slot, 40, -25, 20);
			auto plain = [&] { int n = 0; for (int y = 60; y < 340; y += 6) for (int x = 60; x < 340; x += 6) { const uint32_t c = pixelAt(e, x, y); if ((c & 0xFF) > 60) ++n; } return n; };
			int seen = 0;
			for (int k = 0; k < 6; ++k) { e.advanceTime(1.7); e.render(W); seen += plain(); }
			CHECK(seen == 0);
			e.setImageTiling(1, 1, slot, false); e.render(W); CHECK(plain() > 20);          // one image: plain light beside it
			e.setProjection(1, slot, nullptr); CHECK(e.find(1)->projs[slot].tile);          // removed: a new one tiles again
		}
	}
	{   // in the middle and unturned nothing of a copy shows: the image's opposite edges do not blend at the light's edge
		Engine e(400, 400, S(2)); e.setLight(mk(1, 200, 200, 150)); e.setMask(1, 0, bar); e.render(W);
		GpuFrame q; e.gpuFrame(q); CHECK(!q.lights[0].layers[0].wrap);
		e.setImageScale(1, 0, 0, 1, 0.5f); e.render(W); e.gpuFrame(q); CHECK(q.lights[0].layers[0].wrap);
		e.setImageScale(1, 0, 0, 1, 1); e.setImageRotation(1, 0, 0, 5); e.render(W); e.gpuFrame(q); CHECK(q.lights[0].layers[0].wrap);
	}
	{   // the image stays in the middle of the light and turns around its hot spot
		auto off = std::const_pointer_cast<LightImage>(img([](int x, int) { return (x >= 56 && x < 72) ? 0xFF000000u : 0x00FFFFFFu; }));
		off->hotX = 0.375f;                                         // an eighth left of the middle: at 162.5 (300 px image)
		Engine e(400, 400, S(2)); e.setLight(mk(1, 200, 200, 150));
		e.setMask(1, 0, off); e.setImageTiling(1, 0, 0, false); e.render(W);
		CHECK(!lit(e, 200, 170) && lit(e, 150, 170));               // placed as always: the bar in the middle
		e.setImageRotation(1, 0, 0, 180); e.render(W);           // half round the hot spot: the bar 75 px left of it... at 125
		CHECK(lit(e, 200, 170) && !lit(e, 125, 170));
		CHECK(e.darknessAtWorld(300, 170) < 240);                   // (the image moved left: transparent beyond it, no streaks)
	}
	{   // the five sizes: the same picture at any quality; a big image on a small light is sampled from a smaller copy
		for (int size : { 32, 64, 256, 512 }) {
			Engine e(400, 400, S(2)); e.setLight(mk(1, 200, 200, 150));
			e.setMask(1, 0, img([](int x, int) { return (x >= 56 && x < 72) ? 0xFF000000u : 0x00FFFFFFu; }, size)); e.render(W);
			CHECK(!lit(e, 200, 140) && lit(e, 140, 200) && lit(e, 260, 200));
		}
		auto big = img([](int, int) { return 0xFFFFFFFFu; }, 512);
		CHECK(big->mips.size() == 10 && big->mips.back().size() == 1 && big->bytes() > 512u * 512 * 4);
		CHECK(lightImageLod(512, 20, 20, 2) > 4 && lightImageLod(32, 200, 200, 2) == 0);
	}
	{   // two layers of each kind, sizes and movement: the light amount reads what the card shades
		Engine gpu(400, 400, S(2));
		gpu.addObstacle(0, { 260, 150, 270, 260 });
		gpu.setLight(mk(1, 200, 200, 150)); gpu.setMask(1, 0, bar); gpu.setMask(1, 1, img([](int, int y) { return (y >= 56 && y < 72) ? 0xFF000000u : 0x00FFFFFFu; }, 64));
		gpu.setImagePosition(1, 0, 1, 30, 0); gpu.setImageMotion(1, 0, 1, 60, 30, 30); gpu.setImageRotation(1, 0, 1, 10); gpu.setImageScale(1, 0, 1, 0.7f, 1.2f);
		gpu.setLight(mk(2, 120, 300, 100)); gpu.setProjection(2, 0, red); gpu.setProjection(2, 1, img([](int x, int) { return x < 64 ? 0xFF00FF00u : 0x00000000u; }, 256));
		gpu.setImageMotion(2, 1, 1, 0, 60, 0); gpu.setImageScale(2, 1, 0, 1.5f, 1.5f); gpu.setImageTiling(2, 1, 0, false); gpu.setImageRotation(2, 1, 0, 25);
		gpu.advanceTime(0.7);
		gpu.render(W);
		GpuFrame f; gpu.gpuFrame(f);
		CHECK(f.lights.size() == 2 && f.lights[0].layers[1].img && f.lights[1].layers[3].img);
		// light amounts count them too
		const float shown = 1 - (gpuReferencePixel(f, (int)((200 - f.originX) / f.pixel), (int)((150 - f.originY) / f.pixel)) >> 24) / 255.0f;
		CHECK(std::fabs(gpu.lightLevel(200, 150) - shown) < 0.04f);
	}
}

static void test_gpu_frame() {
	auto build = [](Engine& e) {
		e.addObstacle(0, { 240, 100, 256, 300 });
		e.addObstacle(1, { 100, 60, 140, 100 });
		std::vector<std::pair<int, int>> bd; for (int cy = 280 / 8; cy < 300 / 8; ++cy) for (int cx = 60 / 8; cx < 120 / 8; ++cx) bd.push_back({ cx, cy });
		e.addBackdropCells(bd, IRect{ 60, 280, 120, 300 });
		Light a = mk(1, 200, 200, 150); a.edge = 6; e.setLight(a);
		Light b = mk(2, 120, 150, 110, 1, 0.8f); b.color = 0xFF3010; b.falloff = 1.5f; e.setLight(b);
		Light c = mk(3, 330, 330, 90); c.color = 0x40A0FF; e.setLight(c);
		e.setAmbient(0.12f); e.setAmbientColor(0x101830);
	};
	for (int div : { 1, 2 }) {
		Engine gpu(400, 400, S(div));
		build(gpu);
		CHECK(gpu.render(V));
		GpuFrame f; gpu.gpuFrame(f);
		CHECK(f.width == gpu.mapWidth() && f.height == gpu.mapHeight() && f.lights.size() == 3 && f.fillMask && f.maskW > 0);
		CHECK(f.lights[0].rays > 0 && f.lights[0].solidMask == 0x8001 && f.lights[1].solidMask == 0x8002);
		{   // lit where the lights are, dark in the corner far from them, the wall's shadow behind it
			auto alphaAt = [&](float x, float y) { return (int)(gpuReferencePixel(f, (int)((x - f.originX) / f.pixel), (int)((y - f.originY) / f.pixel)) >> 24); };
			CHECK(alphaAt(200, 200) < 60 && alphaAt(20, 390) > 200 && alphaAt(290, 200) > alphaAt(200, 200) + 60);
		}
		{   // tile culling (what the shader does) gives exactly the same pixels, visiting fewer lights
			GpuTiles t; gpuBuildTiles(f, t);
			CHECK(t.tilesX == (f.width + kGpuTile - 1) / kGpuTile && t.ranges.size() == (size_t)t.tilesX * t.tilesY * 2);
			int diff = 0; long visits = 0;
			for (int j = 0; j < f.height; ++j)
				for (int i = 0; i < f.width; ++i) {
					if (gpuReferencePixel(f, i, j, &t) != gpuReferencePixel(f, i, j)) ++diff;
					visits += t.ranges[((size_t)(j / kGpuTile) * t.tilesX + i / kGpuTile) * 2 + 1];
				}
			CHECK(diff == 0);
			CHECK(visits < (long)f.width * f.height * 3);         // fewer than all 3 lights per pixel on average
		}
	}
	// GPU mode: a light moving only re-casts its own rays; nothing changes -> no new frame
	Engine e(400, 400, S(2));
	e.addObstacle(0, { 240, 100, 256, 300 });
	e.setLight(mk(1, 200, 200, 150)); e.setLight(mk(2, 100, 100, 50));
	e.render(V);
	GpuFrame f1; e.gpuFrame(f1);
	const auto v1 = f1.lights[1].hitsVersion, m1 = f1.maskVersion;
	CHECK(!e.render(V));
	e.setPosition(1, 210, 200); CHECK(e.render(V) && e.stats().lightsRecomputed == 1);
	GpuFrame f2; e.gpuFrame(f2);
	CHECK(f2.lights[1].hitsVersion == v1 && f2.lights[0].hitsVersion != f1.lights[0].hitsVersion && f2.maskVersion == m1);
	e.addObstacle(0, { 300, 300, 310, 310 }); e.render(V);
	GpuFrame f3; e.gpuFrame(f3);
	CHECK(f3.maskVersion != m1);                              // the obstacle mask is sent again only when the grid changed
	// a light moved after render() and before gpuFrame() (an action between Handle and Display): the frame keeps the
	// position its rays were cast from, so the shadows stay attached to their casters until the next render
	e.setPosition(1, 260, 200);
	GpuFrame f4; e.gpuFrame(f4);
	CHECK(f4.lights[0].x == 210 && f4.lights[0].hitsVersion == f3.lights[0].hitsVersion);
	e.render(V);
	GpuFrame f5; e.gpuFrame(f5);
	CHECK(f5.lights[0].x == 260 && f5.lights[0].hitsVersion != f4.lights[0].hitsVersion);
	{   // obstacle changes patch the GPU mask: only the changed boxes, and the result equals a full rebuild
		e.addObstacle(0, { 100, 300, 120, 320 }); e.render(V);
		GpuFrame p1; e.gpuFrame(p1);
		CHECK(!p1.maskFull && p1.maskUpdates.size() == 1 && p1.maskVersion == f5.maskVersion + 1);
		const GpuFrame::Box b = p1.maskUpdates[0];
		CHECK(b.w == 3 && b.h == 3 && b.x == 96 / 8 - p1.maskX && b.y == 296 / 8 - p1.maskY);   // 8 px cells: 96..120 x 296..320
		// the box's cells, filled straight from the grids, hold the new wall; a block fill equals cell-by-cell reads
		std::vector<std::uint16_t> box((size_t)b.w * b.h);
		p1.fillMask(b.x, b.y, b.w, b.h, box.data());
		CHECK(box[(size_t)1 * b.w + 1] & 1);
		bool same = true;
		for (int y = 0; y < b.h; ++y) for (int x = 0; x < b.w; ++x) same &= box[(size_t)y * b.w + x] == p1.maskAt(b.x + x, b.y + y);
		CHECK(same);
		std::vector<std::uint16_t> edge(16, 7);              // a block running off the map is zero outside it
		p1.fillMask(p1.maskW - 2, 0, 4, 4, edge.data());
		CHECK(edge[2] == 0 && edge[3] == 0 && edge[15] == 0);
		e.setGpuRays(true); e.render(V);   // forces a full rebuild
		GpuFrame p2; e.gpuFrame(p2);
		CHECK(p2.maskFull && p2.maskW == p1.maskW && p2.maskAt(b.x + 1, b.y + 1) == box[(size_t)1 * b.w + 1]);
		e.setGpuRays(false); e.render(V); { GpuFrame again; e.gpuFrame(again); CHECK(again.maskFull); }
		e.removeObstacle(0, { 100, 300, 120, 320 }); e.render(V);
		GpuFrame p3; e.gpuFrame(p3);
		CHECK(!p3.maskFull && p3.maskUpdates.size() == 1 && p3.maskAt(110 / 8 - p3.maskX, 310 / 8 - p3.maskY) == 0);
		GpuFrame p4; e.gpuFrame(p4);
		CHECK(p4.maskVersion == p3.maskVersion && p4.maskUpdates.empty());   // nothing new: same version
	}
}

static void test_uniform_scroll() {
	Engine e(2000, 2000, S());
	e.setAmbient(0.3f);
	View v = V;
	CHECK(e.render(v) && e.uniformOutput());
	v.camX += 40; v.camY += 24;
	CHECK(!e.render(v));                                     // ambient only: scrolling recomposes nothing
	CHECK(e.originPxX() <= v.camX && e.originPxX() + e.mapWidth() * 2 >= v.camX + v.width);   // the window still moves
	e.setLight(mk(1, v.camX + 100.0f, v.camY + 100.0f, 80));
	CHECK(e.render(v) && !e.uniformOutput());                // a light: composed again
	v.camX += 40;
	CHECK(e.render(v));                                      // and scrolling recomposes again
	e.removeLight(1);
	CHECK(e.render(v) && e.uniformOutput());
	e.setAmbient(0.6f); v.camX += 40;
	CHECK(e.render(v) && e.darknessAtWorld(v.camX + 10.0f, v.camY + 10.0f) <= 103);   // a changed ambient still shows
	e.render(v); v.camY += 30;
	CHECK(!e.render(v));                                     // ambient only again: scrolling recomposes nothing
}

static void test_mask_decoders() {
	// alpha plane with padded rows
	const int w = 5, h = 3, pitch = 8;
	std::vector<std::uint8_t> a((size_t)pitch * h, 77);
	const char* rows[3] = { "X....", ".X.X.", "....X" };
	for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) a[(size_t)y * pitch + x] = rows[y][x] == 'X' ? 200 : 0;
	auto m = maskFromAlpha(a.data(), pitch, w, h, 1);
	CHECK(m && m->w == 5 && m->h == 3 && m->at(0, 0) && !m->at(1, 0) && m->at(3, 1) && m->at(4, 2) && !m->at(4, 1));
	CHECK(!maskFromAlpha(a.data(), pitch, w, h, 201));        // nothing reaches the threshold: empty -> box
	std::vector<std::uint8_t> full((size_t)pitch * h, 255);
	CHECK(!maskFromAlpha(full.data(), pitch, w, h));          // fully opaque -> box
	CHECK(!maskFromAlpha(a.data(), 4, w, h));                 // pitch smaller than the width: refused
	// 1-bit masks: 20 pixels wide -> 2 words (4 bytes) per row
	const int bw = 20, bh = 2, stride = 4;
	std::vector<std::uint8_t> bits((size_t)stride * bh, 0);
	auto setBit = [&](int x, int y, bool lsb) {
		const unsigned bit = lsb ? (1u << (x & 15)) : (0x8000u >> (x & 15));
		bits[(size_t)y * stride + (x >> 4) * 2] |= (std::uint8_t)(bit & 0xFF);
		bits[(size_t)y * stride + (x >> 4) * 2 + 1] |= (std::uint8_t)(bit >> 8);
	};
	setBit(0, 0, false); setBit(17, 1, false);
	auto b = maskFromBits(bits.data(), bits.size(), bw, bh, stride, MASK_WORD_MSB);
	CHECK(b && b->at(0, 0) && b->at(17, 1) && !b->at(1, 0) && !b->at(15, 0) && !b->at(16, 1));
	auto bl = maskFromBits(bits.data(), bits.size(), bw, bh, stride, MASK_LSB);   // read with another bit order: mirrored per word
	CHECK(bl && bl->at(15, 0) && !bl->at(0, 0));
	auto bi = maskFromBits(bits.data(), bits.size(), bw, bh, stride, MASK_WORD_MSB, true);
	CHECK(bi && !bi->at(0, 0) && bi->at(1, 0));
	CHECK(!maskFromBits(bits.data(), bits.size() - 1, bw, bh, stride, MASK_WORD_MSB));      // data shorter than stride x height: refused
	CHECK(!maskFromBits(bits.data(), bits.size(), bw, bh, 2, MASK_WORD_MSB));               // stride too small for the width
	// byte-packed rows (stride between w/8 and 2 words): leftmost pixel is the high bit of its byte
	std::vector<std::uint8_t> bytes = { 0x80, 0x00, 0x01, 0x00, 0x00, 0x00 };   // 3 bytes per row: (0,0) and (23,0)
	auto bb = maskFromBits(bytes.data(), bytes.size(), 24, 2, 3);
	CHECK(bb && bb->at(0, 0) && bb->at(23, 0) && !bb->at(7, 0));
	// the same 16-bit-word mask read as byte-high-bit-first: the pixels land 8 places away (what split shapes in Fusion)
	auto wrong = maskFromBits(bits.data(), bits.size(), bw, bh, stride, MASK_BYTE_MSB);
	CHECK(wrong && !wrong->at(0, 0) && wrong->at(8, 0));
	// layout detection from a known picture: dots at (3,0) and (20,1) on a 32 x 2 image
	const std::vector<std::pair<int, int>> dots = { { 3, 0 }, { 20, 1 } };
	for (int layout : { MASK_WORD_MSB, MASK_LSB, MASK_BYTE_MSB })
		for (int inv = 0; inv < 2; ++inv) {
			std::vector<std::uint8_t> d(8, inv ? 0xFF : 0);
			for (auto& p : dots) {
				std::uint8_t* row = &d[(size_t)p.second * 4];
				unsigned byte, bit;
				if (layout == MASK_LSB) { byte = p.first >> 3; bit = 1u << (p.first & 7); }
				else if (layout == MASK_BYTE_MSB) { byte = p.first >> 3; bit = 0x80u >> (p.first & 7); }
				else { const unsigned wb = 0x8000u >> (p.first & 15); byte = (p.first >> 4) * 2 + (wb > 0xFF ? 1 : 0); bit = wb > 0xFF ? wb >> 8 : wb; }
				row[byte] ^= (std::uint8_t)bit;
			}
			bool gotInv = !inv;
			CHECK(detectMaskLayout(d.data(), d.size(), 32, 2, 4, dots, &gotInv) == layout && gotInv == (inv != 0));
		}
	std::vector<std::uint8_t> junk(8, 0x5A); bool ji;
	CHECK(detectMaskLayout(junk.data(), junk.size(), 32, 2, 4, dots, &ji) == -1);
}

static void test_lens_flare() {
	// Lens flare: none unless asked for; a glow at the light and ghosts on the line through the view's middle; none when the
	// light is covered by an object or far outside the view.
	auto frame = [](float flare, float lx, bool cover, GpuFrame& f, Engine*& keep) {
		Engine::Settings s = S(2); s.cell = 2;
		keep = new Engine(800, 400, s);
		Engine& e = *keep;
		if (cover) {
			auto m = std::make_shared<PixelMask>(); m->w = 40; m->h = 40; m->opaque.assign(1600, 1);
			e.addCaster(5, 0);
			e.updateCasters([&](long, CasterInfo& ci) { ci.rect = IRect{ (int)lx - 20, 180, (int)lx + 20, 220 }; ci.mask = m; ci.shapeKey = 1; return true; });
		}
		Light l = mk(1, lx, 200, 300); l.edge = 0; e.setLight(l);
		if (flare > 0) CHECK(e.setLensFlare(1, flare, 64, 6));
 e.render(View{ 0, 0, 800, 400 });
		e.gpuFrame(f);
	};
	auto px = [](const GpuFrame& f, float wx, float wy) { return gpuReferencePixel(f, (int)((wx - f.originX) / f.pixel), (int)((wy - f.originY) / f.pixel)); };
	Engine* e0; Engine* e1;
	GpuFrame off, on;
	frame(0, 100, false, off, e0); frame(1, 100, false, on, e1);
	CHECK(off.flares.empty());
	CHECK(on.flares.size() == 1 && on.flares[0].strength > 0.9f);
	CHECK(!e1->setLensFlare(99, 1, 64, 6));                     // no such light
	CHECK(px(on, 104, 200) != px(off, 104, 200));                // the glare at the light
	CHECK(px(on, 460, 200) != px(off, 460, 200));                // a ghost: t 1.2 on the line to the view's middle (400, 200)
	CHECK(px(on, 700, 200) != px(off, 700, 200));                // the far ghost (t 2)
	CHECK(px(on, 600, 350) == px(off, 600, 350));                // off the line: unchanged
	delete e0; delete e1;
	GpuFrame covered, outside;
	frame(1, 100, true, covered, e0); frame(1, -400, false, outside, e1);
	CHECK(covered.flares.empty());                               // behind an object: no flare
	CHECK(outside.flares.empty());                               // far outside the view: none
	delete e0; delete e1;
}

static void test_emissive() {
	// Emissive light: the light comes from the whole shape of an object. A bar 200 x 10, red on the left, blue on the right.
	std::vector<std::uint32_t> px(200 * 10);
	for (int y = 0; y < 10; ++y) for (int x = 0; x < 200; ++x) px[(size_t)y * 200 + x] = 0xFF000000u | (x < 100 ? 0xFF0000u : 0x0000FFu);
	auto im = makeEmissiveImage(px.data(), 200, 10, 0.5f, 0.5f);
	CHECK(im && im->size == 256 && im->srcW == 200 && im->srcH == 10);
	CHECK(im && (im->px()[128 * 256 + 128] >> 24) == 255);             // on the shape: distance 0
	CHECK(im && im->average == 0xFF00FF);                              // half red, half blue: at full strength
	std::vector<std::uint32_t> clear(16 * 16, 0);
	CHECK(!makeEmissiveImage(clear.data(), 16, 16, 0.5f, 0.5f));      // nothing solid: no shape
	std::vector<std::uint32_t> dot(64 * 64, 0); dot[32 * 64 + 32] = 0xFFFFFFFFu; dot[32 * 64 + 33] = 0xFFFFFFFFu;
	dot[33 * 64 + 32] = 0xFFFFFFFFu; dot[33 * 64 + 33] = 0xFFFFFFFFu;
	auto di = makeEmissiveImage(dot.data(), 64, 64, 0.5f, 0.5f);       // distances: a corner is about 45 pixels from the dot
	CHECK(di && std::fabs((1 - (di->px()[0] >> 24) / 255.0f) * di->distRange - 45.3f) < 2.5f);

	auto frame = [&](Engine& e, GpuFrame& f) { e.render(View{ 0, 0, 800, 400 }); e.gpuFrame(f); };
	auto cov = [](const GpuFrame& f, float wx, float wy) { return (int)(gpuReferencePixel(f, (int)((wx - f.originX) / f.pixel), (int)((wy - f.originY) / f.pixel)) >> 24); };
	auto rgb = [](const GpuFrame& f, float wx, float wy) { return gpuReferencePixel(f, (int)((wx - f.originX) / f.pixel), (int)((wy - f.originY) / f.pixel)) & 0xFFFFFF; };
	Engine e(800, 400, S(2));
 e.setTintEnabled(true);
	Light l = mk(1, 400, 200, 50); l.edge = 0; e.setLight(l);
	CHECK(e.setEmissive(1, im, 200, 10, 1.0f, false));
	CHECK(!e.setEmissive(2, im, 200, 10, 1.0f, false));                // no such light
	const Light* L = e.find(1);
	CHECK(L->shape == SHAPE_EMISSIVE && L->emitRadius == 50 && std::fabs(L->radius - (50 + std::sqrt(100.0f * 100 + 5 * 5))) < 0.01f);
	GpuFrame f; frame(e, f);
	CHECK(cov(f, 480, 225) < 200);                                     // 20 above the bar near its end: lit (a light at the
	CHECK(cov(f, 512, 200) < 200);                                     //   center reaches 50); 12 past its end: lit
	CHECK(cov(f, 400, 260) == 255);                                    // 55 from the bar: dark
	CHECK(cov(f, 560, 200) == 255);                                    // 60 past its end: dark
	CHECK(cov(f, 450, 200) <= 2);                                      // on the bar: its glow, fully lit
	CHECK(rgb(f, 450, 200) == 0 || cov(f, 450, 200) == 0);             // (nothing drawn: no tint on the object)
	e.setEmissive(1, im, 200, 10, 0.0f, false); frame(e, f);
	CHECK(cov(f, 450, 200) == 255 && cov(f, 480, 225) < 200);          // glow 0: the object itself unlit, around it as before
	e.setEmissive(1, im, 200, 10, 1.0f, true); e.setLight([&] { Light n = *e.find(1); n.brightness = 0.5f; return n; }()); frame(e, f);
	{
		const std::uint32_t a = rgb(f, 330, 215), b = rgb(f, 470, 215);
		CHECK(((a >> 16) & 0xFF) > (a & 0xFF) + 40);                   // over the red half: red light
		CHECK((b & 0xFF) > ((b >> 16) & 0xFF) + 40);                   // over the blue half: blue
	}
	e.setEmissive(1, im, 200, 10, 1.0f, false); e.setBrightness(1, 1);
	e.setRotation(1, 90); frame(e, f);                                 // turned with the object: the bar stands up
	CHECK(cov(f, 400, 310) < 200 && cov(f, 400, 90) < 200);            // 10 past each end: lit
	CHECK(cov(f, 480, 200) == 255);                                    // to the side, where its end was: dark
	CHECK(e.setRadius(1, 80) && e.find(1)->emitRadius == 80 && e.find(1)->radius > 180);   // radius: from the shape's edge
	CHECK(e.setShape(1, SHAPE_CIRCLE, 60) && !e.find(1)->emitImg && e.find(1)->shape == SHAPE_CIRCLE);   // a plain light again
}

// Values an event can make that are not numbers (0 / 0) or are huge: kept within limits, no endless ray walks.
static void test_bad_values() {
	Engine e(400, 400, S(2));
	e.addObstacle(0, { 100, 100, 120, 300 });
	const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
	Light L = mk(1, nan, inf, inf); L.brightness = nan; L.falloff = -inf; L.rotation = nan; L.height = inf;
	CHECK(e.setLight(L));
	const Light* g = e.find(1);
	CHECK(g && std::isfinite(g->x) && std::isfinite(g->y) && g->radius <= kMaxRadius && std::isfinite(g->brightness) &&
	      g->falloff >= 0.1f && std::isfinite(g->rotation) && g->height <= kMaxHeight);
	CHECK(e.setRadius(1, 1e30f) && e.find(1)->radius == kMaxRadius);
	CHECK(e.setPosition(1, -1e30f, 200) && e.find(1)->x == -kMaxCoord);
	e.render(V);                                        // (a light this large far away: the rays leave the grid and stop)
	CHECK(e.lightLevel(nan, 200, -1, 0) == 0 && std::isfinite(e.lightLevel(1e30f, -1e30f, -1, 0)));
	CHECK(e.setPosition(1, 200, 200) && e.setRadius(1, 200) && e.setBrightness(1, 1) && e.lightLevel(300, 200, -1, 0) > 0);   // (brightness: not a number became 0)
	e.addObstacle(0, { 100, 100, 120, 300 }); CHECK(e.obstacleCount() == 1);   // the same rectangle again: still one
}

// Worker threads start when there is work for them, not with the engine; heights of objects that are gone are forgotten.
static void test_threads_and_heights() {
	Engine e(2000, 2000, S(1));
	e.setThreads(2); CHECK(e.threads() == 2 && !e.threadsStarted());
	e.addObstacle(0, { 900, 900, 910, 910 });
	e.setLight(mk(1, 800, 800, 600)); e.render({ 0, 0, 640, 480 });
	CHECK(e.threadsStarted());
	e.setThreads(0); CHECK(e.threads() == 0 && !e.threadsStarted());
	e.setPosition(1, 801, 800); e.render({ 0, 0, 640, 480 }); CHECK(!e.threadsStarted());
	e.setObjectHeight(1, 20); e.setObjectHeight(2, 30);
	e.dropObjectHeights([](long o) { return o == 2; });
	CHECK(e.objectHeight(1) == 0 && e.objectHeight(2) == 30);
}

static void test_dithering() {
	// the pattern: 16 different levels, evenly between 0 and 1
	std::vector<float> v;
	for (int y = 0; y < 4; ++y) for (int x = 0; x < 4; ++x) { v.push_back(gpuBayer(x, y)); CHECK(gpuBayer(x - 8, y - 4) == v.back()); }
	std::sort(v.begin(), v.end());
	for (int i = 0; i < 16; ++i) CHECK(std::fabs(v[(size_t)i] - (i + 0.5f) / 16) < 1e-6f);
	CHECK(gpuDitherStep(1, 5, 1, 2) == 1 && gpuDitherStep(0, 5, 3, 1) == 0 && gpuDitherStep(0.6f, 5, 0, 0) == 0.6f);
	// a light: only the steps' brightnesses are left, their average is the light without dithering, fully dark stays dark
	auto make = [](Engine& e) { Light L = mk(1, 200, 200, 180); e.setLight(L); };
	Engine a(400, 400, S(2)), b(400, 400, S(2));
	make(a); make(b); b.setDithering(4, 2); CHECK(b.ditherSteps() == 4 && b.ditherPattern() == 2 && b.settings().divisor == 2);
	a.render(V); b.render(V); GpuFrame fa, fb; a.gpuFrame(fa); b.gpuFrame(fb);
	CHECK(fb.ditherSteps == 4 && fa.ditherSteps == 0 && fa.width == fb.width);
	bool steps = true; double sa = 0, sb = 0;
	for (int j = 16; j < 216; ++j) for (int i = 16; i < 216; ++i) {
		const int ca = (int)(gpuReferencePixel(fa, i, j) >> 24), cb = (int)(gpuReferencePixel(fb, i, j) >> 24);
		sa += ca; sb += cb; bool on = false;
		for (int k = 0; k <= 4; ++k) on |= std::abs(cb - (int)(255 - 255 * k / 4.0f + 0.5f)) <= 1;
		steps &= on; if (ca == 255) steps &= cb == 255;
	}
	CHECK(steps && std::fabs(sa - sb) / 40000 < 3);
	CHECK(std::fabs(a.lightLevel(260, 200) - b.lightLevel(260, 200)) < 0.02f);        // light amounts: not in steps
	// ambient light stays plain; colours stay as they are
	Engine c(400, 400, S(2)); c.setAmbient(0.3f); Light R = mk(1, 200, 200, 180); R.color = 0xFF2000; c.setLight(R); c.setDithering(4, 2);
	c.render(V); CHECK(std::abs((int)(pixelAt(c, 5, 5) >> 24) - 179) <= 1);
	{ GpuFrame f; c.gpuFrame(f); bool red = true;
	  for (int j = 60; j < 160; ++j) for (int i = 60; i < 160; ++i) { const std::uint32_t p = gpuReferencePixel(f, i, j); if (((p >> 16) & 0xFF) < (p & 0xFF)) red = false; }
	  CHECK(red); }
	// one lightmap pixel per dot, and back; the pattern stays with the frame when the view moves
	b.setDithering(4, 5); CHECK(b.settings().divisor == 5); b.render(V);
	const std::uint32_t p0 = pixelAt(b, 262, 212); b.render({ 3, 7, 400, 400 }); CHECK(pixelAt(b, 262, 212) == p0);
	b.setDithering(9, 1); CHECK(b.settings().divisor == 1);
	b.setDithering(0, 7); CHECK(b.settings().divisor == 2 && b.ditherSteps() == 0 && b.render(V) && !b.render(V));
	b.setDithering(-5, 0); CHECK(b.ditherSteps() == 0 && b.settings().divisor == 2);
	b.setDithering(4, 5); b.setPixelSize(3); CHECK(b.settings().divisor == 5 && b.ditherPattern() == 5);   // the dots keep their size ...
	b.setDithering(6, 4); CHECK(b.settings().divisor == 4);
	b.setDithering(0, 4); CHECK(b.settings().divisor == 3);                                                  // ... the new pixel size counts once it is off
	b.setDithering(999, 999); CHECK(b.ditherSteps() == kMaxDitherSteps && b.settings().divisor == 16);
}

// Colours mix as light does: the picture is multiplied by all the light that falls on it, per colour channel, and light in
// the air (haze, flares) comes on top. art: a grey of the picture below.
static void test_color_mixing() {
	struct Rgb { float v[3]; };
	auto shown = [](Engine& e, float x, float y, float art) {
		for (int k = 0; k < 2; ++k) e.render(V);
		GpuFrame f; e.gpuFrame(f);
		const GpuShade s = gpuReferenceShade(f, (int)((x - f.originX) / f.pixel), (int)((y - f.originY) / f.pixel));
		Rgb o; for (int c = 0; c < 3; ++c) o.v[c] = art * s.mul[c] + 255 * s.add[c];
		return o;
	};
	auto light = [](Engine& e, int id, std::uint32_t color, float b = 1.0f) { Light L = mk(id, 200, 200, 170); L.color = color; L.brightness = b; e.setLight(L); };
	auto grey = [](const Rgb& p, float v, float tol = 3) { return std::fabs(p.v[0] - v) <= tol && std::fabs(p.v[1] - v) <= tol && std::fabs(p.v[2] - v) <= tol; };
	{   // red, green and blue light together are white light; the picture keeps its contrast, black stays black
		Engine e(400, 400, S(2));
		light(e, 1, 0xFF0000); light(e, 2, 0x00FF00); light(e, 3, 0x0000FF);
		CHECK(grey(shown(e, 201, 201, 200), 200, 5) && grey(shown(e, 201, 201, 40), 40) && grey(shown(e, 201, 201, 0), 0));
		e.removeLight(3); const Rgb y = shown(e, 201, 201, 200); CHECK(y.v[0] > 195 && y.v[1] > 195 && y.v[2] < 2);   // yellow
	}
	{   // a coloured light over a white one gives it a tinge; a second light of a colour adds to it
		Engine e(400, 400, S(2)); light(e, 1, 0xFFFFFF); light(e, 2, 0xFF2000);
		const Rgb p = shown(e, 201, 201, 100); CHECK(p.v[0] > 125 && p.v[1] > 65 && p.v[1] < 100 && p.v[2] > 60);
		Engine r(400, 400, S(2)); light(r, 1, 0xFF0000, 0.3f); const float one = shown(r, 201, 201, 200).v[0];
		light(r, 2, 0xFF0000, 0.3f); CHECK(std::fabs(shown(r, 201, 201, 200).v[0] - 2 * one) < 3 && shown(r, 201, 201, 200).v[1] < 1);
	}
	{   // a grey light is a dimmer white one, a black one is none
		Engine e(400, 400, S(2)); light(e, 1, 0x808080); CHECK(grey(shown(e, 201, 201, 200), 100, 4));
		light(e, 1, 0x000000); CHECK(grey(shown(e, 201, 201, 200), 0, 1));
	}
	{   // the ambient colour is light too: it lets black be black, and fades into a white light without an edge
		Engine e(400, 400, S(2)); e.setAmbient(1); e.setAmbientColor(0x3333FF);
		const Rgb dark = shown(e, 390, 390, 200); CHECK(std::fabs(dark.v[0] - 40) < 2 && std::fabs(dark.v[2] - 200) < 2 && grey(shown(e, 390, 390, 0), 0));
		light(e, 1, 0xFFFFFF, 1.5f); float before = -1, jump = 0;
		for (int x = 21; x < 380; x += 2) { const float v = shown(e, (float)x, 201, 200).v[0]; if (before >= 0) jump = std::max(jump, std::fabs(v - before)); before = v; }
		const Rgb mid = shown(e, 201, 201, 200); CHECK(jump < 10 && mid.v[0] > 170 && mid.v[0] < 200 && mid.v[2] > 200);   // nearly white, some of the blue in it
	}
	{   // light in the air: one white haze covers its share, more of them brighten on, never at once to solid white
		Engine e(400, 400, S(2)); float last = 0;
		for (int n = 1; n <= 3; ++n) { light(e, n, 0xFFFFFF); e.setHaze(n, 0.5f); const float v = shown(e, 201, 201, 0).v[0]; CHECK(std::fabs(v - 255 * (1 - std::pow(0.5f, (float)n))) < 6 && v > last); last = v; }
	}
	{   // bright surroundings: a coloured light keeps its colour and does not darken; white light changes nothing in daylight
		Engine e(400, 400, S(2)); auto lum = [](const Rgb& p) { return 0.3f * p.v[0] + 0.6f * p.v[1] + 0.1f * p.v[2]; };
		e.setAmbient(1); light(e, 1, 0xFFFFFF, 2); CHECK(grey(shown(e, 201, 201, 120), 120));
		light(e, 1, 0xFF0000, 1.5f); Rgb p = shown(e, 201, 201, 120); CHECK(p.v[0] > p.v[1] * 1.9f && std::fabs(p.v[1] - p.v[2]) < 1 && std::fabs(lum(p) - 120) < 1);
		e.setAmbient(0.8f); e.setAmbientColor(0xA7BDFF); light(e, 1, 0xFFA030, 1.5f);
		p = shown(e, 201, 201, 120); CHECK(p.v[0] > p.v[1] + 10 && p.v[1] > p.v[2] + 10 && lum(p) > 118);
		float before = 0; bool steady = true;           // brighter all the way to its middle
		for (int x = 103; x <= 201; x += 2) { const float v = lum(shown(e, (float)x, 201, 120)); steady = steady && v >= before - 0.5f; before = v; }
		CHECK(steady);
	}
	{   // "Colored lights" off: lights, haze, dust and flares are all white; the ambient colour stays
		Engine e(400, 400, S(2)); light(e, 1, 0xFF2000, 0.5f); e.setHaze(1, 0.4f); e.setLensFlare(1, 0.5f, 60, 6);
		Rgb p = shown(e, 215, 201, 200); CHECK(p.v[0] > p.v[1] + 20);
		e.setTintEnabled(false);
		for (float x : { 201.0f, 215.0f, 240.0f }) { p = shown(e, x, 201, 200); CHECK(p.v[0] > 20 && std::fabs(p.v[0] - p.v[1]) < 1 && std::fabs(p.v[0] - p.v[2]) < 1); }
	}
}

// Bounced light: never through a closed wall however long its reach and thin the wall, nor round one that ends at the
// frame's edge; a longer reach is never darker by more than a little.
static void test_gi_leaks() {
	auto value = [](Engine& e, float x, float y) {
		e.render({ 0, 0, 400, 240 }); GpuFrame f; e.gpuFrame(f); std::vector<float> gi; gpuReferenceGi(f, gi);
		return (int)(gpuReferencePixel(f, (int)((x - f.originX) / f.pixel), (int)((y - f.originY) / f.pixel), nullptr, &gi) & 0xFF);
	};
	int leaks = 0;                                     // (right beside a thin wall too)
	for (float reach : { 160.0f, 512.0f, 1000.0f, 2048.0f }) for (int thick : { 2, 6 }) for (int at : { 0, 3, 7 }) {
		Engine e(400, 240, S(2)); const int l = 120 + at, t = 60 + at, r = 260 + at, b = 180 + at;
		e.addObstacle(0, { l, t, r, t + thick }); e.addObstacle(0, { l, b - thick, r, b }); e.addObstacle(0, { l, t, l + thick, b }); e.addObstacle(0, { r - thick, t, r, b });
		Light L = mk(1, 190, 120, 150); e.setLight(L); e.setGlobalIllumination(0.8f, reach);
		for (float x : { 20.0f, 60.0f, 330.0f, 380.0f }) leaks += value(e, x, 120) > 2;
		for (float y : { 10.0f, 225.0f, t - 5.0f, b + 5.0f }) leaks += value(e, 190, y) > 2;
		for (float x : { l - 5.0f, l - 9.0f, r + 5.0f, r + 20.0f }) leaks += value(e, x, 120) > 2;
		Engine w(400, 240, S(2)); w.addObstacle(0, { 198 + at, 0, 198 + at + thick, 240 }); w.setLight(mk(1, 120, 60, 150)); w.setGlobalIllumination(0.8f, reach);
		leaks += value(w, 300, 20) > 2;
	}
	CHECK(leaks == 0);
	double before = 0; bool steady = true;
	for (float reach = 300; reach <= 1200; reach += 25) {
		Engine e(400, 240, S(2)); e.addObstacle(0, { 0, 200, 150, 240 }); e.addObstacle(0, { 150, 170, 190, 240 }); e.setLight(mk(1, 230, 120, 150)); e.setGlobalIllumination(0.8f, reach);
		e.render({ 0, 0, 400, 240 }); GpuFrame f; e.gpuFrame(f); std::vector<float> gi; gpuReferenceGi(f, gi);
		double sum = 0; for (int j = 0; j < f.height; j += 4) for (int i = 0; i < f.width; i += 4) sum += gpuReferencePixel(f, i, j, nullptr, &gi) & 0xFF;
		if (sum < before * 0.97) { steady = false; std::printf("reach %.0f: %.0f after %.0f\n", reach, sum, before); }
		before = sum;
	}
	CHECK(steady);
}

// A door that opens while the area light is off, off screen or gone: the light fills both rooms once it is back.
static void test_area_door_while_off() {
	for (int how = 0; how < 4; ++how) {
		Engine e(400, 240, S(2)); const IRect door{ 190, 0, 206, 240 }; e.addObstacle(0, door);
		auto make = [&] { e.setLight(mk(1, 100, 120, 40)); e.setArea(1, 0.8f); e.setAreaFill(1, 0, false); };
		auto run = [&] { for (int k = 0; k < 3; ++k) { e.advanceTime(0.2); e.render({ 0, 0, 400, 240 }); GpuFrame f; e.gpuFrame(f); } };
		auto lit = [&](float x) { GpuFrame f; e.gpuFrame(f); return (gpuReferencePixel(f, (int)((x - f.originX) / f.pixel), (int)((60 - f.originY) / f.pixel)) >> 24) < 100; };
		make(); run(); CHECK(lit(100) && !lit(300));
		if (how == 0) e.setEnabled(1, false); else if (how == 1) e.setArea(1, 0); else if (how == 2) e.removeLight(1);
		run(); e.removeObstacle(0, door); run();
		if (how == 0) e.setEnabled(1, true); else make();
		run(); CHECK(lit(100) && lit(198) && lit(300));
		e.setEnabled(1, false); run();                                     // ... and closes again, with many other changes
		for (int k = 0; k < 300; ++k) { const IRect r{ 300, 100, 304 + k % 7, 104 }; e.addObstacle(0, r); e.render({ 0, 0, 400, 240 }); e.removeObstacle(0, r); }
		e.addObstacle(0, door); run(); e.setEnabled(1, true); run(); CHECK(lit(100) && !lit(300));
	}
}

// An area light with no open cell of its own (cells of 24 pixels here) fills the space on its side of a wall, never the
// other side; and moved far away into a wall or off the frame it leaves nothing lit where it was.
static void test_area_seed() {
	auto lit = [](Engine& e, float x, float y) { GpuFrame f; e.gpuFrame(f); return (gpuReferencePixel(f, (int)((x - f.originX) / f.pixel), (int)((y - f.originY) / f.pixel)) >> 24) < 100; };
	auto run = [](Engine& e) { for (int k = 0; k < 3; ++k) { e.advanceTime(0.5); e.render({ 0, 0, 400, 240 }); GpuFrame f; e.gpuFrame(f); } };
	{
		Engine e(400, 240, S(6));       // a box so small that every cell in it touches a wall
		e.addObstacle(0, { 180, 100, 216, 106 }); e.addObstacle(0, { 180, 130, 216, 136 }); e.addObstacle(0, { 180, 100, 186, 136 }); e.addObstacle(0, { 210, 100, 216, 136 });
		e.setLight(mk(1, 198, 118, 10)); e.setArea(1, 1); e.setAreaFill(1, 0, false); run(e);
		CHECK(!lit(e, 60, 60) && !lit(e, 340, 200) && !lit(e, 240, 118));
	}
	for (int off = 0; off < 2; ++off) {
		Engine e(400, 240, S(2)); e.addObstacle(0, { 250, 0, 400, 240 });
		e.setLight(mk(1, 60, 120, 10)); e.setArea(1, 1); e.setAreaFill(1, 0, false); run(e); CHECK(lit(e, 120, 60));
		e.setPosition(1, off ? -120.0f : 340.0f, 120); run(e); CHECK(!lit(e, 120, 60));
		e.setPosition(1, 60, 120); run(e); CHECK(lit(e, 120, 60));
	}
}

// A piece of floor is taken away over a hidden room: nothing gets darker while the room fades in (the lit edge of the
// floor that went, the open air over it, and the edges of the floor that stays), wherever the reported change ends.
static void test_area_floor_opens() {
	for (int hide = 0; hide < 2; ++hide) for (int top : { 160, 176 }) for (float depth : { 32.0f, 48.0f }) {
		Engine e(640, 480, S(2));
		auto cells = [&](int l, int t, int r, int b) { std::vector<std::pair<int, int>> v; const int C = e.grid().cell(); for (int y = t / C; y < b / C; ++y) for (int x = l / C; x < r / C; ++x) v.push_back({ x, y }); return v; };
		const IRect all{ 0, 0, 640, 480 }, change{ 192, 128, 320, 256 };           // (whole tiles: more than the floor)
		e.addLayerCells(0, cells(0, top, 192, 480), all); e.addLayerCells(0, cells(320, top, 640, 256), all); e.addLayerCells(0, cells(320, 256, 640, 480), all);
		e.addLayerCells(0, cells(192, 400, 320, 480), all);
		const auto floor = cells(192, top, 320, 256); e.addLayerCells(0, floor, change);
		Light L = mk(1, 400, 100, 0); L.edge = depth; L.edgeFade = depth; e.setLight(L); e.setArea(1, 1); e.setAreaFill(1, 0.3f, hide != 0);
		auto shot = [&](double dt) {
			e.advanceTime(dt); e.render({ 0, 0, 640, 480 }); GpuFrame f; e.gpuFrame(f); std::vector<int> v;
			for (int y = top - 30; y < top + 60; y += 2) for (int x = 150; x < 360; x += 6) v.push_back(255 - (int)(gpuReferencePixel(f, (int)(x / f.pixel), (int)(y / f.pixel)) >> 24));
			return v;
		};
		shot(1); shot(1); auto was = shot(1); const auto before = was;
		e.removeLayerCells(0, floor, change);
		int drop = 0, dropLater = 0, jump = 0; bool first = true;
		for (int k = 0; k < 24; ++k) {
			const auto now = shot(first ? 0.0001 : 1.0 / 60);
			for (size_t i = 0; i < now.size(); ++i) { drop = std::max(drop, before[i] - now[i]); if (first) jump = std::max(jump, now[i] - was[i]); else dropLater = std::max(dropLater, was[i] - now[i]); }
			was = now; first = false;
		}
		CHECK(drop < 50 && jump < 90 && dropLater < 6 && e.areaFades().opened == 1);
	}
}

// An area light that hides the light outside its fill, and a floor with a hidden room below it: a light in that room moves,
// and nothing of it is seen in the floor, however deep light goes into walls, bounced light and light spill included. The
// light in the lit room reaches as far into the floor as without hiding, also under the object it is attached to.
static void test_area_hides_in_walls() {
	const View V{ 0, 0, 640, 480 };
	auto picture = [](Engine& e, const View& V) {
		e.render(V); GpuFrame f; e.gpuFrame(f);
		std::vector<float> gi, ar; std::vector<int> v;
		if (f.giStrength > 0) gpuReferenceGi(f, gi);
		if (f.arSteps > 0) gpuReferenceArea(f, ar);
		for (int y = 150; y < 330; y += 3) for (int x = 30; x < 610; x += 7) v.push_back(255 - (int)(gpuReferencePixel(f, (int)(x / f.pixel), (int)(y / f.pixel), nullptr, gi.empty() ? nullptr : &gi, ar.empty() ? nullptr : &ar) >> 24));
		return v;
	};
	auto worst = [](const std::vector<int>& a, const std::vector<int>& b) { int w = 0; for (size_t i = 0; i < a.size(); ++i) w = std::max(w, std::abs(a[i] - b[i])); return w; };
	for (int thick : { 16, 48 }) for (float depth : { 12.0f, 40.0f, 100.0f }) for (int extra = 0; extra < 4; ++extra) {
		auto room = [&](Engine& e) {                    // the lit room above y 200, the hidden one below the floor
			e.addObstacle(0, { 0, 0, 640, 20 }); e.addObstacle(0, { 0, 0, 20, 480 }); e.addObstacle(0, { 620, 0, 640, 480 }); e.addObstacle(0, { 0, 460, 640, 480 });
			e.addObstacle(0, { 0, 200, 640, 200 + thick });
			Light a = mk(1, 150, 150, 200, 0, 0.5f); a.edge = depth; a.edgeFade = depth; e.setLight(a); e.setArea(1, 0.4f); e.setAreaFill(1, 0, true);
			if (extra == 1) e.setGlobalIllumination(0.8f, 128);
		};
		Engine e(640, 480, S(2)); room(e);
		const auto alone = picture(e, V);
		int seen = 0, level = 0;
		for (float x : { 100.0f, 331.0f, 560.0f }) {
			Light b = mk(2, x, 260.0f + thick, 260); b.edge = depth; b.edgeFade = extra == 3 ? 0 : depth; b.shadowSoftness = extra == 3 ? 20.0f : 0.0f; e.setLight(b); if (extra == 2) e.setSpill(2, 1);
			seen = std::max(seen, worst(picture(e, V), alone));
			for (float y = 200.0f + thick - 14; y < 200 + thick; y += 4) level = std::max(level, (int)(255 * e.lightLevel(x, y, 2) + 0.5f));
		}
		CHECK(seen == 0 && level == 0);
	}
	for (float depth : { 12.0f, 40.0f }) {   // the light's own object standing on the floor, and its light in it
		std::vector<int> shot[2];
		for (int k = 0; k < 2; ++k) {
			Engine e(640, 480, S(2));
			e.addObstacle(0, { 0, 0, 640, 20 }); e.addObstacle(0, { 0, 0, 20, 480 }); e.addObstacle(0, { 620, 0, 640, 480 }); e.addObstacle(0, { 0, 200, 640, 480 });
			e.addCaster(77, 0); e.updateCastersRects([](long, IRect& q) { q = { 284, 136, 348, 200 }; return true; });
			Light a = mk(1, 316, 168, 200, 0, 0.5f); a.edge = depth; a.edgeFade = depth; a.attachedObj = 77; e.setLight(a); e.setArea(1, 0.2f); e.setAreaFill(1, 0, k != 0);
			shot[k] = picture(e, V);
		}
		CHECK(worst(shot[0], shot[1]) <= 1);
	}
}

static void test_bloom() {
	float w[kGpuBloomLevels];
	for (float size : { 0.0f, 8.0f, 20.0f, 64.0f, 100.0f, 256.0f, 9999.0f }) {
		const int n = gpuBloomWeights(size, w); float sum = 0; for (float x : w) sum += x;
		CHECK(n >= 1 && n <= kGpuBloomLevels && std::fabs(sum - kBloomGain) < 1e-5f && w[n - 1] > 0);
	}
	CHECK(gpuBloomKeep(0.5f, 0.6f) == 0 && gpuBloomKeep(1, 0.6f) == 1 && gpuBloomKeep(0.4f, 0) == 0.4f && gpuBloomKeep(1, 1) == 0);
	// a lamp on black glows around it, further with a larger size; a dim picture does not
	auto glow = [](float level, float size, int away) {
		BloomPicture p(240, 160);
		for (int y = 70; y < 90; ++y) for (int x = 110; x < 130; ++x) for (int c = 0; c < 3; ++c) p.at(x, y)[c] = level;
		GpuBloom b; b.strength = 1; b.from = 0.6f; b.size = size; b.winW = 240; b.winH = 160;
		return bloomReference(p, b).at(130 + away, 80)[0];
	};
	CHECK(glow(1, 32, 4) > 0.1f && glow(1, 32, 4) > glow(1, 32, 12) && glow(1, 32, 60) < 0.004f);
	CHECK(glow(1, 128, 50) > glow(1, 16, 50) && glow(0.55f, 32, 4) == 0);
}

int main() {
	test_dithering(); test_bloom(); test_color_mixing(); test_gi_leaks(); test_area_door_while_off(); test_area_seed(); test_area_floor_opens(); test_area_hides_in_walls();
	test_grid_counting(); test_grid_count_saturates(); test_open_light(); test_ambient(); test_shadow(); test_layers();
	test_light_inside_caster();
	test_light_against_wall(); test_bad_values(); test_threads_and_heights(); test_heights(); test_two_short_shadows(); test_short_shadow_gaps(); test_short_shadow_on_top(); test_lens_flare(); test_emissive(); test_covered_light(); test_culling_and_cache(); test_selective_invalidation();
	test_upsert_and_limits(); test_brightness_sum_clamps(); test_attachment(); test_dynamic_caster();
	test_clear_obstacles_and_resize(); test_divisors(); test_set_divisor(); test_offscreen_changes(); test_huge_radius(); test_shaped_casters(); test_resize_changes_cell();
	test_edge_lighting(); test_colour(); test_backdrop_scanner_matches_brute_force(); test_backdrop_scanner_window_only(); test_backdrop_layer_blocks_lights(); test_backdrop_recheck(); test_mask_decoders(); test_gpu_frame(); test_uniform_scroll(); test_gpu_tiles_edges(); test_gpu_rays(); test_light_shapes(); test_light_images(); test_light_effects(); test_dust_and_streaks(); test_global_illumination(); test_area_light();
	std::printf("%d checks, %d failed\n", g_checks, g_fail);
	bench();
	return g_fail ? 1 : 0;
}

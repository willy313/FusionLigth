// The real renderer and shaders, run on Windows' software graphics card (WARP) and compared with the C++ reference the
// other tests use (gpuReferenceShade, tests/bloom_reference.hpp). Windows only: the build workflow compiles and runs it
// after the shaders are compiled, and keeps the pictures it writes (left: the card, right: the reference).
//   test_gpu_card <folder for the pictures>
#define _CRT_SECURE_NO_WARNINGS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <d3d11sdklayers.h>
#include <psapi.h>
#include "lumen.hpp"
#include "bloom_reference.hpp"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <vector>
using namespace lumen;

std::unique_ptr<GpuRenderer> createD3D11Renderer(void* device, void* context, std::string& error);

static int g_checks = 0, g_fail = 0;
#define CHECK(c) do { ++g_checks; if (!(c)) { ++g_fail; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
static std::string g_out = ".";
static ID3D11Device* g_dev = nullptr;
static ID3D11DeviceContext* g_ctx = nullptr;

// A render target with its picture (8 bits per channel: r, g, b, a in memory order), bound as Fusion binds its own.
struct Target {
	int w, h; ID3D11Texture2D* tex = nullptr; ID3D11RenderTargetView* rtv = nullptr; ID3D11Texture2D* stage = nullptr;
	Target(int W, int H, const std::vector<std::uint32_t>* px = nullptr) : w(W), h(H) {
		D3D11_TEXTURE2D_DESC td = {};
		td.Width = (UINT)w; td.Height = (UINT)h; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1; td.BindFlags = D3D11_BIND_RENDER_TARGET;
		D3D11_SUBRESOURCE_DATA sd = {}; if (px) { sd.pSysMem = px->data(); sd.SysMemPitch = (UINT)w * 4; }
		CHECK(SUCCEEDED(g_dev->CreateTexture2D(&td, px ? &sd : nullptr, &tex)) && SUCCEEDED(g_dev->CreateRenderTargetView(tex, nullptr, &rtv)));
		td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		CHECK(SUCCEEDED(g_dev->CreateTexture2D(&td, nullptr, &stage)));
	}
	~Target() { g_ctx->OMSetRenderTargets(0, nullptr, nullptr); if (stage) stage->Release(); if (rtv) rtv->Release(); if (tex) tex->Release(); }
	void bind(int x, int y, int vw, int vh) {
		g_ctx->OMSetRenderTargets(1, &rtv, nullptr);
		const D3D11_VIEWPORT vp = { (FLOAT)x, (FLOAT)y, (FLOAT)vw, (FLOAT)vh, 0, 1 };
		g_ctx->RSSetViewports(1, &vp);
	}
	std::vector<std::uint32_t> read() {
		std::vector<std::uint32_t> o((size_t)w * h);
		g_ctx->CopyResource(stage, tex);
		D3D11_MAPPED_SUBRESOURCE ms = {};
		CHECK(SUCCEEDED(g_ctx->Map(stage, 0, D3D11_MAP_READ, 0, &ms)));
		if (ms.pData) { for (int y = 0; y < h; ++y) std::memcpy(&o[(size_t)y * w], (const char*)ms.pData + (size_t)y * ms.RowPitch, (size_t)w * 4); g_ctx->Unmap(stage, 0); }
		return o;
	}
};

using Rgb = std::vector<float>;   // 0..255, 3 per pixel
static void savePair(const std::string& name, const Rgb& a, const Rgb& b, int w, int h) {   // a 24-bit BMP
	const int W = w * 2 + 8, pitch = (W * 3 + 3) / 4 * 4;
	std::vector<unsigned char> d((size_t)pitch * h, 128);
	for (int y = 0; y < h; ++y) for (int k = 0; k < 2; ++k) for (int x = 0; x < w; ++x) for (int c = 0; c < 3; ++c)
		d[(size_t)(h - 1 - y) * pitch + (size_t)(x + k * (w + 8)) * 3 + (2 - c)] = (unsigned char)(std::min)(255.0f, (std::max)(0.0f, (k ? b : a)[((size_t)y * w + x) * 3 + c] + 0.5f));
	BITMAPFILEHEADER fh = {}; fh.bfType = 0x4D42; fh.bfOffBits = sizeof(fh) + sizeof(BITMAPINFOHEADER); fh.bfSize = fh.bfOffBits + (DWORD)d.size();
	BITMAPINFOHEADER ih = {}; ih.biSize = sizeof ih; ih.biWidth = W; ih.biHeight = h; ih.biPlanes = 1; ih.biBitCount = 24;
	if (FILE* f = std::fopen((g_out + "/" + name + ".bmp").c_str(), "wb")) { std::fwrite(&fh, sizeof fh, 1, f); std::fwrite(&ih, sizeof ih, 1, f); std::fwrite(d.data(), d.size(), 1, f); std::fclose(f); }
}
// Pixels further apart than `apart` (of 255) may be at most `share` of all; the average difference at most `mean`.
static void compare(const std::string& name, const Rgb& a, const Rgb& b, int w, int h, float apart, double share, double mean) {
	double sum = 0; long far_ = 0; float worst = 0;
	for (size_t p = 0; p < (size_t)w * h; ++p) {
		float m = 0; for (int c = 0; c < 3; ++c) m = (std::max)(m, std::fabs(a[p * 3 + c] - b[p * 3 + c]));
		sum += m; far_ += m > apart; worst = (std::max)(worst, m);
	}
	const double n = (double)w * h;
	const bool ok = sum / n <= mean && far_ / n <= share;
	std::printf("%-34s average difference %.3f, %.3f percent of the pixels off by more than %.0f, largest %.0f  %s\n", name.c_str(), sum / n, 100.0 * far_ / n, apart, worst, ok ? "ok" : "TOO FAR");
	savePair(name, a, b, w, h);
	++g_checks; if (!ok) { ++g_fail; std::printf("FAIL %s\n", name.c_str()); }
}

// The picture the light falls on: light grey, with blocks of red, green, blue, a dark and a black one.
static std::uint32_t picture(int x, int y) {
	static const std::uint32_t blocks[5] = { 0xFF3030C8, 0xFF30A030, 0xFFD04020, 0xFF282828, 0xFF000000 };   // (red lowest)
	return x % 80 >= 50 && y % 60 >= 30 ? blocks[(x / 80 + y / 60 * 2) % 5] : 0xFFE6E6E6;
}

static const int W = 480, H = 270;
static void scene(const std::string& name, const std::function<void(Engine&)>& make, double share = 0.01, double mean = 0.6) {
	Engine::Settings s; s.divisor = 2; s.cell = 4;
	Rgb ref; int w = 0, h = 0;
	for (int onCard = 0; onCard < 2; ++onCard) {        // the shadow rays from the processor, then from the card itself
		std::string err;
		auto r = createD3D11Renderer(g_dev, g_ctx, err);
		CHECK(r != nullptr); if (!r) { std::printf("%s\n", err.c_str()); return; }
		Engine e(W * 2, H * 2, s);
		e.setGpuRays(onCard != 0); make(e); e.render({ 0, 0, W * 2, H * 2 });
		GpuFrame f; e.gpuFrame(f);
		if (!onCard) {
			w = f.width; h = f.height; ref.resize((size_t)w * h * 3);
			std::vector<float> gi, ar;
			if (f.giStrength > 0) gpuReferenceGi(f, gi);
			if (f.arSteps > 0) gpuReferenceArea(f, ar);
			for (int j = 0; j < h; ++j) for (int i = 0; i < w; ++i) {
				const GpuShade q = gpuReferenceShade(f, i, j, nullptr, gi.empty() ? nullptr : &gi, ar.empty() ? nullptr : &ar);
				for (int k = 0; k < 3; ++k) ref[((size_t)j * w + i) * 3 + k] = (std::min)(255.0f, (std::min)(255.0f, (picture(i, j) >> (8 * k) & 0xFF) * q.mul[k]) + 255 * q.add[k]);
			}
		}
		CHECK(f.width == w && f.height == h);
		std::vector<std::uint32_t> px((size_t)w * h);
		for (int j = 0; j < h; ++j) for (int i = 0; i < w; ++i) px[(size_t)j * w + i] = picture(i, j);
		Target t(w, h, &px); t.bind(0, 0, w, h);
		CHECK(r->noteFrame());
		Target other(16, 16); other.bind(0, 0, 16, 16);                                  // the frame is remembered, whatever is bound since
		bool ok = r->render(f, err);
		GpuPlace p; p.w = p.frameW = (float)w; p.h = p.frameH = (float)h; p.dots = f.ditherSteps > 0;
		ok = ok && r->showLight(p, err);
		r->doneWithFrame();
		CHECK(ok); if (!ok) { std::printf("%s: %s\n", name.c_str(), err.c_str()); return; }
		ID3D11RenderTargetView* now = nullptr; g_ctx->OMGetRenderTargets(1, &now, nullptr);
		CHECK(now == other.rtv); if (now) now->Release();                                // the state is put back
		px = t.read();
		Rgb got((size_t)w * h * 3);
		for (size_t q = 0; q < px.size(); ++q) for (int k = 0; k < 3; ++k) got[q * 3 + k] = (float)(px[q] >> (8 * k) & 0xFF);
		compare(name + (onCard ? "_rays_on_card" : ""), got, ref, w, h, 8, onCard ? share * 2 : share, onCard ? mean * 2 : mean);
	}
}

// Where the light lands on the frame: moved, larger than its pixels, inside a part of the target; its size is that of the
// frame in window pixels, which may be shown larger. And the alpha of a frame with see-through parts.
static void placeScene() {
	std::string err;
	auto r = createD3D11Renderer(g_dev, g_ctx, err);
	CHECK(r != nullptr); if (!r) return;
	Engine::Settings s; s.divisor = 4; s.cell = 4;
	Engine e(400, 400, s); e.setAmbient(0.4f); e.render({ 0, 0, 100, 100 });
	GpuFrame f; e.gpuFrame(f);
	CHECK(r->render(f, err));
	for (int dots = 0; dots < 2; ++dots) {
		std::vector<std::uint32_t> px(200 * 100, 0x00000000);                             // nothing there, and see-through
		for (int y = 0; y < 100; ++y) for (int x = 0; x < 100; ++x) px[(size_t)y * 200 + x] = 0xFFC8C8C8;
		Target t(200, 100, &px); t.bind(20, 10, 160, 80); r->noteFrame();
		GpuPlace p; p.x = 10; p.y = 5; p.w = 40; p.h = 20; p.frameW = 80; p.frameH = 40; p.dots = dots != 0;   // shown twice as large
		CHECK(r->showLight(p, err)); r->doneWithFrame();
		const auto o = t.read(); int wrong = 0;
		for (int y = 0; y < 100; ++y) for (int x = 0; x < 200; ++x) {
			const bool in = x >= 40 && x < 120 && y >= 20 && y < 60; const std::uint32_t v = o[(size_t)y * 200 + x], g = v & 0xFF, a = v >> 24;
			if (x < 100) wrong += a != 255 || (in ? g < 78 || g > 82 : g != 200); else wrong += (v & 0xFFFFFF) != 0 || (in ? a < 151 || a > 155 : a != 0);
		}
		CHECK(wrong == 0); if (wrong) std::printf("light in the wrong place: %d pixels\n", wrong);
	}
}

static Light light(int id, float x, float y, float r, float b = 1, std::uint32_t color = 0xFFFFFF) {
	Light l; l.id = id; l.x = x; l.y = y; l.radius = r; l.brightness = b; l.color = color; return l;
}
static void walls(Engine& e) {   // a stair on the right, a tower, a block, steps on the left
	const int B = H * 2;
	e.addObstacle(0, { 0, 300, 120, B }); e.addObstacle(0, { 120, 380, 200, B }); e.addObstacle(0, { 200, 500, 560, B });
	for (int i = 0; i < 7; ++i) e.addObstacle(0, { 560 + i * 32, 468 - i * 32, 592 + i * 32, B });
	e.addObstacle(0, { 784, 276, W * 2, B }); e.addObstacle(0, { 784, 80, 900, 276 }); e.addObstacle(0, { 330, 340, 420, 400 });
}

static void bloomScene(const std::string& name, GpuBloom b, int x, int y, int tw, int th) {
	std::string err;
	auto r = createD3D11Renderer(g_dev, g_ctx, err);
	CHECK(r != nullptr); if (!r) return;
	const int w = W, h = H;
	BloomPicture in(w, h);
	std::vector<std::uint32_t> px((size_t)tw * th, 0xFF402010);
	for (int j = 0; j < h; ++j) for (int i = 0; i < w; ++i) {
		int c[3] = { 20, 24, 40 };
		if (j < 90) { c[0] = 178; c[1] = 178; c[2] = 178; }                                            // a sky lit 70 percent
		if ((i - 120) * (i - 120) + (j - 170) * (j - 170) < 16 * 16) { c[0] = 255; c[1] = 220; c[2] = 120; }   // a lamp
		if (i > 300 && i < 306 && j > 130 && j < 230) { c[0] = 80; c[1] = 200; c[2] = 255; }           // a neon tube
		if (i > 380 && i < 440 && j > 150 && j < 200) { c[0] = 120; c[1] = 60; c[2] = 40; }            // not bright
		for (int k = 0; k < 3; ++k) in.at(i, j)[k] = c[k] / 255.0f;
		px[(size_t)(y + j) * tw + x + i] = 0xFF000000u | (std::uint32_t)c[2] << 16 | (std::uint32_t)c[1] << 8 | (std::uint32_t)c[0];
	}
	b.winW = (float)w; b.winH = (float)h;
	Target t(tw, th, &px); t.bind(x, y, w, h);
	r->noteFrame();
	Target other(16, 16); other.bind(0, 0, 16, 16);                                                    // the frame is remembered, whatever is bound since
	const bool ok = r->bloom(b, err); r->doneWithFrame();
	{ ID3D11RenderTargetView* now = nullptr; g_ctx->OMGetRenderTargets(1, &now, nullptr); CHECK(now == other.rtv); if (now) now->Release(); }
	CHECK(ok); if (!ok) { std::printf("%s: %s\n", name.c_str(), err.c_str()); return; }
	const BloomPicture ref = bloomReference(in, b);
	const auto out = t.read();
	Rgb a((size_t)w * h * 3), q((size_t)w * h * 3);
	for (int j = 0; j < h; ++j) for (int i = 0; i < w; ++i) for (int k = 0; k < 3; ++k) {
		a[((size_t)j * w + i) * 3 + k] = (float)((out[(size_t)(y + j) * tw + x + i] >> (8 * k)) & 0xFF);
		q[((size_t)j * w + i) * 3 + k] = ref.at(i, j)[k] * 255;
	}
	compare(name, a, q, w, h, 4, 0.01, 1.0);
	if (x || y) CHECK(out[0] == 0xFF402010 && out[(size_t)tw * th - 1] == 0xFF402010);                 // nothing outside the viewport
	CHECK(r->memoryBytes() > 0);
	const auto held = r->memoryBytes();
	CHECK(r->bloom(GpuBloom(), err) && r->memoryBytes() < held);                                       // off: its textures are freed
}

#include "gpu_card_stress.inl"

int main(int argc, char** argv) {
	std::setvbuf(stdout, nullptr, _IONBF, 0);                                                          // (all said so far, also after a crash)
	if (argc > 1) g_out = argv[1];
	const D3D_FEATURE_LEVEL want[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
	D3D_FEATURE_LEVEL got = D3D_FEATURE_LEVEL_10_0;
	if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, want, 3, D3D11_SDK_VERSION, &g_dev, &got, &g_ctx))) { std::printf("no software graphics card\n"); return 1; }
	std::printf("software graphics card, level %x\n", (unsigned)got);

	scene("lights", [](Engine& e) { walls(e); e.setLight(light(1, 420, 200, 380)); e.setLight(light(2, 700, 120, 260, 0.8f, 0xFF6030)); e.setLight(light(3, 250, 440, 200, 0.7f, 0x4080FF)); });
	std::uint64_t uid = 9000;   // (outside: a static in there would be one per fn, and the card tells images apart by it)
	auto image = [&uid](auto fn, int size) { auto im = std::make_shared<LightImage>(); im->size = size; im->mips.assign(1, std::vector<std::uint32_t>((size_t)size * size));
		for (int y = 0; y < size; ++y) for (int x = 0; x < size; ++x) im->mips[0][(size_t)y * size + x] = fn(x * 32 / size, y * 32 / size);
		im->buildMips(); im->uid = uid++; return std::shared_ptr<const LightImage>(im); };
	const auto grid = image([](int x, int y) { return x % 16 < 3 || y % 16 < 3 ? 0xFFFFE0A0u : 0xFF204060u; }, 128);
	const auto blot = image([](int x, int y) { return (x - 10) * (x - 10) + (y - 20) * (y - 20) < 60 ? 0xFF000000u : 0x00FFFFFFu; }, 64);
	for (int tiled : { 1, 0 }) scene(tiled ? "light_images_tiled" : "light_images_single", [=](Engine& e) {   // masks and projections, moved, turned and scaled
		walls(e); e.setLight(light(1, 420, 200, 380)); e.setLight(light(2, 700, 160, 200)); e.setShape(2, SHAPE_RECTANGLE, 220, 120); e.setRotation(2, 20);
		e.setProjection(1, 0, grid); e.setImageMotion(1, 1, 0, 60, -25, 20); e.setProjection(1, 1, grid); e.setImageScale(1, 1, 1, 0.6f, 1.4f); e.setImageRotation(1, 1, 1, 50);
		e.setMask(2, 0, blot); e.setImageScale(2, 0, 0, 0.3f, 0.5f); e.setImagePosition(2, 0, 0, 30, -12); e.setProjection(2, 0, grid); e.setImageRotation(2, 1, 0, 200);
		for (int k = 0; k < 2; ++k) { e.setImageTiling(1, 1, k, tiled != 0); e.setImageTiling(2, k, 0, tiled != 0); }
		e.advanceTime(3.3);
	});
	for (int k = 0; k < 4; ++k) scene("walls_only_" + std::to_string(k), [k](Engine& e) {   // behind the walls: beside a tower, in it, with effects, hidden by a fill
		walls(e); e.setLight(light(1, k == 1 ? 840 : 700, 170, 380, 0.9f, 0xD0D8FF)); e.setShadows(1, 2); e.setEdge(1, 24, k == 0 ? 0.0f : 24.0f);
		e.setLight(light(2, 250, 200, 220, 0.6f, 0xFFB060));
		if (k == 2) { e.setHaze(1, 0.4f); e.setLensFlare(1, 0.5f, 64, 6); }
		if (k == 3) { e.setArea(2, 0.5f); e.setAreaFill(2, 0, true); }
	});
	scene("lights_depth_fade", [](Engine& e) { walls(e); e.setLight(light(1, 420, 200, 480)); e.setEdge(1, 60, 60); });
	scene("soft_haze_flare", [](Engine& e) { walls(e); e.setLight(light(1, 420, 200, 380, 0.8f, 0xFFD080)); e.setShadowSoftness(1, 20); e.setHaze(1, 0.5f); e.setLensFlare(1, 0.6f, 64, 6); });
	auto fill = [](float depth, float fade, bool hide) { return [=](Engine& e) { walls(e); e.setLight(light(1, 420, 200, 100, 0.9f)); e.setRadius(1, 0); e.setEdge(1, depth, fade); e.setArea(1, 1); e.setAreaFill(1, 0, hide); }; };
	scene("area_depth_64_fade_0", fill(64, 0, true));
	scene("area_depth_64_fade_64", fill(64, 64, true));
	scene("area_depth_32_fade_16", fill(32, 16, false));
	scene("area_depth_200_fade_200", fill(200, 200, true));
	auto hidden = [](float depth, float fade, int extra) { return [=](Engine& e) {   // a room below the floor of the lit one, its light hidden: none of it in the floor
		e.addObstacle(0, { 0, 240, W * 2, 290 }); e.addObstacle(0, { 0, 0, 16, H * 2 }); e.addObstacle(0, { W * 2 - 16, 0, W * 2, H * 2 });
		e.setLight(light(1, 300, 160, 260, 0.6f)); e.setEdge(1, depth, fade); e.setArea(1, 0.4f); e.setAreaFill(1, 0, true);
		e.setLight(light(2, 520, 350, 300)); e.setEdge(2, depth, fade); if (extra & 1) e.setSpill(2, 0.8f); if (extra & 2) e.setGlobalIllumination(0.8f, 128);
	}; };
	scene("area_hides_below_floor", hidden(40, 40, 0));
	scene("area_hides_object_on_floor", [](Engine& e) {   // the light on an object that casts shadows, standing on the floor
		walls(e); e.addCaster(77, 0); e.updateCastersRects([](long, IRect& q) { q = { 460, 436, 524, 500 }; return true; });
		Light a = light(1, 492, 468, 260, 0.6f); a.attachedObj = 77; e.setLight(a); e.setEdge(1, 14, 14); e.setArea(1, 0.3f); e.setAreaFill(1, 0, true);
	});
	scene("area_hides_below_floor_spill_gi", hidden(100, 60, 3), 0.02, 1.0);
	scene("blue_ambient", [](Engine& e) { walls(e); e.setAmbient(1); e.setAmbientColor(0xB3B3FF); e.setLight(light(1, 420, 200, 380, 1.5f)); });
	scene("colors_overlap", [](Engine& e) { walls(e); e.setLight(light(1, 400, 160, 260, 1, 0xFF0000)); e.setLight(light(2, 540, 160, 260, 1, 0x00FF00)); e.setLight(light(3, 470, 290, 260, 1, 0x0000FF)); });
	scene("colors_in_daylight", [](Engine& e) { walls(e); e.setAmbient(1); e.setLight(light(1, 300, 160, 200, 1, 0xFF0000)); e.setLight(light(2, 480, 160, 200, 1, 0x3080FF)); e.setLight(light(3, 660, 180, 200, 1, 0xFFA030)); e.setHaze(3, 0.4f); });
	scene("orange_lamp_blue_dusk", [](Engine& e) { walls(e); e.setAmbient(0.8f); e.setAmbientColor(0xA7BDFF); e.setLight(light(1, 420, 200, 300, 1.3f, 0xFFA030)); });
	scene("colors_overlap_haze", [](Engine& e) { walls(e); int id = 0; for (std::uint32_t c : { 0xFF0000, 0x00FF00, 0x0000FF }) { e.setLight(light(++id, 340.0f + 90 * id, 200, 260, 0.8f, c)); e.setHaze(id, 0.6f); } });
	scene("colored_lights_off", [](Engine& e) { walls(e); e.setLight(light(1, 420, 200, 380, 0.8f, 0xFF4020)); e.setHaze(1, 0.5f); e.setLensFlare(1, 0.6f, 64, 6); e.setDust(1, 1, 1, 2, 5, 9, -1, 0.5f); e.setTintEnabled(false); });
	auto box = [](float reach) { return [=](Engine& e) { for (int k = 0; k < 2; ++k) { const int x = 200 + 380 * k, t = 4 + 8 * k; e.addObstacle(0, { x, 120, x + 260, 120 + t }); e.addObstacle(0, { x, 400 - t, x + 260, 400 }); e.addObstacle(0, { x, 120, x + t, 400 }); e.addObstacle(0, { x + 260 - t, 120, x + 260, 400 }); }
		e.setLight(light(1, 330, 260, 200, 0.9f, 0xFFC080)); e.setLight(light(2, 700, 260, 200, 0.9f)); e.setGlobalIllumination(0.9f, reach); }; };
	scene("gi_thin_walls_300", box(300), 0.02, 1.0);
	scene("gi_thin_walls_1000", box(1000), 0.02, 1.0);
	scene("spill_at_frame_edge", [](Engine& e) { e.addObstacle(0, { 400, 0, 408, 500 }); e.setLight(light(1, 200, 60, 240, 0.8f)); e.setSpill(1, 0.7f); });
	scene("light_spill", [](Engine& e) { walls(e); e.setLight(light(1, 420, 200, 300, 0.8f)); e.setSpill(1, 0.7f); e.setEdge(1, 40, 30); });
	scene("global_illumination", [](Engine& e) { walls(e); e.setLight(light(1, 420, 200, 300, 0.9f, 0xFFC080)); e.setGlobalIllumination(0.9f, 300); e.setGiDepth(40); }, 0.02, 1.0);
	scene("dithering", [](Engine& e) { walls(e); e.setLight(light(1, 420, 200, 480, 1, 0xFFC080)); e.setLight(light(2, 700, 120, 260, 0.8f)); e.setHaze(2, 0.4f); e.setDithering(5, 4); }, 0.02, 1.5);
	scene("dithering_area", [](Engine& e) { walls(e); e.setLight(light(1, 420, 200, 100, 0.8f)); e.setRadius(1, 0); e.setEdge(1, 100, 100); e.setArea(1, 1); e.setAreaFill(1, 0, true); e.setDithering(5, 4); }, 0.02, 1.5);

	placeScene();

	GpuBloom b; b.strength = 1; b.from = 0.6f; b.size = 64;
	bloomScene("bloom", b, 0, 0, W, H);
	bloomScene("bloom_in_a_part", b, 40, 24, 600, 330);
	b.size = 256; b.strength = 2.5f; b.from = 0.5f; bloomScene("bloom_large", b, 0, 0, W, H);
	b.size = 8; bloomScene("bloom_small", b, 0, 0, W, H);
	b.size = 128; b.ditherSteps = 6; b.pattern = 3; b.camX = 101; b.camY = 37; bloomScene("bloom_dithered", b, 0, 0, W, H);

	std::string err;
	auto r = createD3D11Renderer(g_dev, g_ctx, err);
	g_ctx->OMSetRenderTargets(0, nullptr, nullptr);
	CHECK(!r->noteFrame());
	CHECK(r && !r->bloom(b, err) && !err.empty());                                                     // nothing bound: said, not a crash
	r.reset();

	auto all = [](Engine& e) { everything(e); };
	onOlderCard([&] { scene("older_card_everything", all, 0.02, 1.0); bloomScene("older_card_bloom", b, 0, 0, W, H); placeScene(); });
	stressOddFrames(); stressBadValues(); stressMakeAndDrop();
	stressMemoryByUse();
	for (unsigned seed = 1; seed <= 2; ++seed) stressLongRun(seed, 400);
	stressTimes();
	stressDebugLayer([&] { scene("debug_layer_everything", all, 0.02, 1.0); bloomScene("debug_layer_bloom", b, 0, 0, W, H); stressLongRun(9, 200); });
	std::printf("%d checks, %d failed\n", g_checks, g_fail);
	return g_fail ? 1 : 0;
}

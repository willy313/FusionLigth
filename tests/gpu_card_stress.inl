// Long and rough use of the renderer on the software graphics card, part of test_gpu_card.cpp: memory (also after making
// and dropping it many times), thousands of frames of random scenes and window sizes, unusual frames, an older card level,
// values that make no sense, and how long the parts take.

static ULONG deviceRefs() { g_dev->AddRef(); return g_dev->Release(); }
static double privateMb() {
	PROCESS_MEMORY_COUNTERS_EX m = {}; m.cb = sizeof m;
	GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&m, sizeof m);
	return m.PrivateUsage / 1048576.0;
}
// The part of it that is program code: a software card compiles the shaders to code of its own, for every way they are used.
static double codeMb() {
	MEMORY_BASIC_INFORMATION m; double sum = 0;
	for (const char* p = nullptr; VirtualQuery(p, &m, sizeof m) == sizeof m; p = (const char*)m.BaseAddress + m.RegionSize)
		if (m.State == MEM_COMMIT && m.Type == MEM_PRIVATE && (m.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY))) sum += (double)m.RegionSize;
	return sum / 1048576.0;
}
static void settle() { g_ctx->ClearState(); g_ctx->Flush(); }
// The end of a frame as in a game: what was sent is drawn before the next frame (there: the window shows it). Without it
// Direct3D keeps old textures and sent data until it gets round to them, and the process grows whatever is drawn.
static void endFrame() {
	D3D11_QUERY_DESC qd = {}; qd.Query = D3D11_QUERY_EVENT; ID3D11Query* q = nullptr;
	if (FAILED(g_dev->CreateQuery(&qd, &q))) return;
	g_ctx->End(q); g_ctx->Flush();
	BOOL done = FALSE; while (g_ctx->GetData(q, &done, sizeof done, 0) == S_FALSE) Sleep(0);
	q->Release();
}

struct Dice {
	std::mt19937 g;
	explicit Dice(unsigned s) : g(s) {}
	int n(int k) { return (int)(g() % (unsigned)k); }
	float f(float a, float b) { return a + (b - a) * (g() % 10001) / 10000.0f; }
};

static void everything(Engine& e) {
	walls(e); e.setAmbient(0.2f);
	e.setLight(light(1, 420, 200, 380, 0.8f, 0xFFD080)); e.setHaze(1, 0.5f); e.setLensFlare(1, 0.6f, 64, 6); e.setSpill(1, 0.5f);
	e.setLight(light(2, 700, 120, 100)); e.setArea(2, 0.5f); e.setGlobalIllumination(0.7f, 300);
}

// Made and dropped many times: the graphics card and the process are left as they were.
static void stressMakeAndDrop() {
	Engine::Settings s; s.divisor = 4; s.cell = 4;
	settle();
	const ULONG refs = deviceRefs(); double before = 0;
	GpuBloom b; b.strength = 1; b.from = 0.5f; b.size = 64; b.winW = 240; b.winH = 135;
	for (int k = 0; k < 60; ++k) {
		if (k == 15) before = privateMb();
		std::string err; auto r = createD3D11Renderer(g_dev, g_ctx, err); CHECK(r != nullptr); if (!r) return;
		Engine e(W * 2, H * 2, s); e.setGpuRays(k % 2 != 0); everything(e); e.render({ 0, 0, W * 2, H * 2 });
		GpuFrame f; e.gpuFrame(f);
		Target t(f.width, f.height); t.bind(0, 0, f.width, f.height);
		GpuPlace p; p.w = p.frameW = (float)f.width; p.h = p.frameH = (float)f.height;
		const bool ok = r->noteFrame() && r->render(f, err) && r->showLight(p, err) && r->bloom(b, err); r->doneWithFrame();
		CHECK(ok); if (!ok) { std::printf("make and drop: %s\n", err.c_str()); return; }
	}
	settle();
	const double grew = privateMb() - before;
	std::printf("made and dropped 60 times: process memory grew %.1f MB, things left on the card: %d\n", grew, (int)(deviceRefs() - refs));
	CHECK(deviceRefs() == refs); CHECK(grew < 16);
}

// One renderer for thousands of frames; now and then the picture is compared with the reference, so that anything kept
// from earlier frames that no longer fits shows.
// How it runs: with Lumen drawing (else only the frames: what Direct3D itself takes), with the window's size changing, and
// with each frame ended as in a game.
struct How { const char* name = "long run"; bool lumen = true, resize = true, ended = true, pictures = true; };
static void stressLongRun(unsigned seed, int frames, const How& how = How()) {
	Dice d(seed); const int LW = 1600, LH = 900;
	Engine::Settings s; s.divisor = 2 + d.n(3); s.cell = 1 + d.n(5);
	Engine e(LW, LH, s); std::string err; auto r = createD3D11Renderer(g_dev, g_ctx, err); CHECK(r != nullptr); if (!r) return;
	std::vector<IRect> ws; std::unique_ptr<Target> t; GpuFrame f; int w = 640, h = 360, pics = 0; float cx = 0, cy = 0;
	double early = 0; std::uint64_t most = 0; GpuBloom b; bool rays = false; e.setGpuRays(rays);
	const ULONG refs = deviceRefs(); std::string course;
	for (int k = 0; k < frames; ++k) {
		for (int q = 0; q < 3; ++q) switch (d.n(20)) {
			case 0: case 1: { Light l = light(d.n(12), d.f(-50, LW), d.f(-50, LH), d.f(20, 400), d.f(0, 1.5f), d.g() & 0xFFFFFF); l.shadowSoftness = d.n(3) ? 0 : d.f(0, 30); e.setLight(l); break; }
			case 2: e.removeLight(d.n(12)); break;
			case 3: e.setEnabled(d.n(12), d.n(2) != 0); break;
			case 4: e.setHaze(d.n(12), d.n(2) ? 0 : d.f(0, 1)); break;
			case 5: { const int i = d.n(12); e.setArea(i, d.n(2) ? 0 : d.f(0, 1)); e.setAreaFill(i, d.f(0, 0.3f), d.n(4) == 0); break; }
			case 6: e.setSpill(d.n(12), d.n(2) ? 0 : d.f(0, 1)); break;
			case 7: e.setGlobalIllumination(d.n(2) ? 0 : d.f(0, 1), d.f(30, 900)); break;
			case 8: e.setAmbient(d.f(0, 1)); e.setAmbientColor(d.g() & 0xFFFFFF); break;
			case 9: e.setDithering(d.n(3) ? 0 : 1 + d.n(8), 1 + d.n(5)); break;
			case 10: e.setLensFlare(d.n(12), d.n(2) ? 0 : d.f(0, 1), d.f(10, 90), d.n(8)); break;
			case 11: e.setEdge(d.n(12), d.f(0, 60), d.f(0, 60)); break;
			case 12: rays = d.n(2) != 0; e.setGpuRays(rays); break;
			case 13: case 14: case 15: if (ws.size() < 120) { const int x = d.n(LW), y = d.n(LH); const IRect o{ x, y, x + 4 + d.n(150), y + 4 + d.n(80) }; ws.push_back(o); e.addObstacle(0, o); } break;
			case 16: case 17: if (!ws.empty()) { const size_t i = (size_t)d.n((int)ws.size()); e.removeObstacle(0, ws[i]); ws.erase(ws.begin() + (std::ptrdiff_t)i); } break;
			case 18: if (d.n(30) == 0) e.setPixelSize(1 + d.n(6)); break;
			default: b.strength = d.n(3) ? 0 : d.f(0, 2); b.size = d.f(8, 256); b.from = d.f(0.3f, 0.9f); break;
		}
		if (how.resize && k % 40 == 39) { w = 160 + d.n(700); h = 120 + d.n(400); }       // the window is resized
		cx = (std::max)(0.0f, (std::min)((float)(LW - w), cx + d.f(-9, 11))); cy = (std::max)(0.0f, (std::min)((float)(LH - h), cy + d.f(-6, 7)));
		if (d.n(200) == 0) { cx = d.f(0, (float)(LW - w)); cy = d.f(0, (float)(LH - h)); }
		e.advanceTime(1 / 60.0); e.render({ (int)cx, (int)cy, w, h }); e.gpuFrame(f);
		if (!t || t->w != f.width || t->h != f.height) t.reset(new Target(f.width, f.height));
		const bool look = how.pictures && k % 100 == 99;
		if (look) {
			std::vector<std::uint32_t> px((size_t)f.width * f.height);
			for (int j = 0; j < f.height; ++j) for (int i = 0; i < f.width; ++i) px[(size_t)j * f.width + i] = picture(i, j);
			t.reset(new Target(f.width, f.height, &px));
		}
		t->bind(0, 0, f.width, f.height);
		GpuPlace p; p.w = p.frameW = (float)f.width; p.h = p.frameH = (float)f.height; p.dots = f.ditherSteps > 0;
		bool ok = !how.lumen || (r->noteFrame() && r->render(f, err) && r->showLight(p, err));
		b.winW = (float)f.width; b.winH = (float)f.height; if (!look && how.lumen) ok = ok && r->bloom(b, err);
		r->doneWithFrame();
		if (how.ended) endFrame();
		CHECK(ok); if (!ok) { std::printf("long run %u, frame %d: %s\n", seed, k, err.c_str()); return; }
		most = (std::max)(most, r->memoryBytes());
		if (look) {
			e.setGpuRays(false); e.render({ (int)cx, (int)cy, w, h }); GpuFrame c; e.gpuFrame(c); e.setGpuRays(rays);   // the same frame, with the processor's rays
			CHECK(c.width == f.width && c.height == f.height);
			std::vector<float> gi, ar; if (c.giStrength > 0) gpuReferenceGi(c, gi); if (c.arSteps > 0) gpuReferenceArea(c, ar);
			const auto px = t->read(); Rgb got(px.size() * 3), ref(px.size() * 3);
			for (int j = 0; j < f.height; ++j) for (int i = 0; i < f.width; ++i) {
				const GpuShade q = gpuReferenceShade(c, i, j, nullptr, gi.empty() ? nullptr : &gi, ar.empty() ? nullptr : &ar); const size_t at = (size_t)j * f.width + i;
				for (int k3 = 0; k3 < 3; ++k3) { got[at * 3 + k3] = (float)(px[at] >> (8 * k3) & 0xFF); ref[at * 3 + k3] = (std::min)(255.0f, (std::min)(255.0f, (picture(i, j) >> (8 * k3) & 0xFF) * q.mul[k3]) + 255 * q.add[k3]); }
			}
			compare("long_run_" + std::to_string(seed) + "_" + std::to_string(++pics), got, ref, f.width, f.height, 8, 0.04, 2.0);
		}
		if (k == frames / 3) { g_ctx->Flush(); early = privateMb(); }
		if (k % (frames / 6) == frames / 6 - 1) course += " " + std::to_string((int)privateMb()) + "/" + std::to_string((int)codeMb()) + "/" + std::to_string(deviceRefs() - refs);
	}
	endFrame(); const double grew = privateMb() - early; const std::uint64_t held = r->memoryBytes();
	t.reset(); r.reset(); settle(); endFrame();
	std::printf("%s %u, %d frames: process memory grew %.1f MB in the last two thirds (MB / of it code / things on the card:%s; %d when dropped), the most held on the card %.1f MB, at the end %.1f MB\n", how.name, seed, frames, grew, course.c_str(), (int)privateMb(), most / 1048576.0, held / 1048576.0);
	if (how.ended) CHECK(grew < 48);
}

// Which use makes the process grow: one thing changes from frame to frame, everything else stays.
static void stressMemoryByUse() {
	struct Use { const char* name; std::function<void(Engine&, GpuBloom&, int)> step; };
	const Use uses[] = {
		{ "the same picture", [](Engine& e, GpuBloom&, int) { e.setLight(light(1, 420, 200, 380, 0.8f, 0xFFD080)); } },
		{ "a light moves", [](Engine& e, GpuBloom&, int k) { e.setPosition(1, 300 + (float)(k % 97), 200 + (float)(k % 31)); } },
		{ "the view scrolls", [](Engine&, GpuBloom&, int) {} },
		{ "more and fewer lights", [](Engine& e, GpuBloom&, int k) { if (k / 12 % 2) e.removeLight(20 + k % 12); else e.setLight(light(20 + k % 12, 80.0f * (k % 12), 200, 100)); } },
		{ "walls come and go", [](Engine& e, GpuBloom&, int k) { const IRect o{ 300, 60, 340, 90 }; if (k % 2) e.removeObstacle(0, o); else e.addObstacle(0, o); } },
		{ "haze and flares on and off", [](Engine& e, GpuBloom&, int k) { e.setHaze(1, k % 2 ? 0.5f : 0.0f); e.setLensFlare(1, k % 4 < 2 ? 0.6f : 0.0f, 64, 6); } },
		{ "light spill on and off", [](Engine& e, GpuBloom&, int k) { e.setSpill(1, k % 2 ? 0.5f : 0.0f); } },
		{ "area light on and off", [](Engine& e, GpuBloom&, int k) { e.setArea(1, k % 2 ? 0.5f : 0.0f); e.setAreaFill(1, 0, false); } },
		{ "bounced light on and off", [](Engine& e, GpuBloom&, int k) { e.setGlobalIllumination(k % 2 ? 0.7f : 0.0f, 300); } },
		{ "bounced light, reach changes", [](Engine& e, GpuBloom&, int k) { e.setGlobalIllumination(0.7f, 100 + (float)(k % 40) * 20); } },
		{ "bloom, size changes", [](Engine&, GpuBloom& b, int k) { b.strength = 1; b.size = 8 + (float)(k % 60) * 4; } },
		{ "bloom on and off", [](Engine&, GpuBloom& b, int k) { b.strength = k % 2 ? 1.0f : 0.0f; } },
		{ "rays on the card on and off", [](Engine& e, GpuBloom&, int k) { e.setGpuRays(k % 2 != 0); e.setPosition(1, 300 + (float)(k % 97), 200); } } };
	for (const Use& u : uses) {
		std::string err; auto r = createD3D11Renderer(g_dev, g_ctx, err); CHECK(r != nullptr); if (!r) return;
		Engine::Settings s; s.divisor = 4; s.cell = 4; Engine e(W * 2, H * 2, s); walls(e); e.setLight(light(1, 420, 200, 380, 0.8f, 0xFFD080)); e.setLight(light(2, 700, 120, 260));
		GpuFrame f; GpuBloom b; b.from = 0.5f; b.winW = W / 2.0f; b.winH = H / 2.0f; Target t(W / 2, H / 2); std::string course;
		const bool scroll = std::strstr(u.name, "scrolls") != nullptr;
		for (int k = 0; k < 160; ++k) {
			u.step(e, b, k); e.advanceTime(1 / 60.0); e.render({ scroll ? k % 50 : 0, 0, scroll ? W * 2 - 50 : W * 2, H * 2 }); e.gpuFrame(f);
			t.bind(0, 0, W / 2, H / 2); GpuPlace p; p.w = p.frameW = W / 2.0f; p.h = p.frameH = H / 2.0f;
			CHECK(r->noteFrame() && r->render(f, err) && r->showLight(p, err) && r->bloom(b, err)); r->doneWithFrame(); endFrame();
			if (k % 40 == 39) course += " " + std::to_string((int)privateMb()) + "/" + std::to_string((int)codeMb());
		}
		std::printf("memory by use: %-30s MB of the process / of it code, after 40, 80, 120, 160 frames:%s\n", u.name, course.c_str());
	}
}

// Frames of other kinds than Fusion's usual one: the light is drawn right, or refused with a reason.
static void stressOddFrames() {
	struct Kind { const char* name; DXGI_FORMAT format; UINT samples; bool depth, exact; };
	for (const Kind& q : { Kind{ "BGRA", DXGI_FORMAT_B8G8R8A8_UNORM, 1, false, true }, Kind{ "with a depth buffer", DXGI_FORMAT_R8G8B8A8_UNORM, 1, true, true }, Kind{ "sRGB", DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, 1, false, false }, Kind{ "multisampled", DXGI_FORMAT_R8G8B8A8_UNORM, 4, false, true } }) {
		std::string err; auto r = createD3D11Renderer(g_dev, g_ctx, err); CHECK(r != nullptr); if (!r) return;
		Engine::Settings s; s.divisor = 4; s.cell = 4; Engine e(400, 400, s); e.setAmbient(0.4f); e.render({ 0, 0, 100, 100 }); GpuFrame f; e.gpuFrame(f);
		D3D11_TEXTURE2D_DESC td = {}; td.Width = td.Height = 100; td.MipLevels = td.ArraySize = 1; td.Format = q.format; td.SampleDesc.Count = q.samples; td.BindFlags = D3D11_BIND_RENDER_TARGET;
		ID3D11Texture2D* tex = nullptr; ID3D11RenderTargetView* rtv = nullptr; ID3D11Texture2D* dt = nullptr; ID3D11DepthStencilView* dsv = nullptr; ID3D11Texture2D* one = nullptr; ID3D11Texture2D* stage = nullptr;
		CHECK(SUCCEEDED(g_dev->CreateTexture2D(&td, nullptr, &tex)) && SUCCEEDED(g_dev->CreateRenderTargetView(tex, nullptr, &rtv)));
		D3D11_TEXTURE2D_DESC rd = td; rd.SampleDesc.Count = 1; g_dev->CreateTexture2D(&rd, nullptr, &one);
		rd.BindFlags = 0; rd.Usage = D3D11_USAGE_STAGING; rd.CPUAccessFlags = D3D11_CPU_ACCESS_READ; g_dev->CreateTexture2D(&rd, nullptr, &stage);
		if (q.depth) { D3D11_TEXTURE2D_DESC dd = td; dd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT; dd.BindFlags = D3D11_BIND_DEPTH_STENCIL; CHECK(SUCCEEDED(g_dev->CreateTexture2D(&dd, nullptr, &dt)) && SUCCEEDED(g_dev->CreateDepthStencilView(dt, nullptr, &dsv))); g_ctx->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH, 0, 0); }
		if (rtv && one && stage) {
			const FLOAT grey[4] = { 0.8f, 0.8f, 0.8f, 1 }; g_ctx->ClearRenderTargetView(rtv, grey);
			g_ctx->OMSetRenderTargets(1, &rtv, dsv); const D3D11_VIEWPORT vp = { 0, 0, 100, 100, 0, 1 }; g_ctx->RSSetViewports(1, &vp);
			GpuPlace p; p.w = p.h = p.frameW = p.frameH = 100; GpuBloom b; b.strength = 1; b.from = 0.5f; b.size = 32; b.winW = b.winH = 100;
			std::string e1, e2; const bool lit = r->noteFrame() && r->render(f, e1) && r->showLight(p, e1);
			if (q.samples > 1) g_ctx->ResolveSubresource(one, 0, tex, 0, q.format); else g_ctx->CopyResource(one, tex);
			g_ctx->CopyResource(stage, one);
			D3D11_MAPPED_SUBRESOURCE ms = {}; int v = -1;
			if (SUCCEEDED(g_ctx->Map(stage, 0, D3D11_MAP_READ, 0, &ms))) { v = ((const unsigned char*)ms.pData)[50 * ms.RowPitch + 50 * 4]; g_ctx->Unmap(stage, 0); }
			const bool bloomed = r->bloom(b, e2); r->doneWithFrame();
			std::printf("frame %-20s light %s (204 became %d) %s, bloom %s %s\n", q.name, lit ? "drawn" : "refused", v, e1.c_str(), bloomed ? "drawn" : "refused", e2.c_str());
			CHECK(lit ? (!q.exact || (v >= 79 && v <= 84)) : !e1.empty()); CHECK(bloomed || !e2.empty());
		}
		g_ctx->OMSetRenderTargets(0, nullptr, nullptr);
		if (dsv) dsv->Release(); if (dt) dt->Release(); if (stage) stage->Release(); if (one) one->Release(); if (rtv) rtv->Release(); if (tex) tex->Release();
	}
}

// Values that make no sense, sizes no card can make: refused or drawn as something, never a crash; and a good frame after
// each is drawn as always.
static void stressBadValues() {
	std::string err; auto r = createD3D11Renderer(g_dev, g_ctx, err); CHECK(r != nullptr); if (!r) return;
	const float nan = std::nanf(""), inf = HUGE_VALF; int refused = 0;
	for (int k = 0; k < 10; ++k) {
		Engine::Settings s; s.divisor = 4; s.cell = 4; Engine e(800, 600, s); everything(e);
		const float bad = k % 3 == 0 ? nan : k % 3 == 1 ? inf : -1e30f;
		if (k < 6) { Light l = light(7, bad, 100, 200); if (k > 2) { l.x = 100; l.radius = bad; } e.setLight(l); e.setBrightness(1, bad); e.setHaze(1, bad); e.setLensFlare(1, bad, bad, k); e.setGlobalIllumination(bad, bad); e.setAmbient(bad); e.setSpill(1, bad); e.setEdge(1, bad, bad); }
		e.render({ 0, 0, 400, 300 }); GpuFrame f; e.gpuFrame(f);
		GpuPlace p; p.w = p.frameW = 100; p.h = p.frameH = 75; GpuBloom b; b.strength = 1; b.from = 0.5f; b.size = 32; b.winW = 100; b.winH = 75;
		if (k == 6) f.width = 0;
		if (k == 7) { f.width = 40000; f.height = 4; }
		if (k == 8) { p.x = bad; p.w = nan; p.frameW = 0; }
		if (k == 9) { b.strength = inf; b.size = nan; b.from = nan; b.winW = 0; }
		Target t(100, 75); t.bind(0, 0, 100, 75);
		err.clear(); const bool ok = r->noteFrame() && r->render(f, err) && r->showLight(p, err) && r->bloom(b, err); r->doneWithFrame();
		if (!ok) { ++refused; CHECK(!err.empty()); std::printf("bad values %d: refused, %s\n", k, err.c_str()); }
		if (k == 7) std::printf("a lightmap 40000 pixels wide: %s\n", ok ? "drawn" : "refused");
		Engine g(400, 400, s); g.setAmbient(0.4f); g.render({ 0, 0, 100, 100 }); GpuFrame q; g.gpuFrame(q);   // and a good frame
		std::vector<std::uint32_t> px(100 * 100, 0xFFC8C8C8); Target u(100, 100, &px); u.bind(0, 0, 100, 100);
		GpuPlace o; o.w = o.h = o.frameW = o.frameH = 100;
		const bool good = r->noteFrame() && r->render(q, err) && r->showLight(o, err); r->doneWithFrame();
		const int v = (int)(u.read()[5050] & 0xFF); CHECK(good && v >= 78 && v <= 82);
		if (!good || v < 78 || v > 82) std::printf("after bad values %d: %d (%s)\n", k, v, err.c_str());
	}
	std::printf("bad values: 10 frames, %d refused, no crash\n", refused);
}

// How long the parts take here (the processor does the card's work: only good for comparing them with each other).
static void stressTimes() {
	struct Part { const char* name; std::function<void(Engine&)> make; };
	auto lamps = [](Engine& e) { e.setLight(light(1, 420, 200, 380)); e.setLight(light(2, 700, 120, 260)); };
	const Part parts[] = {
		{ "2 lights", [&](Engine& e) { walls(e); lamps(e); } }, { "+ haze", [&](Engine& e) { walls(e); lamps(e); e.setHaze(1, 0.5f); } },
		{ "+ light spill", [&](Engine& e) { walls(e); lamps(e); e.setSpill(1, 0.5f); } }, { "+ area light", [&](Engine& e) { walls(e); lamps(e); e.setArea(1, 0.5f); } },
		{ "+ global illumination", [&](Engine& e) { walls(e); lamps(e); e.setGlobalIllumination(0.7f, 300); } },
		{ "+ the same, many thin walls", [&](Engine& e) { for (int i = 0; i < 16; ++i) for (int j = 0; j < 9; ++j) e.addObstacle(0, i % 2 ? IRect{ i * 60, j * 60, i * 60 + 4, j * 60 + 44 } : IRect{ i * 60, j * 60, i * 60 + 44, j * 60 + 4 }); lamps(e); e.setGlobalIllumination(0.7f, 300); } } };
	for (const Part& q : parts) {
		std::string err; auto r = createD3D11Renderer(g_dev, g_ctx, err); if (!r) return;
		Engine::Settings s; s.divisor = 2; s.cell = 4; Engine e(W * 2, H * 2, s); e.setGpuRays(true); q.make(e);
		Target t(W * 2, H * 2); GpuFrame f; std::chrono::steady_clock::time_point t0; const int n = 24;
		for (int k = -2; k < n; ++k) {
			if (k == 0) { t.read(); t0 = std::chrono::steady_clock::now(); }
			e.setPosition(1, 420 + (float)(k % 5), 200); e.render({ 0, 0, W * 2, H * 2 }); e.gpuFrame(f);
			t.bind(0, 0, W * 2, H * 2); GpuPlace p; p.w = p.frameW = W * 2.0f; p.h = p.frameH = H * 2.0f;
			CHECK(r->noteFrame() && r->render(f, err) && r->showLight(p, err)); r->doneWithFrame();
		}
		t.read();
		std::printf("time %-28s %.1f ms per frame, %.1f MB on the card\n", q.name, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / n, r->memoryBytes() / 1048576.0);
	}
}

// What Direct3D itself says about wrong use, where its debug layer is installed.
static void stressDebugLayer(const std::function<void()>& run) {
	ID3D11Device* const dev = g_dev; ID3D11DeviceContext* const ctx = g_ctx; ID3D11Device* d2 = nullptr; ID3D11DeviceContext* c2 = nullptr;
	if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_DEBUG, nullptr, 0, D3D11_SDK_VERSION, &d2, nullptr, &c2))) { std::printf("debug layer: not installed here, skipped\n"); return; }
	g_dev = d2; g_ctx = c2; ID3D11InfoQueue* iq = nullptr; d2->QueryInterface(__uuidof(ID3D11InfoQueue), (void**)&iq);
	if (iq) iq->SetMessageCountLimit(5000);
	run();
	if (iq) {
		int serious = 0; std::set<int> seen;
		for (UINT64 i = 0; i < iq->GetNumStoredMessages(); ++i) {
			SIZE_T len = 0; iq->GetMessage(i, nullptr, &len); std::vector<char> buf(len); D3D11_MESSAGE* m = (D3D11_MESSAGE*)buf.data();
			if (FAILED(iq->GetMessage(i, m, &len)) || m->Severity > D3D11_MESSAGE_SEVERITY_WARNING) continue;
			serious += m->Severity <= D3D11_MESSAGE_SEVERITY_ERROR; if (seen.insert((int)m->ID).second) std::printf("debug layer: %.300s\n", m->pDescription);
		}
		std::printf("debug layer: %d errors, %d kinds of message\n", serious, (int)seen.size()); CHECK(serious == 0); iq->Release();
	}
	c2->ClearState(); c2->Release(); d2->Release(); g_dev = dev; g_ctx = ctx;
}

// A card that only knows Direct3D 10.
static void onOlderCard(const std::function<void()>& run) {
	ID3D11Device* const dev = g_dev; ID3D11DeviceContext* const ctx = g_ctx; ID3D11Device* d2 = nullptr; ID3D11DeviceContext* c2 = nullptr;
	const D3D_FEATURE_LEVEL want[] = { D3D_FEATURE_LEVEL_10_0 }; D3D_FEATURE_LEVEL got = D3D_FEATURE_LEVEL_11_0;
	CHECK(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, want, 1, D3D11_SDK_VERSION, &d2, &got, &c2)) && got == D3D_FEATURE_LEVEL_10_0);
	if (d2) { g_dev = d2; g_ctx = c2; run(); c2->ClearState(); c2->Release(); d2->Release(); g_dev = dev; g_ctx = ctx; }
}

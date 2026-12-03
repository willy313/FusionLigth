// Lumen extension, part of LumenExt.cpp: Getting the lightmap on screen: mask surfaces, the direct method and the GPU method (Direct3D 11).
// (LumenExt.cpp includes its parts in order, as one source file: each part uses what the parts before it define.)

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

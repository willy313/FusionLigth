// Lumen extension, part of LumenExt.cpp: Getting the lightmap on screen with the graphics card (Direct3D 11).
// (LumenExt.cpp includes its parts in order, as one source file: each part uses what the parts before it define.)

void LumenGfxDelete::operator()(LumenGfx* g) const { delete g; }
LumenState::~LumenState() = default;

// ------------------------------------------------------------------ the wall grid's cell size ("Shadow precision")
// The size asked for, or the next larger one if the wall grids would go over the memory budget. A wall grid holds 1 byte
// per cell for each Lumen layer with walls (at least two counted: one layer and backdrops). The graphics card's obstacle
// map (2 bytes per cell) is filled from these grids as it is sent and lives only on the card, so it is not counted here.
// LIMITATION: the budget is fixed (no property, by choice); 1 px on a very large frame (10,240 x 6,000 needs about 117 MB)
// is refused and the next size that fits is used, which DebugInformation and LastErrorMessage report. The layer count is
// taken when the size is chosen (start, frame resize, Set shadow precision); layers that get walls later are not counted,
// so a scene with many walled Lumen layers can go somewhat over the budget.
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

// ------------------------------------------------------------------ the frame surface
// DarkEdif's CreateFromMainWindow wraps Fusion's frame surface once per run, in a static, and returns that wrapper from then
// on; after "Restart the current frame" nothing was drawn (the scene showed fully lit), which fits a window surface that
// Fusion rebuilt while the static still pointed at the old one. So the current surface is fetched on every draw
// (WinGetSurface, what CreateFromMainWindow itself calls) and wrapped again whenever it changes.
static Surface& frameSurface(Extension& e, LumenState& S) {
	Surface& cached = Surface::CreateFromMainWindow(e.rhPtr);   // still called once: it fills DarkEdif's driver info
#ifdef _WIN32
	cSurface* cur = WinGetSurface((int)Edif::SDK->mV->mvIdEditWin);
	if (cur && cur->IsValid()) {
		if (!S.gfx->frame || S.gfx->frameSurf != cur) {
			if (S.gfx->frameSurf && S.gfx->frameSurf != cur) { ++S.frameSurfaceChanges; crumb("display: the frame surface changed, wrapping the new one"); }
			S.gfx->frame = std::make_unique<Surface>(e.rhPtr, cur, true);
			S.gfx->frameSurf = cur;
		}
		return *S.gfx->frame;
	}
#else
	(void)S;
#endif
	return cached;
}

// ------------------------------------------------------------------ the renderer
// Fusion's Direct3D 11 device and context come from the frame surface's GetDriverInfo. Any other display mode (Direct3D 8
// or 9, Standard) has no such device: Lumen then draws nothing, and LastErrorMessage and DebugInformation say why.
#ifdef _WIN32
static std::unique_ptr<lumen::GpuRenderer> startRenderer(cSurface* fs, std::string& why) {
	// Decided by the version GetDriverInfo reports, as DarkEdif does: the first Fusion test, set to Direct3D 11, did not
	// report SurfaceDriver::Direct3D11 from GetDriver().
	const int drv = fs->GetDriver();
	if (drv < (int)SurfaceDriver::Direct3D9) { why = "not a Direct3D display mode (driver " + std::to_string(drv) + ")"; return nullptr; }
	const ULONG size = fs->GetDriverInfo(nullptr);
	if (size < sizeof(std::uint32_t) * 2 || size > 4096) { why = "no driver information (size " + std::to_string((unsigned long)size) + ")"; return nullptr; }
	std::vector<std::uint8_t> buf((std::max)((size_t)size, sizeof(FusionD3DSurfDriverInfo)), 0);
	FusionD3DSurfDriverInfo* info = reinterpret_cast<FusionD3DSurfDriverInfo*>(buf.data());
	info->surfInfoSize = size;
	fs->GetDriverInfo(info);
	if (info->D3DVersion != 11) { why = "Direct3D " + std::to_string(info->D3DVersion) + " display mode"; return nullptr; }
	crumb("gpu: driver " + std::to_string(drv) + ", Direct3D " + std::to_string(info->D3DVersion) + ", info size " + std::to_string((unsigned long)size));
	return createD3D11Renderer(info->D3DDevice.D3DGenericDevice, info->D3DContextOrTech.D3DGenericDeviceCtxOrTech, why);
}
#else
// Tests (Linux): a renderer that works out the pixels with gpuReferencePixel (tests/test_ext.cpp), or none.
std::unique_ptr<lumen::GpuRenderer> lumenTestRenderer(std::string& why);
static std::unique_ptr<lumen::GpuRenderer> startRenderer(cSurface*, std::string& why) { return lumenTestRenderer(why); }
#endif

static bool gpuSetup(LumenState& S, cSurface* fs) {
	LumenGfx& G = *S.gfx;
	if (G.gpu) return true;
	if (G.failed) return false;
	if (!fs) { G.note = "waiting for Fusion's frame surface"; return false; }   // (tried again at the next draw)
	std::string why;
	G.gpu = startRenderer(fs, why);
	if (!G.gpu) {
		// Tried once: the display mode does not change while the application runs.
		G.failed = true;
		G.note = "not drawing: " + why + ". Lumen needs the Direct3D 11 display mode";
		S.lastError = "Lumen draws no lighting: " + why + ". Set the application's display mode to Direct3D 11";
		crumb("gpu: " + G.note);
		return false;
	}
	G.note = G.gpu->describe();
	crumb("gpu: " + G.note);
	return true;
}

// A Fusion render-target texture; null and the reason in note if it cannot be made.
static std::unique_ptr<cSurface, CSurfaceDelete> newTarget(cSurface* fs, int w, int h, std::string& note) {
	cSurface* proto = nullptr;
	if (!GetSurfacePrototype(&proto, 32, (int)SurfaceType::HWA_RenderTargetTexture, fs->GetDriver()) || !proto) {
		note = "no render target prototype (driver " + std::to_string(fs->GetDriver()) + ")"; return nullptr;
	}
	std::unique_ptr<cSurface, CSurfaceDelete> rt(new cSurface());
	rt->Create(w, h, proto);
	if (!rt->IsValid()) { note = "render target not created"; return nullptr; }
	return rt;
}
// The one the renderer draws into, sized to the lightmap.
static bool gpuTarget(LumenGfx& G, cSurface* fs, int w, int h) {
	if (G.target && G.targetW == w && G.targetH == h) return true;
	G.target.reset();
	G.target = newTarget(fs, w, h, G.note);
	if (!G.target) return false;
	G.targetW = w; G.targetH = h;
	return true;
}

// Whether the last picture still covers the window at camera (camX, camY), so a frame may be skipped (frame skipping).
static bool drawnCoversView(const LumenState& S, int camX, int camY) {
	if (!S.gfx) return false;
	const LumenGfx& G = *S.gfx;
	const int d = G.pixel;
	return G.drawn && camX >= G.texOriginX && camY >= G.texOriginY &&
		camX + S.winW <= G.texOriginX + G.mw * d && camY + S.winH <= G.texOriginY + G.mh * d;
}

// Draws the engine's lightmap on the graphics card: the engine has cast the shadow rays (or left them to the card); the
// pixel shader shades the lightmap into the render target (bound with BeginRendering). False: nothing new to show.
static bool drawLightmap(Extension& e, LumenState& S) {
	using clk = std::chrono::steady_clock;
	const auto t0 = clk::now();
	if (!S.gfx) S.gfx.reset(new LumenGfx());
	LumenGfx& G = *S.gfx;
	Surface& D = frameSurface(e, S);
	if (!gpuSetup(S, D.surf)) return false;
	// Rays on the graphics card too, when its ray pass started and the frame's obstacle map fits in one texture (8192 cells
	// each way works on every Direct3D 10/11 card); otherwise the processor casts them.
	const bool raysOnCard = G.gpu->canCastRays() && S.engine.grid().cellsWide() <= 8192 && S.engine.grid().cellsHigh() <= 8192;
	if (raysOnCard != S.engine.gpuRays()) {          // switch over and calculate this frame again at once
		S.engine.setGpuRays(raysOnCard);
		lumen::View v; v.camX = S.lastCamX; v.camY = S.lastCamY; v.width = S.winW; v.height = S.winH;
		S.engine.render(v);
	}
	lumen::GpuFrame f;
	S.engine.gpuFrame(f);
	f.premultiplied = G.premultiplied;
	const auto tPrep = clk::now();
	S.gpuPrepMs = std::chrono::duration<double, std::milli>(tPrep - t0).count();
	if (!gpuTarget(G, D.surf, f.width, f.height)) return false;
	static int logged = 0;
	const bool logIt = logged < 3;
	const int begin = G.target->BeginRendering(TRUE, 0);
	const auto tb = clk::now();
	if (logIt) { ++logged; crumb("gpu: render " + std::to_string(f.width) + "x" + std::to_string(f.height) + ", " + std::to_string(f.lights.size()) + " lights, BeginRendering " + std::to_string(begin)); }
	std::string err;
	const bool ok = G.gpu->render(f, err);
	const auto te = clk::now();
	G.target->EndRendering();
	const auto t1 = clk::now();
	S.gpuFusionMs = std::chrono::duration<double, std::milli>((tb - tPrep) + (t1 - te)).count();   // BeginRendering + EndRendering
	S.gpuOwnMs = std::chrono::duration<double, std::milli>(te - tb).count();                      // Lumen's uploads and draw call
	S.gpuMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
	if (logIt) crumb(ok ? "gpu: rendered" : "gpu: " + err);
	if (!ok) { G.note = "the last pass failed: " + err; S.lastError = "Lumen: the graphics card pass failed: " + err; return false; }
	++S.gpuPasses;
	{ const std::uint64_t b = G.gpu->lastPassBytes(); S.hw.gpuBytes += b; S.hw.gpuWindow += b; ++S.hw.passes; ++S.hw.passesWindow; }
	G.mw = f.width; G.mh = f.height; G.pixel = (int)f.pixel; G.dots = f.ditherSteps > 0; G.texOriginX = (int)f.originX; G.texOriginY = (int)f.originY;
	G.drawn = true;
	return true;
}

// Stretches the last picture over the window (camera read now, at draw time: no lag of a frame).
static void showLightmap(Extension& e, LumenState& S, Surface& D) {
	(void)S;
	const LumenGfx& G = *S.gfx;
	if (!G.target || !D.surf) return;
	const int d = G.pixel;
	const int tx = G.texOriginX - e.rhPtr->get_WindowX(), ty = G.texOriginY - e.rhPtr->get_WindowY();
	const ULONG flags = (ULONG)(G.dots ? BlitOptions::CopyAlpha : BlitOptions::CopyAlpha | BlitOptions::AntiAliasing);   // (dithering: sharp dots)
	G.target->Stretch(*D.surf, tx, ty, G.mw * d, G.mh * d, 0, 0, G.mw, G.mh, BMODE_TRANSP, BOP_COPY, 0, flags);
}

// Fusion collects what objects draw and sends it to the card later; BeginRendering on another surface makes it send all of
// it. measure: also how the last of it (the lightmap just stretched) was mixed with the frame. False: no surface for it.
static bool sendWaiting(LumenGfx& G, cSurface* fs, std::string& note, int* measure = nullptr) {
	if (!G.flusher) G.flusher = newTarget(fs, 16, 16, note);
	if (!G.flusher) return false;
	G.flusher->BeginRendering(TRUE, 0);
	if (measure) *measure = G.gpu->blendMode();
	G.flusher->EndRendering();
	return true;
}

// An application's "premultiplied alpha" option decides how Fusion mixes a picture with the frame, and with that how the
// lightmap's colours must be prepared: wrongly, they are added at full strength (or come out too dark). Measured once, on
// the first draw; if it is not as assumed, the lightmap is drawn again for the next one.
static void measureBlend(LumenState& S, Surface& D) {
	LumenGfx& G = *S.gfx;
	if (G.blendTries >= 5 || !G.gpu || !D.surf) return;
	++G.blendTries;
	int mode = -1; std::string note;
	if (!sendWaiting(G, D.surf, note, &mode) || mode < 0) { if (G.blendTries == 5) crumb("gpu: colour mixing not measured " + note); return; }
	G.blendTries = 5;
	G.blendNote = mode ? "premultiplied" : "straight";
	crumb("gpu: colour mixing " + G.blendNote);
	if ((mode == 1) != G.premultiplied) { G.premultiplied = mode == 1; S.lightmapChanged = true; S.forceRedraw = true; }
}

// Bloom, right after the lightmap, over everything below Lumen. Fusion collects what objects draw and sends it to the card
// later: the lightmap just stretched and the objects below it may still be waiting, and the picture on the card is then
// not finished. sendWaiting makes Fusion send all of it (seen in Fusion: without this, what glowed
// changed with whether the lightmap was drawn anew in that frame). bloomTarget() notes the frame before.
// LIMITATION: objects in front of Lumen are drawn later and do not glow.
static void showBloom(Extension& e, LumenState& S, Surface& D) {
	LumenGfx& G = *S.gfx;
	std::string err;
	if (S.bloom.strength <= 0) {
		if (G.bloomOn && G.gpu) G.gpu->bloom(lumen::GpuBloom(), err);   // switched off: frees its textures
		G.flusher.reset(); G.bloomOn = false; G.bloomFails = 0; G.bloomNote = "off";
		return;
	}
	if (!G.gpu || !D.surf || G.bloomFails >= 60) return;                             // (about a second of failures: given up until set again)
	lumen::GpuBloom b = S.bloom;
	b.camX = (float)e.rhPtr->get_WindowX(); b.camY = (float)e.rhPtr->get_WindowY(); b.winW = (float)S.winW; b.winH = (float)S.winH;
	b.ditherSteps = S.engine.ditherSteps(); b.pattern = S.engine.ditherPattern();
	G.bloomOn = true;
	if (!G.flusher) G.flusher = newTarget(D.surf, 16, 16, err);
	if (G.flusher) G.gpu->bloomTarget();
	if (sendWaiting(G, D.surf, err) && G.gpu->bloom(b, err)) { G.bloomFails = 0; G.bloomNote = "drawn"; return; }
	G.bloomNote = "not drawn: " + err;
	if (++G.bloomFails == 60) { S.lastError = "Bloom is not drawn: " + err; crumb("bloom: " + G.bloomNote); }
}

// ------------------------------------------------------------------ light amounts from the graphics card
// Light amounts: the bounced light and light spill come from the graphics card. In each frame one was asked for, the last
// pass's grids are copied back if they are not yet (also when nothing is drawn: a still scene is not drawn again), and
// handed to the engine once they have arrived (a frame later; nothing waits for the card). Called from LumenDisplay.
void lumenSyncGpuGrids(LumenState& S) {
	if (!S.gfx || !S.gfx->gpu) return;
	if (S.engine.takeLevelAsked()) S.gfx->gpu->refreshGridCopies();
	lumen::GpuGridCopy gi, sp;
	if (S.gfx->gpu->takeGridCopies(gi, sp)) { S.engine.setGiReadback(std::move(gi)); S.engine.setSpillReadback(std::move(sp)); }
}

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

// Whether the last picture still covers the window at camera (camX, camY), so a frame may be skipped (frame skipping).
static bool drawnCoversView(const LumenState& S, int camX, int camY) {
	if (!S.gfx) return false;
	const LumenGfx& G = *S.gfx;
	const int d = G.pixel;
	return G.drawn && camX >= G.texOriginX && camY >= G.texOriginY &&
		camX + S.winW <= G.texOriginX + G.mw * d && camY + S.winH <= G.texOriginY + G.mh * d;
}

// Draws the engine's lightmap on the graphics card: the engine has cast the shadow rays (or left them to the card); the
// pixel shader shades the lightmap into textures of Lumen's own. False: nothing new to show.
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
	const auto tPrep = clk::now();
	S.gpuPrepMs = std::chrono::duration<double, std::milli>(tPrep - t0).count();
	static int logged = 0;
	const bool logIt = logged < 3;
	if (logIt) { ++logged; crumb("gpu: render " + std::to_string(f.width) + "x" + std::to_string(f.height) + ", " + std::to_string(f.lights.size()) + " lights"); }
	std::string err;
	const bool ok = G.gpu->render(f, err);
	S.gpuMs = std::chrono::duration<double, std::milli>(clk::now() - t0).count();
	if (logIt) crumb(ok ? "gpu: rendered" : "gpu: " + err);
	if (!ok) { G.note = "the last pass failed: " + err; S.lastError = "Lumen: the graphics card pass failed: " + err; return false; }
	++S.gpuPasses;
	{ const std::uint64_t b = G.gpu->lastPassBytes(); S.hw.gpuBytes += b; S.hw.gpuWindow += b; ++S.hw.passes; ++S.hw.passesWindow; }
	G.mw = f.width; G.mh = f.height; G.pixel = (int)f.pixel; G.dots = f.ditherSteps > 0; G.texOriginX = (int)f.originX; G.texOriginY = (int)f.originY;
	G.drawn = true;
	return true;
}

// Fusion collects what objects draw and sends it to the card later; BeginRendering on another surface makes it send all of
// it. False: no surface for it.
static bool sendWaiting(LumenGfx& G, cSurface* fs, std::string& note) {
	if (!G.flusher) {
		cSurface* proto = nullptr;
		if (!GetSurfacePrototype(&proto, 32, (int)SurfaceType::HWA_RenderTargetTexture, fs->GetDriver()) || !proto) {
			note = "no render target prototype (driver " + std::to_string(fs->GetDriver()) + ")"; return false;
		}
		G.flusher.reset(new cSurface());
		G.flusher->Create(16, 16, proto);
		if (!G.flusher->IsValid()) { G.flusher.reset(); note = "render target not created"; return false; }
	}
	G.flusher->BeginRendering(TRUE, 0);
	G.flusher->EndRendering();
	return true;
}

// Bloom, right after the lightmap, over everything below Lumen.
// LIMITATION: objects in front of Lumen are drawn later and do not glow.
static void showBloom(LumenState& S, int camX, int camY) {
	LumenGfx& G = *S.gfx;
	std::string err;
	if (S.bloom.strength <= 0) {
		if (G.bloomOn) G.gpu->bloom(lumen::GpuBloom(), err);                         // switched off: frees its textures
		G.bloomOn = false; G.bloomFails = 0; G.bloomNote = "off";
		return;
	}
	if (G.bloomFails >= 60) return;                                                  // (about a second of failures: given up until set again)
	lumen::GpuBloom b = S.bloom;
	b.camX = (float)camX; b.camY = (float)camY; b.winW = (float)S.winW; b.winH = (float)S.winH;
	b.ditherSteps = S.engine.ditherSteps(); b.pattern = S.engine.ditherPattern();
	G.bloomOn = true;
	if (G.gpu->bloom(b, err)) { G.bloomFails = 0; G.bloomNote = "drawn"; return; }
	G.bloomNote = "not drawn: " + err;
	if (++G.bloomFails == 60) { S.lastError = "Bloom is not drawn: " + err; crumb("bloom: " + G.bloomNote); }
}

// Puts the last lightmap over the window (camera read now, at draw time: no lag of a frame), then bloom. Lumen draws both
// on Fusion's frame itself: Fusion's own ways to draw a picture have one opacity for red, green and blue together, with
// which colours cannot mix naturally. What the objects below drew may still be waiting then (sendWaiting), so the frame is
// noted, all of it is sent, and only then is the light laid over it (seen in Fusion with bloom: without this, what
// glowed changed from frame to frame).
static void showLightmap(Extension& e, LumenState& S, Surface& D) {
	LumenGfx& G = *S.gfx;
	if (!G.gpu || !D.surf) return;
	const auto t0 = std::chrono::steady_clock::now();
	const int camX = e.rhPtr->get_WindowX(), camY = e.rhPtr->get_WindowY();
	std::string err;
	bool noted = G.gpu->noteFrame();
	bool ok = sendWaiting(G, D.surf, err);
	if (ok && !noted) noted = G.gpu->noteFrame();       // (nothing bound before: what sending bound)
	S.gpuFusionMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
	if (ok) {
		lumen::GpuPlace p;
		p.x = (float)(G.texOriginX - camX); p.y = (float)(G.texOriginY - camY);
		p.w = (float)(G.mw * G.pixel); p.h = (float)(G.mh * G.pixel);
		p.frameW = (float)(D.surf->GetWidth() > 0 ? D.surf->GetWidth() : S.winW); p.frameH = (float)(D.surf->GetHeight() > 0 ? D.surf->GetHeight() : S.winH);
		p.dots = G.dots;
		ok = G.gpu->showLight(p, err);
	}
	if (ok) { G.showFails = 0; showBloom(S, camX, camY); }
	else if (++G.showFails == 60) { S.lastError = "Lumen's light is not drawn: " + err; crumb("gpu: light not drawn: " + err); }
	G.showNote = ok ? "drawn on the frame" : "not drawn on the frame: " + err;
	G.gpu->doneWithFrame();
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

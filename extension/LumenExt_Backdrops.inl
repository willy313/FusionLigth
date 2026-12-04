// Lumen extension, part of LumenExt.cpp: Backdrop walls: reading Fusion's background collisions into the wall grid.
// (LumenExt.cpp includes its parts in order, as one source file: each part uses what the parts before it define.)

// ------------------------------------------------------------------ backdrops
// Backdrop obstacles come from Fusion's own background collision mask, through the run header's rh4ColMaskTestRect
// (the routine behind "test position against backdrop"): it answers whether a frame rectangle touches an obstacle on a
// layer (-1 = all layers) in the obstacle (0) or platform (1) plane. BackdropScanner turns those answers into grid cells.
// Unless the frame has "Total collision mask" set, Fusion keeps the mask only around the window, so only tiles completely
// inside the window are read; scrolling reveals and reads more. Backdrops that appear later need RefreshBackdropShadows.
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

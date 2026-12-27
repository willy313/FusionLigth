// Lumen extension, part of LumenExt.cpp: Objects as shadow casters: positions, image silhouettes, other extensions' collision masks.
// (LumenExt.cpp includes its parts in order, as one source file: each part uses what the parts before it define.)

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
	++S.shapeMasks;
	return result;
}

// ------------------------------------------------------------------ other extensions' collision masks
// An extension object made to cast shadows ("Make X cast shadows", like an Active) gives its collision mask: the one Fusion
// asks it for in collisions (GetRunObjectCollisionMask, in Fusion's table of extension entry points). Lumen reads it in
// tiles of 16 x 16 grid cells, so a whole map costs once, and only tiles that change are read again.
constexpr int kExtTile = 16;
constexpr double kFollowMs = 4;          // a re-check that finds a change follows it to the tiles around it for at most this long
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
	return give(fn, "mask function of " + idText(want) + " (" + ascii(name.c_str()) + ")");
}
#endif

// The object's collision mask, or null and why.
static const sMask* extensionMask(Extension& e, LumenState& S, RunObject* ro, std::string& why) {
	if (!ro) { why = "no object"; return nullptr; }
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

// Bytes per row of another extension's mask, or 0 when its size makes no sense (not filled in yet, or wrong): reading it
// would then go outside its memory. mkWidthBytes may be a count of 16-bit words.
static int maskStride(const LumenState& S, const sMask* m) {
	const int w = m->mkWidth, h = m->mkHeight;
	if (w <= 0 || h <= 0 || w > 65536 || h > 65536 || (long long)w * h > (1LL << 29) || m->mkWidthBytes > 65536) return 0;
	const int bytes = (w + 7) / 8, words = (w + 15) / 16 * 2, need = S.maskLayout == lumen::MASK_WORD_MSB ? words : bytes;
	int stride = (int)m->mkWidthBytes;
	if (stride < bytes && stride * 2 >= words) stride *= 2;
	return stride >= need ? stride : 0;
}

// Where area lights need the walls: they fill the whole space round the window, not only their own reach. False: there are
// none on. at: the lights themselves; walls that come or go right there are looked for first, since whoever carries the
// light may be on their way through (into a room that, with the old walls, would still count as closed).
static bool areaLightWalls(const LumenState& S, const lumen::IRect& win, lumen::IRect& box, std::vector<lumen::IRect>& at, int half) {
	at.clear();
	S.engine.forEachEnabledLight([&](const lumen::Light& L) {
		if (L.area > 0) at.push_back(lumen::IRect{ (int)std::floor(L.x) - half, (int)std::floor(L.y) - half, (int)std::floor(L.x) + half, (int)std::floor(L.y) + half });
	});
	const int M = (int)lumen::kAreaRegionMargin;
	box = lumen::IRect{ win.l - M, win.t - M, win.r + M, win.b + M };
	return !at.empty();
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
		bool any = false, all = px0 >= 0 && py0 >= 0 && px1 <= X.w && py1 <= X.h;   // (all: every pixel of it a wall, as inside the ground)
		for (int my = (std::max)(0, py0); my < (std::min)(X.h, py1) && (all || !any); ++my) {
			const std::uint8_t* r = rows + (size_t)my * stride + bx0;
			for (int k = 0; k < bytes && (all || !any); ++k) { if (r[k] != empty) any = true; if (r[k] != (std::uint8_t)~empty) all = false; }
		}
		if (!any) return bits;
		if (all) { bits.fill(~0ull); return bits; }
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
			S.engine.removeLayerCells(X.gridLayer, cells, extTileRect(S, X, tx, ty));
			bits = {};
		}
	X.tiles.clear(); X.seen.clear(); X.changed.clear(); X.toRead.clear(); X.tilesX = X.tilesY = 0; X.read = false; X.solidCells = 0;
}

// The obstacle grid was cleared (another size or precision): every mask is read again.
static void extReadAgain(LumenState& S) {
	for (auto& kv : S.extCasters) { auto& X = kv.second; X.tiles.clear(); X.tilesX = X.tilesY = 0; X.read = false; X.solidCells = 0; }
}

// Once per frame: reads new masks, and what changed in those read before.
static void updateExtCasters(Extension& e, LumenState& S, const lumen::View& v) {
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
	const int C = S.engine.grid().cell();
	std::vector<std::pair<int, int>> oldCells, newCells;
	// Light reach (frame pixels), where changes are looked for: walls no light reaches cast no shadow anyone sees.
	// With global illumination on, bounced light travels its reach beyond the light: walls there matter too.
	const float gr = S.engine.giStrength() > 0 ? S.engine.giReach() : 0.0f;
	std::vector<lumen::IRect> reach;
	S.engine.forEachEnabledLight([&](const lumen::Light& L) {
		const float R = L.radius + L.edge + gr;   // (its depth into walls too: a new light waits for the walls there)
		reach.push_back(lumen::IRect{ (int)std::floor(L.x - R), (int)std::floor(L.y - R), (int)std::ceil(L.x + R), (int)std::ceil(L.y + R) });
	});
	lumen::IRect areaBox; std::vector<lumen::IRect> areaAt;   // (areaAt: only the backdrops need it)
	if (areaLightWalls(S, lumen::IRect{ v.camX, v.camY, v.camX + v.width, v.camY + v.height }, areaBox, areaAt, kExtTile * C / 2)) reach.push_back(areaBox);
	std::vector<std::uint8_t> nearTile;               // 1: in reach, 2: and looked at in this frame
	std::vector<int> nearList, follow;
	const auto msSince = [](std::chrono::steady_clock::time_point t) { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count(); };
	for (auto it = S.extCasters.begin(); it != S.extCasters.end();) {
		auto& X = it->second;
		RunObject* ro = e.Runtime.RunObjPtrFromFixed((int)it->first);
		if (!ro) { extClear(S, X); S.engine.setObjectHeight(it->first, 0); it = S.extCasters.erase(it); continue; }   // the object is gone
		std::string why;
		const sMask* m = extensionMask(e, S, ro, why);
		const int stride = m ? maskStride(S, m) : 0;
		if (stride == 0) {
			if (X.read || !X.tiles.empty()) extClear(S, X);
			X.note = m ? "mask size not usable" : why;
			++it; continue;
		}
		HeaderObject* h = ro->get_rHo();
		const int ox = h->get_X() - h->get_ImgXSpot(), oy = h->get_Y() - h->get_ImgYSpot();
		if (!X.read || ox != X.ox || oy != X.oy || m->mkWidth != X.w || m->mkHeight != X.h || stride != X.stride) {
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
					S.engine.addLayerCells(X.gridLayer, newCells, extTileRect(S, X, tx, ty));
					X.solidCells += (long)newCells.size();
				}
			const std::uint8_t* rows = reinterpret_cast<const std::uint8_t*>(m) + sizeof(sMask);
			X.stride = stride; X.seen.assign(rows, rows + (size_t)stride * X.h);
			X.changed.assign(X.tiles.size(), 0); X.toRead.clear();
			X.read = true; X.cursor = 0;
			X.note = "mask " + std::to_string(X.w) + "x" + std::to_string(X.h) + " from the extension";
		} else {
			// Changes, in the tiles within some light's reach: the mask's bytes there are compared with those seen last. A
			// whole window takes 0.1 to 0.2 ms, so a wall that goes or comes is found in the same frame.
			const int total = X.tilesX * X.tilesY, span = kExtTile * C;
			nearTile.assign((size_t)total, 0); nearList.clear();
			auto tilesIn = [&](const lumen::IRect& q, const auto& each) {
				const int tx0 = (std::max)(0, (int)std::floor((double)(q.l - X.gx0 * C) / span)), tx1 = (std::min)(X.tilesX, (int)std::ceil((double)(q.r - X.gx0 * C) / span));
				const int ty0 = (std::max)(0, (int)std::floor((double)(q.t - X.gy0 * C) / span)), ty1 = (std::min)(X.tilesY, (int)std::ceil((double)(q.b - X.gy0 * C) / span));
				for (int ty = ty0; ty < ty1; ++ty) for (int tx = tx0; tx < tx1; ++tx) each(ty * X.tilesX + tx);
			};
			for (const lumen::IRect& q : reach) tilesIn(q, [&](int t) { if (!nearTile[(size_t)t]) { nearTile[(size_t)t] = 1; nearList.push_back(t); } });
			std::sort(nearList.begin(), nearList.end());
			X.nearTiles = (int)nearList.size();
			// Looks at a tile again. One that changed has its neighbours looked at in the same frame, and so on: a floor taken
			// away or a door goes at once and whole, not bit by bit (half a hole still closes a room). Within a limit of its own.
			auto look = [&](int first) {
				follow.assign(1, first);
				for (std::size_t q = 0; q < follow.size(); ++q) {
					const int t = follow[q];
					if (nearTile[(size_t)t] != 1) continue;
					if (q > 0 && msSince(t0) >= kFollowMs) break;
					nearTile[(size_t)t] = 2;
					const int tx = t % X.tilesX, ty = t / X.tilesX;
					const auto bits = extTileBits(S, X, m, stride, tx, ty);
					auto& old = X.tiles[(size_t)t];
					if (bits == old) continue;
					extTileCells(X, tx, ty, old, oldCells); extTileCells(X, tx, ty, bits, newCells);
					const lumen::IRect r = extTileRect(S, X, tx, ty);
					S.engine.removeLayerCells(X.gridLayer, oldCells, r); S.engine.addLayerCells(X.gridLayer, newCells, r);
					X.solidCells += (long)newCells.size() - (long)oldCells.size();
					old = bits;
					for (int ny = (std::max)(0, ty - 1); ny <= (std::min)(X.tilesY - 1, ty + 1); ++ny)
						for (int nx = (std::max)(0, tx - 1); nx <= (std::min)(X.tilesX - 1, tx + 1); ++nx) follow.push_back(ny * X.tilesX + nx);
				}
			};
			const std::uint8_t* rows = reinterpret_cast<const std::uint8_t*>(m) + sizeof(sMask);
			// one run of tiles next to each other: the mask words that differ mark every tile they reach into
			auto compare = [&](int ty, int tx0, int tx1) {
				const int x0 = (std::max)(0, (X.gx0 + tx0 * kExtTile) * C - X.ox), x1 = (std::min)(X.w, (X.gx0 + tx1 * kExtTile) * C - X.ox);
				const int y0 = (std::max)(0, (X.gy0 + ty * kExtTile) * C - X.oy), y1 = (std::min)(X.h, (X.gy0 + (ty + 1) * kExtTile) * C - X.oy);
				if (x0 >= x1) return;
				const int b0 = x0 / 16 * 2, b1 = (std::min)(stride, (x1 + 15) / 16 * 2);   // whole 16-bit words: right for every bit layout
				for (int y = y0; y < y1; ++y) {
					const std::uint8_t* now = rows + (size_t)y * stride; std::uint8_t* was = X.seen.data() + (size_t)y * stride;
					if (std::memcmp(now + b0, was + b0, (size_t)(b1 - b0)) == 0) continue;
					for (int b = b0; b < b1; b += 2) {
						const int n = (std::min)(2, b1 - b);
						if (std::memcmp(now + b, was + b, (size_t)n) == 0) continue;
						std::memcpy(was + b, now + b, (size_t)n);
						const int off = X.ox - X.gx0 * C, t0x = (b * 8 + off) / span, t1x = (std::min)(X.tilesX - 1, (b * 8 + 15 + off) / span);
						for (int tx = t0x; tx <= t1x; ++tx) {
							const int t = ty * X.tilesX + tx;
							if (!X.changed[(size_t)t]) { X.changed[(size_t)t] = 1; X.toRead.push_back(t); }
						}
					}
				}
			};
			std::size_t k = (std::size_t)(std::lower_bound(nearList.begin(), nearList.end(), X.cursor * X.tilesX) - nearList.begin());
			X.cursor = 0;
			for (std::size_t n = 0; n < nearList.size();) {
				if (k >= nearList.size()) k = 0;
				const int t = nearList[k], ty = t / X.tilesX;
				if (n > 0 && msSince(t0) >= S.extRecheckMs) { X.cursor = ty; break; }   // (the rest in the next frame)
				std::size_t e1 = k + 1;
				while (e1 < nearList.size() && nearList[e1] == nearList[e1 - 1] + 1 && nearList[e1] / X.tilesX == ty) ++e1;
				compare(ty, t % X.tilesX, nearList[e1 - 1] % X.tilesX + 1);
				n += e1 - k; k = e1;
			}
			// the tiles that changed are read again (those out of reach once a light reaches them)
			std::size_t kept = 0;
			for (const int t : X.toRead) {
				if (nearTile[(size_t)t] == 1 && msSince(t0) < kFollowMs) look(t);
				if (nearTile[(size_t)t] == 2) X.changed[(size_t)t] = 0; else X.toRead[kept++] = t;
			}
			X.toRead.resize(kept);
		}
		++it;
	}
	S.lastExtMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

// An object casting a shadow, as the engine asks for it each frame: its rectangle, and its silhouette when it is a plain
// Active (not rotated, not mirrored) and exact shapes are on.
static bool objCaster(Extension& e, LumenState& S, long fixed, lumen::CasterInfo& ci) {
	RunObject* ro = e.Runtime.RunObjPtrFromFixed((int)fixed);
	if (!ro) return false;
	HeaderObject* h = ro->get_rHo();
	const int left = h->get_X() - h->get_ImgXSpot(), top = h->get_Y() - h->get_ImgYSpot();
	ci.rect = { left, top, left + h->get_ImgWidth(), top + h->get_ImgHeight() };
	ci.mask = nullptr; ci.shapeKey = 0;
	// Silhouette only for plain Active objects: not rotated, not mirrored, and with a current image.
	if (h->hoType == (short)OBJ::ACTIVE && S.shapeMode != 0) {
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

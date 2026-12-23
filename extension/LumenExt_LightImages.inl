// Lumen extension, part of LumenExt.cpp: Light masks and projections: Fusion images and animations made into light images, and their cache.
// (LumenExt.cpp includes its parts in order, as one source file: each part uses what the parts before it define.)

// ------------------------------------------------------------------ light images (mask, projection)
// A light image is read from Fusion's image bank (an Active's animation frame), shrunk to its quality's size (32 to 512
// pixels) and kept per image number. Alpha channel or transparent colour, whichever the image has.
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
// Keeps an image made for (imageId, quality) in the cache. Null too (it could not be read): not tried again every frame.
static std::shared_ptr<const lumen::LightImage> keepImage(LumenState& S, int imageId, int quality, std::shared_ptr<lumen::LightImage> im) {
	if (im) im->uid = ++S.imageUid;
	LumenState::CachedImage& c = S.imageCache[{ imageId, quality }];
	c.im = im; c.used = ++S.imageTick; c.bytes = im ? im->bytes() : 0;
	S.imageCacheBytes += c.bytes;
	trimImageCache(S);
	return im;
}

// A Fusion image's pixels (0xAARRGGBB) and its hot spot, in image widths.
struct BankImage { int w = 0, h = 0; std::vector<std::uint32_t> argb; float hotX = 0.5f, hotY = 0.5f; };

#ifdef FUSION_INTERNAL_ACCESS
// The colours of a memory surface, row by row from its memory (asking for each pixel took long enough to see on large
// images). How the memory lies is measured first: Lumen's own copy gets a known colour in its first bytes, which GetPixel
// then finds in the top or the bottom row. False when that does not tell: the caller asks for each pixel.
static bool readColourRows(cSurface& mem, int w, int h, std::vector<std::uint32_t>& rgb) {
	const int bytes = mem.GetDepth() / 8, pitch = std::abs(mem.GetPitch());
	if ((bytes != 3 && bytes != 4) || pitch < w * bytes) return false;
	std::uint8_t* buf = mem.LockBuffer();
	if (!buf) return false;
	const std::uint8_t was[3] = { buf[0], buf[1], buf[2] };
	buf[0] = 10; buf[1] = 20; buf[2] = 30;
	mem.UnlockBuffer(buf);
	COLORREF top = 0, bottom = 0;
	const bool asked = mem.GetPixel(0, 0, top) && mem.GetPixel(0, h - 1, bottom);
	buf = mem.LockBuffer();
	if (!buf) return false;
	buf[0] = was[0]; buf[1] = was[1]; buf[2] = was[2];
	const COLORREF blueFirst = RGB(30, 20, 10), redFirst = RGB(10, 20, 30);
	const bool atTop = top == blueFirst || top == redFirst, atBottom = bottom == blueFirst || bottom == redFirst;
	const bool known = asked && (atTop != atBottom || (h == 1 && atTop));
	if (known) {
		const int r = (atTop ? top : bottom) == blueFirst ? 2 : 0, b = 2 - r;
		for (int y = 0; y < h; ++y) {
			const std::uint8_t* p = buf + (size_t)(atTop ? y : h - 1 - y) * pitch;
			std::uint32_t* o = &rgb[(size_t)y * w];
			for (int x = 0; x < w; ++x, p += bytes) o[x] = ((std::uint32_t)p[r] << 16) | ((std::uint32_t)p[1] << 8) | p[b];
		}
	}
	mem.UnlockBuffer(buf);
	return known;
}
#endif

// Reads image imageId of Fusion's image bank. False when it cannot be read (or is over 4096 pixels a side).
static bool readBankImage(Extension& e, int imageId, BankImage& out) {
	bool ok = false;
#ifdef FUSION_INTERNAL_ACCESS
	cSurface bank;
	if (imageId <= 0 || !LockImageSurface(e.rhPtr->rhIdAppli, (ULONG)imageId, bank, (int)LockImageSurfaceMode::ReadBlitOnly)) return false;
	const int w = bank.GetWidth(), h = bank.GetHeight();
	const bool hasAlpha = bank.HasAlpha() != FALSE;
	const std::uint32_t key = fromColorRef(bank.GetTransparentColor() & 0xFFFFFF);
	cSurface mem;
	if (w > 0 && h > 0 && w <= 4096 && h <= 4096 && copyToMemory(bank, mem, hasAlpha)) {
		out.w = w; out.h = h; out.argb.assign((size_t)w * h, 0);
		if (!readColourRows(mem, w, h, out.argb))
			for (int y = 0; y < h; ++y)
				for (int x = 0; x < w; ++x) { COLORREF c = 0; if (mem.GetPixel(x, y, c)) out.argb[(size_t)y * w + x] = fromColorRef(c); }
		const std::uint8_t* a = hasAlpha ? mem.LockAlpha() : nullptr;
		const int ap = a ? mem.GetAlphaPitch() : 0;
		for (int y = 0; y < h; ++y) {
			std::uint32_t* o = &out.argb[(size_t)y * w];
			const std::uint8_t* ar = a ? a + (std::ptrdiff_t)y * ap : nullptr;
			for (int x = 0; x < w; ++x) o[x] |= (ar ? (std::uint32_t)ar[x] : o[x] == key ? 0u : 255u) << 24;
		}
		if (a) mem.UnlockAlpha();
		Img info = {};
		if (GetImageInfos(e.rhPtr->rhIdAppli, (ULONG)imageId, &info) && info.imgWidth > 0 && info.imgHeight > 0) {
			out.hotX = (float)info.imgXSpot / info.imgWidth; out.hotY = (float)info.imgYSpot / info.imgHeight;
		}
		ok = true;
	}
	UnlockImageSurface(bank);
#else
	(void)e; (void)imageId; (void)out;
#endif
	return ok;
}

// An emissive light's shape image (lumen::makeEmissiveImage) of Fusion image imageId, kept in the light image cache
// (its quality key -1). Null when the image cannot be read or has nothing solid.
static std::shared_ptr<const lumen::LightImage> emissiveImageFor(Extension& e, LumenState& S, int imageId) {
	auto it = S.imageCache.find({ imageId, -1 });
	if (it != S.imageCache.end()) { it->second.used = ++S.imageTick; return it->second.im; }
	BankImage src;
	return keepImage(S, imageId, -1, readBankImage(e, imageId, src) ? lumen::makeEmissiveImage(src.argb.data(), src.w, src.h, src.hotX, src.hotY) : nullptr);
}

// A mask or projection image from `src`: shrunk (or stretched) to the quality's size, or the smallest size that holds the
// image if that is less (a small image is not blown up). Each target pixel averages the source pixels under it, colour
// weighted by alpha.
static std::shared_ptr<lumen::LightImage> shrinkImage(const BankImage& src, int quality) {
	const int w = src.w, h = src.h;
	int T = lumen::kLightImageSizes[quality];
	while (T > lumen::kLightImageSizes[0] && T / 2 >= (std::max)(w, h)) T /= 2;
	auto out = std::make_shared<lumen::LightImage>();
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
					const std::uint32_t v = src.argb[(size_t)y * w + x];
					const double al = (v >> 24) / 255.0;
					sa += al; sr += al * ((v >> 16) & 0xFF); sg += al * ((v >> 8) & 0xFF); sb += al * (v & 0xFF); ++n;
				}
			const std::uint32_t A = n ? (std::uint32_t)(sa / n * 255 + 0.5) : 0;
			const std::uint32_t R = sa > 0 ? (std::uint32_t)(sr / sa + 0.5) : 0, G = sa > 0 ? (std::uint32_t)(sg / sa + 0.5) : 0, B = sa > 0 ? (std::uint32_t)(sb / sa + 0.5) : 0;
			px[(size_t)ty * T + tx] = (A << 24) | (R << 16) | (G << 8) | B;
		}
	}
	out->buildMips();
	out->hotX = src.hotX; out->hotY = src.hotY;      // the hot spot: placed on the light's center, the image turns round it
	return out;
}

static std::shared_ptr<const lumen::LightImage> lightImageFor(Extension& e, LumenState& S, int imageId, int quality) {
	quality = (std::max)(0, (std::min)(lumen::kLightImageQualities - 1, quality));
	auto it = S.imageCache.find({ imageId, quality });
	if (it != S.imageCache.end()) { it->second.used = ++S.imageTick; return it->second.im; }
	BankImage src;
	return keepImage(S, imageId, quality, readBankImage(e, imageId, src) ? shrinkImage(src, quality) : nullptr);
}

// The frames of animation `anim`, direction `dir` of an Active (image numbers), from Fusion's animation tables
// (object common data -> AnimHeader -> Animation -> AnimDirection). A missing direction takes the nearest one, as Fusion
// does. False and a reason when the tables cannot be read.
static bool animationFrames(RunObject* ro, int anim, int dir, std::vector<int>& ids, std::string& why) {
	ids.clear();
	if (!ro) { why = "no object"; return false; }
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

// An emissive shape image from another extension's collision mask (w x h pixels, one bit each): first shrunk to at most
// 1024 pixels a side (alpha = the share of solid pixels), then made like one from an image. Null when nothing is solid.
static std::shared_ptr<lumen::LightImage> emissiveImageFromMask(const LumenState& S, const sMask* m, int stride, float hotX, float hotY) {
	const int w = m->mkWidth, h = m->mkHeight;
	const std::uint8_t* rows = reinterpret_cast<const std::uint8_t*>(m) + sizeof(sMask);
	const int kMax = 1024, fx = (w + kMax - 1) / kMax, fy = (h + kMax - 1) / kMax;
	const int W = (w + fx - 1) / fx, H = (h + fy - 1) / fy;
	std::vector<std::uint32_t> solid((size_t)W * H, 0), total((size_t)W * H, 0);
	for (int y = 0; y < h; ++y) {
		const std::uint8_t* row = rows + (size_t)y * stride;
		const size_t base = (size_t)(y / fy) * W;
		for (int x = 0; x < w; ++x) {
			++total[base + x / fx];
			if (lumen::maskBit(row, x, S.maskLayout) != S.maskInvert) ++solid[base + x / fx];
		}
	}
	std::vector<std::uint32_t> argb((size_t)W * H);
	for (size_t i = 0; i < argb.size(); ++i) argb[i] = ((total[i] ? solid[i] * 255 / total[i] : 0u) << 24) | 0xFFFFFFu;   // white
	return lumen::makeEmissiveImage(argb.data(), W, H, hotX, hotY);
}

// Another extension's object: its shape from its collision mask (only when the mask changes). False: it has none.
static bool updateEmitterFromMask(Extension& e, LumenState& S, int id, LumenState::Emitter& m, RunObject* ro) {
	const lumen::Light* L = S.engine.find(id);
	std::string why;
#ifdef FUSION_INTERNAL_ACCESS
	if (!S.maskCalibrated && S.maskLayoutSetting == 0) calibrateMaskLayout(S);
#endif
	const sMask* mk = extensionMask(e, S, ro, why);
	const int stride = mk ? maskStride(S, mk) : 0;
	if (stride == 0) {
		if (m.lastMask != (const void*)&m) { m.lastMask = &m; S.lastError = "Emissive light " + std::to_string(id) + ": no shape from the object (" + (mk ? std::string("mask size not usable") : why) + ")"; }
		return false;
	}
	HeaderObject* ho = ro->get_rHo();
	if (mk != m.lastMask || mk->mkWidth != m.maskW || mk->mkHeight != m.maskH) {
		m.lastMask = mk; m.maskW = mk->mkWidth; m.maskH = mk->mkHeight;
		auto im = emissiveImageFromMask(S, mk, stride, (float)ho->get_ImgXSpot() / mk->mkWidth, (float)ho->get_ImgYSpot() / mk->mkHeight);
		if (im) im->uid = ++S.imageUid;
		else S.lastError = "Emissive light " + std::to_string(id) + ": the object's collision mask has no solid pixel";
		m.maskImg = im;
		m.lastImg = -1;                                          // made again below
	}
	const float w = (float)mk->mkWidth, h = (float)mk->mkHeight;
	if (m.lastImg == 0 && w == m.w && h == m.h && L->shape == lumen::SHAPE_EMISSIVE && L->emitImg == m.maskImg) return true;
	m.lastImg = 0; m.w = w; m.h = h; m.angle = 0;
	S.engine.setEmissive(id, m.maskImg, w, h, L->glow, L->emitPerPixel);
	if (m.color == -1 && m.maskImg) S.engine.setColor(id, m.maskImg->average);   // a mask has no colour: white
	return true;
}

// Every frame: emissive lights take their object's image, shown size and angle (only changes are passed on).
static void updateEmitter(Extension& e, LumenState& S, int id, LumenState::Emitter& m) {
	const lumen::Light* L = S.engine.find(id);
	RunObject* ro = e.Runtime.RunObjPtrFromFixed((int)m.objFixed);
	if (!ro) return;
	if (ro->get_rHo()->hoType >= kKpxBase && ro->get_rHo() != e.rdPtr->get_rHo()) { updateEmitterFromMask(e, S, id, m, ro); return; }
	int img = 0; float w = 0, h = 0, angle = 0;
	if (rCom* roc = ro->get_roc()) {
		img = (int)roc->get_image();
		angle = roc->rcAngle;
#ifdef FUSION_INTERNAL_ACCESS
		Img info = {};
		if (img > 0 && GetImageInfos(e.rhPtr->rhIdAppli, (ULONG)img, &info)) { w = info.imgWidth * std::fabs(roc->get_scaleX()); h = info.imgHeight * std::fabs(roc->get_scaleY()); }
#endif
	}
	if (w <= 0 || h <= 0) { HeaderObject* ho = ro->get_rHo(); w = (float)ho->get_ImgWidth(); h = (float)ho->get_ImgHeight(); }
	if (img == m.lastImg && w == m.w && h == m.h && angle == m.angle && L->shape == lumen::SHAPE_EMISSIVE) return;
	const bool newImg = img != m.lastImg;
	m.lastImg = img; m.w = w; m.h = h; m.angle = angle;
	auto im = img > 0 ? emissiveImageFor(e, S, img) : nullptr;
	S.engine.setEmissive(id, im, w, h, L->glow, L->emitPerPixel);
	S.engine.setRotation(id, angle);
	if (newImg && m.color == -1 && im) S.engine.setColor(id, im->average);
}
static void updateEmitters(Extension& e, LumenState& S) {
	for (auto it = S.emitters.begin(); it != S.emitters.end();) {
		const lumen::Light* L = S.engine.find(it->first);
		// gone, or made a plain light again (a new shape)
		if (!L || L->shape != lumen::SHAPE_EMISSIVE) { it = S.emitters.erase(it); continue; }
		updateEmitter(e, S, it->first, it->second);
		++it;
	}
}

// Once per frame: every light image player shows the frame its own clock is at, or the image its object shows now.
static void updateLightImages(Extension& e, LumenState& S) {
	if (S.imagePlayers.empty()) return;
	const double now = S.engine.clock();   // the game's clock: stands still while the game is paused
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
			if (P.fps > 0) idx += (long)std::floor((now - P.start) * P.fps);
			idx = P.loop ? ((idx % n) + n) % n : (std::min)((long)n - 1, (std::max)(0L, idx));
			if (idx != P.current) { P.current = (int)idx; applyLightImage(S, id, kind, lightImageFor(e, S, P.imageIds[(size_t)idx], P.quality)); }
		}
		++it;
	}
}


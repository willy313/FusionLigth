// Lumen extension, part of LumenExt.cpp: The events: actions, conditions and expressions (what Fusion calls).
// (LumenExt.cpp includes its parts in order, as one source file: each part uses what the parts before it define.)

// ------------------------------------------------------------------ helpers
// An event given a light ID that does not exist: LastErrorMessage$ says so.
static void fail(LumenState& S, const char* what, int id) {
	char b[96]; std::snprintf(b, sizeof b, "%s (light %d)", what, id); S.lastError = b;
}

// A text expression's answer: a copy of its own in Fusion's memory. (One buffer for all of them was wrong: Fusion keeps the
// address, so two texts in one event both showed the second one.)
static const TCHAR* text(Extension& e, const std::string& s) {
	return e.Runtime.CopyString((const TCHAR*)std::wstring(s.begin(), s.end()).c_str());   // ASCII only
}

// A light goes: its light images and emissive shape go with it (another light may get the same ID).
static void forgetLight(LumenState& S, int id) {
	S.emitters.erase(id);
	for (int k = 0; k < 2 * lumen::kLightImageLayers; ++k) S.imagePlayers.erase({ id, k });
}

// ------------------------------------------------------------------ actions (in the order of the action menu)
// A new light takes the defaults (color, center fade, depth into walls) and Lumen layer 0; updating an existing light
// changes its position, radius and brightness and keeps the rest (its Lumen layer too: Set light Lumen layer changes it).
static constexpr long kCreatedTicket = 0x4C550000;       // (tells Lumen's numbers from what other events leave there)
// Gives the light's ID, or -1 when the light limit is reached.
static int createLight(Extension& e, int id, float x, float y, float radius, float brightness) {
	LumenState& S = *e.lx;
	if (id < 0) { while (S.engine.find(S.nextAutoId)) ++S.nextAutoId; id = S.nextAutoId++; }
	const lumen::Light* ex = S.engine.find(id);
	const bool isNew = ex == nullptr;
	lumen::Light l;
	if (ex) l = *ex;
	else { l.color = S.defaultColor; l.falloff = S.defaultFalloff; l.edge = S.defaultEdge; l.layer = 0; }
	l.id = id; l.x = x; l.y = y;
	if (isNew) l.radius = radius > 0 ? (std::max)(1.0f, radius) : 0.0f;   // (0: only its area fill shows)
	l.brightness = (std::max)(0.0f, brightness / 100.0f);
	if (!S.engine.setLight(l)) { S.lastError = "Light limit reached (" + std::to_string(S.engine.settings().maxLights) + " lights per Lumen object)"; return -1; }
	if (!isNew) S.engine.setRadius(id, radius);          // as Set light shape sees it: an ellipse, a rectangle or an emissive light changes with it
	S.lastLightId = id;
	// Condition 0, On light created, is queued to run after the current event's actions. Generating it here (GenerateEvent)
	// re-enters the event loop from inside an action, which DarkEdif calls unintended use; it crashed the runtime at random
	// when lights were created at Start of Frame (reported in pull request 1).
	if (isNew) {
		// Which light it is about goes with it, as a ticket: lights made in one event each get their own ID (OnLightCreated).
		// (Runtime.PushEvent(0) is this same call without the number.)
		const long ticket = kCreatedTicket + (long)(S.createdCount++ & 0xFFFF);
		S.created.push_back({ ticket, id, S.handles });
#ifdef FUSION_INTERNAL_ACCESS
		HeaderObject* const ho = e.rdPtr->get_rHo();
		CallRunTimeFunction2(ho, RFUNCTION::PUSH_EVENT, 0, ticket);
#else
		e.Runtime.PushEvent(0);
#endif
	}
	return id;
}

void Extension::CreateLightAtPosition(int p0, float p1, float p2, float p3, float p4) { createLight(*this, p0, p1, p2, p3, p4); }

// Fusion's object count at its maximum: an object just asked for was not created (see CreateLightAtObject).
static bool objectLimitReached(Extension& e) {
#ifdef FUSION_INTERNAL_ACCESS
	return e.rhPtr->rhMaxObjects > 0 && e.rhPtr->rhNObjects >= e.rhPtr->rhMaxObjects;
#else
	return false;
#endif
}

// Makes a light on an object (following it, deleted with it) and gives its ID, or -1 when no light was made.
static int createLightOn(Extension& e, int id, RunObject* obj, float radius, float brightness, float offX, float offY, bool emissive) {
	if (!obj) return -1;
	LumenState& S = *e.lx;
	const long fixed = e.Runtime.FixedFromRunObjPtr(obj);
	float ox = 0, oy = 0;
	if (!objPos(e, fixed, ox, oy)) { S.lastError = "Create light on object: object not found"; return -1; }
	if (id < 0) {
		// When Fusion cannot create an object (its object limit reached), the next action runs for every instance of the
		// object instead of the new one: each time, every instance got one more light (tens of thousands, all drawn on top
		// of each other, the game slowing to a crawl). So a new light (ID -1) is not added to an object that already has
		// one while Fusion is at its object limit, nor anywhere when it would be the same as one the object has.
		// (LastCreatedLightID then gives the object's light.)
		int has = S.engine.findAttached(fixed, offX, offY, emissive || radius > 0 ? (std::max)(1.0f, radius) : 0.0f, emissive);   // (on any Lumen layer: it may have been changed)
		if (has < 0 && objectLimitReached(e)) {
			has = S.engine.lightOn(fixed);
			if (has >= 0) S.lastError = "Create light on object: Fusion's object limit reached, no light added to an object that has one";
		}
		if (has >= 0) { S.lastLightId = has; return -1; }
	}
	id = createLight(e, id, ox + offX, oy + offY, radius, brightness);
	if (id >= 0) S.engine.attach(id, fixed, offX, offY, true);
	return id;
}

// Object parameters: Fusion calls these once for every selected instance of the chosen object.
void Extension::CreateLightAtObject(int p0, RunObject* p1, float p2, float p3, float p5, float p6) { createLightOn(*this, p0, p1, p2, p3, p5, p6, false); }

// An emissive light: a light on the object (as Create and attach light at object), whose light comes from the object's
// whole shape (its image, followed every frame: updateEmitters).
void Extension::CreateEmissiveLightAtObject(int p0, RunObject* p1, float p2, float p3, float p4, int p5) {
	LumenState& S = *lx;
	const int id = createLightOn(*this, p0, p1, p2, p3, 0, 0, true);
	if (id < 0) return;
	const lumen::Light* L = S.engine.find(id);
	// colour: 0 = the object's average, 1 = each part its own (the light white), 2 = none (white; Set light colour changes it)
	const int mode = p5 == 1 ? -2 : p5 == 2 ? 0 : -1;
	if (L->shape != lumen::SHAPE_EMISSIVE) S.engine.setEmissive(id, nullptr, 1, 1, p4 / 100.0f, mode == -2);
	else S.engine.setEmissive(id, L->emitImg, L->sx * 2, L->sy * 2, p4 / 100.0f, mode == -2);
	S.engine.setRadius(id, p2);                                    // from the shape's edge
	if (mode != -1) S.engine.setColor(id, 0xFFFFFF);
	LumenState::Emitter& m = S.emitters[id];
	m = LumenState::Emitter(); m.objFixed = Runtime.FixedFromRunObjPtr(p1); m.color = mode;
	updateEmitter(*this, S, id, m);                                // its shape now, not a frame late
}

void Extension::RemoveLight(int p0) { forgetLight(*lx, p0); if (!lx->engine.removeLight(p0)) fail(*lx, "Remove light: no such light", p0); }
void Extension::RemoveAllLights() { lx->emitters.clear(); lx->imagePlayers.clear(); lx->engine.clearLights(); }
void Extension::SetLightShapeCircle(int p0, float p1) { if (!lx->engine.setShape(p0, lumen::SHAPE_CIRCLE, p1)) fail(*lx, "Circle: no such light", p0); }
void Extension::SetLightShapeEllipse(int p0, float p1, float p2) { if (!lx->engine.setShape(p0, lumen::SHAPE_ELLIPSE, p1, p2)) fail(*lx, "Ellipse: no such light", p0); }
void Extension::SetLightShapeRectangle(int p0, float p1, float p2) { if (!lx->engine.setShape(p0, lumen::SHAPE_RECTANGLE, p1, p2)) fail(*lx, "Rectangle: no such light", p0); }
void Extension::SetLightShapeCone(int p0, float p1, float p2) { if (!lx->engine.setShape(p0, lumen::SHAPE_CONE, p1, p2)) fail(*lx, "Cone: no such light", p0); }
void Extension::SetLightPosition(int p0, float p1, float p2) { if (!lx->engine.setPosition(p0, p1, p2)) fail(*lx, "Move: no such light", p0); }
void Extension::SetLightAngle(int p0, float p1) { if (!lx->engine.setRotation(p0, p1)) fail(*lx, "Angle: no such light", p0); }
void Extension::SetLightEnabled(int p0, int p1) { if (!lx->engine.setEnabled(p0, p1 != 0)) fail(*lx, "Enable: no such light", p0); }
void Extension::SetLightBrightness(int p0, float p1) { if (!lx->engine.setBrightness(p0, p1 / 100.0f)) fail(*lx, "Brightness: no such light", p0); }

void Extension::SetLightColor(int p0, int p1, int p2, int p3) {
	if (!lx->engine.setColor(p0, rgbFrom(p1, p2, p3))) fail(*lx, "Color: no such light", p0);
}

void Extension::SetLightCenterFade(int p0, float p1) { if (!lx->engine.setFalloff(p0, p1)) fail(*lx, "Center fade: no such light", p0); }
void Extension::SetLightEdgeFade(int p0, float p1) { if (!lx->engine.setSoftness(p0, p1)) fail(*lx, "Edge fade: no such light", p0); }

// Light images. kind 0 = mask, 1 = projection.
static void setImageAnimation(Extension& e, LumenState& S, int kind, int id, RunObject* obj, int anim, int dir, float fps, int loop, int startFrame, int slot, int quality) {
	if (!S.engine.find(id)) { fail(S, kind ? "Projection: no such light" : "Mask: no such light", id); return; }
	if (slot < 0 || slot >= lumen::kLightImageLayers) { fail(S, kind ? "Projection: the slot is 0 or 1, not" : "Mask: the slot is 0 or 1, not", slot); return; }
	std::vector<int> ids; std::string why;
	auto& P = S.imagePlayers[{ id, kind * 2 + slot }];
	P = LumenState::ImagePlayer{};
	P.quality = (std::max)(0, (std::min)(lumen::kLightImageQualities - 1, quality));
	if (!animationFrames(obj, anim, dir, ids, why)) {
		// tables not readable: follow the object's own image instead (Fusion plays it), and say why
		S.imageNote = "animation not read (" + why + "): following the object's image instead";
		S.lastError = S.imageNote;
		P.follow = true; P.objFixed = obj ? e.Runtime.FixedFromRunObjPtr(obj) : 0;
		updateLightImages(e, S);
		return;
	}
	P.imageIds = ids;                                      // (frames are read when first shown)
	P.fps = (std::max)(0.0f, fps); P.loop = loop != 0;
	const int n = (int)ids.size();
	if (startFrame < 0) {                                  // random: lights sharing an animation do not move in step
		static std::uint32_t seed = 0x9E3779B9u;
		seed = seed * 1664525u + 1013904223u + (std::uint32_t)id * 2654435761u;
		P.startFrame = (int)((seed >> 8) % (std::uint32_t)n);
	} else P.startFrame = (std::min)(n - 1, startFrame);
	P.start = S.engine.clock();
	S.imageNote = "playing " + std::to_string(n) + " frames";
	updateLightImages(e, S);
}

void Extension::AddLightMask(int p0, RunObject* p1, int p2, int p3, float p4, int p5, int p6, int p7, int p8) { setImageAnimation(*this, *lx, 0, p0, p1, p2, p3, p4, p5, p6, p7, p8); }

static void removeImage(LumenState& S, int kind, int id, int slot) {
	for (int k = 0; k < lumen::kLightImageLayers; ++k) if (slot < 0 || slot == k) S.imagePlayers.erase({ id, kind * 2 + k });
	const int sl = slot < 0 ? -1 : (std::min)(lumen::kLightImageLayers - 1, slot);
	if (!(kind ? S.engine.setProjection(id, sl, nullptr) : S.engine.setMask(id, sl, nullptr))) fail(S, kind ? "Remove projection: no such light" : "Remove mask: no such light", id);
}

void Extension::RemoveLightMask(int p0, int p1) { removeImage(*lx, 0, p0, p1); }

// Light image position (pixels from the light's center), angle, motion and scale (kind 0 = mask, 1 = projection).
static bool imageSlotOk(LumenState& S, int kind, int slot, const char* what) {
	if (slot >= 0 && slot < lumen::kLightImageLayers) return true;
	fail(S, (std::string(kind ? "Projection " : "Mask ") + what + ": the slot is 0 or 1, not").c_str(), slot);
	return false;
}

static void noImageNote(LumenState& S, int kind, int id, int slot, const char* what) {   // (kept for when an image is set)
	const lumen::Light* l = S.engine.find(id);
	if (l && !(kind ? l->projs[slot] : l->masks[slot]).img)
		S.lastError = std::string(kind ? "Projection " : "Mask ") + what + ": slot " + std::to_string(slot) + " of light " + std::to_string(id) +
			" holds no " + (kind ? "projection" : "mask") + " yet (kept for when one is added)";
}

static void imagePosition(LumenState& S, int kind, int id, int slot, float x, float y) {
	if (!imageSlotOk(S, kind, slot, "position")) return;
	if (!S.engine.setImagePosition(id, kind, slot, x, y)) { fail(S, kind ? "Projection position: no such light" : "Mask position: no such light", id); return; }
	noImageNote(S, kind, id, slot, "position");
}

void Extension::SetLightMaskPosition(int p0, int p1, float p2, float p3) { imagePosition(*lx, 0, p0, p1, p2, p3); }

static void imageRotation(LumenState& S, int kind, int id, int slot, float angle) {
	if (!imageSlotOk(S, kind, slot, "angle")) return;
	if (!S.engine.setImageRotation(id, kind, slot, angle)) { fail(S, kind ? "Projection angle: no such light" : "Mask angle: no such light", id); return; }
	noImageNote(S, kind, id, slot, "angle");
}

void Extension::SetLightMaskAngle(int p0, int p1, float p2) { imageRotation(*lx, 0, p0, p1, p2); }

static void imageScale(LumenState& S, int kind, int id, int slot, float sx, float sy) {
	if (!imageSlotOk(S, kind, slot, "scale")) return;
	if (!S.engine.setImageScale(id, kind, slot, sx, sy)) { fail(S, kind ? "Projection scale: no such light" : "Mask scale: no such light", id); return; }
	noImageNote(S, kind, id, slot, "scale");
}

void Extension::SetLightMaskScale(int p0, int p1, float p2, float p3) { imageScale(*lx, 0, p0, p1, p2, p3); }

static void imageMotion(LumenState& S, int kind, int id, int slot, float sx, float sy, float turn) {
	if (!imageSlotOk(S, kind, slot, "motion")) return;
	if (!S.engine.setImageMotion(id, kind, slot, sx, sy, turn)) { fail(S, kind ? "Projection motion: no such light" : "Mask motion: no such light", id); return; }
	noImageNote(S, kind, id, slot, "motion");
}

void Extension::SetLightMaskMotion(int p0, int p1, float p2, float p3, float p4) { imageMotion(*lx, 0, p0, p1, p2, p3, p4); }

static void imageTiling(LumenState& S, int kind, int id, int slot, int on) {
	if (!imageSlotOk(S, kind, slot, "tiling")) return;
	if (!S.engine.setImageTiling(id, kind, slot, on != 0)) { fail(S, kind ? "Projection tiling: no such light" : "Mask tiling: no such light", id); return; }
	noImageNote(S, kind, id, slot, "tiling");
}

void Extension::SetLightMaskTiling(int p0, int p1, int p2) { imageTiling(*lx, 0, p0, p1, p2); }
void Extension::AddLightProjection(int p0, RunObject* p1, int p2, int p3, float p4, int p5, int p6, int p7, int p8) { setImageAnimation(*this, *lx, 1, p0, p1, p2, p3, p4, p5, p6, p7, p8); }
void Extension::RemoveLightProjection(int p0, int p1) { removeImage(*lx, 1, p0, p1); }
void Extension::SetLightProjectionPosition(int p0, int p1, float p2, float p3) { imagePosition(*lx, 1, p0, p1, p2, p3); }
void Extension::SetLightProjectionAngle(int p0, int p1, float p2) { imageRotation(*lx, 1, p0, p1, p2); }
void Extension::SetLightProjectionScale(int p0, int p1, float p2, float p3) { imageScale(*lx, 1, p0, p1, p2, p3); }
void Extension::SetLightProjectionMotion(int p0, int p1, float p2, float p3, float p4) { imageMotion(*lx, 1, p0, p1, p2, p3, p4); }
void Extension::SetLightProjectionTiling(int p0, int p1, int p2) { imageTiling(*lx, 1, p0, p1, p2); }
void Extension::SetLightSoftShadow(int p0, float p1) { if (!lx->engine.setShadowSoftness(p0, p1)) fail(*lx, "Soft shadow: no such light", p0); }

void Extension::SetLightHaze(int p0, float p1, float p2) {
	if (!lx->engine.setHaze(p0, p1 / 100.0f) || !lx->engine.setHazeStreaks(p0, p2 / 100.0f)) fail(*lx, "Haze: no such light", p0);
}

void Extension::SetLightDust(int p0, float p1, float p2, float p3, float p4, float p5, float p6, float p7) {
	if (!lx->engine.setDust(p0, p1, p2, p3, p4, p5, p6, p7 / 100.0f)) fail(*lx, "Dust particles: no such light", p0);
}

void Extension::SetLightArea(int p0, float p1, float p2, int p3) {
	if (!lx->engine.setArea(p0, p1 / 100.0f) || !lx->engine.setAreaFill(p0, p2, p3 != 0)) fail(*lx, "Area light: no such light", p0);
}

void Extension::SetLightSpill(int p0, float p1) { if (!lx->engine.setSpill(p0, p1 / 100.0f)) fail(*lx, "Light spill: no such light", p0); }
void Extension::SetLightLensFlare(int p0, float p1, float p2, int p3) { if (!lx->engine.setLensFlare(p0, p1 / 100.0f, p2, p3)) fail(*lx, "Lens flare: no such light", p0); }
void Extension::SetLightShadows(int p0, int p1) { if (!lx->engine.setShadows(p0, p1 == 2 ? 2 : p1 != 0)) fail(*lx, "Light shadows: no such light", p0); }
void Extension::SetLightDepthIntoWalls(int p0, float p1, float p2) { if (!lx->engine.setEdge(p0, p1, p2)) fail(*lx, "Depth into walls: no such light", p0); }
void Extension::SetGlobalIllumination(float p0, float p1, float p2) { lx->engine.setGlobalIllumination(p0 / 100.0f, p1 > 0 ? p1 : 160.0f); lx->engine.setGiDepth(p2); }
void Extension::SetBloom(float p0, float p1, float p2) {
	auto within = [](float v, float lo, float hi, float other) { return v == v ? (std::max)(lo, (std::min)(hi, v)) : other; };   // (not a number: other)
	lumen::GpuBloom& b = lx->bloom;
	b.strength = within(p0, 0, 500, 0) / 100.0f; b.from = within(p1, 0, 100, 70) / 100.0f; b.size = within(p2, 8, 256, 64);
	if (lx->gfx) lx->gfx->bloomFails = 0;
	lx->forceRedraw = true;
}
void Extension::SetDithering(int p0, int p1) { lx->engine.setDithering(p0, p1); }

void Extension::AttachLightToObject(int p0, RunObject* p1, float p2, float p3) {
	if (!p1) return;
	if (!lx->engine.attach(p0, Runtime.FixedFromRunObjPtr(p1), p2, p3, true)) fail(*lx, "Attach: no such light", p0);
}

void Extension::DetachLight(int p0) { if (!lx->engine.detach(p0)) fail(*lx, "Detach: no such light", p0); }

// Another extension's object (a map, for example) casts shadows through its collision mask; anything else as before.
static bool isOtherExtension(Extension& e, RunObject* ro) {
	return ro && ro->get_rHo()->hoType >= kKpxBase && ro->get_rHo() != e.rdPtr->get_rHo();   // not Lumen itself
}

// The Lumen layer an object's shadow is on: the one it casts on now, through its mask or its rectangle; -1 = it casts none.
static int shadowLayer(LumenState& S, long fixed) {
	auto it = S.extCasters.find(fixed);
	return it != S.extCasters.end() ? it->second.layer : S.engine.casterLayer(fixed);
}

// (Lumen layer: 0 for an object added now, or what Set object Lumen layer said before; one already casting shadows keeps
// its own.)
void Extension::AddShadowAtObject(RunObject* p0) {
	if (!p0) { lx->extLastNote = "the action got no object"; return; }
	const long fixed = Runtime.FixedFromRunObjPtr(p0);
	HeaderObject* h = p0->get_rHo();
	const int type = h->hoType, mine = rdPtr->get_rHo()->hoType;
	int layer = shadowLayer(*lx, fixed);
	auto asked = lx->objectLayers.find(fixed);
	if (asked != lx->objectLayers.end()) { if (layer < 0) layer = asked->second; lx->objectLayers.erase(asked); }
	layer = (std::max)(0, layer);
	const std::string who = "object type " + std::to_string(type) + " (Lumen " + std::to_string(mine) + "), rectangle " +
		std::to_string(h->get_ImgWidth()) + "x" + std::to_string(h->get_ImgHeight());
	if (isOtherExtension(*this, p0)) {
		std::string why;
		if (const sMask* m = extensionMask(*this, *lx, p0, why)) {
			lx->engine.removeCaster(fixed);      // its rectangle, used while there was no mask
			const bool had = lx->extCasters.count(fixed) != 0;
			auto& X = lx->extCasters[fixed];
			X.layer = layer;
			if (!had || X.gridLayer != lx->engine.heightLayer(X.layer, fixed)) {
				extClear(*lx, X); X.gridLayer = lx->engine.heightLayer(X.layer, fixed);
			}
			lx->extLastNote = who + ": mask " + std::to_string(m->mkWidth) + "x" + std::to_string(m->mkHeight) + " from the extension";
			return;
		}
		lx->lastError = "Extension mask not used (" + why + "): its rectangle casts the shadow";
		lx->extLastNote = who + ": " + why + ", using its rectangle";
	} else lx->extLastNote = who + (type < kKpxBase ? ": a built-in object, not an extension" : ": Lumen itself");
	auto old = lx->extCasters.find(fixed);          // (its mask, if it gave one before)
	if (old != lx->extCasters.end()) { extClear(*lx, old->second); lx->extCasters.erase(old); }
	lx->engine.addCaster(fixed, layer);
}

// A rectangle from an event's left, top, width and height (kept within reach of int: no overflow at extreme values).
static lumen::IRect rectFrom(int x, int y, int w, int h) {
	auto c = [](long long v) { return (int)(std::max)(-1000000000LL, (std::min)(1000000000LL, v)); };
	return lumen::IRect{ c(x), c(y), c((long long)x + w), c((long long)y + h) };
}

void Extension::AddShadowAtRectangle(int p0, int p1, int p2, int p3, int p4) {
	lx->engine.addObstacle(lumenLayer(p4), rectFrom(p0, p1, p2, p3));
}

void Extension::SetBackdropObstacleShadows(int p0, int p1) {
	LumenState& S = *lx;
	S.backdropObstacles = p0 != 0;
	S.engine.setBackdropTarget(p1 >= 0 ? p1 : -1);      // -1 = lights of every Lumen layer
	S.backdropReset = true;
	if (!S.backdropObstacles) { S.engine.clearBackdrops(); S.backdropStatus = "off"; }
}

void Extension::SetBackdropPlatformShadows(int p0) {
	LumenState& S = *lx;
	if (S.backdropPlatforms == (p0 != 0)) return;
	S.backdropPlatforms = p0 != 0;
	S.backdropReset = true;
}

void Extension::SetBackdropFusionLayer(int p0) {
	LumenState& S = *lx;
	const int l = p0 > 0 ? p0 - 1 : -1;                 // Fusion layers are 1-based here; 0 = every layer that scrolls with the frame
	if (S.backdropFusionLayer == l) return;
	S.backdropFusionLayer = l;
	S.backdropReset = true;
}

void Extension::RefreshBackdropShadows() { lx->backdropReset = true; }

void Extension::RemoveShadowAtObject(RunObject* p0) {
	if (!p0) return;
	const long fixed = Runtime.FixedFromRunObjPtr(p0);
	auto it = lx->extCasters.find(fixed);
	if (it != lx->extCasters.end()) { extClear(*lx, it->second); lx->extCasters.erase(it); }
	lx->engine.removeCaster(fixed);
}

void Extension::RemoveShadowAtRectangle(int p0, int p1, int p2, int p3) {
	if (!lx->engine.removeObstacleAnyLayer(rectFrom(p0, p1, p2, p3)))
		lx->lastError = "Remove shadow at custom rectangle: no rectangle with exactly that position and size";
}

void Extension::RemoveShadowsAtAllObjects() {
	for (auto& kv : lx->extCasters) extClear(*lx, kv.second);
	lx->extCasters.clear();
	lx->engine.clearCasters();
}

void Extension::RemoveShadowsAtAllRectangles(int p0) { if (p0 < 0) lx->engine.clearAllObstacles(); else lx->engine.clearObstacles(lumenLayer(p0)); }   // -1 = every layer

void Extension::SetExactObjectShapes(int p0) {
	lx->shapeMode = p0 != 0 ? 1 : 0;
	++lx->shapeVersion;                          // casters are stamped again with or without silhouettes
}

void Extension::SetObjectHeight(RunObject* p0, float p1) {
	if (!p0) return;
	const long fixed = Runtime.FixedFromRunObjPtr(p0);
	lx->engine.setObjectHeight(fixed, p1);
	auto it = lx->extCasters.find(fixed);       // another extension's object: its cells go to the grid layer of its height
	if (it != lx->extCasters.end() && it->second.gridLayer != lx->engine.heightLayer(it->second.layer, fixed)) {
		// (taken out from the grid layer they are on, then read again onto the new one)
		auto& X = it->second;
		extClear(*lx, X);
		X.gridLayer = lx->engine.heightLayer(X.layer, fixed);
	}
}

// ---- Height (z-axis): pixels above the floor. Opt-in: lights have no height, objects and backdrops are full height.
void Extension::SetLightHeight(int p0, float p1) { if (!lx->engine.setLightHeight(p0, p1)) fail(*lx, "Light height: no such light", p0); }

void Extension::SetBackdropHeight(float p0) { lx->engine.setBackdropHeight(p0); }
void Extension::SetLightLumenLayer(int p0, int p1) { if (!lx->engine.setLayer(p0, lumenLayer(p1))) fail(*lx, "Lumen layer: no such light", p0); }

// Lumen layers are always a parameter of the action that needs one, never a hidden default: Fusion runs object actions for
// the second and later instances AFTER the rest of the event's actions, so a default changed around an object action only
// reached the first instance.
void Extension::SetObjectLumenLayer(RunObject* p0, int p1) {
	if (!p0) return;
	const long fixed = Runtime.FixedFromRunObjPtr(p0);
	auto it = lx->extCasters.find(fixed);
	if (it != lx->extCasters.end()) {
		if (it->second.layer != lumenLayer(p1)) {
			extClear(*lx, it->second); it->second.layer = lumenLayer(p1); it->second.gridLayer = lx->engine.heightLayer(it->second.layer, it->first);
		}
		return;
	}
	if (lx->engine.casterLayer(fixed) >= 0) lx->engine.setCasterLayer(fixed, lumenLayer(p1));
	else lx->objectLayers[fixed] = lumenLayer(p1);      // casts no shadow yet: kept for Add shadow at object
}

// Brightness is 0 to 100 in events and properties (the engine works in 0 to 1). Above 100 is allowed: extra-bright lights.
void Extension::SetAmbientBrightness(float p0) { lx->engine.setAmbient(p0 / 100.0f); }

void Extension::SetAmbientColor(int p0, int p1, int p2) { lx->engine.setAmbientColor(rgbFrom(p0, p1, p2)); }
void Extension::SetLightmapPixelSize(int p0) { lx->engine.setPixelSize(p0); lx->lightmapChanged = true; lx->forceRedraw = true; }
void Extension::SetShadowRaysPerLight(int p0) { lx->engine.setMaxRays(p0); }

void Extension::SetShadowPrecision(int p0) {
	LumenState& S = *lx;
	S.precisionRequested = (std::max)(1, (std::min)(16, p0));
	const int c = cellFor(S.frameW, S.frameH, S.precisionRequested, S.engine.grid().layerCount(), &S.precisionNote);
	if (S.precisionNote.find("requested") != std::string::npos) S.lastError = "Shadow " + S.precisionNote.substr(7) + ": the finer size needs more memory than Lumen's 64 MB budget for walls on this frame size";
	if (c == S.engine.grid().cell()) return;
	// a new grid: walls are read again (backdrops, other extensions' masks; objects and rectangles are stamped again)
	S.engine.resizeFrame(S.frameW, S.frameH, c);
	S.backdropReset = true;
	extReadAgain(S);
	S.lightmapChanged = true; S.forceRedraw = true;
}

void Extension::SetColoredLights(int p0) { lx->engine.setTintEnabled(p0 != 0); }
void Extension::SetFrameSkipping(int p0) { lx->frameSkipMax = (std::max)(0, (std::min)(10, p0)); if (lx->skipLeft > lx->frameSkipMax) lx->skipLeft = lx->frameSkipMax; }

void Extension::SetLightImageMemoryLimit(float p0) {
	lx->imageCacheLimit = (std::size_t)((std::max)(1.0f, (std::min)(4096.0f, p0)) * 1048576.0f);
	trimImageCache(*lx);
}

void Extension::CreateCrashReport(const TCHAR* p0) {
	const std::wstring w = p0 ? std::wstring(p0) : std::wstring();
	if (w.empty()) { lx->lastError = "Create crash report: no file path"; return; }
	std::filesystem::path path(w);
	if (path.wstring() == g_crashPath) return;     // armed already (an event that runs every frame)
	// Can the file be written there? Checked now, not at the crash: open it for appending (an existing file is kept as it
	// is), and take a file this check created away again.
	std::error_code ec;
	const bool existed = std::filesystem::exists(path, ec);
	{ std::ofstream f(path, std::ios::app); if (!f) { lx->lastError = "Create crash report: cannot write to " + ascii(p0); return; } }
	if (!existed) std::filesystem::remove(path, ec);
	std::filesystem::path dump = path; dump.replace_extension(".dmp");
	g_crashPath = path.wstring(); g_dumpPath = dump.wstring();
#ifdef _WIN32
	if (!g_miniDump) { HMODULE dh = LoadLibraryW(L"dbghelp.dll"); if (dh) g_miniDump = (MiniDumpWriteDumpFn)GetProcAddress(dh, "MiniDumpWriteDump"); }
	if (!g_filterSet) { g_prevFilter = SetUnhandledExceptionFilter(lumenCrashFilter); g_filterSet = true; }
#endif
	crumb("crash report armed: " + ascii(p0));
	refreshCrashSnapshot(*lx, true);
}

void Extension::CreateLogFile(const TCHAR* p0) {
	const std::wstring w = p0 ? std::wstring(p0) : std::wstring();
	if (w.empty()) { lx->lastError = "Create log file: no file path"; return; }
	// The same file at most once a second: an event that runs every frame would write to the disk all the time.
	const auto now = std::chrono::steady_clock::now();
	if (w == lx->logPath && now - lx->logAt < std::chrono::seconds(1)) return;
	std::ofstream f(std::filesystem::path(w), std::ios::trunc);
	if (!f) { lx->lastError = "Create log file: cannot write to " + ascii(p0); return; }
	f << "Lumen log\n" + stateText(*lx, "\n");
	++lx->logFilesWritten; lx->logPath = w; lx->logAt = now;
}

// ------------------------------------------------------------------ conditions (in the order of the condition menu)
// Fusion runs this once for every event line with this condition, for each light created; LastCreatedLightID gives that light.
bool Extension::OnLightCreated() {
#ifdef FUSION_INTERNAL_ACCESS
	const long ticket = rhPtr->rhCurParam[0];         // (what createLight sent along)
	for (const auto& c : lx->created) if (c.ticket == ticket) { lx->lastLightId = c.id; break; }
#endif
	return true;
}
bool Extension::LightExists(int p0) { return lx->engine.find(p0) != nullptr; }

// The light's center is in a wall cell that blocks it: its own Lumen layer's walls, or backdrops when they block that layer.
bool Extension::LightIsInsideObstacle(int p0) {
	const lumen::Light* l = lx->engine.find(p0);
	if (!l) return false;
	return lx->engine.lightCovered(*l);   // where it is, also with its shadows off (then it shines there all the same)
}

// How lit one instance is, 0 to 100 (where: 0 = hot spot, 1 = the middle of its box, 2 = the most lit of its box's corners
// and middle). Its own shape does not shadow it (a shadow-casting player would otherwise always be in its own shadow).
static float objectLevel(Extension& e, LumenState& S, RunObject* ro, int where, int onlyLight) {
	HeaderObject* h = ro->get_rHo();
	const float x = (float)h->get_X(), y = (float)h->get_Y();
	const long fixed = (long)e.Runtime.FixedFromRunObjPtr(ro);
	auto at = [&](float px, float py) { return S.engine.lightLevel(px, py, onlyLight, fixed); };
	if (where == 0) return at(x, y) * 100.0f;
	const float l = x - (float)h->get_ImgXSpot(), t = y - (float)h->get_ImgYSpot(), w = (float)h->get_ImgWidth(), hh = (float)h->get_ImgHeight();
	const float cx = w > 0 ? l + w * 0.5f : x, cy = hh > 0 ? t + hh * 0.5f : y;
	float best = at(cx, cy);
	if (where >= 2 && w > 2 && hh > 2) {           // (corners one pixel inside the box)
		const float r = l + w - 1, b = t + hh - 1;
		best = (std::max)(best, (std::max)((std::max)(at(l + 1, t + 1), at(r, t + 1)), (std::max)(at(l + 1, b), at(r, b))));
	}
	return best * 100.0f;
}

// Keeps the instances of a condition's object (oiList) that pass, as Fusion's own object conditions do (negated: those that
// do not pass). True when some are kept: Fusion turns a negated condition's answer round, so it is turned round here first.
template <class Pass> static bool keepInstances(Extension& e, int oiList, Pass pass) {
#if defined(_WIN32) && defined(FUSION_INTERNAL_ACCESS)
	// Negated? The condition's event header sits just before its first parameter (Runtime.ParamZero). (Not
	// Runtime.CurrentEvent(): it reads param1, which for a condition whose first parameter is an object points at an
	// object, so it read the wrong memory and crashed at the first frame.)
	bool negated = false;
	if (const EventParam* p0 = e.Runtime.ParamZero) negated = (((const event2*)((const char*)p0 - CND_SIZE))->evtFlags2 & EVFLAG2_NOT) != 0;
	std::vector<objInfoList*> types;                // (a qualifier holds several object types)
	for (auto oil : DarkEdif::QualifierOIListIterator(e.rhPtr, (short)oiList, DarkEdif::Selection::Implicit)) types.push_back(oil);
	std::map<objInfoList*, std::vector<RunObject*>> kept;
	bool any = false;
	for (RunObject* ro : DarkEdif::ObjectIterator(e.rhPtr, (short)oiList, DarkEdif::Selection::Implicit)) {
		if (pass(ro) == negated) continue;
		kept[ro->get_rHo()->get_OiList()].push_back(ro); any = true;
	}
	for (objInfoList* oil : types) {                 // the selection: the kept instances of each type, chained
		const std::vector<RunObject*>& v = kept[oil];
		oil->set_NumOfSelected((int)v.size()); oil->set_EventCount(e.rhPtr->GetRH2EventCount());
		if (v.empty()) { oil->set_ListSelected(-1); continue; }
		short prev = v[0]->get_rHo()->get_Number();
		oil->set_ListSelected(prev);
		for (size_t i = 1; i < v.size(); ++i) {
			const short cur = v[i]->get_rHo()->get_Number();
			e.rhPtr->GetObjectListOblOffsetByIndex(prev)->get_rHo()->set_NextSelected(cur);
			prev = cur;
		}
		e.rhPtr->GetObjectListOblOffsetByIndex(prev)->get_rHo()->set_NextSelected(-1);
	}
	return any != negated;
#else
	RunObject* ro = e.Runtime.RunObjPtrFromFixed(oiList);   // (the mock: oiList is one object's fixed value)
	return ro && pass(ro);
#endif
}

bool Extension::ObjectIsLit(int p0, float p1, int p2) { return keepInstances(*this, p0, [&](RunObject* ro) { return objectLevel(*this, *lx, ro, p2, -1) >= p1; }); }
bool Extension::ObjectIsLitBy(int p0, int p1, float p2, int p3) { return keepInstances(*this, p0, [&](RunObject* ro) { return objectLevel(*this, *lx, ro, p3, p1 < 0 ? 0 : p1) >= p2; }); }
bool Extension::PointIsLit(float p0, float p1, float p2) { return lx->engine.lightLevel(p0, p1) * 100.0f >= p2; }
bool Extension::PointIsLitBy(int p0, float p1, float p2, float p3) { return lx->engine.lightLevel(p1, p2, p0 < 0 ? 0 : p0) * 100.0f >= p3; }

// ------------------------------------------------------------------ expressions (in the order of the expression menu)
int Extension::LastCreatedLightID() { return lx->lastLightId; }
int Extension::NumberOfLights() { return (int)lx->engine.lightCount(); }

// Lights whose circle reaches the window (with the lightmap's small margin), as of the last update.
int Extension::NumberOfLightsOnScreen() { return lx->engine.stats().lightsVisible; }

float Extension::GlobalIllumination() { return lx->engine.giStrength() * 100.0f; }
float Extension::GlobalIlluminationReach() { return lx->engine.giReach(); }
float Extension::GlobalIlluminationDepth() { return lx->engine.giDepth(); }
float Extension::Bloom() { return lx->bloom.strength * 100.0f; }
float Extension::BloomBrightness() { return lx->bloom.from * 100.0f; }
float Extension::BloomSize() { return lx->bloom.size; }
int Extension::DitheringSteps() { return lx->engine.ditherSteps(); }
int Extension::DitheringPatternSize() { return lx->engine.ditherPattern(); }

const TCHAR* Extension::LightShape(int p0) {
	static const char* names[] = { "circle", "ellipse", "rectangle", "cone", "emissive" };
	auto* l = lx->engine.find(p0);
	return text(*this, l && l->shape >= 0 && l->shape <= 4 ? names[l->shape] : "");
}

float Extension::LightX(int p0) { auto* l = lx->engine.find(p0); return l ? l->x : 0.0f; }
float Extension::LightY(int p0) { auto* l = lx->engine.find(p0); return l ? l->y : 0.0f; }

// Reach: the radius of circles, the reach of cones, the radius of emissive lights (from the edge of the object's shape);
// ellipses: the larger radius; rectangles: the distance from the middle to a corner.
float Extension::LightReach(int p0) {
	auto* l = lx->engine.find(p0);
	return !l ? 0.0f : l->shape == lumen::SHAPE_EMISSIVE ? l->emitRadius : l->radius;
}

float Extension::LightRadiusX(int p0) {
	auto* l = lx->engine.find(p0);
	return !l ? 0.0f : (l->shape == lumen::SHAPE_ELLIPSE || l->shape == lumen::SHAPE_RECTANGLE) ? l->sx : l->shape == lumen::SHAPE_EMISSIVE ? l->emitRadius : l->radius;
}

float Extension::LightRadiusY(int p0) {
	auto* l = lx->engine.find(p0);
	return !l ? 0.0f : (l->shape == lumen::SHAPE_ELLIPSE || l->shape == lumen::SHAPE_RECTANGLE) ? l->sy : l->shape == lumen::SHAPE_EMISSIVE ? l->emitRadius : l->radius;
}

float Extension::LightConeWidth(int p0) { auto* l = lx->engine.find(p0); return l && l->shape == lumen::SHAPE_CONE ? l->sx : 0.0f; }
float Extension::LightAngle(int p0) { auto* l = lx->engine.find(p0); return l ? l->rotation : 0.0f; }
int Extension::LightEnabled(int p0) { auto* l = lx->engine.find(p0); return l && l->enabled ? 1 : 0; }
float Extension::LightBrightness(int p0) { auto* l = lx->engine.find(p0); return l ? l->brightness * 100.0f : 0.0f; }
int Extension::LightColor(int p0) { auto* l = lx->engine.find(p0); return l ? (int)toColorRef(l->color) : 0; }
float Extension::LightCenterFade(int p0) { auto* l = lx->engine.find(p0); return l ? l->falloff : 0.0f; }
float Extension::LightEdgeFade(int p0) { auto* l = lx->engine.find(p0); return l ? l->softness : 0.0f; }

static const lumen::LightLayer* imageLayer(LumenState& S, int id, int kind, int slot) {
	const lumen::Light* l = S.engine.find(id);
	if (!l || slot < 0 || slot >= lumen::kLightImageLayers) return nullptr;
	const lumen::LightLayer& L = kind ? l->projs[slot] : l->masks[slot];
	return L.img ? &L : nullptr;
}

static int imageFrame(LumenState& S, int id, int kind, int slot) {
	if (!imageLayer(S, id, kind, slot)) return -1;
	auto it = S.imagePlayers.find({ id, kind * 2 + slot });
	return (it != S.imagePlayers.end() && !it->second.follow && it->second.current >= 0) ? it->second.current : 0;
}

int Extension::LightMaskFrame(int p0, int p1) { return imageFrame(*lx, p0, 0, p1); }

// where a light image is now: what 0 = X, 1 = Y (pixels from the light's center), 2 = angle (degrees), 3 = scale X, 4 = scale Y
static float imagePlace(LumenState& S, int id, int kind, int slot, int what) {
	const lumen::LightLayer* L = imageLayer(S, id, kind, slot);
	if (!L) return (what == 3 || what == 4) ? 1.0f : 0.0f;
	float x, y, r; L->at(S.engine.clock(), x, y, r);
	return what == 0 ? x : what == 1 ? y : what == 2 ? r : what == 3 ? L->scaleX : what == 4 ? L->scaleY :
	       what == 5 ? L->speedX : what == 6 ? L->speedY : L->speedRot;
}

float Extension::LightMaskX(int p0, int p1) { return imagePlace(*lx, p0, 0, p1, 0); }
float Extension::LightMaskY(int p0, int p1) { return imagePlace(*lx, p0, 0, p1, 1); }
float Extension::LightMaskAngle(int p0, int p1) { return imagePlace(*lx, p0, 0, p1, 2); }
float Extension::LightMaskScaleX(int p0, int p1) { return imagePlace(*lx, p0, 0, p1, 3); }
float Extension::LightMaskScaleY(int p0, int p1) { return imagePlace(*lx, p0, 0, p1, 4); }
float Extension::LightMaskSpeedX(int p0, int p1) { return imagePlace(*lx, p0, 0, p1, 5); }
float Extension::LightMaskSpeedY(int p0, int p1) { return imagePlace(*lx, p0, 0, p1, 6); }
float Extension::LightMaskTurnSpeed(int p0, int p1) { return imagePlace(*lx, p0, 0, p1, 7); }
int Extension::LightProjectionFrame(int p0, int p1) { return imageFrame(*lx, p0, 1, p1); }
float Extension::LightProjectionX(int p0, int p1) { return imagePlace(*lx, p0, 1, p1, 0); }
float Extension::LightProjectionY(int p0, int p1) { return imagePlace(*lx, p0, 1, p1, 1); }
float Extension::LightProjectionAngle(int p0, int p1) { return imagePlace(*lx, p0, 1, p1, 2); }
float Extension::LightProjectionScaleX(int p0, int p1) { return imagePlace(*lx, p0, 1, p1, 3); }
float Extension::LightProjectionScaleY(int p0, int p1) { return imagePlace(*lx, p0, 1, p1, 4); }
float Extension::LightProjectionSpeedX(int p0, int p1) { return imagePlace(*lx, p0, 1, p1, 5); }
float Extension::LightProjectionSpeedY(int p0, int p1) { return imagePlace(*lx, p0, 1, p1, 6); }
float Extension::LightProjectionTurnSpeed(int p0, int p1) { return imagePlace(*lx, p0, 1, p1, 7); }
float Extension::LightSoftShadow(int p0) { auto* l = lx->engine.find(p0); return l ? l->shadowSoftness : 0.0f; }
float Extension::LightHaze(int p0) { auto* l = lx->engine.find(p0); return l ? l->haze * 100.0f : 0.0f; }
float Extension::LightHazeStreaks(int p0) { auto* l = lx->engine.find(p0); return l ? l->hazeStreaks * 100.0f : 0.0f; }
float Extension::LightDustDensity(int p0) { auto* l = lx->engine.find(p0); return l ? l->dust : 0.0f; }
float Extension::LightArea(int p0) { auto* l = lx->engine.find(p0); return l ? l->area * 100.0f : 0.0f; }
float Extension::LightSpill(int p0) { auto* l = lx->engine.find(p0); return l ? l->spill * 100.0f : 0.0f; }
float Extension::LightLensFlare(int p0) { auto* l = lx->engine.find(p0); return l ? l->flare * 100.0f : 0.0f; }

// Emissive lights: how bright the object itself shows, 0 to 100 percent (0 for other lights).
float Extension::LightGlow(int p0) { auto* l = lx->engine.find(p0); return l && l->shape == lumen::SHAPE_EMISSIVE ? l->glow * 100.0f : 0.0f; }

int Extension::LightShadows(int p0) { auto* l = lx->engine.find(p0); return !l ? 0 : l->wallsOnly ? 2 : l->shadows ? 1 : 0; }
float Extension::LightDepthIntoWalls(int p0) { auto* l = lx->engine.find(p0); return l ? l->edge : 0.0f; }
float Extension::LightDepthFade(int p0) { auto* l = lx->engine.find(p0); return l ? l->edgeFade : 0.0f; }
float Extension::LightHeight(int p0) { auto* l = lx->engine.find(p0); return l ? l->height : 0.0f; }
float Extension::ObjectHeight(int p0) { return lx->engine.objectHeight(p0); }
float Extension::BackdropHeight() { return lx->engine.backdropHeight(); }
int Extension::LightLumenLayer(int p0) { auto* l = lx->engine.find(p0); return l ? l->layer : 0; }
int Extension::ObjectLumenLayer(int p0) { return shadowLayer(*lx, p0); }

float Extension::LightAmountAtObject(int p0, int p1) {
	RunObject* ro = Runtime.RunObjPtrFromFixed(p0);
	return ro ? objectLevel(*this, *lx, ro, p1, -1) : -1.0f;
}

float Extension::LightAmountAtObjectByLight(int p0, int p1, int p2) {
	RunObject* ro = Runtime.RunObjPtrFromFixed(p1);
	return ro ? objectLevel(*this, *lx, ro, p2, p0 < 0 ? 0 : p0) : -1.0f;
}

float Extension::LightAmountAtPosition(float p0, float p1) { return lx->engine.lightLevel(p0, p1) * 100.0f; }
float Extension::LightAmountAtPositionByLight(int p0, float p1, float p2) { return lx->engine.lightLevel(p1, p2, p0 < 0 ? 0 : p0) * 100.0f; }
float Extension::AmbientBrightness() { return lx->engine.ambient() * 100.0f; }
int Extension::AmbientColor() { return (int)toColorRef(lx->engine.ambientColor()); }

// What Lumen holds in memory, by part: processor memory first, then the graphics card's.
struct MemoryParts { lumen::Engine::Memory m; std::size_t images = 0, ext = 0, gpu = 0, cpu = 0; };

static MemoryParts memoryParts(LumenState& S) {
	MemoryParts r; r.m = S.engine.memory();
	r.images = S.imageCacheBytes;
	for (const auto& kv : S.extCasters) r.ext += kv.second.tiles.capacity() * sizeof(kv.second.tiles[0]) + kv.second.seen.capacity() + kv.second.changed.capacity();
	if (S.gfx && S.gfx->gpu) r.gpu += (std::size_t)S.gfx->gpu->memoryBytes();
	r.cpu = r.m.wallGrids + r.m.lightCaches + r.images + r.ext;
	return r;
}

// Everything Lumen holds, processor and graphics card, in MB.
float Extension::TotalMemoryUse() { const MemoryParts p = memoryParts(*lx); return (float)((p.cpu + p.gpu) / 1048576.0); }

// The light images (masks and projections) as read from the animations, in MB: grows with every frame used, up to the
// "Light image memory limit" property.
float Extension::LightImageMemoryUse() { return (float)(lx->imageCacheBytes / 1048576.0); }

// What Lumen took of the processor in the last frame (its update and its drawing), in milliseconds. The graphics card's
// time is in DebugInformation.
float Extension::ProcessingTimePerFrame() { return (float)(lx->handleMs + lx->drawMs); }

const TCHAR* Extension::LastErrorMessage() { return text(*this, lx->lastError); }

// printf into a std::string (DebugInformation)
template <class... A> static std::string fmt(const char* f, A... a) {
	char b[1024];
	std::snprintf(b, sizeof b, f, a...);
	return b;
}

// Everything Lumen knows about its state, as one line of text for bug reports: any warnings first, then what it costs the
// machine, then each part (lights, drawing, walls and shadows, light images, effects, files).
const TCHAR* Extension::DebugInformation() { return text(*this, debugText(*lx)); }

static std::string debugText(LumenState& S) {
	const lumen::Stats& st = S.engine.stats();
	const LumenGfx* G = S.gfx.get();
	std::string t = S.hw.warnings;
	{   // what Lumen costs the machine (last full second)
		const auto& H = S.hw;
		t += fmt("hardware: processor %.3f ms per frame (worst %.3f), graphics card %.2f MB/s sent (%.1f KB per pass, %.0f passes/s), "
			"graphics memory %.1f MB, %s. ",
			H.cpuAvg, H.cpuWorst, H.gpuMBps, H.gpuKBPerPass, H.passesPerSec, memoryParts(S).gpu / 1048576.0, S.precisionNote.c_str());
	}
	t += fmt("lights %d (visible %d, rebuilt %d", st.lightsTotal, st.lightsVisible, st.lightsRecomputed);
	if (S.engine.lightsWaiting()) t += fmt(", waiting for walls to be read %d", S.engine.lightsWaiting());
	t += fmt("), rays %ld on the processor, %ld on the graphics card, composes %d, lightmap %dx%d at pixel size %d, window %dx%d, ",
		st.raysCast, st.raysGpu, st.composes, S.engine.mapWidth(), S.engine.mapHeight(), S.engine.settings().divisor, S.winW, S.winH);
	t += fmt("color %s, ", S.engine.colorInUse() ? (S.engine.tintEnabled() ? "on" : "on (ambient only, colored lights off)")
	                                             : (S.engine.tintEnabled() ? "off" : "off (colored lights off)"));
	if (S.engine.ambient() > 0 && S.engine.ambientColor() == 0) t += "no ambient light: its color is black, ";
	// drawing: the graphics card pass and its times
	t += "gpu: " + (G ? G->note : std::string("not started"));
	if (G && G->gpu) {
		t += fmt(", passes %ld, prepare %.3f ms, pass %.3f ms, light %s (Fusion's waiting drawing sent in %.3f ms)",
			S.gpuPasses, S.gpuPrepMs, S.gpuMs, G->showNote.c_str(), S.gpuFusionMs);
		if (G->gpu->gpuMs() >= 0) t += fmt(", card time %.3f ms per pass", G->gpu->gpuMs());
		const std::string gs = G->gpu->stats();
		if (!gs.empty()) t += ", " + gs;
	}
	t += fmt(", handle %.2f ms (calculation %.2f ms on %d threads), draw %.2f ms, frame skipping up to %d (skipped %ld), "
		"handles %ld draws %ld, display catch-ups %ld, frame surface changes %d, ",
		S.handleMs, S.calcMs, S.engine.threads() + 1, S.drawMs, S.frameSkipMax, S.framesSkipped,
		S.handles, S.draws, S.displayCatchUps, S.frameSurfaceChanges);
	// walls and shadows: object shapes, backdrops, other extensions' masks
	t += fmt("shadow shape mode %d, masks %d (copy alpha %d, copy mask %d, bank mask %d, box %d), last [%s], mask layout %s, ",
		S.shapeMode, S.shapeMasks, S.shapeFrom[1], S.shapeFrom[2], S.shapeFrom[3], S.shapeFrom[0], S.shapeLast.c_str(), S.maskLayoutNote.c_str());
	t += fmt("backdrops %s (%s, %s, %s): tiles %d queued %d, cells %ld, tests %ld, re-check %.3f ms per frame (%d tiles in reach, "
		"round every %.1f s; %ld tiles checked, %ld changed, %.2f us per Fusion test), ",
		S.backdropObstacles ? "on" : "off", S.backdropStatus.c_str(), S.bdMeaningNote.c_str(), S.bdLayerNote.c_str(),
		S.scanner.tilesDone(), S.scanner.tilesQueued(), S.scanner.cellsFound(), S.scanner.tests(), S.bdRecheckMs,
		S.scanner.sweepTiles(), S.recheckSweepSec, S.scanner.tilesRechecked(), S.scanner.tilesChanged(), S.bdTestUs);
	t += "extension masks: " + (S.extCasters.empty() ? std::string("none") : std::to_string(S.extCasters.size()) + " objects");
	t += " [last request: " + S.extLastNote + "; " + S.kpjNote + "]";
	for (const auto& kv : S.extCasters) {   // (the first one)
		t += fmt("; %s, solid cells %ld on Lumen layer %d, %d tiles in light reach", kv.second.note.c_str(), kv.second.solidCells, kv.second.layer, kv.second.nearTiles);
		break;
	}
	t += fmt(" (%.3f ms per frame), ", S.lastExtMs);
	// light images
	t += fmt("light images: %s (%d playing, %d cached, %.1f of %.0f MB", S.imageNote.c_str(), (int)S.imagePlayers.size(),
		(int)S.imageCache.size(), S.imageCacheBytes / 1048576.0, S.imageCacheLimit / 1048576.0);
	if (S.imagesLetGo) t += fmt(", let go %ld", S.imagesLetGo);
	t += fmt(", emissive lights %d), ", (int)S.emitters.size());
	// effects: how many lights use each
	int soft = 0, haze = 0, streaks = 0, dust = 0, area = 0, spill = 0, flare = 0;
	S.engine.forEachEnabledLight([&](const lumen::Light& L) {
		soft += L.shadowSoftness > 0; haze += L.haze > 0; streaks += L.haze > 0 && L.hazeStreaks > 0; dust += L.dust > 0 && L.dustBrightness > 0;
		area += L.area > 0; spill += L.spill > 0; flare += L.flare > 0;
	});
	t += fmt("effects: soft shadow on %d lights, haze on %d (streaks on %d), dust on %d, area light on %d", soft, haze, streaks, dust, area);
	const auto& af = S.engine.areaFades();
	if (af.entered + af.opened + af.shut)
		t += fmt(" (fades started: %d entering an area, %d opening (a door), %d closing)", af.entered, af.opened, af.shut);
	t += fmt(", light spill on %d, lens flare on %d, global illumination ", spill, flare);
	t += S.engine.giStrength() > 0 ? fmt("%.0f percent, reach %.0f px, depth %.0f", S.engine.giStrength() * 100.0f, S.engine.giReach(), S.engine.giDepth()) : std::string("off");
	t += S.bloom.strength > 0 ? fmt(", bloom %.0f percent, from %.0f, size %.0f px, %s", S.bloom.strength * 100.0f, S.bloom.from * 100.0f, S.bloom.size, S.gfx ? S.gfx->bloomNote.c_str() : "not started") : std::string(", bloom off");
	t += S.engine.ditherSteps() > 0 ? fmt(", dithering %d steps, pattern %d px", S.engine.ditherSteps(), S.engine.ditherPattern()) : std::string(", dithering off");
	// files
	t += ", files: crash report " + (g_crashPath.empty() ? std::string("not set up") : "armed (" + ascii(g_crashPath.c_str()) + ")");
	t += fmt(", log files written %ld", S.logFilesWritten);
	return t;
}

// ------------------------------------------------------------------ not in the menus: diagnostics and reports
void Extension::DebugShadowMask(int p0, int p1) {
	// 0 = measure (default); 1 = low bit first; 2 = high bit of a little-endian 16-bit word; 3 = high bit of each byte
	LumenState& S = *lx;
	S.maskLayoutSetting = (p0 >= 0 && p0 <= 3) ? p0 : 0;
	if (S.maskLayoutSetting == 0) { S.maskCalibrated = false; S.maskLayout = lumen::MASK_BYTE_MSB; S.maskInvert = false; }
	else {
		S.maskLayout = S.maskLayoutSetting == 1 ? lumen::MASK_LSB : S.maskLayoutSetting == 2 ? lumen::MASK_WORD_MSB : lumen::MASK_BYTE_MSB;
		S.maskInvert = p1 != 0;
		S.maskLayoutNote = "set by Debug: shadow mask bit layout";
	}
	lx->maskCache.clear();                       // masks are read again with the new layout
	++lx->shapeVersion;
}

void Extension::DebugBackdropMeaning(int p0) {
	lx->backdropMeaning = (p0 >= 0 && p0 <= 2) ? p0 : 0;
	lx->backdropReset = true;
}

void Extension::DebugShadowSource(int p0) {
	lx->shapeSource = (p0 >= 0 && p0 <= 2) ? p0 : 0;
	lx->maskCache.clear();
	++lx->shapeVersion;
}

static std::string memoryText(LumenState& S) {
	const MemoryParts p = memoryParts(S);
	const auto& m = p.m;
	const double MB = 1048576.0;
	char b[640];
	std::snprintf(b, sizeof b,
		"Lumen memory: %.1f MB in total. Processor: wall grids %.1f MB (%d layers, %d px cells; %s), light data %.1f MB, "
		"light images %.1f MB (%d pictures), extension masks %.1f MB. Graphics card: %.1f MB.",
		(p.cpu + p.gpu) / MB, m.wallGrids / MB, m.wallLayers, S.engine.grid().cell(), S.precisionNote.c_str(), m.lightCaches / MB,
		p.images / MB, (int)S.imageCache.size(), p.ext / MB, p.gpu / MB);
	return b;
}

const TCHAR* Extension::MemoryReport() { return text(*this, memoryText(*lx)); }

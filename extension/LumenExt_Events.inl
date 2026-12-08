// Lumen extension, part of LumenExt.cpp: The events: actions, conditions and expressions (what Fusion calls).
// (LumenExt.cpp includes its parts in order, as one source file: each part uses what the parts before it define.)

// ------------------------------------------------------------------ helpers

static void fail(LumenState& S, const char* what, int id) {
	char b[96]; std::snprintf(b, sizeof b, "%s (light %d)", what, id); S.lastError = b;
}
static const TCHAR* text(LumenState& S, const std::string& s) {
	S.scratchW.assign(s.begin(), s.end());   // ASCII only
	return (const TCHAR*)S.scratchW.c_str();
}


// ------------------------------------------------------------------ actions

// Brightness is 0 to 100 in events and properties (the engine works in 0 to 1). Above 100 is allowed: extra-bright lights.
void Extension::SetAmbientBrightness(float p0) { lx->engine.setAmbient(p0 / 100.0f); }

// A new light takes the defaults (colour, fade from center, edge lighting); updating an existing light changes its
// position, radius, brightness and Lumen layer and keeps the rest.
// (Lumen layer: a new light is on layer 0, an existing one keeps its own; Set light Lumen layer changes it)
void Extension::CreateLightAtPosition(int p0, float p1, float p2, float p3, float p4) {
	LumenState& S = *lx;
	int id = p0;
	if (id < 0) { while (S.engine.find(S.nextAutoId)) ++S.nextAutoId; id = S.nextAutoId++; }
	const lumen::Light* ex = S.engine.find(id);
	const bool isNew = ex == nullptr;
	lumen::Light l;
	if (ex) l = *ex;
	else { l.color = S.defaultColor; l.falloff = S.defaultFalloff; l.edge = S.defaultEdge; l.layer = 0; }
	l.id = id; l.x = p1; l.y = p2;
	l.radius = (std::max)(1.0f, p3);
	l.brightness = (std::max)(0.0f, p4 / 100.0f);
	if (!S.engine.setLight(l)) { S.lastError = "Light limit reached (" + std::to_string(S.engine.settings().maxLights) + " lights per Lumen object)"; return; }
	S.lastLightId = id;
	// Condition 0, On light created, is queued to run after the current event's actions. Generating it here (GenerateEvent)
	// re-enters the event loop from inside an action, which DarkEdif calls unintended use; it crashed the runtime at random
	// when lights were created at Start of Frame (reported in pull request 1).
	if (isNew) Runtime.PushEvent(0);
}

void Extension::RemoveLight(int p0) { if (!lx->engine.removeLight(p0)) fail(*lx, "Remove light: no such light", p0); }
void Extension::RemoveAllLights() { lx->engine.clearLights(); }
void Extension::SetLightPosition(int p0, float p1, float p2) { if (!lx->engine.setPosition(p0, p1, p2)) fail(*lx, "Move: no such light", p0); }
void Extension::SetLightBrightness(int p0, float p1) { if (!lx->engine.setBrightness(p0, p1 / 100.0f)) fail(*lx, "Brightness: no such light", p0); }
void Extension::SetLightCenterFade(int p0, float p1) { if (!lx->engine.setFalloff(p0, p1)) fail(*lx, "Falloff: no such light", p0); }
void Extension::SetLightEnabled(int p0, int p1) { if (!lx->engine.setEnabled(p0, p1 != 0)) fail(*lx, "Enable: no such light", p0); }

// Fusion's object count at its maximum: an object just asked for was not created (see CreateLightAtObject).
static bool objectLimitReached(Extension& e) {
#ifdef FUSION_INTERNAL_ACCESS
	return e.rhPtr->rhMaxObjects > 0 && e.rhPtr->rhNObjects >= e.rhPtr->rhMaxObjects;
#else
	return false;
#endif
}

// Object parameters: Fusion calls these once for every selected instance of the chosen object.
void Extension::CreateLightAtObject(int p0, RunObject* p1, float p2, float p3, float p5, float p6) {
	if (!p1) return;
	const long fixed = Runtime.FixedFromRunObjPtr(p1);
	float ox = 0, oy = 0;
	if (!objPos(*this, fixed, ox, oy)) { lx->lastError = "Create light on object: object not found"; return; }
	if (p0 < 0) {
		// When Fusion cannot create an object (its object limit reached), the next action runs for every instance of the
		// object instead of the new one: each time, every instance got one more light (tens of thousands, all drawn on top
		// of each other, the game slowing to a crawl). So a new light (ID -1) is not added to an object that already has
		// one while Fusion is at its object limit, nor anywhere when it would be the same as one the object has.
		// (LastCreatedLightID then gives the object's light.)
		int has = lx->engine.findAttached(fixed, p5, p6, (std::max)(1.0f, p2));   // (on any Lumen layer: it may have been changed)
		if (has < 0 && objectLimitReached(*this)) {
			has = lx->engine.lightOn(fixed);
			if (has >= 0) lx->lastError = "Create light on object: Fusion's object limit reached, no light added to an object that has one";
		}
		if (has >= 0) { lx->lastLightId = has; return; }
	}
	CreateLightAtPosition(p0, ox + p5, oy + p6, p2, p3);
	lx->engine.attach(lx->lastLightId, fixed, p5, p6, true);   // follows the object; deleted when the object is destroyed
}

// An emissive light: a light on the object (as Create and attach light at object), whose light comes from the object's
// whole shape (its image, followed every frame: updateEmitters).
void Extension::CreateEmissiveLightAtObject(int p0, RunObject* p1, float p2, float p3, float p4, int p5) {
	if (!p1) return;
	LumenState& S = *lx;
	const long fixed = Runtime.FixedFromRunObjPtr(p1);
	CreateLightAtObject(p0, p1, p2, p3, 0, 0);
	const int id = S.lastLightId;
	const lumen::Light* L = S.engine.find(id);
	if (!L || L->attachedObj != fixed) return;
	// colour: 0 = the object's average, 1 = each part its own (the light white), 2 = none (white; Set light colour changes it)
	const int mode = p5 == 1 ? -2 : p5 == 2 ? 0 : -1;
	if (L->shape != lumen::SHAPE_EMISSIVE) S.engine.setEmissive(id, nullptr, 1, 1, p4 / 100.0f, mode == -2);
	else S.engine.setEmissive(id, L->emitImg, L->sx * 2, L->sy * 2, p4 / 100.0f, mode == -2);
	S.engine.setRadius(id, p2);                                    // from the shape's edge
	if (mode != -1) S.engine.setColor(id, 0xFFFFFF);
	LumenState::Emitter& m = S.emitters[id];
	m = LumenState::Emitter(); m.objFixed = fixed; m.color = mode;
	updateEmitter(*this, S, id, m);                                // its shape now, not a frame late
}

void Extension::AttachLightToObject(int p0, RunObject* p1, float p2, float p3) {
	if (!p1) return;
	if (!lx->engine.attach(p0, Runtime.FixedFromRunObjPtr(p1), p2, p3, true)) fail(*lx, "Attach: no such light", p0);
}

void Extension::DetachLight(int p0) { if (!lx->engine.detach(p0)) fail(*lx, "Detach: no such light", p0); }

void Extension::AddShadowAtRectangle(int p0, int p1, int p2, int p3, int p4) {
	lx->engine.addObstacle(lumenLayer(p4), lumen::IRect{ p0, p1, p0 + p2, p1 + p3 });
}
void Extension::RemoveShadowsAtAllRectangles(int p0) { if (p0 < 0) lx->engine.clearAllObstacles(); else lx->engine.clearObstacles(lumenLayer(p0)); }   // -1 = every layer
void Extension::RemoveShadowAtRectangle(int p0, int p1, int p2, int p3) {
	if (!lx->engine.removeObstacleAnyLayer(lumen::IRect{ p0, p1, p0 + p2, p1 + p3 }))
		lx->lastError = "Remove shadow at custom rectangle: no rectangle with exactly that position and size";
}
void Extension::RemoveShadowsAtAllObjects() {
	for (auto& kv : lx->extCasters) extClear(*lx, kv.second);
	lx->extCasters.clear();
	lx->engine.clearCasters();
}

void Extension::SetAmbientColor(int p0, int p1, int p2) { lx->engine.setAmbientColor(rgbFrom(p0, p1, p2)); }
void Extension::SetLightColor(int p0, int p1, int p2, int p3) {
	if (!lx->engine.setColor(p0, rgbFrom(p1, p2, p3))) fail(*lx, "Color: no such light", p0);
}

// Another extension's object (a map, for example) casts shadows through its collision mask; anything else as before.
static bool isOtherExtension(Extension& e, RunObject* ro) {
	return ro && ro->get_rHo()->hoType >= kKpxBase && ro->get_rHo() != e.rdPtr->get_rHo();   // not Lumen itself
}
// (Lumen layer: 0 for an object added now; one already casting shadows keeps its own. Set active object Lumen layer
// changes it.)
void Extension::AddShadowAtObject(RunObject* p0) {
	if (!p0) { lx->extLastNote = "the action got no object"; return; }
	const long fixed = Runtime.FixedFromRunObjPtr(p0);
	HeaderObject* h = p0->get_rHo();
	const int type = h->hoType, mine = rdPtr->get_rHo()->hoType;
	const std::string who = "object type " + std::to_string(type) + " (Lumen " + std::to_string(mine) + "), rectangle " +
		std::to_string(h->get_ImgWidth()) + "x" + std::to_string(h->get_ImgHeight());
	if (isOtherExtension(*this, p0)) {
		std::string why;
		if (const sMask* m = extensionMask(*this, *lx, p0, why)) {
			const bool had = lx->extCasters.count(fixed) != 0;
			auto& X = lx->extCasters[fixed];
			if (!had) X.layer = 0;
			if (!had || X.gridLayer != lx->engine.heightLayer(X.layer, fixed)) {
				extClear(*lx, X); X.gridLayer = lx->engine.heightLayer(X.layer, fixed);
			}
			lx->extLastNote = who + ": mask " + std::to_string(m->mkWidth) + "x" + std::to_string(m->mkHeight) + " from the extension";
			return;
		}
		lx->lastError = "Extension mask not used (" + why + "): its rectangle casts the shadow";
		lx->extLastNote = who + ": " + why + ", using its rectangle";
	} else lx->extLastNote = who + (type < kKpxBase ? ": a built-in object, not an extension" : ": Lumen itself");
	const int had = lx->engine.casterLayer(fixed);
	lx->engine.addCaster(fixed, had >= 0 ? had : 0);
}
void Extension::RemoveShadowAtObject(RunObject* p0) {
	if (!p0) return;
	const long fixed = Runtime.FixedFromRunObjPtr(p0);
	auto it = lx->extCasters.find(fixed);
	if (it != lx->extCasters.end()) { extClear(*lx, it->second); lx->extCasters.erase(it); }
	lx->engine.removeCaster(fixed);
}

void Extension::SetLightmapPixelSize(int p0) { lx->engine.setDivisor(p0); resetTextures(*lx); lx->maskDirty = true; lx->forceRedraw = true; }

void Extension::SetRenderOptions(int p0, int p1, int p2, int p3, int p4, int p5) {
	lx->forcedStrategy = (p0 >= 0 && p0 < M_COUNT && p0 != M_RETIRED_PNG) ? p0 : -1;
	lx->strategy = lx->forcedStrategy;               // -1 = choose again automatically
	lx->strategyConfirmed = lx->forcedStrategy >= 0; // forced methods are not remembered
	lx->levels = (std::max)(4, (std::min)(64, p1));
	lx->invertBlend = p2 != 0;
	lx->optTransparent = p3 < 0 ? -1 : (p3 != 0);
	lx->optCopyAlpha = p4 < 0 ? -1 : (p4 != 0);
	lx->optSmooth = p5 < 0 ? -1 : (p5 != 0);
	lx->maskDirty = true;
	lx->forceRedraw = true;
}

void Extension::SetExactObjectShapes(int p0) {
	lx->shapeMode = p0 != 0 ? 1 : 0;
	++lx->shapeVersion;                          // casters are stamped again with or without silhouettes
}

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


void Extension::RefreshBackdropShadows() { lx->backdropReset = true; }

// Lumen layers are always a parameter of the action that needs one, never a hidden default: Fusion runs object actions for
// the second and later instances AFTER the rest of the event's actions, so a default changed around an object action only
// reached the first instance.
void Extension::SetObjectLumenLayer(RunObject* p0, int p1) {
	if (!p0) return;
	auto it = lx->extCasters.find(Runtime.FixedFromRunObjPtr(p0));
	if (it != lx->extCasters.end()) {
		if (it->second.layer != lumenLayer(p1)) {
			extClear(*lx, it->second); it->second.layer = lumenLayer(p1); it->second.gridLayer = lx->engine.heightLayer(it->second.layer, it->first);
		}
		return;
	}
	lx->engine.setCasterLayer(Runtime.FixedFromRunObjPtr(p0), lumenLayer(p1));
}
// ---- Height (z-axis): pixels above the floor. Opt-in: lights have no height, objects and backdrops are full height.
void Extension::SetLightHeight(int p0, float p1) { if (!lx->engine.setLightHeight(p0, p1)) fail(*lx, "Light height: no such light", p0); }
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
void Extension::SetBackdropHeight(float p0) { lx->engine.setBackdropHeight(p0); }
float Extension::LightHeight(int p0) { auto* l = lx->engine.find(p0); return l ? l->height : 0.0f; }
float Extension::ObjectHeight(int p0) { return lx->engine.objectHeight(p0); }
float Extension::BackdropHeight() { return lx->engine.backdropHeight(); }
void Extension::SetLightLumenLayer(int p0, int p1) { if (!lx->engine.setLayer(p0, lumenLayer(p1))) fail(*lx, "Lumen layer: no such light", p0); }
void Extension::SetLightShapeCircle(int p0, float p1) { if (!lx->engine.setShape(p0, lumen::SHAPE_CIRCLE, p1)) fail(*lx, "Circle: no such light", p0); }
void Extension::SetLightShapeEllipse(int p0, float p1, float p2) { if (!lx->engine.setShape(p0, lumen::SHAPE_ELLIPSE, p1, p2)) fail(*lx, "Ellipse: no such light", p0); }
void Extension::SetLightShapeRectangle(int p0, float p1, float p2) { if (!lx->engine.setShape(p0, lumen::SHAPE_RECTANGLE, p1, p2)) fail(*lx, "Rectangle: no such light", p0); }
void Extension::SetLightShapeCone(int p0, float p1, float p2) { if (!lx->engine.setShape(p0, lumen::SHAPE_CONE, p1, p2)) fail(*lx, "Cone: no such light", p0); }
void Extension::SetLightRotation(int p0, float p1) { if (!lx->engine.setRotation(p0, p1)) fail(*lx, "Rotation: no such light", p0); }
void Extension::SetLightEdgeFade(int p0, float p1) { if (!lx->engine.setSoftness(p0, p1)) fail(*lx, "Softness: no such light", p0); }
// Light images. kind 0 = mask, 1 = projection.
static void setImageAnimation(Extension& e, LumenState& S, int kind, int id, RunObject* obj, int anim, int dir, float fps, int loop, int startFrame, int slot, int quality) {
	if (!S.engine.find(id)) { fail(S, kind ? "Projection: no such light" : "Mask: no such light", id); return; }
	if (slot < 0 || slot >= lumen::kLightImageLayers) { fail(S, kind ? "Projection: the slot is 0 or 1, not" : "Mask: the slot is 0 or 1, not", slot); return; }
	std::vector<int> ids; std::string why;
	auto& P = S.imagePlayers[{ id, kind * 2 + slot }];
	P = LumenState::ImagePlayer{};
	P.quality = (std::max)(0, (std::min)(lumen::kLightImageQualities - 1, quality));
	if (!animationFrames(S, obj, anim, dir, ids, why)) {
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
	P.start = std::chrono::steady_clock::now();
	S.imageNote = "playing " + std::to_string(n) + " frames";
	updateLightImages(e, S);
}
void Extension::AddLightMask(int p0, RunObject* p1, int p2, int p3, float p4, int p5, int p6, int p7, int p8) { setImageAnimation(*this, *lx, 0, p0, p1, p2, p3, p4, p5, p6, p7, p8); }
void Extension::AddLightProjection(int p0, RunObject* p1, int p2, int p3, float p4, int p5, int p6, int p7, int p8) { setImageAnimation(*this, *lx, 1, p0, p1, p2, p3, p4, p5, p6, p7, p8); }
// Light image position (pixels from the light's center), rotation, motion and scale (kind 0 = mask, 1 = projection).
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
static void imageRotation(LumenState& S, int kind, int id, int slot, float angle) {
	if (!imageSlotOk(S, kind, slot, "rotation")) return;
	if (!S.engine.setImageRotation(id, kind, slot, angle)) { fail(S, kind ? "Projection rotation: no such light" : "Mask rotation: no such light", id); return; }
	noImageNote(S, kind, id, slot, "rotation");
}
static void imageMotion(LumenState& S, int kind, int id, int slot, float sx, float sy, float turn) {
	if (!imageSlotOk(S, kind, slot, "motion")) return;
	if (!S.engine.setImageMotion(id, kind, slot, sx, sy, turn)) { fail(S, kind ? "Projection motion: no such light" : "Mask motion: no such light", id); return; }
	noImageNote(S, kind, id, slot, "motion");
}
static void imageScale(LumenState& S, int kind, int id, int slot, float sx, float sy, int tile) {
	if (!imageSlotOk(S, kind, slot, "scale")) return;
	if (!S.engine.setImageScale(id, kind, slot, sx, sy, tile != 0)) { fail(S, kind ? "Projection scale: no such light" : "Mask scale: no such light", id); return; }
	noImageNote(S, kind, id, slot, "scale");
}
void Extension::SetLightMaskPosition(int p0, int p1, float p2, float p3) { imagePosition(*lx, 0, p0, p1, p2, p3); }
void Extension::SetLightProjectionPosition(int p0, int p1, float p2, float p3) { imagePosition(*lx, 1, p0, p1, p2, p3); }
void Extension::SetLightMaskRotation(int p0, int p1, float p2) { imageRotation(*lx, 0, p0, p1, p2); }
void Extension::SetLightProjectionRotation(int p0, int p1, float p2) { imageRotation(*lx, 1, p0, p1, p2); }
void Extension::SetLightMaskMotion(int p0, int p1, float p2, float p3, float p4) { imageMotion(*lx, 0, p0, p1, p2, p3, p4); }
void Extension::SetLightProjectionMotion(int p0, int p1, float p2, float p3, float p4) { imageMotion(*lx, 1, p0, p1, p2, p3, p4); }
void Extension::SetLightMaskScale(int p0, int p1, float p2, float p3, int p4) { imageScale(*lx, 0, p0, p1, p2, p3, p4); }
void Extension::SetLightProjectionScale(int p0, int p1, float p2, float p3, int p4) { imageScale(*lx, 1, p0, p1, p2, p3, p4); }
void Extension::SetLightImageMemoryLimit(float p0) {
	lx->imageCacheLimit = (std::size_t)((std::max)(1.0f, (std::min)(4096.0f, p0)) * 1048576.0f);
	trimImageCache(*lx);
}
static void removeImage(LumenState& S, int kind, int id, int slot) {
	for (int k = 0; k < lumen::kLightImageLayers; ++k) if (slot < 0 || slot == k) S.imagePlayers.erase({ id, kind * 2 + k });
	const int sl = slot < 0 ? -1 : (std::min)(lumen::kLightImageLayers - 1, slot);
	if (!(kind ? S.engine.setProjection(id, sl, nullptr) : S.engine.setMask(id, sl, nullptr))) fail(S, kind ? "Remove projection: no such light" : "Remove mask: no such light", id);
}
void Extension::RemoveLightMask(int p0, int p1) { removeImage(*lx, 0, p0, p1); }
void Extension::RemoveLightProjection(int p0, int p1) { removeImage(*lx, 1, p0, p1); }

void Extension::SetLightDepthIntoWalls(int p0, float p1) { if (!lx->engine.setEdge(p0, p1)) fail(*lx, "Edge lighting: no such light", p0); }

void Extension::SetFrameSkipping(int p0) { lx->frameSkipMax = (std::max)(0, (std::min)(10, p0)); if (lx->skipLeft > lx->frameSkipMax) lx->skipLeft = lx->frameSkipMax; }

void Extension::SetColoredLights(int p0) { lx->engine.setTintEnabled(p0 != 0); }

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
	for (auto& kv : S.extCasters) { kv.second.tiles.clear(); kv.second.tilesX = kv.second.tilesY = 0; kv.second.read = false; kv.second.solidCells = 0; }
	S.maskDirty = true; S.forceRedraw = true;
}

void Extension::CreateCrashReport(const TCHAR* p0) {
	const std::wstring w = p0 ? std::wstring(p0) : std::wstring();
	if (w.empty()) { lx->lastError = "Create crash report: no file path"; return; }
	std::filesystem::path path(w);
	// Can the file be written there? Checked now, not at the crash: open it for appending (an existing file is kept as it
	// is), and take a file this check created away again.
	std::error_code ec;
	const bool existed = std::filesystem::exists(path, ec);
	{ std::ofstream f(path, std::ios::app); if (!f) { lx->lastError = "Create crash report: cannot write to " + path.string(); return; } }
	if (!existed) std::filesystem::remove(path, ec);
	std::filesystem::path dump = path; dump.replace_extension(".dmp");
	g_crashPath = path.wstring(); g_dumpPath = dump.wstring();
#ifdef _WIN32
	if (!g_miniDump) { HMODULE dh = LoadLibraryW(L"dbghelp.dll"); if (dh) g_miniDump = (MiniDumpWriteDumpFn)GetProcAddress(dh, "MiniDumpWriteDump"); }
	if (!g_filterSet) { g_prevFilter = SetUnhandledExceptionFilter(lumenCrashFilter); g_filterSet = true; }
#endif
	crumb("crash report armed: " + path.string());
	refreshCrashSnapshot(*this, true);
}
void Extension::CreateLogFile(const TCHAR* p0) {
	const std::wstring w = p0 ? std::wstring(p0) : std::wstring();
	if (w.empty()) { lx->lastError = "Create log file: no file path"; return; }
	std::filesystem::path path(w);
	const std::string t = "Lumen log\n" + stateText(*this, "\n");
	std::ofstream f(path, std::ios::trunc);
	if (!f) { lx->lastError = "Create log file: cannot write to " + path.string(); return; }
	f << t; diskWrote(t.size()); ++lx->logFilesWritten;
}
void Extension::SetGlobalIllumination(float p0, float p1, float p2) { lx->engine.setGlobalIllumination(p0 / 100.0f, p1 > 0 ? p1 : 160.0f); lx->engine.setGiDepth(p2); }
float Extension::GlobalIlluminationDepth() { return lx->engine.giDepth(); }
float Extension::GlobalIllumination() { return lx->engine.giStrength() * 100.0f; }
float Extension::GlobalIlluminationReach() { return lx->engine.giReach(); }
void Extension::SetLightSoftShadow(int p0, float p1) { if (!lx->engine.setShadowSoftness(p0, p1)) fail(*lx, "Soft shadow: no such light", p0); }
void Extension::SetLightSpill(int p0, float p1) { if (!lx->engine.setSpill(p0, p1 / 100.0f)) fail(*lx, "Light spill: no such light", p0); }
float Extension::LightSpill(int p0) { auto* l = lx->engine.find(p0); return l ? l->spill * 100.0f : 0.0f; }
void Extension::SetLightLensFlare(int p0, float p1, float p2, int p3) { if (!lx->engine.setLensFlare(p0, p1 / 100.0f, p2, p3)) fail(*lx, "Lens flare: no such light", p0); }
float Extension::LightLensFlare(int p0) { auto* l = lx->engine.find(p0); return l ? l->flare * 100.0f : 0.0f; }
void Extension::SetLightArea(int p0, float p1, float p2, int p3, int p4) {
	if (!lx->engine.setArea(p0, p1 / 100.0f) || !lx->engine.setAreaFill(p0, p2, p3 != 0, p4 != 0)) fail(*lx, "Area light: no such light", p0);
}
float Extension::LightArea(int p0) { auto* l = lx->engine.find(p0); return l ? l->area * 100.0f : 0.0f; }
void Extension::SetLightHaze(int p0, float p1, float p2) {
	if (!lx->engine.setHaze(p0, p1 / 100.0f) || !lx->engine.setHazeStreaks(p0, p2 / 100.0f)) fail(*lx, "Haze: no such light", p0);
}
float Extension::LightHazeStreaks(int p0) { auto* l = lx->engine.find(p0); return l ? l->hazeStreaks * 100.0f : 0.0f; }
void Extension::SetLightDust(int p0, float p1, float p2, float p3, float p4, float p5, float p6, float p7) {
	if (!lx->engine.setDust(p0, p1, p2, p3, p4, p5, p6, p7 / 100.0f)) fail(*lx, "Dust particles: no such light", p0);
}
float Extension::LightDustDensity(int p0) { auto* l = lx->engine.find(p0); return l ? l->dust : 0.0f; }
float Extension::LightSoftShadow(int p0) { auto* l = lx->engine.find(p0); return l ? l->shadowSoftness : 0.0f; }
float Extension::LightHaze(int p0) { auto* l = lx->engine.find(p0); return l ? l->haze * 100.0f : 0.0f; }

void Extension::SetMaxLightmapUpdates(int p0) { lx->maxUploadsPerSec = (std::max)(0, p0); }

void Extension::DebugBackdropMeaning(int p0) {
	lx->backdropMeaning = (p0 >= 0 && p0 <= 2) ? p0 : 0;
	lx->backdropReset = true;
}

void Extension::DebugShadowSource(int p0) {
	lx->shapeSource = (p0 >= 0 && p0 <= 2) ? p0 : 0;
	lx->maskCache.clear();
	++lx->shapeVersion;
}

// ------------------------------------------------------------------ conditions

bool Extension::OnLightCreated() { return true; }
bool Extension::LightExists(int p0) { return lx->engine.find(p0) != nullptr; }
// The light's center is in a wall cell that blocks it: its own Lumen layer's walls, or backdrops when they block that layer.
bool Extension::LightIsInsideObstacle(int p0) {
	const lumen::Light* l = lx->engine.find(p0);
	if (!l) return false;
	return lx->engine.lightCovered(*l);   // as drawn: a covered light gives no light (Engine::lightCovered)
}

// ------------------------------------------------------------------ light amounts
// Light amounts: the bounced light and light spill come from the graphics card. In each frame one was asked for, the last
// pass's grids are copied back if they are not yet (also when nothing is drawn: a still scene is not drawn again), and
// handed to the engine once they have arrived (a frame later; nothing waits for the card). Called from LumenDisplay.
void lumenSyncGpuGrids(LumenState& S) {
	if (!S.gfx || !S.gfx->gpu || !S.engine.gpuMode()) return;
	if (S.engine.takeLevelAsked()) S.gfx->gpu->refreshGridCopies();
	lumen::GpuGridCopy gi, sp;
	if (S.gfx->gpu->takeGridCopies(gi, sp)) { S.engine.setGiReadback(std::move(gi)); S.engine.setSpillReadback(std::move(sp)); }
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
float Extension::LightAmountAtPosition(float p0, float p1) { return lx->engine.lightLevel(p0, p1) * 100.0f; }
float Extension::LightAmountAtPositionFromLight(int p0, float p1, float p2) { return lx->engine.lightLevel(p1, p2, p0 < 0 ? 0 : p0) * 100.0f; }
float Extension::LightAmountAtObject(int p0, int p1) {
	RunObject* ro = Runtime.RunObjPtrFromFixed(p0);
	return ro ? objectLevel(*this, *lx, ro, p1, -1) : -1.0f;
}
float Extension::LightAmountAtObjectFromLight(int p0, int p1, int p2) {
	RunObject* ro = Runtime.RunObjPtrFromFixed(p1);
	return ro ? objectLevel(*this, *lx, ro, p2, p0 < 0 ? 0 : p0) : -1.0f;
}

// ------------------------------------------------------------------ expressions

int Extension::NumberOfLights() { return (int)lx->engine.lightCount(); }
// Lights whose circle reaches the window (with the lightmap's small margin), as of the last update.
int Extension::NumberOfLightsOnScreen() { return lx->engine.stats().lightsVisible; }
const TCHAR* Extension::LightShape(int p0) {
	static const char* names[] = { "circle", "ellipse", "rectangle", "cone", "emissive" };
	auto* l = lx->engine.find(p0);
	return text(*lx, l && l->shape >= 0 && l->shape <= 4 ? names[l->shape] : "");
}
float Extension::LightRotation(int p0) { auto* l = lx->engine.find(p0); return l ? l->rotation : 0.0f; }
float Extension::LightRadiusX(int p0) {
	auto* l = lx->engine.find(p0);
	return !l ? 0.0f : (l->shape == lumen::SHAPE_ELLIPSE || l->shape == lumen::SHAPE_RECTANGLE) ? l->sx : l->shape == lumen::SHAPE_EMISSIVE ? l->emitRadius : l->radius;
}
float Extension::LightRadiusY(int p0) {
	auto* l = lx->engine.find(p0);
	return !l ? 0.0f : (l->shape == lumen::SHAPE_ELLIPSE || l->shape == lumen::SHAPE_RECTANGLE) ? l->sy : l->shape == lumen::SHAPE_EMISSIVE ? l->emitRadius : l->radius;
}
float Extension::LightConeWidth(int p0) { auto* l = lx->engine.find(p0); return l && l->shape == lumen::SHAPE_CONE ? l->sx : 0.0f; }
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
// where a light image is now: what 0 = X, 1 = Y (percent of the light's size), 2 = angle (degrees), 3 = scale X, 4 = scale Y
static float imagePlace(LumenState& S, int id, int kind, int slot, int what) {
	const lumen::LightLayer* L = imageLayer(S, id, kind, slot);
	if (!L) return (what == 3 || what == 4) ? 1.0f : 0.0f;
	float x, y, r; L->at(S.engine.clock(), x, y, r);
	return what == 0 ? x : what == 1 ? y : what == 2 ? r : what == 3 ? L->scaleX : what == 4 ? L->scaleY :
	       what == 5 ? L->speedX : what == 6 ? L->speedY : L->speedRot;
}
int Extension::LightMaskFrame(int p0, int p1) { return imageFrame(*lx, p0, 0, p1); }
int Extension::LightProjectionFrame(int p0, int p1) { return imageFrame(*lx, p0, 1, p1); }
float Extension::LightMaskX(int p0, int p1) { return imagePlace(*lx, p0, 0, p1, 0); }
float Extension::LightMaskY(int p0, int p1) { return imagePlace(*lx, p0, 0, p1, 1); }
float Extension::LightMaskAngle(int p0, int p1) { return imagePlace(*lx, p0, 0, p1, 2); }
float Extension::LightMaskScaleX(int p0, int p1) { return imagePlace(*lx, p0, 0, p1, 3); }
float Extension::LightMaskScaleY(int p0, int p1) { return imagePlace(*lx, p0, 0, p1, 4); }
float Extension::LightProjectionX(int p0, int p1) { return imagePlace(*lx, p0, 1, p1, 0); }
float Extension::LightProjectionY(int p0, int p1) { return imagePlace(*lx, p0, 1, p1, 1); }
float Extension::LightProjectionAngle(int p0, int p1) { return imagePlace(*lx, p0, 1, p1, 2); }
float Extension::LightProjectionScaleX(int p0, int p1) { return imagePlace(*lx, p0, 1, p1, 3); }
float Extension::LightProjectionScaleY(int p0, int p1) { return imagePlace(*lx, p0, 1, p1, 4); }
float Extension::LightMaskSpeedX(int p0, int p1) { return imagePlace(*lx, p0, 0, p1, 5); }
float Extension::LightMaskSpeedY(int p0, int p1) { return imagePlace(*lx, p0, 0, p1, 6); }
float Extension::LightMaskTurnSpeed(int p0, int p1) { return imagePlace(*lx, p0, 0, p1, 7); }
float Extension::LightProjectionSpeedX(int p0, int p1) { return imagePlace(*lx, p0, 1, p1, 5); }
float Extension::LightProjectionSpeedY(int p0, int p1) { return imagePlace(*lx, p0, 1, p1, 6); }
float Extension::LightProjectionTurnSpeed(int p0, int p1) { return imagePlace(*lx, p0, 1, p1, 7); }
float Extension::LightCenterFade(int p0) { auto* l = lx->engine.find(p0); return l ? l->falloff : 0.0f; }
int Extension::LightEnabled(int p0) { auto* l = lx->engine.find(p0); return l && l->enabled ? 1 : 0; }
float Extension::LightDepthIntoWalls(int p0) { auto* l = lx->engine.find(p0); return l ? l->edge : 0.0f; }
int Extension::LightLumenLayer(int p0) { auto* l = lx->engine.find(p0); return l ? l->layer : 0; }
float Extension::LightEdgeFade(int p0) { auto* l = lx->engine.find(p0); return l ? l->softness : 0.0f; }
int Extension::LastCreatedLightID() { return lx->lastLightId; }
float Extension::LightX(int p0) { auto* l = lx->engine.find(p0); return l ? l->x : 0.0f; }
float Extension::LightY(int p0) { auto* l = lx->engine.find(p0); return l ? l->y : 0.0f; }
float Extension::LightReach(int p0) { auto* l = lx->engine.find(p0); return l ? l->radius : 0.0f; }
float Extension::LightBrightness(int p0) { auto* l = lx->engine.find(p0); return l ? l->brightness * 100.0f : 0.0f; }
float Extension::AmbientBrightness() { return lx->engine.ambient() * 100.0f; }
int Extension::AmbientColor() { return (int)toColorRef(lx->engine.ambientColor()); }
int Extension::LightColor(int p0) { auto* l = lx->engine.find(p0); return l ? (int)toColorRef(l->color) : 0; }
// What Lumen holds in memory, by part: processor memory first, then the graphics card's.
struct MemoryParts { lumen::Engine::Memory m; std::size_t images = 0, ext = 0, cpuTex = 0, gpu = 0, cpu = 0; };
static MemoryParts memoryParts(LumenState& S) {
	MemoryParts r; r.m = S.engine.memory();
	r.images = S.imageCacheBytes;
	for (const auto& kv : S.extCasters) r.ext += kv.second.tiles.capacity() * sizeof(kv.second.tiles[0]);
	if (const LumenGfx* G = S.gfx) {
		r.gpu += (std::size_t)G->directW * G->directH * 4;
		r.cpuTex += (std::size_t)G->directW * G->directH * 5 + G->lastFull.capacity() * 4;
#if defined(_WIN32) && defined(FUSION_INTERNAL_ACCESS)
		if (G->gpu) r.gpu += (std::size_t)G->gpu->memoryBytes() + (std::size_t)G->gpuW * G->gpuH * 4;
#endif
	}
	r.cpu = r.m.wallGrids + r.m.lightCaches + r.m.lightmap + r.images + r.ext + r.cpuTex;
	return r;
}
// Everything Lumen holds, processor and graphics card, in MB.
float Extension::TotalMemoryUse() { const MemoryParts p = memoryParts(*lx); return (float)((p.cpu + p.gpu) / 1048576.0); }
// The light images (masks and projections) as read from the animations, in MB: grows with every frame used, up to the
// "Light image memory limit" property.
float Extension::LightImageMemoryUse() { return (float)(lx->imageCacheBytes / 1048576.0); }
// What Lumen took of the processor in the last frame (its update and its drawing), in milliseconds. The graphics card's
// time is in DebugInformation.
float Extension::ProcessingTimePerFrame() { return (float)(lx->lastRenderMs + lx->drawMs); }
int Extension::ObjectLumenLayer(int p0) { return lx->engine.casterLayer(p0); }

const TCHAR* Extension::MemoryReport() {
	LumenState& S = *lx;
	const MemoryParts p = memoryParts(S);
	const auto& m = p.m;
	const double MB = 1048576.0;
	const std::size_t images = p.images, ext = p.ext, gpu = p.gpu, cpuTex = p.cpuTex, cpu = p.cpu;
	char b[640];
	std::snprintf(b, sizeof b,
		"Lumen memory: %.1f MB in total. Processor: wall grids %.1f MB (%d layers, %d px cells; %s), light data %.1f MB, "
		"lightmap %.1f MB, light images %.1f MB (%d pictures), extension masks %.1f MB, "
		"textures %.1f MB. Graphics card: %.1f MB.",
		(cpu + gpu) / MB, m.wallGrids / MB, m.wallLayers, S.engine.grid().cell(), S.precisionNote.c_str(), m.lightCaches / MB,
		m.lightmap / MB, images / MB, (int)S.imageCache.size(), ext / MB, cpuTex / MB, gpu / MB);
	return text(S, b);
}

// The drawing method in use: "gpu", "direct", "rectangles", "alpha lock", "alpha surface", or "none" before the first draw.
const TCHAR* Extension::RenderMethod() { return text(*lx, lx->strategy < 0 ? std::string("none") : std::string(methodName(lx->strategy))); }

const TCHAR* Extension::DebugInformation() {
	LumenState& S = *lx;
	int effSoft = 0, effHaze = 0, effStreaks = 0, effDust = 0;
	int effArea = 0, effSpill = 0, effFlare = 0;
	const auto& af = S.engine.areaFades();
	const std::string fadeText = af.entered + af.opened + af.shut == 0 ? std::string() :
		" (fades started: " + std::to_string(af.entered) + " entering an area, " + std::to_string(af.opened) + " opening (a door), " + std::to_string(af.shut) + " closing)";
	S.engine.forEachEnabledLight([&](const lumen::Light& L) { effSoft += L.shadowSoftness > 0; effHaze += L.haze > 0; effStreaks += L.haze > 0 && L.hazeStreaks > 0; effDust += L.dust > 0 && L.dustBrightness > 0; effArea += L.area > 0; effSpill += L.spill > 0; effFlare += L.flare > 0; });
	char giText[64] = "off";
	if (S.engine.giStrength() > 0) std::snprintf(giText, sizeof giText, "%.0f%%, reach %.0f px, depth %.0f", S.engine.giStrength() * 100.0f, S.engine.giReach(), S.engine.giDepth());
	const lumen::Stats& st = S.engine.stats();
	const LumenGfx* G = S.gfx;
	std::string gpuText = (G && G->gpuNote == "not used" && !g_gpuHistory.empty()) ? g_gpuHistory : G ? G->gpuNote : "-";
	std::string extText = S.extCasters.empty() ? std::string("none") : std::to_string(S.extCasters.size()) + " objects";
	extText += " [last request: " + S.extLastNote + "; " + S.kpjNote + "]";
	for (const auto& kv : S.extCasters) { extText += "; " + kv.second.note + ", solid cells " + std::to_string(kv.second.solidCells) + " on Lumen layer " + std::to_string(kv.second.layer) + ", " + std::to_string(kv.second.nearTiles) + " tiles in light reach"; break; }
#if defined(_WIN32) && defined(FUSION_INTERNAL_ACCESS)
	if (G && G->gpu) {
		char t[160];
		std::snprintf(t, sizeof t, ", prepare %.3f ms, send and draw %.3f ms (Fusion's render target %.3f, Lumen's uploads and draw %.3f)", S.gpuPrepMs, S.loadMs, S.gpuFusionMs, S.gpuOwnMs); gpuText += t;
		if (G->gpu->gpuMs() >= 0) { std::snprintf(t, sizeof t, ", card time %.3f ms per pass", G->gpu->gpuMs()); gpuText += t; }
		const std::string st = G->gpu->stats();
		if (!st.empty()) gpuText += ", " + st;
	}
#endif
	char b[4096];
	std::snprintf(b, sizeof b,
		"lights %d (visible %d, rebuilt %d%s), rays %ld on the processor, %ld on the graphics card, composes %d, lightmap %dx%d at pixel size %d, "
		"window %dx%d, handle %.2f ms, mask write %.2f ms, method %s%s (blits %d, levels %d), transparent %d, copyalpha %d, smooth %d, "
		"shadow shape mode %d state %d masks %d (copy alpha %d, copy mask %d, bank mask %d, box %d), last [%s], mask layout %s, "
		"gpu: %s, direct: %s, color %s, last update %d uploads, write %.2f upload %.2f ms, "
		"uploads %ld skipped %ld deferred %ld, frame skipping up to %d (skipped %ld, calculation %.2f ms on %d threads, upload cost %.1f ms), "
		"backdrops %s (%s, %s, %s): tiles %d queued %d, cells %ld, tests %ld, re-check %.3f ms per frame (%d tiles in reach, round every %.1f s; %ld tiles checked, %ld changed, %.2f us per Fusion test), "
		"extension masks: %s (%.3f ms per frame), light images: %s (%d playing, %d cached, %.1f of %.0f MB%s), effects: soft shadow on %d lights, haze on %d (streaks on %d), dust on %d, area light on %d%s, light spill on %d, lens flare on %d, global illumination %s (Direct3D 11 GPU method only), files: crash report %s, log files written %ld, crash fallback %s, always-on log %s (%s), handles %ld draws %ld (last frame %d) frame surface changes %d, display %s (full redraws %ld%s, zone draws %ld, clip at full redraw %s, at zone draw %s, draw %.2f ms, frames [%s]), standard drawing %s (%s, %ld draws, last frame: %ld pixels redrawn by Fusion, %ld of them back to the scene, %d screen zones, %ld pixels), ambient-only scrolls %ld",
		st.lightsTotal, st.lightsVisible, st.lightsRecomputed, S.engine.lightsWaiting() ? (", waiting for walls to be read " + std::to_string(S.engine.lightsWaiting())).c_str() : "", st.raysCast, st.raysGpu, st.composes,
		S.engine.mapWidth(), S.engine.mapHeight(), S.engine.settings().divisor,
		S.winW, S.winH, S.lastRenderMs, S.lastMaskMs, methodName(S.strategy), S.strategyConfirmed ? " (confirmed)" : "",
		S.runCount, S.levels, optTransparent(S) ? 1 : 0, optCopyAlpha(S) ? 1 : 0, optSmooth(S) ? 1 : 0,
		S.shapeMode, S.shapeState, S.shapeMasks, S.shapeFrom[1], S.shapeFrom[2], S.shapeFrom[3], S.shapeFrom[0], S.shapeLast.c_str(), S.maskLayoutNote.c_str(),
		gpuText.c_str(),
		(G && G->directNote == "not used" && !g_directHistory.empty()) ? g_directHistory.c_str() : G ? G->directNote.c_str() : "-", S.engine.colorInUse() ? (S.engine.tintEnabled() ? "on" : "on (ambient only, colored lights off)") : (S.engine.tintEnabled() ? "off" : "off (colored lights off)"),
		S.lastUploads, S.encodeMs + S.writeMs, S.loadMs,
		S.uploads, S.uploadsSkipped, S.uploadsDeferred, S.frameSkipMax, S.framesSkipped, S.lastCalcMs, S.engine.threads() + 1, S.avgFullMs,
		S.backdropObstacles ? "on" : "off", S.backdropStatus.c_str(), S.bdMeaningNote.c_str(), S.bdLayerNote.c_str(), S.scanner.tilesDone(), S.scanner.tilesQueued(),
		S.scanner.cellsFound(), S.scanner.tests(), S.bdRecheckMs, S.scanner.sweepTiles(), S.recheckSweepSec, S.scanner.tilesRechecked(), S.scanner.tilesChanged(), S.bdTestUs, extText.c_str(), S.lastExtMs, S.imageNote.c_str(), (int)S.imagePlayers.size(), (int)S.imageCache.size(), S.imageCacheBytes / 1048576.0, S.imageCacheLimit / 1048576.0, S.imagesLetGo ? (", let go " + std::to_string(S.imagesLetGo)).c_str() : "", effSoft, effHaze, effStreaks, effDust, effArea, fadeText.c_str(), effSpill, effFlare, giText, g_crashPath.empty() ? std::string("not set up").c_str() : ("armed (" + std::filesystem::path(g_crashPath).string() + ")").c_str(), S.logFilesWritten, g_crashMemory ? "on" : "off", g_logFiles ? "on" : "off", ("Lumen-*" + g_fileTag).c_str(), S.handles, S.draws, S.drawsLastFrame, S.frameSurfaceChanges,
		S.softwareDisplay ? "standard" : "direct3d", S.redisplays, S.alwaysRedisplay ? ", every frame" : ", only on changes", S.zoneDraws, S.clipFull.c_str(), S.clipZone.c_str(), S.drawMs, S.frameTrace.c_str(),
		!S.softDrawing ? "fusion" : S.softActive ? "lumen (experimental)" : "fusion", G ? G->softNote.c_str() : "-", S.softDraws, G ? G->soft.changedPixels() : 0L, G ? G->soft.restoredPixels() : 0L, S.softZones, S.softZonePixels, S.uniformMoves);
	// What Lumen costs the machine (last full second), first, after any warning.
	std::uint64_t gmem = 0;
	if (G) {
		gmem += (std::uint64_t)G->directW * G->directH * 4;            // direct method texture
#if defined(_WIN32) && defined(FUSION_INTERNAL_ACCESS)
		if (G->gpu) gmem += G->gpu->memoryBytes() + (std::uint64_t)G->gpuW * G->gpuH * 4;
#endif
	}
	const auto& H = S.hw;
	char hwb[512];
	std::snprintf(hwb, sizeof hwb,
		"hardware: processor %.3f ms per frame (worst %.3f), graphics card %.2f MB/s sent (%.1f KB per pass, %.0f passes/s), "
		"graphics memory %.1f MB, disk %llu bytes in %llu writes this run (%llu in the last minute), %s. ",
		H.cpuAvg, H.cpuWorst, H.gpuMBps, H.gpuKBPerPass, H.passesPerSec, gmem / 1048576.0,
		(unsigned long long)g_diskBytes, (unsigned long long)g_diskWrites, (unsigned long long)H.diskLastMinute, S.precisionNote.c_str());
	return text(S, H.warnings + hwb + b);
}

const TCHAR* Extension::LastErrorMessage() { return text(*lx, lx->lastError); }

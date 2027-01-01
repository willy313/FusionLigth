#include "lumen.hpp"
#include <array>
#include <chrono>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace lumen {

static const float kPi = 3.14159265358979f;
static const float kInf = 1e30f;

static int floorDiv(int a, int b) { int q = a / b; return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q; }
static int ceilDiv(int a, int b) { return -floorDiv(-a, b); }

// ---------------------------------------------------------------- ObstacleGrid

ObstacleGrid::ObstacleGrid(int frameW, int frameH, int cell) : cell_(cell < 1 ? 1 : cell) { reset(frameW, frameH); }

void ObstacleGrid::reset(int frameW, int frameH, int cell) {
	if (cell > 0) cell_ = cell;
	w_ = std::max(1, frameW); h_ = std::max(1, frameH);
	cw_ = ceilDiv(w_, cell_); ch_ = ceilDiv(h_, cell_);
	layers_.clear();
	dirty_.clear();
}

void ObstacleGrid::apply(int layer, const IRect& r, int delta) {
	if (r.empty()) return;
	auto it = layers_.find(layer);
	if (it == layers_.end()) {
		if (delta < 0) return;
		it = layers_.emplace(layer, std::vector<Count>((size_t)cw_ * ch_, 0)).first;
	}
	int cx0 = std::max(0, floorDiv(r.l, cell_)), cx1 = std::min(cw_, ceilDiv(r.r, cell_));
	int cy0 = std::max(0, floorDiv(r.t, cell_)), cy1 = std::min(ch_, ceilDiv(r.b, cell_));
	for (int cy = cy0; cy < cy1; ++cy)
		for (int cx = cx0; cx < cx1; ++cx) {
			Count& v = it->second[(size_t)cy * cw_ + cx];
			if (delta > 0) { if (v < kCountMax) ++v; } else if (v > 0) --v;   // saturates: see Count
		}
	dirty_.push_back({ layer, r });
}

void ObstacleGrid::addRect(int layer, const IRect& r) { apply(layer, r, +1); }
void ObstacleGrid::removeRect(int layer, const IRect& r) { apply(layer, r, -1); }

void ObstacleGrid::addCells(int layer, const std::vector<std::pair<int, int>>& cells, const IRect& dirty) {
	if (cells.empty()) return;
	auto it = layers_.find(layer);
	if (it == layers_.end()) it = layers_.emplace(layer, std::vector<Count>((size_t)cw_ * ch_, 0)).first;
	for (auto& c : cells)
		if (c.first >= 0 && c.second >= 0 && c.first < cw_ && c.second < ch_) {
			Count& v = it->second[(size_t)c.second * cw_ + c.first];
			if (v < kCountMax) ++v;
		}
	dirty_.push_back({ layer, dirty });
}

void ObstacleGrid::removeCells(int layer, const std::vector<std::pair<int, int>>& cells, const IRect& dirty) {
	auto it = layers_.find(layer);
	if (it == layers_.end() || cells.empty()) return;
	for (auto& c : cells)
		if (c.first >= 0 && c.second >= 0 && c.first < cw_ && c.second < ch_) {
			Count& v = it->second[(size_t)c.second * cw_ + c.first];
			if (v > 0) --v;
		}
	dirty_.push_back({ layer, dirty });
}

void ObstacleGrid::clearLayer(int layer) {
	if (layers_.erase(layer)) dirty_.push_back({ layer, IRect{ -1000000, -1000000, 1000000, 1000000 } });
}

bool ObstacleGrid::solid(int layer, int cx, int cy) const {
	if (cx < 0 || cy < 0 || cx >= cw_ || cy >= ch_) return false;
	auto it = layers_.find(layer);
	return it != layers_.end() && it->second[(size_t)cy * cw_ + cx] != 0;
}

const ObstacleGrid::Count* ObstacleGrid::layerData(int layer) const {
	auto it = layers_.find(layer);
	return it == layers_.end() ? nullptr : it->second.data();
}

std::vector<int> ObstacleGrid::layerIds() const {
	std::vector<int> ids;
	for (auto& kv : layers_) ids.push_back(kv.first);
	return ids;
}

std::vector<ObstacleGrid::Dirty> ObstacleGrid::takeDirty() {
	std::vector<Dirty> d; d.swap(dirty_); return d;
}

// ------------------------------------------------------------------ WorkerPool

class WorkerPool {
	// One job at a time. Workers copy the job pointer under the lock and count themselves in `active_`; run() returns only
	// when every piece is done AND no worker still holds the pointer, so the job (on run()'s stack) is never touched late.
	struct Job {
		const std::function<void(int, int)>* fn;
		int count, pieces;
		std::atomic<int> next{ 0 }, done{ 0 };
	};
public:
	explicit WorkerPool(int n) {
		for (int i = 0; i < n; ++i) threads_.emplace_back([this] { loop(); });
	}
	~WorkerPool() {
		{ std::lock_guard<std::mutex> g(m_); quit_ = true; }
		cv_.notify_all();
		for (auto& t : threads_) t.join();
	}
	int size() const { return (int)threads_.size(); }
	void run(int count, int pieces, const std::function<void(int, int)>& fn) {
		Job job;
		job.fn = &fn; job.count = count; job.pieces = pieces;
		{ std::lock_guard<std::mutex> g(m_); job_ = &job; ++serial_; }
		cv_.notify_all();
		work(job);
		std::unique_lock<std::mutex> g(m_);
		job_ = nullptr;                              // no worker picks it up from now on
		doneCv_.wait(g, [&] { return job.done.load() == job.pieces && active_ == 0; });
	}
private:
	static void work(Job& j) {
		for (;;) {
			const int p = j.next.fetch_add(1);
			if (p >= j.pieces) return;
			const int b = (int)((long long)j.count * p / j.pieces), e = (int)((long long)j.count * (p + 1) / j.pieces);
			if (e > b) (*j.fn)(b, e);
			j.done.fetch_add(1);
		}
	}
	void loop() {
		long seen = 0;
		for (;;) {
			Job* j;
			{
				std::unique_lock<std::mutex> g(m_);
				cv_.wait(g, [&] { return quit_ || (serial_ != seen && job_); });
				if (quit_) return;
				seen = serial_; j = job_; ++active_;
			}
			work(*j);
			{ std::lock_guard<std::mutex> g(m_); --active_; }
			doneCv_.notify_all();
		}
	}
	std::vector<std::thread> threads_;
	std::mutex m_;
	std::condition_variable cv_, doneCv_;
	Job* job_ = nullptr;
	long serial_ = 0;
	int active_ = 0;
	bool quit_ = false;
};

// ---------------------------------------------------------------------- Engine

Engine::~Engine() = default;

void Engine::setThreads(int n) {
	threads_ = std::max(0, std::min(15, n));
	if (pool_ && pool_->size() != threads_) pool_.reset();
}

void Engine::parallelFor(int count, int minPerPiece, const std::function<void(int, int)>& fn) {
	if (threads_ == 0 || count < 2 * minPerPiece) { if (count > 0) fn(0, count); return; }
	if (!pool_) pool_ = std::make_unique<WorkerPool>(threads_);   // started when first needed: usually the graphics card casts the rays
	const int pieces = std::min((pool_->size() + 1) * 4, std::max(1, count / std::max(1, minPerPiece)));
	pool_->run(count, pieces, fn);
}

Engine::Engine(int frameW, int frameH, const Settings& s) : s_(s), grid_(frameW, frameH, s.cell) {
	if (s_.divisor < 1) s_.divisor = 1;
	if (s_.maxLights < 1) s_.maxLights = 1;
	s_.maxRays = std::max(32, std::min(kGpuMaxRays, s_.maxRays));
	const unsigned hw = std::thread::hardware_concurrency();
	setThreads(hw > 1 ? (int)std::min(7u, hw - 1) : 0);   // the light calculation is split over the CPU's cores
}

// A light's haze streaks and dust for the graphics card at game time t (seconds): see the notes above fxHash in lumen_gpu.hpp for the
// 16 values (GpuLight::fx). Worked out in double precision: the drift and the wobble wrap where it does not show, so hours of play lose
// nothing. All 0 when the light has neither.
static void lightFx(const Light& L, float haze, double t, float fx[16]) {
	for (int k = 0; k < 16; ++k) fx[k] = 0;
	const double twoPi = 6.283185307179586;
	if (haze > 0 && L.hazeStreaks > 0) { fx[0] = L.hazeStreaks; fx[11] = (float)std::fmod(t * 0.35, (double)kFxWrap); }
	if (L.dust <= 0 || L.dustBrightness <= 0) return;
	// one particle per cell in each of three layers: d per 100 x 100 pixels in all is a cell of 100 x sqrt(3 / d) pixels
	const double G = std::max({ 100.0 * std::sqrt(3.0 / L.dust), (double)L.dustSizeMax + 4.0, 4.0 });
	const double amp = 0.1 * G, wrap = G * kFxWrap;
	const double speeds[3] = { L.dustSpeedMin, 0.5 * (L.dustSpeedMin + L.dustSpeedMax), L.dustSpeedMax };
	fx[1] = L.dustBrightness; fx[2] = L.dustSizeMin; fx[3] = L.dustSizeMax; fx[10] = (float)G; fx[15] = (float)amp;
	for (int k = 0; k < 3; ++k) {
		if (L.dustDirection >= 0) {   // drifting: the layers move along, wobbling slowly
			const double a = L.dustDirection * twoPi / 360.0, dist = speeds[k] * t;
			fx[4 + 2 * k] = (float)std::fmod(dist * std::cos(a), wrap);
			fx[5 + 2 * k] = (float)std::fmod(-dist * std::sin(a), wrap);   // Fusion's y points down
			fx[12 + k] = (float)std::fmod(t * 0.9 + k * 2.1, twoPi);
		} else                        // no drift: each speck circles where it is, at the layer's speed
			fx[12 + k] = (float)std::fmod(t * speeds[k] / amp + k * 2.1, twoPi);
	}
}

static bool layersSame(const Light& a, const Light& b) {
	for (int k = 0; k < kLightImageLayers; ++k) if (!a.masks[k].sameAs(b.masks[k]) || !a.projs[k].sameAs(b.projs[k])) return false;
	return true;
}

bool Engine::sameShape(const Light& a, const Light& b) {
	return a.x == b.x && a.y == b.y && a.radius == b.radius && a.brightness == b.brightness &&
		a.falloff == b.falloff && a.layer == b.layer && a.enabled == b.enabled && a.color == b.color && a.edge == b.edge && a.edgeFade == b.edgeFade &&
		a.shape == b.shape && a.sx == b.sx && a.sy == b.sy && a.rotation == b.rotation && a.softness == b.softness &&
		layersSame(a, b) &&
		// the effects: a change has to be drawn too (it was not: an area light showed only once the light moved)
		a.shadowSoftness == b.shadowSoftness && a.haze == b.haze && a.area == b.area && a.areaFade == b.areaFade &&
		a.shadows == b.shadows && a.wallsOnly == b.wallsOnly && a.areaHide == b.areaHide && a.spill == b.spill && a.hazeStreaks == b.hazeStreaks &&
		a.dust == b.dust && a.dustSizeMin == b.dustSizeMin && a.dustSizeMax == b.dustSizeMax && a.dustSpeedMin == b.dustSpeedMin &&
		a.dustSpeedMax == b.dustSpeedMax && a.dustDirection == b.dustDirection && a.dustBrightness == b.dustBrightness &&
		a.flare == b.flare && a.flareSize == b.flareSize && a.flarePoints == b.flarePoints &&
		a.emitImg == b.emitImg && a.emitRadius == b.emitRadius && a.glow == b.glow && a.emitPerPixel == b.emitPerPixel;
}

// Every light passes through here (setLight): a value that is not a number or infinite (an event that divides by zero)
// would make the shadow rays walk for ever and the graphics card's ray pass run until Windows resets the driver, so such
// a value becomes a safe one, and sizes and positions stay within limits no game needs to pass.
static Light saneLight(Light l) {
	auto fin = [](float v, float lo, float hi, float bad) { return std::isfinite(v) ? std::max(lo, std::min(hi, v)) : bad; };
	l.x = fin(l.x, -kMaxCoord, kMaxCoord, 0); l.y = fin(l.y, -kMaxCoord, kMaxCoord, 0);
	l.offX = fin(l.offX, -kMaxCoord, kMaxCoord, 0); l.offY = fin(l.offY, -kMaxCoord, kMaxCoord, 0);
	l.radius = fin(l.radius, 0, kMaxRadius, 1);
	l.sx = fin(l.sx, 0, kMaxRadius, 0); l.sy = fin(l.sy, 0, kMaxRadius, 0);
	l.emitRadius = fin(l.emitRadius, 0, kMaxRadius, 1);
	l.brightness = fin(l.brightness, 0, 100, 0);
	l.falloff = fin(l.falloff, 0.1f, 100, 2);
	l.rotation = fin(l.rotation, 0, 360, 0);
	l.edge = fin(l.edge, 0, kMaxWallDepth, 0); l.edgeFade = fin(l.edgeFade, 0, kMaxWallDepth, 0);
	l.softness = fin(l.softness, 0, 10000, 0);
	l.areaFade = fin(l.areaFade, 0, 60, 0);
	l.height = fin(l.height, 0, (float)kMaxHeight, 0);
	return l;
}

bool Engine::setLight(const Light& given) {
	const Light l = saneLight(given);
	auto it = lights_.find(l.id);
	if (it == lights_.end()) {
		if ((int)lights_.size() >= s_.maxLights) return false;
		lights_[l.id] = l;
		touched_.insert(l.id);
		return true;
	}
	if (!sameShape(it->second, l)) touched_.insert(l.id);
	it->second = l;
	return true;
}

bool Engine::removeLight(int id) {
	if (!lights_.erase(id)) return false;
	caches_.erase(id); shownIds_.erase(id); waitedFor_.erase(id);
	touched_.insert(id);
	return true;
}

void Engine::clearLights() { if (!lights_.empty()) dirty_ = true; lights_.clear(); caches_.clear(); shownIds_.clear(); waitedFor_.clear(); }

const Light* Engine::find(int id) const { auto it = lights_.find(id); return it == lights_.end() ? nullptr : &it->second; }

#define LUMEN_EDIT(id, stmt) \
	auto it = lights_.find(id); if (it == lights_.end()) return false; \
	Light n = it->second; stmt; return setLight(n);

bool Engine::setPosition(int id, float x, float y) { LUMEN_EDIT(id, n.x = x; n.y = y) }
// A light's radius: 0 (or below) = the light itself is not drawn (only its area fill), else at least a pixel.
static float lightRadius(float r) { return r > 0 ? std::max(1.0f, r) : 0.0f; }
bool Engine::setRadius(int id, float r) {
	// the reach; an ellipse or rectangle keeps its proportions
	// (an emissive light: from its shape's edge)
	if (const Light* L = find(id)) if (L->shape == SHAPE_EMISSIVE) { LUMEN_EDIT(id, n.emitRadius = std::max(1.0f, r); n.radius = emissiveReach(n)) }
	r = lightRadius(r);
	LUMEN_EDIT(id, if (r > 0 && (n.shape == SHAPE_ELLIPSE || n.shape == SHAPE_RECTANGLE)) {   // (at 0 it keeps its proportions for later)
	               const float k = r / std::max(1.0f, n.shape == SHAPE_ELLIPSE ? std::max(n.sx, n.sy) : std::sqrt(n.sx * n.sx + n.sy * n.sy));
	               n.sx *= k; n.sy *= k; }
	           n.radius = r)
}
float Engine::emissiveReach(const Light& L) {
	const float hx = L.emitImg ? L.emitImg->hotX : 0.5f, hy = L.emitImg ? L.emitImg->hotY : 0.5f;
	const float cx = 2 * L.sx * std::max(hx, 1 - hx), cy = 2 * L.sy * std::max(hy, 1 - hy);
	return L.emitRadius + std::sqrt(cx * cx + cy * cy);
}
bool Engine::setEmissive(int id, std::shared_ptr<const LightImage> image, float width, float height, float glow, bool perPixel) {
	LUMEN_EDIT(id, if (n.shape != SHAPE_EMISSIVE) n.emitRadius = n.radius; n.shape = SHAPE_EMISSIVE; n.emitImg = std::move(image);
	           n.sx = std::max(0.5f, std::fabs(width) * 0.5f); n.sy = std::max(0.5f, std::fabs(height) * 0.5f);
	           n.glow = std::max(0.0f, std::min(1.0f, glow)); n.emitPerPixel = perPixel; n.radius = emissiveReach(n))
}
bool Engine::setShape(int id, int shape, float a, float b) {
	const bool none = !(a > 0) && (shape == SHAPE_CIRCLE || shape == SHAPE_CONE || !(b > 0));   // radius 0: see lightRadius
	a = std::max(1.0f, a); b = std::max(1.0f, b);
	{ auto e = lights_.find(id); if (e != lights_.end() && e->second.emitImg) { e->second.emitImg.reset(); touched_.insert(id); } }   // (no longer emissive)
	if (shape == SHAPE_ELLIPSE) { LUMEN_EDIT(id, n.shape = SHAPE_ELLIPSE; n.sx = a; n.sy = b; n.radius = none ? 0.0f : std::max(a, b)) }
	if (shape == SHAPE_RECTANGLE) { LUMEN_EDIT(id, n.shape = SHAPE_RECTANGLE; n.sx = a; n.sy = b; n.radius = none ? 0.0f : std::sqrt(a * a + b * b)) }
	if (shape == SHAPE_CONE) { LUMEN_EDIT(id, n.shape = SHAPE_CONE; n.radius = none ? 0.0f : a; n.sx = std::min(360.0f, b); n.sy = 0) }
	LUMEN_EDIT(id, n.shape = SHAPE_CIRCLE; n.radius = none ? 0.0f : a; n.sx = n.sy = 0)
}
bool Engine::setRotation(int id, float degrees) {
	degrees = std::fmod(degrees, 360.0f); if (degrees < 0) degrees += 360.0f;
	LUMEN_EDIT(id, n.rotation = degrees)
}
bool Engine::setMask(int id, int slot, std::shared_ptr<const LightImage> image) {
	if (slot < 0 && !image) { LUMEN_EDIT(id, for (auto& l : n.masks) l = LightLayer()) }
	slot = std::max(0, std::min(kLightImageLayers - 1, slot));
	LUMEN_EDIT(id, n.masks[slot].img = std::move(image); if (!n.masks[slot].img) n.masks[slot] = LightLayer())
}
bool Engine::setProjection(int id, int slot, std::shared_ptr<const LightImage> image) {
	if (slot < 0 && !image) { LUMEN_EDIT(id, for (auto& l : n.projs) l = LightLayer()) }
	slot = std::max(0, std::min(kLightImageLayers - 1, slot));
	LUMEN_EDIT(id, n.projs[slot].img = std::move(image); if (!n.projs[slot].img) n.projs[slot] = LightLayer())
}
// (the light image layer of kind and slot, changed and set again; false: no such light)
template <class F> static bool editLayer(Engine& e, int id, int kind, int slot, F change) {
	const Light* L = e.find(id);
	if (!L) return false;
	Light n = *L;
	slot = std::max(0, std::min(kLightImageLayers - 1, slot));
	change(kind ? n.projs[slot] : n.masks[slot]);
	return e.setLight(n);
}
bool Engine::setImagePosition(int id, int kind, int slot, float x, float y) {
	const double t = time_;
	return editLayer(*this, id, kind, slot, [&](LightLayer& l) { l.settle(t); l.posX = x; l.posY = y; });
}
bool Engine::setImageRotation(int id, int kind, int slot, float angle) {
	const double t = time_;
	return editLayer(*this, id, kind, slot, [&](LightLayer& l) { l.settle(t); l.angle = angle; });
}
bool Engine::setImageMotion(int id, int kind, int slot, float speedX, float speedY, float turnSpeed) {
	const double t = time_;
	return editLayer(*this, id, kind, slot, [&](LightLayer& l) { l.settle(t); l.speedX = speedX; l.speedY = speedY; l.speedRot = turnSpeed; });
}
bool Engine::setImageScale(int id, int kind, int slot, float scaleX, float scaleY) {
	const double t = time_;
	// at least 0.01, as Fusion's own scale: never 0 (the image would be infinitely small), and below 0 it stays at the
	// smallest instead of turning into a mirrored image that grows again (subtracting each frame then seemed to zoom in)
	auto ok = [](float v) { return v < 0.01f ? 0.01f : v; };
	return editLayer(*this, id, kind, slot, [&](LightLayer& l) { l.settle(t); l.scaleX = ok(scaleX); l.scaleY = ok(scaleY); });
}
bool Engine::setImageTiling(int id, int kind, int slot, bool on) {
	return editLayer(*this, id, kind, slot, [&](LightLayer& l) { l.tile = on; });
}
void Engine::imageLayers(const Light& L, float pixel, ImageLayerState out[kLightImageSlots]) const {
	const bool box = L.shape == SHAPE_ELLIPSE || L.shape == SHAPE_RECTANGLE;
	const float ex = box ? L.sx : L.radius, ey = box ? L.sy : L.radius;
	for (int k = 0; k < kLightImageSlots; ++k) {
		const LightLayer& l = k < kLightImageLayers ? L.masks[k] : L.projs[k - kLightImageLayers];
		ImageLayerState& o = out[k];
		o = ImageLayerState();
		if (!l.img) continue;
		float u, v, r; l.at(time_, u, v, r);
		// pixels -> the light's widths. (Not wrapped when tiled: one light width further is the same picture only for
		// some scales and no turn; drifting an hour at 20 pixels per second is some 240 widths, still exact enough.)
		u /= 2 * std::max(ex, 0.001f); v /= 2 * std::max(ey, 0.001f);
		const float a = r * 3.14159265358979f / 180.0f;
		o.img = l.img.get(); o.u0 = u; o.v0 = v; o.cosA = std::cos(a); o.sinA = std::sin(a);
		// (in the middle, not turned and at least as big as the light, no copy shows: then its opposite edges do not blend)
		o.wrap = l.tile && (u != 0 || v != 0 || r != 0 || l.scaleX < 1 || l.scaleY < 1);
		o.hotX = l.img->hotX; o.hotY = l.img->hotY; o.scaleX = l.scaleX; o.scaleY = l.scaleY;
		o.lod = lightImageLod(l.img->size, ex * std::fabs(l.scaleX), ey * std::fabs(l.scaleY), pixel);
	}
	if (L.shape == SHAPE_EMISSIVE) {   // its shape image in place of the first mask (emissiveFactor)
		ImageLayerState& o = out[0];
		o = ImageLayerState();
		if (const LightImage* im = L.emitImg.get()) {
			o.img = im; o.emissive = true; o.hotX = im->hotX; o.hotY = im->hotY;
			o.lod = lightImageLod(im->size, L.sx, L.sy, pixel);
			o.emitRadius = L.emitRadius; o.glow = L.glow; o.emitPixel = L.emitPerPixel;
			// frame pixels per unit of the image's distance: its range in source pixels, times the shown size over the source
			o.emitScale = im->distRange * 0.5f * (2 * L.sx / std::max(1, im->srcW) + 2 * L.sy / std::max(1, im->srcH));
		}
	}
}
void Engine::setGlobalIllumination(float strength, float reach) {
	const float st = std::max(0.0f, std::min(1.0f, strength)), re = std::max(16.0f, std::min(2048.0f, reach));
	if (st != giStrength_ || re != giReach_) { giStrength_ = st; giReach_ = re; dirty_ = true; }
}
bool Engine::setShadowSoftness(int id, float px) { LUMEN_EDIT(id, n.shadowSoftness = std::max(0.0f, std::min(255.0f, px))) }
bool Engine::setAreaFill(int id, float fadeSeconds, bool hideOutside) {
	LUMEN_EDIT(id, n.areaFade = std::max(0.0f, std::min(60.0f, fadeSeconds)); n.areaHide = hideOutside)
}
bool Engine::setShadows(int id, int mode) { LUMEN_EDIT(id, n.shadows = mode == 1; n.wallsOnly = mode == 2) }
bool Engine::setSpill(int id, float amount) { LUMEN_EDIT(id, n.spill = std::max(0.0f, std::min(1.0f, amount))) }
bool Engine::setLightHeight(int id, float px) { LUMEN_EDIT(id, n.height = std::max(0.0f, std::min((float)kMaxHeight, std::round(px)))) }
void Engine::advanceTime(double seconds) {
	time_ += std::max(0.0, seconds);
	if (time_ < fadeUntil_ + 0.1) dirty_ = true;      // cells fading: draw again (the card blends; nothing is sent)
	// moving images, streaks and dust: drawn again every frame, but only for lights on screen (those drawn last frame;
	// one coming into view is redrawn anyway, as it or the camera moved)
	if (!dirty_)
		for (int id : visibleIds_) {
			const Light* L = find(id);
			if (L && L->enabled && (L->imagesMove() || L->effectsMove())) { dirty_ = true; break; }
		}
}
bool Engine::setArea(int id, float amount) { LUMEN_EDIT(id, n.area = std::max(0.0f, std::min(1.0f, amount))) }
bool Engine::setHaze(int id, float amount) { LUMEN_EDIT(id, n.haze = std::max(0.0f, std::min(1.0f, amount))) }
bool Engine::setHazeStreaks(int id, float amount) { LUMEN_EDIT(id, n.hazeStreaks = std::max(0.0f, std::min(1.0f, amount))) }
bool Engine::setLensFlare(int id, float strength, float size, int points) {
	auto clampf = [](float v, float lo, float hi) { return std::isfinite(v) ? std::max(lo, std::min(hi, v)) : lo; };
	LUMEN_EDIT(id, n.flare = clampf(strength, 0.0f, 1.0f); n.flareSize = clampf(size, 4.0f, 2048.0f); n.flarePoints = std::max(0, std::min(16, points)))
}

bool Engine::setDust(int id, float density, float sizeMin, float sizeMax, float speedMin, float speedMax, float direction, float brightness) {
	auto clampf = [](float v, float lo, float hi) { return std::isfinite(v) ? std::max(lo, std::min(hi, v)) : lo; };
	const float s0 = clampf(sizeMin, 0.5f, 64.0f), s1 = clampf(sizeMax, 0.5f, 64.0f);
	const float v0 = clampf(speedMin, -1000.0f, 1000.0f), v1 = clampf(speedMax, -1000.0f, 1000.0f);
	LUMEN_EDIT(id, n.dust = clampf(density, 0.0f, 100.0f); n.dustSizeMin = std::min(s0, s1); n.dustSizeMax = std::max(s0, s1);
	               n.dustSpeedMin = std::min(v0, v1); n.dustSpeedMax = std::max(v0, v1);
	               n.dustDirection = direction < 0 ? -1.0f : std::fmod(direction, 360.0f); n.dustBrightness = clampf(brightness, 0.0f, 1.0f))
}
bool Engine::setSoftness(int id, float px) { LUMEN_EDIT(id, n.softness = std::max(0.0f, std::min(10000.0f, px))) }
bool Engine::setBrightness(int id, float b) { LUMEN_EDIT(id, n.brightness = std::max(0.0f, b)) }
bool Engine::setFalloff(int id, float f) { LUMEN_EDIT(id, n.falloff = std::max(0.1f, f)) }
bool Engine::setEnabled(int id, bool on) { LUMEN_EDIT(id, n.enabled = on) }
bool Engine::setColor(int id, uint32_t rgb) { LUMEN_EDIT(id, n.color = rgb & 0xFFFFFF) }
bool Engine::setEdge(int id, float px, float fade) { LUMEN_EDIT(id, n.edge = std::max(0.0f, std::min(kMaxWallDepth, px)); n.edgeFade = std::max(0.0f, std::min(kMaxWallDepth, fade))) }
bool Engine::setLayer(int id, int layer) { LUMEN_EDIT(id, n.layer = std::max(0, layer)) }
bool Engine::attach(int id, long obj, float ox, float oy, bool del) {
	LUMEN_EDIT(id, n.attachedObj = obj; n.offX = ox; n.offY = oy; n.deleteWithObject = del)
}
int Engine::findAttached(long obj, float ox, float oy, float radius, bool emissive) const {
	for (const auto& kv : lights_) {
		const Light& L = kv.second;
		if (L.attachedObj == obj && L.offX == ox && L.offY == oy && (L.shape == SHAPE_EMISSIVE) == emissive &&
			(emissive ? L.emitRadius : L.radius) == radius) return kv.first;
	}
	return -1;
}
int Engine::lightOn(long obj) const {
	for (const auto& kv : lights_) if (kv.second.attachedObj == obj) return kv.first;
	return -1;
}
bool Engine::detach(int id) { LUMEN_EDIT(id, n.attachedObj = 0) }

void Engine::updateAttachments(const PosResolver& resolve) {
	std::vector<int> gone;
	for (auto& kv : lights_) {
		Light& L = kv.second;
		if (!L.attachedObj) continue;
		float x, y;
		if (resolve(L.attachedObj, x, y)) {
			x += L.offX; y += L.offY;
			if (x != L.x || y != L.y) { L.x = x; L.y = y; touched_.insert(L.id); ++movesVersion_; }
		} else if (L.deleteWithObject) { gone.push_back(L.id); ++movesVersion_; }
		else L.attachedObj = 0;
	}
	for (int id : gone) removeLight(id);
}

void Engine::setAmbient(float a) {
	a = std::min(1.0f, std::max(0.0f, a));
	if (a != ambient_) { ambient_ = a; dirty_ = true; }
}

void Engine::setAmbientColor(uint32_t rgb) {
	rgb &= 0xFFFFFF;
	if (rgb != ambientColor_) { ambientColor_ = rgb; dirty_ = true; }
}

void Engine::setGpuRays(bool on) {
	if (on == gpuRays_) return;
	gpuRays_ = on;
	for (auto& kv : caches_) kv.second.valid = false;
	gpuMaskStale_ = true;
	dirty_ = true;
}

// The cell size of the grids light spreads on (bounced light, light spill, area lights), for light that reaches `reach`
// pixels: at least 8 pixels and 4 lightmap pixels, larger for a long reach (at most 48 cells of it). Always one of a few
// sizes: one that followed the reach moved the cells across the walls with every small change of it.
static float spreadCell(float reach, int divisor) {
	const float least = std::max(std::max(8.0f, 4.0f * divisor), reach / 48.0f);
	float c = 8;
	while (c < least) c *= c * 1.5f >= least ? 1.5f : 2.0f;
	return c;
}

void Engine::gpuFrame(GpuFrame& f) {
	const int d = s_.divisor, C = grid_.cell();
	f.width = gw_; f.height = gh_;
	f.originX = (float)(ox_ * d); f.originY = (float)(oy_ * d); f.pixel = (float)d;
	// Global illumination grid: cells of 4 lightmap pixels (at least 8 frame pixels) over the output and a margin of the
	// reach (walls just outside the window bounce light into it); one spreading step per cell of reach, brightness down to
	// about 5% at the reach.
	f.giStrength = giStrength_;
	if (giStrength_ > 0) {
		// a long reach uses bigger cells (at most 48 steps), so the light always fades out fully within the steps
		f.giReach = giReach_; f.giCell = spreadCell(giReach_, d);
		f.giX = (int)std::floor((f.originX - giReach_) / f.giCell); f.giY = (int)std::floor((f.originY - giReach_) / f.giCell);
		f.giW = (int)std::ceil((f.originX + gw_ * d + giReach_) / f.giCell) - f.giX;
		f.giH = (int)std::ceil((f.originY + gh_ * d + giReach_) / f.giCell) - f.giY;
		f.giSteps = std::max(1, (int)std::ceil(giReach_ / f.giCell));
		f.giDecay = std::exp(std::log(0.05f) * f.giCell / giReach_);   // (by the reach itself: brighter with every pixel of it)
	} else { f.giW = f.giH = 0; f.giSteps = 0; }
	f.cell = (float)C; f.soft = C * 0.5f; f.frameW = (float)(grid_.cellsWide() * C); f.frameH = (float)(grid_.cellsHigh() * C);
	f.ambient = ambient_; f.ambientColor = ambientColor_; f.tint = tintEnabled_;
	f.raysOnGpu = gpuRays_;
	f.lights.clear();
	for (int id : visibleIds_) {
		if ((int)f.lights.size() >= kGpuMaxLights) break;
		const Light* L = find(id);
		auto it = caches_.find(id);
		if (!L || it == caches_.end() || !it->second.valid) continue;
		const Cache& c = it->second;
		// Position, size and shape come from the cache, i.e. from the moment the rays were cast. The light itself may have
		// moved since (an action between Handle and Display): pairing its new position with the old rays drew the shadows
		// displaced by however far it had moved, which showed on slow machines with fast lights.
		GpuLight g;
		g.id = id; g.x = c.x; g.y = c.y; g.radius = c.radius; g.brightness = c.brightness; g.falloff = c.falloff; g.edge = c.edge;
		g.edgeFade = std::round(std::min(255.0f, std::min(c.edge, L->edgeFade)));   // (8 bits on the card)
		g.own = c.own; g.height = c.height; g.wallsOnly = c.wallsOnly;
		g.color = L->color; g.solidMask = gpuSolidBits(c.layer, backdropAffects(c.layer));
		g.sp = makeShapeParams(c.shape, c.radius, c.sx, c.sy, c.rotation, c.softness, c.falloff);
		imageLayers(*L, f.pixel, g.layers);               // applied while shading: a new animation frame or a scroll needs no new rays
		// per light effects, at the precision the graphics card gets them (8 bits each)
		g.shadowSoft = std::round(std::min(255.0f, std::max(0.0f, L->shadowSoftness)));
		g.haze = std::round(std::min(1.0f, std::max(0.0f, L->haze)) * 255.0f) / 255.0f;
		g.area = std::round(std::min(1.0f, std::max(0.0f, L->area)) * 255.0f) / 255.0f;
		g.spill = std::round(std::min(1.0f, std::max(0.0f, L->spill)) * 255.0f) / 255.0f;
		g.areaHide = L->areaHide;
		lightFx(*L, g.haze, time_, g.fx);
		g.rays = std::min(c.rays, kGpuMaxRays); g.hits = c.hits.empty() ? nullptr : c.hits.data(); g.hitsVersion = c.hitsVersion;
		if (!g.hits && !gpuRays_) g.rays = 0;
		g.shortHits = c.shortHits.empty() || !g.hits ? nullptr : c.shortHits.data();
		f.lights.push_back(g);
	}
	// Area lights: a grid over the output plus the largest area light's radius (the fill of a light off screen can reach
	// in), cells of at least 8 px and radius / 48, one step per cell of radius.
	// Area lights (the whole enclosed space) need a margin of kAreaRegionMargin pixels.
	{
		float maxR = 0, depth = 0, depthFade = 0; bool region = false;
		f.arOutside = false;
		for (const GpuLight& g : f.lights) {
			if (g.area > 0 || g.spill > 0) { depth = std::max(depth, g.edge); depthFade = std::max(depthFade, g.edgeFade); }
			if (g.area > 0) region = true;
			if (g.spill > 0) {
				maxR = std::max(maxR, g.radius);
				if (g.x < 0 || g.y < 0 || g.x >= f.frameW || g.y >= f.frameH) f.arOutside = true;
			}
		}
		const float margin = std::max(maxR, region ? kAreaRegionMargin : 0.0f);
		f.arRegion.reset();
		if (margin > 0) {
			f.arCell = spreadCell(maxR, d);
			// snapped to blocks of kAreaBlock cells: scrolling inside a block keeps the grid (and everything made on it)
			const int B = kAreaBlock;
			f.arX = floorDiv((int)std::floor((f.originX - margin) / f.arCell), B) * B; f.arY = floorDiv((int)std::floor((f.originY - margin) / f.arCell), B) * B;
			// (one size for a window size: wide enough wherever the snapped start falls, so only the start changes)
			f.arW = ceilDiv((int)std::ceil((gw_ * d + 2 * margin) / f.arCell) + 1 + B - 1, B) * B;
			f.arH = ceilDiv((int)std::ceil((gh_ * d + 2 * margin) / f.arCell) + 1 + B - 1, B) * B;
			f.arSteps = maxR > 0 ? std::min(64, (int)std::ceil(maxR / f.arCell) + 2) : 0;
			f.arFade = std::max(32.0f, 2 * f.arCell);
			f.arDepth = depth; f.arDepthFade = depthFade;
		} else { f.arW = f.arH = 0; f.arSteps = 0; }
		f.arHide = false;
		for (const GpuLight& g : f.lights) if (g.area > 0 && g.areaHide) f.arHide = true;
		if (region) fillAreaRegions(f);
		else { regions_.clear(); regionCache_.reset(); regionFrom_.reset(); regionTime_.reset(); areaChanged_.clear(); }
		if (f.arHide) for (GpuLight& g : f.lights) if (const Light* L = find(g.id)) g.inFill = std::round(lightInFill(f, *L) * 31) / 31;
	}
	// Lens flares (after the area fill: a light hidden outside an area light's fill has none): how much of the light's
	// middle shows (3 x 3 points a cell apart: walls, and objects as high as the light or higher, cover it; its own object
	// never does), faded out as it leaves the view, scaled by its brightness.
	f.flares.clear(); f.viewCX = viewCX_; f.viewCY = viewCY_;
	for (const GpuLight& g : f.lights) {
		if ((int)f.flares.size() >= kGpuMaxFlares) break;
		const Light* L = find(g.id);
		if (!L || L->flare <= 0) continue;
		const float S = L->flareSize;
		const float ox = (std::max)(0.0f, std::fabs(g.x - viewCX_) - viewW_ * 0.5f), oy = (std::max)(0.0f, std::fabs(g.y - viewCY_) - viewH_ * 0.5f);
		float vis = 1 - (std::min)(1.0f, std::sqrt(ox * ox + oy * oy) / (std::max)(16.0f, S * 0.5f));
		if (vis <= 0) continue;
		const RayGrids rg = L->shadows || L->wallsOnly ? rayGrids(*L) : RayGrids();   // (no shadows: nothing covers it)
		int open = 0;
		for (int sy = -1; sy <= 1; ++sy)
			for (int sx = -1; sx <= 1; ++sx) {
				const int cx = (int)std::floor((g.x + sx * C) / C), cy = (int)std::floor((g.y + sy * C) / C);
				float h = 0;
				const int k = rg.cell(cx, cy, h);
				bool covered = false;
				if (k == kRayObject || k == kRayShortObject) covered = !g.own.in(cx, cy) && (k == kRayObject || g.height <= 0 || h >= g.height);
				else if (k == kRayWall) covered = true;
				else if (k == kRayShortWall) covered = g.height <= 0 || h >= g.height;
				if (!covered) ++open;
			}
		vis *= open / 9.0f;
		if (f.arHide) vis *= gpuRegionCover(f, g.x, g.y);
		vis *= L->flare * (std::min)(1.0f, g.brightness);
		if (vis <= 0.002f) continue;
		GpuFlare q;
		q.x = g.x; q.y = g.y; q.size = S; q.strength = vis; q.color = L->color; q.points = L->flarePoints;
		q.rotation = L->rotation * 0.017453293f;
		f.flares.push_back(q);
	}
	{   // the area fill as composed this frame, for lightLevel
		GpuFrame& q = levelArea_;
		q.arX = f.arX; q.arY = f.arY; q.arW = f.arW; q.arH = f.arH; q.arCell = f.arCell; q.arDepth = f.arDepth; q.arDepthFade = f.arDepthFade; q.arHide = f.arHide;
		q.arRegion = f.arRegion; q.arRegionFrom = f.arRegionFrom; q.arRegionTime = f.arRegionTime; q.arFading = f.arFading;
	}
	// Bounced light goes as deep into walls as the lights do ("depth into walls"); with lights of different depths, the
	// largest (it is one light made of all of them).
	f.ditherSteps = ditherSteps_;
	f.giDepth = f.giDepthFade = 0;
	if (f.giStrength > 0) {
		if (giDepth_ >= 0) f.giDepth = giDepth_;      // set for the bounced light itself
		else for (const GpuLight& g : f.lights) f.giDepth = std::max(f.giDepth, g.edge);
		for (const GpuLight& g : f.lights) f.giDepthFade = std::max(f.giDepthFade, g.edgeFade);
	}
	{   // the walls' depth map (see gpuNearestOpen): the cells the output covers and as many round it as the largest depth
		const bool fills = f.arW > 0;
		float deepest = std::max(fills ? f.arDepth : 0.0f, f.giDepth), fade = std::max(fills ? f.arDepthFade : 0.0f, f.giDepthFade);
		for (const GpuLight& g : f.lights) if (g.wallsOnly) { deepest = std::max(deepest, g.edge); fade = std::max(fade, g.edgeFade); }   // (gpuWallFacing)
		f.depthSmooth = std::min(kMaxDepthSmooth, kDepthSmoothShare * std::min(fade, deepest));
		const float look = deepest + f.depthSmooth;  // (smoothing looks further than the depth)
		int k = 1; while (look > (float)(kMaxDepthSteps * C * k)) ++k;                        // very deep: coarser cells, not more of them
		const int cd = C * k;
		if (f.depthSmooth < cd) f.depthSmooth = 0;                                            // (nothing to average)
		f.depthScale = k; f.depthSteps = (int)std::ceil(look / cd);
		const int my = (int)std::ceil(f.depthSmooth / cd) + 1, mx = my + f.depthSteps;
		f.depthX = floorDiv(ox_ * d, cd) - mx; f.depthY = floorDiv(oy_ * d, cd) - my;
		f.depthW = ceilDiv(gw_ * d, cd) + 1 + 2 * mx; f.depthH = ceilDiv(gh_ * d, cd) + 1 + 2 * my;   // (the same size wherever the view is)
		f.depthRef.reset();
	}
	// Obstacle mask over the cells the output covers: bit k = layer k (layers above 14 share bit 14), bit 15 = backdrops. Built
	// with a margin of 64 cells, so scrolling rebuilds and uploads it only every 64 cells, and only when some light needs
	// the walls (the shader reads it for nothing else).
	const int mapM = f.depthSteps > 0 ? (f.depthSteps + (int)std::ceil(f.depthSmooth / C) + 2) * f.depthScale : 0;   // (the walls' depth map looks round the view)
	const IRect r{ std::max(0, floorDiv(ox_ * d, C) - mapM), std::max(0, floorDiv(oy_ * d, C) - mapM),
		std::min(grid_.cellsWide(), ceilDiv((ox_ + gw_) * d, C) + mapM), std::min(grid_.cellsHigh(), ceilDiv((oy_ + gh_) * d, C) + mapM) };
	bool anyRays = gpuRays_;                         // with rays on the card the mask is kept up to date all the time
	for (const GpuLight& g : f.lights) if (g.rays > 0 || g.wallsOnly) { anyRays = true; break; }
	if (f.giStrength > 0 || f.arW > 0) anyRays = true;     // global illumination and area lights read the map too
	const IRect& m = gpuMaskRect_;
	const bool inside = gpuRays_ ? (m.l == 0 && m.t == 0 && m.r == grid_.cellsWide() && m.b == grid_.cellsHigh())
	                             : (r.l >= m.l && r.t >= m.t && r.r <= m.r && r.b <= m.b);
	f.maskFull = false; f.maskUpdates.clear();
	// heights: the short casters' map goes with the wall mask (same cells, same updates); turning it on or off sends both
	const bool heights = heightsUsed();
	if (heights != gpuHeights_) { gpuHeights_ = heights; gpuMaskStale_ = true; }
	f.heights = heights; f.backdropHeight = backdropHeight_; f.shortMax = heights ? shortMax() : 0;
	if (!anyRays) {
		if (!gpuDirty_.empty()) { gpuMaskStale_ = true; gpuDirty_.clear(); }   // nobody reads it now: rebuilt when needed
	} else if (gpuMaskStale_ || !inside) {
		// Built with a margin of 64 cells, so scrolling rebuilds and uploads it only every 64 cells. With rays on the
		// graphics card it covers the whole frame (rays reach past the window), and is then only ever patched.
		const int M = 64;
		gpuMaskRect_ = gpuRays_ ? IRect{ 0, 0, grid_.cellsWide(), grid_.cellsHigh() }
		                        : IRect{ std::max(0, r.l - M), std::max(0, r.t - M), std::min(grid_.cellsWide(), r.r + M), std::min(grid_.cellsHigh(), r.b + M) };
		gpuDirty_.clear();
		gpuMaskStale_ = false; ++gpuMaskVersion_; f.maskFull = true;
	} else if (!gpuDirty_.empty()) {
		// Only what changed: a moving shadow caster or newly read backdrops touch a few cells, not the whole mask.
		long area = 0;
		for (const IRect& dr : gpuDirty_) {
			const int x0 = std::max(m.l, floorDiv(dr.l, C)), x1 = std::min(m.r, ceilDiv(dr.r, C));
			const int y0 = std::max(m.t, floorDiv(dr.t, C)), y1 = std::min(m.b, ceilDiv(dr.b, C));
			if (x1 <= x0 || y1 <= y0) continue;
			f.maskUpdates.push_back({ x0 - m.l, y0 - m.t, x1 - x0, y1 - y0 });
			area += (long)(x1 - x0) * (y1 - y0);
		}
		gpuDirty_.clear();
		if (!f.maskUpdates.empty()) {
			++gpuMaskVersion_;
			const long total = (long)(m.r - m.l) * (m.b - m.t);
			if (f.maskUpdates.size() > 64) {             // many pieces: one box around them all, cheaper to send than 64 calls
				int x0 = 1 << 30, y0 = 1 << 30, x1 = 0, y1 = 0;
				for (const auto& b : f.maskUpdates) { x0 = std::min(x0, b.x); y0 = std::min(y0, b.y); x1 = std::max(x1, b.x + b.w); y1 = std::max(y1, b.y + b.h); }
				f.maskUpdates.assign(1, GpuFrame::Box{ x0, y0, x1 - x0, y1 - y0 });
				area = (long)(x1 - x0) * (y1 - y0);
			}
			if (area * 2 > total) { f.maskFull = true; f.maskUpdates.clear(); }   // most of it changed: send it all
		}
	}
	f.maskX = gpuMaskRect_.l; f.maskY = gpuMaskRect_.t;
	f.maskW = std::max(0, gpuMaskRect_.r - gpuMaskRect_.l); f.maskH = std::max(0, gpuMaskRect_.b - gpuMaskRect_.t);
	// The mask's cells are filled straight from the wall grids when the renderer sends them (no copy kept: on a large frame
	// it was as big as the wall grids themselves).
	const IRect mr = gpuMaskRect_;
	if (f.maskW > 0 && f.maskH > 0)
		f.fillMask = [this, mr](int x, int y, int w, int h, std::uint16_t* out) { fillGpuMask(mr.l + x, mr.t + y, w, h, out); };
	else f.fillMask = nullptr;
	if (f.heights && f.maskW > 0 && f.maskH > 0)
		f.fillShort = [this, mr](int x, int y, int w, int h, std::uint32_t* out) { fillGpuShort(mr.l + x, mr.t + y, w, h, out); };
	else f.fillShort = nullptr;
	f.maskVersion = gpuMaskVersion_;
}

void Engine::fillGpuMask(int cx, int cy, int w, int h, std::uint16_t* out) const {
	std::fill(out, out + (size_t)w * h, (std::uint16_t)0);
	const int cw = grid_.cellsWide(), ch = grid_.cellsHigh();
	const int x0 = std::max(0, cx), x1 = std::min(cw, cx + w), y0 = std::max(0, cy), y1 = std::min(ch, cy + h);
	if (x1 <= x0 || y1 <= y0) return;
	for (int id : grid_.layerIds()) {
		const ObstacleGrid::Count* src = grid_.layerData(id);
		if (!src || isShortLayer(id)) continue;          // (short casters: fillGpuShort)
		const std::uint16_t bit = id == kBackdropLayer ? (std::uint16_t)kGpuBackdropBit : (std::uint16_t)(1u << std::min(14, std::max(0, id)));
		for (int y = y0; y < y1; ++y) {
			const ObstacleGrid::Count* row = src + (size_t)y * cw;
			std::uint16_t* o = out + (size_t)(y - cy) * w;
			for (int x = x0; x < x1; ++x) if (row[x]) o[x - cx] |= bit;
		}
	}
}

void Engine::fillGpuShort(int cx, int cy, int w, int h, std::uint32_t* out) const {
	std::fill(out, out + (size_t)w * h, 0u);
	const int cw = grid_.cellsWide(), ch = grid_.cellsHigh();
	const int x0 = std::max(0, cx), x1 = std::min(cw, cx + w), y0 = std::max(0, cy), y1 = std::min(ch, cy + h);
	if (x1 <= x0 || y1 <= y0 || !grid_.hasLayerFrom(kShortLayerBase)) return;
	for (int id : grid_.layerIds()) {
		const ObstacleGrid::Count* src = grid_.layerData(id);
		if (!src || !isShortLayer(id)) continue;
		// LIMITATION (edge case): short casters of different Lumen layers in one cell share the tallest height there
		const std::uint32_t bit = 1u << std::min(14, baseLayerOf(id)), hv = (std::uint32_t)shortLayerHeight(id) << 16;
		for (int y = y0; y < y1; ++y) {
			const ObstacleGrid::Count* row = src + (size_t)y * cw;
			std::uint32_t* o = out + (size_t)(y - cy) * w;
			for (int x = x0; x < x1; ++x)
				if (row[x]) { std::uint32_t& v = o[x - cx]; v = (v & 0xFFFFu) | bit | std::max(v & 0xFFFF0000u, hv); }
		}
	}
}

// Area lights: the cells of the area grid connected to the light's cell through open space (walls of its own Lumen layer,
// and backdrops when they block it), found with a flood fill on the processor. Filled again only when the walls, the
// grid or the light's cell change; a change that moves more than a few cells (another room entered, a door opened) fades
// over the light's fade time, smaller ones (a shadow caster moving inside the room) apply at once. The wall grids and the
// composed fill are kept and reused while nothing changes.
void Engine::fillAreaRegions(GpuFrame& f) {
	const int W = f.arW, H = f.arH;
	const float cell = f.arCell, C = (float)grid_.cell();
	const int cw = grid_.cellsWide(), ch = grid_.cellsHigh();
	const GridKey key{ f.arX, f.arY, W, H, cell };
	// (a new grid makes its wall grids afresh; the wall changes stay known, so growth into space just read never fades)
	// Wall cells of the fill area for one Lumen layer (and backdrops when they block it), or of any layer (-2): any of 4 x 4
	// points across the cell in a wall; outside the frame counts as wall (there is no way round there).
	auto sources = [&](int layer) {
		std::vector<const ObstacleGrid::Count*> src;
		if (layer == -2) { for (int id : grid_.layerIds()) if (!isShortLayer(id)) if (const ObstacleGrid::Count* d = grid_.layerData(id)) src.push_back(d); }
		else {
			if (const ObstacleGrid::Count* d = grid_.layerData(layer)) src.push_back(d);
			if (backdropAffects(layer)) if (const ObstacleGrid::Count* d = grid_.layerData(kBackdropLayer)) src.push_back(d);
		}
		return src;
	};
	// one cell: any part of it in a wall; outside the frame counts as wall (no way round there; and left out
	// when the fill is sampled: counted as open and dark, it drew a dark rim along the frame's edges)
	auto cellSolid = [&](const std::vector<const ObstacleGrid::Count*>& src, bool backdrops, int x, int y) {
		if (backdrops && areaUnread_) {              // backdrop walls not read here yet: closed (the fill grows in once read)
			const int px0 = (int)std::floor((f.arX + x) * cell), py0 = (int)std::floor((f.arY + y) * cell);
			const int px1 = (int)std::ceil((f.arX + x + 1) * cell) - 1, py1 = (int)std::ceil((f.arY + y + 1) * cell) - 1;
			if (areaUnread_(px0, py0) || areaUnread_(px1, py0) || areaUnread_(px0, py1) || areaUnread_(px1, py1)) return true;
		}
		const int px0 = (int)std::floor((f.arX + x) * cell / C), px1 = (int)std::ceil((f.arX + x + 1) * cell / C);
		const int py0 = (int)std::floor((f.arY + y) * cell / C), py1 = (int)std::ceil((f.arY + y + 1) * cell / C);
		if (px0 < 0 || py0 < 0 || px1 > cw || py1 > ch) return true;
		for (const ObstacleGrid::Count* d : src)
			for (int py = py0; py < py1; ++py)
				for (int px = px0; px < px1; ++px) if (d[(size_t)py * cw + px]) return true;
		return false;
	};
	// wall changes since the last frame (not first reads): a door opening or closing fades the space it adds or cuts off
	std::vector<IRect> allChanges; allChanges.swap(areaChanged_);
	// the changes as one light sees them: its own object moving is no door (kept as a wall, the area it was in before a
	// door opened showed that object's shape as a dark patch while it faded)
	auto changesFor = [&](const Light* L) {
		if (!L || !L->attachedObj) return allChanges;
		const auto it = casters_.find(L->attachedObj);
		if (it == casters_.end() || it->second.moves.empty()) return allChanges;
		std::vector<IRect> v;
		for (const IRect& r : allChanges) if (std::find(it->second.moves.begin(), it->second.moves.end(), r) == it->second.moves.end()) v.push_back(r);
		return v;
	};
	std::vector<IRect> changes;                        // (the light being filled: changesFor)
	auto nearChange = [&](int x, int y) {              // (grid cells; 2 cells round a change: a caster moving, at once)
		const float px0 = (f.arX + x - 2) * cell, py0 = (f.arY + y - 2) * cell, px1 = (f.arX + x + 3) * cell, py1 = (f.arY + y + 3) * cell;
		for (const IRect& r : changes) if (r.l < px1 && px0 < r.r && r.t < py1 && py0 < r.b) return true;
		return false;
	};
	// the cells whose fill changed (sent alone to the graphics card when nothing else did)
	int bx0 = W, by0 = H, bx1 = 0, by1 = 0;
	auto grow = [&](int x0, int y0, int x1, int y1) { bx0 = std::min(bx0, std::max(0, x0)); by0 = std::min(by0, std::max(0, y0)); bx1 = std::max(bx1, std::min(W, x1)); by1 = std::max(by1, std::min(H, y1)); };
	bool full = false;
	// a new grid: the wall grids are moved with it (same size and cells: only the cells that came in are made), else made
	// afresh when asked for
	if (!(key == solidKey_)) {
		const GridKey o = solidKey_;
		if (o.cell == cell && o.w == W && o.h == H && !solidCache_.empty() && std::abs(f.arX - o.x) < W && std::abs(f.arY - o.y) < H) {
			for (auto& kv : solidCache_) {
				const auto src = sources(kv.first);
				std::vector<std::uint8_t> moved((size_t)W * H);
				for (int y = 0; y < H; ++y) {
					const int sy = f.arY + y - o.y;
					for (int x = 0; x < W; ++x) {
						const int sx = f.arX + x - o.x;
						moved[(size_t)y * W + x] = sx >= 0 && sy >= 0 && sx < W && sy < H ? kv.second[(size_t)sy * W + sx]
						                                                                 : (std::uint8_t)cellSolid(src, kv.first == -2 || backdropAffects(kv.first), x, y);
					}
				}
				kv.second.swap(moved);
			}
		} else solidCache_.clear();
		solidKey_ = key;
	}
	// walls changed since the wall grids were made: only the cells round the changes are looked at again
	std::unordered_map<int, std::vector<IRect>> openedCells;   // per wall grid: cells that were wall and are open now (frame pixels)
	if (solidWalls_ != wallsVersion_) {
		for (auto& kv : solidCache_) {
			const auto src = sources(kv.first);
			std::vector<IRect>& opened = openedCells[kv.first];
			for (const IRect& r : areaDirty_) {
				const int x0 = std::max(0, (int)std::floor(r.l / cell) - f.arX - 1), x1 = std::min(W, (int)std::ceil(r.r / cell) - f.arX + 1);
				const int y0 = std::max(0, (int)std::floor(r.t / cell) - f.arY - 1), y1 = std::min(H, (int)std::ceil(r.b / cell) - f.arY + 1);
				for (int y = y0; y < y1; ++y) {
					int from = -1;                         // (a run of opened cells)
					for (int x = x0; x <= x1; ++x) {
						bool open = false;
						if (x < x1) {
							std::uint8_t& s = kv.second[(size_t)y * W + x];
							const bool was = s != 0;
							s = cellSolid(src, kv.first == -2 || backdropAffects(kv.first), x, y);
							open = was && !s;
						}
						if (open && from < 0) from = x;
						if (!open && from >= 0) {
							opened.push_back({ (int)((f.arX + from) * cell), (int)((f.arY + y) * cell), (int)((f.arX + x) * cell), (int)((f.arY + y + 1) * cell) });
							from = -1;
						}
					}
				}
				if (kv.first == -2) grow(x0, y0, x1, y1);
			}
		}
		areaDirty_.clear(); solidWalls_ = wallsVersion_;
	}
	// wall cells of the fill area for one Lumen layer (and backdrops when they block it), or of any layer (-2)
	auto solidFor = [&](int layer) -> const std::vector<std::uint8_t>& {
		auto it = solidCache_.find(layer);
		if (it != solidCache_.end()) return it->second;
		std::vector<std::uint8_t>& sv = solidCache_[layer];
		sv.assign((size_t)W * H, 0);
		const auto src = sources(layer);
		for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) sv[(size_t)y * W + x] = cellSolid(src, layer == -2 || backdropAffects(layer), x, y);
		return sv;
	};
	// The wall cells `solid` of a light's layer with the cells only its own object makes solid opened again (the object it
	// is attached to, when that casts shadows on its layer); `buf` holds the copy when one is needed.
	auto withoutOwnObject = [&](const std::vector<std::uint8_t>& solid, const Light* L, int layer, std::vector<std::uint8_t>& buf)
	    -> const std::vector<std::uint8_t>& {
		if (!L || !L->attachedObj) return solid;
		const auto it = casters_.find(L->attachedObj);
		if (it == casters_.end() || !it->second.has || it->second.layer != layer) return solid;
		const Caster& own = it->second;
		const int ic = (int)C;
		auto ownAt = [&](int px, int py) {        // (obstacle cells)
			if (own.usesCells) { for (const auto& c : own.cells) if (c.first == px && c.second == py) return true; return false; }
			return px >= floorDiv(own.rect.l, ic) && px < ceilDiv(own.rect.r, ic) && py >= floorDiv(own.rect.t, ic) && py < ceilDiv(own.rect.b, ic);
		};
		const auto src = sources(layer);
		const int x0 = std::max(0, (int)std::floor(own.rect.l / cell) - f.arX - 1), x1 = std::min(W, (int)std::ceil(own.rect.r / cell) - f.arX + 1);
		const int y0 = std::max(0, (int)std::floor(own.rect.t / cell) - f.arY - 1), y1 = std::min(H, (int)std::ceil(own.rect.b / cell) - f.arY + 1);
		if (x0 >= x1 || y0 >= y1) return solid;
		buf = solid;
		for (int y = y0; y < y1; ++y)
			for (int x = x0; x < x1; ++x) {
				std::uint8_t& s = buf[(size_t)y * W + x];
				if (!s || (backdropAffects(layer) && areaUnread_ && cellSolid({}, true, x, y))) continue;
				bool wall = false;                    // any part of it in a wall that is not the object
				const int px0 = (int)std::floor((f.arX + x) * cell / C), px1 = (int)std::ceil((f.arX + x + 1) * cell / C);
				const int py0 = (int)std::floor((f.arY + y) * cell / C), py1 = (int)std::ceil((f.arY + y + 1) * cell / C);
				for (int py = py0; py < py1 && !wall; ++py) {
					for (int px = px0; px < px1 && !wall; ++px) {
						if (px < 0 || py < 0 || px >= cw || py >= ch) { wall = true; break; }
						const size_t i = (size_t)py * cw + px;
						int n = 0;
						for (const ObstacleGrid::Count* d : src) n += d[i];
						if (n > (ownAt(px, py) ? 1 : 0)) wall = true;
					}
				}
				s = wall ? 1 : 0;
			}
		return buf;
	};
	bool changed = false;
	std::unordered_map<int, AreaRegion> keep;
	std::string params;
	for (size_t li = 0; li < f.lights.size(); ++li) {
		const GpuLight& g = f.lights[li];
		if (g.area <= 0) continue;
		const Light* L = find(g.id);
		changes = changesFor(L);
		char pk[160];
		std::snprintf(pk, sizeof pk, "%d:%.4f:%.4f:%06x:%d;", g.id, g.area, g.brightness, (unsigned)g.color, g.areaHide ? 1 : 0);
		params += pk;
		AreaRegion R; { auto it = regions_.find(g.id); if (it != regions_.end()) R = std::move(it->second); }
		int sx = (int)std::floor(g.x / cell) - f.arX, sy = (int)std::floor(g.y / cell) - f.arY;
		const int layer = L ? L->layer : 0;
		// The light's own object (the player carrying it) is no wall for its own fill: standing in a narrow passage it
		// cut its area in two (a closing fade, then an opening one), and the area it left kept its shape as a hole.
		std::vector<std::uint8_t> ownFree;
		const std::vector<std::uint8_t>& solid = withoutOwnObject(solidFor(layer), L, layer, ownFree);
		{   // a light close to a wall can sit in a cell that counts as wall (any wall pixel in it): start from the nearest
			// open cell up to 2 cells away instead (else there would be no fill at all), on the light's side of the walls
			auto openAt = [&](int x, int y) { return x >= 0 && y >= 0 && x < W && y < H && !solid[(size_t)y * W + x]; };
			const auto src = sources(layer);
			auto wallAt = [&](float x, float y) {
				const int px = (int)std::floor(x / C), py = (int)std::floor(y / C);
				if (px < 0 || py < 0 || px >= cw || py >= ch) return true;
				for (const ObstacleGrid::Count* d : src) if (d[(size_t)py * cw + px]) return true;
				return false;
			};
			// no wall between the light and the middle of cell (x, y) (one the light itself is in does not count)
			auto sees = [&](int x, int y) {
				const float dx = (f.arX + x + 0.5f) * cell - g.x, dy = (f.arY + y + 0.5f) * cell - g.y;
				const int n = (int)std::ceil(std::max(std::fabs(dx), std::fabs(dy)) * 2 / C);
				bool out = false;
				for (int i = 0; i <= n; ++i) {
					const bool w = wallAt(g.x + dx * i / std::max(1, n), g.y + dy * i / std::max(1, n));
					if (w && out) return false;
					if (!w) out = true;
				}
				return true;
			};
			if (!openAt(sx, sy)) {
				int best = 1 << 30, bx = sx, by = sy;
				for (int dy = -2; dy <= 2; ++dy)
					for (int dx = -2; dx <= 2; ++dx)
						if (openAt(sx + dx, sy + dy) && dx * dx + dy * dy < best && sees(sx + dx, sy + dy)) { best = dx * dx + dy * dy; bx = sx + dx; by = sy + dy; }
				sx = bx; sy = by;
			}
		}
		const bool sameGrid = R.cell == cell && R.gx0 == f.arX && R.gy0 == f.arY && R.w == W && R.h == H;
		const bool seedInside = R.isIn(f.arX + sx, f.arY + sy);
		if (!(sameGrid && R.wallsVer == wallsVersion_ && R.layer == layer && (seedInside || (R.cur.empty() && R.seedX == sx && R.seedY == sy)))) {
			// the open cells connected to (fx, fy) (grid cells); `closed`: walls it had before (frame pixels), as walls
			auto flood = [&](int fx, int fy, const std::vector<IRect>* closed = nullptr) {
				std::vector<std::uint8_t> fill((size_t)W * H, 0);
				std::vector<std::uint8_t> shut;             // (cells in `closed`)
				if (closed && !closed->empty()) {
					shut.assign((size_t)W * H, 0);
					for (const IRect& r : *closed) {
						const int x0 = std::max(0, (int)std::floor(r.l / cell) - f.arX), x1 = std::min(W, (int)std::ceil(r.r / cell) - f.arX);
						const int y0 = std::max(0, (int)std::floor(r.t / cell) - f.arY), y1 = std::min(H, (int)std::ceil(r.b / cell) - f.arY);
						for (int y = y0; y < y1; ++y) for (int x = x0; x < x1; ++x) shut[(size_t)y * W + x] = 1;
					}
				}
				auto blocked = [&](size_t i) { return solid[i] || (!shut.empty() && shut[i]); };
				if (fx < 0 || fy < 0 || fx >= W || fy >= H || blocked((size_t)fy * W + fx)) return fill;
				std::vector<int> q; q.reserve(4096);
				q.push_back(fy * W + fx); fill[(size_t)fy * W + fx] = 1;
				for (size_t h = 0; h < q.size(); ++h) {
					const int x = q[h] % W, y = q[h] / W;
					const int nx[4] = { x + 1, x - 1, x, x }, ny[4] = { y, y, y + 1, y - 1 };
					for (int k = 0; k < 4; ++k) {
						if (nx[k] < 0 || ny[k] < 0 || nx[k] >= W || ny[k] >= H) continue;
						const size_t i = (size_t)ny[k] * W + nx[k];
						if (fill[i] || blocked(i)) continue;
						fill[i] = 1; q.push_back(ny[k] * W + nx[k]);
					}
				}
				return fill;
			};
			auto refind = [&](AreaRegion::Part& p) {     // an area the light left, found again on this grid (if its point is on it)
				std::vector<std::uint8_t> pf = flood(p.sx - f.arX, p.sy - f.arY, &p.closed);
				if (std::find(pf.begin(), pf.end(), (std::uint8_t)1) == pf.end()) return;   // (off the grid: kept as it was)
				p.fill = std::move(pf); p.gx0 = f.arX; p.gy0 = f.arY; p.w0 = W; p.h0 = H;
				// The walls that went had lit edges: the fade starts from those (from dark, a black block stood where they
				// were until it faded in). As a wall is lit: by its distance to the open space.
				p.edges.clear();
				if (p.closed.empty() || f.arDepth <= 0) return;
				const int reach = (int)std::ceil(f.arDepth / cell) + 1;
				std::vector<int> rim;                         // the area's own cells next to one that is not (the nearest is one of them)
				int rx0 = W, ry0 = H, rx1 = 0, ry1 = 0;
				for (const IRect& r : p.closed) {
					rx0 = std::min(rx0, (int)std::floor(r.l / cell) - f.arX - reach); ry0 = std::min(ry0, (int)std::floor(r.t / cell) - f.arY - reach);
					rx1 = std::max(rx1, (int)std::ceil(r.r / cell) - f.arX + reach); ry1 = std::max(ry1, (int)std::ceil(r.b / cell) - f.arY + reach);
				}
				rx0 = std::max(rx0, 0); ry0 = std::max(ry0, 0); rx1 = std::min(rx1, W); ry1 = std::min(ry1, H);
				auto in = [&](int x, int y) { return x < 0 || y < 0 || x >= W || y >= H || p.fill[(size_t)y * W + x]; };
				for (int y = ry0; y < ry1; ++y)
					for (int x = rx0; x < rx1; ++x)
						if (p.fill[(size_t)y * W + x] && !(in(x - 1, y) && in(x + 1, y) && in(x, y - 1) && in(x, y + 1))) rim.push_back(y * W + x);
				if (rim.empty()) return;
				std::vector<float> far2((size_t)W * H, -1.0f);   // squared distance (cells) of the cells that were wall; -1: others
				for (const IRect& r : p.closed) {
					const int x0 = std::max(0, (int)std::floor(r.l / cell) - f.arX), x1 = std::min(W, (int)std::ceil(r.r / cell) - f.arX);
					const int y0 = std::max(0, (int)std::floor(r.t / cell) - f.arY), y1 = std::min(H, (int)std::ceil(r.b / cell) - f.arY);
					for (int y = y0; y < y1; ++y) for (int x = x0; x < x1; ++x) if (!p.fill[(size_t)y * W + x]) far2[(size_t)y * W + x] = 1e18f;
				}
				for (int i : rim) {
					const int cx = i % W, cy = i / W;
					for (int y = std::max(0, cy - reach); y <= std::min(H - 1, cy + reach); ++y)
						for (int x = std::max(0, cx - reach); x <= std::min(W - 1, cx + reach); ++x) {
							float& d = far2[(size_t)y * W + x];
							if (d < 0) continue;                // (from the middle of the cell to the edge of the open one)
							const float dx = std::max(0.0f, std::abs(cx - x) - 0.5f), dy = std::max(0.0f, std::abs(cy - y) - 0.5f);
							d = std::min(d, dx * dx + dy * dy);
						}
				}
				p.edges.assign((size_t)W * H, 0.0f);
				for (size_t i = 0; i < far2.size(); ++i) if (far2[i] >= 0) p.edges[i] = gpuDepthFade(std::sqrt(far2[i]) * cell, f.arDepth, f.arDepthFade);
			};
			// the walls of the light's layer that a change it counts as a door took away: the cells they were in (where that is
			// not known, the places that changed, open space in them included)
			auto wallsThatWent = [&]() {
				const auto it = openedCells.find(layer);
				if (it == openedCells.end()) return changes;
				std::vector<IRect> v;
				for (const IRect& o : it->second)
					for (const IRect& r : changes) if (o.l < r.r && r.l < o.r && o.t < r.b && r.t < o.b) { v.push_back(o); break; }
				return v;
			};
			for (auto& p : R.parts) refind(p);
			std::vector<std::uint8_t> fill = flood(sx, sy);
			// (no fill now (the light inside a wall, or just past the frame's edge): it keeps the area it was in, so coming out
			// is no new area; not once it is further away, as when it was moved elsewhere)
			const bool none = std::find(fill.begin(), fill.end(), (std::uint8_t)1) == fill.end();
			if (none && !R.cur.empty()) {
				bool close = false;
				for (int y = -3; y <= 3 && !close; ++y) for (int x = -3; x <= 3 && !close; ++x) close = R.isIn(f.arX + sx + x, f.arY + sy + y);
				if (!close) { R = AreaRegion(); full = changed = true; }
			}
			if (!none && (fill != R.cur || !sameGrid)) {
				bool overlap = false;                   // the same area as before (they share space)
				long grown = 0, lost = 0; int lostX = -1, lostY = -1;   // (space a wall change added or cut off, away from it)
				for (int y = 0; y < H; ++y)
					for (int x = 0; x < W; ++x) {
						const bool now = fill[(size_t)y * W + x] != 0, before = R.isIn(f.arX + x, f.arY + y);
						if (now && before) overlap = true;
						if (now == before) continue;
						grow(x, y, x + 1, y + 1);
						if (changes.empty() || nearChange(x, y)) continue;
						const int ax = f.arX + x, ay = f.arY + y;
						if (!(ax >= R.gx0 && ay >= R.gy0 && ax < R.gx0 + R.w && ay < R.gy0 + R.h)) continue;   // (only space known before)
						if (now) ++grown;
						else if (!solid[(size_t)y * W + x]) { ++lost; lostX = ax; lostY = ay; }
					}
				if (!sameGrid || R.cur.empty()) full = true;
				// The light entered another area (or it is new), or a wall change (a door) opened space to its area or
				// cut space off: everything fades from how lit it is now (as far as a fade had got) to the area it is in
				// now, every time. Anything else (space read, scrolled in, a caster moving) is part of its area as it is.
				const bool entered = R.cur.empty() || !overlap;
				const long enough = 8;
				const bool opened = !entered && grown > enough, shut = !entered && lost > enough;
				if ((entered || opened || shut) && L && L->areaFade > 0) {
					if (entered) ++areaFades_.entered; else if (opened) ++areaFades_.opened; else ++areaFades_.shut;
					const bool fading = R.fadeStart >= 0 && R.fadeDur > 0 && time_ < R.fadeStart + R.fadeDur;
					const float k = fading ? (float)std::max(0.0, (time_ - R.fadeStart) / R.fadeDur) : 1.0f;
					const float shown = fading ? R.curFrom + (1 - R.curFrom) * k : 1.0f;   // how lit its area is now
					std::vector<AreaRegion::Part> parts;
					if (fading) for (auto& p : R.parts) { p.w *= 1 - k; parts.push_back(std::move(p)); }
					float curStart = 0;                   // how lit the area it is in now starts (its own cells)
					if (entered && !R.cur.empty()) {      // the area it left: as lit as it is now
						AreaRegion::Part p; p.sx = R.cseedX; p.sy = R.cseedY; p.w = shown;
						p.fill = std::move(R.cur); p.gx0 = R.gx0; p.gy0 = R.gy0; p.w0 = R.w; p.h0 = R.h;
						refind(p); parts.push_back(std::move(p));
					} else if (opened) {                  // its area as it was before the door opened (the door as a wall): as lit as now
						AreaRegion::Part p; p.sx = R.cseedX; p.sy = R.cseedY; p.w = shown; p.closed = wallsThatWent();
						p.fill = R.cur; p.gx0 = R.gx0; p.gy0 = R.gy0; p.w0 = R.w; p.h0 = R.h;
						refind(p); parts.push_back(std::move(p));
					} else if (shut) {                    // the space cut off: as lit as now, fading out; the rest stays as it is
						AreaRegion::Part p; p.sx = lostX; p.sy = lostY; p.w = shown;
						p.fill = R.cur; p.gx0 = R.gx0; p.gy0 = R.gy0; p.w0 = R.w; p.h0 = R.h;
						refind(p); parts.push_back(std::move(p));
						curStart = shown;
					}
					// an area that is all of the one it is in now (turning back): how lit it was is where it starts
					R.curFrom = curStart;
					std::vector<AreaRegion::Part> others;
					for (auto& p : parts) {
						long in = 0, out = 0;
						for (int y = 0; y < H; ++y)
							for (int x = 0; x < W; ++x) if (fill[(size_t)y * W + x]) { if (p.isIn(f.arX + x, f.arY + y)) ++in; else ++out; }
						const bool same = in > 0 && out == 0;
						if (same) R.curFrom += p.w;
						else if (p.w > 0.004f) {
							bool merged = false;              // (the very same space twice: one, as lit as both; a part of an
							                                   // area, such as the room before a door opened, stays its own)
							for (auto& q : others)
								if (q.gx0 == p.gx0 && q.gy0 == p.gy0 && q.w0 == p.w0 && q.h0 == p.h0 && q.fill == p.fill) { q.w = std::min(1.0f, q.w + p.w); merged = true; break; }
							if (!merged) others.push_back(std::move(p));
						}
					}
					R.curFrom = std::min(1.0f, R.curFrom);
					if (others.size() > 8) {              // (keep the 8 most lit)
						std::sort(others.begin(), others.end(), [](const AreaRegion::Part& a, const AreaRegion::Part& b) { return a.w > b.w; });
						others.resize(8);
					}
					R.parts = std::move(others);
					R.fadeStart = time_; R.fadeDur = L->areaFade; full = true;
				}
				R.cur = std::move(fill); changed = true;
				R.cseedX = f.arX + sx; R.cseedY = f.arY + sy;
				R.gx0 = f.arX; R.gy0 = f.arY; R.w = W; R.h = H; R.cell = cell;   // (the grid of cur: only with it)
			} else if (!none) { R.gx0 = f.arX; R.gy0 = f.arY; R.w = W; R.h = H; R.cell = cell; }   // the same fill (none: cur kept on its own grid)
			R.wallsVer = wallsVersion_; R.layer = layer;
		}
		R.seedX = sx; R.seedY = sy;
		keep[g.id] = std::move(R);
	}
	if (keep.size() != regions_.size()) { changed = true; full = true; }
	regions_.swap(keep);
	for (auto& kv : casters_) kv.second.moves.clear();   // (seen: the changes they were part of are used up)
	const bool wallsMoved = bx1 > bx0 && by1 > by0;
	auto finish = [&]() {
		f.arRegion = regionCache_; f.arRegionVersion = arRegionVersion_;
		f.arRegionFrom = regionFrom_; f.arRegionTime = regionTime_;
		f.arNow = (float)time_; f.arFading = time_ < fadeUntil_;
	};
	if (!changed && !wallsMoved && regionCache_ && regionKey_ == key && params == regionParams_ && !solidCache_.empty()) { finish(); return; }   // the same fill
	if (params != regionParams_ || !regionCache_ || !(regionKey_ == key)) full = true;
	if (!full && !(bx1 > bx0 && by1 > by0)) { finish(); return; }
	// compose, per cell: the light it ends at (rgb = the areas, colour x strength; a = 0 wall (any layer), 1 open, 255
	// inside an area that hides the light outside it), what it fades from (the areas the lights were in before) and
	// when (the fading light's start, 1 / seconds; 0 0 = not fading). (all of it, or only the changed box on a copy)
	const std::vector<std::uint8_t>& any = solidFor(-2);
	if (full) { bx0 = 0; by0 = 0; bx1 = W; by1 = H; }
	const bool copy = !full && regionFrom_ && regionTime_;
	auto out = copy ? std::make_shared<std::vector<float>>(*regionCache_) : std::make_shared<std::vector<float>>((size_t)W * H * 4, 0.0f);
	auto from = copy ? std::make_shared<std::vector<float>>(*regionFrom_) : std::make_shared<std::vector<float>>((size_t)W * H * 4, 0.0f);
	auto when = copy ? std::make_shared<std::vector<float>>(*regionTime_) : std::make_shared<std::vector<float>>((size_t)W * H * 2, 0.0f);
	if (!copy) { bx0 = 0; by0 = 0; bx1 = W; by1 = H; }
	struct Lit { const AreaRegion* R; float r, g, b; bool hide; };
	std::vector<Lit> lit;
	fadeUntil_ = -1e9;
	for (const GpuLight& g : f.lights) {
		if (g.area <= 0) continue;
		auto it = regions_.find(g.id);
		if (it == regions_.end()) continue;
		AreaRegion& R = it->second;
		if (R.fadeStart >= 0 && time_ >= R.fadeStart + R.fadeDur) { R.parts.clear(); R.curFrom = 1; R.fadeStart = -1; }   // over
		if (R.fadeStart >= 0) fadeUntil_ = std::max(fadeUntil_, R.fadeStart + R.fadeDur);
		const float k = g.area * std::min(1.0f, g.brightness);
		lit.push_back({ &R, ((g.color >> 16) & 0xFF) / 255.0f * k, ((g.color >> 8) & 0xFF) / 255.0f * k, (g.color & 0xFF) / 255.0f * k, g.areaHide });
	}
	for (int y = by0; y < by1; ++y)
		for (int x = bx0; x < bx1; ++x) {
			const size_t i = (size_t)y * W + x;
			float* o = &(*out)[i * 4]; float* p = &(*from)[i * 4]; float* w = &(*when)[i * 2];
			const bool wall = any[i] != 0;
			float to3 = wall ? 0.0f : 1.0f, from3 = to3;
			o[0] = o[1] = o[2] = 0; p[0] = p[1] = p[2] = 0; w[0] = w[1] = 0;
			const int ax = f.arX + x, ay = f.arY + y;
			for (const Lit& l : lit) {
				const bool inN = l.R->isIn(ax, ay), fading = l.R->fadeStart >= 0;
				float wFrom = inN ? 1.0f : 0.0f;            // how lit it was when the fade started
				float inFrom = wFrom;                        // and how far inside the fill (a wall's lit edge: all of it)
				if (fading) {
					wFrom = inFrom = inN ? l.R->curFrom : 0.0f;
					for (const auto& pt : l.R->parts) {
						const float in = pt.isIn(ax, ay) ? 1.0f : pt.edgeAt(ax, ay);
						wFrom += pt.w * in; if (in > 0) inFrom += pt.w;
					}
					wFrom = std::min(1.0f, wFrom); inFrom = std::min(1.0f, inFrom);
				}
				if (inN) { o[0] += l.r; o[1] += l.g; o[2] += l.b; if (l.hide && !wall) to3 = 255; }
				if (wFrom > 0) { p[0] += l.r * wFrom; p[1] += l.g * wFrom; p[2] += l.b * wFrom; if (l.hide && !wall) from3 = std::max(from3, 1 + 254 * inFrom); }
				if (fading && std::fabs(wFrom - (inN ? 1.0f : 0.0f)) > 0.001f && (float)l.R->fadeStart >= w[0]) { w[0] = (float)l.R->fadeStart; w[1] = 1.0f / l.R->fadeDur; }
			}
			for (int m = 0; m < 3; ++m) { o[m] = std::min(1.0f, o[m]); p[m] = std::min(1.0f, p[m]); }
			o[3] = to3; p[3] = from3;
		}
	regionCache_ = out; regionFrom_ = from; regionTime_ = when; regionParams_ = params; regionKey_ = key;
	++arRegionVersion_;
	finish();
	if (full) f.arBoxW = -1; else { f.arBoxX = bx0; f.arBoxY = by0; f.arBoxW = bx1 - bx0; f.arBoxH = by1 - by0; }
}

Engine::Memory Engine::memory() const {
	Memory m;
	m.wallGrids = grid_.bytes(); m.wallLayers = grid_.layerCount();
	for (const auto& kv : caches_) {
		const Cache& c = kv.second;
		m.lightCaches += (c.hits.capacity() + c.shortHits.capacity()) * sizeof(float);
	}
	return m;
}

void Engine::setTintEnabled(bool on) {
	if (on != tintEnabled_) { tintEnabled_ = on; dirty_ = true; }
}

void Engine::setMaxRays(int n) {
	n = std::max(32, std::min(kGpuMaxRays, n));
	if (n == s_.maxRays) return;
	s_.maxRays = n;
	for (auto& kv : caches_) kv.second.valid = false;
	dirty_ = true;
}

void Engine::setPixelSize(int d) {
	d = std::max(1, std::min(16, d));
	if (ditherSteps_ > 0) plainDivisor_ = d;     // (dithering draws one lightmap pixel per dot: used once it is off)
	else setDivisor(d);
}

void Engine::setDivisor(int d) {
	if (d == s_.divisor) return;
	s_.divisor = d;
	caches_.clear();
	gw_ = gh_ = 0;           // forces the lightmap window to be rebuilt on next render
	dirty_ = true;
}

void Engine::setDithering(int steps, int pattern) {
	steps = std::max(0, std::min(kMaxDitherSteps, steps)); pattern = std::max(1, std::min(16, pattern));
	if (steps > 0 && ditherSteps_ == 0) plainDivisor_ = s_.divisor;
	if (steps > 0) { ditherPattern_ = pattern; setDivisor(pattern); }
	else if (ditherSteps_ > 0) setDivisor(plainDivisor_);
	if (steps != ditherSteps_) { ditherSteps_ = steps; dirty_ = true; }
}

// ---- heights
void Engine::setObjectHeight(long obj, float px) {
	px = std::max(0.0f, std::min((float)kMaxHeight, px));
	if (px > 0) objectHeights_[obj] = px; else objectHeights_.erase(obj);
	auto it = casters_.find(obj);
	if (it != casters_.end() && it->second.has && it->second.gridLayer != gridLayerFor(it->second, obj)) unstamp(it->second);   // stamped again at the next update
}
void Engine::dropObjectHeights(const std::function<bool(long)>& exists) {
	for (auto it = objectHeights_.begin(); it != objectHeights_.end();) if (exists(it->first)) ++it; else it = objectHeights_.erase(it);
}
float Engine::objectHeight(long obj) const { auto it = objectHeights_.find(obj); return it == objectHeights_.end() ? 0.0f : it->second; }
int Engine::heightLayer(int layer, long obj) const {
	auto it = objectHeights_.find(obj);
	return it == objectHeights_.end() || layer < 0 ? layer : shortLayerId(layer, std::max(1, (int)std::lround(it->second)));
}
int Engine::gridLayerFor(const Caster& c, long obj) const {
	auto it = objectHeights_.find(obj);
	if (it == objectHeights_.end() || c.layer == kBackdropLayer) return c.layer;
	return shortLayerId(c.layer, std::max(1, (int)std::lround(it->second)));
}
void Engine::setBackdropHeight(float px) {
	px = std::max(0.0f, std::min((float)kMaxHeight, std::round(px)));
	if (px == backdropHeight_) return;
	backdropHeight_ = px;
	for (auto& kv : caches_) kv.second.valid = false;
	dirty_ = true;
}
float Engine::shortMax() const {   // the tallest short caster or short backdrop (0: none)
	float m = backdropHeight_ > 0 ? (float)backdropHeight_ : 0.0f;
	if (grid_.hasLayerFrom(kShortLayerBase))
		for (int id : grid_.layerIds()) if (isShortLayer(id)) m = std::max(m, (float)shortLayerHeight(id));
	return m;
}

bool Engine::heightsUsed() const {
	if (backdropHeight_ > 0) return true;
	return grid_.hasLayerFrom(kShortLayerBase);
}

void Engine::setBackdropTarget(int layer) {
	layer = layer < 0 ? -1 : layer;
	if (layer == backdropTarget_) return;
	backdropTarget_ = layer;
	for (auto& kv : caches_) kv.second.valid = false;
	dirty_ = true;
}

void Engine::resizeFrame(int w, int h, int cell) {
	if (cell > 0) s_.cell = cell;
	grid_.reset(w, h, cell);
	++wallsVersion_;
	solidCache_.clear(); areaDirty_.clear(); areaChanged_.clear();
	for (auto& r : rects_) grid_.addRect(r.first, r.second);   // user rectangles survive a frame resize
	for (auto& kv : casters_) { kv.second.has = false; kv.second.usesCells = false; kv.second.cells.clear(); }
	shortUsers_.clear();
	for (auto& kv : caches_) kv.second.valid = false;
	gpuMaskStale_ = true;
	dirty_ = true;
}

void Engine::addObstacle(int layer, const IRect& r) {
	if (r.empty()) return;
	// the same rectangle again (an add action in an event that runs every frame): already there; else the list grew
	// every frame for as long as the game ran
	for (const auto& x : rects_) if (x.first == layer && x.second == r) return;
	grid_.addRect(layer, r);
	rects_.push_back({ layer, r });
}

bool Engine::removeObstacleAnyLayer(const IRect& r) {
	for (auto& x : rects_) if (x.second == r) return removeObstacle(x.first, r);
	return false;
}

bool Engine::removeObstacle(int layer, const IRect& r) {
	for (auto it = rects_.begin(); it != rects_.end(); ++it)
		if (it->first == layer && it->second == r) { grid_.removeRect(layer, r); rects_.erase(it); return true; }
	return false;
}

// Rectangles are taken out one by one (the grid counts overlaps), so object shadows on the same layer stay.
void Engine::clearObstacles(int layer) {
	for (auto it = rects_.begin(); it != rects_.end();)
		if (it->first == layer) { grid_.removeRect(layer, it->second); it = rects_.erase(it); } else ++it;
}

void Engine::clearAllObstacles() {
	for (auto& r : rects_) grid_.removeRect(r.first, r.second);
	rects_.clear();
}

void Engine::setCasterLayer(long obj, int layer) {
	auto it = casters_.find(obj);
	if (it == casters_.end() || it->second.layer == layer) return;
	unstamp(it->second);
	it->second.layer = layer;                    // stamped on the new layer at the next updateCasters
}

void Engine::clearCasters() {
	for (auto& kv : casters_) unstamp(kv.second);
	casters_.clear();
}

// (an area light tells its own object's moves from wall changes such as doors: see fillAreaRegions)
static void noteMove(std::vector<IRect>& moves, const IRect& r) {
	if (moves.size() >= 16) moves.erase(moves.begin());
	moves.push_back(r);
}

void Engine::unstamp(Caster& c) {
	if (!c.has) return;
	noteMove(c.moves, c.rect);
	if (c.usesCells) grid_.removeCells(c.gridLayer, c.cells, c.rect);
	else grid_.removeRect(c.gridLayer, c.rect);
	if (isShortLayer(c.gridLayer)) {
		auto it = shortUsers_.find(c.gridLayer);
		if (it != shortUsers_.end() && --it->second <= 0) { shortUsers_.erase(it); grid_.dropLayer(c.gridLayer); }
	}
	c.has = false; c.usesCells = false; c.cells.clear(); c.mask.reset();
}

// Marks the grid cells that the caster covers. With a mask a cell is solid when any of 3x3 sample points inside it
// (and inside the caster's rectangle) hits an opaque pixel; without one the whole rectangle is solid.
void Engine::stamp(Caster& c, const CasterInfo& ci, long obj) {
	c.rect = ci.rect; c.key = ci.shapeKey; c.has = true; c.mask = ci.mask;
	c.gridLayer = gridLayerFor(c, obj);
	if (isShortLayer(c.gridLayer)) ++shortUsers_[c.gridLayer];
	noteMove(c.moves, c.rect);
	const int w = ci.rect.r - ci.rect.l, h = ci.rect.b - ci.rect.t;
	if (!ci.mask || ci.mask->w <= 0 || ci.mask->h <= 0 || w <= 0 || h <= 0) {
		c.usesCells = false;
		grid_.addRect(c.gridLayer, ci.rect);
		return;
	}
	c.usesCells = true;
	const int C = grid_.cell();
	const int cx0 = std::max(0, floorDiv(ci.rect.l, C)), cx1 = std::min(grid_.cellsWide(), ceilDiv(ci.rect.r, C));
	const int cy0 = std::max(0, floorDiv(ci.rect.t, C)), cy1 = std::min(grid_.cellsHigh(), ceilDiv(ci.rect.b, C));
	const PixelMask& m = *ci.mask;
	for (int cy = cy0; cy < cy1; ++cy)
		for (int cx = cx0; cx < cx1; ++cx) {
			const int x0 = std::max(ci.rect.l, cx * C), x1 = std::min(ci.rect.r, (cx + 1) * C);
			const int y0 = std::max(ci.rect.t, cy * C), y1 = std::min(ci.rect.b, (cy + 1) * C);
			if (x1 <= x0 || y1 <= y0) continue;
			// Solid when at least half the sampled pixels are opaque (every pixel of a small cell, else a 3 x 3 grid), so the
			// solid cells follow the shape instead of sticking out up to a cell beyond it.
			const int nx = std::min(3, x1 - x0), ny = std::min(3, y1 - y0);
			int hits = 0;
			for (int sy = 0; sy < ny; ++sy) {
				const int wy = ny == 1 ? y0 : y0 + ((y1 - y0 - 1) * sy) / (ny - 1);
				const int my = (int)(((std::int64_t)(wy - ci.rect.t) * m.h) / h);
				for (int sx = 0; sx < nx; ++sx) {
					const int wx = nx == 1 ? x0 : x0 + ((x1 - x0 - 1) * sx) / (nx - 1);
					const int mx = (int)(((std::int64_t)(wx - ci.rect.l) * m.w) / w);
					if (m.at(mx, my)) ++hits;
				}
			}
			const bool hit = hits * 2 >= nx * ny;
			if (hit) c.cells.push_back({ cx, cy });
		}
	grid_.addCells(c.gridLayer, c.cells, ci.rect);
}

void Engine::addCaster(long obj, int layer) {
	auto it = casters_.find(obj);
	if (it != casters_.end()) {
		unstamp(it->second);
		it->second = Caster(); it->second.layer = layer;
	} else { Caster nc; nc.layer = layer; casters_[obj] = nc; }
}

void Engine::removeCaster(long obj) {
	auto it = casters_.find(obj);
	if (it == casters_.end()) return;
	unstamp(it->second);
	casters_.erase(it);
}

void Engine::updateCasters(const ShapeResolver& resolve) {
	for (auto it = casters_.begin(); it != casters_.end();) {
		Caster& c = it->second;
		CasterInfo ci;
		if (!resolve(it->first, ci)) {             // the object is gone
			unstamp(c);
			objectHeights_.erase(it->first);
			it = casters_.erase(it);
			++movesVersion_;
			continue;
		}
		if (!c.has || !(ci.rect == c.rect) || ci.shapeKey != c.key) {
			unstamp(c);
			stamp(c, ci, it->first);
			++movesVersion_;
		}
		++it;
	}
}

void Engine::updateCastersRects(const RectResolver& resolve) {
	updateCasters([&](long obj, CasterInfo& ci) { return resolve(obj, ci.rect); });
}

// ---- light amount at a point (Engine::lightLevel)
// A wall at (x, y) for light L (its Lumen layer, and backdrops when they block it) or, without L, of any layer; the ignored
// caster's own cells left out (its share of a cell's count).
bool Engine::levelSolidAt(float x, float y, const Light* L, const Caster* ignore) const {
	const int C = grid_.cell(), cw = grid_.cellsWide(), ch = grid_.cellsHigh();
	const int cx = (int)std::floor(x / C), cy = (int)std::floor(y / C);
	if (cx < 0 || cy < 0 || cx >= cw || cy >= ch) return false;
	const size_t i = (size_t)cy * cw + cx;
	for (int id : grid_.layerIds()) {
		if (L && id != L->layer && !(id == kBackdropLayer && backdropAffects(L->layer))) continue;
		const ObstacleGrid::Count* d = grid_.layerData(id);
		if (!d || !d[i]) continue;
		int n = d[i];
		if (ignore && id == ignore->gridLayer && ignore->has) {
			if (ignore->usesCells) { for (const auto& c : ignore->cells) if (c.first == cx && c.second == cy) { --n; break; } }
			else if (cx >= floorDiv(ignore->rect.l, C) && cx < ceilDiv(ignore->rect.r, C) && cy >= floorDiv(ignore->rect.t, C) && cy < ceilDiv(ignore->rect.b, C)) --n;
		}
		if (n > 0) return true;
	}
	return false;
}

// Distance from light L to the first wall along (dx, dy) (unit), and the short shadow before it (see walkRay), the
// ignored caster's own cells left out.
RayHit Engine::levelRay(const Light& L, float dx, float dy, float maxDist, const Caster* ignore) const {
	const RayGrids g = rayGrids(L);
	if (!ignore || !ignore->has) return castRay(g, L, dx, dy, maxDist, ownObjectCells(L));
	// the ignored caster's grid layer, and whether it covers cell (x, y)
	const ObstacleGrid::Count* own = grid_.layerData(ignore->gridLayer);
	const int ic = grid_.cell();
	const IRect& ir = ignore->rect;
	auto covers = [&](int x, int y) {
		if (ignore->usesCells) { for (const auto& c : ignore->cells) if (c.first == x && c.second == y) return true; return false; }
		return x >= floorDiv(ir.l, ic) && x < ceilDiv(ir.r, ic) && y >= floorDiv(ir.t, ic) && y < ceilDiv(ir.b, ic);
	};
	auto cell = [&](int x, int y, float& h) {
		if (x < 0 || y < 0 || x >= g.cw || y >= g.ch) return (int)kRayOpen;
		const size_t i = (size_t)y * g.cw + x;
		if (!own || own[i] != 1 || !covers(x, y)) return g.cell(x, y, h);
		// the caster alone in this cell of its layer: the cell as if that layer were clear
		RayGrids w = g;
		if (w.a == own) w.a = nullptr;
		if (w.b == own) w.b = nullptr;
		for (auto& s : w.shorts) if (s.first == own) s.first = nullptr;
		return w.cell(x, y, h);
	};
	return walkRay(cell, (float)ic, L.x, L.y, dx, dy, maxDist, ownObjectCells(L), L.height, CellBox{ 0, 0, g.cw, g.ch });
}

float Engine::lightLevel(float x, float y, int onlyLight, long ignoreCaster) const {
	levelAsked_ = true;
	if (!std::isfinite(x) || !std::isfinite(y)) return 0;   // (no such place)
	x = std::max(-kMaxCoord, std::min(kMaxCoord, x)); y = std::max(-kMaxCoord, std::min(kMaxCoord, y));
	const float C = (float)grid_.cell(), soft = C * 0.5f;
	const Caster* ignore = nullptr;
	if (ignoreCaster) { auto it = casters_.find(ignoreCaster); if (it != casters_.end()) ignore = &it->second; }
	auto inWall = [&](float px, float py) { return levelSolidAt(px, py, nullptr, ignore); };
	// (the smoothing of the walls' depth map is left out here: a small difference, and slow to work out for one point)
	auto fromOpen = [&](float ax, float ay, float depth, float fade, const std::function<void(float, float, float)>& at) {   // gpuFromOpenSpace at a wall point
		const int k = std::max(1, (int)std::ceil(depth / (24.0f * C)));   // (deep: coarser cells, not a longer search)
		const float cs = C * k;
		auto solid = [&](int cx, int cy) {
			for (int j = cy * k; j < (cy + 1) * k; ++j)
				for (int i = cx * k; i < (cx + 1) * k; ++i)
					if (i < 0 || j < 0 || i >= grid_.cellsWide() || j >= grid_.cellsHigh() || inWall((i + 0.5f) * C, (j + 0.5f) * C)) return true;
			return false;
		};
		const int steps = (int)std::ceil(depth / cs), cx = (int)std::floor(ax / cs), cy = (int)std::floor(ay / cs);
		auto near4 = [&](int q, int& dx, int& dy) { return gpuNearestOpen(solid, cx, cy, (q & 1) ? -1 : 1, (q & 2) ? -1 : 1, steps, dx, dy); };
		gpuFromOpenSpace(cs, ax, ay, depth, fade, -1, near4, at);
	};
	auto deepest = [&](float depth, float fade, const std::function<float(float, float)>& at) {   // inside a wall: from open space within depth
		if (!inWall(x, y)) return at(x, y);
		float v = 0;
		fromOpen(x, y, depth, fade, [&](float px, float py, float k) { v = std::max(v, at(px, py) * k); });
		return v;
	};
	auto walls = [this](GpuFrame& f) {               // (the grids' samples look at the walls round the point)
		f.cell = (float)grid_.cell(); f.maskX = f.maskY = 0; f.maskW = grid_.cellsWide(); f.maskH = grid_.cellsHigh();
		f.fillMask = [this](int cx, int cy, int w, int h, std::uint16_t* out) { fillGpuMask(cx, cy, w, h, out); };
	};
	GpuFrame q = levelArea_; q.arNow = (float)time_; walls(q);
	// an area light that hides the light outside its fill (see gpuReferenceShade): in a wall each light by itself
	const bool hide = q.arHide && q.arRegion && !q.arRegion->empty(), wall = inWall(x, y), hideInWall = hide && wall;
	float cover = 1;
	if (hideInWall) cover = std::max(gpuRegionCover(q, x, y), deepest(q.arDepth, 0, [&](float px, float py) { return gpuRegionCover(q, px, py); }));
	auto shown = [&](float px, float py) { return hideInWall ? gpuRegionCover(q, px, py) : 1.0f; };
	auto ownCell = [&](const Light& L) {             // on the light's own object (which a backdrop may still cover)
		const int cx = (int)std::floor(x / C), cy = (int)std::floor(y / C);
		const ObstacleGrid::Count* b = backdropAffects(L.layer) ? grid_.layerData(kBackdropLayer) : nullptr;
		return ownObjectCells(L).in(cx, cy) && !(b && b[(size_t)cy * grid_.cellsWide() + cx]);
	};
	float lit = 0;
	for (const auto& kv : lights_) {
		const Light& L = kv.second;
		if (!L.enabled || (onlyLight >= 0 && kv.first != onlyLight) || (L.shadows && lightCovered(L))) continue;
		const float dx = x - L.x, dy = y - L.y, dist = std::sqrt(dx * dx + dy * dy);
		if (dist >= L.radius) continue;
		const ShapeParams sp = makeShapeParams(L.shape, L.radius, L.sx, L.sy, L.rotation, L.softness, L.falloff);
		ImageLayerState lay[kLightImageSlots]; imageLayers(L, (float)s_.divisor, lay);
		float erg[3], on;
		const float shape = L.shape == SHAPE_EMISSIVE ? emissiveFactor(sp, lay[0], dx, dy, erg, on) : lightShapeFactor(sp, dx, dy, dist);
		if (shape <= 0) continue;
		// shadow: rays from the light towards the point (as the ray table, without its spacing), the same edge tolerances
		const float maxDist = L.radius + C + L.edge;
		const float tolEmpty = soft, tolSolid = std::max(soft, L.edge);
		const bool inside = levelSolidAt(x, y, &L, ignore);
		const float tol = inside ? tolSolid : tolEmpty, fade = inside ? std::min(L.edge, L.edgeFade) : 0.0f;
		auto ray = [&](float ang) { return levelRay(L, std::cos(ang), std::sin(ang), maxDist, ignore).full; };
		const float ang = std::atan2(dy, dx);
		float vis;
		const float shadowSoft = std::round(std::min(255.0f, std::max(0.0f, L.shadowSoftness)));
		const bool rimOnly = L.wallsOnly && inside && !ownCell(L);
		if (rimOnly) {                                // (as gpuReferenceShade)
			const float fw = grid_.cellsWide() * C, fh = grid_.cellsHigh() * C;
			auto solid = [&](float ax, float ay) { return inWall(std::max(0.0f, std::min(fw - 1, ax)), std::max(0.0f, std::min(fh - 1, ay))); };
			vis = gpuEdgeRim([&](float ax, float ay, float f, const auto& at) { fromOpen(ax, ay, L.edge, f, at); },
				[&](float ax, float ay, float px, float py) { return shown(px, py) * gpuEdgeLit(solid, C, ax, ay, px, py, L.x, L.y); }, x, y, L.edge, std::min(L.edge, L.edgeFade));
		} else if (!L.shadows) vis = 1;
		else if (shadowSoft > 0) {                    // soft shadow: as gpuLightValue, rays across the penumbra
			const float W = std::min(0.6f, 2 * shadowSoft / std::max(dist, 1.0f));
			float hb = kInf;
			for (int t = -3; t <= 3; ++t) { const float h = ray(ang + t / 3.0f * W); if (h < dist && h < hb) hb = h; }
			vis = 1;
			if (hb < kInf) {
				const float pen = std::min(W, shadowSoft * (dist - hb) / (std::max(hb, C) * dist));
				float sum = 0;
				for (int t = 0; t < 8; ++t) {
					const float o = (t + 0.5f) / 8 * 2 - 1;
					sum += gpuRayEnd(ray(ang + o * pen) + tol - dist, soft, fade);
				}
				vis = sum / 8;
			}
		} else vis = gpuRayEnd(ray(ang) + tol - dist, soft, fade);
		if (vis > 0 && L.height > 0 && L.shadows) {                // a short shadow (heights)
			float ph = 0;                             // on top of a short object (the one measured): shortTopVis
			const RayGrids g = rayGrids(L);
			const int kind = g.cell((int)std::floor(x / C), (int)std::floor(y / C), ph);
			if ((kind == kRayShortObject || kind == kRayShortWall) && L.height > ph)
				vis *= shortTopVis([&](int cx, int cy, float& h) { return g.cell(cx, cy, h); }, C, x, y, L.x, L.y, L.height, ph, shortMax(), soft, ownObjectCells(L));
			else {
				const RayHit r = levelRay(L, dx / std::max(dist, 1e-6f), dy / std::max(dist, 1e-6f), maxDist, ignore);
				for (int q = 0; q < kShortShadows; ++q) vis *= shortShadowVis(r.shortExit[q], r.shortEnd[q], dist, soft);
			}
		}
		if (vis <= 0) continue;
		float prgb[3];
		const float img = lightImageFactor(sp, lay, dx, dy, prgb);
		float v = std::min(1.0f, std::max(0.0f, L.brightness * shape * vis * img));
		if (hideInWall && L.shadows && v > 0) {      // (as gpuLightCover)
			float ex, ey;
			gpuWallEntry(L.x, L.y, x, y, dist, ray(ang), C, ex, ey);
			v *= gpuRegionCover(q, ex, ey, lightInFill(q, L));
		} else if (hideInWall && !rimOnly) v *= cover;
		lit += v;
	}
	if (onlyLight < 0) {
		// area lights' fill and light spill (as the shader's fillAt), then bounced light
		const bool region = q.arRegion && !q.arRegion->empty() && q.arW > 0;
		const bool spill = !spillCopy_.data.empty();
		if (region || spill) {
			GpuFrame sf; sf.arX = spillCopy_.x; sf.arY = spillCopy_.y; sf.arW = spillCopy_.w; sf.arH = spillCopy_.h; sf.arCell = spillCopy_.cell; sf.arFade = spillCopy_.fade; walls(sf);
			lit += deepest(q.arDepth, q.arDepthFade, [&](float px, float py) {
				float c[3];
				const float v1 = spill ? gpuAreaValue(sf, spillCopy_.data, px, py, c) : 0.0f, v2 = region ? gpuRegionValue(q, px, py, c) : 0.0f;
				return std::min(1.0f, v1 + v2) * shown(px, py);
			});
		}
		if (!giCopy_.data.empty() && giCopy_.strength > 0) {
			GpuFrame gf; gf.giX = giCopy_.x; gf.giY = giCopy_.y; gf.giW = giCopy_.w; gf.giH = giCopy_.h; gf.giCell = giCopy_.cell; walls(gf);
			lit += deepest(giCopy_.depth, giCopy_.depthFade, [&](float px, float py) {
				float s4[4]; gpuGiSample(gf, giCopy_.data, px, py, s4);
				return s4[3] > 0 ? std::min(1.0f, giCopy_.strength * s4[3]) * shown(px, py) : 0.0f;
			});
		}
	}
	if (hide && !wall) lit *= gpuRegionCover(q, x, y);
	return std::min(1.0f, (onlyLight < 0 ? ambient_ : 0.0f) + lit);
}

float Engine::lightInFill(const GpuFrame& f, const Light& L) const {
	if (L.area > 0 && L.areaHide) return 1;
	const OwnCells o = ownObjectCells(L);
	if (!o.any()) return gpuRegionCover(f, L.x, L.y);
	// on an object that casts shadows: the open space at its sides (its cells count as walls)
	const float C = (float)grid_.cell(), l = o.x0 * C - 1, r = o.x1 * C + 1, t = o.y0 * C - 1, b = o.y1 * C + 1;
	const float at[4][2] = { { l, (t + b) / 2 }, { r, (t + b) / 2 }, { (l + r) / 2, t }, { (l + r) / 2, b } };
	float v = 0;
	for (const auto& p : at) if (!gpuInAnyWall(f, p[0], p[1])) v = std::max(v, gpuRegionCover(f, p[0], p[1]));
	return v;
}

OwnCells Engine::ownObjectCells(const Light& L) const {
	// Only the object it is attached to: a light placed by events inside some object is covered by it (lightCovered).
	OwnCells o;
	if (!L.attachedObj) return o;
	const auto it = casters_.find(L.attachedObj);
	if (it == casters_.end() || !it->second.has || it->second.layer != L.layer) return o;
	const int C = grid_.cell();
	const int lx = (int)std::floor(L.x / C), ly = (int)std::floor(L.y / C);
	const IRect& r = it->second.rect;
	o.x0 = std::max(floorDiv(r.l, C), lx - 127); o.y0 = std::max(floorDiv(r.t, C), ly - 127);
	o.x1 = std::min(ceilDiv(r.r, C), lx + 127); o.y1 = std::min(ceilDiv(r.b, C), ly + 127);
	if (!o.any()) o = OwnCells{};
	return o;
}

bool Engine::lightCovered(const Light& L) const {
	const int C = grid_.cell(), cw = grid_.cellsWide(), ch = grid_.cellsHigh();
	const int lx = (int)std::floor(L.x / C), ly = (int)std::floor(L.y / C);
	if (lx < 0 || ly < 0 || lx >= cw || ly >= ch) return false;
	// a wall: its cell and the four next to it (a short backdrop only covers a light no higher than it)
	if (backdropAffects(L.layer) && (backdropHeight_ <= 0 || L.height <= 0 || L.height <= backdropHeight_)) {
		if (const ObstacleGrid::Count* b = grid_.layerData(kBackdropLayer)) {
			auto wall = [&](int x, int y) { return x < 0 || y < 0 || x >= cw || y >= ch || b[(size_t)y * cw + x] != 0; };
			if (wall(lx, ly) && wall(lx - 1, ly) && wall(lx + 1, ly) && wall(lx, ly - 1) && wall(lx, ly + 1)) return true;
		}
	}
	// an object: looked for only when a cell of its layer around it is solid (a light in open space: a few looks)
	if (!heightsUsed()) {
		const ObstacleGrid::Count* a = grid_.layerData(L.layer);
		if (!a) return false;
		bool near = false;
		for (int y = std::max(0, ly - 1); y <= std::min(ch - 1, ly + 1) && !near; ++y)
			for (int x = std::max(0, lx - 1); x <= std::min(cw - 1, lx + 1); ++x)
				if (a[(size_t)y * cw + x]) { near = true; break; }
		if (!near) return false;
	}
	for (const auto& kv : casters_) {
		const Caster& c = kv.second;
		if (kv.first == L.attachedObj || c.layer != L.layer || !c.covers(L.x, L.y)) continue;
		const int h = isShortLayer(c.gridLayer) ? shortLayerHeight(c.gridLayer) : 0;   // 0: full height
		if (h <= 0 || L.height <= 0 || L.height <= h) return true;   // (a lower one: the light shines over it)
	}
	for (const auto& r : rects_)   // obstacles added as rectangles
		if (r.first == L.layer && L.x >= r.second.l && L.x < r.second.r && L.y >= r.second.t && L.y < r.second.b) return true;
	return false;
}

Engine::RayGrids Engine::rayGrids(const Light& L) const {
	RayGrids g;
	g.cw = grid_.cellsWide(); g.ch = grid_.cellsHigh();
	g.a = grid_.layerData(L.layer);
	if (backdropAffects(L.layer)) { g.b = grid_.layerData(kBackdropLayer); g.backdropHeight = backdropHeight_; }
	if (grid_.hasLayerFrom(kShortLayerBase))
		for (int id : grid_.layerIds())
			if (isShortLayer(id) && baseLayerOf(id) == L.layer) g.shorts.push_back({ grid_.layerData(id), (float)shortLayerHeight(id) });
	return g;
}

int Engine::RayGrids::cell(int x, int y, float& h) const {
	if (x < 0 || y < 0 || x >= cw || y >= ch) return kRayOpen;
	const size_t i = (size_t)y * cw + x;
	const bool obj = a && a[i];
	if (b && b[i]) {
		if (backdropHeight <= 0) return kRayWall;
		if (!obj) { h = backdropHeight; return kRayShortWall; }
	}
	if (obj) return kRayObject;
	int k = kRayOpen;
	for (const auto& s : shorts) if (s.first && s.first[i] && s.second > h) { h = s.second; k = kRayShortObject; }
	return k;
}

// The layers are read through raw pointers: this loop is the hot path of a light rebuild.
RayHit Engine::castRay(const RayGrids& g, const Light& L, float dx, float dy, float maxDist, const OwnCells& own) const {
	if (g.shorts.empty() && g.backdropHeight <= 0) {
		// No heights: only full cells, walkRay's rules for them in a tight loop of their own (heights must cost nothing
		// when they are not used).
		const ObstacleGrid::Count *a = g.a, *b = g.b;
		const int cw = g.cw, ch = g.ch;
		const float C = (float)grid_.cell(), ox = L.x, oy = L.y;
		int cx = (int)std::floor(ox / C), cy = (int)std::floor(oy / C);
		const int sx = dx > 0 ? 1 : -1, sy = dy > 0 ? 1 : -1;
		const float tdx = dx != 0 ? C / std::fabs(dx) : kInf, tdy = dy != 0 ? C / std::fabs(dy) : kInf;
		float tmx = dx > 0 ? ((cx + 1) * C - ox) / dx : dx < 0 ? (cx * C - ox) / dx : kInf;
		float tmy = dy > 0 ? ((cy + 1) * C - oy) / dy : dy < 0 ? (cy * C - oy) / dy : kInf;
		RayHit r;
		bool startIn = false;                           // in a wall or an object: passed for the first cell length
		if (cx >= 0 && cy >= 0 && cx < cw && cy < ch) {
			const size_t i = (size_t)cy * cw + cx;
			startIn = (b && b[i]) || (a && a[i] && !own.in(cx, cy));
		}
		for (;;) {
			float t;
			if (tmx < tmy) { t = tmx; cx += sx; tmx += tdx; } else { t = tmy; cy += sy; tmy += tdy; }
			if (t > maxDist) return r;
			if (cx < 0 || cy < 0 || cx >= cw || cy >= ch) {
				if ((cx < 0 && dx <= 0) || (cx >= cw && dx >= 0) || (cy < 0 && dy <= 0) || (cy >= ch && dy >= 0)) return r;   // left the grid
				continue;
			}
			const size_t i = (size_t)cy * cw + cx;
			const bool wall = b && b[i];
			if (!wall && !(a && a[i])) continue;
			if (!wall && own.in(cx, cy)) continue;      // its own object
			if (startIn && t < C) continue;             // still at the face it started in
			r.full = t;
			return r;
		}
	}
	return walkRay([&](int x, int y, float& h) { return g.cell(x, y, h); }, (float)grid_.cell(), L.x, L.y, dx, dy, maxDist, own, L.height, CellBox{ 0, 0, g.cw, g.ch });
}

// The shadow rays of light L: N rays round it, each to the first wall (and its short shadows, with heights), for the
// graphics card to shade with (gpuFrame). castRays false: the card casts them itself, only their number is set.
void Engine::computeLight(const Light& L, Cache& c, bool castRays) {
	const float C = (float)grid_.cell();
	c.x = L.x; c.y = L.y; c.radius = L.radius; c.brightness = L.brightness; c.falloff = L.falloff; c.edge = L.edge; c.layer = L.layer;
	c.shape = L.shape; c.sx = L.sx; c.sy = L.sy; c.rotation = L.rotation; c.softness = L.softness; c.height = L.height; c.shadows = L.shadows; c.wallsOnly = L.wallsOnly;
	c.valid = true;
	c.own = ownObjectCells(L);
	c.hits.clear(); c.shortHits.clear(); c.rays = 0;
	const RayGrids grids = L.shadows && L.radius > 0 ? rayGrids(L) : RayGrids();   // (no rays: lit without shadows)
	if (grids.any()) {
		const int N = std::min(s_.maxRays, std::max(32, (int)std::ceil(2 * kPi * L.radius / s_.divisor)));
		c.rays = N;
		if (!castRays) stats_.raysGpu += N;
		else {
			const ShapeParams sp = makeShapeParams(L.shape, L.radius, L.sx, L.sy, L.rotation, L.softness, L.falloff);
			// short shadows only from a light with a height, over short casters or backdrops (else they are full height for it)
			const bool shorts = L.height > 0 && (!grids.shorts.empty() || (grids.b && grids.backdropHeight > 0));
			c.hits.resize(N);
			if (shorts) c.shortHits.assign((size_t)N * kShortFloats, kInf);
			const OwnCells own = c.own;
			parallelFor(N, 64, [&](int k0, int k1) {
				for (int k = k0; k < k1; ++k) {
					const float a = -kPi + (2 * kPi) * k / N;
					const float rdx = std::cos(a), rdy = std::sin(a);
					if (!rayInShape(sp, rdx, rdy, N)) { c.hits[k] = kInf; continue; }   // cones: only rays inside
					const RayHit r = castRay(grids, L, rdx, rdy, L.radius + C + L.edge, own);
					c.hits[k] = r.full;
					if (shorts) for (int q = 0; q < kShortShadows; ++q) {
						c.shortHits[(size_t)k * kShortFloats + q * 2] = r.shortExit[q];
						c.shortHits[(size_t)k * kShortFloats + q * 2 + 1] = r.shortEnd[q];
					}
				}
			});
			stats_.raysCast += N;
		}
	}
	c.hitsVersion = ++hitsCounter_;
}

bool Engine::render(const View& v) {
	const int composes = stats_.composes;
	stats_ = Stats();
	stats_.composes = composes;
	stats_.lightsTotal = (int)lights_.size();

	const int d = s_.divisor;
	// The lightmap reaches at least 32 screen pixels past the window on every side: it is drawn at the camera of the draw
	// step, and Fusion applies scrolling after the update step, so a margin on one side only showed a bright strip at the
	// left edge while scrolling left.
	const int m = std::max(1, ceilDiv(32, d));
	const int nox = floorDiv(v.camX, d) - m, noy = floorDiv(v.camY, d) - m;
	const int ngw = ceilDiv(std::max(1, v.width), d) + 2 * m + 2, ngh = ceilDiv(std::max(1, v.height), d) + 2 * m + 2;
	if (nox != ox_ || noy != oy_ || ngw != gw_ || ngh != gh_) {
		if (ngw != gw_ || ngh != gh_) dirty_ = true; else moved_ = true;
		ox_ = nox; oy_ = noy; gw_ = ngw; gh_ = ngh;
	}
	{   // lens flares follow the view's middle exactly: any camera move redraws while one is on (else the picture is
		// only shifted, and the ghosts stayed where they were)
		const float cx = v.camX + v.width * 0.5f, cy = v.camY + v.height * 0.5f;
		if (cx != viewCX_ || cy != viewCY_ || (float)v.width != viewW_ || (float)v.height != viewH_) {
			for (int id : visibleIds_) { const Light* L = find(id); if (L && L->enabled && L->flare > 0) { dirty_ = true; break; } }
			viewCX_ = cx; viewCY_ = cy; viewW_ = (float)v.width; viewH_ = (float)v.height;
		}
	}

	// Obstacle changes invalidate only the lights whose box they touch (same layer).
	const auto dirtyRects = grid_.takeDirty();
	for (auto& dr : dirtyRects) gpuDirty_.push_back(dr.rect);   // patched into the GPU mask in gpuFrame
	if (!dirtyRects.empty()) {
		++wallsVersion_;
		// area lights fill the whole enclosed space: any wall change is drawn, not only those near a light. Without one on
		// screen the changes are still noted: a door may open while the light is off.
		if (regions_.empty() && !solidCache_.empty()) {
			for (auto& dr : dirtyRects) if (!isShortLayer(dr.layer)) areaDirty_.push_back(dr.rect);
			dropLongAreaChanges();
		}
		if (!regions_.empty()) {
			dirty_ = true;
			for (auto& dr : dirtyRects) {
				if (isShortLayer(dr.layer)) continue;    // short casters are no walls for the fill
				areaDirty_.push_back(dr.rect);
				const bool fresh = dr.layer == kBackdropLayer && std::find(freshReads_.begin(), freshReads_.end(), dr.rect) != freshReads_.end();
				if (!fresh) areaChanged_.push_back(dr.rect);
			}
		}
	}
	freshReads_.clear();


	if (!dirtyRects.empty()) {
		const float C = (float)grid_.cell();
		for (auto& kv : caches_) {
			Cache& c = kv.second;
			if (!c.valid) continue;
			const float R = c.radius + C + (c.wallsOnly ? c.edge : 0.0f);   // (a wall point looks for open space that far round it)
			const IRect box{ (int)std::floor(c.x - R), (int)std::floor(c.y - R), (int)std::ceil(c.x + R), (int)std::ceil(c.y + R) };
			for (auto& dr : dirtyRects)
				if ((baseLayerOf(dr.layer) == c.layer || (dr.layer == kBackdropLayer && backdropAffects(c.layer))) && dr.rect.intersects(box)) { c.valid = false; break; }
		}
	}

	std::vector<const Light*> visible;
	lightsWaiting_ = 0;
	std::unordered_set<int> covered;
	for (auto& kv : lights_) {
		const Light& L = kv.second;
		if (!L.enabled) continue;
		if (L.shadows && lightCovered(L)) { covered.insert(L.id); continue; }       // inside a wall or an object: no light at all
		if (L.radius <= 0 && L.area <= 0 && L.flare <= 0) continue;    // radius 0: nothing of it to draw
		// (an area light fills its space as far as the fill's grid goes, however small the light itself is)
		// (and a lens flare fades out up to half its size off screen)
		const float reach = std::max({ L.radius, L.area > 0 ? kAreaRegionMargin : 0.0f, L.flare > 0 ? L.flareSize * 0.5f : 0.0f });
		const int gx0 = (int)std::floor((L.x - reach) / d), gx1 = (int)std::floor((L.x + reach) / d);
		const int gy0 = (int)std::floor((L.y - reach) / d), gy1 = (int)std::floor((L.y + reach) / d);
		if (gx1 < ox_ || gx0 >= ox_ + gw_ || gy1 < oy_ || gy0 >= oy_ + gh_) continue;
		if (!wallsReady_) shownIds_.insert(L.id);
		else if (!L.shadows && !L.wallsOnly && L.area <= 0 && L.spill <= 0) { shownIds_.insert(L.id); waitedFor_.erase(L.id); }   // (walls change nothing for it)
		else if (!shownIds_.count(L.id)) {                // a new light: not before the walls in its reach are read
			const float R = L.radius + L.edge;
			if (!wallsReady_(IRect{ (int)std::floor(L.x - R), (int)std::floor(L.y - R), (int)std::ceil(L.x + R), (int)std::ceil(L.y + R) }) &&
			    ++waitedFor_[L.id] <= kMaxWallWait) { ++lightsWaiting_; dirty_ = true; continue; }   // (never longer than that)
			shownIds_.insert(L.id); waitedFor_.erase(L.id);
		}
		visible.push_back(&L);
		if ((int)visible.size() > kGpuMaxLights) continue;   // not drawn (the card draws the first kGpuMaxLights)
		Cache& c = caches_[L.id];
		if (!cacheMatches(c, L)) {                           // new rays; they do not depend on the view
			computeLight(L, c, !gpuRays_);
			++stats_.lightsRecomputed;
			dirty_ = true;
		}
	}
	if (covered != coveredIds_) { coveredIds_.swap(covered); dirty_ = true; }
	// A light that was changed, added or removed is drawn again only if it was on screen last frame or is now: lights off
	// screen (an enemy's torch in another part of the level) change nothing in the picture.
	if (!dirty_ && !touched_.empty()) {
		for (const Light* L : visible) if (touched_.count(L->id)) { dirty_ = true; break; }
		if (!dirty_) for (int id : visibleIds_) if (touched_.count(id)) { dirty_ = true; break; }
	}
	touched_.clear();
	stats_.lightsVisible = (int)visible.size();
	visibleIds_.clear();
	for (const Light* L : visible) visibleIds_.push_back(L->id);
	// Ambient only, before and now: the picture is one colour everywhere, so a scroll changes nothing in it.
	if (!dirty_ && moved_ && uniform_ && visible.empty()) moved_ = false;
	if (moved_) { dirty_ = true; moved_ = false; }
	if (!dirty_) return false;
	uniform_ = visible.empty();
	// the shader draws the colour; noted here for DebugInformation ("color on")
	bool tint = false;
	if (tintEnabled_) for (const Light* L : visible) if ((L->color & 0xFFFFFF) != 0xFFFFFF || L->hasProjection()) { tint = true; break; }
	const auto grey = [](uint32_t c) { return ((c >> 16) & 0xFF) == (c & 0xFF) && ((c >> 8) & 0xFF) == (c & 0xFF); };
	colorUsed_ = tint || (ambient_ > 0 && !grey(ambientColor_));
	dirty_ = false;
	++stats_.composes;
	return true;
}

// Tests and debugging: the overlay's cover at a frame point (0 = lit, 255 = full darkness, also outside the lightmap) as
// the graphics card shades it (gpuReferencePixel), without bounced light. It describes a whole frame (gpuFrame) each
// time: slow, and the renderer then sends its whole obstacle mask again. Never called while a game runs.
int Engine::darknessAtWorld(float wx, float wy) {
	const int gx = (int)std::floor(wx / s_.divisor) - ox_, gy = (int)std::floor(wy / s_.divisor) - oy_;
	if (gx < 0 || gy < 0 || gx >= gw_ || gy >= gh_) return 255;
	GpuFrame f;
	gpuFrame(f);
	return (int)(gpuReferencePixel(f, gx, gy) >> 24);
}

// ------------------------------------------------------------------------ BackdropScanner

void BackdropScanner::reset(int frameW, int frameH, int cell) {
	fw_ = std::max(1, frameW); fh_ = std::max(1, frameH);
	cell_ = std::max(1, cell); tile_ = cell_ * 16;
	tw_ = ceilDiv(fw_, tile_); th_ = ceilDiv(fh_, tile_);
	state_.assign((size_t)tw_ * th_, 0);
	queue_.clear(); urgent_.clear();
	tests_ = cells_ = 0; done_ = 0;
	cursor_ = 0; sweepTiles_ = -1; sweepCount_ = 0; quota_ = 0; sweepStarted_ = false;
}

void BackdropScanner::request(const IRect& region, bool urgent) {
	const IRect r{ std::max(0, region.l), std::max(0, region.t), std::min(fw_, region.r), std::min(fh_, region.b) };
	if (r.empty() || state_.empty()) return;
	const int tx0 = floorDiv(r.l, tile_), tx1 = std::min(tw_, ceilDiv(r.r, tile_));
	const int ty0 = floorDiv(r.t, tile_), ty1 = std::min(th_, ceilDiv(r.b, tile_));
	for (int ty = ty0; ty < ty1; ++ty)
		for (int tx = tx0; tx < tx1; ++tx) {
			uint8_t& st = state_[(size_t)ty * tw_ + tx];
			if (st == 2 || (st == 1 && !urgent)) continue;
			const int l = tx * tile_, t = ty * tile_, rr = std::min(fw_, l + tile_), b = std::min(fh_, t + tile_);
			if (l < r.l || t < r.t || rr > r.r || b > r.b) continue;   // only tiles completely inside the region
			if (urgent) urgent_.push_back(ty * tw_ + tx);
			if (st == 0) { st = 1; queue_.push_back(ty * tw_ + tx); }
		}
}

void BackdropScanner::scan(int cx0, int cy0, int cx1, int cy1, const HitTest& test, std::vector<std::pair<int, int>>& out, long& used) const {
	const int l = cx0 * cell_, t = cy0 * cell_, r = std::min(fw_, cx1 * cell_), b = std::min(fh_, cy1 * cell_);
	if (r <= l || b <= t) return;
	++used;
	if (!test(l, t, r - l, b - t)) return;
	if (cx1 - cx0 == 1 && cy1 - cy0 == 1) {
		// one cell touches an obstacle: it is solid when at least half its sampled pixels do (every pixel of a small cell,
		// else a 3 x 3 grid), so the solid cells follow the backdrop's shape instead of sticking out beyond it
		const int nx = std::min(3, r - l), ny = std::min(3, b - t);
		int hits = 0;
		for (int sy = 0; sy < ny; ++sy)
			for (int sx = 0; sx < nx; ++sx) {
				const int px = nx == 1 ? l : l + ((r - l - 1) * sx) / (nx - 1), py = ny == 1 ? t : t + ((b - t - 1) * sy) / (ny - 1);
				++used;
				if (test(px, py, 1, 1)) ++hits;
			}
		if (hits * 2 >= nx * ny) out.push_back({ cx0, cy0 });
		return;
	}
	const int mx = cx1 - cx0 > 1 ? (cx0 + cx1) / 2 : cx1, my = cy1 - cy0 > 1 ? (cy0 + cy1) / 2 : cy1;
	scan(cx0, cy0, mx, my, test, out, used);
	if (mx < cx1) scan(mx, cy0, cx1, my, test, out, used);
	if (my < cy1) scan(cx0, my, mx, cy1, test, out, used);
	if (mx < cx1 && my < cy1) scan(mx, my, cx1, cy1, test, out, used);
}

long BackdropScanner::step(Engine& e, const HitTest& test, long budget) {
	long used = 0;
	std::vector<std::pair<int, int>> cells;
	const int cpt = tile_ / cell_;
	while ((!queue_.empty() || !urgent_.empty()) && used < budget) {
		std::deque<int>& from = !urgent_.empty() ? urgent_ : queue_;   // urgent tiles first
		const int t = from.front(); from.pop_front();
		if (state_[(size_t)t] == 2) continue;          // (read already: an urgent tile is also in the queue)
		const int tx = t % tw_, ty = t / tw_;
		cells.clear();
		scan(tx * cpt, ty * cpt, (tx + 1) * cpt, (ty + 1) * cpt, test, cells, used);
		if (!cells.empty())
			e.addBackdropCells(cells, IRect{ tx * tile_, ty * tile_, std::min(fw_, (tx + 1) * tile_), std::min(fh_, (ty + 1) * tile_) }, true);
		state_[(size_t)t] = 2;
		++done_;
		e.areaTileRead(IRect{ tx * tile_, ty * tile_, std::min(fw_, (tx + 1) * tile_), std::min(fh_, (ty + 1) * tile_) });
		cells_ += (long)cells.size();
	}
	tests_ += used;
	return used;
}

BackdropScanner::Recheck BackdropScanner::recheck(Engine& e, const HitTest& test, const std::vector<IRect>& regions, double budgetMs, double dtSec, double sweepSec,
                                                  const std::vector<IRect>& first, double followMs) {
	Recheck r;
	if (state_.empty() || regions.empty()) return r;
	if (cursor_ == 0 && sweepStarted_) { sweepTiles_ = sweepCount_; sweepCount_ = 0; sweepStarted_ = false; }   // ended last call
	const bool paced = dtSec > 0 && sweepTiles_ >= 0;   // until one sweep has finished its size is unknown: budget only
	if (paced) {
		const double per = sweepSec > 0 ? std::min(1.0, std::min(dtSec, 0.25) / sweepSec) : 1.0;
		quota_ = std::min((double)std::max(1, sweepTiles_), quota_ + std::max(1, sweepTiles_) * per);
		if (quota_ < 1 && first.empty()) return r;
	}
	const auto t0 = std::chrono::steady_clock::now();
	auto msSince = [](std::chrono::steady_clock::time_point t) { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count(); };
	const int cpt = tile_ / cell_, total = tw_ * th_;
	const ObstacleGrid& g = e.grid();
	std::vector<std::pair<int, int>> fresh, old;
	std::vector<int> follow, seen;                   // (seen: tiles checked out of turn in this call)
	auto rectOf = [&](int t) { const int tx = t % tw_, ty = t / tw_; return IRect{ tx * tile_, ty * tile_, std::min(fw_, (tx + 1) * tile_), std::min(fh_, (ty + 1) * tile_) }; };
	auto inReach = [&](int t) {                      // read before, and completely inside a region
		if (state_[(size_t)t] != 2) return false;
		const IRect px = rectOf(t);
		for (const IRect& q : regions) if (px.l >= q.l && px.t >= q.t && px.r <= q.r && px.b <= q.b) return true;
		return false;
	};
	auto check = [&](int t) {                        // true: something was added or removed there
		const int tx = t % tw_, ty = t / tw_;
		const IRect px = rectOf(t);
		fresh.clear(); old.clear();
		long used = 0;
		scan(tx * cpt, ty * cpt, (tx + 1) * cpt, (ty + 1) * cpt, test, fresh, used);
		r.tests += used;
		for (int cy = ty * cpt; cy < (ty + 1) * cpt; ++cy)
			for (int cx = tx * cpt; cx < (tx + 1) * cpt; ++cx)
				if (g.solid(kBackdropLayer, cx, cy)) old.push_back({ cx, cy });
		std::sort(fresh.begin(), fresh.end()); std::sort(old.begin(), old.end());
		++r.tilesChecked;
		if (fresh == old) return false;
		e.removeBackdropCells(old, px);              // replace this tile's cells
		e.addBackdropCells(fresh, px);
		cells_ += (long)fresh.size() - (long)old.size();
		++r.tilesChanged;
		return true;
	};
	auto look = [&](int start) {                     // a tile, and the ones around it as long as they changed too
		follow.assign(1, start);
		for (size_t q = 0; q < follow.size(); ++q) {
			const int t = follow[q];
			if (q > 0 && (msSince(t0) >= followMs || std::find(seen.begin(), seen.end(), t) != seen.end() || !inReach(t))) continue;
			if (q > 0) seen.push_back(t);
			if (!check(t)) continue;
			if (q == 0) seen.push_back(t);
			const int tx = t % tw_, ty = t / tw_;
			for (int y = std::max(0, ty - 1); y <= std::min(th_ - 1, ty + 1); ++y)
				for (int x = std::max(0, tx - 1); x <= std::min(tw_ - 1, tx + 1); ++x) follow.push_back(y * tw_ + x);
		}
	};
	for (const IRect& q : first)
		for (int y = std::max(0, floorDiv(q.t, tile_)); y < std::min(th_, ceilDiv(q.b, tile_)); ++y)
			for (int x = std::max(0, floorDiv(q.l, tile_)); x < std::min(tw_, ceilDiv(q.r, tile_)); ++x) {
				const int t = y * tw_ + x;
				if (msSince(t0) >= budgetMs || !inReach(t) || std::find(seen.begin(), seen.end(), t) != seen.end()) continue;
				look(t);
				if (std::find(seen.begin(), seen.end(), t) == seen.end()) seen.push_back(t);
			}
	const auto t1 = std::chrono::steady_clock::now();
	// At most one sweep over all tiles per call (most are skipped quickly: not scanned, or no light reaches them).
	for (int n = 0; n < total && !(paced && quota_ < 1); ++n) {
		const int t = cursor_;
		if (t == 0) {                                // a sweep starts; the one that just finished paces the next
			if (sweepStarted_) sweepTiles_ = sweepCount_;
			sweepCount_ = 0; sweepStarted_ = true;
		}
		cursor_ = (cursor_ + 1) % total;
		if (!inReach(t)) continue;
		++sweepCount_;
		if (std::find(seen.begin(), seen.end(), t) == seen.end()) look(t);
		if (paced && (quota_ -= 1) < 1) break;
		if (msSince(t1) >= budgetMs) break;
	}
	r.ms = msSince(t0);
	tests_ += r.tests; rechecked_ += r.tilesChecked; changed_ += r.tilesChanged;
	return r;
}

} // namespace lumen

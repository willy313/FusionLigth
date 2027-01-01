// Lumen core: portable 2D lighting math. No Fusion / DarkEdif dependencies.
// The engine keeps the lights, the walls (an obstacle grid per Lumen layer) and each light's shadow rays; every frame it
// describes the lightmap (a small, world-aligned picture over the window) for the graphics card to shade (gpuFrame and
// lumen_gpu.hpp), which is then laid over the window: the picture times the light, per colour.
#pragma once
#include "lumen_gpu.hpp"
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace lumen {

struct IRect {
	int l = 0, t = 0, r = 0, b = 0; // r and b are exclusive
	bool empty() const { return r <= l || b <= t; }
	bool intersects(const IRect& o) const { return l < o.r && o.l < r && t < o.b && o.t < b; }
	bool operator==(const IRect& o) const { return l == o.l && t == o.t && r == o.r && b == o.b; }
};

// A light image layer: the image and where it is on the light. Position: its middle's offset from the light's center in
// pixels (in the light's own frame: turning the light turns it along), moving at speedX, speedY pixels per second from
// where it was at t0 on the engine's clock; angle (degrees, counter-clockwise) and turn speed (degrees per second) about
// the image's hot spot; scale (1 = the image fills the light); tile: the image repeats (else only one, transparent
// around it: there the light shows as if it had no image).
struct LightLayer {
	std::shared_ptr<const LightImage> img;
	float posX = 0, posY = 0, speedX = 0, speedY = 0, angle = 0, speedRot = 0, scaleX = 1, scaleY = 1;
	bool tile = true;
	double t0 = 0;
	bool moves() const { return img && (speedX != 0 || speedY != 0 || speedRot != 0); }
	void at(double t, float& x, float& y, float& rot) const {   // position (light widths) and angle (0..360) at t
		const double dt = t - t0;
		x = (float)(posX + speedX * dt); y = (float)(posY + speedY * dt);
		double r = std::fmod(angle + speedRot * dt, 360.0); if (r < 0) r += 360.0; rot = (float)r;
	}
	void settle(double t) { float x, y, r; at(t, x, y, r); posX = x; posY = y; angle = r; t0 = t; }   // (start again from now)
	bool sameAs(const LightLayer& o) const {
		return img == o.img && posX == o.posX && posY == o.posY && speedX == o.speedX && speedY == o.speedY && angle == o.angle &&
			speedRot == o.speedRot && scaleX == o.scaleX && scaleY == o.scaleY && tile == o.tile && t0 == o.t0;
	}
};

struct Light {
	int id = 0;
	float x = 0, y = 0;       // world (frame) pixels
	float radius = 100;       // world pixels
	float brightness = 1;     // 0..1+ (scales intensity; sums are clamped)
	float falloff = 2;        // exponent of (1 - d/r); 1 = linear, 2 = soft
	int layer = 0;            // collision layer: only obstacles/casters on this layer block the light
	bool enabled = true;
	float edge = 2;              // edge lighting: how many pixels deep the light reaches into what blocks it (0 = none)
	uint32_t color = 0xFFFFFF;   // 0xRRGGBB; white = plain light; colours mix as light does (GpuShade in lumen_gpu.hpp)
	int shape = SHAPE_CIRCLE;    // LightShape; radius above is the reach (see Engine::setShape)
	float sx = 0, sy = 0;        // ellipse / rectangle: X and Y radius; cone: sx = width in degrees
	float rotation = 0;          // degrees, counter-clockwise from the right (Fusion's angles)
	float softness = 0;          // pixels over which the light fades out at its outline ("edge fade")
	// Per light effects (each costs nothing while it is 0):
	float shadowSoftness = 0;    // soft shadow: the light's size in pixels (0 = hard shadows, up to 255)
	float haze = 0;              // haze: 0..1, a veil of the light's colour over what it lights (light in the air)
	float hazeStreaks = 0;       // haze streaks: 0..1, rays of thicker and thinner haze round the light, slowly drifting
	// dust: lit specks floating in the light (only where it reaches), in three layers of different speeds
	float dust = 0;              // particles per 100 x 100 pixels (0 = none)
	float dustSizeMin = 1, dustSizeMax = 3;      // their size in pixels (whatever the light's size)
	float dustSpeedMin = 4, dustSpeedMax = 12;   // pixels per second
	float dustDirection = -1;    // drift in degrees (Fusion's angles); below 0: no drift, they float about where they are
	float dustBrightness = 0.5f; // 0..1
	bool effectsMove() const { return (haze > 0 && hazeStreaks > 0) || (dust > 0 && dustBrightness > 0); }
	// lens flare: glare, a star and ghosts along the line from the light through the middle of the view, as a camera lens
	// makes them (gpuFlare); dimmed while walls or objects as high as the light cover it, gone off screen
	float flare = 0;             // 0..1 (0 = none)
	float flareSize = 64;        // the glare's size in pixels (the ghosts are sized from it)
	int flarePoints = 6;         // the star's points (0 = no star)
	float area = 0;              // area light: 0..1 of its brightness, filling the whole enclosed space the light is in
	float areaFade = 0.3f;       // area light: seconds the fill takes to change when the lit space changes (0 = at once)
	bool areaHide = false;       // area light: everything outside its fill is dark (other lights, spill, bounced light)
	float spill = 0;             // light spill: 0..1 of its brightness, filling the open space within its radius by walking
	float edgeFade = 0;          // depth into walls (edge): over its last edgeFade pixels the light fades out (0 = a sharp end)
	bool shadows = true;         // false: it casts no shadows: it shines through and inside everything, and needs no shadow rays
	                             // (its area fill and light spill still stop at walls)
	bool wallsOnly = false;      // (without shadows) a light behind the walls, as the moon: it never goes out and casts no shadow, but
	                             // walls stay dark but for their edges facing it, as far as its depth into walls (gpuWallFacing)
	float height = 0;            // how high above the floor it hangs, pixels (0 = no height: every shadow caster is full height
	                             // for it). Objects lower than the light cast short shadows (see Engine::setObjectHeight).
	// light images (see LightImage in lumen_gpu.hpp), two of each kind, combined by multiplying; no image = none
	LightLayer masks[kLightImageLayers], projs[kLightImageLayers];
	// emissive light (shape SHAPE_EMISSIVE, Engine::setEmissive): its object's shape image, its radius from the shape's
	// edge (radius above is then the reach from the hot spot: this plus the object's farthest corner), glow (0..1: how
	// bright the object itself is shown) and whether each part lights in its own colour. sx, sy: half the object's size.
	std::shared_ptr<const LightImage> emitImg;
	float emitRadius = 0, glow = 1;
	bool emitPerPixel = false;
	bool hasProjection() const { for (const auto& l : projs) if (l.img) return true; return false; }
	bool imagesMove() const { for (int k = 0; k < kLightImageLayers; ++k) if (masks[k].moves() || projs[k].moves()) return true; return false; }
	// Optional attachment to a Fusion object (Fixed value, 0 = none).
	long attachedObj = 0;
	float offX = 0, offY = 0;
	bool deleteWithObject = true;
};

// Counted occupancy grid per layer. Counting (not a flag) lets overlapping rectangles be
// added and removed independently, which dynamic shadow casters need.
class ObstacleGrid {
public:
	ObstacleGrid(int frameW = 1, int frameH = 1, int cell = 8);
	void reset(int frameW, int frameH, int cell = 0);   // drops everything; cell > 0 also changes the cell size
	int cell() const { return cell_; }
	void addRect(int layer, const IRect& worldRect);
	void removeRect(int layer, const IRect& worldRect);
	void clearLayer(int layer);
	void addCells(int layer, const std::vector<std::pair<int, int>>& cells, const IRect& dirtyWorldRect);
	void removeCells(int layer, const std::vector<std::pair<int, int>>& cells, const IRect& dirtyWorldRect);
	int cellsWide() const { return cw_; }
	int cellsHigh() const { return ch_; }
	bool hasLayer(int layer) const { return layers_.count(layer) != 0; }
	bool hasLayerFrom(int layer) const { return layers_.lower_bound(layer) != layers_.end(); }   // any layer id >= layer
	void dropLayer(int layer) { layers_.erase(layer); }   // frees a layer whose cells are all clear (no change to note)
	int layerCount() const { return (int)layers_.size(); }
	std::size_t bytes() const { std::size_t n = 0; for (auto& kv : layers_) n += kv.second.size() * sizeof(Count); return n; }
	bool solid(int layer, int cx, int cy) const;
	// One byte per cell: how many obstacles cover it. One byte (not two) halves the memory of the wall grids, which is what
	// limits Shadow precision on large frames. LIMITATION (edge case): a count saturates at 255; a cell covered by more than
	// 255 overlapping obstacles on one layer at once (rectangles, object silhouettes, extension mask tiles) stays at 255, and
	// taking them away again can then leave it counted solid one or more removals too early or too late. No realistic scene
	// stacks that many on one cell; if one ever does, the fix is a wider Count for that layer.
	using Count = std::uint8_t;
	static constexpr Count kCountMax = 255;
	const Count* layerData(int layer) const;   // cw x ch counts, row-major; nullptr if the layer is empty
	std::vector<int> layerIds() const;
	struct Dirty { int layer; IRect rect; };
	std::vector<Dirty> takeDirty();
private:
	void apply(int layer, const IRect& r, int delta);
	int cell_, w_ = 0, h_ = 0, cw_ = 0, ch_ = 0;
	std::map<int, std::vector<Count>> layers_;
	std::vector<Dirty> dirty_;
};

// An object's silhouette: one byte per image pixel, 1 = opaque.
struct PixelMask {
	int w = 0, h = 0;
	std::vector<std::uint8_t> opaque;
	bool at(int x, int y) const { return x >= 0 && y >= 0 && x < w && y < h && opaque[(size_t)y * w + x] != 0; }
};
// What a shadow-casting object looks like right now. mask == nullptr means "the whole rectangle".
// The mask is stretched over `rect`, so scaled objects work; shapeKey must change whenever the shape changes.
struct CasterInfo {
	IRect rect;
	std::shared_ptr<const PixelMask> mask;
	std::uint64_t shapeKey = 0;
};

struct View { int camX = 0, camY = 0, width = 640, height = 480; };

// Grid layer that holds backdrop obstacles (read from Fusion's background collision mask). User shadow layers are >= 0.
constexpr int kBackdropLayer = -1;
// Heights: shadow casters with a height (Engine::setObjectHeight) are stamped on grid layers of their own, one per Lumen
// layer and height, so a ray can tell a crate from a wall and how tall it is. They are not walls for anything else (area
// fills, bounced light, the graphics card's wall map). LIMITATION (edge case): Lumen layers above 16383 share one.
constexpr int kShortLayerBase = 1 << 24;
constexpr float kMaxRadius = 16384;   // pixels: the largest light (reach); larger ones are this size
constexpr float kMaxCoord = 1e6f;     // pixels: positions further out than this are this far
constexpr int kMaxHeight = 4095;    // pixels, whole (the graphics card keeps a light's height in 12 bits beside its ray count)
inline int shortLayerId(int layer, int height) {
	return kShortLayerBase + ((layer < 0 ? 0 : layer > 16383 ? 16383 : layer) << 16) + (height < 1 ? 1 : height > kMaxHeight ? kMaxHeight : height);
}
inline bool isShortLayer(int id) { return id >= kShortLayerBase; }
inline int baseLayerOf(int id) { return isShortLayer(id) ? (id - kShortLayerBase) >> 16 : id; }   // its Lumen layer
inline int shortLayerHeight(int id) { return (id - kShortLayerBase) & 0xFFFF; }

struct Stats {
	int lightsTotal = 0, lightsVisible = 0, lightsRecomputed = 0;
	long raysCast = 0;
	long raysGpu = 0;          // rays left to the graphics card (GPU rays)
	int composes = 0;          // number of frames where the pixel buffer was rebuilt
};

// A few worker threads that split a loop between them (and the calling thread). Owned by an Engine, so the threads stop
// when the Lumen object is destroyed, never while Windows unloads the extension (joining threads then can hang).
class WorkerPool;

class Engine {
public:
	struct Settings {
		int divisor = 2;       // lightmap pixel = divisor x divisor window pixels
		int cell = 8;          // obstacle grid cell size, world pixels
		int maxLights = 65536; // lights an object can hold; off-screen lights cost almost nothing (on screen: kGpuMaxLights drawn)
		int maxRays = 1024;    // most shadow rays per light (small lights cast fewer: about one per lightmap pixel of their edge)
	};
	Engine(int frameW, int frameH, const Settings& s);
	~Engine();
	Engine(const Engine&) = delete;
	Engine& operator=(const Engine&) = delete;
	// worker threads besides the caller; default: CPU cores - 1, at most 7. Started when first needed (parallelFor)
	void setThreads(int n);
	int threads() const { return threads_; }
	bool threadsStarted() const { return pool_ != nullptr; }
	// runs fn(begin, end) over [0, count) in pieces on the worker threads; serially for small counts
	void parallelFor(int count, int minPerPiece, const std::function<void(int, int)>& fn);
	// render() casts the shadow rays of changed lights; gpuFrame() then describes everything the shader needs.
	// With setGpuRays(true) the graphics card casts the shadow rays too: render() then only notes which lights need new
	// rays (their hitsVersion changes) and gpuFrame() describes the whole frame's obstacle map.
	void setGpuRays(bool on);
	bool gpuRays() const { return gpuRays_; }
	void gpuFrame(GpuFrame& f);
	// w x h cells of the graphics card's obstacle mask from (cx, cy) (grid cells) into out, row-major: bit k = Lumen layer k
	// (above 14 share 14), bit 15 = backdrops.
	void fillGpuMask(int cx, int cy, int w, int h, std::uint16_t* out) const;
	// The same cells of the short casters' map (heights): bit k = Lumen layer k (as the mask), the tallest height << 16.
	void fillGpuShort(int cx, int cy, int w, int h, std::uint32_t* out) const;
	Engine(int frameW, int frameH) : Engine(frameW, frameH, Settings()) {}

	// --- lights ---
	bool setLight(const Light& l);          // upsert; false if the light limit is reached
	bool removeLight(int id);
	void clearLights();
	const Light* find(int id) const;
	size_t lightCount() const { return lights_.size(); }
	bool setPosition(int id, float x, float y);
	bool setRadius(int id, float r);            // 0: the light itself is not drawn, only its area fill
	bool setBrightness(int id, float b);
	bool setFalloff(int id, float f);
	bool setEnabled(int id, bool on);
	bool setColor(int id, uint32_t rgb);
	bool setEdge(int id, float px, float fade = 0);   // depth into walls (0..kMaxWallDepth) and the last pixels of it over which it fades out
	// Shapes: circle (a = radius), ellipse / rectangle (a, b = X and Y radius), cone (a = reach, b = width in degrees).
	bool setShape(int id, int shape, float a, float b = 0);
	bool setRotation(int id, float degrees);
	bool setSoftness(int id, float px);
	bool setShadowSoftness(int id, float px);   // soft shadow (0 = hard)
	bool setHaze(int id, float amount);         // 0..1
	bool setHazeStreaks(int id, float amount);  // 0..1
	bool setDust(int id, float density, float sizeMin, float sizeMax, float speedMin, float speedMax, float direction, float brightness);
	bool setLensFlare(int id, float strength, float size, int points);   // strength 0..1 (0 = none)
	bool setArea(int id, float amount);         // area light, 0..1
	bool setAreaFill(int id, float fadeSeconds, bool hideOutside = false);   // area light: fade time, all light outside the fill hidden
	bool setShadows(int id, int mode);          // 1 = casts shadows, 0 = none (Light::shadows), 2 = none, but walls stay dark (Light::wallsOnly)
	bool setSpill(int id, float amount);        // light spill, 0..1
	// Emissive light (Direct3D 11): the light comes from the whole shape of an object (its image, width x height pixels as
	// shown, turning with the light's rotation round its hot spot, which sits on the light); radius: from the shape's
	// edge; glow 0..1: how bright the object itself is shown; perPixel: each part lights in its own colour. Null image:
	// no light (until there is one). A new shape (setShape) makes it a plain light again.
	bool setEmissive(int id, std::shared_ptr<const LightImage> image, float width, float height, float glow, bool perPixel);
	static float emissiveReach(const Light& L);   // its reach from the hot spot: emitRadius plus the farthest corner
	// --- heights (z-axis), in pixels; all opt-in: lights have none, shadow casters and backdrops are full height ---
	// A light with a height shines over shadow casters lower than itself: they cast a shadow that ends where the line from
	// the light over their top reaches the floor, and never cover the light. Without heights nothing changes, and costs
	// nothing.
	bool setLightHeight(int id, float px);      // 0 = none
	void setObjectHeight(long obj, float px);   // a shadow caster's height (0 = full height); may be set before it casts
	float objectHeight(long obj) const;
	void dropObjectHeights(const std::function<bool(long)>& exists);   // forgets the heights of objects that are gone
	// The grid layer an object's obstacle cells go on for its height (its Lumen layer, or a short one): for obstacles
	// written as cells (addLayerCells), such as other extensions' objects.
	int heightLayer(int layer, long obj) const;
	void setBackdropHeight(float px);           // all backdrop walls (0 = full height)
	float backdropHeight() const { return backdropHeight_; }
	void advanceTime(double seconds);           // the game's clock, for fades (the extension calls it every frame)
	// Light amount (0..1) at frame point (x, y), as the darkness overlay shows it: ambient light, every enabled light (shape,
	// shadows, soft shadows, light images, in its position now) and, with the Direct3D 11 GPU method, the area lights' fill,
	// light spill and global illumination (those two read back from the graphics card, a frame late; see GridCopy).
	// onlyLight >= 0: that light's own light alone (no ambient, fill or bounced light). ignoreCaster: an object (its key in
	// updateCasters) whose own shape does not shadow the point. Haze is a veil, not light: not counted.
	float lightLevel(float x, float y, int onlyLight = -1, long ignoreCaster = 0) const;
	// Grids read back from the graphics card for lightLevel (rgba per cell, rows of w; x, y = first cell in `cell` pixels):
	// the bounced light (strength, depth: as rendered) and the light spill (fade: its fade length). The renderer reads them
	// only in frames after lightLevel was asked for (takeLevelAsked).
	using GridCopy = GpuGridCopy;
	void setGiReadback(GridCopy g) { giCopy_ = std::move(g); }
	void setSpillReadback(GridCopy g) { spillCopy_ = std::move(g); }
	bool takeLevelAsked() { const bool b = levelAsked_; levelAsked_ = false; return b; }
	// area light fades started so far, by cause (DebugInformation)
	struct AreaFades { long entered = 0, opened = 0, shut = 0; };
	const AreaFades& areaFades() const { return areaFades_; }
	// Walls known in a box (frame pixels)? A new light is drawn only once the walls in its reach are (backdrops are read
	// a little per frame: drawn earlier it would shine through walls not read yet). Null: always.
	void setWallsReady(std::function<bool(const IRect&)> ready) { wallsReady_ = std::move(ready); }
	int lightsWaiting() const { return lightsWaiting_; }
	bool lightShown(int id) const { return shownIds_.count(id) != 0; }
	static constexpr int kMaxWallWait = 60;
	// Area lights: where backdrop walls have not been read yet (frame pixels; null = everywhere read). Such space counts
	// as closed for the fill, so it never leaks round a room through walls not read yet; areaTileRead says a part has
	// been read (the fill then grows into it).
	void setAreaUnread(std::function<bool(int px, int py)> unread) { areaUnread_ = std::move(unread); }
	void areaTileRead(const IRect& r) { if (!regions_.empty() || !solidCache_.empty()) { ++wallsVersion_; areaDirty_.push_back(r); if (!regions_.empty()) dirty_ = true; else dropLongAreaChanges(); } }
	// light images in slot 0 or 1 (null removes it; slot -1 with null: both)
	bool setMask(int id, int slot, std::shared_ptr<const LightImage> image);
	bool setProjection(int id, int slot, std::shared_ptr<const LightImage> image);
	// where a light image is (kind: 0 mask, 1 projection; see LightLayer): position and speed in the light's widths, angle and
	// turn speed in degrees, scale (1 = fills the light) and tiling
	// Light images (kind 0 = mask, 1 = projection): position in pixels from the light's center, angle in degrees; their
	// motion (pixels and degrees per second) carries on from wherever they are set to.
	bool setImagePosition(int id, int kind, int slot, float x, float y);
	bool setImageRotation(int id, int kind, int slot, float angle);
	bool setImageMotion(int id, int kind, int slot, float speedX, float speedY, float turnSpeed);
	bool setImageScale(int id, int kind, int slot, float scaleX, float scaleY);
	bool setImageTiling(int id, int kind, int slot, bool on);
	// a light's image layers as drawn now (see ImageLayerState; pixel = frame pixels per output pixel, for the level)
	void imageLayers(const Light& L, float pixel, ImageLayerState out[kLightImageSlots]) const;
	double clock() const { return time_; }
	bool setLayer(int id, int layer);
	bool attach(int id, long obj, float offX, float offY, bool deleteWithObject);
	// The light attached to object obj at this offset, with this radius and layer (-1: none). Creating one more like it
	// would add an identical light in the same place.
	// (emissive: only emissive lights, radius from the shape's edge; else only the others)
	int findAttached(long obj, float offX, float offY, float radius, bool emissive = false) const;
	int lightOn(long obj) const;                 // a light attached to object obj (-1: none)
	bool detach(int id);
	// resolver(obj, x, y): fill the object's centre and return true, or false if it is gone.
	using PosResolver = std::function<bool(long obj, float& x, float& y)>;
	void updateAttachments(const PosResolver& r);
	// Changes whenever updateAttachments moves a light or updateCasters moves, reshapes or drops a caster (what a frame
	// that skips the light calculation must still show at once: an object a frame ahead of its shadow).
	std::uint64_t movesVersion() const { return movesVersion_; }

	// --- ambient ---
	void setAmbient(float level01);
	void setAmbientColor(uint32_t rgb);         // 0xRRGGBB: the ambient light's colour (white by default); how bright it is: setAmbient
	uint32_t ambientColor() const { return ambientColor_; }
	void setTintEnabled(bool on);               // false: light colours are ignored (every light white); ambient colour stays
	bool tintEnabled() const { return tintEnabled_; }
	// Global illumination: strength 0..1 (0 = off), reach in pixels.
	void setGlobalIllumination(float strength, float reach);
	float giStrength() const { return giStrength_; }
	float giReach() const { return giReach_; }
	void setGiDepth(float px) { px = px < 0 ? -1.0f : std::min(kMaxWallDepth, px); if (px != giDepth_) { giDepth_ = px; dirty_ = true; } }   // -1 = as deep as the lights
	float giDepth() const { return giDepth_; }
	bool colorInUse() const { return colorUsed_; }   // the last lightmap has colour (some light or the ambient is not plain)
	// Dithering: the light in `steps` brightness steps (0 = off) with a pattern of dots between them, pattern x pattern
	// window pixels each. The lightmap is then worked out at one pixel per dot; off, at the size it had.
	void setDithering(int steps, int pattern);
	int ditherSteps() const { return ditherSteps_; }
	int ditherPattern() const { return ditherPattern_; }
	void setPixelSize(int d);                  // Settings::divisor while running; with dithering on it is used once that is off
	void setMaxRays(int n);                    // see Settings::maxRays; lights recast their rays
	float ambient() const { return ambient_; }

	// --- obstacles ---
	// Clears obstacles (registered casters are re-applied by updateCasters()); cell > 0 also changes the obstacle cell size.
	void resizeFrame(int frameW, int frameH, int cell = 0);
	void addObstacle(int layer, const IRect& worldRect);
	bool removeObstacle(int layer, const IRect& worldRect);   // the rectangle added with exactly these values; false if none
	bool removeObstacleAnyLayer(const IRect& worldRect);      // the first rectangle with exactly this position and size
	void clearObstacles(int layer);                           // rectangles of one layer (object shadows stay)
	void clearAllObstacles();                                 // rectangles of every layer
	size_t obstacleCount() const { return rects_.size(); }
	// Dynamic casters, keyed by Fusion object id. rectResolver returns the world rect or false if gone.
	void addCaster(long obj, int layer);
	// Covered: the light's center is inside something that blocks it, so it gives no light at all (not even the glow
	// its depth into walls would light around it): an object of its layer (an opaque pixel of it, or a rectangle) that
	// is not the object it is attached to and is not lower than the light; or a wall deeper than one cell (its cell and
	// the four next to it are wall: walls are known per cell, and a light at a wall's face still lights its side).
	bool lightCovered(const Light& L) const;
	int casterLayer(long obj) const { auto it = casters_.find(obj); return it == casters_.end() ? -1 : it->second.layer; }   // -1: none
	void removeCaster(long obj);
	void setCasterLayer(long obj, int layer);   // moves a caster to another layer
	void clearCasters();
	size_t casterCount() const { return casters_.size(); }
	using RectResolver = std::function<bool(long obj, IRect& rect)>;
	void updateCastersRects(const RectResolver& r);              // rectangle-only casters
	using ShapeResolver = std::function<bool(long obj, CasterInfo& info)>;
	void updateCasters(const ShapeResolver& r);                  // casters with an optional silhouette
	const ObstacleGrid& grid() const { return grid_; }
	// Backdrop obstacles live in their own grid layer (kBackdropLayer) and block the lights of one shadow layer, or of
	// all of them (target -1, the default).
	// fresh: read for the first time (no change: area lights take it as part of their area as it is, no fade)
	void addBackdropCells(const std::vector<std::pair<int, int>>& cells, const IRect& dirtyWorldRect, bool fresh = false) {
		grid_.addCells(kBackdropLayer, cells, dirtyWorldRect);
		if (fresh) freshReads_.push_back(dirtyWorldRect);
	}
	void clearBackdrops() { grid_.clearLayer(kBackdropLayer); }
	void removeBackdropCells(const std::vector<std::pair<int, int>>& cells, const IRect& dirtyWorldRect) { grid_.removeCells(kBackdropLayer, cells, dirtyWorldRect); }
	// Obstacle cells on a Lumen layer (other extensions' collision masks, read tile by tile)
	void addLayerCells(int layer, const std::vector<std::pair<int, int>>& cells, const IRect& dirtyWorldRect) { grid_.addCells(layer, cells, dirtyWorldRect); }
	void removeLayerCells(int layer, const std::vector<std::pair<int, int>>& cells, const IRect& dirtyWorldRect) { grid_.removeCells(layer, cells, dirtyWorldRect); }
	void setBackdropTarget(int layer);
	int backdropTarget() const { return backdropTarget_; }
	bool backdropAffects(int layer) const { return backdropTarget_ < 0 || backdropTarget_ == layer; }

	// --- per-frame ---
	// Works out what changed for view v (rays of changed lights, the lightmap's window). True if the lightmap must be drawn
	// again (gpuFrame), false if the last one still holds.
	bool render(const View& v);
	int mapWidth() const { return gw_; }                 // the lightmap's size in lightmap pixels
	int mapHeight() const { return gh_; }
	int originPxX() const { return ox_ * s_.divisor; }   // frame x of the lightmap's left edge
	int originPxY() const { return oy_ * s_.divisor; }
	// The last lightmap has no light in it (ambient only, one colour everywhere). While that holds, scrolling does not
	// draw it again: render() returns false and the old picture may be drawn at any position that covers the window.
	bool uniformOutput() const { return uniform_; }
	// Memory the engine holds, by part (bytes)
	struct Memory { std::size_t wallGrids = 0, lightCaches = 0; int wallLayers = 0; };
	Memory memory() const;
	// Calls f(light) for every enabled light.
	template <class F> void forEachEnabledLight(F f) const { for (const auto& kv : lights_) if (kv.second.enabled) f(kv.second); }
	int darknessAtWorld(float wx, float wy);   // tests and debugging only (see lumen.cpp): 0 = lit .. 255 = dark
	const Stats& stats() const { return stats_; }
	const Settings& settings() const { return s_; }

private:
	struct Cache {                               // a light's shadow rays, and the light as they were cast for it
		bool valid = false;
		float x = 0, y = 0, radius = 0, brightness = 0, falloff = 0, edge = 0;
		int shape = 0; float sx = 0, sy = 0, rotation = 0, softness = 0;
		std::vector<float> hits;                 // ray hit distances (empty: the graphics card casts them)
		int rays = 0;
		std::uint64_t hitsVersion = 0;
		int layer = 0;
		bool shadows = true, wallsOnly = false;
		OwnCells own;                            // the light's own object's cells (see ownObjectCells)
		float height = 0;                        // the light's height the rays were cast for
		std::vector<float> shortHits;            // with heights: per ray its short shadows (kShortFloats each); else empty
	};
	struct Caster {
		int layer = 0; IRect rect; bool has = false;
		int gridLayer = 0;                           // the grid layer it is stamped on (its layer, or a short one: see heights)
		std::uint64_t key = 0;                       // shape key of the stamped silhouette
		bool usesCells = false;                      // stamped as individual cells (silhouette) rather than a rectangle
		std::vector<std::pair<int, int>> cells;
		std::shared_ptr<const PixelMask> mask;      // the silhouette it was stamped with (null: the whole rectangle)
		bool covers(float x, float y) const {        // the point on it (an opaque pixel of its silhouette)
			if (!has || x < rect.l || x >= rect.r || y < rect.t || y >= rect.b) return false;
			if (!mask || mask->w <= 0 || mask->h <= 0) return true;
			const int w = rect.r - rect.l, h = rect.b - rect.t;
			return mask->at((int)((x - rect.l) * mask->w / w), (int)((y - rect.t) * mask->h / h));
		}
		std::vector<IRect> moves;                    // its rectangles stamped or removed since the area fill last looked
		                                             // (that fill tells its own light's object moving from a door)
	};
	void unstamp(Caster& c);
	void stamp(Caster& c, const CasterInfo& ci, long obj);
	void computeLight(const Light& L, Cache& c, bool castRays);
	// What a ray of light L meets in the wall grid (walkRay's cell function, see RayCell in lumen_gpu.hpp), the cells of
	// one caster left out if `ignore` is set (Engine::lightLevel).
	struct RayGrids {
		const ObstacleGrid::Count *a = nullptr, *b = nullptr;     // the light's layer, backdrops (either may be null)
		std::vector<std::pair<const ObstacleGrid::Count*, float>> shorts;   // short casters on its layer, with their heights
		float backdropHeight = 0;
		int cw = 0, ch = 0;
		bool any() const { return a || b || !shorts.empty(); }
		int cell(int x, int y, float& h) const;
	};
	RayGrids rayGrids(const Light& L) const;
	RayHit castRay(const RayGrids& g, const Light& L, float dx, float dy, float maxDist, const OwnCells& own) const;
	// The cells of a light's own object, which never shadows it (walkRay): attached to an object, that object's rectangle
	// (if it casts shadows on the light's layer); else none (a light placed by events inside an object is covered by it:
	// lightCovered). Clamped to 127 cells around the light (OwnCells).
	OwnCells ownObjectCells(const Light& L) const;
	float lightInFill(const GpuFrame& f, const Light& L) const;   // how far it is inside a fill that hides the light outside (GpuLight::inFill)
	static bool sameShape(const Light& a, const Light& b);
	// (the light images are not compared: the graphics card applies them while shading, so a new frame needs no new rays)
	bool cacheMatches(const Cache& c, const Light& L) const {   // the rays still fit the light (images do not change them)
		return c.valid && c.x == L.x && c.y == L.y && c.radius == L.radius && c.brightness == L.brightness && c.falloff == L.falloff &&
			c.edge == L.edge && c.layer == L.layer && c.shape == L.shape && c.sx == L.sx && c.sy == L.sy && c.rotation == L.rotation &&
			c.softness == L.softness && c.own == ownObjectCells(L) && c.height == L.height && c.shadows == L.shadows && c.wallsOnly == L.wallsOnly;
	}

	Settings s_;
	ObstacleGrid grid_;
	std::map<int, Light> lights_;
	std::unordered_map<int, Cache> caches_;
	std::map<long, Caster> casters_;
	std::vector<std::pair<int, IRect>> rects_;   // obstacle rectangles added by the user (layer, rect)
	float ambient_ = 0;
	uint32_t ambientColor_ = 0xFFFFFF;
	bool colorUsed_ = false;
	bool tintEnabled_ = true;
	void setDivisor(int d);                    // drops all cached light buffers
	int ditherSteps_ = 0, ditherPattern_ = 2, plainDivisor_ = 0;   // (plainDivisor_: the divisor without dithering)
	float giStrength_ = 0, giReach_ = 160, giDepth_ = -1;
	int backdropTarget_ = -1;
	float backdropHeight_ = 0;
	std::unordered_map<long, float> objectHeights_;   // set with setObjectHeight (only those with a height)
	std::unordered_map<int, int> shortUsers_;         // casters stamped on each short grid layer (freed when none is left:
	                                                  // a height that changes every frame must not keep a grid per height)
	int gridLayerFor(const Caster& c, long obj) const;
	bool heightsUsed() const;                         // short casters or short backdrops anywhere
	float shortMax() const;                           // the tallest of them (0: none)
	bool gpuHeights_ = false;                         // the last gpuFrame had heights (a change sends the maps again)
	bool dirty_ = true;
	std::uint64_t movesVersion_ = 0;
	float viewCX_ = 0, viewCY_ = 0, viewW_ = 640, viewH_ = 480;   // the view of the last render (lens flares)
	// Area lights: per light, the cells its fill covers now and, while fading, before.
	struct AreaRegion {
		int gx0 = 0, gy0 = 0, w = 0, h = 0;          // grid of `cur` (absolute cells of `cell` pixels)
		float cell = 0;
		std::vector<std::uint8_t> cur;               // 1 = filled
		// A fade (from fadeStart over fadeDur seconds; fadeStart < 0: none) goes from how lit each area was when it
		// started to the area the light is in now. Kept per area, not per cell, so space read or scrolled in later
		// fades at the same rate as the rest of its area: curFrom = how lit the area the light is in was; parts =
		// the other areas, each found again from a point in it (sx, sy: absolute cells) on the grid of the moment.
		struct Part {
			int sx = 0, sy = 0; float w = 0;            // a point in the area, and how lit it was when the fade started
			std::vector<IRect> closed;                  // walls it had then and has no longer (a door opened: frame pixels)
			std::vector<std::uint8_t> fill; int gx0 = 0, gy0 = 0, w0 = 0, h0 = 0;
			// how lit those walls were by it (their edges: the depth into walls), 0..1 per cell of the grid; empty: none
			std::vector<float> edges;
			float edgeAt(int gx, int gy) const { return edges.empty() || gx < gx0 || gy < gy0 || gx >= gx0 + w0 || gy >= gy0 + h0 ? 0.0f : edges[(size_t)(gy - gy0) * w0 + (gx - gx0)]; }
			bool isIn(int gx, int gy) const { return !fill.empty() && gx >= gx0 && gy >= gy0 && gx < gx0 + w0 && gy < gy0 + h0 && fill[(size_t)(gy - gy0) * w0 + (gx - gx0)]; }
		};
		std::vector<Part> parts;
		float curFrom = 1;
		double fadeStart = -1; float fadeDur = 0;
		int cseedX = 0, cseedY = 0;                  // a point in cur (absolute cells: where the light was)
		std::uint64_t wallsVer = ~0ull;
		int seedX = -(1 << 30), seedY = -(1 << 30), layer = -1;
		bool isIn(int gx, int gy) const { return !cur.empty() && gx >= gx0 && gy >= gy0 && gx < gx0 + w && gy < gy0 + h && cur[(size_t)(gy - gy0) * w + (gx - gx0)]; }
	};
	std::unordered_map<int, AreaRegion> regions_;
	std::uint64_t wallsVersion_ = 0;                 // counts obstacle changes (area regions are filled again after one)
	double time_ = 0;
	std::uint64_t arRegionVersion_ = 0;
	// area light caches: wall grids of the fill area (per Lumen layer, and of any layer), and the last composed fill
	struct GridKey { int x = 0, y = 0, w = 0, h = 0; float cell = 0; bool operator==(const GridKey& o) const { return x == o.x && y == o.y && w == o.w && h == o.h && cell == o.cell; } };
	GridKey solidKey_;
	GridKey regionKey_;                               // the grid regionCache_ (and regionFrom_, regionTime_) were made on
	std::uint64_t solidWalls_ = ~0ull;               // walls version the wall grids were made for
	std::vector<IRect> freshReads_;                  // backdrop tiles read for the first time this frame
	std::vector<IRect> areaChanged_;                 // wall changes (not first reads) not yet looked at by the area lights (doors)
	std::vector<IRect> areaDirty_;                   // wall changes (frame pixels) not yet in the wall grids
	std::function<bool(int, int)> areaUnread_;
	// (no area light on screen: the wall grids are kept up to date, or dropped when that is more work than making them again)
	void dropLongAreaChanges() { if (areaDirty_.size() > 256) { solidCache_.clear(); areaDirty_.clear(); } }
	std::unordered_map<int, std::vector<std::uint8_t>> solidCache_;   // key: Lumen layer, or -2 for walls of any layer
	std::shared_ptr<const std::vector<float>> regionCache_;
	// fades, per cell, done by the graphics card: what each cell fades from (rgba, as regionCache_) and when (start
	// seconds, 1 / fade seconds; 0 = not fading), made from the lights' areas (AreaRegion::old, cur, fadeStart)
	std::shared_ptr<const std::vector<float>> regionFrom_, regionTime_;
	double fadeUntil_ = -1e9;
	AreaFades areaFades_;
	std::function<bool(const IRect&)> wallsReady_;
	std::unordered_set<int> shownIds_;               // lights drawn at least once (no longer waiting for their walls)
	std::unordered_set<int> coveredIds_;             // lights covered last frame (see lightCovered): a change redraws
	std::unordered_map<int, int> waitedFor_;         // frames a new light has waited (at most kMaxWallWait, then drawn anyway)
	int lightsWaiting_ = 0;
	GridCopy giCopy_, spillCopy_;
	mutable bool levelAsked_ = false;
	// the area fill as last composed, for lightLevel (the fields gpuRegionValue / gpuRegionCover read)
	GpuFrame levelArea_;
	bool levelSolidAt(float x, float y, const Light* L, const Caster* ignore) const;   // see lightLevel
	RayHit levelRay(const Light& L, float dx, float dy, float maxDist, const Caster* ignore) const;
	std::string regionParams_;                       // the lights' settings the cached fill was made with
	void fillAreaRegions(GpuFrame& f);
	bool moved_ = false;       // the lightmap's window moved (scrolling); drawn again unless the picture is uniform
	bool uniform_ = false;     // the last lightmap had no visible light
	int ox_ = 0, oy_ = 0, gw_ = 0, gh_ = 0;
	Stats stats_;
	std::unique_ptr<WorkerPool> pool_;
	int threads_ = 0;
	std::vector<int> visibleIds_;
	std::unordered_set<int> touched_;          // lights changed since the last render (redrawn only when on screen)
	bool gpuRays_ = false;                 // the graphics card casts the rays (see setGpuRays)
	IRect gpuMaskRect_{ 0, 0, 0, 0 };
	bool gpuMaskStale_ = true;
	std::vector<IRect> gpuDirty_;          // obstacle changes (world pixels) not yet sent to the graphics card
	std::uint64_t gpuMaskVersion_ = 0, hitsCounter_ = 0;
};

// Reads backdrop obstacles into the engine's backdrop layer, a tile at a time. Each tile is searched as a quadtree with a
// rectangle hit test (Fusion's background collision mask test), so empty space costs one test per tile and only tiles that
// contain obstacles are refined down to single grid cells. Tiles are scanned once; request() queues the tiles that lie
// completely inside a region (the window, whose part of the mask Fusion always keeps), step() works through the queue
// within a budget of hit tests so a big frame never stalls one tick.
class BackdropScanner {
public:
	using HitTest = std::function<bool(int x, int y, int w, int h)>;   // frame pixels; true = an obstacle in the rectangle
	void reset(int frameW, int frameH, int cell);    // forgets everything; tiles are 16 x 16 grid cells
	// urgent: read these tiles first (a new light waits for the walls in its reach), also when already queued
	void request(const IRect& region, bool urgent = false);
	void clearUrgent() { urgent_.clear(); }        // (requested again each frame for the lights still waiting)
	bool hasUrgent() const { for (int t : urgent_) if (state_[(size_t)t] != 2) return true; return false; }
	long step(Engine& e, const HitTest& test, long budget);   // returns the number of hit tests used
	// Reads tiles already scanned again, in turn, and patches the ones whose backdrops changed (backdrops added or removed
	// while the frame runs: Fusion does not tell extensions). Only tiles completely inside one of `regions` (frame pixels)
	// are checked. Stops after budgetMs milliseconds; the next call goes on where this one stopped.
	// Paced: with dtSec > 0 (seconds since the last call) it checks only as many tiles as it takes to go over the tiles in
	// reach once every sweepSec seconds (fractions carried over), so a calm scene costs a few tiles per frame instead of
	// the whole budget every frame. dtSec <= 0: no pacing, only the time budget.
	// A tile that changed has its neighbours checked in the same call, and so on, for at most followMs: a floor taken away
	// goes at once and whole. The tiles that touch one of `first` are checked in every call, before the others.
	struct Recheck { long tests = 0; int tilesChecked = 0, tilesChanged = 0; double ms = 0; };
	Recheck recheck(Engine& e, const HitTest& test, const std::vector<IRect>& regions, double budgetMs, double dtSec = 0, double sweepSec = 0.5,
	                const std::vector<IRect>& first = {}, double followMs = 4);
	int sweepTiles() const { return sweepTiles_; }   // tiles in reach in the last full sweep (-1: no sweep finished yet)
	long tilesRechecked() const { return rechecked_; }
	long tilesChanged() const { return changed_; }
	bool idle() const { return queue_.empty(); }
	// Every tile that overlaps r and lies completely inside `within` has been read (tiles outside `within` are never read)
	bool readIn(const IRect& r, const IRect& within) const {
		if (state_.empty()) return true;
		const IRect c{ std::max(r.l, 0), std::max(r.t, 0), std::min(r.r, fw_), std::min(r.b, fh_) };
		if (c.empty()) return true;
		for (int ty = c.t / tile_; ty <= (c.b - 1) / tile_ && ty < th_; ++ty)
			for (int tx = c.l / tile_; tx <= (c.r - 1) / tile_ && tx < tw_; ++tx) {
				const int l = tx * tile_, t = ty * tile_, rr = std::min(fw_, l + tile_), b = std::min(fh_, t + tile_);
				if (l < within.l || t < within.t || rr > within.r || b > within.b) continue;
				if (state_[(size_t)ty * tw_ + tx] != 2) return false;
			}
		return true;
	}
	// true: the tile holding frame pixel (px, py) has not been read yet (outside the frame: read, nothing there)
	bool unread(int px, int py) const {
		if (state_.empty() || px < 0 || py < 0 || px >= fw_ || py >= fh_) return false;
		return state_[(size_t)(py / tile_) * tw_ + (px / tile_)] != 2;
	}
	int tileSize() const { return tile_; }
	int tilesDone() const { return done_; }
	int tilesQueued() const { return (int)queue_.size(); }
	long tests() const { return tests_; }
	long cellsFound() const { return cells_; }
private:
	void scan(int cx0, int cy0, int cx1, int cy1, const HitTest& test, std::vector<std::pair<int, int>>& out, long& used) const;
	int fw_ = 0, fh_ = 0, cell_ = 4, tile_ = 64, tw_ = 0, th_ = 0;
	std::vector<uint8_t> state_;                     // per tile: 0 not scanned, 1 queued, 2 done
	std::deque<int> queue_;
	std::deque<int> urgent_;                         // tiles to read before the queue (may also be in it)
	long tests_ = 0, cells_ = 0;
	int done_ = 0;
	int cursor_ = 0;                                 // recheck: the next tile to look at
	long rechecked_ = 0, changed_ = 0;
	int sweepTiles_ = -1, sweepCount_ = 0;           // recheck pacing: tiles in reach in the last sweep, and in this one
	double quota_ = 0;                               // recheck pacing: tiles that may still be checked (carried over)
	bool sweepStarted_ = false;
};

} // namespace lumen

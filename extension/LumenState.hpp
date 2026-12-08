// Lumen: per-object runtime state. Included by Extension.hpp (patched in by ci/assemble.py).
// Deliberately free of Fusion/DarkEdif types so it can be included anywhere.
#pragma once
#include "lumen.hpp"
#include <array>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

struct LumenGfx;   // Fusion surfaces; defined in LumenExt.cpp

struct LumenState {
	lumen::Engine engine;
	LumenGfx* gfx = nullptr;
	// Backdrop obstacles, read from Fusion's background collision mask (see scanBackdrops in LumenExt.cpp)
	bool backdropObstacles = true;   // the "Backdrop obstacles" property, or SetBackdropShadows
	bool backdropReset = true;       // clear and read again on the next Handle
	int backdropFusionLayer = -1;    // Fusion layer index, -1 = all layers
	bool backdropPlatforms = true;   // platform backdrops cast shadows too
	long backdropBudget = 20000;     // collision tests per tick at most
	double backdropRecheckMs = 0.25; // time per frame for looking at read backdrops again (0 = never)
	// Re-checks (backdrops, extension masks) go over the tiles in light reach once per recheckSweepSec, within the time
	// caps; a calm scene then costs a few tiles a frame instead of the whole cap.
	double recheckSweepSec = 0.5;
	std::chrono::steady_clock::time_point bdLastRecheck{}, extLastRecheck{};
	double bdRecheckMs = 0, bdTestUs = 0;   // last re-check's time; measured cost of one Fusion collision test
	std::string backdropStatus = "waiting";
	lumen::IRect bdBase{ 0, 0, 0, 0 };  // where backdrops can be read (the frame with the total mask, else the window)
	std::vector<int> bdLayers;               // Fusion layers read for backdrop shadows (-1 = all in one test)
	std::string bdLayerNote = "all layers";
	int backdropMeaning = 0;         // what TRUE from Fusion's mask test means: 0 = detect, 1 = obstacle, 2 = free
	int bdTrueMeans = 0;             // in use: 1 = obstacle, -1 = free (detected), -2 = free (assumed), 0 = not decided
	std::string bdMeaningNote = "not decided";
	lumen::BackdropScanner scanner;
	bool maskDirty = true;           // lightmap changed; rewrite the alpha surface before drawing
	bool forceRedraw = true;
	int winW = 640, winH = 480;
	int objW = 0, objH = 0;          // size last given to the run object (manual display needs one)
	int frameW = 0, frameH = 0;
	int lastCamX = -999999, lastCamY = -999999;
	// Blit options set by the debug action: -1 = the method's own default, 0 = off, 1 = on
	int optTransparent = -1, optCopyAlpha = -1, optSmooth = -1;
	bool invertBlend = false;        // rectangles strategy: flips the Blend coefficient direction
	int strategy = -1;               // how darkness reaches the screen; -1 = not chosen yet (see LumenExt.cpp)
	int forcedStrategy = -1;         // set by the debug action; -1 = automatic
	bool strategyConfirmed = false;  // the first complete draw with this strategy has finished
	unsigned failedMethods = 0;      // bit N: method N failed in this run (never chosen again in this run)
	// Shadow shapes: casters follow the object's transparency when possible (see LumenExt.cpp)
	int shapeMode = 1;                 // 1 = silhouette from the object's image, 0 = bounding box
	int shapeState = 0;                // 0 not used yet, 1 in use (awaiting confirmation), 2 confirmed, 3 disabled after a crash
	bool shapeExtracted = false;       // at least one image mask has been read
	int maskLayout = 2;                // bit layout of Fusion's 1-bit collision masks (lumen::MASK_*), measured at first use
	bool maskInvert = false;           // true = a set bit means transparent
	int maskLayoutSetting = 0;         // DebugShadowMask: 0 = measure, 1-3 = forced
	bool maskCalibrated = false;
	std::string maskLayoutNote = "not measured yet";
	int shapeVersion = 0;              // bumped when the layout options change, so casters are stamped again
	int shapeMasks = 0;                // number of distinct image masks built
	int shapeSource = 0;               // 0 = memory copy + collision mask, 1 = memory copy + alpha plane, 2 = bank image's own mask
	int shapeFrom[4] = { 0, 0, 0, 0 }; // images by source: [0] box, [1] copy alpha, [2] copy mask, [3] bank mask
	std::string shapeLast = "none";    // what the last image read looked like (DebugInformation)
	std::map<int, std::shared_ptr<const lumen::PixelMask>> maskCache;   // by image bank ID; null = use the box
	int levels = 16;                 // rectangles method: number of darkness steps (fewer = fewer blits)
	int runCount = 0;                // rectangles strategy: number of blits per draw
	int lastLightId = 0, nextAutoId = 1;
	// Defaults for new lights (the "Default light" properties and their actions)
	// What new lights start with: white, center fade 1 (even), depth into walls 16 px. Not properties: "On light created"
	// sets other starting values (the hidden "Set default ..." actions still change these).
	long logFilesWritten = 0;                // Create log file
	std::chrono::steady_clock::time_point clockAt{};   // last Handle, for the engine's clock
	std::uint32_t defaultColor = 0xFFFFFF;   // 0xRRGGBB
	float defaultFalloff = 1, defaultEdge = 16;
	std::string lastError;
	std::wstring scratchW;           // backing store for text expressions
	double lastRenderMs = 0, lastMaskMs = 0;
	int maxUploadsPerSec = 0;        // 0 = no cap
	int frameSkipMax = 3;            // light calculation frame skipping: most frames to skip after an expensive update
	int skipLeft = 0;                // frames still to skip
	long framesSkipped = 0;
	lumen::View handleView;           // the view LumenHandle rendered (LumenDisplay catches up with it)
	bool handleRendered = false;      // LumenHandle rendered this frame (not skipped): LumenDisplay catches up
	std::uint64_t movesAtHandle = 0;  // the engine's movesVersion as LumenHandle started (frame skipping)
	bool handleSkipped = false;       // LumenHandle skipped the light calculation: LumenDisplay still catches up with moves
	long displayCatchUps = 0;         // frames where objects moved after Handle and Display updated their lights and shadows
	double lastCalcMs = 0, lastUploadMs = 0;   // the last light calculation; the last single texture upload
	double avgFullMs = 0;                      // measured cost of one texture upload
	bool measureCosts = true;                  // tests fix the costs instead
	std::chrono::steady_clock::time_point lastUpload{};
	double encodeMs = 0, writeMs = 0, loadMs = 0;   // last lightmap update, summed over its uploads
	long uploads = 0, uploadsSkipped = 0, uploadsDeferred = 0, uploadedPixels = 0;
	int lastUploads = 0;
	int alphaPitch = 0;
	long handles = 0, draws = 0;     // Handle() and Display() calls that drew (DebugInformation)
	int frameSurfaceChanges = 0;
	bool softwareDisplay = false;    // Standard display mode (no Direct3D): Fusion keeps the old picture, so Lumen asks for full redraws
	long redisplays = 0;
	bool redisplayAsked = false;     // this frame's Handle asked for a full redraw
	bool alwaysRedisplay = true;     // redraw every frame (Fusion draws Lumen on every frame in Standard mode, measured)
	bool softDrawing = false;        // Standard mode: Lumen blends into the frame itself (experimental, Debug: Standard mode drawing 1)
	bool softActive = false;         // ...and that works
	long softDraws = 0;
	int softZones = 0; long softZonePixels = 0;   // screen zones added by the last soft draw
	bool softFullZone = false;       // zones span the whole width
	bool askedPrev = false;          // the frame before asked for a full redraw
	std::string frameTrace;          // Standard mode, first frames: A = full redraw asked, digit = draws (DebugInformation)
	double drawMs = 0;               // the last Display() call
	long zoneDraws = 0;              // Standard mode: draws Fusion clipped to a redrawn zone
	std::string clipFull = "-", clipZone = "-";   // clip rectangles seen (DebugInformation)
	long uniformMoves = 0;           // scrolls handled by moving the ambient-only picture (DebugInformation)
	long drawsAtHandle = 0;          // draws counted at the previous Handle(), for draws per frame
	int drawsLastFrame = 0;
	bool gpuPremultiply = false;     // GPU method: output premultiplied colour (Debug: GPU premultiplied alpha)
	bool gpuRaysAllowed = true;      // GPU method: the graphics card may cast the rays (Debug: GPU ray casting)
	// What Lumen costs the machine, measured per second (DebugInformation "hardware", and warnings when something is too much)
	struct Hardware {
		std::chrono::steady_clock::time_point windowStart{};
		int windows = 0;                         // completed one-second windows (warnings wait for the start-up to pass)
		double cpuSum = 0, cpuMax = 0; long frames = 0;
		double cpuAvg = 0, cpuWorst = 0;         // ms per frame over the last full second
		std::uint64_t gpuBytes = 0, gpuWindow = 0; long passes = 0, passesWindow = 0;
		double gpuMBps = 0, gpuKBPerPass = 0, passesPerSec = 0;
		std::uint64_t diskSecond[60] = {}; int diskIdx = 0; std::uint64_t diskAtWindow = 0, diskLastMinute = 0;
		std::string warnings;
	} hw;
	// Light images (masks, projections): each light slot plays its own copy of an animation, or follows an object's image.
	// Keyed by (light, kind x 2 + slot), kind 0 = mask, 1 = projection. Frames are taken from imageCache when shown (so
	// the cache can let go of frames not shown).
	struct ImagePlayer {
		std::vector<int> imageIds;                                    // the animation's frames (image numbers)
		int quality = 2;                                              // 0..4 (lumen::kLightImageSizes)
		double fps = 0; bool loop = true; int startFrame = 0;
		std::chrono::steady_clock::time_point start{};
		bool follow = false; long objFixed = 0; int lastImg = 0;       // "Use object's image": follow it (or a snapshot)
		int current = -1;                                             // frame shown now
	};
	std::map<std::pair<int, int>, ImagePlayer> imagePlayers;
	// Emissive lights (Create emissive light at object): the object each follows (its image, size and angle, read every
	// frame); colour: -1 = the image's average, -2 = each part its own (the light then white), 0 = none (the light's own)
	struct Emitter { long objFixed = 0; int color = -1; int lastImg = -1; float w = 0, h = 0, angle = 0; };
	std::map<int, Emitter> emitters;
	// Other extensions' objects that cast shadows through their collision mask (Fusion's GetRunObjectCollisionMask),
	// kept as tiles of 16 x 16 grid cells (one bit per cell) so changes are patched tile by tile
	struct ExtCaster {
		int layer = 0;
		int gridLayer = 0;                       // the grid layer its cells are on (its Lumen layer, or a short one: heights)
		int ox = 0, oy = 0, w = 0, h = 0;        // where the mask lies (frame pixels) and its size; a change re-reads it all
		int gx0 = 0, gy0 = 0, tilesX = 0, tilesY = 0;
		std::vector<std::array<std::uint64_t, 4>> tiles;   // solid cells per tile
		int cursor = 0;                          // re-check: next tile
		double quota = 0;                        // re-check pacing: tiles that may still be checked (carried over)
		int nearTiles = 0;                       // tiles within some light's reach, last frame
		bool read = false;                       // read completely once
		std::string note = "not read yet";
		long solidCells = 0;
	};
	std::map<long, ExtCaster> extCasters;        // by object (Fixed value)
	int extGuard = 0, animGuard = 0;            // crash guards: 0 not used yet, 1 tried, 2 confirmed, -1 off (crashed before)
	std::map<int, void*> extMaskFns;             // per object type: the extension's GetRunObjectCollisionMask (null: not found)
	std::map<int, std::string> extMaskWhy;
	std::string kpjNote = "extension table not checked";
	std::string extLastNote = "none";        // what the last \"Make X cast shadows\" on an object found (DebugInformation)
	double extRecheckMs = 0.25, lastExtMs = 0;
	int precisionRequested = 2;              // Shadow precision (px) asked for
	std::string precisionNote = "shadow precision 2 px";         // (light id, 0 = mask / 1 = projection)
	// light images read from Fusion's image bank, by (image number, quality); the least recently used that no light holds
	// are let go when imageCacheBytes is over imageCacheLimit
	struct CachedImage { std::shared_ptr<const lumen::LightImage> im; std::uint64_t used = 0; std::size_t bytes = 0; };
	std::map<std::pair<int, int>, CachedImage> imageCache;
	std::size_t imageCacheBytes = 0, imageCacheLimit = (std::size_t)32 << 20;
	std::uint64_t imageTick = 0; long imagesLetGo = 0;
	std::uint64_t imageUid = 0;
	std::string imageNote = "none";
	double gpuFusionMs = 0, gpuOwnMs = 0;   // GPU method: the pass split into Fusion's BeginRendering/EndRendering and Lumen's part
	double gpuPrepMs = 0;            // GPU method: building the frame description (rays, obstacle map) on the CPU

	LumenState(int fw, int fh, const lumen::Engine::Settings& s) : engine(fw, fh, s), frameW(fw), frameH(fh) {}
	~LumenState();
};

// Light amounts: copies the bounced light and light spill back from the graphics card when asked (see LumenExt.cpp).
void lumenSyncGpuGrids(LumenState& S);


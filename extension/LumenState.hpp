// Lumen: per-object runtime state. Included by Extension.hpp (patched in by ci/assemble.py).
// Deliberately free of Fusion/DarkEdif types so it can be included anywhere.
#pragma once
#include "lumen.hpp"
#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

struct LumenGfx;   // the graphics card objects; defined in LumenGfx.hpp
// (deleted where LumenGfx is complete: the DarkEdif sources that include this header do not see it)
struct LumenGfxDelete { void operator()(LumenGfx* g) const; };

class Extension;

struct LumenState {
	lumen::Engine engine;
	std::unique_ptr<LumenGfx, LumenGfxDelete> gfx;   // made at the first drawing (prepareGfx)
	// Backdrop obstacles, read from Fusion's background collision mask (see LumenExt_Backdrops.inl)
	bool backdropObstacles = true;   // the "Backdrops cast shadows" property, or Set shadows on backdrop obstacles
	bool backdropReset = true;       // clear and read again on the next Handle
	int backdropFusionLayer = -1;    // Fusion layer index, -1 = all layers
	bool backdropPlatforms = true;   // platform backdrops cast shadows too
	long backdropBudget = 20000;     // collision tests per tick at most
	double backdropRecheckMs = 0.25; // time per frame for looking at read backdrops again (0 = never)
	// Backdrops are looked at again in light reach once per recheckSweepSec, within the time cap; a calm scene then costs
	// a few tiles a frame instead of the whole cap.
	double recheckSweepSec = 0.5;
	std::chrono::steady_clock::time_point bdLastRecheck{};
	double bdRecheckMs = 0, bdTestUs = 0;   // last re-check's time; measured cost of one Fusion collision test
	std::string backdropStatus = "waiting";
	lumen::IRect bdBase{ 0, 0, 0, 0 };  // where backdrops can be read (the frame with the total mask, else the window)
	std::vector<int> bdLayers;               // Fusion layers read for backdrop shadows (-1 = all in one test)
	std::string bdLayerNote = "all layers";
	int backdropMeaning = 0;         // what TRUE from Fusion's mask test means: 0 = detect, 1 = obstacle, 2 = free
	int bdTrueMeans = 0;             // in use: 1 = obstacle, -1 = free (detected), -2 = free (assumed), 0 = not decided
	std::string bdMeaningNote = "not decided";
	lumen::BackdropScanner scanner;
	// Drawing (LumenHandle calculates, LumenDisplay draws; see LumenExt.cpp)
	bool lightmapChanged = true;     // the engine has a new picture: draw it on the graphics card before showing it
	bool forceRedraw = true;         // ask Fusion to redraw even if nothing changed
	int winW = 640, winH = 480;
	int objW = 0, objH = 0;          // size last given to the run object (manual display needs one)
	int frameW = 0, frameH = 0;
	int lastCamX = -999999, lastCamY = -999999;
	// Shadow shapes: casters follow the object's transparency when possible (see LumenExt_Casters.inl)
	int shapeMode = 1;                 // 1 = silhouette from the object's image, 0 = bounding box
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
	// Lights created whose "On light created" has not run yet: the number sent along with it, the light, the frame
	struct Created { long ticket; int id; long frame; };
	std::deque<Created> created;
	unsigned createdCount = 0;
	int lastLightId = 0, nextAutoId = 1;
	// What new lights start with: white, center fade 1 (even), depth into walls 16 px. Not properties: "On light created"
	// sets other starting values.
	std::uint32_t defaultColor = 0xFFFFFF;   // 0xRRGGBB
	float defaultFalloff = 1, defaultEdge = 16;
	long logFilesWritten = 0;                // Create log file: how many, the last one and when
	std::wstring logPath;
	std::chrono::steady_clock::time_point logAt{};
	std::chrono::steady_clock::time_point clockAt{};   // last Handle, for the engine's clock
	std::string lastError;
	bool sendErrors = false;         // the property "Send errors to output window" (see report)
	std::set<std::string> sentErrors;       // the messages sent since the frame started, each once per event
	const Extension* ext = nullptr;         // asked for the number of the running event; null while the object is being made
	bool outsideEvents = false;             // in Handle or Display (see OutsideEvents)
	std::vector<std::string> toSend;        // waiting for the next Handle
	// Times in ms: the whole Handle, its light calculation, the graphics card pass (in Display) and the whole Display
	double handleMs = 0, calcMs = 0, gpuMs = 0, drawMs = 0;
	double gpuPrepMs = 0;            // building the frame description (rays, obstacle map) on the processor
	double gpuFusionMs = 0;                 // Fusion sending what it holds back, before the light is laid over it (sendWaiting)
	long gpuPasses = 0;
	// Light calculation frame skipping: after an expensive update up to frameSkipMax frames reuse the last picture
	int frameSkipMax = 3;
	int skipLeft = 0;                // frames still to skip
	long framesSkipped = 0;
	lumen::View handleView;           // the view LumenHandle rendered (LumenDisplay catches up with it)
	bool handleRendered = false;      // LumenHandle rendered this frame (not skipped): LumenDisplay catches up
	std::uint64_t movesAtHandle = 0;  // the engine's movesVersion as LumenHandle started (frame skipping)
	bool handleSkipped = false;       // LumenHandle skipped the light calculation: LumenDisplay still catches up with moves
	long displayCatchUps = 0;         // frames where objects moved after Handle and Display updated their lights and shadows
	lumen::GpuBloom bloom;            // strength, from and size as set (showBloom fills in the rest)
	long handles = 0, draws = 0;      // Handle() and Display() calls that drew (DebugInformation)
	int frameSurfaceChanges = 0;
	// What Lumen costs the machine, measured per second (DebugInformation "hardware", and warnings when something is too much)
	struct Hardware {
		std::chrono::steady_clock::time_point windowStart{};
		int windows = 0;                         // completed one-second windows (warnings wait for the start-up to pass)
		double cpuSum = 0, cpuMax = 0; long frames = 0;
		double cpuAvg = 0, cpuWorst = 0;         // ms per frame over the last full second
		std::uint64_t gpuBytes = 0, gpuWindow = 0; long passes = 0, passesWindow = 0;
		double gpuMBps = 0, gpuKBPerPass = 0, passesPerSec = 0;
		std::string warnings;
	} hw;
	// Light images (masks, projections): each light slot plays its own copy of an animation, or follows an object's image.
	// Keyed by (light, kind x 2 + slot), kind 0 = mask, 1 = projection. Frames are taken from imageCache when shown (so
	// the cache can let go of frames not shown).
	struct ImagePlayer {
		std::vector<int> imageIds;                                    // the animation's frames (image numbers)
		int quality = 2;                                              // 0..4 (lumen::kLightImageSizes)
		double fps = 0; bool loop = true; int startFrame = 0;
		double start = 0;                                             // the engine's clock when it started
		bool follow = false; long objFixed = 0; int lastImg = 0;       // animation not readable: follow the object's own image
		int current = -1;                                             // frame shown now
	};
	std::map<std::pair<int, int>, ImagePlayer> imagePlayers;
	// Emissive lights (Create emissive light at object): the object each follows (its image, size and angle, read every
	// frame); colour: -1 = the image's average, -2 = each part its own (the light then white), 0 = none (the light's own)
	struct Emitter {
		long objFixed = 0; int color = -1; int lastImg = -1; float w = 0, h = 0, angle = 0;
		// another extension's object (no image of its own): the shape comes from its collision mask, read again when the
		// mask it returns changes (another address or size)
		const void* lastMask = nullptr; int maskW = 0, maskH = 0;
		std::shared_ptr<const lumen::LightImage> maskImg;
	};
	std::map<int, Emitter> emitters;
	// Other extensions' objects that cast shadows through their collision mask (Fusion's GetRunObjectCollisionMask),
	// kept as tiles of 16 x 16 grid cells (one bit per cell) so changes are patched tile by tile
	struct ExtCaster {
		int layer = 0;
		int gridLayer = 0;                       // the grid layer its cells are on (its Lumen layer, or a short one: heights)
		int ox = 0, oy = 0, w = 0, h = 0;        // where the mask lies (frame pixels) and its size; a change re-reads it all
		int gx0 = 0, gy0 = 0, tilesX = 0, tilesY = 0;
		std::vector<std::array<std::uint64_t, 4>> tiles;   // solid cells per tile
		// the mask as last seen: comparing with it finds a change in the frame it is made
		std::vector<std::uint8_t> seen; int stride = 0;
		std::vector<std::uint8_t> changed;       // per tile: 1 = its part of the mask changed and it is still to be read
		std::vector<int> toRead;                 // (those tiles)
		int cursor = 0;                          // the tile row to go on comparing at (when the time was up)
		int nearTiles = 0;                       // tiles within some light's reach, last frame
		bool read = false;                       // read completely once
		std::string note = "not read yet";
		long solidCells = 0;
	};
	std::map<long, ExtCaster> extCasters;        // by object (Fixed value)
	std::map<long, int> objectLayers;            // Set object Lumen layer on objects that cast no shadow yet (Fixed value -> layer)
	std::map<int, void*> extMaskFns;             // per object type: the extension's GetRunObjectCollisionMask (null: not found)
	std::map<int, std::string> extMaskWhy;
	std::string kpjNote = "extension table not checked";
	std::string extLastNote = "none";        // what the last \"Make X cast shadows\" on an object found (DebugInformation)
	double extRecheckMs = 0.25, lastExtMs = 0;
	int precisionRequested = 2;              // Shadow precision (px) asked for
	std::string precisionNote = "shadow precision 2 px";
	// light images read from Fusion's image bank, by (image number, quality); the least recently used that no light holds
	// are let go when imageCacheBytes is over imageCacheLimit
	struct CachedImage { std::shared_ptr<const lumen::LightImage> im; std::uint64_t used = 0; std::size_t bytes = 0; };
	std::map<std::pair<int, int>, CachedImage> imageCache;
	std::size_t imageCacheBytes = 0, imageCacheLimit = (std::size_t)32 << 20;
	std::uint64_t imageTick = 0; long imagesLetGo = 0;
	std::uint64_t imageUid = 0;
	std::string imageNote = "none";

	LumenState(int fw, int fh, const lumen::Engine::Settings& s) : engine(fw, fh, s), frameW(fw), frameH(fh) {}
	~LumenState();
};

// Light amounts: copies the bounced light and light spill back from the graphics card when asked (LumenExt_Output.inl).
void lumenSyncGpuGrids(LumenState& S);


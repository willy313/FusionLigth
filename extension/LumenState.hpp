// Lumen: per-object runtime state. Included by Extension.hpp (patched in by ci/assemble.py).
// Deliberately free of Fusion/DarkEdif types so it can be included anywhere.
#pragma once
#include "lumen.hpp"
#include <map>
#include <memory>
#include <string>

struct LumenGfx;   // Fusion surfaces; defined in LumenExt.cpp

struct LumenState {
	lumen::Engine engine;
	LumenGfx* gfx = nullptr;
	bool backdropObstacles = true;   // reserved: backdrops cannot be read safely yet
	bool maskDirty = true;           // lightmap changed; rewrite the alpha surface before drawing
	bool forceRedraw = true;
	int winW = 640, winH = 480;
	int objW = 0, objH = 0;          // size last given to the run object (manual display needs one)
	int frameW = 0, frameH = 0;
	int lastCamX = -999999, lastCamY = -999999;
	// Blit options set by the debug action: -1 = the method's own default, 0 = off, 1 = on
	int optTransparent = -1, optCopyAlpha = -1, optSmooth = -1;
	bool testPattern = false;        // draw the blend test pattern instead of the lighting
	bool invertBlend = false;        // rectangles strategy: flips the Blend coefficient direction
	int strategy = -1;               // how darkness reaches the screen; -1 = not chosen yet (see LumenExt.cpp)
	int forcedStrategy = -1;         // set by the debug action; -1 = automatic
	bool strategyConfirmed = false;  // the first complete draw with this strategy has finished
	// Shadow shapes: casters follow the object's transparency when possible (see LumenExt.cpp)
	int shapeMode = 1;                 // 1 = silhouette from the object's image, 0 = bounding box
	int shapeState = 0;                // 0 not used yet, 1 in use (awaiting confirmation), 2 confirmed, 3 disabled after a crash
	bool shapeExtracted = false;       // at least one image mask has been read
	bool maskLsbFirst = false;         // layout of Fusion's 1-bit collision masks: false = leftmost pixel is the high bit
	bool maskInvert = false;           // true = a set bit means transparent
	int shapeVersion = 0;              // bumped when the layout options change, so casters are stamped again
	int shapeMasks = 0;                // number of distinct image masks built
	std::map<int, std::shared_ptr<const lumen::PixelMask>> maskCache;   // by image bank ID; null = use the box
	int levels = 16;                 // rectangles method: number of darkness steps (fewer = fewer blits)
	int runCount = 0;                // rectangles strategy: number of blits per draw
	int lastLightId = 0, nextAutoId = 1;
	std::string lastError;
	std::wstring scratchW;           // backing store for text expressions
	double lastRenderMs = 0, lastMaskMs = 0;
	std::string pngTag;              // unique per object and process, so temp PNG files never collide
	int pngSerial = 0;               // PNG method: alternates two temp file names
	int alphaPitch = 0;

	LumenState(int fw, int fh, const lumen::Engine::Settings& s) : engine(fw, fh, s), frameW(fw), frameH(fh) {}
	~LumenState();
};

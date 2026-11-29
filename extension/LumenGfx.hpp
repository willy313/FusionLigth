// Lumen: the Fusion surfaces behind one Lumen object (see LumenExt.cpp). Separate from LumenState.hpp because it needs
// DarkEdif's Surface type; included by LumenExt.cpp and by the mock tests.
#pragma once
#include "Common.hpp"
#include "lumen_direct.hpp"
#include "lumen_gpu.hpp"
#include "lumen_soft.hpp"
#include <map>
#include <string>
#include <memory>
#include <utility>
#include <vector>

struct Run { int x0, x1, y0, y1, q; };   // lightmap cells [x0,x1) x [y0,y1), darkness level q (1..levels)

// Fusion surfaces made with cSurface::Create must be released with Delete() before they are freed (as DarkEdif does).
struct CSurfaceDelete { void operator()(cSurface* s) const { if (s) { s->Delete(); delete s; } } };

struct LumenGfx {
	std::unique_ptr<DarkEdif::Surface> mask;       // methods 0 and 1
	std::unique_ptr<DarkEdif::Surface> dot;        // method 2: 1x1 black
	int mw = 0, mh = 0;
	std::vector<Run> runs;               // method 2
	// methods 4 and 5 (one texture over the window)
	int texOriginX = 0, texOriginY = 0;  // frame pixel of the texture's top-left corner
	int lastOriginX = 0, lastOriginY = 0, lastMw = 0, lastMh = 0;   // lightmap window of the last upload
	std::vector<std::uint32_t> lastFull;            // ARGB content of the last upload (direct method)
	bool uploaded = false;               // something drawable exists
	std::unique_ptr<DarkEdif::Surface> frame;   // wrapper of Fusion's current frame surface (see frameSurface in LumenExt.cpp)
	void* frameSurf = nullptr;           // the cSurface it wraps
	// method 4, direct: a memory surface written row by row, blitted into a GPU texture (see writeDirect in LumenExt.cpp)
	std::unique_ptr<cSurface, CSurfaceDelete> directMem;
	std::unique_ptr<DarkEdif::Surface> directTex;
	int directW = 0, directH = 0, directSrcX = 0, directSrcY = 0;
	bool directColour = false;           // the colour buffer holds colour (else plain black)
	int directBlitMode = -1;             // which copy into the texture Fusion accepted: 0 with copy-alpha, 1 plain, -1 not yet
	lumen::RowLayout colourRows, alphaRows;
	std::string directNote = "not used";
	// method 5, gpu: the Direct3D 11 renderer and the Fusion render target it draws into (see writeGpu in LumenExt.cpp)
	std::unique_ptr<lumen::GpuRenderer> gpu;
	std::unique_ptr<cSurface, CSurfaceDelete> gpuRT;
	// Standard display mode: Lumen blends into the frame's pixels itself
	lumen::SoftCompositor soft;
	int softLayout = 0;                  // 0 = not measured yet, 1 = known, -1 = cannot be used
	bool softTopDown = true; int softR = 2, softG = 1, softB = 0;
	std::string softNote = "not used";
	long softComposes = -1;              // the engine's compose count at the last soft draw
	int gpuW = 0, gpuH = 0;
	std::string gpuNote = "not used";
};


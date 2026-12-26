// Lumen: the graphics objects behind one Lumen object (see LumenExt_Output.inl). Separate from LumenState.hpp because it
// needs Fusion's surface types; included by LumenExt.cpp and by the mock tests.
#pragma once
#include "Common.hpp"
#include "lumen_gpu.hpp"
#include <memory>
#include <string>

// The Direct3D 11 renderer (lumen_gpu_d3d11.cpp). device: ID3D11Device*, context: ID3D11DeviceContext* (from Fusion's
// GetDriverInfo). Null and the reason in error if it cannot start.
std::unique_ptr<lumen::GpuRenderer> createD3D11Renderer(void* device, void* context, std::string& error);

// Fusion surfaces made with cSurface::Create must be released with Delete() before they are freed (as DarkEdif does).
struct CSurfaceDelete { void operator()(cSurface* s) const { if (s) { s->Delete(); delete s; } } };

struct LumenGfx {
	// The Direct3D 11 renderer (lumen_gpu_d3d11.cpp) and the Fusion render-target texture it draws the lightmap into, which
	// is then stretched over the window.
	std::unique_ptr<lumen::GpuRenderer> gpu;
	std::unique_ptr<cSurface, CSurfaceDelete> target;
	int targetW = 0, targetH = 0;
	bool failed = false;                 // the renderer could not start (not Direct3D 11): Lumen draws nothing
	std::string note = "not started";    // what happened (DebugInformation)
	// What was drawn last: the lightmap's size in lightmap pixels and the frame pixel of its top-left corner.
	int mw = 0, mh = 0;
	int texOriginX = 0, texOriginY = 0;
	int pixel = 2;                       // window pixels per lightmap pixel, as drawn
	bool dots = false;                   // drawn with dithering: shown unsmoothed
	std::unique_ptr<cSurface, CSurfaceDelete> flusher;   // a tiny surface: makes Fusion send what it holds back (showBloom)
	// How Fusion mixes the lightmap with the frame (measureBlend): colours multiplied by their alpha (as seen in Fusion with
	// Direct3D 11) until measured otherwise.
	bool premultiplied = true; int blendTries = 0; std::string blendNote = "not measured";
	bool bloomOn = false; int bloomFails = 0; std::string bloomNote = "off";   // bloom (showBloom)
	bool drawn = false;                  // something drawable exists
	// Fusion's current frame surface, wrapped (see frameSurface in LumenExt.cpp)
	std::unique_ptr<DarkEdif::Surface> frame;
	void* frameSurf = nullptr;           // the cSurface it wraps
};

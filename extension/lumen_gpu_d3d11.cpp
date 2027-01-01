// Lumen: the Direct3D 11 renderer behind the GPU drawing method. It uses Fusion's own device and context (from
// cSurface::GetDriverInfo): the lightmap into textures of its own, then that over Fusion's frame. Every piece of pipeline
// state it touches is saved first and restored afterwards, so Fusion's own drawing is not disturbed.
// Kept apart from LumenExt.cpp so <d3d11.h> never meets the Fusion headers.
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include "lumen_gpu.hpp"
#include <cstring>
#include <algorithm>
#include "lumen_gpu_vs.h"   // g_LumenVS: compiled from shaders/lumen_gpu.hlsl by ci/assemble.py
#include "lumen_gpu_ps.h"   // g_LumenPS
#include "lumen_gpu_ray_vs.h"   // g_LumenRayVS: the ray pass
#include "lumen_gpu_ray_ps.h"   // g_LumenRayPS
#include "lumen_gpu_rayh_ps.h"  // g_LumenRayHeightsPS: the ray pass with heights (short shadows into a second target)
#include "lumen_gpu_giseed_ps.h"   // g_LumenGISeedPS: global illumination, seeds
#include "lumen_gpu_gistep_ps.h"   // g_LumenGIStepPS: global illumination, one spreading step
#include "lumen_gpu_giblur_ps.h"   // g_LumenGIBlurPS: global illumination, smoothing
#include "lumen_gpu_arseed_ps.h"   // g_LumenAreaSeedPS: area lights, seeds
#include "lumen_gpu_arstep_ps.h"   // g_LumenAreaStepPS: area lights, one walking step
#include "lumen_gpu_arblur_ps.h"   // g_LumenAreaBlurPS: area lights, smoothing
#include "lumen_gpu_depthcol_ps.h" // g_LumenDepthColumnPS: the walls' depth map, down the columns
#include "lumen_gpu_depthrow_ps.h" // g_LumenDepthRowPS: ... and across the rows
#include "lumen_gpu_depthsm_ps.h"  // g_LumenDepthSmoothPS: ... and its smoothing
#include "lumen_show_ps.h"          // g_LumenShowPS: the lightmap onto the frame (shaders/lumen_show.hlsl)
#include "lumen_bloom_down_ps.h"    // g_LumenBloomDownPS: bloom (shaders/lumen_bloom.hlsl), smaller
#include "lumen_bloom_up_ps.h"      // g_LumenBloomUpPS: ... added up again
#include "lumen_bloom_ps.h"         // g_LumenBloomPS: ... over the picture
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace lumen {
namespace {

template<class T> void release(T*& p) { if (p) { p->Release(); p = nullptr; } }

struct FrameCB {
	float originX, originY, pixel, cell;
	float ambient, soft; UINT lightCount, tint;
	float ambR, ambG, ambB, frameW;
	INT maskX, maskY, maskW, maskH;
	float backdropHeight; UINT heights; float fxOn, shortMax;   // fxOn: 1 = cbFx_ holds the haze streaks and dust (b5); shortMax: the tallest short caster
	UINT flareCount;                 // lens flares in cbFlare_ (b6; 0: not bound)
	INT depthX, depthY, depthSteps;  // the walls' depth map (0 steps: not made)
	INT depthScale; float depthSmooth; INT dither; float frameH;
};
static_assert(sizeof(FrameCB) == 112, "matches cbuffer Frame");
struct LightCB {
	float x, y, radius, brightness;
	float falloff, edge, rays; UINT own;     // rays: the count + 4096 x the light's height (whole pixels, below 4096); own: OwnCells::pack
	UINT color, solidMask, shape; float softness;
	float p0, p1, cosR, sinR;
};
static_assert(sizeof(LightCB) == 64, "matches struct LightData");
static_assert(sizeof(LightCB) * kGpuMaxLights <= 65536, "a constant buffer holds at most 64 KB");
struct RayCB {
	UINT texW, texH, pad0, pad1;
	UINT rows[kGpuMaxLights];
};
static_assert(sizeof(RayCB) == 16 + 4 * kGpuMaxLights, "matches cbuffer Rays");
struct GiCB {
	INT giX, giY, giW, giH;
	float cell, strength, decay, decayDiag;
	float depth, decayKnight, depthFade, pad;
};
static_assert(sizeof(GiCB) == 48, "matches cbuffer GI");
struct ArCB {
	INT arX, arY, arW, arH;
	float cell, fade, depth, on;
	float now, depthFade, outside, pad;   // outside: 1 = light spill may walk outside the frame
};
static_assert(sizeof(ArCB) == 48, "matches cbuffer Area");

// The pipeline state this renderer changes, saved before drawing and put back afterwards.
struct SavedState {
	ID3D11InputLayout* layout = nullptr; D3D11_PRIMITIVE_TOPOLOGY topo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
	ID3D11VertexShader* vs = nullptr; ID3D11PixelShader* ps = nullptr; ID3D11GeometryShader* gs = nullptr;
	ID3D11Buffer* psCB[7] = { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr }; ID3D11Buffer* vsCB[3] = { nullptr, nullptr, nullptr }; ID3D11ShaderResourceView* psSRV[19] = {}; ID3D11SamplerState* psSmp[2] = {};
	ID3D11RasterizerState* rs = nullptr; D3D11_VIEWPORT vp[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]; UINT vpCount = 0;
	ID3D11BlendState* bs = nullptr; FLOAT blendFactor[4] = { 0, 0, 0, 0 }; UINT sampleMask = 0xFFFFFFFF;
	ID3D11DepthStencilState* dss = nullptr; UINT stencilRef = 0;
	ID3D11RenderTargetView* rtv = nullptr; ID3D11DepthStencilView* dsv = nullptr;
	void save(ID3D11DeviceContext* c) {
		c->IAGetInputLayout(&layout); c->IAGetPrimitiveTopology(&topo);
		c->VSGetShader(&vs, nullptr, nullptr); c->PSGetShader(&ps, nullptr, nullptr); c->GSGetShader(&gs, nullptr, nullptr);
		c->PSGetConstantBuffers(0, 7, psCB); c->VSGetConstantBuffers(0, 3, vsCB); c->PSGetShaderResources(0, 19, psSRV); c->PSGetSamplers(0, 2, psSmp);
		c->RSGetState(&rs); vpCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE; c->RSGetViewports(&vpCount, vp);
		c->OMGetBlendState(&bs, blendFactor, &sampleMask); c->OMGetDepthStencilState(&dss, &stencilRef);
		c->OMGetRenderTargets(1, &rtv, &dsv);
	}
	void restore(ID3D11DeviceContext* c) {
		c->IASetInputLayout(layout); c->IASetPrimitiveTopology(topo);
		c->VSSetShader(vs, nullptr, 0); c->PSSetShader(ps, nullptr, 0); c->GSSetShader(gs, nullptr, 0);
		c->PSSetConstantBuffers(0, 7, psCB); c->VSSetConstantBuffers(0, 3, vsCB); c->PSSetShaderResources(0, 19, psSRV); c->PSSetSamplers(0, 2, psSmp);
		c->RSSetState(rs); if (vpCount) c->RSSetViewports(vpCount, vp);
		c->OMSetBlendState(bs, blendFactor, sampleMask); c->OMSetDepthStencilState(dss, stencilRef);
		c->OMSetRenderTargets(1, &rtv, dsv);
		release(layout); release(vs); release(ps); release(gs); for (auto& b : psCB) release(b); release(vsCB[0]); release(vsCB[1]); release(vsCB[2]);
		for (auto& v : psSRV) release(v); for (auto& v : psSmp) release(v); release(rs); release(bs); release(dss); release(rtv); release(dsv);
	}
};

#include "lumen_show_d3d11.inl"
#include "lumen_bloom_d3d11.inl"

class D3D11Renderer final : public GpuRenderer {
public:
	D3D11Renderer(ID3D11Device* d, ID3D11DeviceContext* c) : dev_(d), ctx_(c) { dev_->AddRef(); ctx_->AddRef(); }
	~D3D11Renderer() override {
		release(frameRtv_);
		release(vs_); release(ps_); release(rayVs_); release(rayPs_); release(cbFrame_); release(cbLights_); release(cbFx_); release(cbFlare_); release(cbRays_); release(rs_); release(dss_);
		release(hitsRtv_); release(giSeedPs_); release(giStepPs_); release(giBlurPs_); release(cbGi_);
		release(depthColPs_); release(depthRowPs_); release(depthSmPs_);
		for (int i = 0; i < 2; ++i) { release(dpRtv_[i]); release(dpSrv_[i]); release(dpTex_[i]); }
		release(arSeedPs_); release(arStepPs_); release(arBlurPs_); release(cbAr_);
		for (int i = 0; i < 2; ++i) { release(arRtv_[i]); release(arSrv_[i]); release(arTex_[i]); }
		release(regSrv_); release(regTex_); release(prevSrv_); release(prevTex_); release(timeSrv_); release(timeTex_);
		for (int i = 0; i < 2; ++i) { release(giRtv_[i]); release(giSrv_[i]); release(giTex_[i]); }
		release(hitsTex_); release(hitsSrv_); release(maskTex_); release(maskSrv_);
		release(rayHPs_); release(shortTex_); release(shortSrv_); release(shTex_); release(shSrv_); release(shRtv_);
		release(tilesTex_); release(tilesSrv_); release(indexBuf_); release(indexSrv_);
		for (auto& A : arrays_) { release(A.srv); release(A.tex); }
		release(layersSrv_); release(layersBuf_); release(wrapSmp_); release(clampSmp_);
		for (Timer& t : timers_) { release(t.disjoint); release(t.begin); release(t.end); }
		release(giBack_.stage); release(spillBack_.stage);
		release(ctx_); release(dev_);
	}

	bool noteFrame() override {
		release(frameRtv_);
		ctx_->OMGetRenderTargets(1, &frameRtv_, nullptr);
		UINT n = 1; frameVp_ = {};
		ctx_->RSGetViewports(&n, &frameVp_);
		if (!n || frameVp_.Width < 1 || frameVp_.Height < 1) release(frameRtv_);
		return frameRtv_ != nullptr;
	}
	void doneWithFrame() override { release(frameRtv_); }     // (not kept: Fusion remakes its frame when the window's size changes)
	bool showLight(const GpuPlace& p, std::string& err) override {
		if (frameRtv_ && (p.frameW != noteW_ || p.frameH != noteH_ || frameVp_.Width != noteVp_.Width || frameVp_.Height != noteVp_.Height || frameVp_.TopLeftX != noteVp_.TopLeftX || frameVp_.TopLeftY != noteVp_.TopLeftY)) {
			noteW_ = p.frameW; noteH_ = p.frameH; noteVp_ = frameVp_;       // (DebugInformation: how Fusion's window coordinates lie on it)
			frameNote_ = std::to_string((int)p.frameW) + "x" + std::to_string((int)p.frameH) + " shown at " + std::to_string((int)frameVp_.TopLeftX) + "," + std::to_string((int)frameVp_.TopLeftY) + " " +
				std::to_string((int)frameVp_.Width) + "x" + std::to_string((int)frameVp_.Height);
		}
		return onFrame([&] { return show_.draw(ctx_, vs_, frameRtv_, frameVp_, p, err); }, err);
	}
	bool bloom(const GpuBloom& b, std::string& err) override {
		if (b.strength <= 0) { bloom_.freeTextures(); return true; }
		return onFrame([&] { return bloom_.draw(ctx_, vs_, frameRtv_, frameVp_, b, err); }, err);
	}

	bool init(std::string& err) {
		level_ = dev_->GetFeatureLevel();
		if (level_ < D3D_FEATURE_LEVEL_10_0) { err = "the graphics card is below Direct3D 10 level"; return false; }
		if (FAILED(dev_->CreateVertexShader(g_LumenVS, sizeof(g_LumenVS), nullptr, &vs_))) { err = "vertex shader not created"; return false; }
		if (FAILED(dev_->CreatePixelShader(g_LumenPS, sizeof(g_LumenPS), nullptr, &ps_))) { err = "pixel shader not created"; return false; }
		// ray pass (optional: without it the processor casts the rays)
		rayOk_ = SUCCEEDED(dev_->CreateVertexShader(g_LumenRayVS, sizeof(g_LumenRayVS), nullptr, &rayVs_)) &&
		         SUCCEEDED(dev_->CreatePixelShader(g_LumenRayPS, sizeof(g_LumenRayPS), nullptr, &rayPs_));
		// heights (optional: without them short casters count as full height on the graphics card)
		heightsOk_ = SUCCEEDED(dev_->CreatePixelShader(g_LumenRayHeightsPS, sizeof(g_LumenRayHeightsPS), nullptr, &rayHPs_));
		D3D11_BUFFER_DESC bd = {};
		bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		bd.ByteWidth = sizeof(FrameCB);
		if (FAILED(dev_->CreateBuffer(&bd, nullptr, &cbFrame_))) { err = "constant buffer not created"; return false; }
		{   // written with Map (only the lights in use), not uploaded whole: 1024 lights would be 48 KB every pass
			D3D11_BUFFER_DESC ld = {};
			ld.Usage = D3D11_USAGE_DYNAMIC; ld.BindFlags = D3D11_BIND_CONSTANT_BUFFER; ld.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
			ld.ByteWidth = sizeof(LightCB) * kGpuMaxLights;
			if (FAILED(dev_->CreateBuffer(&ld, nullptr, &cbLights_))) { err = "light buffer not created"; return false; }
		}
		bd.ByteWidth = sizeof(RayCB);
		if (rayOk_ && FAILED(dev_->CreateBuffer(&bd, nullptr, &cbRays_))) rayOk_ = false;
		// global illumination (optional: without it the lights work as before)
		bd.ByteWidth = sizeof(GiCB);
		giOk_ = SUCCEEDED(dev_->CreatePixelShader(g_LumenGISeedPS, sizeof(g_LumenGISeedPS), nullptr, &giSeedPs_)) &&
		        SUCCEEDED(dev_->CreatePixelShader(g_LumenGIStepPS, sizeof(g_LumenGIStepPS), nullptr, &giStepPs_)) &&
		        SUCCEEDED(dev_->CreatePixelShader(g_LumenGIBlurPS, sizeof(g_LumenGIBlurPS), nullptr, &giBlurPs_)) &&
		        SUCCEEDED(dev_->CreateBuffer(&bd, nullptr, &cbGi_));
		// area lights (optional, like global illumination)
		bd.ByteWidth = sizeof(ArCB);
		arOk_ = SUCCEEDED(dev_->CreatePixelShader(g_LumenAreaSeedPS, sizeof(g_LumenAreaSeedPS), nullptr, &arSeedPs_)) &&
		        SUCCEEDED(dev_->CreatePixelShader(g_LumenAreaStepPS, sizeof(g_LumenAreaStepPS), nullptr, &arStepPs_)) &&
		        SUCCEEDED(dev_->CreatePixelShader(g_LumenAreaBlurPS, sizeof(g_LumenAreaBlurPS), nullptr, &arBlurPs_)) &&
		        SUCCEEDED(dev_->CreateBuffer(&bd, nullptr, &cbAr_));
		// the walls' depth map (optional: without it bounced light, area light and light spill end at the walls)
		depthOk_ = SUCCEEDED(dev_->CreatePixelShader(g_LumenDepthColumnPS, sizeof(g_LumenDepthColumnPS), nullptr, &depthColPs_)) &&
		           SUCCEEDED(dev_->CreatePixelShader(g_LumenDepthRowPS, sizeof(g_LumenDepthRowPS), nullptr, &depthRowPs_)) &&
		           SUCCEEDED(dev_->CreatePixelShader(g_LumenDepthSmoothPS, sizeof(g_LumenDepthSmoothPS), nullptr, &depthSmPs_));
		D3D11_RASTERIZER_DESC rd = {};
		rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE;
		if (FAILED(dev_->CreateRasterizerState(&rd, &rs_))) { err = "rasterizer state not created"; return false; }
		D3D11_DEPTH_STENCIL_DESC dd = {};
		dd.DepthEnable = FALSE; dd.StencilEnable = FALSE; dd.DepthFunc = D3D11_COMPARISON_ALWAYS; dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
		if (FAILED(dev_->CreateDepthStencilState(&dd, &dss_))) { err = "depth state not created"; return false; }
		// GPU timing (optional: without it everything else works)
		for (Timer& t : timers_) {
			D3D11_QUERY_DESC qd = {}; qd.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
			if (FAILED(dev_->CreateQuery(&qd, &t.disjoint))) break;
			qd.Query = D3D11_QUERY_TIMESTAMP;
			if (FAILED(dev_->CreateQuery(&qd, &t.begin)) || FAILED(dev_->CreateQuery(&qd, &t.end))) break;
		}
		{   // light images: samplers (linear, between levels; repeating, or edges stretched). The arrays are made when used.
			D3D11_SAMPLER_DESC sd = {};
			sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR; sd.MaxLOD = D3D11_FLOAT32_MAX; sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
			sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
			if (FAILED(dev_->CreateSamplerState(&sd, &wrapSmp_))) { err = "light image sampler not created"; return false; }
			// untiled: the edge pixels carry on (outside the image the shader takes it as transparent; a transparent
			// border would blend into the edge pixels and let a line of light through a mask that covers the light)
			sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
			if (FAILED(dev_->CreateSamplerState(&sd, &clampSmp_))) { err = "light image sampler not created"; return false; }
		}
		return ensureHits(16, err) && ensureMask(1, 1, err);
	}

	double gpuMs() const override { return gpuMs_; }
	std::uint64_t lastPassBytes() const override { return passBytes_; }
	bool canCastRays() const override { return rayOk_; }
	std::uint64_t memoryBytes() const override {
		return (std::uint64_t)kGpuRayRow * hitsRows_ * 4 + (std::uint64_t)maskW_ * maskH_ * 2 + (std::uint64_t)tilesW_ * tilesH_ * 8 +
			(std::uint64_t)indexCap_ * 2 + sizeof(FrameCB) + sizeof(LightCB) * kGpuMaxLights + (cbFx_ ? sizeof(float) * 16 * kGpuMaxLights : 0) + (cbFlare_ ? sizeof(float) * 4 * (1 + 2 * kGpuMaxFlares) : 0) + imageBytes() + (std::uint64_t)layersCap_ * 16 + (std::uint64_t)giW_ * giH_ * 8 * 2 + (std::uint64_t)arTexW_ * arTexH_ * 8 * 2 +
			show_.memoryBytes() + bloom_.memoryBytes() + (std::uint64_t)dpTexW_ * dpTexH_ * 8 * 2 +               // (the walls' depth map)
			(std::uint64_t)kGpuRayRow * shRows_ * kShortFloats * 4;   // (the short shadows' texture)
	}
	std::string stats() const override {
		return std::string(rayOk_ ? "ray pass ready" : "ray pass not available") + ", light rows recast on the card " + std::to_string(raysCast_) +
			", light images sent " + std::to_string(imageUploads_) + ", light image arrays " + std::to_string(imageBytes() >> 20) + " MB (grown " + std::to_string(imageArrayGrowths_) + " times)" + (imagesDropped_ ? ", images left out (graphics memory budget full) " + std::to_string(imagesDropped_) : std::string()) +
			", obstacle map sent whole " + std::to_string(maskFullUploads_) + " times, in pieces " + std::to_string(maskPartial_) +
			", area lights " + (!arOk_ ? std::string("not available") : arSteps_ ? std::to_string(arW_) + "x" + std::to_string(arH_) + " grid, " + std::to_string(arSteps_) + " steps" : std::string("none")) + (regUploads_ ? ", enclosed space fill sent " + std::to_string(regUploads_) + " times (" + std::to_string(regPartial_) + " in pieces, " + std::to_string(fadeFrames_) + " frames fading)" : std::string()) +
			", global illumination " + (!giOk_ ? std::string("not available") : giSteps_ ? std::to_string(giW_) + "x" + std::to_string(giH_) + " grid, " + std::to_string(giSteps_) + " steps" : std::string("off")) +
			(frameNote_.empty() ? std::string() : ", frame " + frameNote_) +
			(gridCopies_ ? ", grids read back for light amounts " + std::to_string(gridCopies_) + " times" : std::string());
	}

	std::string describe() const override {
		const char* lv = level_ >= D3D_FEATURE_LEVEL_11_0 ? "11" : level_ >= D3D_FEATURE_LEVEL_10_1 ? "10.1" : "10";
		return std::string("Direct3D 11, graphics level ") + lv;
	}

	bool render(const GpuFrame& f, std::string& err) override {
		if (renderPass(f, err)) return true;
		// A failed pass may have noted rays or walls as sent that never were: all of it goes again with the next one.
		rowIds_.assign(rowIds_.size(), -1); maskFilled_ = false;
		return false;
	}

private:
	// Draws on the frame noteFrame() found, and puts Fusion's pipeline state back.
	template <class Draw> bool onFrame(const Draw& draw, std::string& err) {
		if (!frameRtv_) { err = "no picture bound to draw on"; return false; }
		SavedState st;
		st.save(ctx_);
		ctx_->IASetInputLayout(nullptr);
		ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		ctx_->GSSetShader(nullptr, nullptr, 0);
		ctx_->RSSetState(rs_);
		ctx_->OMSetDepthStencilState(dss_, 0);
		const bool ok = draw();
		ID3D11ShaderResourceView* none[2] = { nullptr, nullptr };
		ctx_->PSSetShaderResources(0, 2, none);
		st.restore(ctx_);
		return ok;
	}
	bool renderPass(const GpuFrame& f, std::string& err) {
		if (f.width <= 0 || f.height <= 0) { err = "empty frame"; return false; }
		const int n = (int)(std::min)((size_t)kGpuMaxLights, f.lights.size());
		passBytes_ = 0;
		if (collect(giBack_, giOut_)) outFresh_ = true;           // grids copied back last frame for light amounts, if they are here
		if (collect(spillBack_, spillOut_)) outFresh_ = true;
		if (!ensureHits(n, err)) return false;
		// hits: one row per light. Rows of lights that moved (or whose obstacles changed) are recast by the ray pass when
		// the rays are on the graphics card, else uploaded from the processor's rays.
		rowIds_.resize(hitsRows_, -1); rowVersions_.resize(hitsRows_, 0);
		// heights: the short casters' map and per ray short shadows, made and sent only while heights are used; turning
		// them on sends every row again (each row then has its short shadows, or none)
		const bool heights = f.heights && heightsOk_ && ensureShortHits(hitsRows_);
		if (heights != heightsOn_) { heightsOn_ = heights; rowIds_.assign(hitsRows_, -1); maskFilled_ = false; }
		castRows_.clear();
		for (int i = 0; i < n; ++i) {
			const GpuLight& L = f.lights[i];
			if (rowIds_[i] == L.id && rowVersions_[i] == L.hitsVersion) continue;
			if (f.raysOnGpu) { if (L.rays > 0) castRows_.push_back((UINT)i); }
			else if (L.rays > 0 && L.hits) {
				D3D11_BOX box = { 0, (UINT)i, 0, (UINT)L.rays, (UINT)i + 1, 1 };
				ctx_->UpdateSubresource(hitsTex_, 0, &box, L.hits, (UINT)(L.rays * sizeof(float)), 0);
				passBytes_ += (std::uint64_t)L.rays * sizeof(float);
				if (heights && L.height > 0) {                  // its short shadows, or none (a row of no hits)
					const float* sh = L.shortHits;
					if (!sh) { shortNone_.assign((size_t)L.rays * kShortFloats, kGpuNoHit); sh = shortNone_.data(); }
					ctx_->UpdateSubresource(shTex_, 0, &box, sh, (UINT)(L.rays * kShortFloats * sizeof(float)), 0);
					passBytes_ += (std::uint64_t)L.rays * kShortFloats * sizeof(float);
				}
			}
			rowIds_[i] = L.id; rowVersions_[i] = L.hitsVersion;
		}
		if (f.raysOnGpu && !rayOk_) { err = "ray pass not available"; return false; }
		raysCast_ += (long)castRows_.size();
		// obstacle mask, when the grid changed
		const int mw = (std::max)(1, f.maskW), mh = (std::max)(1, f.maskH);
		if (!ensureMask(mw, mh, err)) return false;
		if (heights && !ensureShort(mw, mh)) { err = "heights texture not created"; return false; }
		const bool sendShort = heights && f.fillShort;
		auto shortBox = [&](int x, int y, int w, int h) {   // the short casters' map, the same cells as the mask
			shortStage_.resize((size_t)w * h);
			f.fillShort(x, y, w, h, shortStage_.data());
			D3D11_BOX box = { (UINT)x, (UINT)y, 0, (UINT)(x + w), (UINT)(y + h), 1 };
			ctx_->UpdateSubresource(shortTex_, 0, &box, shortStage_.data(), (UINT)(w * 4), 0);
			passBytes_ += (std::uint64_t)w * h * 4;
		};
		if (f.maskVersion != maskVersion_ || !maskFilled_) {
			// Only the changed boxes when this is the very next version of a mask we hold; otherwise all of it.
			// The cells are filled from the wall grids as they are sent (the engine keeps no copy of the map); a whole map goes
			// in bands of rows, so only a few MB are ever held for it.
			const bool partial = maskFilled_ && !f.maskFull && f.maskVersion == maskVersion_ + 1 && f.fillMask && f.maskW > 0;
			if (partial) {
				for (const GpuFrame::Box& b : f.maskUpdates) {
					maskStage_.resize((size_t)b.w * b.h);
					f.fillMask(b.x, b.y, b.w, b.h, maskStage_.data());
					D3D11_BOX box = { (UINT)b.x, (UINT)b.y, 0, (UINT)(b.x + b.w), (UINT)(b.y + b.h), 1 };
					ctx_->UpdateSubresource(maskTex_, 0, &box, maskStage_.data(), (UINT)(b.w * 2), 0);
					passBytes_ += (std::uint64_t)b.w * b.h * 2;
					if (sendShort) shortBox(b.x, b.y, b.w, b.h);
				}
				maskPartial_ += (long)f.maskUpdates.size();
			} else if (f.fillMask && f.maskW > 0 && f.maskH > 0) {
				const int band = (std::max)(1, (std::min)(f.maskH, (int)((4u << 20) / ((unsigned)f.maskW * 2))));   // about 4 MB
				maskStage_.resize((size_t)f.maskW * band);
				for (int y = 0; y < f.maskH; y += band) {
					const int h = (std::min)(band, f.maskH - y);
					f.fillMask(0, y, f.maskW, h, maskStage_.data());
					D3D11_BOX box = { 0, (UINT)y, 0, (UINT)f.maskW, (UINT)(y + h), 1 };
					ctx_->UpdateSubresource(maskTex_, 0, &box, maskStage_.data(), (UINT)(f.maskW * 2), 0);
					if (sendShort) shortBox(0, y, f.maskW, h);
				}
				++maskFullUploads_; passBytes_ += (std::uint64_t)f.maskW * f.maskH * 2;
			}
			else { const UINT16 zero = 0; D3D11_BOX b = { 0, 0, 0, 1, 1, 1 }; ctx_->UpdateSubresource(maskTex_, 0, &b, &zero, 2, 0); }
			if (maskStage_.capacity() > ((size_t)1 << 20)) std::vector<std::uint16_t>().swap(maskStage_);   // not kept between sends
			if (shortStage_.capacity() > ((size_t)1 << 20)) std::vector<std::uint32_t>().swap(shortStage_);
			maskVersion_ = f.maskVersion; maskFilled_ = true;
		}
		FrameCB fc = {};
		fc.originX = f.originX; fc.originY = f.originY; fc.pixel = f.pixel; fc.cell = f.cell;
		fc.ambient = f.ambient; fc.soft = f.soft; fc.lightCount = (UINT)n; fc.tint = f.tint ? 1u : 0u;
		fc.ambR = ((f.ambientColor >> 16) & 0xFF) / 255.0f; fc.ambG = ((f.ambientColor >> 8) & 0xFF) / 255.0f; fc.ambB = (f.ambientColor & 0xFF) / 255.0f;
		fc.maskX = f.maskX; fc.maskY = f.maskY; fc.maskW = f.fillMask ? f.maskW : 0; fc.maskH = f.fillMask ? f.maskH : 0;
		fc.heights = heights ? 1u : 0u; fc.backdropHeight = heights ? f.backdropHeight : 0.0f; fc.shortMax = heights ? f.shortMax : 0.0f;
		const bool depthMap = f.depthSteps > 0 && f.fillMask && depthOk_ && ensureDepth(f.depthW, f.depthH);
		fc.depthX = f.depthX; fc.depthY = f.depthY; fc.depthSteps = depthMap ? f.depthSteps : 0;
		fc.dither = f.ditherSteps; fc.frameW = f.frameW; fc.frameH = f.frameH; fc.depthScale = f.depthScale; fc.depthSmooth = depthMap ? f.depthSmooth : 0.0f;
		fxOn_ = false;   // haze streaks or dust on any light: their values go to cbFx_ (made the first time they are used)
		for (int i = 0; i < n && !fxOn_; ++i) fxOn_ = f.lights[i].fx[0] > 0 || f.lights[i].fx[1] > 0;
		if (fxOn_ && !cbFx_) {
			D3D11_BUFFER_DESC xd = {};
			xd.Usage = D3D11_USAGE_DYNAMIC; xd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; xd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
			xd.ByteWidth = sizeof(float) * 16 * kGpuMaxLights;
			if (FAILED(dev_->CreateBuffer(&xd, nullptr, &cbFx_))) fxOn_ = false;   // then the lights show without them
		}
		fc.fxOn = fxOn_ ? 1.0f : 0.0f;
		// lens flares: the middle of the view and 2 x float4 per flare (cbuffer Flares), only while some light has one
		flares_ = (UINT)(std::min)((size_t)kGpuMaxFlares, f.flares.size());
		if (flares_ > 0 && !cbFlare_) {
			D3D11_BUFFER_DESC xd = {};
			xd.Usage = D3D11_USAGE_DYNAMIC; xd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; xd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
			xd.ByteWidth = sizeof(float) * 4 * (1 + 2 * kGpuMaxFlares);
			if (FAILED(dev_->CreateBuffer(&xd, nullptr, &cbFlare_))) flares_ = 0;   // then the lights show without them
		}
		if (flares_ > 0) {
			D3D11_MAPPED_SUBRESOURCE ms = {};
			if (FAILED(ctx_->Map(cbFlare_, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) flares_ = 0;
			else {
				float* d = (float*)ms.pData;
				d[0] = f.viewCX; d[1] = f.viewCY; d[2] = d[3] = 0;
				for (UINT i = 0; i < flares_; ++i) {
					const GpuFlare& q = f.flares[i];
					float* o = d + 4 + i * 8;
					o[0] = q.x; o[1] = q.y; o[2] = q.size; o[3] = q.strength;
					const std::uint32_t col = q.color & 0xFFFFFF;
					std::memcpy(&o[4], &col, 4);                // (read back with asuint)
					o[5] = (float)q.points; o[6] = q.rotation; o[7] = 0;
				}
				ctx_->Unmap(cbFlare_, 0);
				passBytes_ += sizeof(float) * 4 * (1 + 2 * (std::uint64_t)flares_);
			}
		}
		fc.flareCount = flares_;
		ctx_->UpdateSubresource(cbFrame_, 0, nullptr, &fc, 0, 0);
		passBytes_ += sizeof fc;
		++passNo_;
		lights_.resize((size_t)(std::max)(1, n));
		{   // light images: room in each quality's array for every image of this pass, before any slice is handed out
			int need[kLightImageQualities] = {};
			std::vector<std::uint64_t> seen;
			for (int i = 0; i < n; ++i)
				for (const ImageLayerState& l : f.lights[i].layers)
					if (l.img && std::find(seen.begin(), seen.end(), l.img->uid) == seen.end()) {
						seen.push_back(l.img->uid);
						const int q = lightImageQuality(l.img->size);
						if (q >= 0) ++need[q];
					}
			for (int q = 0; q < kLightImageQualities; ++q) if (need[q]) ensureImages(q, need[q]);
		}
		layersData_.clear();
		for (int i = 0; i < n; ++i) {
			const GpuLight& L = f.lights[i];
			LightCB& c = lights_[i];
			c = LightCB{};
			c.x = L.x; c.y = L.y; c.radius = L.radius; c.brightness = L.brightness;
			c.falloff = L.falloff; c.edge = L.edge; c.rays = (float)((L.hits || f.raysOnGpu) ? L.rays : 0);   // (rays on the card: no processor hits, still rays)
			if (L.wallsOnly) c.rays = 1;                      // (no rays: the sign for a light behind the walls, see LightWallsOnly)
			c.own = L.own.pack((int)std::floor(L.x / f.cell), (int)std::floor(L.y / f.cell));
			if (heights) c.rays += 4096.0f * (float)(int)(std::min)(4095.0f, (std::max)(0.0f, L.height));   // its height beside the count
			// per light effects ride in the spare high bits: soft shadow size (pixels) above the colour, haze above the mask
			c.color = (L.color & 0xFFFFFF) | ((UINT)(std::min)(255.0f, (std::max)(0.0f, L.shadowSoft)) << 24);
			c.solidMask = (L.solidMask & 0xFFFF) | ((UINT)(std::min)(255.0f, (std::max)(0.0f, L.haze * 255.0f + 0.5f)) << 16) |
			              ((UINT)(std::min)(255.0f, (std::max)(0.0f, L.spill * 255.0f + 0.5f)) << 24);   // light spill above the haze
			UINT rec = 0;                              // its light image record + 1 (0 = none)
			{
				float r[48] = {}; bool any = false;
				for (int k = 0; k < kLightImageSlots; ++k) {
					const ImageLayerState& l = L.layers[k];
					const int slice = l.img ? imageSlot(l.img) : -1;
					if (slice < 0) continue;
					const UINT fl = 1u | (l.wrap ? 2u : 0u) | (l.emissive ? 4u : 0u) | ((UINT)lightImageQuality(l.img->size) << 4) | ((UINT)slice << 8);
					float* e = &r[k * 12];
					e[0] = l.u0; e[1] = l.v0; e[2] = l.cosA; e[3] = l.sinA;
					std::memcpy(&e[4], &fl, 4); e[5] = l.lod; e[6] = l.hotX; e[7] = l.hotY;
					e[8] = l.scaleX; e[9] = l.scaleY;
					if (l.emissive) { e[8] = l.emitRadius; e[9] = l.emitScale; e[10] = l.glow; e[11] = l.emitPixel ? 1.0f : 0.0f; }   // (Emissive)
					any = true;
				}
				if (any) { rec = (UINT)(layersData_.size() / 48) + 1; layersData_.insert(layersData_.end(), r, r + 48); }
			}
			c.shape = (UINT)L.sp.shape | ((UINT)(L.inFill * 31 + 0.5f) << 3) | (rec << 8) | ((UINT)(std::min)(255.0f, (std::max)(0.0f, L.edgeFade)) << 24);   // fade of the depth into walls
			c.softness = L.sp.softness; c.p0 = L.sp.p0; c.p1 = L.sp.p1; c.cosR = L.sp.cosR; c.sinR = L.sp.sinR;
		}
		if (!sendLayers(err)) return false;
		{
			D3D11_MAPPED_SUBRESOURCE ms = {};
			if (FAILED(ctx_->Map(cbLights_, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) { err = "light buffer not writable"; return false; }
			std::memcpy(ms.pData, lights_.data(), sizeof(LightCB) * (size_t)n);
			ctx_->Unmap(cbLights_, 0);
		}
		passBytes_ += sizeof(LightCB) * (std::uint64_t)n;
		if (fxOn_) {   // haze streaks and dust: 16 floats per light, only while some light has them
			D3D11_MAPPED_SUBRESOURCE ms = {};
			if (FAILED(ctx_->Map(cbFx_, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) { err = "light effect buffer not writable"; return false; }
			float* d = (float*)ms.pData;
			for (int i = 0; i < n; ++i) std::memcpy(d + i * 16, f.lights[i].fx, sizeof(float) * 16);
			ctx_->Unmap(cbFx_, 0);
			passBytes_ += sizeof(float) * 16 * (std::uint64_t)n;
		}
		// tile light lists (lights move every frame, so they are rebuilt with every pass; a few microseconds)
		gpuBuildTiles(f, tiles_);
		if (!ensureTiles(tiles_.tilesX, tiles_.tilesY, (int)tiles_.indices.size(), err)) return false;
		ctx_->UpdateSubresource(tilesTex_, 0, nullptr, tiles_.ranges.data(), (UINT)(tiles_.tilesX * 2 * sizeof(std::uint32_t)), 0);
		passBytes_ += tiles_.ranges.size() * sizeof(std::uint32_t);
		if (!tiles_.indices.empty()) {
			D3D11_BOX box = { 0, 0, 0, (UINT)(tiles_.indices.size() * sizeof(std::uint16_t)), 1, 1 };
			ctx_->UpdateSubresource(indexBuf_, 0, &box, tiles_.indices.data(), 0, 0);
			passBytes_ += tiles_.indices.size() * sizeof(std::uint16_t);
		}

		// what it draws into; the second one only while something makes light in the air (haze, dust, lens flares)
		bool air = flares_ > 0;
		for (int i = 0; i < n && !air; ++i) air = f.lights[i].haze > 0 || f.lights[i].fx[1] > 0;
		ID3D11RenderTargetView* out[2] = { nullptr, nullptr };
		if (!show_.targets(f.width, f.height, air, out, err)) return false;

		SavedState st;
		st.save(ctx_);
		ctx_->IASetInputLayout(nullptr);
		ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		ctx_->GSSetShader(nullptr, nullptr, 0);
		ctx_->RSSetState(rs_);
		const FLOAT bf0[4] = { 0, 0, 0, 0 };
		ctx_->OMSetBlendState(nullptr, bf0, 0xFFFFFFFF);
		ctx_->OMSetDepthStencilState(dss_, 0);
		collectTimers();                                         // the card's time for both passes
		Timer* tm = nullptr;
		for (Timer& t : timers_) if (t.end && !t.pending) { tm = &t; break; }
		if (tm) { ctx_->Begin(tm->disjoint); ctx_->End(tm->begin); }
		if (!castRows_.empty()) {
			// ray pass: the rows to recast, as instances, into the ray texture (not bound for reading while written)
			RayCB rc = {};
			rc.texW = (UINT)kGpuRayRow; rc.texH = (UINT)hitsRows_;
			for (size_t q = 0; q < castRows_.size() && q < (size_t)kGpuMaxLights; ++q) rc.rows[q] = castRows_[q];
			ctx_->UpdateSubresource(cbRays_, 0, nullptr, &rc, 0, 0);
			passBytes_ += sizeof rc;
			ID3D11ShaderResourceView* none5[5] = { nullptr, nullptr, nullptr, nullptr, nullptr };
			ctx_->PSSetShaderResources(0, 5, none5);
			ID3D11ShaderResourceView* noShort[2] = { nullptr, nullptr };
			ctx_->PSSetShaderResources(15, 2, noShort);
			ID3D11RenderTargetView* rts[2] = { hitsRtv_, shRtv_ };
			ctx_->OMSetRenderTargets(heights ? 2 : 1, rts, nullptr);   // with heights the short shadows go to the second
			D3D11_VIEWPORT rvp = { 0, 0, (FLOAT)kGpuRayRow, (FLOAT)hitsRows_, 0, 1 };
			ctx_->RSSetViewports(1, &rvp);
			ctx_->VSSetShader(rayVs_, nullptr, 0); ctx_->PSSetShader(heights ? rayHPs_ : rayPs_, nullptr, 0);
			ID3D11Buffer* vcb[3] = { cbFrame_, cbLights_, cbRays_ };
			ctx_->VSSetConstantBuffers(0, 3, vcb);
			ID3D11Buffer* pcb[2] = { cbFrame_, cbLights_ };
			ctx_->PSSetConstantBuffers(0, 2, pcb);
			ID3D11ShaderResourceView* maskOnly[2] = { nullptr, maskSrv_ };
			ctx_->PSSetShaderResources(0, 2, maskOnly);
			if (heights) ctx_->PSSetShaderResources(15, 1, &shortSrv_);
			ctx_->DrawInstanced(6, (UINT)(std::min)(castRows_.size(), (size_t)kGpuMaxLights), 0, 0);
			ID3D11RenderTargetView* noRt[2] = { nullptr, nullptr };
			ctx_->OMSetRenderTargets(2, noRt, nullptr);        // the ray textures are read by the shading pass next
		}
		// global illumination: seeds (light hitting walls) into one grid texture, then spreading steps back and forth
		// between the two (one cell per step); the shading pass reads the last
		GiCB gc = {};
		ID3D11ShaderResourceView* giResult = nullptr;
		ID3D11Texture2D* giResultTex = nullptr;
		giSteps_ = 0;
		if (f.giStrength > 0 && f.giW > 0 && f.giH > 0 && giOk_ && ensureGi(f.giW, f.giH)) {
			gc.giX = f.giX; gc.giY = f.giY; gc.giW = f.giW; gc.giH = f.giH;
			gc.cell = f.giCell; gc.strength = f.giStrength; gc.decay = f.giDecay; gc.decayDiag = std::pow(f.giDecay, 1.41421356f); gc.depth = f.giDepth; gc.depthFade = f.giDepthFade; gc.decayKnight = std::pow(f.giDecay, 2.23606798f);
			ctx_->UpdateSubresource(cbGi_, 0, nullptr, &gc, 0, 0);
			passBytes_ += sizeof gc;
			ID3D11ShaderResourceView* none6[6] = { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr };
			ctx_->PSSetShaderResources(0, 6, none6);
			ctx_->VSSetShader(vs_, nullptr, 0); ctx_->PSSetShader(giSeedPs_, nullptr, 0);
			ID3D11Buffer* gcb[4] = { cbFrame_, cbLights_, nullptr, cbGi_ };
			ctx_->PSSetConstantBuffers(0, 4, gcb);
			D3D11_VIEWPORT gvp = { 0, 0, (FLOAT)f.giW, (FLOAT)f.giH, 0, 1 };
			ctx_->RSSetViewports(1, &gvp);
			ctx_->OMSetRenderTargets(1, &giRtv_[0], nullptr);
			ID3D11ShaderResourceView* seedIn[5] = { hitsSrv_, maskSrv_, nullptr, nullptr, layersSrv_ };
			bindImages();
			ctx_->PSSetShaderResources(0, 5, seedIn);
			bindShort(heights);
			ctx_->Draw(3, 0);
			ctx_->PSSetShader(giStepPs_, nullptr, 0);
			int cur = 0;
			for (int s = 0; s < f.giSteps; ++s) {
				ID3D11RenderTargetView* noRt = nullptr;
				ctx_->OMSetRenderTargets(1, &noRt, nullptr);       // a texture is never read and written at once
				ctx_->PSSetShaderResources(5, 1, &giSrv_[cur]);
				ctx_->OMSetRenderTargets(1, &giRtv_[1 - cur], nullptr);
				ctx_->Draw(3, 0);
				ID3D11ShaderResourceView* noSrv = nullptr;
				ctx_->PSSetShaderResources(5, 1, &noSrv);
				cur = 1 - cur;
			}
			ctx_->PSSetShader(giBlurPs_, nullptr, 0);          // smoothing: the same back and forth
			for (int s = 0; s < kGiBlurPasses; ++s) {
				ID3D11RenderTargetView* noRt = nullptr;
				ctx_->OMSetRenderTargets(1, &noRt, nullptr);
				ctx_->PSSetShaderResources(5, 1, &giSrv_[cur]);
				ctx_->OMSetRenderTargets(1, &giRtv_[1 - cur], nullptr);
				ctx_->Draw(3, 0);
				ID3D11ShaderResourceView* noSrv = nullptr;
				ctx_->PSSetShaderResources(5, 1, &noSrv);
				cur = 1 - cur;
			}
			ID3D11RenderTargetView* noRt = nullptr;
			ctx_->OMSetRenderTargets(1, &noRt, nullptr);
			giResult = giSrv_[cur]; giSteps_ = f.giSteps; giResultTex = giTex_[cur];
		}
		if (cbGi_ && !giSteps_) { ctx_->UpdateSubresource(cbGi_, 0, nullptr, &gc, 0, 0); }   // strength 0: the shading pass skips it
		// area lights: seeds (the lights' own cells), walking steps, smoothing; the shading pass reads the last
		ArCB ac = {};
		ID3D11ShaderResourceView* arResult = nullptr;
		ID3D11Texture2D* arResultTex = nullptr;
		arSteps_ = 0;
		ID3D11ShaderResourceView* regResult = nullptr;
		bool fading = false;
		if (f.arW > 0 && f.arH > 0 && f.arRegion && !f.arRegion->empty() && arOk_) {
			// area light fill: made on the processor, sent (8 bits per channel) only when it changed or is fading
			if (!regTex_ || regW_ != f.arW || regH_ != f.arH) {
				release(regSrv_); release(regTex_); release(prevSrv_); release(prevTex_); release(timeSrv_); release(timeTex_);
				D3D11_TEXTURE2D_DESC td = {};
				td.Width = (UINT)f.arW; td.Height = (UINT)f.arH; td.MipLevels = 1; td.ArraySize = 1;
				td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
				if (FAILED(dev_->CreateTexture2D(&td, nullptr, &regTex_)) || FAILED(dev_->CreateShaderResourceView(regTex_, nullptr, &regSrv_))) { release(regSrv_); release(regTex_); }
				if (FAILED(dev_->CreateTexture2D(&td, nullptr, &prevTex_)) || FAILED(dev_->CreateShaderResourceView(prevTex_, nullptr, &prevSrv_))) { release(prevSrv_); release(prevTex_); }
				td.Format = DXGI_FORMAT_R32G32_FLOAT;
				if (FAILED(dev_->CreateTexture2D(&td, nullptr, &timeTex_)) || FAILED(dev_->CreateShaderResourceView(timeTex_, nullptr, &timeSrv_))) { release(timeSrv_); release(timeTex_); }
				regW_ = f.arW; regH_ = f.arH; regVersion_ = ~0ull;
			}
			if (regTex_ && regVersion_ != f.arRegionVersion) {
				// only the changed cells when this is the very next version of the fill we hold (a caster moving in the room)
				const bool part = f.arBoxW > 0 && regVersion_ + 1 == f.arRegionVersion;
				const int bx = part ? f.arBoxX : 0, by = part ? f.arBoxY : 0, bw = part ? f.arBoxW : f.arW, bh = part ? f.arBoxH : f.arH;
				sendRegion(regTex_, *f.arRegion, f.arW, bx, by, bw, bh, part);
				// the cells' fades go with the fill (the same cells): what they fade from, and when
				const size_t n = (size_t)f.arW * f.arH;
				if (prevTex_ && timeTex_ && f.arRegionFrom && f.arRegionTime && f.arRegionFrom->size() == n * 4 && f.arRegionTime->size() == n * 2) {
					sendRegion(prevTex_, *f.arRegionFrom, f.arW, bx, by, bw, bh, part);
					timeBytes_.resize((size_t)bw * bh * 2);
					for (int y = 0; y < bh; ++y)
						std::memcpy(&timeBytes_[(size_t)y * bw * 2], &(*f.arRegionTime)[((size_t)(by + y) * f.arW + bx) * 2], (size_t)bw * 2 * sizeof(float));
					D3D11_BOX box = { (UINT)bx, (UINT)by, 0, (UINT)(bx + bw), (UINT)(by + bh), 1 };
					ctx_->UpdateSubresource(timeTex_, 0, part ? &box : nullptr, timeBytes_.data(), (UINT)(bw * 2 * sizeof(float)), 0);
					passBytes_ += timeBytes_.size() * sizeof(float);
					fadeOk_ = true;
				} else fadeOk_ = false;
				regVersion_ = f.arRegionVersion; ++regUploads_; if (part) ++regPartial_;
			}
			regResult = regSrv_;
			// cells fading: the card blends each from what it fades from by the clock; nothing else is sent
			fading = fadeOk_ && f.arFading;
			if (fading) ++fadeFrames_;
		}
		if (f.arW > 0 && f.arH > 0 && arOk_ && (f.arSteps > 0 || regResult) && (f.arSteps == 0 || ensureArea(f.arW, f.arH))) {
			ac.arX = f.arX; ac.arY = f.arY; ac.arW = f.arW; ac.arH = f.arH; ac.cell = f.arCell; ac.fade = f.arFade; ac.depth = f.arDepth; ac.depthFade = f.arDepthFade;
			ac.on = (float)((f.arSteps > 0 ? 1 : 0) | (regResult ? 2 : 0) | (regResult && f.arHide ? 4 : 0) | (fading ? 8 : 0));
			ac.now = f.arNow; ac.outside = f.arOutside ? 1.0f : 0.0f;
			ctx_->UpdateSubresource(cbAr_, 0, nullptr, &ac, 0, 0);
			passBytes_ += sizeof ac;
		}
		if (f.arW > 0 && f.arH > 0 && arOk_ && f.arSteps > 0 && ensureArea(f.arW, f.arH)) {
			ID3D11ShaderResourceView* none7[7] = { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr };
			ctx_->PSSetShaderResources(0, 7, none7);
			ctx_->VSSetShader(vs_, nullptr, 0); ctx_->PSSetShader(arSeedPs_, nullptr, 0);
			ID3D11Buffer* acb[5] = { cbFrame_, cbLights_, nullptr, cbGi_, cbAr_ };
			ctx_->PSSetConstantBuffers(0, 5, acb);
			D3D11_VIEWPORT avp = { 0, 0, (FLOAT)f.arW, (FLOAT)f.arH, 0, 1 };
			ctx_->RSSetViewports(1, &avp);
			ctx_->OMSetRenderTargets(1, &arRtv_[0], nullptr);
			ID3D11ShaderResourceView* seedIn[2] = { nullptr, maskSrv_ };
			ctx_->PSSetShaderResources(0, 2, seedIn);
			ctx_->Draw(3, 0);
			int cur = 0;
			for (int s = 0; s < f.arSteps + kAreaBlurPasses; ++s) {
				ctx_->PSSetShader(s < f.arSteps ? arStepPs_ : arBlurPs_, nullptr, 0);
				ID3D11RenderTargetView* noRt = nullptr;
				ctx_->OMSetRenderTargets(1, &noRt, nullptr);       // a texture is never read and written at once
				ctx_->PSSetShaderResources(6, 1, &arSrv_[cur]);
				ctx_->OMSetRenderTargets(1, &arRtv_[1 - cur], nullptr);
				ctx_->Draw(3, 0);
				ID3D11ShaderResourceView* noSrv = nullptr;
				ctx_->PSSetShaderResources(6, 1, &noSrv);
				cur = 1 - cur;
			}
			ID3D11RenderTargetView* noRt = nullptr;
			ctx_->OMSetRenderTargets(1, &noRt, nullptr);
			arResult = arSrv_[cur]; arSteps_ = f.arSteps; arResultTex = arTex_[cur];
		}
		if (depthMap) {
			// the walls' depth map from the obstacle map: down the columns, then across the rows, then its smoothing (over
			// the first, no longer needed)
			ID3D11ShaderResourceView* noDepth[2] = { nullptr, nullptr };
			ctx_->PSSetShaderResources(17, 2, noDepth);
			ctx_->VSSetShader(vs_, nullptr, 0); ctx_->PSSetShader(depthColPs_, nullptr, 0);
			ctx_->PSSetConstantBuffers(0, 1, &cbFrame_);
			ctx_->PSSetShaderResources(1, 1, &maskSrv_);
			D3D11_VIEWPORT dvp = { 0, 0, (FLOAT)f.depthW, (FLOAT)f.depthH, 0, 1 };
			ctx_->RSSetViewports(1, &dvp);
			ctx_->OMSetRenderTargets(1, &dpRtv_[0], nullptr);
			ctx_->Draw(3, 0);
			ctx_->OMSetRenderTargets(1, &dpRtv_[1], nullptr);      // (first, so the first texture is no longer written)
			ctx_->PSSetShaderResources(17, 1, &dpSrv_[0]);
			ctx_->PSSetShader(depthRowPs_, nullptr, 0);
			ctx_->Draw(3, 0);
			ID3D11RenderTargetView* noRt = nullptr;
			ctx_->OMSetRenderTargets(1, &noRt, nullptr);
			ctx_->PSSetShaderResources(17, 1, &dpSrv_[1]);         // (the first is no longer read, nor the second written)
			if (f.depthSmooth > 0) {
				ctx_->OMSetRenderTargets(1, &dpRtv_[0], nullptr);
				ctx_->PSSetShader(depthSmPs_, nullptr, 0);
				ctx_->Draw(3, 0);
				ctx_->OMSetRenderTargets(1, &noRt, nullptr);
				ctx_->PSSetShaderResources(18, 1, &dpSrv_[0]);     // both read by the shading pass
			}
		}
		{   // this pass's bounced light and light spill: copied back for light amounts when asked (refreshGridCopies)
			giLast_.tex = giResultTex && f.giW > 0 && f.giH > 0 ? giResultTex : nullptr;
			giLast_.meta = GpuGridCopy(); GpuGridCopy& gm = giLast_.meta;
			gm.x = f.giX; gm.y = f.giY; gm.w = f.giW; gm.h = f.giH; gm.cell = f.giCell; gm.strength = f.giStrength; gm.depth = f.giDepth; gm.depthFade = f.giDepthFade;
			++giLast_.version;
			spillLast_.tex = arResultTex && f.arW > 0 && f.arH > 0 ? arResultTex : nullptr;
			spillLast_.meta = GpuGridCopy(); GpuGridCopy& sm = spillLast_.meta;
			sm.x = f.arX; sm.y = f.arY; sm.w = f.arW; sm.h = f.arH; sm.cell = f.arCell; sm.fade = f.arFade;
			++spillLast_.version;
		}
		if (cbAr_ && !arSteps_ && !regResult) ctx_->UpdateSubresource(cbAr_, 0, nullptr, &ac, 0, 0);   // none: the shading pass skips it
		ctx_->VSSetShader(vs_, nullptr, 0); ctx_->PSSetShader(ps_, nullptr, 0); ctx_->GSSetShader(nullptr, nullptr, 0);
		ID3D11Buffer* cbs[7] = { cbFrame_, cbLights_, nullptr, cbGi_, cbAr_, fxOn_ ? cbFx_ : nullptr, flares_ > 0 ? cbFlare_ : nullptr };
		ctx_->PSSetConstantBuffers(0, 7, cbs);
		bindImages();
		ID3D11ShaderResourceView* srvs[10] = { hitsSrv_, maskSrv_, tilesSrv_, indexSrv_, layersSrv_, giResult, arResult, regResult, fading ? prevSrv_ : nullptr, fading ? timeSrv_ : nullptr };
		ctx_->PSSetShaderResources(0, 10, srvs);
		bindShort(heights);
		ctx_->RSSetState(rs_);
		D3D11_VIEWPORT vp = { 0, 0, (FLOAT)f.width, (FLOAT)f.height, 0, 1 };
		ctx_->RSSetViewports(1, &vp);
		const FLOAT bf[4] = { 0, 0, 0, 0 };
		ctx_->OMSetBlendState(nullptr, bf, 0xFFFFFFFF);         // write the result as it is (no blending into the target)
		ctx_->OMSetDepthStencilState(dss_, 0);
		ctx_->OMSetRenderTargets(air ? 2 : 1, out, nullptr);
		ctx_->Draw(3, 0);
		if (tm) { ctx_->End(tm->end); ctx_->End(tm->disjoint); tm->pending = true; }
		ID3D11ShaderResourceView* none[19] = {};
		ctx_->PSSetShaderResources(0, 19, none);
		st.restore(ctx_);
		return true;
	}

	// ---- light images: one texture array per quality (32 to 512 pixels, with smaller copies), made when first used and
	// grown (doubling) within kImageBudget of graphics memory for all of them; images are kept in the least recently used
	// slices. Growing happens before a pass hands out slices (ensureImages), never during it.
	static constexpr std::uint64_t kImageBudget = 64ull << 20;
	struct ImageArray {
		ID3D11Texture2D* tex = nullptr; ID3D11ShaderResourceView* srv = nullptr;
		std::vector<std::uint64_t> uid, used;    // per slice: the image held (0 = none), the pass that last used it
	};
	ImageArray arrays_[kLightImageQualities];
	static int mipCount(int q) { int n = 1; for (int s = kLightImageSizes[q]; s > 1; s /= 2) ++n; return n; }
	static std::uint64_t sliceBytes(int q) { std::uint64_t b = 0; for (int s = kLightImageSizes[q]; s >= 1; s /= 2) { b += (std::uint64_t)s * s * 4; if (s == 1) break; } return b; }
	std::uint64_t imageBytes() const { std::uint64_t b = 0; for (int q = 0; q < kLightImageQualities; ++q) b += arrays_[q].uid.size() * sliceBytes(q); return b; }
	// Makes room for `need` images of quality q in one pass (more slices if the budget allows; else as many as fit).
	void ensureImages(int q, int need) {
		ImageArray& A = arrays_[q];
		const int have = (int)A.uid.size();
		if (need <= have) return;
		int want = (std::max)(8, have);
		while (want < need) want *= 2;
		const std::uint64_t others = imageBytes() - (std::uint64_t)have * sliceBytes(q);
		while (want > need && others + (std::uint64_t)want * sliceBytes(q) > kImageBudget) want = (std::max)(need, want / 2);
		while (want > have && others + (std::uint64_t)want * sliceBytes(q) > kImageBudget) --want;   // (as many as fit)
		if (want <= have) return;
		release(A.srv); release(A.tex);
		D3D11_TEXTURE2D_DESC td = {};
		td.Width = td.Height = (UINT)kLightImageSizes[q]; td.MipLevels = (UINT)mipCount(q); td.ArraySize = (UINT)want;
		td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		if (FAILED(dev_->CreateTexture2D(&td, nullptr, &A.tex)) || FAILED(dev_->CreateShaderResourceView(A.tex, nullptr, &A.srv))) {
			release(A.srv); release(A.tex); A.uid.clear(); A.used.clear(); return;
		}
		A.uid.assign((size_t)want, 0); A.used.assign((size_t)want, 0);   // (empty: images are sent again as they are used)
		++imageArrayGrowths_;
	}
	// The slice holding image `im` (-1 = none), sending it into the least recently used slice when it is not there yet. A
	// slice used by this pass is never taken; if every slice is, the image is left out of this pass (counted).
	int imageSlot(const LightImage* im) {
		const int q = im ? lightImageQuality(im->size) : -1;
		if (q < 0 || im->mips.empty()) return -1;
		ImageArray& A = arrays_[q];
		const int n = (int)A.uid.size();
		for (int i = 0; i < n; ++i) if (A.uid[i] == im->uid) { A.used[i] = passNo_; return i; }
		int best = -1;
		for (int i = 0; i < n; ++i) if (A.used[i] != passNo_ && (best < 0 || A.used[i] < A.used[best])) best = i;
		if (best < 0) { ++imagesDropped_; return -1; }
		const int levels = (std::min)((int)im->mips.size(), mipCount(q));
		std::vector<std::uint32_t> rgba;
		for (int l = 0; l < levels; ++l) {
			const std::vector<std::uint32_t>& P = im->mips[(size_t)l];
			rgba.resize(P.size());
			for (size_t k = 0; k < P.size(); ++k) {   // 0xAARRGGBB -> bytes R, G, B, A
				const std::uint32_t v = P[k];
				rgba[k] = ((v >> 16) & 0xFF) | (v & 0xFF00) | ((v & 0xFF) << 16) | (v & 0xFF000000u);
			}
			const int s = (std::max)(1, im->size >> l);
			ctx_->UpdateSubresource(A.tex, D3D11CalcSubresource((UINT)l, (UINT)best, (UINT)mipCount(q)), nullptr, rgba.data(), (UINT)(s * 4), 0);
			passBytes_ += (std::uint64_t)P.size() * 4;
		}
		A.uid[best] = im->uid; A.used[best] = passNo_; ++imageUploads_;
		return best;
	}
	// the light image records of this pass (8 float4 per light with images; see gLayers in the shader)
	ID3D11Buffer* layersBuf_ = nullptr; ID3D11ShaderResourceView* layersSrv_ = nullptr; int layersCap_ = 0;
	std::vector<float> layersData_;
	ID3D11SamplerState* wrapSmp_ = nullptr; ID3D11SamplerState* clampSmp_ = nullptr;
	long imageArrayGrowths_ = 0;
	bool sendLayers(std::string& err) {
		const int n4 = (int)(layersData_.size() / 4);
		if (n4 == 0) return true;
		if (!layersBuf_ || n4 > layersCap_) {
			release(layersSrv_); release(layersBuf_);
			int cap = (std::max)(64, layersCap_);
			while (cap < n4) cap *= 2;
			D3D11_BUFFER_DESC bd = {};
			bd.ByteWidth = (UINT)(cap * 16); bd.Usage = D3D11_USAGE_DYNAMIC; bd.BindFlags = D3D11_BIND_SHADER_RESOURCE; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
			D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
			sd.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER; sd.Buffer.FirstElement = 0; sd.Buffer.NumElements = (UINT)cap;
			if (FAILED(dev_->CreateBuffer(&bd, nullptr, &layersBuf_)) || FAILED(dev_->CreateShaderResourceView(layersBuf_, &sd, &layersSrv_))) {
				release(layersSrv_); release(layersBuf_); layersCap_ = 0; err = "light image buffer not created"; return false;
			}
			layersCap_ = cap;
		}
		D3D11_MAPPED_SUBRESOURCE ms = {};
		if (FAILED(ctx_->Map(layersBuf_, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) { err = "light image buffer not writable"; return false; }
		std::memcpy(ms.pData, layersData_.data(), layersData_.size() * sizeof(float));
		ctx_->Unmap(layersBuf_, 0);
		passBytes_ += layersData_.size() * sizeof(float);
		return true;
	}
	void bindImages() {
		ID3D11ShaderResourceView* v[kLightImageQualities];
		for (int q = 0; q < kLightImageQualities; ++q) v[q] = arrays_[q].srv;
		ctx_->PSSetShaderResources(10, kLightImageQualities, v);
		ID3D11SamplerState* sm[2] = { wrapSmp_, clampSmp_ };
		ctx_->PSSetSamplers(0, 2, sm);
	}
	struct Timer { ID3D11Query* disjoint = nullptr; ID3D11Query* begin = nullptr; ID3D11Query* end = nullptr; bool pending = false; };
	// Reads finished measurements without waiting (DONOTFLUSH); a slot still in flight is simply skipped.
	void collectTimers() {
		for (Timer& t : timers_) {
			if (!t.pending) continue;
			D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj = {};
			UINT64 a = 0, b = 0;
			if (ctx_->GetData(t.disjoint, &dj, sizeof dj, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
			if (ctx_->GetData(t.begin, &a, sizeof a, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
			if (ctx_->GetData(t.end, &b, sizeof b, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
			t.pending = false;
			if (dj.Disjoint || dj.Frequency == 0 || b < a) continue;
			const double ms = (double)(b - a) * 1000.0 / (double)dj.Frequency;
			gpuMs_ = gpuMs_ < 0 ? ms : gpuMs_ * 0.9 + ms * 0.1;
		}
	}
	bool ensureHits(int rows, std::string& err) {
		if (hitsTex_ && rows <= hitsRows_) return true;
		int want = (std::max)(16, hitsRows_);
		while (want < rows) want *= 2;
		want = (std::min)(want, kGpuMaxLights);
		release(hitsRtv_); release(hitsSrv_); release(hitsTex_);
		D3D11_TEXTURE2D_DESC td = {};
		td.Width = kGpuRayRow; td.Height = (UINT)want; td.MipLevels = 1; td.ArraySize = 1;
		td.Format = DXGI_FORMAT_R32_FLOAT; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
		td.BindFlags = D3D11_BIND_SHADER_RESOURCE | (rayOk_ ? D3D11_BIND_RENDER_TARGET : 0);
		if (FAILED(dev_->CreateTexture2D(&td, nullptr, &hitsTex_)) || FAILED(dev_->CreateShaderResourceView(hitsTex_, nullptr, &hitsSrv_))) {
			release(hitsSrv_); release(hitsTex_); hitsRows_ = 0;   // (made again at the next pass)
			err = "ray texture not created"; return false;
		}
		if (rayOk_ && FAILED(dev_->CreateRenderTargetView(hitsTex_, nullptr, &hitsRtv_))) rayOk_ = false;
		hitsRows_ = want;
		rowIds_.assign(hitsRows_, -1); rowVersions_.assign(hitsRows_, 0);   // new texture: every row goes up again
		return true;
	}
	bool ensureTiles(int tw, int th, int indexCount, std::string& err) {
		if (!tilesTex_ || tw != tilesW_ || th != tilesH_) {
			release(tilesSrv_); release(tilesTex_);
			D3D11_TEXTURE2D_DESC td = {};
			td.Width = (UINT)(std::max)(1, tw); td.Height = (UINT)(std::max)(1, th); td.MipLevels = 1; td.ArraySize = 1;
			td.Format = DXGI_FORMAT_R32G32_UINT; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			if (FAILED(dev_->CreateTexture2D(&td, nullptr, &tilesTex_)) || FAILED(dev_->CreateShaderResourceView(tilesTex_, nullptr, &tilesSrv_))) {
				release(tilesSrv_); release(tilesTex_); tilesW_ = tilesH_ = 0;
				err = "tile texture not created"; return false;
			}
			tilesW_ = tw; tilesH_ = th;
		}
		if (!indexBuf_ || indexCount > indexCap_) {
			int cap = (std::max)(1024, indexCap_);
			while (cap < indexCount) cap *= 2;
			release(indexSrv_); release(indexBuf_);
			D3D11_BUFFER_DESC bd = {};
			bd.ByteWidth = (UINT)(cap * sizeof(std::uint16_t)); bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
			sd.Format = DXGI_FORMAT_R16_UINT; sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER; sd.Buffer.FirstElement = 0; sd.Buffer.NumElements = (UINT)cap;
			if (FAILED(dev_->CreateBuffer(&bd, nullptr, &indexBuf_)) || FAILED(dev_->CreateShaderResourceView(indexBuf_, &sd, &indexSrv_))) {
				release(indexSrv_); release(indexBuf_); indexCap_ = 0;
				err = "light index buffer not created"; return false;
			}
			indexCap_ = cap;
		}
		return true;
	}
	// The two grid textures of area lights or global illumination (16-bit float RGBA, render targets: the passes go back and
	// forth between them), kept while the size fits. usedW, usedH: the part this pass uses. False: not made, and ok off.
	bool ensureGridPair(ID3D11Texture2D* (&tex)[2], ID3D11ShaderResourceView* (&srv)[2], ID3D11RenderTargetView* (&rtv)[2],
	                    int& texW, int& texH, int& usedW, int& usedH, bool& ok, int w, int h, DXGI_FORMAT format = DXGI_FORMAT_R16G16B16A16_FLOAT) {
		usedW = w; usedH = h;
		if (tex[0] && w <= texW && h <= texH) return true;
		auto drop = [&] { for (int i = 0; i < 2; ++i) { release(rtv[i]); release(srv[i]); release(tex[i]); } texW = texH = 0; };
		drop();
		D3D11_TEXTURE2D_DESC td = {};
		td.Width = (UINT)w; td.Height = (UINT)h; td.MipLevels = 1; td.ArraySize = 1;
		td.Format = format; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
		td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
		for (int i = 0; i < 2; ++i)
			if (FAILED(dev_->CreateTexture2D(&td, nullptr, &tex[i])) || FAILED(dev_->CreateShaderResourceView(tex[i], nullptr, &srv[i])) ||
			    FAILED(dev_->CreateRenderTargetView(tex[i], nullptr, &rtv[i]))) { drop(); ok = false; return false; }
		texW = w; texH = h;
		return true;
	}
	bool ensureArea(int w, int h) { return ensureGridPair(arTex_, arSrv_, arRtv_, arTexW_, arTexH_, arW_, arH_, arOk_, w, h); }
	bool ensureDepth(int w, int h) { int uw = 0, uh = 0; return ensureGridPair(dpTex_, dpSrv_, dpRtv_, dpTexW_, dpTexH_, uw, uh, depthOk_, w, h, DXGI_FORMAT_R16G16B16A16_UINT); }
	bool ensureGi(int w, int h) { return ensureGridPair(giTex_, giSrv_, giRtv_, giTexW_, giTexH_, giW_, giH_, giOk_, w, h); }
	// ---- heights: the short casters' map (as the mask, 32 bits a cell) and the short shadows per ray (as the ray texture,
	// 2 floats a ray), made when heights are first used
	bool ensureShort(int w, int h) {
		if (shortTex_ && w == shortW_ && h == shortH_) return true;
		release(shortSrv_); release(shortTex_);
		D3D11_TEXTURE2D_DESC td = {};
		td.Width = (UINT)w; td.Height = (UINT)h; td.MipLevels = 1; td.ArraySize = 1;
		td.Format = DXGI_FORMAT_R32_UINT; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		if (FAILED(dev_->CreateTexture2D(&td, nullptr, &shortTex_)) || FAILED(dev_->CreateShaderResourceView(shortTex_, nullptr, &shortSrv_))) {
			release(shortSrv_); release(shortTex_); shortW_ = shortH_ = 0; return false;
		}
		shortW_ = w; shortH_ = h; maskFilled_ = false;          // sent whole with the mask
		return true;
	}
	bool ensureShortHits(int rows) {
		if (shTex_ && rows == shRows_) return true;
		release(shRtv_); release(shSrv_); release(shTex_);
		D3D11_TEXTURE2D_DESC td = {};
		td.Width = kGpuRayRow; td.Height = (UINT)rows; td.MipLevels = 1; td.ArraySize = 1;
		td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;   // kShortFloats per ray
		td.BindFlags = D3D11_BIND_SHADER_RESOURCE | (rayOk_ ? D3D11_BIND_RENDER_TARGET : 0);
		if (FAILED(dev_->CreateTexture2D(&td, nullptr, &shTex_)) || FAILED(dev_->CreateShaderResourceView(shTex_, nullptr, &shSrv_)) ||
		    (rayOk_ && FAILED(dev_->CreateRenderTargetView(shTex_, nullptr, &shRtv_)))) {
			release(shRtv_); release(shSrv_); release(shTex_); shRows_ = 0; heightsOk_ = false; return false;
		}
		shRows_ = rows;
		rowIds_.assign(hitsRows_, -1);                           // every row goes up (or is cast) again
		return true;
	}
	void bindShort(bool on) {
		ID3D11ShaderResourceView* v[2] = { on ? shortSrv_ : nullptr, on ? shSrv_ : nullptr };
		ctx_->PSSetShaderResources(15, 2, v);
	}
	bool ensureMask(int w, int h, std::string& err) {
		if (maskTex_ && w == maskW_ && h == maskH_) return true;
		release(maskSrv_); release(maskTex_);
		D3D11_TEXTURE2D_DESC td = {};
		td.Width = (UINT)w; td.Height = (UINT)h; td.MipLevels = 1; td.ArraySize = 1;
		td.Format = DXGI_FORMAT_R16_UINT; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		if (FAILED(dev_->CreateTexture2D(&td, nullptr, &maskTex_)) || FAILED(dev_->CreateShaderResourceView(maskTex_, nullptr, &maskSrv_))) {
			release(maskSrv_); release(maskTex_); maskW_ = maskH_ = 0;
			err = "obstacle texture not created"; return false;
		}
		maskW_ = w; maskH_ = h; maskFilled_ = false;
		return true;
	}

	ID3D11Device* dev_; ID3D11DeviceContext* ctx_;
	ShowD3D11 show_{ dev_ };
	BloomD3D11 bloom_{ dev_ };
	ID3D11RenderTargetView* frameRtv_ = nullptr; D3D11_VIEWPORT frameVp_ = {};   // from noteFrame() to doneWithFrame()
	float noteW_ = 0, noteH_ = 0; D3D11_VIEWPORT noteVp_ = {}; std::string frameNote_;                        // (stats)
	D3D_FEATURE_LEVEL level_ = D3D_FEATURE_LEVEL_10_0;
	ID3D11VertexShader* vs_ = nullptr; ID3D11PixelShader* ps_ = nullptr;
	ID3D11Buffer* cbFrame_ = nullptr; ID3D11Buffer* cbLights_ = nullptr;
	ID3D11Buffer* cbFx_ = nullptr; bool fxOn_ = false;   // haze streaks and dust (b5), made when first used
	ID3D11Buffer* cbFlare_ = nullptr; UINT flares_ = 0;   // lens flares (b6), made when first used
	ID3D11RasterizerState* rs_ = nullptr; ID3D11DepthStencilState* dss_ = nullptr;
	ID3D11Texture2D* hitsTex_ = nullptr; ID3D11ShaderResourceView* hitsSrv_ = nullptr; ID3D11RenderTargetView* hitsRtv_ = nullptr; int hitsRows_ = 0;
	ID3D11VertexShader* rayVs_ = nullptr; ID3D11PixelShader* rayPs_ = nullptr; ID3D11Buffer* cbRays_ = nullptr;
	bool rayOk_ = false; std::vector<UINT> castRows_; long raysCast_ = 0;
	ID3D11PixelShader* rayHPs_ = nullptr; bool heightsOk_ = false, heightsOn_ = false;
	ID3D11Texture2D* shortTex_ = nullptr; ID3D11ShaderResourceView* shortSrv_ = nullptr; int shortW_ = 0, shortH_ = 0;
	ID3D11Texture2D* shTex_ = nullptr; ID3D11ShaderResourceView* shSrv_ = nullptr; ID3D11RenderTargetView* shRtv_ = nullptr; int shRows_ = 0;
	std::vector<std::uint32_t> shortStage_; std::vector<float> shortNone_;
	ID3D11PixelShader* giSeedPs_ = nullptr; ID3D11PixelShader* giStepPs_ = nullptr; ID3D11PixelShader* giBlurPs_ = nullptr; ID3D11Buffer* cbGi_ = nullptr;
	ID3D11PixelShader* arSeedPs_ = nullptr; ID3D11PixelShader* arStepPs_ = nullptr; ID3D11PixelShader* arBlurPs_ = nullptr; ID3D11Buffer* cbAr_ = nullptr;
	ID3D11Texture2D* arTex_[2] = { nullptr, nullptr }; ID3D11ShaderResourceView* arSrv_[2] = { nullptr, nullptr }; ID3D11RenderTargetView* arRtv_[2] = { nullptr, nullptr };
	bool arOk_ = false; int arW_ = 0, arH_ = 0, arTexW_ = 0, arTexH_ = 0, arSteps_ = 0;
	ID3D11PixelShader* depthColPs_ = nullptr; ID3D11PixelShader* depthRowPs_ = nullptr; ID3D11PixelShader* depthSmPs_ = nullptr; bool depthOk_ = false;   // the walls' depth map
	ID3D11Texture2D* dpTex_[2] = { nullptr, nullptr }; ID3D11ShaderResourceView* dpSrv_[2] = { nullptr, nullptr }; ID3D11RenderTargetView* dpRtv_[2] = { nullptr, nullptr };
	int dpTexW_ = 0, dpTexH_ = 0;
	ID3D11Texture2D* regTex_ = nullptr; ID3D11ShaderResourceView* regSrv_ = nullptr; int regW_ = 0, regH_ = 0;   // mode 1 fill
	std::uint64_t regVersion_ = ~0ull; std::vector<std::uint32_t> regBytes_; long regUploads_ = 0, regPartial_ = 0;
	// ---- grids copied back for light amounts (Engine::lightLevel): copied in the frame after one was asked for, collected
	// in a later frame with DO_NOT_WAIT, so nothing waits for the graphics card
	struct Back { ID3D11Texture2D* stage = nullptr; int texW = 0, texH = 0; bool pending = false; GpuGridCopy meta; };
	Back giBack_, spillBack_;
	// the last pass's result textures (kept until the next pass) and which of them were copied back
	struct Last { ID3D11Texture2D* tex = nullptr; GpuGridCopy meta; std::uint64_t version = 0, copied = 0; };
	Last giLast_, spillLast_;
	void refreshOne(Last& l, Back& b, GpuGridCopy& out) {
		if (l.version == l.copied || b.pending) return;  // copied already, or the last copy is still on its way
		if (l.tex) copyOut(b, l.tex, l.meta); else { out = GpuGridCopy(); outFresh_ = true; }
		l.copied = l.version;
	}
	GpuGridCopy giOut_, spillOut_;
	bool outFresh_ = false;
	long gridCopies_ = 0;
	void copyOut(Back& b, ID3D11Texture2D* src, const GpuGridCopy& meta) {
		if (b.pending) return;                                         // the last copy has not arrived yet
		if (!b.stage || b.texW < meta.w || b.texH < meta.h) {
			release(b.stage);
			D3D11_TEXTURE2D_DESC td = {};
			td.Width = (UINT)meta.w; td.Height = (UINT)meta.h; td.MipLevels = 1; td.ArraySize = 1;
			td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_STAGING; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			if (FAILED(dev_->CreateTexture2D(&td, nullptr, &b.stage))) { b.stage = nullptr; b.texW = b.texH = 0; return; }
			b.texW = meta.w; b.texH = meta.h;
		}
		D3D11_BOX box = { 0, 0, 0, (UINT)meta.w, (UINT)meta.h, 1 };
		ctx_->CopySubresourceRegion(b.stage, 0, 0, 0, 0, src, 0, &box);
		b.meta = meta; b.pending = true; ++gridCopies_;
	}
	bool collect(Back& b, GpuGridCopy& out) {
		if (!b.pending || !b.stage) return false;
		D3D11_MAPPED_SUBRESOURCE m = {};
		const HRESULT hr = ctx_->Map(b.stage, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
		if (hr == DXGI_ERROR_WAS_STILL_DRAWING) return false;          // not here yet: next frame
		b.pending = false;
		if (FAILED(hr)) return false;
		out = b.meta; out.data.resize((size_t)out.w * out.h * 4);
		for (int y = 0; y < out.h; ++y) {
			const std::uint16_t* row = (const std::uint16_t*)((const unsigned char*)m.pData + (size_t)y * m.RowPitch);
			for (int i = 0; i < out.w * 4; ++i) out.data[(size_t)y * out.w * 4 + i] = gpuHalfToFloat(row[i]);
		}
		ctx_->Unmap(b.stage, 0);
		return true;
	}
public:
	// Called in every frame a light amount was asked for, drawn or not (a still scene is not drawn again): copies of the
	// last pass's grids are made if there are none yet, and the ones on their way collected when they have arrived.
	void refreshGridCopies() override {
		if (collect(giBack_, giOut_)) outFresh_ = true;
		if (collect(spillBack_, spillOut_)) outFresh_ = true;
		refreshOne(giLast_, giBack_, giOut_);
		refreshOne(spillLast_, spillBack_, spillOut_);
	}
	bool takeGridCopies(GpuGridCopy& gi, GpuGridCopy& spill) override {
		if (collect(giBack_, giOut_)) outFresh_ = true;
		if (collect(spillBack_, spillOut_)) outFresh_ = true;
		if (!outFresh_) return false;
		gi = giOut_; spill = spillOut_; outFresh_ = false;
		return true;
	}
private:
	ID3D11Texture2D* prevTex_ = nullptr; ID3D11ShaderResourceView* prevSrv_ = nullptr;   // per cell: what it fades from
	ID3D11Texture2D* timeTex_ = nullptr; ID3D11ShaderResourceView* timeSrv_ = nullptr;   // per cell: when (start, 1 / seconds)
	std::vector<float> timeBytes_; bool fadeOk_ = false; long fadeFrames_ = 0;
	// Sends cells (bx, by, bw, bh) of an area fill (rgb 0..1; alpha as it is: 0 wall, 1..255 open (+ hiding cover)) to tex.
	void sendRegion(ID3D11Texture2D* tex, const std::vector<float>& R, int W, int bx, int by, int bw, int bh, bool part) {
		regBytes_.resize((size_t)bw * bh);
		auto q = [](float x) { return (std::uint32_t)(std::min)(255.0f, (std::max)(0.0f, x * 255.0f + 0.5f)); };
		for (int y = 0; y < bh; ++y)
			for (int x = 0; x < bw; ++x) {
				const float* c = &R[((size_t)(by + y) * W + (bx + x)) * 4];
				regBytes_[(size_t)y * bw + x] = q(c[0]) | (q(c[1]) << 8) | (q(c[2]) << 16) | ((std::uint32_t)(std::min)(255.0f, (std::max)(0.0f, c[3]) + 0.5f) << 24);
			}
		D3D11_BOX box = { (UINT)bx, (UINT)by, 0, (UINT)(bx + bw), (UINT)(by + bh), 1 };
		ctx_->UpdateSubresource(tex, 0, part ? &box : nullptr, regBytes_.data(), (UINT)(bw * 4), 0);
		passBytes_ += regBytes_.size() * 4;
	}
	ID3D11Texture2D* giTex_[2] = { nullptr, nullptr }; ID3D11ShaderResourceView* giSrv_[2] = { nullptr, nullptr }; ID3D11RenderTargetView* giRtv_[2] = { nullptr, nullptr };
	bool giOk_ = false; int giW_ = 0, giH_ = 0, giTexW_ = 0, giTexH_ = 0, giSteps_ = 0;
	ID3D11Texture2D* maskTex_ = nullptr; ID3D11ShaderResourceView* maskSrv_ = nullptr; int maskW_ = 0, maskH_ = 0;
	std::uint64_t maskVersion_ = ~0ull; bool maskFilled_ = false;
	long maskFullUploads_ = 0, maskPartial_ = 0;
	std::vector<std::uint16_t> maskStage_;      // cells being sent; freed after a large send
	std::vector<int> rowIds_; std::vector<std::uint64_t> rowVersions_;
	std::vector<LightCB> lights_;
	GpuTiles tiles_;
	std::uint64_t passNo_ = 1;
	long imageUploads_ = 0, imagesDropped_ = 0;
	ID3D11Texture2D* tilesTex_ = nullptr; ID3D11ShaderResourceView* tilesSrv_ = nullptr; int tilesW_ = 0, tilesH_ = 0;
	ID3D11Buffer* indexBuf_ = nullptr; ID3D11ShaderResourceView* indexSrv_ = nullptr; int indexCap_ = 0;
	Timer timers_[4];
	double gpuMs_ = -1;
	std::uint64_t passBytes_ = 0;
};

} // namespace
} // namespace lumen

std::unique_ptr<lumen::GpuRenderer> createD3D11Renderer(void* device, void* context, std::string& error) {
	using namespace lumen;
	if (!device || !context) { error = "Fusion gave no Direct3D 11 device"; return nullptr; }
	auto r = std::make_unique<D3D11Renderer>(static_cast<ID3D11Device*>(device), static_cast<ID3D11DeviceContext*>(context));
	if (!r->init(error)) return nullptr;
	return r;
}
#endif // _WIN32

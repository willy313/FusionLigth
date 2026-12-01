// Lumen: the Direct3D 11 renderer behind the GPU drawing method. It uses Fusion's own device and context (from
// cSurface::GetDriverInfo) and draws into the render target Fusion binds with BeginRendering. Every piece of pipeline
// state it touches is saved first and restored afterwards, so Fusion's own drawing is not disturbed.
// Kept apart from LumenExt.cpp so <d3d11.h> never meets the Fusion headers.
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include "lumen_gpu.hpp"
#include "lumen_gpu_vs.h"   // g_LumenVS: compiled from shaders/lumen_gpu.hlsl by ci/assemble.py
#include "lumen_gpu_ps.h"   // g_LumenPS
#include "lumen_gpu_ray_vs.h"   // g_LumenRayVS: the ray pass
#include "lumen_gpu_ray_ps.h"   // g_LumenRayPS
#include "lumen_gpu_giseed_ps.h"   // g_LumenGISeedPS: global illumination, seeds
#include "lumen_gpu_gistep_ps.h"   // g_LumenGIStepPS: global illumination, one spreading step
#include "lumen_gpu_giblur_ps.h"   // g_LumenGIBlurPS: global illumination, smoothing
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
	float ambR, ambG, ambB, premultiply;
	INT maskX, maskY, maskW, maskH;
};
static_assert(sizeof(FrameCB) == 64, "matches cbuffer Frame");
struct LightCB {
	float x, y, radius, brightness;
	float falloff, edge, rays, row;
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
	float depth, premultiplied, wallColours, prevPixel;
	float sceneX, sceneY, lmX, lmY;
};
static_assert(sizeof(GiCB) == 64, "matches cbuffer GI");

// The pipeline state this renderer changes, saved before drawing and put back afterwards.
struct SavedState {
	ID3D11InputLayout* layout = nullptr; D3D11_PRIMITIVE_TOPOLOGY topo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
	ID3D11VertexShader* vs = nullptr; ID3D11PixelShader* ps = nullptr; ID3D11GeometryShader* gs = nullptr;
	ID3D11Buffer* psCB[4] = { nullptr, nullptr, nullptr, nullptr }; ID3D11Buffer* vsCB[3] = { nullptr, nullptr, nullptr }; ID3D11ShaderResourceView* psSRV[9] = { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr };
	ID3D11RasterizerState* rs = nullptr; D3D11_VIEWPORT vp[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]; UINT vpCount = 0;
	ID3D11BlendState* bs = nullptr; FLOAT blendFactor[4] = { 0, 0, 0, 0 }; UINT sampleMask = 0xFFFFFFFF;
	ID3D11DepthStencilState* dss = nullptr; UINT stencilRef = 0;
	ID3D11RenderTargetView* rtv = nullptr; ID3D11RenderTargetView* rtv2 = nullptr; ID3D11DepthStencilView* dsv = nullptr;
	void save(ID3D11DeviceContext* c) {
		c->IAGetInputLayout(&layout); c->IAGetPrimitiveTopology(&topo);
		c->VSGetShader(&vs, nullptr, nullptr); c->PSGetShader(&ps, nullptr, nullptr); c->GSGetShader(&gs, nullptr, nullptr);
		c->PSGetConstantBuffers(0, 4, psCB); c->VSGetConstantBuffers(0, 3, vsCB); c->PSGetShaderResources(0, 9, psSRV);
		c->RSGetState(&rs); vpCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE; c->RSGetViewports(&vpCount, vp);
		c->OMGetBlendState(&bs, blendFactor, &sampleMask); c->OMGetDepthStencilState(&dss, &stencilRef);
		ID3D11RenderTargetView* two[2] = { nullptr, nullptr };
		c->OMGetRenderTargets(2, two, &dsv); rtv = two[0]; rtv2 = two[1];
	}
	void restore(ID3D11DeviceContext* c) {
		c->IASetInputLayout(layout); c->IASetPrimitiveTopology(topo);
		c->VSSetShader(vs, nullptr, 0); c->PSSetShader(ps, nullptr, 0); c->GSSetShader(gs, nullptr, 0);
		c->PSSetConstantBuffers(0, 4, psCB); c->VSSetConstantBuffers(0, 3, vsCB); c->PSSetShaderResources(0, 9, psSRV);
		c->RSSetState(rs); if (vpCount) c->RSSetViewports(vpCount, vp);
		c->OMSetBlendState(bs, blendFactor, sampleMask); c->OMSetDepthStencilState(dss, stencilRef);
		ID3D11RenderTargetView* two[2] = { rtv, rtv2 };
		c->OMSetRenderTargets(rtv2 ? 2 : 1, two, dsv);
		release(layout); release(vs); release(ps); release(gs); for (auto& b : psCB) release(b); release(vsCB[0]); release(vsCB[1]); release(vsCB[2]);
		for (auto& v : psSRV) release(v); release(rs); release(bs); release(dss); release(rtv); release(rtv2); release(dsv);
	}
};

class D3D11Renderer final : public GpuRenderer {
public:
	D3D11Renderer(ID3D11Device* d, ID3D11DeviceContext* c) : dev_(d), ctx_(c) { dev_->AddRef(); ctx_->AddRef(); }
	~D3D11Renderer() override {
		release(vs_); release(ps_); release(rayVs_); release(rayPs_); release(cbFrame_); release(cbLights_); release(cbRays_); release(rs_); release(dss_);
		release(heldTex_); release(lmTex_); release(sceneSrv_); release(sceneCopy_); release(lmSrv_); release(lmCopy_);
		release(hitsRtv_); release(giSeedPs_); release(giStepPs_); release(giBlurPs_); release(cbGi_);
		for (int i = 0; i < 2; ++i) { release(albRtv_[i]); release(albSrv_[i]); release(albTex_[i]); }
		for (int i = 0; i < 2; ++i) { release(giRtv_[i]); release(giSrv_[i]); release(giTex_[i]); }
		release(hitsTex_); release(hitsSrv_); release(maskTex_); release(maskSrv_);
		release(tilesTex_); release(tilesSrv_); release(indexBuf_); release(indexSrv_); release(imagesTex_); release(imagesSrv_);
		for (Timer& t : timers_) { release(t.disjoint); release(t.begin); release(t.end); }
		release(ctx_); release(dev_);
	}

	bool init(std::string& err) {
		level_ = dev_->GetFeatureLevel();
		if (level_ < D3D_FEATURE_LEVEL_10_0) { err = "the graphics card is below Direct3D 10 level"; return false; }
		if (FAILED(dev_->CreateVertexShader(g_LumenVS, sizeof(g_LumenVS), nullptr, &vs_))) { err = "vertex shader not created"; return false; }
		if (FAILED(dev_->CreatePixelShader(g_LumenPS, sizeof(g_LumenPS), nullptr, &ps_))) { err = "pixel shader not created"; return false; }
		// ray pass (optional: without it the processor casts the rays)
		rayOk_ = SUCCEEDED(dev_->CreateVertexShader(g_LumenRayVS, sizeof(g_LumenRayVS), nullptr, &rayVs_)) &&
		         SUCCEEDED(dev_->CreatePixelShader(g_LumenRayPS, sizeof(g_LumenRayPS), nullptr, &rayPs_));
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
		{   // light images: one slice per image, 128 x 128 RGBA
			D3D11_TEXTURE2D_DESC td = {};
			td.Width = td.Height = (UINT)kLightImageSize; td.MipLevels = 1; td.ArraySize = (UINT)kImageSlots;
			td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			if (FAILED(dev_->CreateTexture2D(&td, nullptr, &imagesTex_)) || FAILED(dev_->CreateShaderResourceView(imagesTex_, nullptr, &imagesSrv_))) {
				err = "light image texture not created"; return false;
			}
		}
		return ensureHits(16, err) && ensureMask(1, 1, err);
	}

	double gpuMs() const override { return gpuMs_; }
	std::uint64_t lastPassBytes() const override { return passBytes_; }
	bool canCastRays() const override { return rayOk_; }
	std::uint64_t memoryBytes() const override {
		return (std::uint64_t)kGpuMaxRays * hitsRows_ * 4 + (std::uint64_t)maskW_ * maskH_ * 2 + (std::uint64_t)tilesW_ * tilesH_ * 8 +
			(std::uint64_t)indexCap_ * 2 + sizeof(FrameCB) + sizeof(LightCB) * kGpuMaxLights + (std::uint64_t)kImageSlots * kLightImageSize * kLightImageSize * 4 + (std::uint64_t)giW_ * giH_ * (8 + 4) * 2 + copyBytes();
	}
	std::string stats() const override {
		return std::string(rayOk_ ? "ray pass ready" : "ray pass not available") + ", light rows recast on the card " + std::to_string(raysCast_) +
			", light images sent " + std::to_string(imageUploads_) + (imagesDropped_ ? ", images left out (over " + std::to_string(kImageSlots) + " in one pass) " + std::to_string(imagesDropped_) : std::string()) +
			", obstacle map sent whole " + std::to_string(maskFullUploads_) + " times, in pieces " + std::to_string(maskPartial_) +
			", global illumination " + (!giOk_ ? std::string("not available") : giSteps_ ? std::to_string(giW_) + "x" + std::to_string(giH_) + " grid, " + std::to_string(giSteps_) + " steps" + (wallColoursUsed_ ? ", wall colours from the previous frame (" + std::to_string(captures_) + " copies)" : std::string(", plain light colour")) : std::string("off"));
	}

	std::string describe() const override {
		const char* lv = level_ >= D3D_FEATURE_LEVEL_11_0 ? "11" : level_ >= D3D_FEATURE_LEVEL_10_1 ? "10.1" : "10";
		return std::string("Direct3D 11, graphics level ") + lv;
	}

	// Debug: five pixels of a texture (x, y given), read through a small staging texture: rgba 0..255 each. Waits for the
	// graphics card, so only the scene colour check uses it, once a second.
	bool readPixels(ID3D11Texture2D* tex, const int pts[5][2], int out[5][4], std::string& why) {
		D3D11_TEXTURE2D_DESC d = {}; tex->GetDesc(&d);
		const bool bgr = d.Format == DXGI_FORMAT_B8G8R8A8_UNORM || d.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB || d.Format == DXGI_FORMAT_B8G8R8X8_UNORM;
		const bool rgb = d.Format == DXGI_FORMAT_R8G8B8A8_UNORM || d.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
		if (d.SampleDesc.Count != 1 || !(bgr || rgb)) { why = "not a plain 8-bit colour texture (format " + std::to_string((int)d.Format) + ")"; return false; }
		D3D11_TEXTURE2D_DESC sd = {};
		sd.Width = 5; sd.Height = 1; sd.MipLevels = 1; sd.ArraySize = 1; sd.Format = d.Format; sd.SampleDesc.Count = 1;
		sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		ID3D11Texture2D* st = nullptr;
		if (FAILED(dev_->CreateTexture2D(&sd, nullptr, &st))) { why = "staging texture not created"; return false; }
		for (int i = 0; i < 5; ++i) {
			const UINT x = (UINT)(std::min)((int)d.Width - 1, (std::max)(0, pts[i][0])), y = (UINT)(std::min)((int)d.Height - 1, (std::max)(0, pts[i][1]));
			D3D11_BOX b = { x, y, 0, x + 1, y + 1, 1 };
			ctx_->CopySubresourceRegion(st, 0, (UINT)i, 0, 0, tex, 0, &b);
		}
		D3D11_MAPPED_SUBRESOURCE ms = {};
		const bool ok = SUCCEEDED(ctx_->Map(st, 0, D3D11_MAP_READ, 0, &ms));
		if (ok) {
			const unsigned char* p = (const unsigned char*)ms.pData;
			for (int i = 0; i < 5; ++i) {
				const unsigned char* q = p + i * 4;
				out[i][0] = bgr ? q[2] : q[0]; out[i][1] = q[1]; out[i][2] = bgr ? q[0] : q[2]; out[i][3] = q[3];
			}
			ctx_->Unmap(st, 0);
		} else why = "could not read the colours";
		release(st);
		return ok;
	}
	// The five points: middles of the quarters and the centre of a w x h target.
	static void probePoints(int w, int h, int pts[5][2]) {
		const int q[5][2] = { { 1, 1 }, { 3, 1 }, { 2, 2 }, { 1, 3 }, { 3, 3 } };
		for (int i = 0; i < 5; ++i) { pts[i][0] = w * q[i][0] / 4; pts[i][1] = h * q[i][1] / 4; }
	}
	// Debug: the render target bound right now (when Lumen starts drawing): size, format, five pixels. It is remembered,
	// so the next frame can read it again before Fusion draws (probeHeld).
	std::string probeScene(int winW, int winH) override {
		ID3D11RenderTargetView* rtv = nullptr; ID3D11DepthStencilView* dsv = nullptr;
		ctx_->OMGetRenderTargets(1, &rtv, &dsv);
		release(dsv);
		if (!rtv) return "no render target bound";
		ID3D11Resource* res = nullptr; rtv->GetResource(&res); release(rtv);
		ID3D11Texture2D* tex = nullptr;
		if (!res || FAILED(res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&tex)) || !tex) { release(res); return "bound target is not a 2D texture"; }
		release(res);
		if (tex != heldTex_) { release(heldTex_); heldTex_ = tex; heldTex_->AddRef(); }
		D3D11_TEXTURE2D_DESC d = {}; tex->GetDesc(&d);
		char head[200];
		std::snprintf(head, sizeof head, "bound target %ux%u, format %d, samples %u, window %dx%d", d.Width, d.Height, (int)d.Format, d.SampleDesc.Count, winW, winH);
		std::string out = head;
		int pts[5][2], px[5][4]; std::string why;
		probePoints((int)d.Width, (int)d.Height, pts);
		if (readPixels(tex, pts, px, why))
			for (int i = 0; i < 5; ++i) { char t[80]; std::snprintf(t, sizeof t, "; at %d,%d: R%d G%d B%d", pts[i][0], pts[i][1], px[i][0], px[i][1], px[i][2]); out += t; }
		else out += " (" + why + ")";
		release(tex);
		return out;
	}
	// Wall colours: the target bound when Lumen starts drawing is Fusion's picture of the frame (the scene colour check
	// showed it holds the finished frame until the next one starts).
	void noteTarget() override {
		ID3D11RenderTargetView* rtv = nullptr; ID3D11DepthStencilView* dsv = nullptr;
		ctx_->OMGetRenderTargets(1, &rtv, &dsv);
		release(dsv);
		if (!rtv) return;
		ID3D11Resource* res = nullptr; rtv->GetResource(&res); release(rtv);
		ID3D11Texture2D* tex = nullptr;
		if (res && SUCCEEDED(res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&tex)) && tex) {
			if (tex != heldTex_) { release(heldTex_); heldTex_ = tex; heldTex_->AddRef(); }
			release(tex);
		}
		release(res);
	}
	std::uint64_t copyBytes() const {
		std::uint64_t b = 0; D3D11_TEXTURE2D_DESC d = {};
		if (sceneCopy_) { sceneCopy_->GetDesc(&d); b += (std::uint64_t)d.Width * d.Height * 4; }
		if (lmCopy_) { lmCopy_->GetDesc(&d); b += (std::uint64_t)d.Width * d.Height * 4; }
		return b;
	}
	// A copy of a texture we can read in a shader, recreated when the source's size or format changes.
	bool ensureCopy(ID3D11Texture2D* src, ID3D11Texture2D*& dst, ID3D11ShaderResourceView*& srv) {
		D3D11_TEXTURE2D_DESC d = {}; src->GetDesc(&d);
		if (dst) { D3D11_TEXTURE2D_DESC c = {}; dst->GetDesc(&c); if (c.Width == d.Width && c.Height == d.Height && c.Format == d.Format) return true; }
		release(srv); release(dst);
		if (d.SampleDesc.Count != 1) return false;
		D3D11_TEXTURE2D_DESC n = {};
		n.Width = d.Width; n.Height = d.Height; n.MipLevels = 1; n.ArraySize = 1; n.Format = d.Format; n.SampleDesc.Count = 1;
		n.Usage = D3D11_USAGE_DEFAULT; n.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		if (FAILED(dev_->CreateTexture2D(&n, nullptr, &dst)) || FAILED(dev_->CreateShaderResourceView(dst, nullptr, &srv))) { release(srv); release(dst); return false; }
		return true;
	}
	void captureScene(int camX, int camY) override {
		sceneValid_ = false;
		if (!heldTex_ || !lmTex_ || lastPixel_ <= 0) return;
		if (!ensureCopy(heldTex_, sceneCopy_, sceneSrv_) || !ensureCopy(lmTex_, lmCopy_, lmSrv_)) return;
		ctx_->CopyResource(sceneCopy_, heldTex_);
		ctx_->CopyResource(lmCopy_, lmTex_);
		{ D3D11_TEXTURE2D_DESC d = {}; heldTex_->GetDesc(&d); captureBytes_ += (std::uint64_t)d.Width * d.Height * 4; }
		sceneCamX_ = (float)camX; sceneCamY_ = (float)camY;
		sceneLmX_ = lastOriginX_; sceneLmY_ = lastOriginY_; sceneLmPixel_ = lastPixel_;
		sceneValid_ = true; ++captures_;
	}
	std::string probeHeld(int camX, int camY) override {
		if (!heldTex_) return "no target remembered yet";
		D3D11_TEXTURE2D_DESC d = {}; heldTex_->GetDesc(&d);
		int pts[5][2], px[5][4], lm[5][4]; std::string why;
		probePoints((int)d.Width, (int)d.Height, pts);
		if (!readPixels(heldTex_, pts, px, why)) return "remembered target: " + why;
		// Lumen's own overlay at the same window pixels: its lightmap texel there (lightmap pixel = (camera + window pixel -
		// origin) / pixel size, from the last pass)
		bool haveLm = false;
		if (lmTex_ && lastPixel_ > 0) {
			int lp[5][2];
			for (int i = 0; i < 5; ++i) { lp[i][0] = (int)std::floor((camX + pts[i][0] - lastOriginX_) / lastPixel_); lp[i][1] = (int)std::floor((camY + pts[i][1] - lastOriginY_) / lastPixel_); }
			std::string w2; haveLm = readPixels(lmTex_, lp, lm, w2);
		}
		std::string out = "previous frame, before Fusion draws:";
		for (int i = 0; i < 5; ++i) {
			char t[200];
			std::snprintf(t, sizeof t, " at %d,%d: R%d G%d B%d", pts[i][0], pts[i][1], px[i][0], px[i][1], px[i][2]);
			out += t;
			if (haveLm) {
				// worked back: scene = (picture - overlay colour x coverage) / (1 - coverage), overlay colour not premultiplied
				const float a = lm[i][3] / 255.0f;
				std::snprintf(t, sizeof t, " (Lumen overlay R%d G%d B%d A%d", lm[i][0], lm[i][1], lm[i][2], lm[i][3]); out += t;
				if (a < 0.97f) {
					int sc[3];
					for (int c = 0; c < 3; ++c) sc[c] = (int)std::lround((std::min)(255.0f, (std::max)(0.0f, (px[i][c] - lm[i][c] * a) / (1 - a))));
					std::snprintf(t, sizeof t, ", scene worked back R%d G%d B%d)", sc[0], sc[1], sc[2]); out += t;
				} else out += ", too dark to work back)";
			}
			out += ";";
		}
		return out;
	}

	bool render(const GpuFrame& f, std::string& err) override {
		if (f.width <= 0 || f.height <= 0) { err = "empty frame"; return false; }
		const int n = (int)(std::min)((size_t)kGpuMaxLights, f.lights.size());
		passBytes_ = 0;
		if (!ensureHits(n, err)) return false;
		// hits: one row per light. Rows of lights that moved (or whose obstacles changed) are recast by the ray pass when
		// the rays are on the graphics card, else uploaded from the processor's rays.
		rowIds_.resize(hitsRows_, -1); rowVersions_.resize(hitsRows_, 0);
		castRows_.clear();
		for (int i = 0; i < n; ++i) {
			const GpuLight& L = f.lights[i];
			if (rowIds_[i] == L.id && rowVersions_[i] == L.hitsVersion) continue;
			if (f.raysOnGpu) { if (L.rays > 0) castRows_.push_back((UINT)i); }
			else if (L.rays > 0 && L.hits) {
				D3D11_BOX box = { 0, (UINT)i, 0, (UINT)L.rays, (UINT)i + 1, 1 };
				ctx_->UpdateSubresource(hitsTex_, 0, &box, L.hits, (UINT)(L.rays * sizeof(float)), 0);
				passBytes_ += (std::uint64_t)L.rays * sizeof(float);
			}
			rowIds_[i] = L.id; rowVersions_[i] = L.hitsVersion;
		}
		if (f.raysOnGpu && !rayOk_) { err = "ray pass not available"; return false; }
		raysCast_ += (long)castRows_.size();
		// obstacle mask, when the grid changed
		const int mw = (std::max)(1, f.maskW), mh = (std::max)(1, f.maskH);
		if (!ensureMask(mw, mh, err)) return false;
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
				}
				++maskFullUploads_; passBytes_ += (std::uint64_t)f.maskW * f.maskH * 2;
			}
			else { const UINT16 zero = 0; D3D11_BOX b = { 0, 0, 0, 1, 1, 1 }; ctx_->UpdateSubresource(maskTex_, 0, &b, &zero, 2, 0); }
			if (maskStage_.capacity() > ((size_t)1 << 20)) std::vector<std::uint16_t>().swap(maskStage_);   // not kept between sends
			maskVersion_ = f.maskVersion; maskFilled_ = true;
		}
		FrameCB fc = {};
		fc.originX = f.originX; fc.originY = f.originY; fc.pixel = f.pixel; fc.cell = f.cell;
		fc.ambient = f.ambient; fc.soft = f.soft; fc.lightCount = (UINT)n; fc.tint = f.tint ? 1u : 0u;
		fc.ambR = ((f.ambientColor >> 16) & 0xFF) / 255.0f; fc.ambG = ((f.ambientColor >> 8) & 0xFF) / 255.0f; fc.ambB = (f.ambientColor & 0xFF) / 255.0f;
		fc.premultiply = f.premultiply ? 1.0f : 0.0f;
		fc.maskX = f.maskX; fc.maskY = f.maskY; fc.maskW = f.fillMask ? f.maskW : 0; fc.maskH = f.fillMask ? f.maskH : 0;
		ctx_->UpdateSubresource(cbFrame_, 0, nullptr, &fc, 0, 0);
		passBytes_ += sizeof fc;
		++passNo_;
		lights_.resize((size_t)(std::max)(1, n));
		for (int i = 0; i < n; ++i) {
			const GpuLight& L = f.lights[i];
			LightCB& c = lights_[i];
			c = LightCB{};
			c.x = L.x; c.y = L.y; c.radius = L.radius; c.brightness = L.brightness;
			c.falloff = L.falloff; c.edge = L.edge; c.rays = (float)((L.hits || f.raysOnGpu) ? L.rays : 0); c.row = (float)i;   // rays on the card: no processor hits, still rays
			// per light effects ride in the spare high bits: soft shadow size (pixels) above the colour, haze above the mask
			c.color = (L.color & 0xFFFFFF) | ((UINT)(std::min)(255.0f, (std::max)(0.0f, L.shadowSoft)) << 24);
			c.solidMask = (L.solidMask & 0xFFFF) | ((UINT)(std::min)(255.0f, (std::max)(0.0f, L.haze * 255.0f + 0.5f)) << 16);
			c.shape = (UINT)L.sp.shape | ((UINT)imageSlot(L.mask) << 8) | ((UINT)imageSlot(L.proj) << 16);
			c.softness = L.sp.softness; c.p0 = L.sp.p0; c.p1 = L.sp.p1; c.cosR = L.sp.cosR; c.sinR = L.sp.sinR;
		}
		{
			D3D11_MAPPED_SUBRESOURCE ms = {};
			if (FAILED(ctx_->Map(cbLights_, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) { err = "light buffer not writable"; return false; }
			std::memcpy(ms.pData, lights_.data(), sizeof(LightCB) * (size_t)n);
			ctx_->Unmap(cbLights_, 0);
		}
		passBytes_ += sizeof(LightCB) * (std::uint64_t)n;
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

		SavedState st;
		st.save(ctx_);
		if (!st.rtv) { st.restore(ctx_); err = "no render target bound (BeginRendering)"; return false; }
		{   // remembered for the scene colour check (Lumen's own overlay at a window pixel)
			ID3D11Resource* r = nullptr; st.rtv->GetResource(&r);
			ID3D11Texture2D* t = nullptr;
			if (r && SUCCEEDED(r->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t)) && t) { if (t != lmTex_) { release(lmTex_); lmTex_ = t; lmTex_->AddRef(); } release(t); }
			release(r);
			lastOriginX_ = f.originX; lastOriginY_ = f.originY; lastPixel_ = f.pixel;
		}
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
			rc.texW = (UINT)kGpuMaxRays; rc.texH = (UINT)hitsRows_;
			for (size_t q = 0; q < castRows_.size() && q < (size_t)kGpuMaxLights; ++q) rc.rows[q] = castRows_[q];
			ctx_->UpdateSubresource(cbRays_, 0, nullptr, &rc, 0, 0);
			passBytes_ += sizeof rc;
			ID3D11ShaderResourceView* none5[5] = { nullptr, nullptr, nullptr, nullptr, nullptr };
			ctx_->PSSetShaderResources(0, 5, none5);
			ctx_->OMSetRenderTargets(1, &hitsRtv_, nullptr);
			D3D11_VIEWPORT rvp = { 0, 0, (FLOAT)kGpuMaxRays, (FLOAT)hitsRows_, 0, 1 };
			ctx_->RSSetViewports(1, &rvp);
			ctx_->VSSetShader(rayVs_, nullptr, 0); ctx_->PSSetShader(rayPs_, nullptr, 0);
			ID3D11Buffer* vcb[3] = { cbFrame_, cbLights_, cbRays_ };
			ctx_->VSSetConstantBuffers(0, 3, vcb);
			ID3D11Buffer* pcb[2] = { cbFrame_, cbLights_ };
			ctx_->PSSetConstantBuffers(0, 2, pcb);
			ID3D11ShaderResourceView* maskOnly[2] = { nullptr, maskSrv_ };
			ctx_->PSSetShaderResources(0, 2, maskOnly);
			ctx_->DrawInstanced(6, (UINT)(std::min)(castRows_.size(), (size_t)kGpuMaxLights), 0, 0);
			ID3D11RenderTargetView* noRt = nullptr;
			ctx_->OMSetRenderTargets(1, &noRt, nullptr);       // the ray texture is read by the shading pass next
		}
		// global illumination: seeds (light hitting walls) into one grid texture, then spreading steps back and forth
		// between the two (one cell per step); the shading pass reads the last
		GiCB gc = {};
		ID3D11ShaderResourceView* giResult = nullptr;
		giSteps_ = 0;
		if (f.giStrength > 0 && f.giW > 0 && f.giH > 0 && giOk_ && ensureGi(f.giW, f.giH)) {
			gc.giX = f.giX; gc.giY = f.giY; gc.giW = f.giW; gc.giH = f.giH;
			gc.cell = f.giCell; gc.strength = f.giStrength; gc.decay = f.giDecay; gc.decayDiag = std::pow(f.giDecay, 1.41421356f); gc.depth = f.giDepth;
			const bool colours = f.giWallColours > 0 && sceneValid_;
			gc.premultiplied = f.premultiply ? 1.0f : 0.0f; gc.wallColours = colours ? f.giWallColours : 0.0f; gc.prevPixel = sceneLmPixel_;
			gc.sceneX = sceneCamX_; gc.sceneY = sceneCamY_; gc.lmX = sceneLmX_; gc.lmY = sceneLmY_;
			wallColoursUsed_ = colours;
			ctx_->UpdateSubresource(cbGi_, 0, nullptr, &gc, 0, 0);
			passBytes_ += sizeof gc;
			ID3D11ShaderResourceView* none9[9] = { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr };
			ctx_->PSSetShaderResources(0, 9, none9);
			ctx_->VSSetShader(vs_, nullptr, 0); ctx_->PSSetShader(giSeedPs_, nullptr, 0);
			ID3D11Buffer* gcb[4] = { cbFrame_, cbLights_, nullptr, cbGi_ };
			ctx_->PSSetConstantBuffers(0, 4, gcb);
			D3D11_VIEWPORT gvp = { 0, 0, (FLOAT)f.giW, (FLOAT)f.giH, 0, 1 };
			ctx_->RSSetViewports(1, &gvp);
			// the wall colour memory follows the grid: a new cell size forgets it; a scrolled grid shifts it by whole cells
			if (colours) {
				const FLOAT zero[4] = { 0, 0, 0, 0 };
				if (!albValid_ || albCell_ != f.giCell) { ctx_->ClearRenderTargetView(albRtv_[albCur_], zero); }
				else if (albX_ != f.giX || albY_ != f.giY || albW_ != f.giW || albH_ != f.giH) {
					const int dx = albX_ - f.giX, dy = albY_ - f.giY;   // where the old grid's cell (0, 0) lies in the new one
					ctx_->ClearRenderTargetView(albRtv_[1 - albCur_], zero);
					const int sx0 = (std::max)(0, -dx), sy0 = (std::max)(0, -dy);
					const int sx1 = (std::min)(albW_, f.giW - dx), sy1 = (std::min)(albH_, f.giH - dy);
					if (sx1 > sx0 && sy1 > sy0) {
						D3D11_BOX b = { (UINT)sx0, (UINT)sy0, 0, (UINT)sx1, (UINT)sy1, 1 };
						ctx_->CopySubresourceRegion(albTex_[1 - albCur_], 0, (UINT)(sx0 + dx), (UINT)(sy0 + dy), 0, albTex_[albCur_], 0, &b);
					}
					albCur_ = 1 - albCur_;
				}
				albValid_ = true; albCell_ = f.giCell; albX_ = f.giX; albY_ = f.giY; albW_ = f.giW; albH_ = f.giH;
			}
			ID3D11RenderTargetView* seedOut[2] = { giRtv_[0], albRtv_[1 - albCur_] };
			ctx_->OMSetRenderTargets(2, seedOut, nullptr);
			ID3D11ShaderResourceView* seedIn[9] = { hitsSrv_, maskSrv_, nullptr, nullptr, imagesSrv_, nullptr, colours ? sceneSrv_ : nullptr, colours ? lmSrv_ : nullptr,
			                                        colours ? albSrv_[albCur_] : nullptr };
			ctx_->PSSetShaderResources(0, 9, seedIn);
			ctx_->Draw(3, 0);
			ID3D11ShaderResourceView* noCopies[3] = { nullptr, nullptr, nullptr };
			ctx_->PSSetShaderResources(6, 3, noCopies);
			if (colours) albCur_ = 1 - albCur_;              // what was written is the memory now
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
			giResult = giSrv_[cur]; giSteps_ = f.giSteps;
		}
		if (cbGi_ && !giSteps_) { ctx_->UpdateSubresource(cbGi_, 0, nullptr, &gc, 0, 0); }   // strength 0: the shading pass skips it
		ctx_->VSSetShader(vs_, nullptr, 0); ctx_->PSSetShader(ps_, nullptr, 0); ctx_->GSSetShader(nullptr, nullptr, 0);
		ID3D11Buffer* cbs[4] = { cbFrame_, cbLights_, nullptr, cbGi_ };
		ctx_->PSSetConstantBuffers(0, 4, cbs);
		ID3D11ShaderResourceView* srvs[6] = { hitsSrv_, maskSrv_, tilesSrv_, indexSrv_, imagesSrv_, giResult };
		ctx_->PSSetShaderResources(0, 6, srvs);
		ctx_->RSSetState(rs_);
		D3D11_VIEWPORT vp = { 0, 0, (FLOAT)f.width, (FLOAT)f.height, 0, 1 };
		ctx_->RSSetViewports(1, &vp);
		const FLOAT bf[4] = { 0, 0, 0, 0 };
		ctx_->OMSetBlendState(nullptr, bf, 0xFFFFFFFF);         // write the result as it is (no blending into the target)
		ctx_->OMSetDepthStencilState(dss_, 0);
		ID3D11RenderTargetView* rtv = st.rtv;
		ctx_->OMSetRenderTargets(1, &rtv, nullptr);
		ctx_->Draw(3, 0);
		if (tm) { ctx_->End(tm->end); ctx_->End(tm->disjoint); tm->pending = true; }
		ID3D11ShaderResourceView* none[9] = { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr };
		ctx_->PSSetShaderResources(0, 9, none);
		st.restore(ctx_);
		return true;
	}

private:
	static constexpr int kImageSlots = 32;
	// The texture slice (1-based, 0 = none) holding image `im`, uploading it into the least recently used slice when it is
	// not there yet. A slice used by this pass is never taken; with more than kImageSlots images in one pass the rest get none.
	int imageSlot(const LightImage* im) {
		if (!im || im->px.size() != (size_t)kLightImageSize * kLightImageSize) return 0;
		for (int i = 0; i < kImageSlots; ++i) if (slotUid_[i] == im->uid) { slotUsed_[i] = passNo_; return i + 1; }
		int best = -1;
		for (int i = 0; i < kImageSlots; ++i) if (slotUsed_[i] != passNo_ && (best < 0 || slotUsed_[i] < slotUsed_[best])) best = i;
		if (best < 0) { ++imagesDropped_; return 0; }
		std::vector<std::uint32_t> rgba(im->px.size());
		for (size_t k = 0; k < im->px.size(); ++k) {     // 0xAARRGGBB -> bytes R, G, B, A
			const std::uint32_t v = im->px[k];
			rgba[k] = ((v >> 16) & 0xFF) | (v & 0xFF00) | ((v & 0xFF) << 16) | (v & 0xFF000000u);
		}
		ctx_->UpdateSubresource(imagesTex_, D3D11CalcSubresource(0, (UINT)best, 1), nullptr, rgba.data(), (UINT)(kLightImageSize * 4), 0);
		passBytes_ += (std::uint64_t)kLightImageSize * kLightImageSize * 4;
		slotUid_[best] = im->uid; slotUsed_[best] = passNo_; ++imageUploads_;
		return best + 1;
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
		td.Width = kGpuMaxRays; td.Height = (UINT)want; td.MipLevels = 1; td.ArraySize = 1;
		td.Format = DXGI_FORMAT_R32_FLOAT; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
		td.BindFlags = D3D11_BIND_SHADER_RESOURCE | (rayOk_ ? D3D11_BIND_RENDER_TARGET : 0);
		if (FAILED(dev_->CreateTexture2D(&td, nullptr, &hitsTex_)) || FAILED(dev_->CreateShaderResourceView(hitsTex_, nullptr, &hitsSrv_))) {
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
				err = "light index buffer not created"; return false;
			}
			indexCap_ = cap;
		}
		return true;
	}
	// The two global illumination grid textures (16-bit float RGBA, render targets), kept while the size fits.
	bool ensureGi(int w, int h) {
		if (giTex_[0] && w <= giTexW_ && h <= giTexH_) { giW_ = w; giH_ = h; return true; }
		for (int i = 0; i < 2; ++i) { release(giRtv_[i]); release(giSrv_[i]); release(giTex_[i]); }
		D3D11_TEXTURE2D_DESC td = {};
		td.Width = (UINT)w; td.Height = (UINT)h; td.MipLevels = 1; td.ArraySize = 1;
		td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
		td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
		for (int i = 0; i < 2; ++i)
			if (FAILED(dev_->CreateTexture2D(&td, nullptr, &giTex_[i])) || FAILED(dev_->CreateShaderResourceView(giTex_[i], nullptr, &giSrv_[i])) ||
			    FAILED(dev_->CreateRenderTargetView(giTex_[i], nullptr, &giRtv_[i]))) { giOk_ = false; giTexW_ = giTexH_ = 0; return false; }
		for (int i = 0; i < 2; ++i) { release(albRtv_[i]); release(albSrv_[i]); release(albTex_[i]); }
		td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;   // wall colours, 0..1, a = known
		for (int i = 0; i < 2; ++i)
			if (FAILED(dev_->CreateTexture2D(&td, nullptr, &albTex_[i])) || FAILED(dev_->CreateShaderResourceView(albTex_[i], nullptr, &albSrv_[i])) ||
			    FAILED(dev_->CreateRenderTargetView(albTex_[i], nullptr, &albRtv_[i]))) { giOk_ = false; giTexW_ = giTexH_ = 0; return false; }
		albValid_ = false;
		giTexW_ = w; giTexH_ = h; giW_ = w; giH_ = h;
		return true;
	}
	bool ensureMask(int w, int h, std::string& err) {
		if (maskTex_ && w == maskW_ && h == maskH_) return true;
		release(maskSrv_); release(maskTex_);
		D3D11_TEXTURE2D_DESC td = {};
		td.Width = (UINT)w; td.Height = (UINT)h; td.MipLevels = 1; td.ArraySize = 1;
		td.Format = DXGI_FORMAT_R16_UINT; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		if (FAILED(dev_->CreateTexture2D(&td, nullptr, &maskTex_)) || FAILED(dev_->CreateShaderResourceView(maskTex_, nullptr, &maskSrv_))) {
			err = "obstacle texture not created"; return false;
		}
		maskW_ = w; maskH_ = h; maskFilled_ = false;
		return true;
	}

	ID3D11Device* dev_; ID3D11DeviceContext* ctx_;
	D3D_FEATURE_LEVEL level_ = D3D_FEATURE_LEVEL_10_0;
	ID3D11VertexShader* vs_ = nullptr; ID3D11PixelShader* ps_ = nullptr;
	ID3D11Buffer* cbFrame_ = nullptr; ID3D11Buffer* cbLights_ = nullptr;
	ID3D11RasterizerState* rs_ = nullptr; ID3D11DepthStencilState* dss_ = nullptr;
	ID3D11Texture2D* hitsTex_ = nullptr; ID3D11ShaderResourceView* hitsSrv_ = nullptr; ID3D11RenderTargetView* hitsRtv_ = nullptr; int hitsRows_ = 0;
	ID3D11VertexShader* rayVs_ = nullptr; ID3D11PixelShader* rayPs_ = nullptr; ID3D11Buffer* cbRays_ = nullptr;
	bool rayOk_ = false; std::vector<UINT> castRows_; long raysCast_ = 0;
	ID3D11PixelShader* giSeedPs_ = nullptr; ID3D11PixelShader* giStepPs_ = nullptr; ID3D11PixelShader* giBlurPs_ = nullptr; ID3D11Buffer* cbGi_ = nullptr;
	// wall colour memory: two textures (read the previous, write the next), aligned to the grid of the last pass
	ID3D11Texture2D* albTex_[2] = { nullptr, nullptr }; ID3D11ShaderResourceView* albSrv_[2] = { nullptr, nullptr }; ID3D11RenderTargetView* albRtv_[2] = { nullptr, nullptr };
	int albCur_ = 0; bool albValid_ = false; int albX_ = 0, albY_ = 0, albW_ = 0, albH_ = 0; float albCell_ = 0;
	ID3D11Texture2D* giTex_[2] = { nullptr, nullptr }; ID3D11ShaderResourceView* giSrv_[2] = { nullptr, nullptr }; ID3D11RenderTargetView* giRtv_[2] = { nullptr, nullptr };
	bool giOk_ = false; int giW_ = 0, giH_ = 0, giTexW_ = 0, giTexH_ = 0, giSteps_ = 0;
	ID3D11Texture2D* heldTex_ = nullptr;     // Fusion's target when Lumen draws (wall colours, scene colour check)
	ID3D11Texture2D* sceneCopy_ = nullptr; ID3D11ShaderResourceView* sceneSrv_ = nullptr;   // wall colours: the previous frame
	ID3D11Texture2D* lmCopy_ = nullptr; ID3D11ShaderResourceView* lmSrv_ = nullptr;         // and Lumen's overlay of it
	bool sceneValid_ = false, wallColoursUsed_ = false; long captures_ = 0; std::uint64_t captureBytes_ = 0;
	float sceneCamX_ = 0, sceneCamY_ = 0, sceneLmX_ = 0, sceneLmY_ = 0, sceneLmPixel_ = 0;
	ID3D11Texture2D* lmTex_ = nullptr;       // scene colour check: Lumen's lightmap target
	float lastOriginX_ = 0, lastOriginY_ = 0, lastPixel_ = 0;
	ID3D11Texture2D* maskTex_ = nullptr; ID3D11ShaderResourceView* maskSrv_ = nullptr; int maskW_ = 0, maskH_ = 0;
	std::uint64_t maskVersion_ = ~0ull; bool maskFilled_ = false;
	long maskFullUploads_ = 0, maskPartial_ = 0;
	std::vector<std::uint16_t> maskStage_;      // cells being sent; freed after a large send
	std::vector<int> rowIds_; std::vector<std::uint64_t> rowVersions_;
	std::vector<LightCB> lights_;
	GpuTiles tiles_;
	ID3D11Texture2D* imagesTex_ = nullptr; ID3D11ShaderResourceView* imagesSrv_ = nullptr;
	std::uint64_t slotUid_[kImageSlots] = {}; std::uint64_t slotUsed_[kImageSlots] = {}; std::uint64_t passNo_ = 1;
	long imageUploads_ = 0, imagesDropped_ = 0;
	ID3D11Texture2D* tilesTex_ = nullptr; ID3D11ShaderResourceView* tilesSrv_ = nullptr; int tilesW_ = 0, tilesH_ = 0;
	ID3D11Buffer* indexBuf_ = nullptr; ID3D11ShaderResourceView* indexSrv_ = nullptr; int indexCap_ = 0;
	Timer timers_[4];
	double gpuMs_ = -1;
	std::uint64_t passBytes_ = 0;
};

} // namespace

std::unique_ptr<GpuRenderer> GpuRenderer::createD3D11(void* device, void* context, std::string& error) {
	if (!device || !context) { error = "Fusion gave no Direct3D 11 device"; return nullptr; }
	auto r = std::make_unique<D3D11Renderer>(static_cast<ID3D11Device*>(device), static_cast<ID3D11DeviceContext*>(context));
	if (!r->init(error)) return nullptr;
	return r;
}

} // namespace lumen
#endif // _WIN32

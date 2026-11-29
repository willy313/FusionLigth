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
	UINT color, solidMask, pad0, pad1;
};
static_assert(sizeof(LightCB) == 48, "matches struct LightData");

// The pipeline state this renderer changes, saved before drawing and put back afterwards.
struct SavedState {
	ID3D11InputLayout* layout = nullptr; D3D11_PRIMITIVE_TOPOLOGY topo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
	ID3D11VertexShader* vs = nullptr; ID3D11PixelShader* ps = nullptr; ID3D11GeometryShader* gs = nullptr;
	ID3D11Buffer* psCB[2] = { nullptr, nullptr }; ID3D11ShaderResourceView* psSRV[2] = { nullptr, nullptr };
	ID3D11RasterizerState* rs = nullptr; D3D11_VIEWPORT vp[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]; UINT vpCount = 0;
	ID3D11BlendState* bs = nullptr; FLOAT blendFactor[4] = { 0, 0, 0, 0 }; UINT sampleMask = 0xFFFFFFFF;
	ID3D11DepthStencilState* dss = nullptr; UINT stencilRef = 0;
	ID3D11RenderTargetView* rtv = nullptr; ID3D11DepthStencilView* dsv = nullptr;
	void save(ID3D11DeviceContext* c) {
		c->IAGetInputLayout(&layout); c->IAGetPrimitiveTopology(&topo);
		c->VSGetShader(&vs, nullptr, nullptr); c->PSGetShader(&ps, nullptr, nullptr); c->GSGetShader(&gs, nullptr, nullptr);
		c->PSGetConstantBuffers(0, 2, psCB); c->PSGetShaderResources(0, 2, psSRV);
		c->RSGetState(&rs); vpCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE; c->RSGetViewports(&vpCount, vp);
		c->OMGetBlendState(&bs, blendFactor, &sampleMask); c->OMGetDepthStencilState(&dss, &stencilRef);
		c->OMGetRenderTargets(1, &rtv, &dsv);
	}
	void restore(ID3D11DeviceContext* c) {
		c->IASetInputLayout(layout); c->IASetPrimitiveTopology(topo);
		c->VSSetShader(vs, nullptr, 0); c->PSSetShader(ps, nullptr, 0); c->GSSetShader(gs, nullptr, 0);
		c->PSSetConstantBuffers(0, 2, psCB); c->PSSetShaderResources(0, 2, psSRV);
		c->RSSetState(rs); if (vpCount) c->RSSetViewports(vpCount, vp);
		c->OMSetBlendState(bs, blendFactor, sampleMask); c->OMSetDepthStencilState(dss, stencilRef);
		c->OMSetRenderTargets(1, &rtv, dsv);
		release(layout); release(vs); release(ps); release(gs); release(psCB[0]); release(psCB[1]);
		release(psSRV[0]); release(psSRV[1]); release(rs); release(bs); release(dss); release(rtv); release(dsv);
	}
};

class D3D11Renderer final : public GpuRenderer {
public:
	D3D11Renderer(ID3D11Device* d, ID3D11DeviceContext* c) : dev_(d), ctx_(c) { dev_->AddRef(); ctx_->AddRef(); }
	~D3D11Renderer() override {
		release(vs_); release(ps_); release(cbFrame_); release(cbLights_); release(rs_); release(dss_);
		release(hitsTex_); release(hitsSrv_); release(maskTex_); release(maskSrv_);
		release(ctx_); release(dev_);
	}

	bool init(std::string& err) {
		level_ = dev_->GetFeatureLevel();
		if (level_ < D3D_FEATURE_LEVEL_10_0) { err = "the graphics card is below Direct3D 10 level"; return false; }
		if (FAILED(dev_->CreateVertexShader(g_LumenVS, sizeof(g_LumenVS), nullptr, &vs_))) { err = "vertex shader not created"; return false; }
		if (FAILED(dev_->CreatePixelShader(g_LumenPS, sizeof(g_LumenPS), nullptr, &ps_))) { err = "pixel shader not created"; return false; }
		D3D11_BUFFER_DESC bd = {};
		bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		bd.ByteWidth = sizeof(FrameCB);
		if (FAILED(dev_->CreateBuffer(&bd, nullptr, &cbFrame_))) { err = "constant buffer not created"; return false; }
		bd.ByteWidth = sizeof(LightCB) * kGpuMaxLights;
		if (FAILED(dev_->CreateBuffer(&bd, nullptr, &cbLights_))) { err = "light buffer not created"; return false; }
		D3D11_RASTERIZER_DESC rd = {};
		rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE;
		if (FAILED(dev_->CreateRasterizerState(&rd, &rs_))) { err = "rasterizer state not created"; return false; }
		D3D11_DEPTH_STENCIL_DESC dd = {};
		dd.DepthEnable = FALSE; dd.StencilEnable = FALSE; dd.DepthFunc = D3D11_COMPARISON_ALWAYS; dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
		if (FAILED(dev_->CreateDepthStencilState(&dd, &dss_))) { err = "depth state not created"; return false; }
		return ensureHits(16, err) && ensureMask(1, 1, err);
	}

	std::string describe() const override {
		const char* lv = level_ >= D3D_FEATURE_LEVEL_11_0 ? "11" : level_ >= D3D_FEATURE_LEVEL_10_1 ? "10.1" : "10";
		return std::string("Direct3D 11, graphics level ") + lv;
	}

	bool render(const GpuFrame& f, std::string& err) override {
		if (f.width <= 0 || f.height <= 0) { err = "empty frame"; return false; }
		const int n = (int)(std::min)((size_t)kGpuMaxLights, f.lights.size());
		if (!ensureHits(n, err)) return false;
		// hits: one row per light; a row is uploaded only when its light or its rays changed
		rowIds_.resize(hitsRows_, -1); rowVersions_.resize(hitsRows_, 0);
		for (int i = 0; i < n; ++i) {
			const GpuLight& L = f.lights[i];
			if (rowIds_[i] == L.id && rowVersions_[i] == L.hitsVersion) continue;
			if (L.rays > 0 && L.hits) {
				D3D11_BOX box = { 0, (UINT)i, 0, (UINT)L.rays, (UINT)i + 1, 1 };
				ctx_->UpdateSubresource(hitsTex_, 0, &box, L.hits, (UINT)(L.rays * sizeof(float)), 0);
			}
			rowIds_[i] = L.id; rowVersions_[i] = L.hitsVersion;
		}
		// obstacle mask, when the grid changed
		const int mw = (std::max)(1, f.maskW), mh = (std::max)(1, f.maskH);
		if (!ensureMask(mw, mh, err)) return false;
		if (f.maskVersion != maskVersion_ || !maskFilled_) {
			if (f.mask && f.maskW > 0 && f.maskH > 0) ctx_->UpdateSubresource(maskTex_, 0, nullptr, f.mask, (UINT)f.maskW, 0);
			else { const UINT8 zero = 0; D3D11_BOX b = { 0, 0, 0, 1, 1, 1 }; ctx_->UpdateSubresource(maskTex_, 0, &b, &zero, 1, 0); }
			maskVersion_ = f.maskVersion; maskFilled_ = true;
		}
		FrameCB fc = {};
		fc.originX = f.originX; fc.originY = f.originY; fc.pixel = f.pixel; fc.cell = f.cell;
		fc.ambient = f.ambient; fc.soft = f.soft; fc.lightCount = (UINT)n; fc.tint = f.tint ? 1u : 0u;
		fc.ambR = ((f.ambientColor >> 16) & 0xFF) / 255.0f; fc.ambG = ((f.ambientColor >> 8) & 0xFF) / 255.0f; fc.ambB = (f.ambientColor & 0xFF) / 255.0f;
		fc.premultiply = f.premultiply ? 1.0f : 0.0f;
		fc.maskX = f.maskX; fc.maskY = f.maskY; fc.maskW = f.mask ? f.maskW : 0; fc.maskH = f.mask ? f.maskH : 0;
		ctx_->UpdateSubresource(cbFrame_, 0, nullptr, &fc, 0, 0);
		lights_.assign(kGpuMaxLights, LightCB{});
		for (int i = 0; i < n; ++i) {
			const GpuLight& L = f.lights[i];
			LightCB& c = lights_[i];
			c.x = L.x; c.y = L.y; c.radius = L.radius; c.brightness = L.brightness;
			c.falloff = L.falloff; c.edge = L.edge; c.rays = (float)(L.hits ? L.rays : 0); c.row = (float)i;
			c.color = L.color; c.solidMask = L.solidMask;
		}
		ctx_->UpdateSubresource(cbLights_, 0, nullptr, lights_.data(), 0, 0);

		SavedState st;
		st.save(ctx_);
		if (!st.rtv) { st.restore(ctx_); err = "no render target bound (BeginRendering)"; return false; }
		ctx_->IASetInputLayout(nullptr);
		ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		ctx_->VSSetShader(vs_, nullptr, 0); ctx_->PSSetShader(ps_, nullptr, 0); ctx_->GSSetShader(nullptr, nullptr, 0);
		ID3D11Buffer* cbs[2] = { cbFrame_, cbLights_ };
		ctx_->PSSetConstantBuffers(0, 2, cbs);
		ID3D11ShaderResourceView* srvs[2] = { hitsSrv_, maskSrv_ };
		ctx_->PSSetShaderResources(0, 2, srvs);
		ctx_->RSSetState(rs_);
		D3D11_VIEWPORT vp = { 0, 0, (FLOAT)f.width, (FLOAT)f.height, 0, 1 };
		ctx_->RSSetViewports(1, &vp);
		const FLOAT bf[4] = { 0, 0, 0, 0 };
		ctx_->OMSetBlendState(nullptr, bf, 0xFFFFFFFF);         // write the result as it is (no blending into the target)
		ctx_->OMSetDepthStencilState(dss_, 0);
		ID3D11RenderTargetView* rtv = st.rtv;
		ctx_->OMSetRenderTargets(1, &rtv, nullptr);
		ctx_->Draw(3, 0);
		ID3D11ShaderResourceView* none[2] = { nullptr, nullptr };
		ctx_->PSSetShaderResources(0, 2, none);
		st.restore(ctx_);
		return true;
	}

private:
	bool ensureHits(int rows, std::string& err) {
		if (hitsTex_ && rows <= hitsRows_) return true;
		int want = (std::max)(16, hitsRows_);
		while (want < rows) want *= 2;
		want = (std::min)(want, kGpuMaxLights);
		release(hitsSrv_); release(hitsTex_);
		D3D11_TEXTURE2D_DESC td = {};
		td.Width = kGpuMaxRays; td.Height = (UINT)want; td.MipLevels = 1; td.ArraySize = 1;
		td.Format = DXGI_FORMAT_R32_FLOAT; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		if (FAILED(dev_->CreateTexture2D(&td, nullptr, &hitsTex_)) || FAILED(dev_->CreateShaderResourceView(hitsTex_, nullptr, &hitsSrv_))) {
			err = "ray texture not created"; return false;
		}
		hitsRows_ = want;
		rowIds_.assign(hitsRows_, -1); rowVersions_.assign(hitsRows_, 0);   // new texture: every row goes up again
		return true;
	}
	bool ensureMask(int w, int h, std::string& err) {
		if (maskTex_ && w == maskW_ && h == maskH_) return true;
		release(maskSrv_); release(maskTex_);
		D3D11_TEXTURE2D_DESC td = {};
		td.Width = (UINT)w; td.Height = (UINT)h; td.MipLevels = 1; td.ArraySize = 1;
		td.Format = DXGI_FORMAT_R8_UINT; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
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
	ID3D11Texture2D* hitsTex_ = nullptr; ID3D11ShaderResourceView* hitsSrv_ = nullptr; int hitsRows_ = 0;
	ID3D11Texture2D* maskTex_ = nullptr; ID3D11ShaderResourceView* maskSrv_ = nullptr; int maskW_ = 0, maskH_ = 0;
	std::uint64_t maskVersion_ = ~0ull; bool maskFilled_ = false;
	std::vector<int> rowIds_; std::vector<std::uint64_t> rowVersions_;
	std::vector<LightCB> lights_;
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

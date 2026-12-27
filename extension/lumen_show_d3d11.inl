// Lumen: the lightmap and how it gets onto Fusion's frame, part of lumen_gpu_d3d11.cpp (included there, inside its
// namespace). The shading pass draws two textures: the light the picture is multiplied by, and the light in the air (haze,
// dust, lens flares) added on top, made only while something makes any. shaders/lumen_show.hlsl puts them over the frame.
// 16-bit floats: the light can be over 1 (gpuExpose), and dark, soft light shows no steps.
class ShowD3D11 {
public:
	explicit ShowD3D11(ID3D11Device* d) : dev_(d) {}
	~ShowD3D11() { freeTexture(0); freeTexture(1); release(ps_); release(cb_); release(light_); release(add_); release(smp_); }

	// The textures a w x h lightmap is drawn into (rtv: light, air or null).
	bool targets(int w, int h, bool air, ID3D11RenderTargetView* rtv[2], std::string& err) {
		if (w != w_ || h != h_) { freeTexture(0); freeTexture(1); w_ = w; h_ = h; }
		if (!air) freeTexture(1);
		for (int i = 0; i < (air ? 2 : 1); ++i) {
			if (tex_[i]) continue;
			D3D11_TEXTURE2D_DESC td = {};
			td.Width = (UINT)w; td.Height = (UINT)h; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; td.SampleDesc.Count = 1;
			td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
			if (FAILED(dev_->CreateTexture2D(&td, nullptr, &tex_[i])) || FAILED(dev_->CreateShaderResourceView(tex_[i], nullptr, &srv_[i])) ||
			    FAILED(dev_->CreateRenderTargetView(tex_[i], nullptr, &rtv_[i]))) { freeTexture(i); err = "lightmap texture not created"; return false; }
		}
		rtv[0] = rtv_[0]; rtv[1] = rtv_[1];
		return true;
	}
	// Over the frame, called with the pipeline state saved. target, vp: the frame and its viewport, which is the picture.
	bool draw(ID3D11DeviceContext* ctx, ID3D11VertexShader* vs, ID3D11RenderTargetView* target, const D3D11_VIEWPORT& vp, const GpuPlace& p, std::string& err) {
		if (!srv_[0]) { err = "no lightmap yet"; return false; }
		if (!ready(err)) return false;
		const float sx = vp.Width / (std::max)(1.0f, p.frameW), sy = vp.Height / (std::max)(1.0f, p.frameH);
		Consts c = {};
		c.rect[0] = vp.TopLeftX + p.x * sx; c.rect[1] = vp.TopLeftY + p.y * sy; c.rect[2] = (std::max)(1.0f, p.w * sx); c.rect[3] = (std::max)(1.0f, p.h * sy);
		c.size[0] = (float)w_; c.size[1] = (float)h_; c.dots = p.dots ? 1.0f : 0.0f;
		ctx->VSSetShader(vs, nullptr, 0); ctx->PSSetShader(ps_, nullptr, 0);
		ctx->PSSetConstantBuffers(0, 1, &cb_); ctx->PSSetSamplers(0, 1, &smp_);
		ctx->OMSetRenderTargets(1, &target, nullptr);
		ctx->RSSetViewports(1, &vp);
		const FLOAT bf[4] = { 0, 0, 0, 0 };
		for (int i = 0; i < (srv_[1] ? 2 : 1); ++i) {          // the light, then what is in the air
			c.scale = i ? 1.0f : 0.5f;
			ctx->UpdateSubresource(cb_, 0, nullptr, &c, 0, 0);
			ctx->PSSetShaderResources(0, 1, &srv_[i]);
			ctx->OMSetBlendState(i ? add_ : light_, bf, 0xFFFFFFFF);
			ctx->Draw(3, 0);
		}
		ID3D11ShaderResourceView* none = nullptr;
		ctx->PSSetShaderResources(0, 1, &none);
		return true;
	}
	std::uint64_t memoryBytes() const { return (std::uint64_t)w_ * h_ * 8 * ((tex_[0] ? 1 : 0) + (tex_[1] ? 1 : 0)); }

private:
	struct Consts { float rect[4]; float size[2]; float dots, scale; };
	static_assert(sizeof(Consts) == 32, "matches cbuffer Show");

	void freeTexture(int i) { release(rtv_[i]); release(srv_[i]); release(tex_[i]); }
	bool ready(std::string& err) {
		if (smp_) return true;
		release(ps_); release(cb_); release(light_); release(add_);
		D3D11_BUFFER_DESC bd = {}; bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; bd.ByteWidth = sizeof(Consts);
		// The light's colours: frame x the shader's colour, twice (so up to 2 x). The frame's own alpha: covered further where it is see-through
		// (a layer Fusion draws on its own first, for an effect: the darkness then still darkens what is below that layer).
		D3D11_BLEND_DESC md = {};
		D3D11_RENDER_TARGET_BLEND_DESC& t = md.RenderTarget[0];
		t.BlendEnable = TRUE;
		t.SrcBlend = D3D11_BLEND_DEST_COLOR; t.DestBlend = D3D11_BLEND_SRC_COLOR; t.BlendOp = D3D11_BLEND_OP_ADD;
		t.SrcBlendAlpha = D3D11_BLEND_ONE; t.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA; t.BlendOpAlpha = D3D11_BLEND_OP_ADD;
		t.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
		D3D11_BLEND_DESC ad = md;                              // the air: added
		ad.RenderTarget[0].SrcBlend = ad.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
		D3D11_SAMPLER_DESC sd = {};
		sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR; sd.MaxLOD = D3D11_FLOAT32_MAX; sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
		sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		if (FAILED(dev_->CreatePixelShader(g_LumenShowPS, sizeof(g_LumenShowPS), nullptr, &ps_)) || FAILED(dev_->CreateBuffer(&bd, nullptr, &cb_)) ||
		    FAILED(dev_->CreateBlendState(&md, &light_)) || FAILED(dev_->CreateBlendState(&ad, &add_)) || FAILED(dev_->CreateSamplerState(&sd, &smp_))) { err = "shader or blend state not created"; return false; }
		return true;
	}

	ID3D11Device* dev_;                                       // the renderer's (it outlives this)
	ID3D11PixelShader* ps_ = nullptr; ID3D11Buffer* cb_ = nullptr; ID3D11BlendState* light_ = nullptr; ID3D11BlendState* add_ = nullptr; ID3D11SamplerState* smp_ = nullptr;
	ID3D11Texture2D* tex_[2] = { nullptr, nullptr }; ID3D11ShaderResourceView* srv_[2] = { nullptr, nullptr }; ID3D11RenderTargetView* rtv_[2] = { nullptr, nullptr };
	int w_ = 0, h_ = 0;
};

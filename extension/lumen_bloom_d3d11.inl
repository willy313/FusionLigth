// Lumen: bloom, part of lumen_gpu_d3d11.cpp (included there, inside its namespace). Works on the picture as it is on the
// render target bound when it is called: Fusion's frame with everything drawn so far, Lumen's light included. The shaders
// and what each step does: shaders/lumen_bloom.hlsl. Textures are made when bloom is first used and freed when it is off.
class BloomD3D11 {
public:
	explicit BloomD3D11(ID3D11Device* d) : dev_(d) {}
	~BloomD3D11() { freeTextures(); release(down_); release(up_); release(lay_); release(cb_); release(screen_); release(smp_); }

	void freeTextures() {
		release(copySrv_); release(copy_);
		for (Level& L : levels_) for (int i = 0; i < 2; ++i) { release(L.rtv[i]); release(L.srv[i]); release(L.tex[i]); }
		levels_.clear(); w_ = h_ = 0; bytes_ = 0;
	}
	std::uint64_t memoryBytes() const { return bytes_; }

	// Called with the pipeline state saved. target: the render target view; vp: its viewport, which is the picture.
	bool draw(ID3D11DeviceContext* ctx, ID3D11VertexShader* vs, ID3D11RenderTargetView* target, const D3D11_VIEWPORT& vp, const GpuBloom& b, std::string& err) {
		if (!ready(err)) return false;
		D3D11_RENDER_TARGET_VIEW_DESC vd; target->GetDesc(&vd);
		if (vd.ViewDimension != D3D11_RTV_DIMENSION_TEXTURE2D) { err = "the frame is not a plain picture (view kind " + std::to_string((int)vd.ViewDimension) + ")"; return false; }
		ID3D11Resource* res = nullptr; target->GetResource(&res);
		D3D11_TEXTURE2D_DESC td = {};
		{ ID3D11Texture2D* t = nullptr; if (res) res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&t); if (t) t->GetDesc(&td); release(t); }
		// the part of the frame shown: the viewport, in whole pixels, inside the target
		const int x0 = (std::max)(0, (int)std::floor(vp.TopLeftX + 0.5f)), y0 = (std::max)(0, (int)std::floor(vp.TopLeftY + 0.5f));
		const int x1 = (std::min)((int)td.Width, (int)std::floor(vp.TopLeftX + vp.Width + 0.5f)), y1 = (std::min)((int)td.Height, (int)std::floor(vp.TopLeftY + vp.Height + 0.5f));
		const int w = x1 - x0, h = y1 - y0;
		if (w < 8 || h < 8) { release(res); err = "no picture to read (" + std::to_string(w) + "x" + std::to_string(h) + ")"; return false; }
		if (!ensure(w, h, td.Format, vd.Format)) { release(res); err = "textures not created (" + std::to_string(w) + "x" + std::to_string(h) + ", format " + std::to_string((int)vd.Format) + ")"; return false; }
		ID3D11RenderTargetView* noRt = nullptr;
		ctx->OMSetRenderTargets(1, &noRt, nullptr);
		const D3D11_BOX box = { (UINT)x0, (UINT)y0, 0, (UINT)x1, (UINT)y1, 1 };
		ctx->CopySubresourceRegion(copy_, 0, 0, 0, 0, res, vd.Texture2D.MipSlice, &box);
		release(res);

		float weights[kGpuBloomLevels];
		const int n = (std::min)(gpuBloomWeights(b.size * (float)w / (std::max)(1.0f, b.winW), weights), (int)levels_.size());
		ctx->VSSetShader(vs, nullptr, 0);
		ctx->PSSetConstantBuffers(0, 1, &cb_);
		ctx->PSSetSamplers(0, 1, &smp_);
		const FLOAT bf[4] = { 0, 0, 0, 0 };
		ctx->OMSetBlendState(nullptr, bf, 0xFFFFFFFF);
		// smaller and smaller
		ctx->PSSetShader(down_, nullptr, 0);
		for (int k = 0; k < n; ++k) {
			Consts c = {};
			c.texel[0] = 1.0f / (k ? levels_[k - 1].w : w); c.texel[1] = 1.0f / (k ? levels_[k - 1].h : h);
			c.from = k ? -1.0f : (std::max)(0.0f, b.from);
			step(ctx, c, levels_[k].rtv[0], levels_[k].w, levels_[k].h, k ? levels_[k - 1].srv[0] : copySrv_, nullptr);
		}
		// and added up again
		ctx->PSSetShader(up_, nullptr, 0);
		for (int k = n - 2; k >= 0; --k) {
			const bool last = k == n - 2;
			Consts c = {};
			c.texel[0] = 1.0f / levels_[k + 1].w; c.texel[1] = 1.0f / levels_[k + 1].h;
			c.weights[0] = weights[k]; c.weights[1] = last ? weights[k + 1] : 1.0f;
			step(ctx, c, levels_[k].rtv[1], levels_[k].w, levels_[k].h, levels_[k].srv[0], levels_[k + 1].srv[last ? 0 : 1]);
		}
		// over the picture
		Consts c = {};
		c.texel[0] = 1.0f / levels_[0].w; c.texel[1] = 1.0f / levels_[0].h;
		c.strength = b.strength; c.steps = (float)b.ditherSteps; c.pattern = (float)(std::max)(1, b.pattern);
		c.view[0] = b.camX; c.view[1] = b.camY; c.view[2] = (std::max)(1.0f, b.winW); c.view[3] = (std::max)(1.0f, b.winH);
		ctx->PSSetShader(lay_, nullptr, 0);
		ctx->OMSetBlendState(screen_, bf, 0xFFFFFFFF);
		step(ctx, c, target, w, h, levels_[0].srv[n > 1 ? 1 : 0], nullptr, x0, y0);
		return true;
	}

private:
	struct Consts { float rect[4]; float texel[2]; float from, strength; float weights[2]; float steps, pattern; float view[4]; };
	static_assert(sizeof(Consts) == 64, "matches cbuffer Bloom");
	struct Level { int w = 0, h = 0; ID3D11Texture2D* tex[2] = { nullptr, nullptr }; ID3D11ShaderResourceView* srv[2] = { nullptr, nullptr }; ID3D11RenderTargetView* rtv[2] = { nullptr, nullptr }; };

	void step(ID3D11DeviceContext* ctx, Consts& c, ID3D11RenderTargetView* to, int w, int h, ID3D11ShaderResourceView* a, ID3D11ShaderResourceView* b, int x = 0, int y = 0) {
		c.rect[0] = (float)x; c.rect[1] = (float)y; c.rect[2] = (float)w; c.rect[3] = (float)h;
		ctx->UpdateSubresource(cb_, 0, nullptr, &c, 0, 0);
		ID3D11ShaderResourceView* none[2] = { nullptr, nullptr };
		ctx->PSSetShaderResources(0, 2, none);                 // (a texture is never read and written at once)
		ctx->OMSetRenderTargets(1, &to, nullptr);
		ID3D11ShaderResourceView* in[2] = { a, b };
		ctx->PSSetShaderResources(0, 2, in);
		const D3D11_VIEWPORT vp = { (FLOAT)x, (FLOAT)y, (FLOAT)w, (FLOAT)h, 0, 1 };
		ctx->RSSetViewports(1, &vp);
		ctx->Draw(3, 0);
	}
	bool ready(std::string& err) {
		if (smp_) return true;
		release(down_); release(up_); release(lay_); release(cb_); release(screen_);
		D3D11_BUFFER_DESC bd = {}; bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; bd.ByteWidth = sizeof(Consts);
		D3D11_BLEND_DESC sd = {};
		sd.RenderTarget[0].BlendEnable = TRUE;
		sd.RenderTarget[0].SrcBlend = D3D11_BLEND_INV_DEST_COLOR; sd.RenderTarget[0].DestBlend = D3D11_BLEND_ONE; sd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
		sd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO; sd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE; sd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
		sd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
		D3D11_SAMPLER_DESC md = {};
		md.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR; md.MaxLOD = D3D11_FLOAT32_MAX; md.ComparisonFunc = D3D11_COMPARISON_NEVER;
		md.AddressU = md.AddressV = md.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		if (FAILED(dev_->CreatePixelShader(g_LumenBloomDownPS, sizeof(g_LumenBloomDownPS), nullptr, &down_)) ||
		    FAILED(dev_->CreatePixelShader(g_LumenBloomUpPS, sizeof(g_LumenBloomUpPS), nullptr, &up_)) ||
		    FAILED(dev_->CreatePixelShader(g_LumenBloomPS, sizeof(g_LumenBloomPS), nullptr, &lay_)) ||
		    FAILED(dev_->CreateBuffer(&bd, nullptr, &cb_)) || FAILED(dev_->CreateBlendState(&sd, &screen_)) ||
		    FAILED(dev_->CreateSamplerState(&md, &smp_))) { err = "shaders not created"; return false; }
		return true;
	}
	bool ensure(int w, int h, DXGI_FORMAT format, DXGI_FORMAT view) {
		if (copySrv_ && w_ == w && h_ == h && format_ == format && view_ == view) return true;
		freeTextures();
		D3D11_TEXTURE2D_DESC td = {};
		td.Width = (UINT)w; td.Height = (UINT)h; td.MipLevels = 1; td.ArraySize = 1; td.Format = format; td.SampleDesc.Count = 1;
		td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
		sd.Format = view; sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; sd.Texture2D.MipLevels = 1;
		bool ok = SUCCEEDED(dev_->CreateTexture2D(&td, nullptr, &copy_)) && SUCCEEDED(dev_->CreateShaderResourceView(copy_, &sd, &copySrv_));
		bytes_ = (std::uint64_t)w * h * 4;
		// (16 bits per channel: with the 11-bit format every step rounds down, and a large glow came out darker and tinted)
		td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
		int lw = w, lh = h;
		for (int k = 0; ok && k < kGpuBloomLevels; ++k) {
			lw = (lw + 1) / 2; lh = (lh + 1) / 2;
			if (k && (lw < 2 || lh < 2)) break;
			Level L; L.w = lw; L.h = lh;
			td.Width = (UINT)lw; td.Height = (UINT)lh;
			for (int i = 0; ok && i < 2; ++i)
				ok = SUCCEEDED(dev_->CreateTexture2D(&td, nullptr, &L.tex[i])) && SUCCEEDED(dev_->CreateShaderResourceView(L.tex[i], nullptr, &L.srv[i])) &&
				     SUCCEEDED(dev_->CreateRenderTargetView(L.tex[i], nullptr, &L.rtv[i]));
			levels_.push_back(L);
			bytes_ += (std::uint64_t)lw * lh * 8 * 2;
		}
		if (!ok) { freeTextures(); return false; }
		w_ = w; h_ = h; format_ = format; view_ = view;
		return true;
	}

	ID3D11Device* dev_;                                       // the renderer's (it outlives this)
	ID3D11PixelShader* down_ = nullptr; ID3D11PixelShader* up_ = nullptr; ID3D11PixelShader* lay_ = nullptr;
	ID3D11Buffer* cb_ = nullptr; ID3D11BlendState* screen_ = nullptr; ID3D11SamplerState* smp_ = nullptr;
	ID3D11Texture2D* copy_ = nullptr; ID3D11ShaderResourceView* copySrv_ = nullptr;   // the picture as it was
	std::vector<Level> levels_;                               // half its size, a quarter, ...: [0] made smaller, [1] added up
	int w_ = 0, h_ = 0; DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN, view_ = DXGI_FORMAT_UNKNOWN;
	std::uint64_t bytes_ = 0;
};

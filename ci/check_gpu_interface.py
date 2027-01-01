"""Checks that the CPU side and the Direct3D 11 side of the GPU method agree on formats. The Windows-only renderer is not
compiled by the Linux tests, so a mismatch there would only show as a wrong picture in Fusion (it did: the obstacle map
was sent as 16 bits per cell into an 8-bit texture, so shapes came out stretched and backdrops cast no shadows)."""
import os, re, sys

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
rd = lambda p: open(os.path.join(root, p), encoding="utf-8").read()
hpp, d3d, hlsl = rd("core/lumen_gpu.hpp"), rd("extension/lumen_gpu_d3d11.cpp"), rd("shaders/lumen_gpu.hlsl")
errs = []
def need(c, m):
    if not c: errs.append(m)

mask_type = re.search(r"std::function<void\(int x, int y, int w, int h, std::(uint\d+)_t\* out\)> fillMask;", hpp)
need(mask_type, "GpuFrame::fillMask type not found")
if mask_type:
    bits = int(mask_type.group(1)[4:])
    body = d3d[d3d.find("bool ensureMask("):]
    body = body[:body.find("maskFilled_ = false")]
    need("DXGI_FORMAT_R%d_UINT" % bits in body, "obstacle map is %d bits per cell, but its texture (ensureMask) is not DXGI_FORMAT_R%d_UINT" % (bits, bits))
    need("(UINT)(f.maskW * %d)" % (bits // 8) in d3d and "(UINT)(b.w * %d)" % (bits // 8) in d3d,
         "obstacle map uploads must use a row pitch of (width) * %d bytes" % (bits // 8))
    need("std::vector<std::%s_t> maskStage_" % mask_type.group(1) in d3d, "obstacle map staging buffer must hold %s cells" % mask_type.group(1))
need("Texture2D<uint> gMaskTex" in hlsl, "shader obstacle map declaration")
need("DXGI_FORMAT_R32_FLOAT" in d3d and "Texture2D<float> gHits" in hlsl, "ray texture format (R32_FLOAT)")
need(re.search(r"c\.rays = \(float\)\(\(L\.hits \|\| f\.raysOnGpu\)", d3d), "lights must keep their ray count when the card casts the rays")
asm = rd("ci/assemble.py")
need("int4 gGiRect;" in hlsl and "float4 gGiP;" in hlsl and "float4 gGiQ;" in hlsl and "static_assert(sizeof(GiCB) == 48" in d3d and "gc.depth = f.giDepth" in d3d,
     "global illumination constants: int4 rect + 2 float4 on both sides")
need('"GISeedPS"' in asm and '"GIStepPS"' in asm and '"GIBlurPS"' in asm and "g_LumenGISeedPS" in d3d and "g_LumenGIStepPS" in d3d and "g_LumenGIBlurPS" in d3d,
     "global illumination shaders compiled and used")
need("Texture2D<float4> gGi : register(t5);" in hlsl and "PSSetShaderResources(0, 10, srvs)" in d3d, "global illumination grid bound at t5")
need("constexpr float kGiFloor = 0.05f;" in hpp and "static const float GI_FLOOR = 0.05;" in hlsl, "global illumination fade-out floor: same on both sides")
need("constexpr int kGiBlurPasses = 3;" in hpp and "kGiBlurPasses" in d3d and "decayKnight" in d3d, "smoothing passes and knight moves: the renderer runs what the reference does")
need("int4 gArRect;" in hlsl and "float4 gArP;" in hlsl and "static_assert(sizeof(ArCB) == 48" in d3d and "register(t6)" in hlsl and "PSSetShaderResources(0, 10, srvs)" in d3d and "register(t7)" in hlsl,
     "area light constants and grids: on both sides, grid at t6, mode 1 fill at t7")
need('"AreaSeedPS"' in asm and '"AreaStepPS"' in asm and '"AreaBlurPS"' in asm and "kAreaBlurPasses" in d3d and "constexpr int kAreaBlurPasses" in hpp,
     "area light shaders compiled; smoothing passes as in the reference")
need("L.spill * 255.0f" in d3d and "<< 24);   // light spill" in d3d and "(L.c.y >> 24) & 0xFF" in hlsl, "light spill strength packed above the haze (bits 24-31 of the solid mask)")
need("PSGetConstantBuffers(0, 7, psCB)" in d3d and "PSSetConstantBuffers(0, 7, psCB)" in d3d, "the 7 constant buffers used are saved and restored")
need("SHAPE_EMISSIVE = 4" in hpp and "(L.c.z & 7) == 4" in hlsl and "(l.emissive ? 4u : 0u)" in d3d and "(fl & 4) != 0" in hlsl and
     "e[8] = l.emitRadius; e[9] = l.emitScale; e[10] = l.glow;" in d3d, "emissive lights: shape 4, their shape image flagged 4 in layer 0, its values in entry 2")
need("cbuffer Flares : register(b6)" in hlsl and "uint gFlareCount;" in hlsl and "UINT flareCount;" in d3d and "kGpuMaxFlares" in d3d and "constexpr int kGpuMaxFlares = 16;" in hpp and "float4 gFlare[32];" in hlsl,
     "lens flares: 2 float4 per flare at b6, count in the frame constants, on both sides")
need("cbuffer LightFx : register(b5)" in hlsl and "float4 gFx[%d];" % (int(re.search(r"constexpr int kGpuMaxLights = (\d+);", hpp).group(1)) * 4) in hlsl and
     "float fx[16] = {};" in hpp and "sizeof(float) * 16 * kGpuMaxLights" in d3d and "f.lights[i].fx, sizeof(float) * 16" in d3d and
     "fxOn_ ? cbFx_ : nullptr" in d3d and "float gFxOn;" in hlsl and "float fxOn, shortMax;" in d3d and "float gShortMax;" in hlsl,
     "haze streaks and dust: 16 floats per light at b5, flag in the frame constants, on both sides")
for fn in ("73856093u", "0x7feb352du", "0x846ca68bu", "0x2c1b3c6du", "0x297a2d39u", "0.15 + 0.7 * r0", "0.75 * pixel" , "(2 * p - 1) * 1.5"):
    need(fn in re.sub(r"(\d)f\b", r"\1", hpp) and fn.replace("pixel", "gPixel") in hlsl, "haze streaks and dust: the shader and gpuDust / gpuStreaks agree (%s)" % fn)
need("c[3]) + 0.5f) << 24" in d3d and "(a - 1) / 254.0" in hlsl and "(a - 1) / 254.0f" in hpp and "f.arHide ? 4 : 0" in d3d, "area fill alpha: 0 wall, 1 + 254 x hiding cover, the same on both sides")
need("(UINT)(L.inFill * 31 + 0.5f) << 3" in d3d and "((L.c.z >> 3) & 31) / 31.0" in hlsl and "lightInFill(f, *L) * 31) / 31" in rd("core/lumen.cpp"),
     "how far a light is inside a hiding fill: 5 bits above the shape")
need("soft shadow" in hlsl and "(L.c.x >> 24)" in hlsl and "<< 24)" in d3d, "soft shadow size packed above the colour")
tile = re.search(r"constexpr int kGpuTile = (\d+);", hpp)
need(tile and ("static const uint TILE = %s;" % tile.group(1)) in hlsl, "shader TILE must equal kGpuTile")
maxl = re.search(r"constexpr int kGpuMaxLights = (\d+);", hpp)
need(maxl and ("LightData gLights[%s];" % maxl.group(1)) in hlsl and ("uint4 gRows[%d];" % (int(maxl.group(1)) // 4)) in hlsl,
     "shader light table and ray rows must hold kGpuMaxLights")
need(maxl and int(maxl.group(1)) * 64 <= 65536, "light table larger than a constant buffer (64 KB)")
need("static_assert(sizeof(LightCB) == 64" in d3d and "float4 d;" in hlsl, "light record: 64 bytes on both sides")
need("std::vector<std::uint16_t> indices;" in hpp and "sd.Format = DXGI_FORMAT_R16_UINT; sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER" in d3d,
     "tile light index buffer: 16-bit on both sides")
need(maxl and int(maxl.group(1)) <= 65536, "light numbers must fit 16 bits")
need("Buffer<float4> gLayers : register(t4);" in hlsl and all("Texture2DArray<float4> gImg%d : register(t%d);" % (q, 10 + q) in hlsl for q in range(5)) and
     "SamplerState gWrapSampler : register(s0);" in hlsl and "SamplerState gClampSampler : register(s1);" in hlsl and
     "PSSetShaderResources(10, kLightImageQualities, v)" in d3d and "PSSetSamplers(0, 2, sm)" in d3d and "DXGI_FORMAT_R8G8B8A8_UNORM" in d3d and
     "constexpr int kLightImageSizes[kLightImageQualities] = { 32, 64, 128, 256, 512 };" in hpp,
     "light images: layer records at t4, one RGBA array per quality (32 to 512) at t10 to t14, samplers s0 (repeat) and s1 (clamp)")
need("rec << 8" in d3d and "(L.c.z >> 8) & 0xFFFF" in hlsl and "base = (rec - 1) * 12" in hlsl and "r[48]" in d3d and "layersData_.size() / 48" in d3d and "e[8] = l.scaleX; e[9] = l.scaleY;" in d3d and "gLayers.Load(base + 3 * n + 2)" in hlsl and
     "(fl >> 4) & 7" in hlsl and "e[6] = l.hotX; e[7] = l.hotY;" in d3d and "const float u = i.z + dx * t.z - dy * t.w" in hlsl and "D3D11_TEXTURE_ADDRESS_CLAMP" in d3d and "OutsideImage(u, v)" in hlsl and "(fl >> 8) & 0xFFFF" in hlsl and "((UINT)slice << 8)" in d3d and "lightImageQuality(l.img->size) << 4" in d3d,
     "light image records: 12 float4 per light (position, turn; flags = there | tiled | quality << 4 | slice << 8, level, hot spot; scale), index + 1 in bits 8-23 of the shape word; outside an untiled image transparent (explicit test, edge-clamped sampler)")
need("PSGetShaderResources(0, 19, psSRV)" in d3d and "PSSetShaderResources(0, 19, psSRV)" in d3d and "PSGetSamplers(0, 2, psSmp)" in d3d, "the 19 shader resources and 2 samplers used are saved and restored")
need("Texture2D<uint> gShortTex : register(t15);" in hlsl and "Texture2D<float4> gShortHits : register(t16);" in hlsl and "PSSetShaderResources(15, 2, v)" in d3d and
     "DXGI_FORMAT_R32_UINT" in d3d and "DXGI_FORMAT_R32G32B32A32_FLOAT; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;   // kShortFloats per ray" in d3d and
     "(UINT)(w * 4)" in d3d and "std::uint32_t* out)> fillShort;" in hpp and "L.rays * kShortFloats * sizeof(float)" in d3d and
     "constexpr int kShortShadows = 2, kShortFloats = 2 * kShortShadows;" in hpp and "float4 sh : SV_Target1;" in hlsl and "out float4 sh" in hlsl,
     "heights: short casters' map (32 bits a cell) at t15, short shadows (2 per ray: 4 floats) at t16, written by the ray pass as float4")
need(len(re.findall(r"\batan2\(", hlsl)) == 1, "the shader uses Atan2 (0 at the light's center), not atan2, which gave NaN there")
need("c.rays += 4096.0f *" in d3d and "(uint)L.b.z & 0xFFF" in hlsl and "(uint)L.b.z >> 12" in hlsl and "constexpr int kMaxHeight = 4095;" in rd("core/lumen.hpp") and "kGpuMaxRays = 4095;" in hpp and "kGpuRayRow = 4096;" in hpp,
     "a light's height rides above its ray count (12 bits each)")
need("if (L.wallsOnly) c.rays = 1;" in d3d and "((uint)L.b.z & 0xFFF) == 1" in hlsl and "return n == 1 ? 0 : (int)n;" in hlsl,
     "walls only: 1 ray is the sign for it, and no ray, on both sides")
need("float gBackdropHeight;" in hlsl and "uint gHeights;" in hlsl and "static_assert(sizeof(FrameCB) == 112" in d3d, "frame constants: heights row on both sides")
need('"RayHeightsPS"' in asm and "g_LumenRayHeightsPS" in d3d, "the ray pass with heights compiled and used")
need("float4 gArQ;" in hlsl and "Texture2D<float4> gRegionFrom : register(t8);" in hlsl and "Texture2D<float2> gRegionTime : register(t9);" in hlsl and "ac.now = f.arNow" in d3d and "& 8" in hlsl and "(fading ? 8 : 0)" in d3d and "DXGI_FORMAT_R32G32_FLOAT" in d3d and "saturate((gArQ.x - tm.x) * tm.y)" in hlsl and "(now - start) * inv" in hpp,
     "area fill fades per cell: from at t8, start and 1 / seconds at t9 (2 floats), the clock in gArQ.x, flag 8 on both sides")

need("int3 gDepth;" in hlsl and "INT depthX, depthY, depthSteps;" in d3d and "Texture2D<uint4> gDepthMap : register(t17);" in hlsl and "DXGI_FORMAT_R16G16B16A16_UINT" in d3d and
     '"DepthColumnPS"' in asm and '"DepthRowPS"' in asm and "g_LumenDepthColumnPS" in d3d and "g_LumenDepthRowPS" in d3d and "PSSetShaderResources(17, 1, &dpSrv_[1])" in d3d,
     "the walls' depth map: 4 x 16 bits a cell at t17, its first cell and steps in the frame constants, made by two shaders")
bloom_hlsl, bloom_d3d = rd("shaders/lumen_bloom.hlsl"), rd("extension/lumen_bloom_d3d11.inl")
need("int gDither;" in hlsl and "fc.dither = f.ditherSteps;" in d3d and "float ambR, ambG, ambB, frameW;" in d3d and "float gFrameW;" in hlsl and "INT dither; float frameH;" in d3d and "float gFrameH;" in hlsl and
     "fc.frameW = f.frameW; fc.frameH = f.frameH;" in d3d and "ac.outside = f.arOutside" in d3d and "gArQ.z <= 0 && GridOutside" in hlsl, "dithering steps and the frame's size in the frame constants; light spill outside the frame")
show_hlsl, show_d3d = rd("shaders/lumen_show.hlsl"), rd("extension/lumen_show_d3d11.inl")
need("static_assert(sizeof(Consts) == 32" in show_d3d and show_hlsl.index("gRect;") < show_hlsl.index("gSize;") < show_hlsl.index("gDots;") < show_hlsl.index("gScale;") and '"ShowPS"' in asm and
     "t.SrcBlend = D3D11_BLEND_DEST_COLOR; t.DestBlend = D3D11_BLEND_SRC_COLOR;" in show_d3d and "o.light = float4(max(0.0, Expose(sum) - grain) * through, dark);" in hlsl and "o.air = float4(1 - through, " in hlsl and "float3(0.3, 0.6, 0.1)" in hlsl and "{ 0.3f, 0.6f, 0.1f }" in hpp,
     "the light onto the frame: its constants, its blend, and what the shading pass writes for it")
bayer = "<< 3 | a.y << 2 | (b.x ^ b.y) << 1 | b.y) + 0.5) / 16"
need(bayer in hlsl and bayer in bloom_hlsl, "the dithering pattern: the same for light and bloom")
need("static_assert(sizeof(Consts) == 64" in bloom_d3d and bloom_hlsl.index("gRect;") < bloom_hlsl.index("gTexel;") < bloom_hlsl.index("gFrom;") < bloom_hlsl.index("gStrength;") < bloom_hlsl.index("gWeights;") < bloom_hlsl.index("gSteps;") < bloom_hlsl.index("gPattern;") < bloom_hlsl.index("gView;") and
     all('"%s"' % p in asm for p in ("BloomDownPS", "BloomUpPS", "BloomPS")), "bloom's constants in the same order, its three shaders compiled")
need("int gDepthScale;" in hlsl and "float gDepthSmooth;" in hlsl and "INT depthScale; float depthSmooth; INT dither; float frameH;" in d3d and "gDepthSmoothMap : register(t18);" in hlsl and '"DepthSmoothPS"' in asm and
     "g_LumenDepthSmoothPS" in d3d and "PSSetShaderResources(18, 1, &dpSrv_[0])" in d3d and "constexpr int kDepthTaps = 16;" in hpp and "DEPTH_TAPS = 16;" in hlsl and
     "1.4845f + x * (-0.7964f + x * 0.3119f)" in hpp and "1.4845 + x * (-0.7964 + x * 0.3119)" in hlsl, "the depth map's scale and smoothing: the same on both sides, at t18")
need("(L.c.z >> 24)" in hlsl and "L.edgeFade)) << 24)" in d3d and "gc.depthFade = f.giDepthFade" in d3d and "DepthPoints(w, gGiQ.x, gGiQ.z" in hlsl and "ac.depthFade = f.arDepthFade" in d3d and "DepthPoints(w, gArP.z, gArQ.y" in hlsl,
     "fade of the depth into walls: per light in bits 24-31 of the shape word, for the fills beside their depths")

need("(L.c.z & 7) == 3" in hlsl and "L.c.z & 7;" in hlsl, "the shape is bits 0-2 of c.z (the image record above it)")
need("0x8000u" in hpp and "1u << (std::min)(14" in hpp, "layer bits: 15 Lumen layers + backdrops in 16 bits")
if errs:
    print("gpu interface FAILED:"); [print(" -", e) for e in errs]; sys.exit(1)
print("gpu interface ok")

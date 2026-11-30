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
esc = re.search(r"constexpr float kWallEscape = ([\d.]+)f;", hpp)
need(esc and re.search(r"static const float WALL_ESCAPE = %s;" % re.escape(esc.group(1)), hlsl), "shader WALL_ESCAPE must equal kWallEscape")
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
need("Texture2DArray<float4> gImages : register(t4)" in hlsl and "DXGI_FORMAT_R8G8B8A8_UNORM" in d3d and "PSSetShaderResources(0, 5, srvs)" in d3d,
     "light images: an RGBA texture array at t4")
need("constexpr int kLightImageSize = 128;" in hpp and "const float S = 128;" in hlsl, "light image size must match the shader")
need("(L.c.z & 0xFF) == 3" in hlsl and "L.c.z & 0xFF;" in hlsl, "the shape is the low byte of c.z (image slots above it)")
need("0x8000u" in hpp and "1u << (std::min)(14" in hpp, "layer bits: 15 Lumen layers + backdrops in 16 bits")
if errs:
    print("gpu interface FAILED:"); [print(" -", e) for e in errs]; sys.exit(1)
print("gpu interface ok")

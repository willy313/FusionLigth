// Lumen: the lightmap onto Fusion's frame (Direct3D 11, shader model 4.0). extension/lumen_gpu_d3d11.cpp (showLight) draws
// it over the frame with a blend state that gives
//     picture = picture x light + air,   for red, green and blue on their own,
// which is how light and colours mix: a picture is as bright, and in the colour, as the light that falls on it, and haze
// and lens flares come on top. Fusion's own ways to draw a picture have one opacity for all three colours and cannot do it.

cbuffer Show : register(b0)
{
	float4 gRect;    // where the lightmap lies on the target: x, y, width, height in pixels
	float2 gSize;    // the lightmap's size in its own pixels
	float gDots;     // 1: every lightmap pixel a sharp square (dithering), 0: smoothed
	float gPad;
};
Texture2D gLight : register(t0);   // rgb: how much of the picture shows; a: how dark it is
Texture2D gAir : register(t1);     // rgb: haze, dust and lens flares (not bound while nothing makes any: reads 0)
SamplerState gLinear : register(s0);

struct Out
{
	float4 air : SV_Target0;       // added. a: for a frame with see-through parts, how far they are covered
	float4 light : SV_Target1;     // the frame is multiplied by it (the second colour of the blend)
};

Out ShowPS(float4 pos : SV_Position)
{
	const float2 uv = (pos.xy - gRect.xy) / gRect.zw;
	if (uv.x < 0 || uv.y < 0 || uv.x >= 1 || uv.y >= 1) discard;
	float4 light, air;
	if (gDots > 0)
	{
		const int3 p = int3(int2(uv * gSize), 0);
		light = gLight.Load(p); air = gAir.Load(p);
	}
	else { light = gLight.SampleLevel(gLinear, uv, 0); air = gAir.SampleLevel(gLinear, uv, 0); }
	Out o;
	const float a = max(air.r, max(air.g, air.b));
	o.air = float4(air.rgb, light.a + a - light.a * a);
	o.light = float4(light.rgb, 1);
	return o;
}

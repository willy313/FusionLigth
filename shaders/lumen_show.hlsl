// Lumen: the lightmap onto Fusion's frame (Direct3D 11, shader model 4.0). extension/lumen_show_d3d11.inl draws it in one
// or two passes, whose blend states give
//     picture = picture x light + air,   for red, green and blue on their own,
// which is how light and colours mix: a picture is as bright, and in the colour, as the light that falls on it, and haze,
// dust and lens flares come on top. Fusion's own ways to draw a picture have one opacity for all three colours and cannot
// do it.

cbuffer Show : register(b0)
{
	float4 gRect;    // where the lightmap lies on the target: x, y, width, height in pixels
	float2 gSize;    // the lightmap's size in its own pixels
	float gDots;     // 1: every lightmap pixel a sharp square (dithering), 0: smoothed
	float gScale;    // the light's pass: 0.5 (its blend doubles it, so light can brighten too); the air's: 1
};
Texture2D gMap : register(t0);     // the light (rgb: how much of the picture shows, a: how dark it is) or the air
SamplerState gLinear : register(s0);

float4 ShowPS(float4 pos : SV_Position) : SV_Target
{
	const float2 uv = (pos.xy - gRect.xy) / gRect.zw;
	if (uv.x < 0 || uv.y < 0 || uv.x >= 1 || uv.y >= 1) discard;
	const float4 v = gDots > 0 ? gMap.Load(int3(int2(uv * gSize), 0)) : gMap.SampleLevel(gLinear, uv, 0);
	return float4(v.rgb * gScale, v.a);   // a: for a frame with see-through parts, how far they are covered
}

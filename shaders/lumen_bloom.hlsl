// Lumen: bloom (Direct3D 11, shader model 4.0): the bright parts of the finished picture glow. extension/
// lumen_bloom_d3d11.inl draws it: a copy of the picture is made smaller step by step (BloomDownPS; the first step keeps
// only what is bright), added up again from the smallest to the largest (BloomUpPS), and laid over the picture (BloomPS).
// tests/bloom_reference.hpp is the same in C++: change both together.

cbuffer Bloom : register(b0)
{
	float4 gRect;      // where the output lies in its target: x, y, width, height
	float2 gTexel;     // size of one pixel of the texture read with several taps, 0..1
	float gFrom;       // BloomDownPS: the brightness from which the picture glows, 0..1 (below 0: keep everything)
	float gStrength;   // BloomPS
	float2 gWeights;   // BloomUpPS: of the level itself and of the smaller one below it
	float gSteps;      // BloomPS, dithering: brightness steps (0 = off) ...
	float gPattern;    // ... and window pixels per dot
	float4 gView;      // the window: frame pixel of its top-left corner, its size
};
Texture2D gA : register(t0);
Texture2D gB : register(t1);
SamplerState gLinear : register(s0);

// gpuBloomKeep in core/lumen_gpu.hpp
float3 Keep(float3 c)
{
	if (gFrom < 0) return c;
	const float m = max(c.r, max(c.g, c.b));
	return c * saturate((m - gFrom) / max(1 - gFrom, 0.01));
}

float4 BloomDownPS(float4 pos : SV_Position) : SV_Target
{
	const float2 uv = (pos.xy - gRect.xy) / gRect.zw;
	float3 c = Keep(gA.Sample(gLinear, uv + gTexel * float2(-1, -1)).rgb) + Keep(gA.Sample(gLinear, uv + gTexel * float2(1, -1)).rgb)
	         + Keep(gA.Sample(gLinear, uv + gTexel * float2(-1, 1)).rgb) + Keep(gA.Sample(gLinear, uv + gTexel * float2(1, 1)).rgb);
	return float4(c * 0.25, 1);
}

// 3 x 3 taps weighted 1 2 1: no squares when a small level is stretched
float3 Tent(Texture2D t, float2 uv)
{
	float3 c = t.Sample(gLinear, uv).rgb * 4;
	c += (t.Sample(gLinear, uv + gTexel * float2(-1, 0)).rgb + t.Sample(gLinear, uv + gTexel * float2(1, 0)).rgb
	    + t.Sample(gLinear, uv + gTexel * float2(0, -1)).rgb + t.Sample(gLinear, uv + gTexel * float2(0, 1)).rgb) * 2;
	c += t.Sample(gLinear, uv + gTexel * float2(-1, -1)).rgb + t.Sample(gLinear, uv + gTexel * float2(1, -1)).rgb
	   + t.Sample(gLinear, uv + gTexel * float2(-1, 1)).rgb + t.Sample(gLinear, uv + gTexel * float2(1, 1)).rgb;
	return c / 16;
}

float4 BloomUpPS(float4 pos : SV_Position) : SV_Target
{
	const float2 uv = (pos.xy - gRect.xy) / gRect.zw;
	return float4(gA.Sample(gLinear, uv).rgb * gWeights.x + Tent(gB, uv) * gWeights.y, 1);
}

// gpuBayer in core/lumen_gpu.hpp (as Bayer in lumen_gpu.hlsl)
float Bayer(int2 p)
{
	const int2 a = p & 1, b = (p >> 1) & 1;
	return (((a.x ^ a.y) << 3 | a.y << 2 | (b.x ^ b.y) << 1 | b.y) + 0.5) / 16;
}

// Blended as a screen (picture + glow x (1 - picture)): what is white already stays as it is.
float4 BloomPS(float4 pos : SV_Position) : SV_Target
{
	float2 uv = (pos.xy - gRect.xy) / gRect.zw;
	if (gSteps > 0)
	{
		// with dithering the glow gets the light's dots: one brightness per dot, fixed to the frame
		const float2 cell = floor((uv * gView.zw + gView.xy) / gPattern);
		uv = ((cell + 0.5) * gPattern - gView.xy) / gView.zw;
		const float3 c = saturate(Tent(gA, uv) * gStrength);
		const float m = max(c.r, max(c.g, c.b));
		return float4(m > 0 ? c * (floor(m * gSteps + Bayer(int2(cell))) / gSteps / m) : c, 1);
	}
	float3 g = saturate(Tent(gA, uv) * gStrength);
	// a little noise against bands in a faint glow, only where there is one
	const float2 px = floor(pos.xy);
	const float t = 0.06711056 * px.x + 0.00583715 * px.y, n = 52.9829189 * (t - floor(t));
	if (max(g.r, max(g.g, g.b)) > 1 / 255.0) g = saturate(g + (n - floor(n) - 0.5) / 255);
	return float4(g, 1);
}

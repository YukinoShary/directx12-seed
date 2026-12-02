Texture2D gHdrColor : register(t0);
SamplerState gHdrSampler : register(s0);

// Exposure is applied before the curve so the scene can be authored in linear units.
static const float kExposure = 0.85f;

float3 ACESFilm(float3 x)
{
    // Narkowicz ACES fit: cheap filmic curve with a soft shoulder.
    const float a = 2.51f;
    const float b = 0.03f;
    const float c = 2.43f;
    const float d = 0.59f;
    const float e = 0.14f;
    return saturate((x * (a * x + b)) / (x * (c * x + d) + e));
}

float3 LinearToSrgb(float3 c)
{
    return (c <= 0.0031308f) ? (c * 12.92f) : (1.055f * pow(c, 1.0f / 2.4f) - 0.055f);
}

float4 main(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target0
{
    const float3 hdr = gHdrColor.Sample(gHdrSampler, uv).rgb;
    const float3 mapped = ACESFilm(hdr * kExposure);
    return float4(LinearToSrgb(mapped), 1.0f);
}
// Screen-space 2D overlay for the spotlight control panel.
// Positions are already in NDC (computed on the CPU); the texture is a glyph atlas
// whose alpha channel carries the glyph coverage. A solid white cell is used for rects.

struct VSIn
{
    float2 position : POSITION;
    float2 uv : TEXCOORD0;
    float4 color : COLOR0;
};

struct VSOut
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
    float4 color : COLOR0;
};

Texture2D gAtlas : register(t0);
SamplerState gAtlasSampler : register(s0);

VSOut VSMain(VSIn input)
{
    VSOut output;
    output.position = float4(input.position, 0.0f, 1.0f);
    output.uv = input.uv;
    output.color = input.color;
    return output;
}

float4 PSMain(VSOut input) : SV_Target0
{
    const float coverage = gAtlas.Sample(gAtlasSampler, input.uv).a;
    return float4(input.color.rgb, input.color.a * coverage);
}

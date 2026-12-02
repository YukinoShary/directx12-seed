struct VSOut
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

// Full-screen triangle: no vertex buffer, no input layout.
VSOut main(uint vertexId : SV_VertexID)
{
    const float2 uv = float2((vertexId << 1) & 2, vertexId & 2);
    VSOut output;
    output.position = float4(uv * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f), 0.0f, 1.0f);
    output.uv = uv;
    return output;
}
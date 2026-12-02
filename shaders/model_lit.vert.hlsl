cbuffer ubo : register(b0)
{
    row_major float4x4 ubo_projectionMatrix : packoffset(c0);
    row_major float4x4 ubo_modelMatrix : packoffset(c4);
    row_major float4x4 ubo_viewMatrix : packoffset(c8);
    float4 ubo_cameraPosition : packoffset(c12);
};

static float4 gl_Position;
static float3 outNormal;
static float2 outUv;
static float3 outWorldPosition;
static float3 inPos;
static float3 inNormal;
static float2 inUv;

struct SPIRV_Cross_Input
{
    float3 inPos : POSITION;
    float3 inNormal : NORMAL;
    float2 inUv : TEXCOORD0;
};

struct SPIRV_Cross_Output
{
    float3 outNormal : NORMAL;
    float2 outUv : TEXCOORD0;
    float3 outWorldPosition : TEXCOORD1;
    float4 gl_Position : SV_Position;
};

void vert_main()
{
    float4 worldPosition = mul(float4(inPos, 1.0f), ubo_modelMatrix);
    outWorldPosition = worldPosition.xyz;
    outNormal = normalize(mul(float4(inNormal, 0.0f), ubo_modelMatrix).xyz);
    // UVs are used as stored: the sdkmesh itself was corrected (V flipped back to the
    // DirectX / PMX convention), so no flip is needed here.
    outUv = inUv;
    gl_Position = mul(worldPosition, mul(ubo_viewMatrix, ubo_projectionMatrix));
}

SPIRV_Cross_Output main(SPIRV_Cross_Input stage_input)
{
    inPos = stage_input.inPos;
    inNormal = stage_input.inNormal;
    inUv = stage_input.inUv;
    vert_main();
    SPIRV_Cross_Output stage_output;
    stage_output.gl_Position = gl_Position;
    stage_output.outNormal = outNormal;
    stage_output.outUv = outUv;
    stage_output.outWorldPosition = outWorldPosition;
    return stage_output;
}

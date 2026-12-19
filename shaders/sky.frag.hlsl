// Procedural night sky: gradient + analytic moon disk (no textures).
// Rendered as a full-screen triangle into the linear HDR target before the model.

cbuffer SceneCB : register(b0)
{
    row_major float4x4 gProjectionMatrix : packoffset(c0);
    row_major float4x4 gModelMatrix : packoffset(c4);
    row_major float4x4 gViewMatrix : packoffset(c8);
    float4 gCameraPosition : packoffset(c12);
    row_major float4x4 gInvViewProj : packoffset(c13);
    float4 gMoonDirection : packoffset(c17); // xyz: direction towards the moon, w: angular radius
    float4 gMoonColor : packoffset(c18);     // rgb: moonlight colour, a: ambient intensity
    // x: time, y: 1 in the water-reflection pass, z/w: 1/width, 1/height
    float4 gSkyParams : packoffset(c19);
};

float4 main(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target0
{
    // Reconstruct the view direction by unprojecting the near and far NDC points.
    const float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
    float4 nearPoint = mul(float4(ndc, 0.0f, 1.0f), gInvViewProj);
    nearPoint /= nearPoint.w;
    float4 farPoint = mul(float4(ndc, 1.0f, 1.0f), gInvViewProj);
    farPoint /= farPoint.w;
    const float3 viewDir = normalize(farPoint.xyz - nearPoint.xyz);

    const float3 toMoon = normalize(gMoonDirection.xyz);

    // Night-sky gradient: pow() keeps the horizon band narrow.
    const float height = saturate(viewDir.y);
    static const float3 kZenith = float3(0.008f, 0.014f, 0.038f);
    static const float3 kHorizon = float3(0.045f, 0.065f, 0.115f);
    float3 sky = lerp(kHorizon, kZenith, pow(height, 0.6f));

    // Below the horizon the water plane usually covers the view; darken it anyway so a
    // camera looking down still sees a plausible backdrop.
    if (viewDir.y < 0.0f)
    {
        sky = lerp(kHorizon * 0.5f, kHorizon, saturate(1.0f + viewDir.y * 4.0f));
    }

    const float cosAngle = dot(viewDir, toMoon);
    const float radius = gMoonDirection.w;

    // The water reflection renders this sky with the mirrored camera.
    const float moonVisibility = (gSkyParams.y < 0.5f) ? 1.0f : 0.0f;

    // Analytic disk with an antialiased edge (cos decreases with the angle).
    const float disk = smoothstep(cos(radius * 1.08f), cos(radius * 0.92f), cosAngle);

    // A little mottling so the disk is not a flat white circle (no moon texture).
    const float mare = 0.80f + 0.20f * saturate(
        0.5f + 0.5f * sin(viewDir.x * 90.0f) * sin(viewDir.y * 110.0f));
    const float3 moon =
        gMoonColor.rgb * (gMoonColor.a * 4.0f) * disk * mare * moonVisibility;

    // Soft halo around the moon.
    const float halo = pow(saturate(cosAngle), 180.0f) * moonVisibility;

    const float3 color = sky + moon + gMoonColor.rgb * gMoonColor.a * halo * 0.35f;
    return float4(color, 1.0f);
}

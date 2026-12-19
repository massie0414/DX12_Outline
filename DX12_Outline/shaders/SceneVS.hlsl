#include "SceneCommon.hlsli"

struct VSOutput
{
    float4 position    : SV_POSITION;
    float3 worldPos    : TEXCOORD0;
    float3 worldNormal : TEXCOORD1;
    float3 viewNormal  : TEXCOORD2;
};

VSOutput main(VSInput input)
{
    VSOutput output;
    const float4 worldPos = mul(float4(input.position, 1.0), gWorld);
    output.position    = mul(worldPos, gViewProj);
    output.worldPos    = worldPos.xyz;
    output.worldNormal = normalize(mul(input.normal, (float3x3)gWorld));
    output.viewNormal  = mul(output.worldNormal, (float3x3)gView);
    return output;
}

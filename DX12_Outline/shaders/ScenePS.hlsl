#include "SceneCommon.hlsli"

struct PSInput
{
    float4 position    : SV_POSITION;
    float3 worldPos    : TEXCOORD0;
    float3 worldNormal : TEXCOORD1;
    float3 viewNormal  : TEXCOORD2;
};

// MRT 出力
//  SV_Target0 : カラー
//  SV_Target1 : ビュー空間法線（a = 1 がジオメトリ、a = 0 が背景）→ ポストエフェクトの輪郭抽出で使用
struct PSOutput
{
    float4 color  : SV_Target0;
    float4 normal : SV_Target1;
};

PSOutput main(PSInput input)
{
    const float3 N = normalize(input.worldNormal);
    const float3 L = normalize(gLightDir.xyz);
    const float3 V = normalize(gCameraPos.xyz - input.worldPos);
    const float3 H = normalize(L + V);

    // 3 階調のトゥーンシェーディング
    const float halfLambert = dot(N, L) * 0.5 + 0.5;
    const float shade = halfLambert > 0.6 ? 1.0 : (halfLambert > 0.35 ? 0.75 : 0.5);
    const float spec  = pow(saturate(dot(N, H)), 64.0) > 0.5 ? 0.25 : 0.0;

    float3 baseColor = gBaseColor.rgb;
    if (gObjectParams.x > 0.5)
    {
        // 地面のチェッカー模様（色は変わるが法線・深度は変わらないので、ポストエフェクトでは輪郭にならない）
        const float2 cell = floor(input.worldPos.xz);
        const float checker = frac((cell.x + cell.y) * 0.5) * 2.0;
        baseColor *= lerp(0.82, 1.0, checker);
    }

    PSOutput output;
    output.color  = float4(baseColor * shade + spec, 1.0);
    output.normal = float4(normalize(input.viewNormal), 1.0);
    return output;
}

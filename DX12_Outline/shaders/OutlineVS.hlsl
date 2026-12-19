#include "SceneCommon.hlsli"

// 背面法（Inverted Hull）アウトライン
// モデルを法線方向へ少し膨らませ、表面カリング（裏面のみ描画）で輪郭色を塗る。
// 本体を後から通常描画すると、膨らんだ分だけ裏面がはみ出して輪郭線になる。
float4 main(VSInput input) : SV_POSITION
{
    const float3 localNormal = (gOutlineFlags & OUTLINE_FLAG_SMOOTH_NORMAL) ? input.smoothNormal : input.normal;
    const float3 worldNormal = normalize(mul(localNormal, (float3x3)gWorld));
    float4 worldPos = mul(float4(input.position, 1.0), gWorld);

    if (gOutlineFlags & OUTLINE_FLAG_SCREEN_SPACE)
    {
        // クリップ空間で押し出す：距離に関係なく画面上で一定ピクセル幅の輪郭になる
        float4 clipPos = mul(worldPos, gViewProj);
        const float2 clipNormal = mul(float4(worldNormal, 0.0), gViewProj).xy;
        // アスペクト比の影響を受けないようピクセル空間で正規化する
        float2 dirPixels = clipNormal * gScreenSize;
        const float len = length(dirPixels);
        dirPixels = len > 1e-5 ? dirPixels / len : float2(0.0, 0.0);
        // NDC は 2 単位 = 画面幅。w を掛けて透視除算後に指定ピクセル幅になるようにする
        clipPos.xy += dirPixels * gOutlineWidth * 2.0 / gScreenSize * clipPos.w;
        return clipPos;
    }

    // ワールド空間で押し出す：モデルを法線方向に膨らませる（遠くのものほど細く見える）
    worldPos.xyz += worldNormal * gOutlineWidth;
    return mul(worldPos, gViewProj);
}

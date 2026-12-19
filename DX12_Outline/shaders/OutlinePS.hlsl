#include "SceneCommon.hlsli"

// 裏面を輪郭色で塗るだけ。法線バッファ（SV_Target1）には書き込まない（PSO 側で書き込みマスク 0）。
float4 main(float4 position : SV_POSITION) : SV_Target0
{
    return gOutlineColor;
}

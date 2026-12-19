// シーン描画（通常描画 / 背面法アウトライン）で共有する定義

#define OUTLINE_FLAG_SCREEN_SPACE  (1u << 0)  // 押し出し幅をピクセル単位（画面上で一定）にする
#define OUTLINE_FLAG_SMOOTH_NORMAL (1u << 1)  // 押し出しに平均化法線を使う

cbuffer FrameCB : register(b0)
{
    float4x4 gView;
    float4x4 gProj;
    float4x4 gViewProj;
    float4   gLightDir;      // xyz: ライトへ向かう方向（ワールド空間）
    float4   gCameraPos;     // xyz: カメラ位置（ワールド空間）
    float4   gOutlineColor;  // 背面法アウトラインの色
    float2   gScreenSize;    // レンダーターゲットのサイズ（ピクセル）
    float    gOutlineWidth;  // ワールド単位 or ピクセル単位（フラグ次第）
    uint     gOutlineFlags;
};

cbuffer ObjectCB : register(b1)
{
    float4x4 gWorld;
    float4   gBaseColor;
    float4   gObjectParams;  // x: 1 ならチェッカー模様
};

struct VSInput
{
    float3 position     : POSITION;
    float3 normal       : NORMAL;
    float3 smoothNormal : TEXCOORD0;
};

// ポストエフェクトによる輪郭抽出
// シーン描画時に出力した「深度バッファ」と「法線バッファ」を読み、近傍ピクセルとの差が大きい場所を輪郭とする。
//  - 深度の差 : シルエット（物体と背景・物体同士の前後関係）を検出
//  - 法線の差 : 折り目（キューブの角）や接地部分など、深度が連続でも面の向きが変わる場所を検出

#define POST_FLAG_EDGE_ENABLE  (1u << 0)
#define POST_FLAG_DEPTH_EDGE   (1u << 1)
#define POST_FLAG_NORMAL_EDGE  (1u << 2)
#define POST_VIEW_SHIFT        8u

#define VIEW_FINAL      0u
#define VIEW_EDGES_ONLY 1u
#define VIEW_NORMALS    2u
#define VIEW_DEPTH      3u

Texture2D<float4> gSceneColor  : register(t0);
Texture2D<float4> gSceneNormal : register(t1);
Texture2D<float>  gSceneDepth  : register(t2);

cbuffer PostCB : register(b0)
{
    float2 gInvScreenSize;
    float  gThickness;        // サンプル間隔（ピクセル）
    float  gDepthThreshold;
    float  gNormalThreshold;
    float  gNearZ;
    float  gFarZ;
    uint   gFlags;
    float4 gEdgeColor;
};

struct PSInput
{
    float4 position : SV_POSITION;
    float2 uv       : TEXCOORD0;
};

static int2 gTexSize;

int3 Clamp(int2 p)
{
    return int3(clamp(p, int2(0, 0), gTexSize - 1), 0);
}

// 非線形な深度バッファ値 → ビュー空間 Z（線形深度）
float LinearDepth(float d)
{
    return gNearZ * gFarZ / (gFarZ - d * (gFarZ - gNearZ));
}

// 深度による輪郭
// 「線形深度の逆数」は透視投影後のスクリーン空間で平面上なら一次関数になるため、
// そのラプラシアン（2 次微分）は平面上で 0 になる。これにより地面を浅い角度で見ても誤検出しにくい。
// 中心の深度を掛けて相対値にし、距離によらず同じ閾値で判定できるようにしている。
float DepthEdge(int2 p, int t)
{
    const float zc = LinearDepth(gSceneDepth.Load(Clamp(p)));
    const float invC = 1.0 / zc;
    float laplacian = 0.0;
    [unroll] for (int y = -1; y <= 1; ++y)
    {
        [unroll] for (int x = -1; x <= 1; ++x)
        {
            if (x == 0 && y == 0) { continue; }
            const float z = LinearDepth(gSceneDepth.Load(Clamp(p + int2(x, y) * t)));
            laplacian += 1.0 / z - invC;
        }
    }
    return abs(laplacian) * zc;
}

// 法線による輪郭：上下左右の法線との角度差（1 - cosθ）の最大値
float NormalEdge(int2 p, int t)
{
    const float4 nc = gSceneNormal.Load(Clamp(p));
    const int2 offsets[4] = { int2(t, 0), int2(-t, 0), int2(0, t), int2(0, -t) };
    float result = 0.0;
    [unroll] for (int i = 0; i < 4; ++i)
    {
        const float4 nn = gSceneNormal.Load(Clamp(p + offsets[i]));
        float diff;
        if (nc.a < 0.5 && nn.a < 0.5)      { diff = 0.0; }  // 両方背景
        else if (nc.a < 0.5 || nn.a < 0.5) { diff = 1.0; }  // 片方だけ背景 = シルエット
        else                               { diff = 1.0 - dot(nc.xyz, nn.xyz); }
        result = max(result, diff);
    }
    return result;
}

float4 main(PSInput input) : SV_Target
{
    uint w, h;
    gSceneColor.GetDimensions(w, h);
    gTexSize = int2(w, h);

    const int2 p = int2(input.position.xy);
    const int  t = max(1, (int)round(gThickness));

    float edge = 0.0;
    if (gFlags & POST_FLAG_EDGE_ENABLE)
    {
        if (gFlags & POST_FLAG_DEPTH_EDGE)
        {
            edge = max(edge, smoothstep(gDepthThreshold, gDepthThreshold * 1.5, DepthEdge(p, t)));
        }
        if (gFlags & POST_FLAG_NORMAL_EDGE)
        {
            edge = max(edge, smoothstep(gNormalThreshold, gNormalThreshold + 0.1, NormalEdge(p, t)));
        }
    }

    const uint view = (gFlags >> POST_VIEW_SHIFT) & 3u;
    if (view == VIEW_EDGES_ONLY)
    {
        return float4(lerp(float3(1.0, 1.0, 1.0), gEdgeColor.rgb, edge), 1.0);
    }
    if (view == VIEW_NORMALS)
    {
        const float4 n = gSceneNormal.Load(Clamp(p));
        return float4(n.a > 0.5 ? n.xyz * 0.5 + 0.5 : float3(0.0, 0.0, 0.0), 1.0);
    }
    if (view == VIEW_DEPTH)
    {
        const float z = LinearDepth(gSceneDepth.Load(Clamp(p)));
        return float4((1.0 - saturate((z - gNearZ) / 25.0)).xxx, 1.0);
    }

    const float3 color = gSceneColor.Load(Clamp(p)).rgb;
    return float4(lerp(color, gEdgeColor.rgb, edge), 1.0);
}

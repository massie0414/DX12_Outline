#pragma once

#include <DirectXMath.h>
#include <cstdint>
#include <vector>

// 頂点フォーマット
//  - normal       : ライティングとポストエフェクト用の法線（ハードエッジは分割された法線）
//  - smoothNormal : 背面法（Inverted Hull）で押し出しに使う「同一位置で平均化した」法線。
//                   キューブのようなハードエッジのモデルでも輪郭が途切れないようにするため。
struct Vertex
{
    DirectX::XMFLOAT3 position;
    DirectX::XMFLOAT3 normal;
    DirectX::XMFLOAT3 smoothNormal;
};

struct MeshData
{
    std::vector<Vertex>   vertices;
    std::vector<uint32_t> indices;
};

MeshData CreateSphere(float radius, uint32_t slices, uint32_t stacks);
MeshData CreateTorus(float majorRadius, float minorRadius, uint32_t majorSegments, uint32_t minorSegments);
MeshData CreateCube(float size);
MeshData CreatePlane(float size);

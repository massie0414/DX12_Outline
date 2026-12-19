#include "Mesh.h"

#include <cmath>
#include <utility>

using namespace DirectX;

namespace
{
    constexpr float kPi = 3.14159265358979323846f;

    // 三角形を追加する。外向き法線 n と巻き方向を比較し、D3D12 の既定（時計回り = 表面）になるよう自動で並べ替える。
    void AddTriangle(MeshData& mesh, uint32_t a, uint32_t b, uint32_t c)
    {
        const XMVECTOR pa = XMLoadFloat3(&mesh.vertices[a].position);
        const XMVECTOR pb = XMLoadFloat3(&mesh.vertices[b].position);
        const XMVECTOR pc = XMLoadFloat3(&mesh.vertices[c].position);
        const XMVECTOR na = XMLoadFloat3(&mesh.vertices[a].normal);

        // 左手座標系では cross(b - a, c - a) が視点側を向くとき時計回り（表面）になる
        const XMVECTOR faceNormal = XMVector3Cross(XMVectorSubtract(pb, pa), XMVectorSubtract(pc, pa));
        if (XMVectorGetX(XMVector3Dot(faceNormal, na)) < 0.0f)
        {
            std::swap(b, c);
        }
        mesh.indices.push_back(a);
        mesh.indices.push_back(b);
        mesh.indices.push_back(c);
    }

    void AddGridIndices(MeshData& mesh, uint32_t columns, uint32_t rows)
    {
        // (columns + 1) x (rows + 1) の格子状に並んだ頂点から三角形を作る
        for (uint32_t r = 0; r < rows; ++r)
        {
            for (uint32_t c = 0; c < columns; ++c)
            {
                const uint32_t i0 = r * (columns + 1) + c;
                const uint32_t i1 = i0 + 1;
                const uint32_t i2 = i0 + (columns + 1);
                const uint32_t i3 = i2 + 1;
                AddTriangle(mesh, i0, i1, i2);
                AddTriangle(mesh, i1, i3, i2);
            }
        }
    }
}

MeshData CreateSphere(float radius, uint32_t slices, uint32_t stacks)
{
    MeshData mesh;
    for (uint32_t i = 0; i <= stacks; ++i)
    {
        const float phi = kPi * static_cast<float>(i) / static_cast<float>(stacks);
        for (uint32_t j = 0; j <= slices; ++j)
        {
            const float theta = 2.0f * kPi * static_cast<float>(j) / static_cast<float>(slices);
            const XMFLOAT3 n(std::sin(phi) * std::cos(theta), std::cos(phi), std::sin(phi) * std::sin(theta));
            Vertex v{};
            v.position     = XMFLOAT3(n.x * radius, n.y * radius, n.z * radius);
            v.normal       = n;
            v.smoothNormal = n;
            mesh.vertices.push_back(v);
        }
    }
    AddGridIndices(mesh, slices, stacks);
    return mesh;
}

MeshData CreateTorus(float majorRadius, float minorRadius, uint32_t majorSegments, uint32_t minorSegments)
{
    MeshData mesh;
    for (uint32_t i = 0; i <= majorSegments; ++i)
    {
        const float u = 2.0f * kPi * static_cast<float>(i) / static_cast<float>(majorSegments);
        for (uint32_t j = 0; j <= minorSegments; ++j)
        {
            const float v = 2.0f * kPi * static_cast<float>(j) / static_cast<float>(minorSegments);
            const XMFLOAT3 n(std::cos(v) * std::cos(u), std::sin(v), std::cos(v) * std::sin(u));
            const float ring = majorRadius + minorRadius * std::cos(v);
            Vertex vert{};
            vert.position     = XMFLOAT3(ring * std::cos(u), minorRadius * std::sin(v), ring * std::sin(u));
            vert.normal       = n;
            vert.smoothNormal = n;
            mesh.vertices.push_back(vert);
        }
    }
    AddGridIndices(mesh, minorSegments, majorSegments);
    return mesh;
}

MeshData CreateCube(float size)
{
    MeshData mesh;
    const float h = size * 0.5f;

    struct Face { XMFLOAT3 n, u, v; };
    const Face faces[6] = {
        { { 1, 0, 0 }, { 0, 0, 1 }, { 0, 1, 0 } },
        { {-1, 0, 0 }, { 0, 0, 1 }, { 0, 1, 0 } },
        { { 0, 1, 0 }, { 1, 0, 0 }, { 0, 0, 1 } },
        { { 0,-1, 0 }, { 1, 0, 0 }, { 0, 0, 1 } },
        { { 0, 0, 1 }, { 1, 0, 0 }, { 0, 1, 0 } },
        { { 0, 0,-1 }, { 1, 0, 0 }, { 0, 1, 0 } },
    };
    const float corners[4][2] = { { -1, -1 }, { 1, -1 }, { -1, 1 }, { 1, 1 } };

    for (const Face& f : faces)
    {
        const uint32_t base = static_cast<uint32_t>(mesh.vertices.size());
        for (const auto& c : corners)
        {
            Vertex v{};
            v.position = XMFLOAT3(
                (f.n.x + f.u.x * c[0] + f.v.x * c[1]) * h,
                (f.n.y + f.u.y * c[0] + f.v.y * c[1]) * h,
                (f.n.z + f.u.z * c[0] + f.v.z * c[1]) * h);
            v.normal = f.n;
            // 角の頂点は 3 面で共有される位置なので、中心からの方向が 3 面の法線の平均と一致する
            XMStoreFloat3(&v.smoothNormal, XMVector3Normalize(XMLoadFloat3(&v.position)));
            mesh.vertices.push_back(v);
        }
        AddTriangle(mesh, base + 0, base + 1, base + 2);
        AddTriangle(mesh, base + 1, base + 3, base + 2);
    }
    return mesh;
}

MeshData CreatePlane(float size)
{
    MeshData mesh;
    const float h = size * 0.5f;
    const float corners[4][2] = { { -1, -1 }, { 1, -1 }, { -1, 1 }, { 1, 1 } };
    for (const auto& c : corners)
    {
        Vertex v{};
        v.position     = XMFLOAT3(c[0] * h, 0.0f, c[1] * h);
        v.normal       = XMFLOAT3(0, 1, 0);
        v.smoothNormal = XMFLOAT3(0, 1, 0);
        mesh.vertices.push_back(v);
    }
    AddTriangle(mesh, 0, 1, 2);
    AddTriangle(mesh, 1, 3, 2);
    return mesh;
}

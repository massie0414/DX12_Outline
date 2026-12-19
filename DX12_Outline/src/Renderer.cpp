#include "Renderer.h"
#include "Mesh.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>

// ビルド時に FxCompile（fxc）で生成されるシェーダーバイトコード
#include "SceneVS.h"
#include "ScenePS.h"
#include "OutlineVS.h"
#include "OutlinePS.h"
#include "FullscreenVS.h"
#include "EdgeDetectPS.h"

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dxguid.lib")

using Microsoft::WRL::ComPtr;
using namespace DirectX;

namespace
{
    void ThrowIfFailed(HRESULT hr, const char* what)
    {
        if (FAILED(hr))
        {
            char buffer[256];
            std::snprintf(buffer, sizeof(buffer), "%s failed (HRESULT = 0x%08X)", what, static_cast<unsigned>(hr));
            throw std::runtime_error(buffer);
        }
    }

    // シェーダー側の cbuffer と同じレイアウト
    struct FrameConstants
    {
        XMFLOAT4X4 view;
        XMFLOAT4X4 proj;
        XMFLOAT4X4 viewProj;
        XMFLOAT4   lightDir;
        XMFLOAT4   cameraPos;
        XMFLOAT4   outlineColor;
        XMFLOAT2   screenSize;
        float      outlineWidth;
        uint32_t   outlineFlags;
    };

    struct ObjectConstants
    {
        XMFLOAT4X4 world;
        XMFLOAT4   baseColor;
        XMFLOAT4   params;
    };

    struct PostConstants
    {
        XMFLOAT2 invScreenSize;
        float    thickness;
        float    depthThreshold;
        float    normalThreshold;
        float    nearZ;
        float    farZ;
        uint32_t flags;
        XMFLOAT4 edgeColor;
    };
    static_assert(sizeof(PostConstants) % 4 == 0, "root constants must be 32-bit aligned");

    constexpr uint32_t kOutlineFlagScreenSpace  = 1u << 0;
    constexpr uint32_t kOutlineFlagSmoothNormal = 1u << 1;
    constexpr uint32_t kPostFlagEdgeEnable = 1u << 0;
    constexpr uint32_t kPostFlagDepthEdge  = 1u << 1;
    constexpr uint32_t kPostFlagNormalEdge = 1u << 2;
    constexpr uint32_t kPostViewShift      = 8u;

    constexpr uint32_t kConstantAlignment = D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT;  // 256
    constexpr uint32_t kMaxObjects = 64;
    constexpr uint32_t kConstantBufferSize = kConstantAlignment * (1 + kMaxObjects);

    constexpr float kClearColor[4]  = { 0.62f, 0.75f, 0.88f, 1.0f };
    constexpr float kClearNormal[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    const XMFLOAT4  kOutlineColor(0.08f, 0.06f, 0.10f, 1.0f);

    uint32_t AlignUp(uint32_t value, uint32_t alignment)
    {
        return (value + alignment - 1) & ~(alignment - 1);
    }

    D3D12_HEAP_PROPERTIES HeapProperties(D3D12_HEAP_TYPE type)
    {
        D3D12_HEAP_PROPERTIES props{};
        props.Type = type;
        props.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
        props.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
        props.CreationNodeMask = 1;
        props.VisibleNodeMask = 1;
        return props;
    }

    D3D12_RESOURCE_DESC BufferDesc(uint64_t size)
    {
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width = size;
        desc.Height = 1;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.Format = DXGI_FORMAT_UNKNOWN;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        return desc;
    }

    D3D12_RESOURCE_DESC Texture2DDesc(DXGI_FORMAT format, uint32_t width, uint32_t height, D3D12_RESOURCE_FLAGS flags)
    {
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = width;
        desc.Height = height;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.Format = format;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        desc.Flags = flags;
        return desc;
    }

    D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
    {
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = resource;
        barrier.Transition.StateBefore = before;
        barrier.Transition.StateAfter = after;
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        return barrier;
    }

    D3D12_RASTERIZER_DESC RasterizerDesc(D3D12_CULL_MODE cull)
    {
        D3D12_RASTERIZER_DESC desc{};
        desc.FillMode = D3D12_FILL_MODE_SOLID;
        desc.CullMode = cull;
        desc.FrontCounterClockwise = FALSE;
        desc.DepthBias = D3D12_DEFAULT_DEPTH_BIAS;
        desc.DepthBiasClamp = D3D12_DEFAULT_DEPTH_BIAS_CLAMP;
        desc.SlopeScaledDepthBias = D3D12_DEFAULT_SLOPE_SCALED_DEPTH_BIAS;
        desc.DepthClipEnable = TRUE;
        desc.ConservativeRaster = D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF;
        return desc;
    }

    D3D12_BLEND_DESC OpaqueBlendDesc()
    {
        D3D12_BLEND_DESC desc{};
        for (auto& rt : desc.RenderTarget)
        {
            rt.BlendEnable = FALSE;
            rt.LogicOpEnable = FALSE;
            rt.SrcBlend = D3D12_BLEND_ONE;
            rt.DestBlend = D3D12_BLEND_ZERO;
            rt.BlendOp = D3D12_BLEND_OP_ADD;
            rt.SrcBlendAlpha = D3D12_BLEND_ONE;
            rt.DestBlendAlpha = D3D12_BLEND_ZERO;
            rt.BlendOpAlpha = D3D12_BLEND_OP_ADD;
            rt.LogicOp = D3D12_LOGIC_OP_NOOP;
            rt.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        }
        return desc;
    }

    D3D12_DEPTH_STENCIL_DESC DepthDesc(bool enable)
    {
        D3D12_DEPTH_STENCIL_DESC desc{};
        desc.DepthEnable = enable ? TRUE : FALSE;
        desc.DepthWriteMask = enable ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
        desc.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
        desc.StencilEnable = FALSE;
        return desc;
    }

    ComPtr<ID3D12RootSignature> CreateRootSignature(ID3D12Device* device, const D3D12_ROOT_SIGNATURE_DESC& desc)
    {
        ComPtr<ID3DBlob> blob;
        ComPtr<ID3DBlob> error;
        HRESULT hr = D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error);
        if (FAILED(hr))
        {
            if (error)
            {
                OutputDebugStringA(static_cast<const char*>(error->GetBufferPointer()));
            }
            ThrowIfFailed(hr, "D3D12SerializeRootSignature");
        }
        ComPtr<ID3D12RootSignature> rootSignature;
        ThrowIfFailed(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                                  IID_PPV_ARGS(&rootSignature)), "CreateRootSignature");
        return rootSignature;
    }

    const wchar_t* ModeName(OutlineMode mode)
    {
        switch (mode)
        {
        case OutlineMode::None:         return L"None";
        case OutlineMode::InvertedHull: return L"Inverted Hull";
        case OutlineMode::PostProcess:  return L"Post Process (Depth/Normal)";
        case OutlineMode::Both:         return L"Both";
        }
        return L"";
    }

    const wchar_t* ViewName(DebugView view)
    {
        switch (view)
        {
        case DebugView::Final:     return L"Final";
        case DebugView::EdgesOnly: return L"Edges Only";
        case DebugView::Normals:   return L"Normal Buffer";
        case DebugView::Depth:     return L"Depth Buffer";
        }
        return L"";
    }
}

Renderer::~Renderer()
{
    Shutdown();
}

void Renderer::Initialize(HWND hwnd, uint32_t width, uint32_t height)
{
    m_hwnd = hwnd;
    m_width = std::max(1u, width);
    m_height = std::max(1u, height);

    CreateDevice();
    CreateCommandObjects();
    CreateSwapChain();
    CreateDescriptorHeaps();
    CreateSizeDependentResources();
    CreateRootSignatures();
    CreatePipelineStates();
    CreateConstantBuffers();
    CreateScene();

    m_initialized = true;
}

void Renderer::Shutdown()
{
    if (!m_initialized)
    {
        return;
    }
    WaitForGpu();
    for (uint32_t i = 0; i < kFrameCount; ++i)
    {
        if (m_constantBuffers[i] && m_constantBufferData[i])
        {
            m_constantBuffers[i]->Unmap(0, nullptr);
            m_constantBufferData[i] = nullptr;
        }
    }
    if (m_fenceEvent)
    {
        CloseHandle(m_fenceEvent);
        m_fenceEvent = nullptr;
    }
    m_initialized = false;
}

// ---------------------------------------------------------------------------
// 初期化
// ---------------------------------------------------------------------------

void Renderer::CreateDevice()
{
    UINT factoryFlags = 0;
#if defined(_DEBUG)
    {
        ComPtr<ID3D12Debug> debug;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))))
        {
            debug->EnableDebugLayer();
            factoryFlags |= DXGI_CREATE_FACTORY_DEBUG;
        }
    }
#endif
    ThrowIfFailed(CreateDXGIFactory2(factoryFlags, IID_PPV_ARGS(&m_factory)), "CreateDXGIFactory2");

    // 高性能 GPU を優先してハードウェアアダプタを探す
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0;
         m_factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)) != DXGI_ERROR_NOT_FOUND;
         ++i)
    {
        DXGI_ADAPTER_DESC1 desc{};
        adapter->GetDesc1(&desc);
        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
        {
            continue;
        }
        if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&m_device))))
        {
            break;
        }
    }

    if (!m_device)
    {
        // ハードウェアが見つからなければ WARP（ソフトウェアラスタライザ）で動かす
        ComPtr<IDXGIAdapter> warp;
        ThrowIfFailed(m_factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)), "EnumWarpAdapter");
        ThrowIfFailed(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&m_device)), "D3D12CreateDevice (WARP)");
    }
}

void Renderer::CreateCommandObjects()
{
    D3D12_COMMAND_QUEUE_DESC queueDesc{};
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ThrowIfFailed(m_device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&m_queue)), "CreateCommandQueue");

    for (uint32_t i = 0; i < kFrameCount; ++i)
    {
        ThrowIfFailed(m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&m_allocators[i])),
                      "CreateCommandAllocator");
    }
    ThrowIfFailed(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_allocators[0].Get(), nullptr,
                                              IID_PPV_ARGS(&m_commandList)), "CreateCommandList");
    ThrowIfFailed(m_commandList->Close(), "CommandList::Close");

    ThrowIfFailed(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence)), "CreateFence");
    m_fenceValues[0] = 1;
    m_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!m_fenceEvent)
    {
        ThrowIfFailed(HRESULT_FROM_WIN32(GetLastError()), "CreateEvent");
    }
}

void Renderer::CreateSwapChain()
{
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = m_width;
    desc.Height = m_height;
    desc.Format = kBackBufferFormat;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = kFrameCount;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

    ComPtr<IDXGISwapChain1> swapChain;
    ThrowIfFailed(m_factory->CreateSwapChainForHwnd(m_queue.Get(), m_hwnd, &desc, nullptr, nullptr, &swapChain),
                  "CreateSwapChainForHwnd");
    ThrowIfFailed(m_factory->MakeWindowAssociation(m_hwnd, DXGI_MWA_NO_ALT_ENTER), "MakeWindowAssociation");
    ThrowIfFailed(swapChain.As(&m_swapChain), "IDXGISwapChain3");
    m_frameIndex = m_swapChain->GetCurrentBackBufferIndex();
}

void Renderer::CreateDescriptorHeaps()
{
    D3D12_DESCRIPTOR_HEAP_DESC rtvDesc{};
    rtvDesc.NumDescriptors = kFrameCount + 2;
    rtvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    ThrowIfFailed(m_device->CreateDescriptorHeap(&rtvDesc, IID_PPV_ARGS(&m_rtvHeap)), "CreateDescriptorHeap (RTV)");

    D3D12_DESCRIPTOR_HEAP_DESC dsvDesc{};
    dsvDesc.NumDescriptors = 1;
    dsvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    ThrowIfFailed(m_device->CreateDescriptorHeap(&dsvDesc, IID_PPV_ARGS(&m_dsvHeap)), "CreateDescriptorHeap (DSV)");

    D3D12_DESCRIPTOR_HEAP_DESC srvDesc{};
    srvDesc.NumDescriptors = 3;
    srvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srvDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ThrowIfFailed(m_device->CreateDescriptorHeap(&srvDesc, IID_PPV_ARGS(&m_srvHeap)), "CreateDescriptorHeap (SRV)");

    m_rtvDescriptorSize = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    m_srvDescriptorSize = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
}

D3D12_CPU_DESCRIPTOR_HANDLE Renderer::RtvHandle(uint32_t index) const
{
    D3D12_CPU_DESCRIPTOR_HANDLE handle = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<SIZE_T>(index) * m_rtvDescriptorSize;
    return handle;
}

void Renderer::CreateSizeDependentResources()
{
    // バックバッファの RTV
    for (uint32_t i = 0; i < kFrameCount; ++i)
    {
        ThrowIfFailed(m_swapChain->GetBuffer(i, IID_PPV_ARGS(&m_backBuffers[i])), "GetBuffer");
        m_device->CreateRenderTargetView(m_backBuffers[i].Get(), nullptr, RtvHandle(i));
    }

    const D3D12_HEAP_PROPERTIES defaultHeap = HeapProperties(D3D12_HEAP_TYPE_DEFAULT);

    // シーンカラー（オフスクリーン）
    {
        const D3D12_RESOURCE_DESC desc = Texture2DDesc(kSceneColorFormat, m_width, m_height, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
        D3D12_CLEAR_VALUE clear{};
        clear.Format = kSceneColorFormat;
        std::memcpy(clear.Color, kClearColor, sizeof(kClearColor));
        ThrowIfFailed(m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &desc,
                                                        D3D12_RESOURCE_STATE_RENDER_TARGET, &clear, IID_PPV_ARGS(&m_sceneColor)),
                      "CreateCommittedResource (scene color)");
        m_sceneColor->SetName(L"SceneColor");
    }

    // シーン法線（オフスクリーン）
    {
        const D3D12_RESOURCE_DESC desc = Texture2DDesc(kSceneNormalFormat, m_width, m_height, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
        D3D12_CLEAR_VALUE clear{};
        clear.Format = kSceneNormalFormat;
        std::memcpy(clear.Color, kClearNormal, sizeof(kClearNormal));
        ThrowIfFailed(m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &desc,
                                                        D3D12_RESOURCE_STATE_RENDER_TARGET, &clear, IID_PPV_ARGS(&m_sceneNormal)),
                      "CreateCommittedResource (scene normal)");
        m_sceneNormal->SetName(L"SceneNormal");
    }

    // 深度バッファ：シェーダーからも読むので TYPELESS で作り、DSV は D32_FLOAT、SRV は R32_FLOAT で見る
    {
        const D3D12_RESOURCE_DESC desc = Texture2DDesc(DXGI_FORMAT_R32_TYPELESS, m_width, m_height, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
        D3D12_CLEAR_VALUE clear{};
        clear.Format = DXGI_FORMAT_D32_FLOAT;
        clear.DepthStencil.Depth = 1.0f;
        ThrowIfFailed(m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &desc,
                                                        D3D12_RESOURCE_STATE_DEPTH_WRITE, &clear, IID_PPV_ARGS(&m_depthBuffer)),
                      "CreateCommittedResource (depth)");
        m_depthBuffer->SetName(L"SceneDepth");
    }

    m_device->CreateRenderTargetView(m_sceneColor.Get(), nullptr, RtvHandle(kFrameCount + 0));
    m_device->CreateRenderTargetView(m_sceneNormal.Get(), nullptr, RtvHandle(kFrameCount + 1));

    D3D12_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
    dsvDesc.Format = DXGI_FORMAT_D32_FLOAT;
    dsvDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    m_device->CreateDepthStencilView(m_depthBuffer.Get(), &dsvDesc, m_dsvHeap->GetCPUDescriptorHandleForHeapStart());

    // SRV: t0 = カラー, t1 = 法線, t2 = 深度
    D3D12_CPU_DESCRIPTOR_HANDLE srv = m_srvHeap->GetCPUDescriptorHandleForHeapStart();
    auto createSrv = [&](ID3D12Resource* resource, DXGI_FORMAT format)
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
        desc.Format = format;
        desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        desc.Texture2D.MipLevels = 1;
        m_device->CreateShaderResourceView(resource, &desc, srv);
        srv.ptr += m_srvDescriptorSize;
    };
    createSrv(m_sceneColor.Get(), kSceneColorFormat);
    createSrv(m_sceneNormal.Get(), kSceneNormalFormat);
    createSrv(m_depthBuffer.Get(), DXGI_FORMAT_R32_FLOAT);
}

void Renderer::ReleaseSizeDependentResources()
{
    for (auto& buffer : m_backBuffers)
    {
        buffer.Reset();
    }
    m_sceneColor.Reset();
    m_sceneNormal.Reset();
    m_depthBuffer.Reset();
}

void Renderer::CreateRootSignatures()
{
    // シーン用：b0 = フレーム定数, b1 = オブジェクト定数（どちらもルート CBV）
    {
        D3D12_ROOT_PARAMETER params[2]{};
        for (uint32_t i = 0; i < 2; ++i)
        {
            params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
            params[i].Descriptor.ShaderRegister = i;
            params[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        }
        D3D12_ROOT_SIGNATURE_DESC desc{};
        desc.NumParameters = 2;
        desc.pParameters = params;
        desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
        m_sceneRootSignature = CreateRootSignature(m_device.Get(), desc);
    }

    // ポストエフェクト用：t0-t2 = SRV テーブル, b0 = ルート定数
    {
        D3D12_DESCRIPTOR_RANGE range{};
        range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        range.NumDescriptors = 3;
        range.BaseShaderRegister = 0;
        range.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

        D3D12_ROOT_PARAMETER params[2]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[0].DescriptorTable.NumDescriptorRanges = 1;
        params[0].DescriptorTable.pDescriptorRanges = &range;
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[1].Constants.ShaderRegister = 0;
        params[1].Constants.Num32BitValues = sizeof(PostConstants) / 4;
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_ROOT_SIGNATURE_DESC desc{};
        desc.NumParameters = 2;
        desc.pParameters = params;
        desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;
        m_postRootSignature = CreateRootSignature(m_device.Get(), desc);
    }
}

void Renderer::CreatePipelineStates()
{
    const D3D12_INPUT_ELEMENT_DESC inputLayout[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, position),     D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, normal),       D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, smoothNormal), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    };

    // 通常描画：裏面カリング、カラー + 法線の MRT
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = m_sceneRootSignature.Get();
    desc.VS = { g_SceneVS, sizeof(g_SceneVS) };
    desc.PS = { g_ScenePS, sizeof(g_ScenePS) };
    desc.InputLayout = { inputLayout, _countof(inputLayout) };
    desc.RasterizerState = RasterizerDesc(D3D12_CULL_MODE_BACK);
    desc.BlendState = OpaqueBlendDesc();
    desc.DepthStencilState = DepthDesc(true);
    desc.SampleMask = UINT_MAX;
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    desc.NumRenderTargets = 2;
    desc.RTVFormats[0] = kSceneColorFormat;
    desc.RTVFormats[1] = kSceneNormalFormat;
    desc.DSVFormat = DXGI_FORMAT_D32_FLOAT;
    desc.SampleDesc.Count = 1;
    ThrowIfFailed(m_device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&m_scenePso)), "CreateGraphicsPipelineState (scene)");

    // 背面法アウトライン：表面をカリングして裏面だけを描く。法線バッファには書かない。
    desc.VS = { g_OutlineVS, sizeof(g_OutlineVS) };
    desc.PS = { g_OutlinePS, sizeof(g_OutlinePS) };
    desc.RasterizerState = RasterizerDesc(D3D12_CULL_MODE_FRONT);
    desc.BlendState.RenderTarget[1].RenderTargetWriteMask = 0;
    ThrowIfFailed(m_device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&m_outlinePso)), "CreateGraphicsPipelineState (outline)");

    // ポストエフェクト：フルスクリーン三角形、深度なし
    D3D12_GRAPHICS_PIPELINE_STATE_DESC post{};
    post.pRootSignature = m_postRootSignature.Get();
    post.VS = { g_FullscreenVS, sizeof(g_FullscreenVS) };
    post.PS = { g_EdgeDetectPS, sizeof(g_EdgeDetectPS) };
    post.RasterizerState = RasterizerDesc(D3D12_CULL_MODE_NONE);
    post.BlendState = OpaqueBlendDesc();
    post.DepthStencilState = DepthDesc(false);
    post.SampleMask = UINT_MAX;
    post.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    post.NumRenderTargets = 1;
    post.RTVFormats[0] = kBackBufferFormat;
    post.SampleDesc.Count = 1;
    ThrowIfFailed(m_device->CreateGraphicsPipelineState(&post, IID_PPV_ARGS(&m_postPso)), "CreateGraphicsPipelineState (post)");
}

void Renderer::CreateConstantBuffers()
{
    const D3D12_HEAP_PROPERTIES uploadHeap = HeapProperties(D3D12_HEAP_TYPE_UPLOAD);
    const D3D12_RESOURCE_DESC desc = BufferDesc(kConstantBufferSize);
    for (uint32_t i = 0; i < kFrameCount; ++i)
    {
        ThrowIfFailed(m_device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &desc,
                                                        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                        IID_PPV_ARGS(&m_constantBuffers[i])), "CreateCommittedResource (CB)");
        D3D12_RANGE readRange{ 0, 0 };
        ThrowIfFailed(m_constantBuffers[i]->Map(0, &readRange, reinterpret_cast<void**>(&m_constantBufferData[i])), "Map (CB)");
    }
}

uint32_t Renderer::UploadMesh(const MeshData& mesh)
{
    // サンプルを簡潔にするため、頂点/インデックスはアップロードヒープに直接置く
    const D3D12_HEAP_PROPERTIES uploadHeap = HeapProperties(D3D12_HEAP_TYPE_UPLOAD);
    GpuMesh gpu;

    auto createBuffer = [&](const void* data, size_t size, ComPtr<ID3D12Resource>& out)
    {
        const D3D12_RESOURCE_DESC desc = BufferDesc(size);
        ThrowIfFailed(m_device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &desc,
                                                        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&out)),
                      "CreateCommittedResource (mesh)");
        void* mapped = nullptr;
        D3D12_RANGE readRange{ 0, 0 };
        ThrowIfFailed(out->Map(0, &readRange, &mapped), "Map (mesh)");
        std::memcpy(mapped, data, size);
        out->Unmap(0, nullptr);
    };

    const size_t vbSize = mesh.vertices.size() * sizeof(Vertex);
    const size_t ibSize = mesh.indices.size() * sizeof(uint32_t);
    createBuffer(mesh.vertices.data(), vbSize, gpu.vertexBuffer);
    createBuffer(mesh.indices.data(), ibSize, gpu.indexBuffer);

    gpu.vbv.BufferLocation = gpu.vertexBuffer->GetGPUVirtualAddress();
    gpu.vbv.SizeInBytes = static_cast<UINT>(vbSize);
    gpu.vbv.StrideInBytes = sizeof(Vertex);
    gpu.ibv.BufferLocation = gpu.indexBuffer->GetGPUVirtualAddress();
    gpu.ibv.SizeInBytes = static_cast<UINT>(ibSize);
    gpu.ibv.Format = DXGI_FORMAT_R32_UINT;
    gpu.indexCount = static_cast<uint32_t>(mesh.indices.size());

    m_meshes.push_back(std::move(gpu));
    return static_cast<uint32_t>(m_meshes.size() - 1);
}

void Renderer::CreateScene()
{
    const uint32_t sphere = UploadMesh(CreateSphere(1.0f, 48, 24));
    const uint32_t torus  = UploadMesh(CreateTorus(1.0f, 0.35f, 64, 24));
    const uint32_t cube   = UploadMesh(CreateCube(1.4f));
    const uint32_t plane  = UploadMesh(CreatePlane(30.0f));

    //               mesh    position                 scale  spin axis               speed  color                                checker drawHull
    m_objects.push_back({ torus,  XMFLOAT3( 0.0f, 0.4f,  0.0f), 1.0f, XMFLOAT3(1.0f, 0.3f, 0.2f), 0.7f, XMFLOAT4(0.95f, 0.55f, 0.35f, 1), false, true });
    m_objects.push_back({ sphere, XMFLOAT3(-2.8f, 0.0f,  0.6f), 1.0f, XMFLOAT3(0.0f, 1.0f, 0.0f), 0.0f, XMFLOAT4(0.45f, 0.75f, 0.95f, 1), false, true });
    m_objects.push_back({ cube,   XMFLOAT3( 2.8f, -0.3f, 0.4f), 1.0f, XMFLOAT3(0.2f, 1.0f, 0.1f), 0.5f, XMFLOAT4(0.60f, 0.90f, 0.50f, 1), false, true });
    m_objects.push_back({ sphere, XMFLOAT3( 0.8f, -0.6f, -2.6f), 0.4f, XMFLOAT3(0.0f, 1.0f, 0.0f), 0.0f, XMFLOAT4(0.95f, 0.85f, 0.40f, 1), false, true });
    m_objects.push_back({ plane,  XMFLOAT3( 0.0f, -1.0f, 0.0f), 1.0f, XMFLOAT3(0.0f, 1.0f, 0.0f), 0.0f, XMFLOAT4(0.85f, 0.85f, 0.82f, 1), true,  false });
}

// ---------------------------------------------------------------------------
// 毎フレーム
// ---------------------------------------------------------------------------

void Renderer::Resize(uint32_t width, uint32_t height)
{
    if (!m_initialized || width == 0 || height == 0 || (width == m_width && height == m_height))
    {
        return;
    }
    WaitForGpu();
    ReleaseSizeDependentResources();

    // 全フレームのフェンス値をそろえる（どのバックバッファから再開しても待機が正しく働くように）
    for (uint32_t i = 0; i < kFrameCount; ++i)
    {
        m_fenceValues[i] = m_fenceValues[m_frameIndex];
    }

    ThrowIfFailed(m_swapChain->ResizeBuffers(kFrameCount, width, height, kBackBufferFormat, 0), "ResizeBuffers");
    m_width = width;
    m_height = height;
    m_frameIndex = m_swapChain->GetCurrentBackBufferIndex();
    CreateSizeDependentResources();
}

void Renderer::Update(float deltaSeconds)
{
    if (!m_settings.paused)
    {
        m_time += deltaSeconds;
    }
}

void Renderer::Orbit(float deltaYaw, float deltaPitch)
{
    m_cameraYaw += deltaYaw;
    m_cameraPitch = std::clamp(m_cameraPitch + deltaPitch, -0.2f, 1.45f);
}

void Renderer::Zoom(float delta)
{
    m_cameraDistance = std::clamp(m_cameraDistance * std::pow(0.9f, delta), 3.0f, 30.0f);
}

void Renderer::Render()
{
    if (!m_initialized || m_width == 0 || m_height == 0)
    {
        return;
    }

    const OutlineSettings& s = m_settings;
    const bool drawHull = s.mode == OutlineMode::InvertedHull || s.mode == OutlineMode::Both;
    const bool drawPostEdge = s.mode == OutlineMode::PostProcess || s.mode == OutlineMode::Both;

    // --- 定数バッファの更新 -------------------------------------------------
    const XMVECTOR eye = XMVectorSet(
        m_cameraDistance * std::cos(m_cameraPitch) * std::sin(m_cameraYaw),
        m_cameraDistance * std::sin(m_cameraPitch),
        -m_cameraDistance * std::cos(m_cameraPitch) * std::cos(m_cameraYaw), 1.0f);
    const XMMATRIX view = XMMatrixLookAtLH(eye, XMVectorSet(0, 0, 0, 1), XMVectorSet(0, 1, 0, 0));
    const float aspect = static_cast<float>(m_width) / static_cast<float>(m_height);
    const XMMATRIX proj = XMMatrixPerspectiveFovLH(XMConvertToRadians(45.0f), aspect, kNearZ, kFarZ);

    uint8_t* cb = m_constantBufferData[m_frameIndex];
    const D3D12_GPU_VIRTUAL_ADDRESS cbGpu = m_constantBuffers[m_frameIndex]->GetGPUVirtualAddress();

    FrameConstants frame{};
    // HLSL の既定は列優先なので転置して渡す（シェーダーでは mul(v, M) で使う）
    XMStoreFloat4x4(&frame.view, XMMatrixTranspose(view));
    XMStoreFloat4x4(&frame.proj, XMMatrixTranspose(proj));
    XMStoreFloat4x4(&frame.viewProj, XMMatrixTranspose(view * proj));
    XMStoreFloat4(&frame.lightDir, XMVector3Normalize(XMVectorSet(-0.5f, 0.9f, -0.4f, 0.0f)));
    XMStoreFloat4(&frame.cameraPos, eye);
    frame.outlineColor = kOutlineColor;
    frame.screenSize = XMFLOAT2(static_cast<float>(m_width), static_cast<float>(m_height));
    frame.outlineWidth = s.hullScreenSpace ? s.hullPixelWidth : s.hullWorldWidth;
    frame.outlineFlags = (s.hullScreenSpace ? kOutlineFlagScreenSpace : 0u) | (s.hullSmoothNormal ? kOutlineFlagSmoothNormal : 0u);
    std::memcpy(cb, &frame, sizeof(frame));

    const uint32_t objectCount = static_cast<uint32_t>(std::min<size_t>(m_objects.size(), kMaxObjects));
    for (uint32_t i = 0; i < objectCount; ++i)
    {
        const SceneObject& o = m_objects[i];
        XMMATRIX world = XMMatrixScaling(o.scale, o.scale, o.scale);
        if (o.spinSpeed != 0.0f)
        {
            world *= XMMatrixRotationAxis(XMVector3Normalize(XMLoadFloat3(&o.spinAxis)), m_time * o.spinSpeed);
        }
        world *= XMMatrixTranslation(o.position.x, o.position.y, o.position.z);

        ObjectConstants obj{};
        XMStoreFloat4x4(&obj.world, XMMatrixTranspose(world));
        obj.baseColor = o.color;
        obj.params = XMFLOAT4(o.checker ? 1.0f : 0.0f, 0, 0, 0);
        std::memcpy(cb + AlignUp(sizeof(FrameConstants), kConstantAlignment) + kConstantAlignment * i, &obj, sizeof(obj));
    }
    auto objectCbAddress = [&](uint32_t i)
    {
        return cbGpu + AlignUp(sizeof(FrameConstants), kConstantAlignment) + kConstantAlignment * i;
    };

    // --- コマンド記録 --------------------------------------------------------
    ThrowIfFailed(m_allocators[m_frameIndex]->Reset(), "CommandAllocator::Reset");
    ThrowIfFailed(m_commandList->Reset(m_allocators[m_frameIndex].Get(), nullptr), "CommandList::Reset");
    ID3D12GraphicsCommandList* cmd = m_commandList.Get();

    const D3D12_VIEWPORT viewport{ 0.0f, 0.0f, static_cast<float>(m_width), static_cast<float>(m_height), 0.0f, 1.0f };
    const D3D12_RECT scissor{ 0, 0, static_cast<LONG>(m_width), static_cast<LONG>(m_height) };
    cmd->RSSetViewports(1, &viewport);
    cmd->RSSetScissorRects(1, &scissor);

    // パス 1: シーン描画（カラー + 法線 + 深度）
    const D3D12_CPU_DESCRIPTOR_HANDLE sceneRtvs[2] = { RtvHandle(kFrameCount + 0), RtvHandle(kFrameCount + 1) };
    const D3D12_CPU_DESCRIPTOR_HANDLE dsv = m_dsvHeap->GetCPUDescriptorHandleForHeapStart();
    cmd->OMSetRenderTargets(2, sceneRtvs, FALSE, &dsv);
    cmd->ClearRenderTargetView(sceneRtvs[0], kClearColor, 0, nullptr);
    cmd->ClearRenderTargetView(sceneRtvs[1], kClearNormal, 0, nullptr);
    cmd->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);

    cmd->SetGraphicsRootSignature(m_sceneRootSignature.Get());
    cmd->SetGraphicsRootConstantBufferView(0, cbGpu);
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    // 1-a: 背面法アウトライン（膨らませた裏面を輪郭色で描く）
    if (drawHull)
    {
        cmd->SetPipelineState(m_outlinePso.Get());
        for (uint32_t i = 0; i < objectCount; ++i)
        {
            if (!m_objects[i].drawHull)
            {
                continue;
            }
            const GpuMesh& mesh = m_meshes[m_objects[i].mesh];
            cmd->SetGraphicsRootConstantBufferView(1, objectCbAddress(i));
            cmd->IASetVertexBuffers(0, 1, &mesh.vbv);
            cmd->IASetIndexBuffer(&mesh.ibv);
            cmd->DrawIndexedInstanced(mesh.indexCount, 1, 0, 0, 0);
        }
    }

    // 1-b: 通常描画
    cmd->SetPipelineState(m_scenePso.Get());
    for (uint32_t i = 0; i < objectCount; ++i)
    {
        const GpuMesh& mesh = m_meshes[m_objects[i].mesh];
        cmd->SetGraphicsRootConstantBufferView(1, objectCbAddress(i));
        cmd->IASetVertexBuffers(0, 1, &mesh.vbv);
        cmd->IASetIndexBuffer(&mesh.ibv);
        cmd->DrawIndexedInstanced(mesh.indexCount, 1, 0, 0, 0);
    }

    // パス 2: ポストエフェクト（深度・法線から輪郭抽出してバックバッファへ合成）
    ID3D12Resource* backBuffer = m_backBuffers[m_frameIndex].Get();
    {
        const D3D12_RESOURCE_BARRIER barriers[] = {
            Transition(m_sceneColor.Get(),  D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
            Transition(m_sceneNormal.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
            Transition(m_depthBuffer.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE,   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
            Transition(backBuffer,          D3D12_RESOURCE_STATE_PRESENT,       D3D12_RESOURCE_STATE_RENDER_TARGET),
        };
        cmd->ResourceBarrier(_countof(barriers), barriers);
    }

    const D3D12_CPU_DESCRIPTOR_HANDLE backBufferRtv = RtvHandle(m_frameIndex);
    cmd->OMSetRenderTargets(1, &backBufferRtv, FALSE, nullptr);

    PostConstants post{};
    post.invScreenSize = XMFLOAT2(1.0f / static_cast<float>(m_width), 1.0f / static_cast<float>(m_height));
    post.thickness = s.edgeThickness;
    post.depthThreshold = s.depthThreshold;
    post.normalThreshold = s.normalThreshold;
    post.nearZ = kNearZ;
    post.farZ = kFarZ;
    post.flags = (drawPostEdge ? kPostFlagEdgeEnable : 0u)
               | (s.depthEdge ? kPostFlagDepthEdge : 0u)
               | (s.normalEdge ? kPostFlagNormalEdge : 0u)
               | (static_cast<uint32_t>(s.view) << kPostViewShift);
    post.edgeColor = kOutlineColor;

    ID3D12DescriptorHeap* heaps[] = { m_srvHeap.Get() };
    cmd->SetDescriptorHeaps(1, heaps);
    cmd->SetGraphicsRootSignature(m_postRootSignature.Get());
    cmd->SetGraphicsRootDescriptorTable(0, m_srvHeap->GetGPUDescriptorHandleForHeapStart());
    cmd->SetGraphicsRoot32BitConstants(1, sizeof(PostConstants) / 4, &post, 0);
    cmd->SetPipelineState(m_postPso.Get());
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    cmd->DrawInstanced(3, 1, 0, 0);

    {
        const D3D12_RESOURCE_BARRIER barriers[] = {
            Transition(backBuffer,          D3D12_RESOURCE_STATE_RENDER_TARGET,         D3D12_RESOURCE_STATE_PRESENT),
            Transition(m_sceneColor.Get(),  D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET),
            Transition(m_sceneNormal.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET),
            Transition(m_depthBuffer.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE),
        };
        cmd->ResourceBarrier(_countof(barriers), barriers);
    }

    ThrowIfFailed(cmd->Close(), "CommandList::Close");
    ID3D12CommandList* lists[] = { cmd };
    m_queue->ExecuteCommandLists(1, lists);
    ThrowIfFailed(m_swapChain->Present(1, 0), "Present");

    MoveToNextFrame();
}

void Renderer::WaitForGpu()
{
    if (!m_queue || !m_fence)
    {
        return;
    }
    const uint64_t value = m_fenceValues[m_frameIndex];
    ThrowIfFailed(m_queue->Signal(m_fence.Get(), value), "Signal");
    ThrowIfFailed(m_fence->SetEventOnCompletion(value, m_fenceEvent), "SetEventOnCompletion");
    WaitForSingleObjectEx(m_fenceEvent, INFINITE, FALSE);
    m_fenceValues[m_frameIndex]++;
}

void Renderer::MoveToNextFrame()
{
    const uint64_t currentValue = m_fenceValues[m_frameIndex];
    ThrowIfFailed(m_queue->Signal(m_fence.Get(), currentValue), "Signal");

    m_frameIndex = m_swapChain->GetCurrentBackBufferIndex();
    if (m_fence->GetCompletedValue() < m_fenceValues[m_frameIndex])
    {
        ThrowIfFailed(m_fence->SetEventOnCompletion(m_fenceValues[m_frameIndex], m_fenceEvent), "SetEventOnCompletion");
        WaitForSingleObjectEx(m_fenceEvent, INFINITE, FALSE);
    }
    m_fenceValues[m_frameIndex] = currentValue + 1;
}

std::wstring Renderer::StatusText() const
{
    const OutlineSettings& s = m_settings;
    wchar_t buffer[512];
    std::swprintf(buffer, _countof(buffer),
                  L"DX12 Outline | Mode: %ls | View: %ls | Hull: %ls %.3g%ls, %ls normal | Post: depth %ls (%.2f), normal %ls (%.2f), %dpx%ls",
                  ModeName(s.mode), ViewName(s.view),
                  s.hullScreenSpace ? L"screen" : L"world",
                  s.hullScreenSpace ? s.hullPixelWidth : s.hullWorldWidth,
                  s.hullScreenSpace ? L"px" : L"",
                  s.hullSmoothNormal ? L"smooth" : L"face",
                  s.depthEdge ? L"on" : L"off", s.depthThreshold,
                  s.normalEdge ? L"on" : L"off", s.normalThreshold,
                  static_cast<int>(s.edgeThickness),
                  s.paused ? L" | PAUSED" : L"");
    return buffer;
}

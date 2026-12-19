#pragma once

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <DirectXMath.h>

#include <cstdint>
#include <string>
#include <vector>

// アウトラインの描画方式
enum class OutlineMode
{
    None,          // アウトラインなし
    InvertedHull,  // 背面法：法線方向に膨らませたモデルの裏面を輪郭色で描く
    PostProcess,   // ポストエフェクト：深度・法線バッファの差から輪郭を抽出
    Both,          // 両方
};

// 画面に表示する内容（ポストエフェクトのデバッグ表示）
enum class DebugView
{
    Final,
    EdgesOnly,
    Normals,
    Depth,
};

struct OutlineSettings
{
    OutlineMode mode = OutlineMode::Both;
    DebugView   view = DebugView::Final;

    // 背面法
    bool  hullScreenSpace  = false;  // true: ピクセル幅一定 / false: ワールド空間で膨らませる
    bool  hullSmoothNormal = true;   // 押し出しに平均化した法線を使う
    float hullWorldWidth   = 0.03f;  // ワールド単位
    float hullPixelWidth   = 3.0f;   // ピクセル単位

    // ポストエフェクト
    bool  depthEdge       = true;
    bool  normalEdge      = true;
    float edgeThickness   = 1.0f;    // サンプル間隔（ピクセル）
    float depthThreshold  = 0.10f;
    float normalThreshold = 0.40f;

    bool paused = false;
};

class Renderer
{
public:
    Renderer() = default;
    ~Renderer();

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    void Initialize(HWND hwnd, uint32_t width, uint32_t height);
    void Shutdown();
    void Resize(uint32_t width, uint32_t height);
    void Update(float deltaSeconds);
    void Render();

    void Orbit(float deltaYaw, float deltaPitch);
    void Zoom(float delta);

    OutlineSettings& Settings() { return m_settings; }
    std::wstring StatusText() const;

private:
    static constexpr uint32_t kFrameCount = 2;
    static constexpr DXGI_FORMAT kBackBufferFormat  = DXGI_FORMAT_R8G8B8A8_UNORM;
    static constexpr DXGI_FORMAT kSceneColorFormat  = DXGI_FORMAT_R8G8B8A8_UNORM;
    static constexpr DXGI_FORMAT kSceneNormalFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
    static constexpr float kNearZ = 0.1f;
    static constexpr float kFarZ  = 100.0f;

    struct GpuMesh
    {
        Microsoft::WRL::ComPtr<ID3D12Resource> vertexBuffer;
        Microsoft::WRL::ComPtr<ID3D12Resource> indexBuffer;
        D3D12_VERTEX_BUFFER_VIEW vbv{};
        D3D12_INDEX_BUFFER_VIEW  ibv{};
        uint32_t indexCount = 0;
    };

    struct SceneObject
    {
        uint32_t          mesh;
        DirectX::XMFLOAT3 position;
        float             scale;
        DirectX::XMFLOAT3 spinAxis;
        float             spinSpeed;
        DirectX::XMFLOAT4 color;
        bool              checker;
        bool              drawHull;  // 背面法アウトラインの対象か（地面は対象外）
    };

    void CreateDevice();
    void CreateCommandObjects();
    void CreateSwapChain();
    void CreateDescriptorHeaps();
    void CreateSizeDependentResources();
    void ReleaseSizeDependentResources();
    void CreateRootSignatures();
    void CreatePipelineStates();
    void CreateConstantBuffers();
    void CreateScene();
    uint32_t UploadMesh(const struct MeshData& mesh);

    void WaitForGpu();
    void MoveToNextFrame();

    D3D12_CPU_DESCRIPTOR_HANDLE RtvHandle(uint32_t index) const;

    HWND     m_hwnd = nullptr;
    uint32_t m_width = 0;
    uint32_t m_height = 0;
    bool     m_initialized = false;

    Microsoft::WRL::ComPtr<IDXGIFactory6>             m_factory;
    Microsoft::WRL::ComPtr<ID3D12Device>              m_device;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue>        m_queue;
    Microsoft::WRL::ComPtr<IDXGISwapChain3>           m_swapChain;
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator>    m_allocators[kFrameCount];
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> m_commandList;

    Microsoft::WRL::ComPtr<ID3D12Fence> m_fence;
    uint64_t m_fenceValues[kFrameCount] = {};
    HANDLE   m_fenceEvent = nullptr;
    uint32_t m_frameIndex = 0;

    // RTV: [0..1] バックバッファ, [2] シーンカラー, [3] シーン法線
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_rtvHeap;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_dsvHeap;
    // SRV (shader visible): [0] シーンカラー, [1] シーン法線, [2] 深度
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_srvHeap;
    uint32_t m_rtvDescriptorSize = 0;
    uint32_t m_srvDescriptorSize = 0;

    Microsoft::WRL::ComPtr<ID3D12Resource> m_backBuffers[kFrameCount];
    Microsoft::WRL::ComPtr<ID3D12Resource> m_sceneColor;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_sceneNormal;
    Microsoft::WRL::ComPtr<ID3D12Resource> m_depthBuffer;

    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_sceneRootSignature;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_postRootSignature;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_scenePso;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_outlinePso;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_postPso;

    Microsoft::WRL::ComPtr<ID3D12Resource> m_constantBuffers[kFrameCount];
    uint8_t* m_constantBufferData[kFrameCount] = {};

    std::vector<GpuMesh>     m_meshes;
    std::vector<SceneObject> m_objects;

    OutlineSettings m_settings;
    float m_time = 0.0f;
    float m_cameraYaw = -0.6f;
    float m_cameraPitch = 0.45f;
    float m_cameraDistance = 8.0f;
};

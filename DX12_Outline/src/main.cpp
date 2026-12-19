// DirectX 12 アウトライン描画サンプル
//  - 背面法（Inverted Hull）   : モデルを法線方向に膨らませて裏面を輪郭色で描く
//  - ポストエフェクト輪郭抽出 : 描画後の深度・法線バッファの差から輪郭を抽出する

#include <windows.h>
#include <windowsx.h>

#include <algorithm>
#include <exception>
#include <string>

#include "Renderer.h"

namespace
{
    Renderer* g_renderer = nullptr;
    bool      g_dragging = false;
    POINT     g_lastMouse{};

    void HandleKey(WPARAM key)
    {
        OutlineSettings& s = g_renderer->Settings();
        const bool hull = s.mode == OutlineMode::InvertedHull || s.mode == OutlineMode::Both;
        const bool post = s.mode == OutlineMode::PostProcess || s.mode == OutlineMode::Both;

        switch (key)
        {
        case '0': s.mode = OutlineMode::None; break;
        case '1': s.mode = OutlineMode::InvertedHull; break;
        case '2': s.mode = OutlineMode::PostProcess; break;
        case '3': s.mode = OutlineMode::Both; break;

        case 'V': s.view = static_cast<DebugView>((static_cast<int>(s.view) + 1) % 4); break;
        case 'W': s.hullScreenSpace = !s.hullScreenSpace; break;
        case 'N': s.hullSmoothNormal = !s.hullSmoothNormal; break;
        case 'Z': s.depthEdge = !s.depthEdge; break;
        case 'X': s.normalEdge = !s.normalEdge; break;

        case 'Q': s.depthThreshold = std::min(s.depthThreshold + 0.02f, 2.0f); break;
        case 'A': s.depthThreshold = std::max(s.depthThreshold - 0.02f, 0.02f); break;
        case 'E': s.normalThreshold = std::min(s.normalThreshold + 0.05f, 1.5f); break;
        case 'D': s.normalThreshold = std::max(s.normalThreshold - 0.05f, 0.05f); break;

        case VK_UP:
        case VK_DOWN:
        {
            const float sign = key == VK_UP ? 1.0f : -1.0f;
            if (hull)
            {
                s.hullWorldWidth = std::clamp(s.hullWorldWidth + 0.005f * sign, 0.005f, 0.2f);
                s.hullPixelWidth = std::clamp(s.hullPixelWidth + 0.5f * sign, 0.5f, 20.0f);
            }
            if (post || !hull)
            {
                s.edgeThickness = std::clamp(s.edgeThickness + sign, 1.0f, 8.0f);
            }
            break;
        }

        case VK_SPACE: s.paused = !s.paused; break;
        case 'R': s = OutlineSettings{}; break;
        case VK_ESCAPE: PostQuitMessage(0); break;
        default: break;
        }
    }

    LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
    {
        switch (message)
        {
        case WM_SIZE:
            if (g_renderer && wParam != SIZE_MINIMIZED)
            {
                g_renderer->Resize(LOWORD(lParam), HIWORD(lParam));
            }
            return 0;

        case WM_KEYDOWN:
            if (g_renderer)
            {
                HandleKey(wParam);
            }
            return 0;

        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN:
            g_dragging = true;
            g_lastMouse = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            SetCapture(hwnd);
            return 0;

        case WM_LBUTTONUP:
        case WM_RBUTTONUP:
            g_dragging = false;
            ReleaseCapture();
            return 0;

        case WM_MOUSEMOVE:
            if (g_dragging && g_renderer)
            {
                const POINT p{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
                g_renderer->Orbit(-(p.x - g_lastMouse.x) * 0.008f, (p.y - g_lastMouse.y) * 0.008f);
                g_lastMouse = p;
            }
            return 0;

        case WM_MOUSEWHEEL:
            if (g_renderer)
            {
                g_renderer->Zoom(static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)) / WHEEL_DELTA);
            }
            return 0;

        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;

        default:
            return DefWindowProcW(hwnd, message, wParam, lParam);
        }
    }
}

int WINAPI wWinMain(_In_ HINSTANCE instance, _In_opt_ HINSTANCE, _In_ LPWSTR, _In_ int showCommand)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WindowProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"DX12OutlineWindow";
    RegisterClassExW(&wc);

    RECT rect{ 0, 0, 1280, 720 };
    AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW, FALSE);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"DX12 Outline", WS_OVERLAPPEDWINDOW,
                                CW_USEDEFAULT, CW_USEDEFAULT, rect.right - rect.left, rect.bottom - rect.top,
                                nullptr, nullptr, instance, nullptr);
    if (!hwnd)
    {
        return 1;
    }

    Renderer renderer;
    try
    {
        RECT client{};
        GetClientRect(hwnd, &client);
        renderer.Initialize(hwnd, static_cast<uint32_t>(client.right - client.left), static_cast<uint32_t>(client.bottom - client.top));
        g_renderer = &renderer;
        ShowWindow(hwnd, showCommand);

        LARGE_INTEGER frequency{}, previous{};
        QueryPerformanceFrequency(&frequency);
        QueryPerformanceCounter(&previous);
        double titleTimer = 0.0;
        int frames = 0;

        MSG msg{};
        while (msg.message != WM_QUIT)
        {
            if (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
            {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
                continue;
            }

            LARGE_INTEGER now{};
            QueryPerformanceCounter(&now);
            const double dt = static_cast<double>(now.QuadPart - previous.QuadPart) / static_cast<double>(frequency.QuadPart);
            previous = now;

            if (IsIconic(hwnd))
            {
                Sleep(16);
                continue;
            }

            renderer.Update(static_cast<float>(dt));
            renderer.Render();

            // タイトルバーに現在の設定と FPS を表示
            ++frames;
            titleTimer += dt;
            if (titleTimer >= 0.25)
            {
                const std::wstring title = renderer.StatusText() + L" | " + std::to_wstring(static_cast<int>(frames / titleTimer + 0.5)) + L" fps";
                SetWindowTextW(hwnd, title.c_str());
                titleTimer = 0.0;
                frames = 0;
            }
        }

        g_renderer = nullptr;
        renderer.Shutdown();
        return static_cast<int>(msg.wParam);
    }
    catch (const std::exception& e)
    {
        g_renderer = nullptr;
        const std::string what = e.what();
        MessageBoxA(hwnd, what.c_str(), "DX12 Outline - Error", MB_OK | MB_ICONERROR);
        return 1;
    }
}

// Opal: a fast, smooth music player for Windows (Dear ImGui + DirectX 11 + libVLC).
#include "app.h"
#include "motion_blur.h"
#include "tasks.h"
#include "textures.h"
#include "ui.h"
#include "util.h"

#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>

#include <windows.h>
#include <windowsx.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <uxtheme.h>

#include <vector>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

static ID3D11Device* g_device = nullptr;
static ID3D11DeviceContext* g_ctx = nullptr;
static IDXGISwapChain* g_swap = nullptr;
static ID3D11RenderTargetView* g_rtv = nullptr;
static UINT g_resizeW = 0, g_resizeH = 0;
static App g_app;
static bool g_ready = false, g_inFrame = false, g_ncTracking = false;
static HWND g_hwnd = nullptr;
static bool g_trimmed = false;

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWA_SYSTEMBACKDROP_TYPE
#define DWMWA_SYSTEMBACKDROP_TYPE 38
#endif

static void CreateRenderTarget()
{
    ID3D11Texture2D* back = nullptr;
    g_swap->GetBuffer(0, IID_PPV_ARGS(&back));
    if (back) { g_device->CreateRenderTargetView(back, nullptr, &g_rtv); back->Release(); }
}

static void CleanupRenderTarget()
{
    if (g_rtv) { g_rtv->Release(); g_rtv = nullptr; }
}

// A light UI does not need the driver's own worker threads (they cost RAM).
static const UINT kDeviceFlags = D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS;  // covers upload from a worker: keep the device thread-safe

static bool CreateDevice(HWND hwnd)
{
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    // Blt-model swap chain: DWM keeps our per-pixel alpha, so the acrylic backdrop shows through.
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 }, got;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, kDeviceFlags, levels, 2, D3D11_SDK_VERSION, &sd, &g_swap, &g_device, &got, &g_ctx);
    if (hr == DXGI_ERROR_UNSUPPORTED)
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, kDeviceFlags, levels, 2, D3D11_SDK_VERSION, &sd, &g_swap, &g_device, &got, &g_ctx);
    if (FAILED(hr)) return false;
    CreateRenderTarget();
    return true;
}

static void CleanupDevice()
{
    CleanupRenderTarget();
    if (g_swap) g_swap->Release();
    if (g_ctx) g_ctx->Release();
    if (g_device) g_device->Release();
}

static void ApplyBackdrop(HWND hwnd, bool transparent)
{
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
    int round = 2;  // DWMWCP_ROUND
    DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &round, sizeof round);
    int backdrop = transparent ? 3 : 1;  // DWMSBT_TRANSIENTWINDOW (acrylic) / none
    DwmSetWindowAttribute(hwnd, DWMWA_SYSTEMBACKDROP_TYPE, &backdrop, sizeof backdrop);
    MARGINS m = { -1, -1, -1, -1 };  // whole window is "glass": also gives us the native shadow
    DwmExtendFrameIntoClientArea(hwnd, &m);
    WTA_OPTIONS opts{ WTNCA_NODRAWCAPTION | WTNCA_NODRAWICON | WTNCA_NOSYSMENU, WTNCA_VALIDBITS };
    SetWindowThemeAttribute(hwnd, WTA_NONCLIENT, &opts, sizeof opts);
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

static void RenderFrame()
{
    if (!g_ready || g_inFrame) return;
    g_inFrame = true;
    if (g_resizeW && g_resizeH)
    {
        CleanupRenderTarget();
        g_swap->ResizeBuffers(0, g_resizeW, g_resizeH, DXGI_FORMAT_UNKNOWN, 0);
        g_resizeW = g_resizeH = 0;
        CreateRenderTarget();
        MotionBlur::OnResize();
    }
    Ui::Drain();
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    g_app.Frame();
    ImGui::Render();
    ImVec4 c = g_app.ClearColor();
    const float clear[4] = { c.x * c.w, c.y * c.w, c.z * c.w, c.w };
    // Something is moving fast: render offscreen, then blur those areas into the back buffer.
    const auto& blur = UI::MotionBlurRegions();
    DXGI_SWAP_CHAIN_DESC sd;
    g_swap->GetDesc(&sd);
    UINT w = sd.BufferDesc.Width, h = sd.BufferDesc.Height;
    // Frosted panels: draw everything below the first one offscreen, blur under the panels while copying
    // to the back buffer, then draw the panels (and whatever is above them) sharp on top.
    ImDrawData* dd = ImGui::GetDrawData();
    const auto& backdrops = UI::Backdrops();
    int split = dd->CmdLists.Size;
    std::vector<MotionBlur::Frost> frost;
    for (auto& bd : backdrops)
        for (int i = 0; i < dd->CmdLists.Size; i++)
            if (dd->CmdLists[i] == bd.list)
            {
                split = std::min(split, i);
                frost.push_back({ bd.a.x, bd.a.y, bd.b.x, bd.b.y, bd.rounding, bd.amount });
                break;
            }
    ID3D11RenderTargetView* target = MotionBlur::Target(g_rtv, w, h, !blur.empty() || !frost.empty());
    g_ctx->OMSetRenderTargets(1, &target, nullptr);
    g_ctx->ClearRenderTargetView(target, clear);
    if (target != g_rtv && !frost.empty())
    {
        auto part = [&](int from, int to) {
            ImDrawData d = *dd;
            d.CmdLists.clear();
            d.TotalVtxCount = d.TotalIdxCount = 0;
            for (int i = from; i < to; i++)
            {
                d.CmdLists.push_back(dd->CmdLists[i]);
                d.TotalVtxCount += dd->CmdLists[i]->VtxBuffer.Size;
                d.TotalIdxCount += dd->CmdLists[i]->IdxBuffer.Size;
            }
            ImGui_ImplDX11_RenderDrawData(&d);
        };
        part(0, split);
        MotionBlur::Resolve(g_ctx, g_rtv, w, h, blur, frost);
        g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
        part(split, dd->CmdLists.Size);
    }
    else
    {
        ImGui_ImplDX11_RenderDrawData(dd);
        if (target != g_rtv) MotionBlur::Resolve(g_ctx, g_rtv, w, h, blur);
    }
    g_swap->Present(1, 0);  // vsync: smooth and light on the GPU
    g_inFrame = false;
}

static float DpiScale(HWND hwnd) { return GetDpiForWindow(hwnd) / 96.f; }

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg)
    {
    case WM_NCCALCSIZE:
        if (!wParam) return 0;  // client = whole window
        else
        {
            // Remove the standard frame entirely; we draw our own title bar.
            if (IsZoomed(hwnd))
            {
                auto* p = (NCCALCSIZE_PARAMS*)lParam;
                UINT dpi = GetDpiForWindow(hwnd);
                int fx = GetSystemMetricsForDpi(SM_CXFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
                int fy = GetSystemMetricsForDpi(SM_CYFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
                p->rgrc[0].left += fx; p->rgrc[0].right -= fx;
                p->rgrc[0].top += fy; p->rgrc[0].bottom -= fy;
            }
            return 0;
        }
        break;

    case WM_NCHITTEST:
    {
        POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        ScreenToClient(hwnd, &pt);
        RECT rc;
        GetClientRect(hwnd, &rc);
        if (!IsZoomed(hwnd))
        {
            int b = (int)(6 * DpiScale(hwnd));
            bool l = pt.x < b, r = pt.x >= rc.right - b, t = pt.y < b, bo = pt.y >= rc.bottom - b;
            if (t && l) return HTTOPLEFT;
            if (t && r) return HTTOPRIGHT;
            if (bo && l) return HTBOTTOMLEFT;
            if (bo && r) return HTBOTTOMRIGHT;
            if (l) return HTLEFT;
            if (r) return HTRIGHT;
            if (t) return HTTOP;
            if (bo) return HTBOTTOM;
        }
        if (g_ready && g_app.IsMaxButtonHit((float)pt.x, (float)pt.y)) return HTMAXBUTTON;  // Windows 11 Snap Layouts
        if (g_ready && g_app.IsCaptionHit((float)pt.x, (float)pt.y)) return HTCAPTION;
        return HTCLIENT;
    }

    // The maximize button reports HTMAXBUTTON (for Snap Layouts), so its clicks arrive as NC messages.
    case WM_NCMOUSEMOVE:
        g_app.SetNcMaxHover(wParam == HTMAXBUTTON);
        if (!g_ncTracking)
        {
            TRACKMOUSEEVENT tme{ sizeof tme, TME_LEAVE | TME_NONCLIENT, hwnd, 0 };
            TrackMouseEvent(&tme);
            g_ncTracking = true;
        }
        break;
    case WM_NCMOUSELEAVE:
        g_app.SetNcMaxHover(false);
        g_ncTracking = false;
        break;
    case WM_NCLBUTTONDOWN:
        if (wParam == HTMAXBUTTON) return 0;
        break;
    case WM_NCLBUTTONUP:
        if (wParam == HTMAXBUTTON) { g_app.ToggleMaximize(); return 0; }
        break;

    case WM_GETMINMAXINFO:
    {
        float s = DpiScale(hwnd);
        auto* mmi = (MINMAXINFO*)lParam;
        mmi->ptMinTrackSize = { (LONG)(900 * s), (LONG)(600 * s) };
        return 0;
    }

    case WM_SIZE:
        if (wParam != SIZE_MINIMIZED && g_device)
        {
            g_resizeW = LOWORD(lParam);
            g_resizeH = HIWORD(lParam);
            RenderFrame();  // keep drawing while the user drags the border
        }
        return 0;

    case WM_ENTERSIZEMOVE: SetTimer(hwnd, 1, 8, nullptr); return 0;
    case WM_EXITSIZEMOVE: KillTimer(hwnd, 1); return 0;
    case WM_TIMER:
        if (wParam == 1) { RenderFrame(); return 0; }
        break;

    case WM_DPICHANGED:
    {
        auto* r = (RECT*)lParam;
        SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        g_app.OnDpiChanged(HIWORD(wParam) / 96.f);
        return 0;
    }

    case WM_APPCOMMAND:
        if (g_ready && g_app.OnAppCommand(GET_APPCOMMAND_LPARAM(lParam))) return TRUE;
        break;

    case WM_DROPFILES:
    {
        HDROP drop = (HDROP)wParam;
        UINT n = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
        std::vector<std::wstring> files;
        for (UINT i = 0; i < n; i++)
        {
            wchar_t buf[MAX_PATH * 4];
            if (DragQueryFileW(drop, i, buf, (UINT)std::size(buf))) files.push_back(buf);
        }
        DragFinish(drop);
        g_app.OnDropFiles(std::move(files));
        return 0;
    }

    case WM_SYSCOMMAND:
        if ((wParam & 0xfff0) == SC_KEYMENU) return 0;  // Alt alone shouldn't freeze the loop
        break;

    case WM_CLOSE:
    {
        WINDOWPLACEMENT wp{ sizeof wp };
        GetWindowPlacement(hwnd, &wp);
        float s = DpiScale(hwnd);
        g_app.settings.maximized = wp.showCmd == SW_SHOWMAXIMIZED;
        g_app.settings.windowW = (int)((wp.rcNormalPosition.right - wp.rcNormalPosition.left) / s);
        g_app.settings.windowH = (int)((wp.rcNormalPosition.bottom - wp.rcNormalPosition.top) / s);
        DestroyWindow(hwnd);
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam)) return TRUE;
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int)
{
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);  // WebView2 + shell need STA on the UI thread
    LogMemory("start");
    Tasks::Init();
    g_app.settings = Settings::Load();

    WNDCLASSEXW wc{ sizeof wc };
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0);
    wc.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    wc.lpszClassName = L"OpalWindow";
    RegisterClassExW(&wc);

    // No WS_SYSMENU: we draw our own caption buttons (DWM would otherwise draw ghost ones in the glass frame).
    DWORD style = (WS_OVERLAPPEDWINDOW & ~WS_SYSMENU) | WS_CLIPCHILDREN;
    POINT origin{ 0, 0 };
    HMONITOR mon = MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{ sizeof mi };
    GetMonitorInfoW(mon, &mi);
    UINT dpiX = 96, dpiY = 96;
    float s = 1.f;
    if (HMODULE shcore = LoadLibraryW(L"shcore.dll"))
    {
        using Fn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
        if (auto fn = (Fn)GetProcAddress(shcore, "GetDpiForMonitor")) if (SUCCEEDED(fn(mon, 0, &dpiX, &dpiY))) s = dpiX / 96.f;
    }
    int w = (int)(std::max(900, g_app.settings.windowW) * s), h = (int)(std::max(600, g_app.settings.windowH) * s);
    RECT work = mi.rcWork;
    w = std::min<int>(w, work.right - work.left);
    h = std::min<int>(h, work.bottom - work.top);
    int x = work.left + (work.right - work.left - w) / 2, y = work.top + (work.bottom - work.top - h) / 2;

    g_hwnd = CreateWindowExW(WS_EX_APPWINDOW | WS_EX_ACCEPTFILES, wc.lpszClassName, L"Opal", style, x, y, w, h, nullptr, nullptr, inst, nullptr);
    if (!g_hwnd || !CreateDevice(g_hwnd))
    {
        MessageBoxW(nullptr, L"Opal couldn't start DirectX 11.", L"Opal", MB_ICONERROR);
        return 1;
    }
    ApplyBackdrop(g_hwnd, g_app.settings.transparency);
    LogMemory("window + DirectX device");

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableKeyboard;  // arrows/space are our own shortcuts
    io.ConfigWindowsMoveFromTitleBarOnly = true;
    UI::LoadFonts();
    LogMemory("fonts");
    UI::ApplyStyle(DpiScale(g_hwnd));
    ImGui_ImplWin32_Init(g_hwnd);
    ImGui_ImplDX11_Init(g_device, g_ctx);
    LogMemory("window + DirectX + ImGui");

    g_app.Init(g_hwnd, g_device);
    UI::InitShadows();
    if (!MotionBlur::Init(g_device)) Log("Motion blur unavailable (shader compiler missing)");
    LogMemory("app init");
    g_ready = true;
    ShowWindow(g_hwnd, g_app.settings.maximized ? SW_SHOWMAXIMIZED : SW_SHOWDEFAULT);
    UpdateWindow(g_hwnd);

    bool transparency = g_app.settings.transparency;
    bool running = true;
    while (running)
    {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) running = false;
        }
        if (!running) break;
        if (transparency != g_app.settings.transparency)
        {
            transparency = g_app.settings.transparency;
            ApplyBackdrop(g_hwnd, transparency);
        }
        if (IsIconic(g_hwnd))
        {

            if (!g_trimmed)
            {
                // Nothing to draw while minimised: hand unused pages back to Windows.
                g_trimmed = true;
                HeapCompact(GetProcessHeap(), 0);
                SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
            }
            Ui::Drain();  // keep reacting to track ends / media keys while minimized
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 50, QS_ALLINPUT);
            continue;
        }
        g_trimmed = false;
        RenderFrame();
    }

    g_ready = false;
    g_app.Shutdown();
    MotionBlur::Shutdown();
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    CleanupDevice();
    Tasks::Shutdown();
    // Background network calls may still be blocked; everything is saved, so leave right away.
    TerminateProcess(GetCurrentProcess(), 0);
    return 0;
}

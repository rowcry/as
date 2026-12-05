// RobloxUpscaleHost
// Captures the Roblox window (Windows Graphics Capture), upscales + sharpens it on the GPU
// and shows it in a click-through topmost overlay. Nothing is injected into Roblox.
// ReShade can be installed on THIS exe (DirectX 11) to add effects on top.
//
// Hotkeys (global):  Ctrl+F1 mode | Ctrl+F2 sharper | Ctrl+F3 softer | Ctrl+F5 overlay on/off | Ctrl+F4 quit

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <d3dcompiler.h>
#include <dwmapi.h>
#include <tlhelp32.h>
#include <wrl/client.h>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "windowsapp.lib")
#pragma comment(lib, "user32.lib")

using Microsoft::WRL::ComPtr;
namespace wgc = winrt::Windows::Graphics::Capture;
namespace wgdx = winrt::Windows::Graphics::DirectX;
namespace wgd3d = winrt::Windows::Graphics::DirectX::Direct3D11;

// ---------------------------------------------------------------- config
struct Config {
    int   mode = 2;        // 0 bilinear, 1 Catmull-Rom, 2 Lanczos2
    float sharpness = 0.5f; // 0..1 (RCAS-style)
    int   renderScale = 100; // 50..100 (% of monitor Roblox renders at; <100 = real upscaling)
    bool  cursor = true;
} g_cfg;

static std::wstring IniPath() {
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    std::wstring s(p);
    s = s.substr(0, s.find_last_of(L'\\') + 1) + L"RobloxUpscaleHost.ini";
    return s;
}

static void LoadConfig() {
    std::wstring ini = IniPath();
    if (GetFileAttributesW(ini.c_str()) == INVALID_FILE_ATTRIBUTES) {
        WritePrivateProfileStringW(L"Upscale", L"Mode", L"2", ini.c_str());
        WritePrivateProfileStringW(L"Upscale", L"Sharpness", L"50", ini.c_str());
        WritePrivateProfileStringW(L"Upscale", L"RenderScale", L"100", ini.c_str());
        WritePrivateProfileStringW(L"Upscale", L"ShowCursor", L"1", ini.c_str());
    }
    g_cfg.mode = std::clamp((int)GetPrivateProfileIntW(L"Upscale", L"Mode", 2, ini.c_str()), 0, 2);
    g_cfg.sharpness = std::clamp((int)GetPrivateProfileIntW(L"Upscale", L"Sharpness", 50, ini.c_str()), 0, 100) / 100.0f;
    g_cfg.renderScale = std::clamp((int)GetPrivateProfileIntW(L"Upscale", L"RenderScale", 100, ini.c_str()), 50, 100);
    g_cfg.cursor = GetPrivateProfileIntW(L"Upscale", L"ShowCursor", 1, ini.c_str()) != 0;
}

// ---------------------------------------------------------------- shaders
static const char* kHLSL = R"HLSL(
Texture2D src : register(t0);
SamplerState lin : register(s0);
cbuffer C : register(b0) {
    float2 srcSize; float2 dstSize;
    float sharp; int mode; float2 pad;
};
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

VSOut VS(uint id : SV_VertexID) {
    VSOut o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
    o.uv = uv;
    return o;
}

float wCatmull(float x) {
    x = abs(x);
    if (x < 1.0) return 1.5 * x * x * x - 2.5 * x * x + 1.0;
    if (x < 2.0) return -0.5 * x * x * x + 2.5 * x * x - 4.0 * x + 2.0;
    return 0.0;
}
float wLanczos(float x) {
    x = abs(x);
    if (x < 1e-5) return 1.0;
    if (x >= 2.0) return 0.0;
    float px = 3.14159265 * x;
    return (sin(px) / px) * (sin(px * 0.5) / (px * 0.5));
}
float3 Ld(int2 p) {
    p = clamp(p, int2(0, 0), int2(srcSize) - 1);
    return src.Load(int3(p, 0)).rgb;
}

float4 PSUpscale(VSOut i) : SV_Target {
    if (mode == 0) return float4(src.SampleLevel(lin, i.uv, 0).rgb, 1);
    float2 pos = i.uv * srcSize - 0.5;
    float2 fl = floor(pos);
    float2 f = pos - fl;
    int2 b = int2(fl);
    float3 acc = 0; float wsum = 0;
    [unroll] for (int y = -1; y <= 2; y++) {
        [unroll] for (int x = -1; x <= 2; x++) {
            float wx = (mode == 1) ? wCatmull(x - f.x) : wLanczos(x - f.x);
            float wy = (mode == 1) ? wCatmull(y - f.y) : wLanczos(y - f.y);
            float w = wx * wy;
            acc += Ld(b + int2(x, y)) * w;
            wsum += w;
        }
    }
    float3 c = acc / max(wsum, 1e-5);
    // anti-ringing: clamp to the 2x2 neighbourhood
    float3 a0 = Ld(b), a1 = Ld(b + int2(1, 0)), a2 = Ld(b + int2(0, 1)), a3 = Ld(b + int2(1, 1));
    float3 mn = min(min(a0, a1), min(a2, a3));
    float3 mx = max(max(a0, a1), max(a2, a3));
    return float4(clamp(c, mn, mx), 1);
}

// RCAS-style contrast adaptive sharpening (after AMD FidelityFX CAS/RCAS, MIT)
float4 PSSharpen(VSOut i) : SV_Target {
    int2 p = int2(i.pos.xy);
    int2 mxp = int2(dstSize) - 1;
    float3 e = src.Load(int3(clamp(p, 0, mxp), 0)).rgb;
    if (sharp <= 0.001) return float4(e, 1);
    float3 b = src.Load(int3(clamp(p + int2(0, -1), 0, mxp), 0)).rgb;
    float3 d = src.Load(int3(clamp(p + int2(-1, 0), 0, mxp), 0)).rgb;
    float3 f = src.Load(int3(clamp(p + int2(1, 0), 0, mxp), 0)).rgb;
    float3 h = src.Load(int3(clamp(p + int2(0, 1), 0, mxp), 0)).rgb;
    float3 mn4 = min(min(b, d), min(f, h));
    float3 mx4 = max(max(b, d), max(f, h));
    float3 hitMin = mn4 / (4.0 * mx4 + 1e-5);
    float3 hitMax = (1.0 - mx4) / (4.0 * mn4 - 4.0);
    float3 lobeRGB = max(-hitMin, hitMax);
    float s = exp2(-2.0 * (1.0 - sharp));
    float lobe = max(-0.1875, min(max(lobeRGB.r, max(lobeRGB.g, lobeRGB.b)), 0.0)) * s;
    float rcpL = 1.0 / (4.0 * lobe + 1.0);
    return float4(saturate((lobe * (b + d + f + h) + e) * rcpL), 1);
}
)HLSL";

struct CB { float srcW, srcH, dstW, dstH; float sharp; int mode; float p0, p1; };

// ---------------------------------------------------------------- globals
static HWND g_overlay = nullptr;
static HWND g_roblox = nullptr;
static bool g_visible = true;
static bool g_quit = false;
static RECT g_mon{};
static HHOOK g_hook = nullptr;
static double g_vx = 0, g_vy = 0;

static ComPtr<ID3D11Device> g_dev;
static ComPtr<ID3D11DeviceContext> g_ctx;
static ComPtr<IDXGISwapChain1> g_swap;
static ComPtr<ID3D11RenderTargetView> g_rtvBack, g_rtvMid;
static ComPtr<ID3D11ShaderResourceView> g_srvMid, g_srvSrc;
static ComPtr<ID3D11Texture2D> g_texMid, g_texSrc;
static ComPtr<ID3D11VertexShader> g_vs;
static ComPtr<ID3D11PixelShader> g_psUp, g_psSharp;
static ComPtr<ID3D11SamplerState> g_samp;
static ComPtr<ID3D11Buffer> g_cb;
static UINT g_bbW = 0, g_bbH = 0, g_srcW = 0, g_srcH = 0;
static bool g_haveFrame = false;

static wgc::Direct3D11CaptureFramePool g_pool{ nullptr };
static wgc::GraphicsCaptureSession g_session{ nullptr };
static wgc::GraphicsCaptureItem g_item{ nullptr };
static wgd3d::IDirect3DDevice g_winrtDev{ nullptr };
static winrt::Windows::Graphics::SizeInt32 g_poolSize{};

// ---------------------------------------------------------------- helpers
static HWND FindRoblox() {
    DWORD pid = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return nullptr;
    PROCESSENTRY32W pe{ sizeof(pe) };
    std::vector<DWORD> pids;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"RobloxPlayerBeta.exe") == 0) pids.push_back(pe.th32ProcessID);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    if (pids.empty()) return nullptr;
    struct Ctx { std::vector<DWORD>* pids; HWND found; } ctx{ &pids, nullptr };
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto* c = (Ctx*)lp;
        if (!IsWindowVisible(h) || GetWindow(h, GW_OWNER)) return TRUE;
        DWORD p; GetWindowThreadProcessId(h, &p);
        if (std::find(c->pids->begin(), c->pids->end(), p) == c->pids->end()) return TRUE;
        RECT r; GetClientRect(h, &r);
        if (r.right < 100 || r.bottom < 100) return TRUE;
        c->found = h; return FALSE;
    }, (LPARAM)&ctx);
    return ctx.found;
}

static bool CompileShaders() {
    auto comp = [](const char* entry, const char* target, ComPtr<ID3DBlob>& out) {
        ComPtr<ID3DBlob> err;
        HRESULT hr = D3DCompile(kHLSL, strlen(kHLSL), "up.hlsl", nullptr, nullptr, entry, target, 0, 0, &out, &err);
        if (FAILED(hr)) { printf("Shader error: %s\n", err ? (char*)err->GetBufferPointer() : "?"); return false; }
        return true;
    };
    ComPtr<ID3DBlob> vs, up, sh;
    if (!comp("VS", "vs_5_0", vs) || !comp("PSUpscale", "ps_5_0", up) || !comp("PSSharpen", "ps_5_0", sh)) return false;
    g_dev->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &g_vs);
    g_dev->CreatePixelShader(up->GetBufferPointer(), up->GetBufferSize(), nullptr, &g_psUp);
    g_dev->CreatePixelShader(sh->GetBufferPointer(), sh->GetBufferSize(), nullptr, &g_psSharp);
    return true;
}

static void CreateBackbufferViews() {
    ComPtr<ID3D11Texture2D> bb;
    g_swap->GetBuffer(0, IID_PPV_ARGS(&bb));
    g_dev->CreateRenderTargetView(bb.Get(), nullptr, &g_rtvBack);
    D3D11_TEXTURE2D_DESC d{};
    bb->GetDesc(&d);
    g_bbW = d.Width; g_bbH = d.Height;
    d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    g_texMid.Reset(); g_rtvMid.Reset(); g_srvMid.Reset();
    g_dev->CreateTexture2D(&d, nullptr, &g_texMid);
    g_dev->CreateRenderTargetView(g_texMid.Get(), nullptr, &g_rtvMid);
    g_dev->CreateShaderResourceView(g_texMid.Get(), nullptr, &g_srvMid);
}

static void ResizeSwap(UINT w, UINT h) {
    if (w == g_bbW && h == g_bbH) return;
    g_ctx->OMSetRenderTargets(0, nullptr, nullptr);
    g_rtvBack.Reset();
    g_swap->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, 0);
    CreateBackbufferViews();
}

static void StopCapture() {
    if (g_session) { g_session.Close(); g_session = nullptr; }
    if (g_pool) { g_pool.Close(); g_pool = nullptr; }
    g_item = nullptr;
    g_haveFrame = false;
}

static bool StartCapture(HWND hwnd) {
    try {
        auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        winrt::check_hresult(interop->CreateForWindow(hwnd, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(g_item)));
        g_poolSize = g_item.Size();
        g_pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(
            g_winrtDev, wgdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, g_poolSize);
        g_session = g_pool.CreateCaptureSession(g_item);
        try { g_session.IsCursorCaptureEnabled(g_cfg.cursor); } catch (...) {}
        try { g_session.IsBorderRequired(false); } catch (...) {}
        g_session.StartCapture();
        return true;
    } catch (winrt::hresult_error const& e) {
        wprintf(L"Capture failed: %s\n", e.message().c_str());
        StopCapture();
        return false;
    }
}

// Pull newest frame, crop to the client area, store in g_texSrc.
static void PollFrame() {
    if (!g_pool) return;
    wgc::Direct3D11CaptureFrame frame{ nullptr };
    try {
        while (auto f = g_pool.TryGetNextFrame()) frame = f; // keep newest
    } catch (...) { return; }
    if (!frame) return;

    auto cs = frame.ContentSize();
    if (cs.Width != g_poolSize.Width || cs.Height != g_poolSize.Height) {
        g_poolSize = cs;
        g_pool.Recreate(g_winrtDev, wgdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, cs);
    }
    auto access = frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
    ComPtr<ID3D11Texture2D> tex;
    if (FAILED(access->GetInterface(IID_PPV_ARGS(&tex)))) return;
    D3D11_TEXTURE2D_DESC td{};
    tex->GetDesc(&td);

    RECT fb{}, cr{};
    DwmGetWindowAttribute(g_roblox, DWMWA_EXTENDED_FRAME_BOUNDS, &fb, sizeof(fb));
    GetClientRect(g_roblox, &cr);
    POINT org{ 0, 0 };
    ClientToScreen(g_roblox, &org);
    LONG left = std::clamp<LONG>(org.x - fb.left, 0, (LONG)td.Width - 1);
    LONG top = std::clamp<LONG>(org.y - fb.top, 0, (LONG)td.Height - 1);
    UINT w = std::min<UINT>(cr.right, td.Width - left);
    UINT h = std::min<UINT>(cr.bottom, td.Height - top);
    if (w < 16 || h < 16) return;

    if (!g_texSrc || g_srcW != w || g_srcH != h) {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1;
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM; d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        g_texSrc.Reset(); g_srvSrc.Reset();
        g_dev->CreateTexture2D(&d, nullptr, &g_texSrc);
        g_dev->CreateShaderResourceView(g_texSrc.Get(), nullptr, &g_srvSrc);
        g_srcW = w; g_srcH = h;
    }
    D3D11_BOX box{ (UINT)left, (UINT)top, 0, (UINT)left + w, (UINT)top + h, 1 };
    g_ctx->CopySubresourceRegion(g_texSrc.Get(), 0, 0, 0, 0, tex.Get(), 0, &box);
    g_haveFrame = true;
}

static void Render() {
    if (!g_haveFrame || !g_rtvBack) return;
    D3D11_VIEWPORT vp{ 0, 0, (float)g_bbW, (float)g_bbH, 0, 1 };
    g_ctx->RSSetViewports(1, &vp);
    g_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g_ctx->IASetInputLayout(nullptr);
    g_ctx->VSSetShader(g_vs.Get(), nullptr, 0);
    g_ctx->PSSetSamplers(0, 1, g_samp.GetAddressOf());

    CB cb{ (float)g_srcW, (float)g_srcH, (float)g_bbW, (float)g_bbH, g_cfg.sharpness, g_cfg.mode, 0, 0 };
    g_ctx->UpdateSubresource(g_cb.Get(), 0, nullptr, &cb, 0, 0);
    g_ctx->PSSetConstantBuffers(0, 1, g_cb.GetAddressOf());

    ID3D11ShaderResourceView* nullSrv[1] = { nullptr };
    g_ctx->OMSetRenderTargets(1, g_rtvMid.GetAddressOf(), nullptr);
    g_ctx->PSSetShader(g_psUp.Get(), nullptr, 0);
    g_ctx->PSSetShaderResources(0, 1, g_srvSrc.GetAddressOf());
    g_ctx->Draw(3, 0);
    g_ctx->PSSetShaderResources(0, 1, nullSrv);

    g_ctx->OMSetRenderTargets(1, g_rtvBack.GetAddressOf(), nullptr);
    g_ctx->PSSetShader(g_psSharp.Get(), nullptr, 0);
    g_ctx->PSSetShaderResources(0, 1, g_srvMid.GetAddressOf());
    g_ctx->Draw(3, 0);
    g_ctx->PSSetShaderResources(0, 1, nullSrv);

    g_swap->Present(1, 0);
}

// ---------------------------------------------------------------- mouse remap (only when RenderScale < 100)
static LRESULT CALLBACK MouseProc(int n, WPARAM w, LPARAM l) {
    if (n == HC_ACTION && w == WM_MOUSEMOVE && g_visible && g_cfg.renderScale < 100) {
        auto* m = (MSLLHOOKSTRUCT*)l;
        if (!(m->flags & LLMHF_INJECTED)) {
            POINT cur; GetCursorPos(&cur);
            g_vx = std::clamp(g_vx + (m->pt.x - cur.x), (double)g_mon.left, (double)g_mon.right - 1);
            g_vy = std::clamp(g_vy + (m->pt.y - cur.y), (double)g_mon.top, (double)g_mon.bottom - 1);
            double s = g_cfg.renderScale / 100.0;
            int mx = g_mon.left + (int)((g_vx - g_mon.left) * s);
            int my = g_mon.top + (int)((g_vy - g_mon.top) * s);
            int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
            int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
            INPUT in{};
            in.type = INPUT_MOUSE;
            in.mi.dx = (LONG)((mx - vx) * 65535LL / std::max(vw - 1, 1));
            in.mi.dy = (LONG)((my - vy) * 65535LL / std::max(vh - 1, 1));
            in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
            SendInput(1, &in, sizeof(in));
            return 1;
        }
    }
    return CallNextHookEx(g_hook, n, w, l);
}

static void SetHook(bool on) {
    if (on && !g_hook) {
        POINT cur; GetCursorPos(&cur);
        double s = g_cfg.renderScale / 100.0;
        g_vx = g_mon.left + (cur.x - g_mon.left) / s;
        g_vy = g_mon.top + (cur.y - g_mon.top) / s;
        g_hook = SetWindowsHookExW(WH_MOUSE_LL, MouseProc, GetModuleHandleW(nullptr), 0);
    } else if (!on && g_hook) {
        UnhookWindowsHookEx(g_hook); g_hook = nullptr;
    }
}

// ---------------------------------------------------------------- overlay window / placement
static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_DESTROY) { g_quit = true; PostQuitMessage(0); return 0; }
    if (m == WM_NCHITTEST) return HTTRANSPARENT;
    return DefWindowProcW(h, m, w, l);
}

static void Place() {
    if (!g_roblox || !IsWindow(g_roblox)) return;
    HMONITOR mon = MonitorFromWindow(g_roblox, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(mon, &mi);
    g_mon = mi.rcMonitor;

    RECT target;
    if (g_cfg.renderScale >= 100) {
        POINT o{ 0, 0 }; ClientToScreen(g_roblox, &o);
        RECT c; GetClientRect(g_roblox, &c);
        target = { o.x, o.y, o.x + c.right, o.y + c.bottom };
    } else {
        // Shrink Roblox to RenderScale% of the monitor (top-left), overlay fills the monitor.
        int cw = (g_mon.right - g_mon.left) * g_cfg.renderScale / 100;
        int ch = (g_mon.bottom - g_mon.top) * g_cfg.renderScale / 100;
        RECT cl; GetClientRect(g_roblox, &cl);
        POINT o{ 0, 0 }; ClientToScreen(g_roblox, &o);
        RECT wr; GetWindowRect(g_roblox, &wr);
        if (abs(cl.right - cw) > 2 || abs(cl.bottom - ch) > 2 || abs(wr.left - g_mon.left) > 40 || abs(wr.top - g_mon.top) > 40) {
            LONG style = GetWindowLongW(g_roblox, GWL_STYLE);
            LONG ex = GetWindowLongW(g_roblox, GWL_EXSTYLE);
            RECT adj{ 0, 0, cw, ch };
            AdjustWindowRectEx(&adj, style, FALSE, ex);
            SetWindowPos(g_roblox, nullptr, g_mon.left, g_mon.top, adj.right - adj.left, adj.bottom - adj.top, SWP_NOZORDER | SWP_NOACTIVATE);
        }
        target = g_mon;
    }
    int w = target.right - target.left, h = target.bottom - target.top;
    if (w < 16 || h < 16) return;
    SetWindowPos(g_overlay, HWND_TOPMOST, target.left, target.top, w, h, SWP_NOACTIVATE);
    ResizeSwap(w, h);
}

static bool InitD3D() {
    D3D_FEATURE_LEVEL fl;
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, nullptr, 0, D3D11_SDK_VERSION, &g_dev, &fl, &g_ctx))) return false;
    ComPtr<IDXGIDevice> dxgiDev; g_dev.As(&dxgiDev);
    ComPtr<IDXGIAdapter> adp; dxgiDev->GetAdapter(&adp);
    ComPtr<IDXGIFactory2> fac; adp->GetParent(IID_PPV_ARGS(&fac));

    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = 1280; sd.Height = 720;
    sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    if (FAILED(fac->CreateSwapChainForHwnd(g_dev.Get(), g_overlay, &sd, nullptr, nullptr, &g_swap))) return false;
    fac->MakeWindowAssociation(g_overlay, DXGI_MWA_NO_ALT_ENTER);
    CreateBackbufferViews();

    D3D11_SAMPLER_DESC smp{};
    smp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    g_dev->CreateSamplerState(&smp, &g_samp);
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = sizeof(CB); bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    g_dev->CreateBuffer(&bd, nullptr, &g_cb);

    winrt::com_ptr<::IInspectable> insp;
    winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgiDev.Get(), insp.put()));
    g_winrtDev = insp.as<wgd3d::IDirect3DDevice>();
    return CompileShaders();
}

static const wchar_t* ModeName() {
    return g_cfg.mode == 0 ? L"Bilinear" : g_cfg.mode == 1 ? L"Catmull-Rom" : L"Lanczos2";
}
static void PrintState() {
    wprintf(L"[mode: %s | sharpness: %d%% | render scale: %d%%]\n", ModeName(), (int)(g_cfg.sharpness * 100 + 0.5f), g_cfg.renderScale);
}

int main() {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    LoadConfig();
    printf("RobloxUpscaleHost\n");
    printf("Ctrl+F1 mode | Ctrl+F2/F3 sharpness | Ctrl+F5 overlay on/off | Ctrl+F4 quit\n");
    if (!wgc::GraphicsCaptureSession::IsSupported()) { printf("Windows Graphics Capture is not supported (need Windows 10 1903+).\n"); return 1; }

    WNDCLASSW wc{};
    wc.lpfnWndProc = WndProc; wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"RobloxUpscaleHostOverlay"; wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    RegisterClassW(&wc);
    g_overlay = CreateWindowExW(WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
        wc.lpszClassName, L"RobloxUpscaleHost", WS_POPUP, 0, 0, 1280, 720, nullptr, nullptr, wc.hInstance, nullptr);
    SetLayeredWindowAttributes(g_overlay, 0, 255, LWA_ALPHA);
    if (!InitD3D()) { printf("Direct3D 11 init failed.\n"); return 1; }

    const UINT mod = MOD_CONTROL | MOD_NOREPEAT;
    RegisterHotKey(nullptr, 1, mod, VK_F1);
    RegisterHotKey(nullptr, 2, mod, VK_F2);
    RegisterHotKey(nullptr, 3, mod, VK_F3);
    RegisterHotKey(nullptr, 4, mod, VK_F4);
    RegisterHotKey(nullptr, 5, mod, VK_F5);
    PrintState();
    printf("Waiting for Roblox...\n");

    DWORD lastPlace = 0;
    bool shown = false;
    while (!g_quit) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) g_quit = true;
            if (msg.message == WM_HOTKEY) {
                switch (msg.wParam) {
                case 1: g_cfg.mode = (g_cfg.mode + 1) % 3; PrintState(); break;
                case 2: g_cfg.sharpness = std::min(1.0f, g_cfg.sharpness + 0.1f); PrintState(); break;
                case 3: g_cfg.sharpness = std::max(0.0f, g_cfg.sharpness - 0.1f); PrintState(); break;
                case 4: g_quit = true; break;
                case 5: g_visible = !g_visible; printf("Overlay %s\n", g_visible ? "on" : "off"); break;
                }
            }
            TranslateMessage(&msg); DispatchMessageW(&msg);
        }

        if (!g_roblox || !IsWindow(g_roblox)) {
            if (g_roblox) { printf("Roblox closed. Waiting for Roblox...\n"); StopCapture(); SetHook(false); ShowWindow(g_overlay, SW_HIDE); shown = false; }
            g_roblox = FindRoblox();
            if (g_roblox) {
                printf("Roblox found. Starting capture.\n");
                if (!StartCapture(g_roblox)) g_roblox = nullptr;
                Place();
            }
            if (!g_roblox) { Sleep(500); continue; }
        }

        DWORD now = GetTickCount();
        if (now - lastPlace > 250) { Place(); lastPlace = now; }

        bool active = g_visible && !IsIconic(g_roblox) && GetForegroundWindow() == g_roblox && g_haveFrame;
        if (active != shown) {
            ShowWindow(g_overlay, active ? SW_SHOWNOACTIVATE : SW_HIDE);
            shown = active;
        }
        SetHook(active && g_cfg.renderScale < 100);

        PollFrame();
        if (active) Render(); else Sleep(30);
    }

    SetHook(false);
    StopCapture();
    for (int i = 1; i <= 5; i++) UnregisterHotKey(nullptr, i);
    return 0;
}

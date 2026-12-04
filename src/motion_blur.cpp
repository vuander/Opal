#include "motion_blur.h"
#include "util.h"

#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <cstring>

namespace
{
const int kMaxRegions = 8;
const int kMaxFrost = 6;

const char* kShader = R"HLSL(
cbuffer Params : register(b0)
{
    float4 rects[8];   // x0 y0 x1 y1 (pixels)
    float4 dirs[8];    // dx dy (pixels)
    float4 frects[6];  // frosted areas: x0 y0 x1 y1
    float4 fparams[6]; // rounding, amount
    float2 invSize;
    int count;
    int fcount;
};
Texture2D scene : register(t0);
SamplerState smp : register(s0);

struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

VSOut vs(uint id : SV_VertexID)
{
    VSOut o;
    float2 uv = float2((id << 1) & 2, id & 2);   // fullscreen triangle
    o.uv = uv;
    o.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}

float4 ps(VSOut i) : SV_Target
{
    float4 c = scene.SampleLevel(smp, i.uv, 0);
    [loop] for (int r = 0; r < count; r++)
    {
        float4 rc = rects[r];
        if (i.pos.x < rc.x || i.pos.x >= rc.z || i.pos.y < rc.y || i.pos.y >= rc.w) continue;
        float2 d = dirs[r].xy * invSize;
        float2 lo = (rc.xy + 0.5) * invSize, hi = (rc.zw - 0.5) * invSize;
        // Box-filtered streak along the motion, centered on the pixel (like a 180-degree shutter).
        float4 acc = 0;
        [unroll] for (int k = 0; k < 16; k++)
        {
            float t = k / 15.0 - 0.5;
            acc += scene.SampleLevel(smp, clamp(i.uv + d * t, lo, hi), 0);
        }
        c = acc / 16.0;
        break;
    }
    // Frosted glass: gaussian blur of the scene inside rounded rectangles.
    [loop] for (int f = 0; f < fcount; f++)
    {
        float4 fr = frects[f];
        float rad = fparams[f].x;
        float2 center = (fr.xy + fr.zw) * 0.5, halfSize = (fr.zw - fr.xy) * 0.5;
        float2 q = abs(i.pos.xy - center) - halfSize + rad;
        float dist = length(max(q, 0)) + min(max(q.x, q.y), 0) - rad;
        float cover = saturate(0.5 - dist);
        if (cover <= 0) continue;
        float4 acc = 0;
        float wsum = 0;
        [unroll] for (int y = -4; y <= 4; y++)
            [unroll] for (int x = -4; x <= 4; x++)
            {
                float w = exp(-(x * x + y * y) / 9.0);
                acc += scene.SampleLevel(smp, i.uv + float2(x, y) * 3.2 * invSize, 0) * w;
                wsum += w;
            }
        c = lerp(c, acc / wsum, cover * fparams[f].y);
    }
    return c;
}
)HLSL";

struct Params
{
    float rects[kMaxRegions][4];
    float dirs[kMaxRegions][4];
    float frects[kMaxFrost][4];
    float fparams[kMaxFrost][4];
    float invSize[2];
    int count;
    int fcount;
};

ID3D11Device* g_dev = nullptr;
ID3D11VertexShader* g_vs = nullptr;
ID3D11PixelShader* g_ps = nullptr;
ID3D11Buffer* g_cb = nullptr;
ID3D11SamplerState* g_sampler = nullptr;
ID3D11RasterizerState* g_raster = nullptr;
ID3D11Texture2D* g_tex = nullptr;
ID3D11RenderTargetView* g_rtv = nullptr;
ID3D11ShaderResourceView* g_srv = nullptr;
unsigned g_w = 0, g_h = 0;

template <class T> void SafeRelease(T*& p) { if (p) { p->Release(); p = nullptr; } }

ID3DBlob* Compile(const char* entry, const char* target)
{
    ID3DBlob* code = nullptr;
    ID3DBlob* err = nullptr;
    HRESULT hr = D3DCompile(kShader, strlen(kShader), "motion_blur", nullptr, nullptr, entry, target,
                            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    if (FAILED(hr))
    {
        Log(std::string("Motion blur shader failed: ") + (err ? (const char*)err->GetBufferPointer() : "unknown"));
        SafeRelease(code);
    }
    SafeRelease(err);
    return code;
}

bool EnsureTexture(unsigned w, unsigned h)
{
    if (g_tex && g_w == w && g_h == h) return true;
    SafeRelease(g_srv);
    SafeRelease(g_rtv);
    SafeRelease(g_tex);
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w;
    d.Height = h;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(g_dev->CreateTexture2D(&d, nullptr, &g_tex))) return false;
    g_dev->CreateRenderTargetView(g_tex, nullptr, &g_rtv);
    g_dev->CreateShaderResourceView(g_tex, nullptr, &g_srv);
    g_w = w;
    g_h = h;
    return g_rtv && g_srv;
}
}

bool MotionBlur::Init(ID3D11Device* device)
{
    g_dev = device;
    ID3DBlob* vs = Compile("vs", "vs_4_0");
    ID3DBlob* ps = Compile("ps", "ps_4_0");
    bool ok = vs && ps &&
              SUCCEEDED(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &g_vs)) &&
              SUCCEEDED(device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &g_ps));
    SafeRelease(vs);
    SafeRelease(ps);
    if (!ok) return false;

    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = sizeof(Params);
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    device->CreateBuffer(&bd, nullptr, &g_cb);

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    device->CreateSamplerState(&sd, &g_sampler);

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    device->CreateRasterizerState(&rd, &g_raster);
    return g_cb && g_sampler && g_raster;
}

void MotionBlur::Shutdown()
{
    SafeRelease(g_srv);
    SafeRelease(g_rtv);
    SafeRelease(g_tex);
    SafeRelease(g_raster);
    SafeRelease(g_sampler);
    SafeRelease(g_cb);
    SafeRelease(g_ps);
    SafeRelease(g_vs);
}

void MotionBlur::OnResize()
{
    SafeRelease(g_srv);
    SafeRelease(g_rtv);
    SafeRelease(g_tex);
    g_w = g_h = 0;
}

ID3D11RenderTargetView* MotionBlur::Target(ID3D11RenderTargetView* backBuffer, unsigned w, unsigned h, bool blurring)
{
    if (!blurring || !g_ps || !EnsureTexture(w, h)) return backBuffer;
    return g_rtv;
}

void MotionBlur::Resolve(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* backBuffer, unsigned w, unsigned h,
                         const std::vector<Region>& regions, const std::vector<Frost>& frost)
{
    if ((regions.empty() && frost.empty()) || !g_ps || !g_srv || g_w != w || g_h != h) return;

    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ctx->Map(g_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    Params p{};
    p.count = (int)std::min<size_t>(regions.size(), kMaxRegions);
    for (int i = 0; i < p.count; i++)
    {
        const Region& r = regions[i];
        p.rects[i][0] = r.x0; p.rects[i][1] = r.y0; p.rects[i][2] = r.x1; p.rects[i][3] = r.y1;
        p.dirs[i][0] = r.dx; p.dirs[i][1] = r.dy;
    }
    p.fcount = (int)std::min<size_t>(frost.size(), kMaxFrost);
    for (int i = 0; i < p.fcount; i++)
    {
        const Frost& f = frost[i];
        p.frects[i][0] = f.x0; p.frects[i][1] = f.y0; p.frects[i][2] = f.x1; p.frects[i][3] = f.y1;
        p.fparams[i][0] = f.rounding; p.fparams[i][1] = f.amount;
    }
    p.invSize[0] = 1.f / w;
    p.invSize[1] = 1.f / h;
    memcpy(m.pData, &p, sizeof p);
    ctx->Unmap(g_cb, 0);

    D3D11_VIEWPORT vp{ 0, 0, (float)w, (float)h, 0, 1 };
    ctx->OMSetRenderTargets(1, &backBuffer, nullptr);
    ctx->OMSetBlendState(nullptr, nullptr, 0xffffffff);  // plain copy: keep alpha for the acrylic backdrop
    ctx->OMSetDepthStencilState(nullptr, 0);
    ctx->RSSetState(g_raster);
    ctx->RSSetViewports(1, &vp);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(g_vs, nullptr, 0);
    ctx->PSSetShader(g_ps, nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, &g_cb);
    ctx->PSSetSamplers(0, 1, &g_sampler);
    ctx->PSSetShaderResources(0, 1, &g_srv);
    ctx->Draw(3, 0);
    ID3D11ShaderResourceView* none = nullptr;
    ctx->PSSetShaderResources(0, 1, &none);  // the texture is a render target again next frame
}

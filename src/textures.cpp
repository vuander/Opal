#include "textures.h"
#include "http.h"
#include "tasks.h"
#include "util.h"

#include <windows.h>
#include <d3d11.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace
{
enum class State { Loading, Ready, Failed };
struct Entry
{
    State state = State::Loading;
    ID3D11ShaderResourceView* srv = nullptr;
    ImVec4 avg{ 0, 0, 0, 0 };
    bool hasAvg = false;
    std::vector<ImVec4> grid;  // 16x16, blurred entries only
    uint64_t lastUsed = 0;
};

ID3D11Device* g_device = nullptr;
std::mutex g_mutex;
std::unordered_map<std::string, Entry> g_entries;
uint64_t g_frame = 0;
IWICImagingFactory* g_wic = nullptr;

struct Image { int w = 0, h = 0; std::vector<uint8_t> rgba; };

IWICImagingFactory* Wic()
{
    static std::once_flag once;
    std::call_once(once, [] {
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&g_wic));
    });
    return g_wic;
}

// Decode + center-crop to a square + scale, all inside WIC.
bool DecodeSquare(IWICBitmapSource* src, int size, Image& out)
{
    UINT w = 0, h = 0;
    src->GetSize(&w, &h);
    if (!w || !h) return false;
    UINT side = std::min(w, h);
    IWICBitmapClipper* clip = nullptr;
    IWICBitmapScaler* scaler = nullptr;
    IWICFormatConverter* conv = nullptr;
    bool ok = false;
    WICRect rc{ (INT)(w - side) / 2, (INT)(h - side) / 2, (INT)side, (INT)side };
    if (SUCCEEDED(Wic()->CreateBitmapClipper(&clip)) && SUCCEEDED(clip->Initialize(src, &rc)) &&
        SUCCEEDED(Wic()->CreateBitmapScaler(&scaler)) &&
        SUCCEEDED(scaler->Initialize(clip, size, size, WICBitmapInterpolationModeHighQualityCubic)) &&
        SUCCEEDED(Wic()->CreateFormatConverter(&conv)) &&
        SUCCEEDED(conv->Initialize(scaler, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
    {
        out.w = out.h = size;
        out.rgba.resize((size_t)size * size * 4);
        ok = SUCCEEDED(conv->CopyPixels(nullptr, size * 4, (UINT)out.rgba.size(), out.rgba.data()));
    }
    if (conv) conv->Release();
    if (scaler) scaler->Release();
    if (clip) clip->Release();
    return ok;
}

bool DecodeBytes(const std::string& bytes, int size, Image& out)
{
    if (!Wic()) return false;
    IStream* stream = SHCreateMemStream((const BYTE*)bytes.data(), (UINT)bytes.size());
    if (!stream) return false;
    IWICBitmapDecoder* dec = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    bool ok = SUCCEEDED(Wic()->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &dec)) &&
              SUCCEEDED(dec->GetFrame(0, &frame)) && DecodeSquare(frame, size, out);
    if (frame) frame->Release();
    if (dec) dec->Release();
    stream->Release();
    return ok;
}

// Local files: ask Windows for the embedded cover (same thing Explorer shows).
bool DecodeShellThumbnail(const std::wstring& path, int size, Image& out)
{
    IShellItemImageFactory* factory = nullptr;
    if (FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&factory)))) return false;
    HBITMAP bmp = nullptr;
    SIZE sz{ size, size };
    bool ok = false;
    if (SUCCEEDED(factory->GetImage(sz, SIIGBF_THUMBNAILONLY | SIIGBF_BIGGERSIZEOK, &bmp)) && bmp && Wic())
    {
        IWICBitmap* wb = nullptr;
        if (SUCCEEDED(Wic()->CreateBitmapFromHBITMAP(bmp, nullptr, WICBitmapIgnoreAlpha, &wb)))
        {
            ok = DecodeSquare(wb, size, out);
            wb->Release();
        }
        DeleteObject(bmp);
    }
    factory->Release();
    return ok;
}

void BoxBlur(Image& img, int radius, int passes)
{
    std::vector<uint8_t> tmp(img.rgba.size());
    auto pass = [&](const uint8_t* src, uint8_t* dst, bool horizontal) {
        int n = img.w;
        for (int line = 0; line < n; line++)
            for (int i = 0; i < n; i++)
            {
                int sum[4] = { 0, 0, 0, 0 }, count = 0;
                for (int k = -radius; k <= radius; k++)
                {
                    int p = std::clamp(i + k, 0, n - 1);
                    int idx = horizontal ? (line * n + p) * 4 : (p * n + line) * 4;
                    for (int c = 0; c < 4; c++) sum[c] += src[idx + c];
                    count++;
                }
                int o = horizontal ? (line * n + i) * 4 : (i * n + line) * 4;
                for (int c = 0; c < 4; c++) dst[o + c] = (uint8_t)(sum[c] / count);
            }
    };
    for (int p = 0; p < passes; p++)
    {
        pass(img.rgba.data(), tmp.data(), true);
        pass(tmp.data(), img.rgba.data(), false);
    }
}

ID3D11ShaderResourceView* Upload(const Image& img)
{
    D3D11_TEXTURE2D_DESC d{};
    d.Width = img.w;
    d.Height = img.h;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_IMMUTABLE;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{ img.rgba.data(), (UINT)img.w * 4, 0 };
    ID3D11Texture2D* tex = nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    // ID3D11Device is free-threaded, so uploading from the worker keeps the UI thread free.
    if (SUCCEEDED(g_device->CreateTexture2D(&d, &init, &tex)))
    {
        g_device->CreateShaderResourceView(tex, nullptr, &srv);
        tex->Release();
    }
    return srv;
}

void Load(std::string key, std::string url, int size, bool blur)
{
    Image img;
    bool ok = false;
    if (StartsWith(url, "file:")) ok = DecodeShellThumbnail(Widen(url.substr(5)), blur ? 64 : size, img);
    else if (StartsWith(url, "img:"))
    {
        auto bytes = ReadFileText(fs::path(Widen(url.substr(4))));
        ok = bytes && DecodeBytes(*bytes, blur ? 64 : size, img);
    }
    else
    {
        auto r = HttpGet(url, {}, 20000);
        ok = r.ok() && DecodeBytes(r.body, blur ? 64 : size, img);
    }
    ImVec4 avg{};
    std::vector<ImVec4> grid;
    ID3D11ShaderResourceView* srv = nullptr;
    if (ok)
    {
        if (blur)
        {
            double s[3] = { 0, 0, 0 };
            for (size_t i = 0; i < img.rgba.size(); i += 4)
                for (int c = 0; c < 3; c++) s[c] += img.rgba[i + c];
            double n = img.rgba.size() / 4.0 * 255.0;
            avg = ImVec4((float)(s[0] / n), (float)(s[1] / n), (float)(s[2] / n), 1);
            BoxBlur(img, 6, 3);
            // 16x16 block averages of the blurred art
            grid.assign(256, ImVec4(0, 0, 0, 1));
            int bw = std::max(1, img.w / 16), bh = std::max(1, img.h / 16);
            for (int gy = 0; gy < 16; gy++)
                for (int gx = 0; gx < 16; gx++)
                {
                    double s2[3] = { 0, 0, 0 };
                    int n2 = 0;
                    for (int y = gy * bh; y < std::min(img.h, (gy + 1) * bh); y++)
                        for (int x = gx * bw; x < std::min(img.w, (gx + 1) * bw); x++, n2++)
                            for (int c = 0; c < 3; c++) s2[c] += img.rgba[((size_t)y * img.w + x) * 4 + c];
                    if (n2) grid[gy * 16 + gx] = ImVec4((float)(s2[0] / n2 / 255), (float)(s2[1] / n2 / 255), (float)(s2[2] / n2 / 255), 1);
                }
        }
        srv = Upload(img);
    }
    std::lock_guard lock(g_mutex);
    auto& e = g_entries[key];
    e.srv = srv;
    e.state = srv ? State::Ready : State::Failed;
    if (blur && ok) { e.avg = avg; e.hasAvg = true; e.grid = std::move(grid); }
}

Entry* Request(const std::string& url, int size, bool blur)
{
    std::string key = url + (blur ? "#blur" : "@" + std::to_string(size));
    auto it = g_entries.find(key);
    if (it == g_entries.end())
    {
        auto& e = g_entries[key];
        e.lastUsed = g_frame;
        Tasks::RunImage([key, url, size, blur] { Load(key, url, size, blur); });
        return &e;
    }
    it->second.lastUsed = g_frame;
    return &it->second;
}
}

void Textures::Init(ID3D11Device* device) { g_device = device; }

void Textures::Shutdown()
{
    std::lock_guard lock(g_mutex);
    for (auto& [k, e] : g_entries) if (e.srv) e.srv->Release();
    g_entries.clear();
}

void Textures::BeginFrame()
{
    g_frame++;
    if (g_frame % 300 != 0) return;
    // Every ~10 s, drop textures not drawn for a while once the cache gets big.
    std::lock_guard lock(g_mutex);
    if (g_entries.size() < 160) return;
    for (auto it = g_entries.begin(); it != g_entries.end();)
    {
        if (it->second.state != State::Loading && g_frame - it->second.lastUsed > 600)
        {
            if (it->second.srv) it->second.srv->Release();
            it = g_entries.erase(it);
        }
        else ++it;
    }
}

ImTextureID Textures::Get(const std::string& url, int size)
{
    if (url.empty()) return ImTextureID{};
    std::lock_guard lock(g_mutex);
    auto* e = Request(url, size, false);
    return e->state == State::Ready ? (ImTextureID)(intptr_t)e->srv : ImTextureID{};
}

ImTextureID Textures::GetBlurred(const std::string& url)
{
    if (url.empty()) return ImTextureID{};
    std::lock_guard lock(g_mutex);
    auto* e = Request(url, 64, true);
    return e->state == State::Ready ? (ImTextureID)(intptr_t)e->srv : ImTextureID{};
}

ImTextureID Textures::CreateStatic(int w, int h, const unsigned char* rgba)
{
    Image img;
    img.w = w;
    img.h = h;
    img.rgba.assign(rgba, rgba + (size_t)w * h * 4);
    ID3D11ShaderResourceView* srv = Upload(img);
    if (!srv) return ImTextureID{};
    std::lock_guard lock(g_mutex);
    auto& e = g_entries["#static" + std::to_string((intptr_t)srv)];
    e.srv = srv;
    e.state = State::Ready;
    e.lastUsed = UINT64_MAX / 2;  // never trimmed
    return (ImTextureID)(intptr_t)srv;
}

ImTextureID Textures::AppIcon(int size)
{
    static std::unordered_map<int, ImTextureID> cache;
    auto it = cache.find(size);
    if (it != cache.end()) return it->second;
    ImTextureID id{};
    HICON icon = (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, size, size, 0);
    IWICBitmap* wb = nullptr;
    Image img;
    if (icon && Wic() && SUCCEEDED(Wic()->CreateBitmapFromHICON(icon, &wb)))
    {
        if (DecodeSquare(wb, size, img))
        {
            // WIC gives straight alpha; ImGui blends straight alpha too, nothing to convert.
            if (auto* srv = Upload(img)) id = (ImTextureID)(intptr_t)srv;
        }
        wb->Release();
    }
    if (icon) DestroyIcon(icon);
    cache[size] = id;
    return id;
}

bool Textures::AverageColor(const std::string& url, ImVec4& out)
{
    if (url.empty()) return false;
    std::lock_guard lock(g_mutex);
    auto* e = Request(url, 64, true);
    if (!e->hasAvg) return false;
    out = e->avg;
    return true;
}

bool Textures::ColorGrid(const std::string& url, std::vector<ImVec4>& out)
{
    if (url.empty()) return false;
    std::lock_guard lock(g_mutex);
    auto* e = Request(url, 64, true);
    if (e->grid.size() != 256) return false;
    out = e->grid;
    return true;
}

#pragma once
#include <imgui.h>
#include <string>
#include <vector>

struct ID3D11Device;

// Cover art loader: downloads + decodes on the image thread pool, uploads to the GPU,
// and keeps an LRU cache. The ambient glow uses a tiny pre-blurred copy (blurred once on
// the CPU) instead of a huge live blur effect, which is what made the old UI stutter.
namespace Textures
{
    void Init(ID3D11Device* device);
    void Shutdown();
    void BeginFrame();

    // Returns 0 while loading or if it failed. size = square pixel size (cover-cropped).
    ImTextureID Get(const std::string& url, int size);
    ImTextureID GetBlurred(const std::string& url);
    // Average color of the art (for the accent), false while unknown.
    bool AverageColor(const std::string& url, ImVec4& out);
    // 16x16 grid of the art's colors (row-major, top-left first), for the ambient light. False while unknown.
    bool ColorGrid(const std::string& url, std::vector<ImVec4>& out);
    // Upload a texture generated in code (UI thread). RGBA8, owned by the cache until shutdown.
    ImTextureID CreateStatic(int w, int h, const unsigned char* rgba);
    // The app icon embedded in the exe (resource 1), at a given pixel size.
    ImTextureID AppIcon(int size);
}

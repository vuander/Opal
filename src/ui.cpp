#include "ui.h"
#include "textures.h"
#include "util.h"

#include <imgui_internal.h>

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <vector>

namespace UI
{
ImFont* Regular = nullptr;
ImFont* Semibold = nullptr;
ImFont* Bold = nullptr;
float Dpi = 1.f;
ImVec4 Accent = ImVec4(0.55f, 0.65f, 1.0f, 1.f);

static std::unordered_map<ImGuiID, float> g_anim;

// ------------------------------------------------------------------ fonts
// Fonts are memory-mapped, not read into the heap: Windows only pages in the glyph data
// actually used, and those pages are shared with the system file cache (not private RAM).
struct FontBlob { void* data = nullptr; int size = 0; };

static FontBlob MapFont(const wchar_t* file)
{
    FontBlob b;
    std::wstring path = (fs::path(L"C:\\Windows\\Fonts") / file).wstring();
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return b;
    LARGE_INTEGER size{};
    GetFileSizeEx(f, &size);
    HANDLE m = CreateFileMappingW(f, nullptr, PAGE_READONLY, 0, 0, nullptr);
    CloseHandle(f);
    if (!m) return b;
    b.data = MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0);
    CloseHandle(m);  // the view keeps the mapping alive for the whole run
    b.size = b.data ? (int)size.QuadPart : 0;
    return b;
}

void LoadFonts()
{
    ImGuiIO& io = ImGui::GetIO();
    // Icons first, then fallbacks so titles in other scripts still render.
    // msyh covers Chinese + Japanese kana, malgun covers Korean.
    std::vector<FontBlob> merges;
    if (FontBlob seg = MapFont(L"segoeui.ttf"); seg.data) merges.push_back(seg);  // characters Manrope lacks
    FontBlob icons = MapFont(L"SegoeIcons.ttf");   // Windows 11
    if (!icons.data) icons = MapFont(L"segmdl2.ttf");  // Windows 10
    if (icons.data) merges.push_back(icons);
    for (auto* f : { L"seguisym.ttf", L"msyh.ttc", L"malgun.ttf" })
        if (FontBlob b = MapFont(f); b.data) merges.push_back(b);

    // Opal's own typeface, Manrope, is embedded in the exe (resources 101-103).
    auto resource = [](int id) -> FontBlob {
        FontBlob b;
        HMODULE mod = GetModuleHandleW(nullptr);
        if (HRSRC r = FindResourceW(mod, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10) /* RT_RCDATA */))
            if (HGLOBAL g = LoadResource(mod, r)) { b.data = LockResource(g); b.size = (int)SizeofResource(mod, r); }
        return b;
    };
    auto load = [&](int resId, const wchar_t* fallbackFile) -> ImFont* {
        ImFont* font = nullptr;
        FontBlob b = resource(resId);
        if (!b.data) b = MapFont(fallbackFile);
        if (b.data)
        {
            ImFontConfig cfg;
            cfg.FontDataOwnedByAtlas = false;
            font = io.Fonts->AddFontFromMemoryTTF(b.data, b.size, 15.f, &cfg);
        }
        if (!font) font = io.Fonts->AddFontDefault();
        for (auto& blob : merges)
        {
            ImFontConfig m;
            m.MergeMode = true;
            m.FontDataOwnedByAtlas = false;
            io.Fonts->AddFontFromMemoryTTF(blob.data, blob.size, 15.f, &m);
        }
        return font;
    };
    Regular = load(101, L"segoeui.ttf");
    Semibold = load(102, L"seguisb.ttf");
    Bold = load(103, L"segoeuib.ttf");
    io.FontDefault = Regular;
}

void ApplyStyle(float dpi)
{
    Dpi = dpi;
    ImGuiStyle s;
    ImGui::StyleColorsDark(&s);
    s.WindowPadding = ImVec2(16, 16);
    s.FramePadding = ImVec2(12, 8);
    s.ItemSpacing = ImVec2(10, 8);
    s.ItemInnerSpacing = ImVec2(8, 6);
    s.WindowRounding = 16;
    s.ChildRounding = 14;
    s.FrameRounding = 10;
    s.PopupRounding = 12;
    s.GrabRounding = 12;
    s.ScrollbarRounding = 12;
    s.ScrollbarSize = 8;
    s.WindowBorderSize = 0;
    s.PopupBorderSize = 1;
    s.FrameBorderSize = 0;
    s.ChildBorderSize = 0;
    s.SelectableTextAlign = ImVec2(0, 0.5f);

    ImVec4* c = s.Colors;
    c[ImGuiCol_Text] = ImVec4(1, 1, 1, 0.95f);
    c[ImGuiCol_TextDisabled] = ImVec4(1, 1, 1, 0.45f);
    c[ImGuiCol_WindowBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_PopupBg] = ImVec4(0.12f, 0.12f, 0.15f, 0.98f);
    c[ImGuiCol_Border] = ImVec4(1, 1, 1, 0.10f);
    c[ImGuiCol_FrameBg] = ImVec4(1, 1, 1, 0.07f);
    c[ImGuiCol_FrameBgHovered] = ImVec4(1, 1, 1, 0.10f);
    c[ImGuiCol_FrameBgActive] = ImVec4(1, 1, 1, 0.13f);
    c[ImGuiCol_Button] = ImVec4(1, 1, 1, 0.08f);
    c[ImGuiCol_ButtonHovered] = ImVec4(1, 1, 1, 0.14f);
    c[ImGuiCol_ButtonActive] = ImVec4(1, 1, 1, 0.20f);
    c[ImGuiCol_Header] = ImVec4(1, 1, 1, 0.08f);
    c[ImGuiCol_HeaderHovered] = ImVec4(1, 1, 1, 0.10f);
    c[ImGuiCol_HeaderActive] = ImVec4(1, 1, 1, 0.14f);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(1, 1, 1, 0.12f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(1, 1, 1, 0.22f);
    c[ImGuiCol_ScrollbarGrabActive] = ImVec4(1, 1, 1, 0.30f);
    c[ImGuiCol_Separator] = ImVec4(1, 1, 1, 0.08f);
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.45f);
    c[ImGuiCol_TextSelectedBg] = ImVec4(0.55f, 0.65f, 1.0f, 0.35f);
    c[ImGuiCol_DragDropTarget] = ImVec4(1, 1, 1, 0.5f);

    s.ScaleAllSizes(dpi);
    s.FontSizeBase = 15.f;
    s.FontScaleDpi = dpi;
    ImGui::GetStyle() = s;
}

// ------------------------------------------------------------------ colors / anim
ImU32 Col(float r, float g, float b, float a) { return ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, std::clamp(a, 0.f, 1.f) * ImGui::GetStyle().Alpha)); }
ImU32 White(float a) { return Col(1, 1, 1, a); }
ImU32 AccentCol(float a) { return Col(Accent.x, Accent.y, Accent.z, a); }

float Anim(ImGuiID id, float target, float speed)
{
    auto it = g_anim.find(id);
    if (it == g_anim.end()) { g_anim[id] = target; return target; }
    float dt = ImGui::GetIO().DeltaTime;
    float& v = it->second;
    v += (target - v) * (1.f - std::exp(-dt * speed));
    if (std::fabs(target - v) < 0.0005f) v = target;
    return v;
}

float Anim(const char* strId, float target, float speed) { return Anim(ImGui::GetID(strId), target, speed); }

// ------------------------------------------------------------------ text helpers
float TextWidth(ImFont* font, float size, const std::string& text)
{
    return font->CalcTextSizeA(size, FLT_MAX, 0, text.c_str()).x;
}

void TextEllipsis(ImFont* font, float size, const std::string& text, ImVec2 pos, float maxWidth, ImU32 col)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (maxWidth <= 0) return;
    pos.x = std::round(pos.x);
    pos.y = std::round(pos.y);
    const char* b = text.c_str();
    const char* e = b + text.size();
    if (font->CalcTextSizeA(size, FLT_MAX, 0, b, e).x <= maxWidth) { dl->AddText(font, size, pos, col, b, e); return; }
    const char* ell = "\xE2\x80\xA6";
    float ellW = font->CalcTextSizeA(size, FLT_MAX, 0, ell).x;
    const char* cut = b;
    font->CalcTextSizeA(size, std::max(0.f, maxWidth - ellW), 0, b, e, &cut);
    while (cut > b && (unsigned char)cut[-1] == ' ') cut--;
    float w = font->CalcTextSizeA(size, FLT_MAX, 0, b, cut).x;
    dl->AddText(font, size, pos, col, b, cut);
    dl->AddText(font, size, ImVec2(pos.x + w, pos.y), col, ell);
}

// ------------------------------------------------------------------ precise glyph placement
static ImFontGlyph* Glyph(ImFont* font, float size, const char* text, float* scale)
{
    unsigned int cp = 0;
    ImTextCharFromUtf8(&cp, text, nullptr);
    ImFontBaked* baked = font->GetFontBaked(size);
    *scale = baked->Size > 0 ? size / baked->Size : 1.f;
    return baked->FindGlyph((ImWchar)cp);
}

void Icon(ImDrawList* dl, ImVec2 c, float size, ImU32 col, const char* icon)
{
    float k;
    ImFontGlyph* g = Glyph(Regular, size, icon, &k);
    if (!g) return;
    // center of the visible shape, not of the line box (that's what made icons look off-center)
    float gx = (g->X0 + g->X1) * 0.5f * k, gy = (g->Y0 + g->Y1) * 0.5f * k;
    dl->AddText(Regular, size, ImVec2(std::round(c.x - gx), std::round(c.y - gy)), col, icon);
}

float TextTop(ImFont* font, float size, float cy)
{
    float k;
    ImFontGlyph* g = Glyph(font, size, "H", &k);
    if (!g) return std::round(cy - size * 0.5f);
    return std::round(cy - (g->Y0 + g->Y1) * 0.5f * k);
}

// ------------------------------------------------------------------ shadows
static ImTextureID g_shadowTex{};
static const int kShadowN = 128, kShadowB = 32;  // texture size, blur margin (texels)

void InitShadows()
{
    // Gaussian-blurred square, separable: alpha(x, y) = f(x) * f(y)
    std::vector<float> f(kShadowN);
    const float sigma = kShadowB / 2.6f;
    auto phi = [&](float v) { return 0.5f * (1.f + std::erf(v / (sigma * 1.41421356f))); };
    for (int i = 0; i < kShadowN; i++)
    {
        float x = i + 0.5f;
        f[i] = phi(x - kShadowB) - phi(x - (kShadowN - kShadowB));
    }
    float center = f[kShadowN / 2] * f[kShadowN / 2];
    std::vector<unsigned char> px((size_t)kShadowN * kShadowN * 4);
    for (int y = 0; y < kShadowN; y++)
        for (int x = 0; x < kShadowN; x++)
        {
            unsigned char* p = &px[((size_t)y * kShadowN + x) * 4];
            p[0] = p[1] = p[2] = 255;
            p[3] = (unsigned char)std::clamp(f[x] * f[y] / center * 255.f, 0.f, 255.f);
        }
    g_shadowTex = Textures::CreateStatic(kShadowN, kShadowN, px.data());
}

void Shadow(ImDrawList* dl, ImVec2 min, ImVec2 max, float blur, ImU32 col, ImVec2 off, float rounding)
{
    if (!g_shadowTex || (col >> IM_COL32_A_SHIFT) == 0) return;
    if (rounding > 0)
    {
        // The shadow texture is a blurred square: pull it in by how far a rounded corner cuts in, and soften it
        // by as much, so nothing dark shows past the corners.
        float in = rounding * 0.3f;
        min.x += in; min.y += in; max.x -= in; max.y -= in;
        blur += in;
    }
    blur = std::max(1.f, std::min({ blur, (max.x - min.x) * 0.5f, (max.y - min.y) * 0.5f }));
    min.x += off.x; max.x += off.x; min.y += off.y; max.y += off.y;
    // 9-slice: half the texture (blur margin + same inside) maps to 2*blur on screen
    float xs[4] = { min.x - blur, min.x + blur, max.x - blur, max.x + blur };
    float ys[4] = { min.y - blur, min.y + blur, max.y - blur, max.y + blur };
    float us[4] = { 0.f, 0.5f, 0.5f, 1.f };
    ImTextureRef tex(g_shadowTex);
    for (int j = 0; j < 3; j++)
        for (int i = 0; i < 3; i++)
        {
            if (xs[i + 1] <= xs[i] || ys[j + 1] <= ys[j]) continue;
            dl->AddImage(tex, ImVec2(xs[i], ys[j]), ImVec2(xs[i + 1], ys[j + 1]), ImVec2(us[i], us[j]), ImVec2(us[i + 1], us[j + 1]), col);
        }
}

void Panel(ImDrawList* dl, ImVec2 a, ImVec2 b, float r, float k)
{
    // Plain glass: a light translucent tint over the (already blurred) acrylic backdrop and a fine edge.
    dl->AddRectFilled(a, b, Col(0.08f, 0.08f, 0.11f, 0.34f * k), r);
    dl->AddRectFilled(a, b, White(0.025f * k), r);
    dl->AddRect(a, b, White(0.08f * k), r, S(1));
}

// ------------------------------------------------------------------ widgets
struct Ripple { double t = -10; };
static std::unordered_map<ImGuiID, Ripple> g_ripples;

static void DrawRipple(ImDrawList* dl, ImGuiID id, ImVec2 center, float radius)
{
    auto it = g_ripples.find(id);
    if (it == g_ripples.end()) return;
    float t = (float)(ImGui::GetTime() - it->second.t) / 0.45f;
    if (t >= 1.f) return;
    float e = 1.f - (1.f - t) * (1.f - t);
    dl->AddCircleFilled(center, radius * (0.35f + 0.65f * e), White(0.18f * (1.f - t)), 40);
}

bool IconButton(const char* id, const char* icon, float size, float iconSize, bool active, const char* tooltip)
{
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool pressed = ImGui::InvisibleButton(id, ImVec2(size, size));
    bool hov = ImGui::IsItemHovered();
    bool held = ImGui::IsItemActive();
    ImGuiID gid = ImGui::GetItemID();
    if (ImGui::IsItemActivated()) g_ripples[gid] = { ImGui::GetTime() };
    float h = Anim(gid, hov ? 1.f : 0.f, 16.f);
    float sc = Anim(gid + 1, held ? 0.86f : hov ? 1.06f : 1.f, 22.f);
    float act = Anim(gid + 2, active ? 1.f : 0.f, 12.f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 c(p.x + size * 0.5f, p.y + size * 0.5f);
    if (h > 0.01f) dl->AddCircleFilled(c, size * 0.5f * (0.82f + 0.18f * h), White(0.09f * h), 40);
    DrawRipple(dl, gid, c, size * 0.5f);
    float a = 0.70f + 0.30f * std::max(h, act);
    float r = 1 + (Accent.x - 1) * act, g = 1 + (Accent.y - 1) * act, b = 1 + (Accent.z - 1) * act;
    Icon(dl, c, iconSize * sc, Col(r, g, b, a), icon);
    if (act > 0.01f) dl->AddCircleFilled(ImVec2(c.x, p.y + size - S(3)), S(2) * act, AccentCol(act));
    if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    if (tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) ImGui::SetTooltip("%s", tooltip);
    return pressed;
}

bool PlayButton(const char* id, bool playing, float size)
{
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool pressed = ImGui::InvisibleButton(id, ImVec2(size, size));
    ImGuiID gid = ImGui::GetItemID();
    bool hov = ImGui::IsItemHovered();
    if (ImGui::IsItemActivated()) g_ripples[gid] = { ImGui::GetTime() };
    float sc = Anim(gid, ImGui::IsItemActive() ? 0.90f : hov ? 1.07f : 1.f, 18.f);
    float morph = Anim(gid + 1, playing ? 1.f : 0.f, 14.f);  // 0 = play, 1 = pause
    float lift = Anim(gid + 2, hov ? 1.f : 0.f, 12.f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 c(p.x + size * 0.5f, p.y + size * 0.5f);
    float r = size * 0.5f * sc;
    Shadow(dl, ImVec2(c.x - r * 0.8f, c.y - r * 0.8f), ImVec2(c.x + r * 0.8f, c.y + r * 0.8f), S(8), Col(0, 0, 0, 0.22f), ImVec2(0, S(3)));
    dl->AddCircleFilled(c, r, White(1.f), 64);
    {
        auto it = g_ripples.find(gid);
        if (it != g_ripples.end())
        {
            float t = (float)(ImGui::GetTime() - it->second.t) / 0.5f;
            if (t < 1.f) dl->AddCircle(c, r + S(14) * t, White(0.5f * (1 - t)), 64, S(2));
        }
    }
    // play <-> pause morph: crossfade with a scale swap
    float ps = size * 0.34f * sc;
    if (morph < 0.99f) Icon(dl, ImVec2(c.x + S(1.5f) * (1 - morph), c.y), ps * (1.f - 0.4f * morph), Col(0.07f, 0.07f, 0.09f, 1.f - morph), ICON_PLAY);
    if (morph > 0.01f) Icon(dl, c, ps * (0.6f + 0.4f * morph), Col(0.07f, 0.07f, 0.09f, morph), ICON_PAUSE);
    if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    return pressed;
}

bool Pill(const char* label, bool selected, float height)
{
    const float fs = S(13.5f);
    const char* end = ImGui::FindRenderedTextEnd(label);
    ImVec2 ts = Semibold->CalcTextSizeA(fs, FLT_MAX, 0, label, end);
    if (height <= 0) height = S(32);
    ImVec2 size(ts.x + S(28), height);
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool pressed = ImGui::InvisibleButton(label, size);
    ImGuiID gid = ImGui::GetItemID();
    float h = Anim(gid, ImGui::IsItemHovered() ? 1.f : 0.f, 16.f);
    float sel = Anim(gid + 7, selected ? 1.f : 0.f, 14.f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float bg = 0.06f * h * (1 - sel) + 0.15f * sel;
    if (bg > 0.003f) dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), White(bg), size.y * 0.5f);
    dl->AddText(Semibold, fs, ImVec2(std::round(p.x + (size.x - ts.x) * 0.5f), TextTop(Semibold, fs, p.y + size.y * 0.5f)),
                White(0.6f + 0.4f * std::max(sel, h)), label, end);
    if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    return pressed;
}

int PillGroup(const char* id, const char* const* labels, const char* const* badges, int count, int selected, float height)
{
    ImGui::PushID(id);
    const float fs = S(13.5f), bfs = S(11.5f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 origin = ImGui::GetCursorScreenPos();
    float pad = S(3);
    std::vector<float> widths(count), textW(count), badgeW(count);
    float total = pad * 2;
    for (int i = 0; i < count; i++)
    {
        textW[i] = Semibold->CalcTextSizeA(fs, FLT_MAX, 0, labels[i]).x;
        badgeW[i] = badges && badges[i] && *badges[i] ? Semibold->CalcTextSizeA(bfs, FLT_MAX, 0, badges[i]).x + S(12) : 0;
        widths[i] = textW[i] + S(30) + (badgeW[i] > 0 ? badgeW[i] + S(6) : 0);
        total += widths[i];
    }
    float hr = height * 0.5f;
    dl->AddRectFilled(origin, ImVec2(origin.x + total, origin.y + height), Col(0, 0, 0, 0.18f), hr);
    dl->AddRect(origin, ImVec2(origin.x + total, origin.y + height), White(0.07f), hr, S(1));

    // sliding highlight
    float sx = pad;
    for (int i = 0; i < selected && i < count; i++) sx += widths[i];
    float hx = origin.x + Anim(ImGui::GetID("##hx"), sx, 15.f);
    float hw = Anim(ImGui::GetID("##hw"), selected >= 0 && selected < count ? widths[selected] : 0.f, 15.f);
    ImVec2 h0(hx, origin.y + pad), h1(hx + hw, origin.y + height - pad);
    if (hw > 1)
    {
        dl->AddRectFilled(h0, h1, White(0.15f), (height - pad * 2) * 0.5f);
        dl->AddRect(h0, h1, White(0.10f), (height - pad * 2) * 0.5f, S(1));
    }
    int clicked = -1;
    float x = origin.x + pad;
    float cy = origin.y + height * 0.5f;
    for (int i = 0; i < count; i++)
    {
        ImGui::SetCursorScreenPos(ImVec2(x, origin.y + pad));
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("##seg", ImVec2(widths[i], height - pad * 2))) clicked = i;
        bool hov = ImGui::IsItemHovered();
        float hv = Anim(ImGui::GetItemID(), hov ? 1.f : 0.f, 16.f);
        float on = Anim(ImGui::GetItemID() + 1, i == selected ? 1.f : 0.f, 14.f);
        if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ImGui::PopID();
        float content = textW[i] + (badgeW[i] > 0 ? badgeW[i] + S(6) : 0);
        float tx = std::round(x + (widths[i] - content) * 0.5f);
        dl->AddText(Semibold, fs, ImVec2(tx, TextTop(Semibold, fs, cy)), White(0.55f + 0.45f * std::max(on, hv * 0.6f)), labels[i]);
        if (badgeW[i] > 0)
        {
            ImVec2 b0(tx + textW[i] + S(6), cy - S(9)), b1(b0.x + badgeW[i], cy + S(9));
            dl->AddRectFilled(b0, b1, AccentCol(0.30f + 0.50f * on), S(9));
            float bw = Semibold->CalcTextSizeA(bfs, FLT_MAX, 0, badges[i]).x;
            dl->AddText(Semibold, bfs, ImVec2(std::round(b0.x + (badgeW[i] - bw) * 0.5f), TextTop(Semibold, bfs, cy)), White(0.97f), badges[i]);
        }
        x += widths[i];
    }
    ImGui::SetCursorScreenPos(origin);
    ImGui::Dummy(ImVec2(total, height));
    ImGui::PopID();
    return clicked;
}

bool Button(const char* label, bool primary, float width)
{
    const float fs = S(13.5f);
    const char* end = ImGui::FindRenderedTextEnd(label);
    ImVec2 ts = Semibold->CalcTextSizeA(fs, FLT_MAX, 0, label, end);
    ImVec2 size(width > 0 ? width : ts.x + S(32), S(36));
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool pressed = ImGui::InvisibleButton(label, size);
    ImGuiID gid = ImGui::GetItemID();
    bool hov = ImGui::IsItemHovered();
    bool disabled = (ImGui::GetItemFlags() & ImGuiItemFlags_Disabled) != 0;
    float h = Anim(gid, hov && !disabled ? 1.f : 0.f, 16.f);
    float sc = Anim(gid + 3, ImGui::IsItemActive() ? 0.96f : 1.f, 22.f);
    float lift = h * S(1.5f);
    ImVec2 c(p.x + size.x * 0.5f, p.y + size.y * 0.5f - lift);
    ImVec2 half(size.x * 0.5f * sc, size.y * 0.5f * sc);
    ImVec2 a(c.x - half.x, c.y - half.y), b(c.x + half.x, c.y + half.y);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float r = S(11);
    if (primary) dl->AddRectFilled(a, b, White(0.93f + 0.07f * h), r);
    else
    {
        dl->AddRectFilled(a, b, White(0.09f + 0.06f * h), r);
        dl->AddRect(a, b, White(0.07f + 0.05f * h), r, S(1));
    }
    float alpha = disabled ? 0.5f : 1.f;
    ImU32 ink = primary ? Col(0.07f, 0.07f, 0.09f, alpha) : White(0.95f * alpha);
    float fsz = fs * sc;
    float tw = ts.x * sc;
    dl->AddText(Semibold, fsz, ImVec2(std::round(c.x - tw * 0.5f), TextTop(Semibold, fsz, c.y)), ink, label, end);
    if (hov && !disabled) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    return pressed;
}

bool SeekBar(const char* id, float* frac, float width, bool* active, int64_t totalMs)
{
    ImVec2 p = ImGui::GetCursorScreenPos();
    float h = S(22);
    ImGui::InvisibleButton(id, ImVec2(width, h));
    bool hov = ImGui::IsItemHovered();
    *active = ImGui::IsItemActive();
    ImGuiID gid = ImGui::GetItemID();
    float mx = ImGui::GetIO().MousePos.x;
    if (*active) *frac = std::clamp((mx - p.x) / width, 0.f, 1.f);
    bool commit = ImGui::IsItemDeactivated();

    float t = Anim(gid, (hov || *active) ? 1.f : 0.f, 16.f);
    float thick = S(4) + S(2) * t;
    float cy = p.y + h * 0.5f;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float f = std::clamp(*frac, 0.f, 1.f);
    dl->AddRectFilled(ImVec2(p.x, cy - thick * 0.5f), ImVec2(p.x + width, cy + thick * 0.5f), White(0.14f), thick);
    if (hov && !*active)
    {
        float hf = std::clamp((mx - p.x) / width, 0.f, 1.f);
        dl->AddRectFilled(ImVec2(p.x, cy - thick * 0.5f), ImVec2(p.x + width * hf, cy + thick * 0.5f), White(0.07f * t), thick);
    }
    if (f > 0)
    {
        ImVec2 a(p.x, cy - thick * 0.5f), b(p.x + width * f, cy + thick * 0.5f);
        dl->AddRectFilled(a, b, White(0.92f), thick);
    }
    float kr = S(7) * t;
    if (kr > 0.5f)
    {
        ImVec2 kc(p.x + width * f, cy);
        float r = kr * (*active ? 1.15f : 1.f);
        dl->AddCircleFilled(kc, r, White(1.f), 32);
    }
    if ((hov || *active) && totalMs > 0)
    {
        float hf = *active ? f : std::clamp((mx - p.x) / width, 0.f, 1.f);
        auto label = FormatTime((int64_t)(hf * totalMs));
        ImVec2 ts = Semibold->CalcTextSizeA(S(12), FLT_MAX, 0, label.c_str());
        ImVec2 bp(std::round(p.x + width * hf - ts.x * 0.5f - S(8)), std::round(p.y - ts.y - S(14) + (1 - t) * S(6)));
        ImVec2 be(bp.x + ts.x + S(16), bp.y + ts.y + S(8));
        ImDrawList* fg = ImGui::GetForegroundDrawList();
        Shadow(fg, bp, be, S(6), Col(0, 0, 0, 0.22f * t), ImVec2(0, S(2)));
        fg->AddRectFilled(bp, be, Col(0.13f, 0.13f, 0.16f, 0.97f * t), S(7));
        fg->AddText(Semibold, S(12), ImVec2(bp.x + S(8), bp.y + S(4)), White(0.95f * t), label.c_str());
    }
    if (hov || *active) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    return commit;
}

bool VolumeSlider(const char* id, float* v, float width)
{
    ImVec2 p = ImGui::GetCursorScreenPos();
    float h = S(20);
    ImGui::InvisibleButton(id, ImVec2(width, h));
    bool hov = ImGui::IsItemHovered();
    bool act = ImGui::IsItemActive();
    bool changed = false;
    if (act)
    {
        float nv = std::clamp((ImGui::GetIO().MousePos.x - p.x) / width, 0.f, 1.f);
        if (nv != *v) { *v = nv; changed = true; }
    }
    if (hov && ImGui::GetIO().MouseWheel != 0)
    {
        *v = std::clamp(*v + ImGui::GetIO().MouseWheel * 0.05f, 0.f, 1.f);
        changed = true;
    }
    ImGuiID gid = ImGui::GetItemID();
    float t = Anim(gid, (hov || act) ? 1.f : 0.f, 16.f);
    float shown = std::clamp(Anim(gid + 1, *v, act ? 80.f : 18.f), 0.f, 1.f);
    float thick = S(4) + S(1) * t;
    float cy = p.y + h * 0.5f;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(p.x, cy - thick * 0.5f), ImVec2(p.x + width, cy + thick * 0.5f), White(0.14f), thick);
    dl->AddRectFilled(ImVec2(p.x, cy - thick * 0.5f), ImVec2(p.x + width * shown, cy + thick * 0.5f), White(0.80f + 0.15f * t), thick);
    float kr = S(5) + S(2) * t;
    ImVec2 kc(p.x + width * shown, cy);
    dl->AddCircleFilled(kc, kr, White(1.f), 24);
    if (hov || act) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    return changed;
}

bool Toggle(const char* id, bool* v)
{
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImVec2 size(S(44), S(24));
    bool pressed = ImGui::InvisibleButton(id, size);
    if (pressed) *v = !*v;
    ImGuiID gid = ImGui::GetItemID();
    float t = Anim(gid, *v ? 1.f : 0.f, 14.f);
    float press = Anim(gid + 1, ImGui::IsItemActive() ? 1.f : 0.f, 20.f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float r0 = 1 + (Accent.x - 1) * t, g0 = 1 + (Accent.y - 1) * t, b0 = 1 + (Accent.z - 1) * t;
    dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), Col(r0, g0, b0, 0.16f + 0.84f * t), size.y * 0.5f);
    float r = size.y * 0.5f - S(3);
    float stretch = press * S(5);  // knob stretches while pressed, like Windows 11
    float x = p.x + size.y * 0.5f + (size.x - size.y) * t;
    ImVec2 k0(x - r - stretch * (1 - t), p.y + S(3)), k1(x + r + stretch * t, p.y + size.y - S(3));
    Shadow(dl, k0, k1, S(3), Col(0, 0, 0, 0.18f), ImVec2(0, S(1)));
    dl->AddRectFilled(k0, k1, White(1.f), r);
    if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    return pressed;
}

void Spinner(ImVec2 c, float r, float thick)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float t = (float)ImGui::GetTime();
    float a0 = t * 6.f, len = IM_PI * (0.7f + 0.5f * std::sin(t * 3.f));
    dl->PathArcTo(c, r, a0, a0 + len, 32);
    dl->PathStroke(White(0.85f), thick);
}

void Cover(ImDrawList* dl, ImTextureID tex, ImVec2 min, ImVec2 max, float rounding, float alpha)
{
    if (tex)
        dl->AddImageRounded(ImTextureRef(tex), min, max, ImVec2(0, 0), ImVec2(1, 1), White(alpha), rounding);
    else
    {
        dl->AddRectFilled(min, max, Col(0.16f, 0.16f, 0.20f, 0.85f * alpha), rounding);
        dl->AddRect(min, max, White(0.06f * alpha), rounding, S(1));
        float side = std::min(max.x - min.x, max.y - min.y);
        Icon(dl, ImVec2((min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f), side * 0.34f, White(0.30f * alpha), ICON_MUSIC);
    }
}

bool MotionBlurEnabled = true;
static std::vector<MotionBlur::Region> g_blur;

static std::vector<Backdrop> g_backdrops;

void BeginFrame() { g_blur.clear(); g_backdrops.clear(); }
const std::vector<Backdrop>& Backdrops() { return g_backdrops; }

void AddBackdrop(ImVec2 a, ImVec2 b, float rounding, float amount, ImDrawList* list)
{
    if (amount <= 0.01f) return;
    g_backdrops.push_back({ list ? list : ImGui::GetWindowDrawList(), a, b, rounding, std::clamp(amount, 0.f, 1.f) });
}
const std::vector<MotionBlur::Region>& MotionBlurRegions() { return g_blur; }

void AddMotionBlur(ImVec2 a, ImVec2 b, ImVec2 moved)
{
    if (!MotionBlurEnabled) return;
    float len = std::sqrt(moved.x * moved.x + moved.y * moved.y);
    if (len < S(2.5f)) return;  // slow motion stays perfectly sharp
    float k = std::min(len * 0.5f, S(60)) / len;  // "180-degree shutter": streak = half the distance moved this frame
    g_blur.push_back({ a.x, a.y, b.x, b.y, moved.x * k, moved.y * k });
}

struct ScrollState { float target = 0, last = 0; bool init = false; };
static std::unordered_map<ImGuiID, ScrollState> g_scroll;

void SmoothScroll(bool resetToTop)
{
    ImGuiID id = ImGui::GetID("##smoothscroll");
    auto& st = g_scroll[id];
    ImGuiIO& io = ImGui::GetIO();
    float cur = ImGui::GetScrollY();
    float max = ImGui::GetScrollMaxY();
    if (resetToTop) { st.target = 0; ImGui::SetScrollY(0); st.last = 0; st.init = true; return; }
    if (!st.init || std::fabs(cur - st.last) > 0.5f) st.target = cur;  // moved by the scrollbar / keyboard
    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && io.MouseWheel != 0 && !io.KeyCtrl)
        st.target -= io.MouseWheel * S(120);
    st.target = std::clamp(st.target, 0.f, max);
    float next = cur + (st.target - cur) * (1.f - std::exp(-io.DeltaTime * 16.f));
    if (std::fabs(st.target - next) < 0.5f) next = st.target;
    if (next != cur) ImGui::SetScrollY(next);
    // Content moves opposite to the scroll: blur the visible list along that motion.
    if (st.init)
    {
        ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
        AddMotionBlur(wp, ImVec2(wp.x + ws.x, wp.y + ws.y), ImVec2(0, st.last - next));
    }
    st.last = next;
    st.init = true;
}

// ------------------------------------------------------------------ menus
namespace
{
std::unordered_map<ImGuiID, double> g_menuOpened;
std::vector<float> g_menuAlpha;  // one per open menu level

float MenuAlpha() { return g_menuAlpha.empty() ? 1.f : g_menuAlpha.back(); }
ImU32 Fade(ImU32 c, float a)
{
    ImVec4 v = ImGui::ColorConvertU32ToFloat4(c);
    v.w *= a;
    return ImGui::ColorConvertFloat4ToU32(v);
}

void PushMenuStyle()
{
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(6), S(6)));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.f);
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, S(12));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, S(2)));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0, 0, 0, 0));
}
void PopMenuStyle()
{
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(4);
}

// Called first thing inside a menu window: background, shadow and the open animation.
void MenuWindowBegin()
{
    ImGuiID id = ImGui::GetID("##menuwin");
    double now = ImGui::GetTime();
    if (ImGui::IsWindowAppearing() || !g_menuOpened.count(id)) g_menuOpened[id] = now;
    float t = std::clamp((float)(now - g_menuOpened[id]) / 0.16f, 0.f, 1.f);
    float e = 1.f - (1.f - t) * (1.f - t) * (1.f - t);
    g_menuAlpha.push_back(e);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 a = ImGui::GetWindowPos(), size = ImGui::GetWindowSize();
    // Grows out of its top-left corner (where it was opened) while fading in.
    ImVec2 b(a.x + size.x * (0.96f + 0.04f * e), a.y + size.y * (0.92f + 0.08f * e));
    float r = S(12);
    AddBackdrop(a, b, r, e);
    dl->PushClipRectFullScreen();
    Shadow(dl, a, b, S(12), Col(0, 0, 0, 0.25f * e), ImVec2(0, S(4)), r);
    dl->AddRectFilled(a, b, Col(0.10f, 0.10f, 0.13f, 0.60f * e), r);
    dl->AddRect(a, b, White(0.11f * e), r, S(1));
    dl->PopClipRect();
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, e);
}

void MenuWindowEnd()
{
    ImGui::PopStyleVar();  // alpha
    if (!g_menuAlpha.empty()) g_menuAlpha.pop_back();
}

float RowWidth(const char* label, float extra)
{
    float want = S(34) + Regular->CalcTextSizeA(S(14), FLT_MAX, 0, label).x + S(18) + extra;
    return std::max({ want, S(168), ImGui::GetContentRegionAvail().x });
}

void DrawRow(ImVec2 p, ImVec2 size, const char* label, const char* icon, bool danger, float hover, bool arrow)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float a = MenuAlpha();
    if (hover > 0.01f)
    {
        ImU32 bg = danger ? Col(0.95f, 0.32f, 0.38f, 0.16f * hover) : White(0.075f * hover);
        // Highlight eases in from slightly inset, so it feels like it lands under the cursor.
        float inset = S(3) * (1 - hover);
        dl->AddRectFilled(ImVec2(p.x + inset, p.y + inset), ImVec2(p.x + size.x - inset, p.y + size.y - inset), Fade(bg, a), S(8));
    }
    ImU32 text = danger ? Col(1.f, 0.48f, 0.52f, 1.f) : White(0.86f + 0.12f * hover);
    float cy = p.y + size.y * 0.5f;
    if (icon) Icon(dl, ImVec2(p.x + S(17), cy), S(13), Fade(danger ? text : White(0.5f + 0.35f * hover), a), icon);
    dl->AddText(Regular, S(14), ImVec2(p.x + S(34) + S(1.5f) * hover, TextTop(Regular, S(14), cy)), Fade(text, a), label);
    if (arrow) Icon(dl, ImVec2(p.x + size.x - S(14), cy), S(10), Fade(White(0.4f + 0.4f * hover), a), "\xEE\x9D\xAC");  // E76C chevron
}
}

bool BeginContextMenu(const char* id)
{
    PushMenuStyle();
    if (!ImGui::BeginPopupContextItem(id)) { PopMenuStyle(); return false; }
    MenuWindowBegin();
    return true;
}

bool BeginMenuPopup(const char* id)
{
    PushMenuStyle();
    if (!ImGui::BeginPopup(id)) { PopMenuStyle(); return false; }
    MenuWindowBegin();
    return true;
}

void EndMenu()
{
    MenuWindowEnd();
    ImGui::EndPopup();
    PopMenuStyle();
}

bool MenuItem(const char* label, const char* icon, bool danger)
{
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImVec2 size(RowWidth(label, 0), S(32));
    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(0, 0, 0, 0));
    ImGui::PushID(label);
    bool pressed = ImGui::Selectable("##item", false, 0, size);  // closes the menu (and parent menus) when clicked
    float hover = Anim(ImGui::GetItemID(), ImGui::IsItemHovered() ? 1.f : 0.f, 22.f);
    ImGui::PopID();
    ImGui::PopStyleColor(3);
    DrawRow(p, size, label, icon, danger, hover, false);
    return pressed;
}

bool BeginSubMenu(const char* label, const char* icon)
{
    static std::unordered_map<ImGuiID, float> hoverState;  // drawn before BeginMenu, so uses last frame's value
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImVec2 size(RowWidth(label, S(16)), S(32));
    ImGuiID key = ImGui::GetID(label);
    DrawRow(p, size, label, icon, false, hoverState[key], true);
    ImGui::Dummy(ImVec2(size.x, 0));  // reserve the row's width in the auto-sized menu
    ImGui::SetCursorScreenPos(p);

    // ImGui's BeginMenu does the hover-to-open / close logic; its own drawing is hidden.
    // Its row is one text line high, so the (invisible) label is set in a font size that makes it 32 px.
    float probe = ImGui::CalcTextSize("A").y / ImGui::GetFontSize();
    ImGui::PushFont(nullptr, size.y / probe);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(0, 0, 0, 0));
    bool open = ImGui::BeginMenu((std::string(" ##") + label).c_str());
    ImGui::PopStyleColor(4);
    ImGui::PopFont();
    if (open)
    {
        hoverState[key] = Anim(key, 1.f, 22.f);  // the row stays lit while its submenu is open
        MenuWindowBegin();
    }
    else hoverState[key] = Anim(key, ImGui::IsItemHovered() ? 1.f : 0.f, 22.f);
    return open;
}

void EndSubMenu()
{
    MenuWindowEnd();
    ImGui::EndMenu();
}

void MenuSeparator()
{
    ImVec2 p = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x;
    ImGui::Dummy(ImVec2(w, S(7)));
    ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x + S(10), p.y + S(3.5f)), ImVec2(p.x + w - S(10), p.y + S(3.5f)), Fade(White(0.08f), MenuAlpha()), S(1));
}
}  // namespace UI

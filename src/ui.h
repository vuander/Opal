#pragma once
#include "motion_blur.h"

#include <imgui.h>
#include <cstdint>
#include <string>

// Segoe Fluent Icons / Segoe MDL2 Assets code points (UTF-8)
#define ICON_PLAY        "\xEE\x9D\xA8"  // E768
#define ICON_PAUSE       "\xEE\x9D\xA9"  // E769
#define ICON_NEXT        "\xEE\xA2\x93"  // E893
#define ICON_PREV        "\xEE\xA2\x92"  // E892
#define ICON_SHUFFLE     "\xEE\xA2\xB1"  // E8B1
#define ICON_REPEAT_ALL  "\xEE\xA3\xAE"  // E8EE
#define ICON_REPEAT_ONE  "\xEE\xA3\xAD"  // E8ED
#define ICON_VOLUME      "\xEE\x9D\xA7"  // E767
#define ICON_MUTE        "\xEE\x9D\x8F"  // E74F
#define ICON_SETTINGS    "\xEE\x9C\x93"  // E713
#define ICON_SEARCH      "\xEE\x9C\xA1"  // E721
#define ICON_ADD         "\xEE\x9C\x90"  // E710
#define ICON_DELETE      "\xEE\x9D\x8D"  // E74D
#define ICON_CLOSE       "\xEE\xA2\xBB"  // E8BB
#define ICON_MINIMIZE    "\xEE\xA4\xA1"  // E921
#define ICON_MAXIMIZE    "\xEE\xA4\xA2"  // E922
#define ICON_RESTORE     "\xEE\xA4\xA3"  // E923
#define ICON_MUSIC       "\xEE\xA3\x96"  // E8D6
#define ICON_LIST        "\xEE\xA3\xBD"  // E8FD
#define ICON_LIBRARY     "\xEE\xA3\xB1"  // E8F1
#define ICON_FOLDER      "\xEE\xA2\xB7"  // E8B7
#define ICON_LINK        "\xEE\x9C\x9B"  // E71B
#define ICON_BACK        "\xEE\x9C\xAB"  // E72B
#define ICON_MORE        "\xEE\x9C\x92"  // E712
#define ICON_EDIT        "\xEE\x9C\x8F"  // E70F
#define ICON_DRAG        "\xEE\x9D\xAF"  // E76F (gripper)
#define ICON_OPEN        "\xEE\xA2\xA7"  // E8A7
#define ICON_KEYBOARD    "\xEE\x9D\xA5"  // E765
#define ICON_FILE        "\xEE\xA2\xA5"  // E8A5
#define ICON_MIC         "\xEE\x9C\xA0"  // E720 (lyrics)
#define ICON_HEART       "\xEE\x80\x86"  // E006
#define ICON_HEART_FILL  "\xEE\x80\x8B"  // E00B

namespace UI
{
extern ImFont* Regular;
extern ImFont* Semibold;
extern ImFont* Bold;
extern float Dpi;
inline float S(float v) { return v * Dpi; }

void LoadFonts();
void ApplyStyle(float dpi);

// colors
extern ImVec4 Accent;  // follows the album art
ImU32 Col(float r, float g, float b, float a);
ImU32 White(float a);
ImU32 AccentCol(float a = 1.f);

// Frame-rate independent easing towards target, keyed by id. Returns current value.
float Anim(ImGuiID id, float target, float speed = 14.f);
float Anim(const char* strId, float target, float speed = 14.f);

// widgets
bool IconButton(const char* id, const char* icon, float size, float iconSize, bool active = false, const char* tooltip = nullptr);
bool PlayButton(const char* id, bool playing, float size);
bool Pill(const char* label, bool selected, float height = 0.f);
// Segmented control with a sliding highlight. Returns the clicked index or -1.
int PillGroup(const char* id, const char* const* labels, const char* const* badges, int count, int selected, float height);
bool Button(const char* label, bool primary = false, float width = 0.f);
// Returns true on release (commit). While dragging, *frac follows the mouse and *active is true.
bool SeekBar(const char* id, float* frac, float width, bool* active, int64_t totalMs);
bool VolumeSlider(const char* id, float* v01, float width);
bool Toggle(const char* id, bool* v);
void Spinner(ImVec2 center, float radius, float thickness);

void TextEllipsis(ImFont* font, float size, const std::string& text, ImVec2 pos, float maxWidth, ImU32 col);
float TextWidth(ImFont* font, float size, const std::string& text);
void InitShadows();
// Real soft (gaussian) drop shadow, drawn with a 9-slice texture.
// rounding: the shape's corner radius, so the shadow doesn't stick out as a dark square around rounded corners
void Shadow(ImDrawList* dl, ImVec2 min, ImVec2 max, float blur, ImU32 col, ImVec2 offset = ImVec2(0, 0), float rounding = 0.f);
// Frosted glass card: soft shadow, translucent fill, top highlight, hairline border.
void Panel(ImDrawList* dl, ImVec2 min, ImVec2 max, float rounding, float strength = 1.f);
// Draw an icon centered on its real glyph bounds (not the font line box).
void Icon(ImDrawList* dl, ImVec2 center, float size, ImU32 col, const char* icon);
// Top y for text so its capital letters are visually centered on cy.
float TextTop(ImFont* font, float size, float cy);
void Cover(ImDrawList* dl, ImTextureID tex, ImVec2 min, ImVec2 max, float rounding, float alpha = 1.f);

// Smooth wheel scrolling: BeginChild(..., ImGuiWindowFlags_NoScrollWithMouse) then call this.
// While the list moves, it also adds a motion blur region (see MotionBlur).
void SmoothScroll(bool resetToTop = false);

// Motion blur regions collected during the frame (cleared by BeginFrame).
extern bool MotionBlurEnabled;
void AddMotionBlur(ImVec2 min, ImVec2 max, ImVec2 moved);
const std::vector<MotionBlur::Region>& MotionBlurRegions();

// Frosted glass: blur what's already drawn behind a floating panel (menus, dialogs, toasts).
// The draw list is where the panel is drawn: everything drawn before it gets blurred in that area.
struct Backdrop { ImDrawList* list; ImVec2 a, b; float rounding, amount; };
void AddBackdrop(ImVec2 a, ImVec2 b, float rounding, float amount, ImDrawList* list = nullptr);
const std::vector<Backdrop>& Backdrops();
void BeginFrame();

// Menus (right-click and "more" menus): rounded glass panel with a soft shadow, fade-in on open,
// animated hover rows with icons. Use instead of ImGui's BeginPopup / MenuItem / BeginMenu.
bool BeginContextMenu(const char* id);           // opens on right-click of the last item
bool BeginMenuPopup(const char* id);             // opened with ImGui::OpenPopup(id)
void EndMenu();
bool MenuItem(const char* label, const char* icon = nullptr, bool danger = false);
bool BeginSubMenu(const char* label, const char* icon = nullptr);
void EndSubMenu();
void MenuSeparator();
}

#pragma once
#include <vector>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11RenderTargetView;

// Directional motion blur for moving parts of the UI (e.g. a list while it scrolls).
// Frames with nothing moving are drawn straight to the back buffer: the effect costs nothing at rest.
namespace MotionBlur
{
    struct Region
    {
        float x0, y0, x1, y1;  // area in pixels (client coordinates)
        float dx, dy;          // blur vector in pixels (distance moved this frame)
    };
    struct Frost
    {
        float x0, y0, x1, y1;  // rounded rectangle in pixels
        float rounding;
        float amount;          // 0..1 (fades with the panel)
    };

    bool Init(ID3D11Device* device);
    void Shutdown();
    void OnResize();  // drop the offscreen texture; recreated on demand

    // Where to render the frame: an offscreen texture when regions are blurred, else the back buffer.
    ID3D11RenderTargetView* Target(ID3D11RenderTargetView* backBuffer, unsigned w, unsigned h, bool blurring);
    // Resolve the offscreen frame into the back buffer, blurring the regions. No-op if not blurring.
    void Resolve(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* backBuffer, unsigned w, unsigned h,
                 const std::vector<Region>& regions, const std::vector<Frost>& frost = {});
}

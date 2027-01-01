#pragma once

#include "ui/app_ui.h"

#include <cstdint>

namespace carplay {

// Draws AppUi's frame with GLES2 on top of whatever is in the framebuffer.
// All methods need the renderer's current GL context.
class UiCompositor {
public:
    explicit UiCompositor(AppUi& ui) : ui_(ui) {}

    bool init();
    // Returns true if any UI element (waiting page, dots, or settings drawer) was drawn.
    // `scale` shrinks the whole UI into a centred box of the window (see kRenderScale).
    bool draw(int win_w, int win_h, bool has_video, uint64_t now_ms, float scale = 1.0f);
    void destroy();

private:
    struct Texture {
        unsigned id = 0;
        int w = 0, h = 0;
    };
    void upload(Texture& t, const Canvas& c);
    void release(Texture& t);

    AppUi& ui_;
    unsigned tex_prog_ = 0, dot_prog_ = 0;
    int tex_u_rect_ = -1, tex_u_uv_ = -1, tex_u_tex_ = -1;
    int dot_u_rect_ = -1, dot_u_uv_ = -1, dot_u_color_ = -1, dot_u_radius_ = -1, dot_u_ring_ = -1, dot_u_stretch_ = -1;
    Texture page_, panel_, alert_;
};

} // namespace carplay

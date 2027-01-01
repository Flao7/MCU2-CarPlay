#pragma once

// Single source of truth for the CarPlay canvas, its view areas and the "display size" levels.
// Used by the AirPlay /info declaration, the video crop and the touch mapping.

namespace carplay {

// The canvas is what the phone encodes; the view areas below are where it draws inside it. How big
// the interface looks on the screen is decided by the declared physical width (kDisplaySizes), not
// by the canvas: the phone derives its icon/text scale from millimetres, so enlarging the canvas
// only enlarges those pixels one for one. Keep the canvas at the screen size.
constexpr int kCanvasWidth = 1920;
constexpr int kCanvasHeight = 1104; // multiple of 16 for H.264/HEVC; the lowest 4 lines are not shown

constexpr int kScreenWidth = 1920; // the touch screen's own width, not the canvas'
constexpr int kBottomBarY = 1100; // Tesla's bottom bar lies on top of a full screen window; the status bar is hidden then
constexpr int kCardHeight = 1040;

struct PixelSize {
    int w = 0;
    int h = 0;
};

enum ViewAreaIndex {
    kViewAreaCard = 0,       // Tesla card without top bar (1180x1040+740+60)
    kViewAreaMaximized = 1,  // full screen down to the bottom bar (1920x1100+0+0)
    kViewAreaCardTopbar = 2, // Fallback card if the 60px top bar is present (1180x980+740+120)
};

constexpr int kViewAreaCount = 3;
constexpr PixelSize kViewAreas[kViewAreaCount] = {
    {1180, kCardHeight},
    {kScreenWidth, kBottomBarY},
    {1180, 980},
};

constexpr PixelSize view_area_size(int index) {
    return kViewAreas[(index >= 0 && index < kViewAreaCount) ? index : 0];
}

constexpr int view_area_for_window(int w, int h) {
    return (w >= 1500) ? kViewAreaMaximized : ((h <= 1000) ? kViewAreaCardTopbar : kViewAreaCard);
}

// Where the phone keeps its dock. The values are the ones it takes as viewAreaStatusBarEdge.
enum class DockPosition {
    Auto = 0, // the phone chooses, by the shape of the picture
    Bottom = 1,
    Driver = 2, // the left, as we always declare a left hand drive car
};

// The part of a window that is ours to draw: a full screen window (1920x1200) goes on behind the bar.
constexpr int content_height(int w, int h) {
    return (w >= 1500 && h > kBottomBarY) ? kBottomBarY : h;
}

// Physical size declared for the whole canvas. The iPhone picks its icon/text scale from it:
// the larger the declared screen, the smaller everything is drawn.
struct PhysicalSizeMm {
    int w = 0;
    int h = 0;
};

// What the phone takes for a 1920 px wide picture (measured in cars). The limit applies to the whole
// canvas, not to the card: at 976 mm the controls came out larger than on the largest level.
// Raised above 800 so the top level can declare a denser picture; 976 mm is where the phone turns
// back, so stay below it.
constexpr int kMinCanvasMm = 200;
constexpr int kMaxCanvasMm = 1000;

// Heights keep the canvas' aspect ratio.
constexpr PhysicalSizeMm canvas_mm(int width) {
    return {width, (width * kCanvasHeight + kCanvasWidth / 2) / kCanvasWidth};
}

constexpr int kDisplaySizeLevels = 5;
constexpr int kDefaultDisplaySize = 3;
constexpr PhysicalSizeMm kDisplaySizes[kDisplaySizeLevels] = {
    canvas_mm(280), canvas_mm(330), canvas_mm(420), canvas_mm(570), canvas_mm(900),
};

constexpr bool display_sizes_valid() {
    for (int i = 0; i < kDisplaySizeLevels; ++i) {
        const int w = kDisplaySizes[i].w;
        if (w < kMinCanvasMm || w > kMaxCanvasMm || w % 10 != 0) return false;
        if (i > 0 && w <= kDisplaySizes[i - 1].w) return false;
    }
    return true;
}
static_assert(display_sizes_valid(), "levels must grow, in steps of 10 mm, within what the phone takes");

constexpr PhysicalSizeMm display_size_mm(int level) {
    return kDisplaySizes[(level >= 1 && level <= kDisplaySizeLevels) ? level - 1 : kDefaultDisplaySize - 1];
}

} // namespace carplay

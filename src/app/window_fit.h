#pragma once

#include <optional>

namespace poker {

// The smallest layout the table, console and sidebar fit in, unscaled.
inline constexpr int kMinLayoutWidth = 1180;
inline constexpr int kMinLayoutHeight = 760;

// A monitor's usable area (without the taskbar), in the units windows are sized in.
struct WorkArea {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
};

struct WindowFit {
    int width = 0;  // Of the client area
    int height = 0;
    int min_width = 0;  // Size limits for resizing by hand
    int min_height = 0;
    float scale = 1.0f;  // For fonts and layout
};

// The window for a layout of `width` x `height` (unscaled) on a monitor with this
// content scale. A window that would not fit in the work area, title bar and borders
// included, is cut to it; and if even the smallest layout would not fit at the
// monitor's scale, the scale comes down until it does, so the action buttons are never
// off the screen. Without a usable work area the size asked for is kept.
WindowFit fit_window(int width, int height, float content_scale, const std::optional<WorkArea>& work);

// Where to put a client area of `size` along one axis of a work area, centred, with the
// title bar (or 0 across) left room before it.
int centred(int work_start, int work_size, int size, int title_bar);

// Room left for the title bar and the borders, unscaled.
inline constexpr int kTitleBarRoom = 40;
inline constexpr int kBorderRoom = 16;

}  // namespace poker

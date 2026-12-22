#include "app/window_fit.h"

#include <algorithm>
#include <cmath>

namespace poker {
namespace {

int scaled(int value, float scale) { return static_cast<int>(std::floor(static_cast<float>(value) * scale)); }

}  // namespace

WindowFit fit_window(int width, int height, float content_scale, const std::optional<WorkArea>& work) {
    WindowFit fit;
    fit.scale = std::isfinite(content_scale) && content_scale > 0.0f ? content_scale : 1.0f;
    fit.width = scaled(width, fit.scale);
    fit.height = scaled(height, fit.scale);
    if (work) {
        // The window's frame follows the monitor's scale, not the reduced one.
        const int room_w = work->width - scaled(kBorderRoom, fit.scale);
        const int room_h = work->height - scaled(kTitleBarRoom, fit.scale) - scaled(kBorderRoom, fit.scale) / 2;
        if (room_w > 0 && room_h > 0) {
            fit.scale = std::min({fit.scale, static_cast<float>(room_w) / static_cast<float>(kMinLayoutWidth),
                                  static_cast<float>(room_h) / static_cast<float>(kMinLayoutHeight)});
            fit.width = std::min(scaled(width, fit.scale), room_w);
            fit.height = std::min(scaled(height, fit.scale), room_h);
        }
    }
    fit.min_width = std::min(scaled(kMinLayoutWidth, fit.scale), fit.width);
    fit.min_height = std::min(scaled(kMinLayoutHeight, fit.scale), fit.height);
    return fit;
}

int centred(int work_start, int work_size, int size, int title_bar) {
    return work_start + title_bar + std::max(0, (work_size - title_bar - size) / 2);
}

}  // namespace poker

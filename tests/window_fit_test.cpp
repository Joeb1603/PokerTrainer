#include <gtest/gtest.h>

#include "app/window_fit.h"

using namespace poker;

namespace {

// Everything fits, and the smallest layout still has room at the chosen scale.
void expect_fits(const WindowFit& fit, const WorkArea& work) {
    EXPECT_LE(fit.width, work.width);
    EXPECT_LT(fit.height, work.height);
    EXPECT_GE(static_cast<float>(fit.width) + 1.0f, static_cast<float>(kMinLayoutWidth) * fit.scale);
    EXPECT_GE(static_cast<float>(fit.height) + 1.0f, static_cast<float>(kMinLayoutHeight) * fit.scale);
    EXPECT_LE(fit.min_width, fit.width);
    EXPECT_LE(fit.min_height, fit.height);
}

}  // namespace

TEST(WindowFit, KeepsTheSizeAskedForWhenItFits) {
    const WindowFit fit = fit_window(1360, 860, 1.0f, WorkArea{0, 0, 1920, 1040});
    EXPECT_EQ(fit.width, 1360);
    EXPECT_EQ(fit.height, 860);
    EXPECT_EQ(fit.min_width, kMinLayoutWidth);
    EXPECT_EQ(fit.min_height, kMinLayoutHeight);
    EXPECT_FLOAT_EQ(fit.scale, 1.0f);

    // 4K at 150%: scaled up in full.
    const WindowFit large = fit_window(1360, 860, 1.5f, WorkArea{0, 0, 3840, 2088});
    EXPECT_EQ(large.width, 2040);
    EXPECT_EQ(large.height, 1290);
    EXPECT_FLOAT_EQ(large.scale, 1.5f);
}

TEST(WindowFit, FitsAFullHdScreenAtEveryWindowsScale) {
    // 1920x1080 at 125%, 150% and 175%, with a taskbar of 48 unscaled pixels.
    for (const float scale : {1.25f, 1.5f, 1.75f}) {
        const WorkArea work{0, 0, 1920, 1080 - static_cast<int>(48.0f * scale)};
        const WindowFit fit = fit_window(1360, 860, scale, work);
        SCOPED_TRACE(scale);
        expect_fits(fit, work);
        EXPECT_LE(fit.scale, scale);
        EXPECT_GT(fit.scale, 1.0f);  // Still larger than unscaled, as the player asked
    }
}

TEST(WindowFit, FitsASmallLaptop) {
    const WorkArea work{0, 0, 1366, 728};
    const WindowFit fit = fit_window(1360, 860, 1.0f, work);
    expect_fits(fit, work);
    EXPECT_LT(fit.scale, 1.0f);
}

TEST(WindowFit, CopesWithoutAMonitorOrAScale) {
    const WindowFit none = fit_window(1360, 860, 0.0f, std::nullopt);
    EXPECT_EQ(none.width, 1360);
    EXPECT_EQ(none.height, 860);
    EXPECT_FLOAT_EQ(none.scale, 1.0f);
    EXPECT_EQ(fit_window(1360, 860, 1.0f, WorkArea{}).width, 1360);  // An empty area says nothing
}

TEST(WindowFit, CentresBelowTheTitleBar) {
    EXPECT_EQ(centred(100, 1000, 600, 0), 300);
    EXPECT_EQ(centred(0, 1000, 600, 40), 220);
    EXPECT_EQ(centred(0, 500, 600, 40), 40);  // Too big: the title bar stays reachable
}

#pragma once

#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

#include <imgui.h>

#include "history_plot_color.hpp"
#include "history_plot_model.hpp"
#include "theme.hpp"

namespace divergencesplitter::ui {

struct PlotViewport {
    bool follow{true};
    bool reset{true};
    int seconds{};
    double anchor{};
    double x_min{};
    double x_max{};
    std::uint64_t revision{};
};

struct SharedPlotClick {
    bool clicked{};
    std::string_view path;
};

// Renderer-owned geometry cache. Keeping it here leaves HistoryPlotModel as a
// pure history projection while still allowing dense charts to be reused.
struct SharedPlotRenderCache {
    struct State;
    std::shared_ptr<State> state;
};

[[nodiscard]] ImVec4 shared_series_color(std::string_view path, const theme::ChartColors& palette,
    bool current = true);

SharedPlotClick draw_shared_chart(const char* id, const SharedHistoryChart& chart, double now,
    double seconds, ImVec2 size, const theme::ChartColors& palette, float scale,
    SharedPlotRenderCache* cache = nullptr);

// Small plots return true when clicked. Detailed plots allow pan/zoom and pause live time.
bool draw_history_plot(const char* id, const ConditionDiagnosticsNode& condition,
    const HistoryPlots& history, double now, double seconds, float height,
    const theme::ChartColors& palette, bool detail = false, bool state = false,
    PlotViewport* viewport = nullptr);
bool draw_detector_comparison(const std::vector<const ConditionDiagnosticsNode*>& conditions,
    const HistoryPlots& history, double now, double seconds, float height,
    const theme::ChartColors& palette, PlotViewport* viewport = nullptr);

} // namespace divergencesplitter::ui

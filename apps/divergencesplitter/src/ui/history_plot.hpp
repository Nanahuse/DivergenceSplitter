#pragma once

#include "history_plot_model.hpp"
#include "history_plot_renderer.hpp"

namespace divergencesplitter::ui {

// Compatibility overload for callers that used to hand the previous render
// mesh back through the chart. Geometry caching now belongs to the renderer.
[[nodiscard]] inline SharedHistoryChart prepare_shared_chart(
    const std::vector<SharedHistorySource>& sources, MonotonicTime sampled_at,
    std::chrono::seconds window, const std::vector<MonotonicTime>& timer_resets,
    SharedHistoryChart /*previous*/) {
    return prepare_shared_chart(sources, sampled_at, window, timer_resets);
}

} // namespace divergencesplitter::ui

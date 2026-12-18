#pragma once

#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "divergencesplitter/runtime/diagnostics.hpp"
#include "monitor_model.hpp"

namespace divergencesplitter::ui {

struct PlotSegment {
    int begin{};
    int count{};
};

struct HistoryHoldInterval {
    std::string path;
    double begin{};
    double end{};
    double value{};
    bool operator==(const HistoryHoldInterval&) const = default;
};

struct HistoryPlotData {
    std::vector<double> times;
    std::vector<double> values;
    std::vector<double> states;
    std::vector<PlotSegment> segments;
    std::vector<PlotSegment> state_segments;
    std::vector<HistoryHoldInterval> holds;
    std::vector<double> resets;
    std::vector<double> transitions;
    std::vector<double> errors;
};
using HistoryPlots = std::map<std::string, HistoryPlotData>;

enum class SharedMarkerKind { reset, error, transition, timer_reset };

struct SharedHistoryPoint {
    MonotonicTime time;
    float value{};
    bool operator==(const SharedHistoryPoint&) const = default;
};

struct SharedHistorySeries {
    std::string path;
    bool current{};
    double last_observation{};
    std::vector<std::vector<SharedHistoryPoint>> segments;
    std::vector<SharedHistoryPoint> states;
    bool operator==(const SharedHistorySeries&) const = default;
};

struct SharedHistoryMarker {
    MonotonicTime time;
    SharedMarkerKind kind{};
    bool operator==(const SharedHistoryMarker&) const = default;
};

struct SharedHistoryChart {
    double seconds{};
    std::vector<SharedHistorySeries> series;
    std::vector<SharedHistoryMarker> markers;
    MonotonicTime sampled_at{};
    // Changes for every projection so renderer caches never mix chart data.
    std::uint64_t revision{};
};

// Pure projection of one history snapshot into everything the plot renderer
// needs. Render caching and all ImGui/ImPlot types stay outside this model.
struct HistoryPlotModel {
    HistoryPlots plots;
    std::vector<HistoryHoldInterval> holds;
    SharedHistoryChart shared;
    SharedHistoryChart reset;
};

[[nodiscard]] HistoryPlots prepare_history(const EvaluationHistorySnapshot& history,
    const std::set<std::string>& hold_paths = {}, const HistoryPaths* paths = nullptr);

[[nodiscard]] SharedHistoryChart prepare_shared_chart(const std::vector<SharedHistorySource>& sources,
    MonotonicTime sampled_at, std::chrono::seconds window, const std::vector<MonotonicTime>& timer_resets);

[[nodiscard]] HistoryPlotModel build_history_plot_model(const EvaluationHistorySnapshot& history,
    const SharedHistoryGroups& groups, std::chrono::seconds window,
    const std::set<std::string>& hold_paths = {}, const HistoryPaths* paths = nullptr);

} // namespace divergencesplitter::ui

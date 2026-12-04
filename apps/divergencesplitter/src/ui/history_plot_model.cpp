#include "history_plot_model.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <utility>

namespace divergencesplitter::ui {
namespace {
constexpr float progress_limit = 1.25f;

std::uint64_t next_projection_revision() {
    static std::atomic<std::uint64_t> next{1};
    return next.fetch_add(1, std::memory_order_relaxed);
}

struct EnvelopePoint {
    SharedHistoryPoint point;
    std::size_t index{};
};

// Each bucket retains endpoints and extrema in sample order. A gap flushes
// the bucket and ends the polyline even when both sides land in one bucket.
class ProgressEnvelope {
public:
    ProgressEnvelope(SharedHistorySeries& series, bool stairs)
        : series_(series), stairs_(stairs) {}

    void add(SharedHistoryPoint point) {
        const auto bucket = history_preview_bucket(point.time);
        if (bucket != bucket_) flush();
        const EnvelopePoint sample{point, next_index_++};
        if (!has_bucket_) {
            extrema_.fill(sample);
            bucket_ = bucket;
            has_bucket_ = true;
        }
        extrema_[3] = sample;
        if (point.value < extrema_[1].point.value) extrema_[1] = sample;
        if (point.value >= extrema_[2].point.value) extrema_[2] = sample;
    }

    void finish_segment() {
        flush();
        segment_open_ = false;
    }

private:
    void flush() {
        if (!has_bucket_) return;
        if (!segment_open_) series_.segments.emplace_back();
        segment_open_ = true;
        auto& points = series_.segments.back();
        const auto emit = [&](const EnvelopePoint& sample) {
            const auto point = sample.point;
            if (!points.empty() && stairs_ && points.back().value != point.value)
                points.push_back({point.time, points.back().value});
            points.push_back(point);
        };
        const auto& first = extrema_.front();
        const auto& last = extrema_.back();
        const auto [earlier, later] = std::minmax(extrema_[1], extrema_[2],
            [](const auto& a, const auto& b) { return a.index < b.index; });
        emit(first);
        if (earlier.index > first.index && earlier.index < last.index) emit(earlier);
        if (later.index != earlier.index && later.index > first.index && later.index < last.index) emit(later);
        if (last.index != first.index) emit(last);
        has_bucket_ = false;
    }

    SharedHistorySeries& series_;
    bool stairs_;
    bool segment_open_{};
    bool has_bucket_{};
    std::int64_t bucket_{};
    std::size_t next_index_{};
    std::array<EnvelopePoint, 4> extrema_{};
};
} // namespace

HistoryPlots prepare_history(const EvaluationHistorySnapshot& history, const std::set<std::string>& hold_paths,
    const HistoryPaths* paths) {
    HistoryPlots result;
    for (const auto& condition : history.conditions) {
        if (paths && !paths->contains(condition.path)) continue;
        auto& plot = result[condition.path];
        const bool hold = hold_paths.contains(condition.path);
        const auto capacity = condition.samples.size() * (hold ? 2 : 1);
        plot.times.reserve(capacity);
        plot.values.reserve(capacity);
        plot.states.reserve(capacity);
        bool value_open = false, state_open = false;
        for (const auto& sample : condition.samples) {
            const double time = sample.time.nanoseconds / 1e9;
            if (sample.event == HistoryEvent::reset) plot.resets.push_back(time);
            if (sample.event == HistoryEvent::transition) plot.transitions.push_back(time);
            if (sample.event == HistoryEvent::error) plot.errors.push_back(time);
            if (hold && value_open && sample.value == 0.0 &&
                !plot.values.empty() && plot.values.back() > 0.0) {
                // Hold failure occurs at this observation, not gradually over the prior interval.
                plot.holds.push_back({condition.path, plot.times.back(), time, plot.values.back()});
                plot.times.push_back(time);
                plot.values.push_back(plot.values.back());
                plot.states.push_back(plot.states.back());
                ++plot.segments.back().count;
                if (state_open) ++plot.state_segments.back().count;
            }
            const int index = static_cast<int>(plot.times.size());
            plot.times.push_back(time);
            plot.values.push_back(sample.value.value_or(0));
            plot.states.push_back(sample.result.value_or(false) ? 1 : 0);
            if (sample.value && std::isfinite(*sample.value)) {
                if (!value_open) plot.segments.push_back({index, 0});
                ++plot.segments.back().count;
                value_open = true;
            } else value_open = false;
            if (sample.result) {
                if (!state_open) plot.state_segments.push_back({index, 0});
                ++plot.state_segments.back().count;
                state_open = true;
            } else state_open = false;
        }
    }
    return result;
}

SharedHistoryChart prepare_shared_chart(const std::vector<SharedHistorySource>& sources,
    MonotonicTime sampled_at, std::chrono::seconds window, const std::vector<MonotonicTime>& timer_resets) {
    SharedHistoryChart result;
    result.seconds = static_cast<double>(window.count());
    result.sampled_at = sampled_at;
    result.revision = next_projection_revision();
    if (window <= std::chrono::seconds::zero()) return result;
    const auto cutoff = sampled_at - window;
    const auto preview_start = history_preview_start(cutoff);
    const auto first_bucket = history_preview_bucket(cutoff);
    using MarkerBucket = std::array<std::optional<MonotonicTime>, 4>;
    std::vector<MarkerBucket> markers(history_preview_bucket(sampled_at) - first_bucket + 1);
    const auto marker = [&](MonotonicTime time, SharedMarkerKind kind) {
        if (time < cutoff) return;
        auto& first = markers[history_preview_bucket(time) - first_bucket][static_cast<std::size_t>(kind)];
        if (!first || time < *first) first = time;
    };
    for (const auto time : timer_resets)
        if (time >= cutoff && time <= sampled_at) marker(time, SharedMarkerKind::timer_reset);

    result.series.reserve(sources.size());
    for (const auto& source : sources) {
        const auto& node = *source.condition;
        const auto& history = *source.history;
        const double target = node.measurement.target.value_or(0);
        const bool numeric = std::isfinite(target) && target > 0 && node.type != "once";
        auto& line = result.series.emplace_back();
        line.path = node.path;
        line.current = source.current;
        line.last_observation = history.last_observation.value_or(sampled_at).nanoseconds / 1e9;
        ProgressEnvelope envelope{line, node.measurement.stairs};
        std::optional<double> previous_value;
        std::optional<bool> previous_state;
        std::optional<SharedHistoryPoint> state_end;
        const auto finish_state = [&] {
            if (state_end) line.states.push_back(*state_end);
            state_end.reset();
            previous_state.reset();
        };
        const auto& samples = history.preview_samples ? *history.preview_samples : history.samples;
        for (const auto& sample : samples) {
            if (sample.time < preview_start || sample.time > sampled_at) {
                envelope.finish_segment();
                previous_value.reset();
                finish_state();
                continue;
            }
            if (sample.event == HistoryEvent::reset) marker(sample.time, SharedMarkerKind::reset);
            if (sample.event == HistoryEvent::error) marker(sample.time, SharedMarkerKind::error);
            if (sample.event == HistoryEvent::transition ||
                (previous_state && sample.result && *previous_state != *sample.result))
                marker(sample.time, SharedMarkerKind::transition);

            const bool boundary = sample.event == HistoryEvent::gap ||
                sample.event == HistoryEvent::reset || sample.event == HistoryEvent::error;
            if (numeric && !boundary && sample.value && std::isfinite(*sample.value)) {
                if (node.type == "hold" && *sample.value == 0 && previous_value.value_or(0) > 0)
                    envelope.add({sample.time, static_cast<float>(std::clamp(*previous_value / target, 0.0, double(progress_limit)))});
                envelope.add({sample.time, static_cast<float>(std::clamp(*sample.value / target, 0.0, double(progress_limit)))});
                previous_value = sample.value;
            } else {
                envelope.finish_segment();
                previous_value.reset();
            }

            if (boundary || !sample.result) {
                finish_state();
            } else if (!numeric) {
                const SharedHistoryPoint point{sample.time, *sample.result ? 1.0f : 0.0f};
                if (previous_state != sample.result) {
                    finish_state();
                    line.states.push_back(point);
                } else {
                    state_end = point;
                }
            }
            if (!boundary) previous_state = sample.result;
        }
        envelope.finish_segment();
        finish_state();
    }
    for (const auto& bucket : markers)
        for (std::size_t i = 0; i < bucket.size(); ++i)
            if (bucket[i]) result.markers.push_back({*bucket[i], static_cast<SharedMarkerKind>(i)});
    std::stable_partition(result.series.begin(), result.series.end(), [](const auto& line) { return !line.current; });
    return result;
}

HistoryPlotModel build_history_plot_model(const EvaluationHistorySnapshot& history,
    const SharedHistoryGroups& groups, std::chrono::seconds window,
    const std::set<std::string>& hold_paths, const HistoryPaths* paths) {
    HistoryPlotModel model;
    model.plots = prepare_history(history, hold_paths, paths);
    for (const auto& entry : model.plots)
        model.holds.insert(model.holds.end(), entry.second.holds.begin(), entry.second.holds.end());
    model.shared = prepare_shared_chart(groups.normal, history.sampled_at, window, history.timer_resets);
    model.reset = prepare_shared_chart(groups.reset, history.sampled_at, window, history.timer_resets);
    return model;
}

} // namespace divergencesplitter::ui

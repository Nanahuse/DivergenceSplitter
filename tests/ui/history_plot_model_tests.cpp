#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <set>
#include <string>

#include "history_plot_color.hpp"
#include "history_plot_model.hpp"
#include "monitor_model.hpp"

using namespace divergencesplitter;
using namespace divergencesplitter::ui;

TEST(HistoryPlot, ModelProjectionRunsWithoutImGuiContext) {
    using namespace std::chrono_literals;
    EvaluationHistorySnapshot history;
    history.sampled_at = {10'000'000'000};
    history.timer_resets = {{9'000'000'000}};
    history.conditions.push_back({"hold", {
        {{1'000'000'000}, 1.0, ConditionStatus::true_value, HistoryEvent::sample, true},
        {{2'000'000'000}, 0.0, ConditionStatus::false_value, HistoryEvent::sample, false},
        {{3'000'000'000}, {}, ConditionStatus::skipped, HistoryEvent::gap, {}},
        {{4'000'000'000}, 0.5, ConditionStatus::true_value, HistoryEvent::sample, true},
    }});
    history.conditions.push_back({"score", {
        {{1'000'000'000}, 0.25, ConditionStatus::false_value, HistoryEvent::sample, false},
        {{2'000'000'000}, 0.9, ConditionStatus::true_value, HistoryEvent::transition, true},
    }});

    ConditionDiagnosticsNode score;
    score.path = "score";
    score.type = "detected";
    score.measurement.target = 0.5;
    SharedHistoryGroups groups;
    groups.normal.push_back({&score, &history.conditions[1], true});

    const auto model = build_history_plot_model(history, groups, 15s, {"hold"});
    const auto direct = prepare_history(history, {"hold"});
    ASSERT_EQ(model.plots.size(), 2);
    ASSERT_EQ(model.plots.at("hold").times, direct.at("hold").times);
    ASSERT_EQ(model.plots.at("hold").values, direct.at("hold").values);
    ASSERT_EQ(model.holds.size(), 1);
    EXPECT_EQ(model.holds.front().path, "hold");
    EXPECT_DOUBLE_EQ(model.holds.front().begin, 1);
    EXPECT_DOUBLE_EQ(model.holds.front().end, 2);
    EXPECT_DOUBLE_EQ(model.holds.front().value, 1);
    ASSERT_EQ(model.shared.series.size(), 1);
    EXPECT_EQ(model.shared.series.front().path, "score");
    EXPECT_EQ(model.shared.seconds, 15);
    ASSERT_FALSE(model.shared.markers.empty());
    EXPECT_NE(std::ranges::find(model.shared.markers, SharedMarkerKind::timer_reset,
                  &SharedHistoryMarker::kind), model.shared.markers.end());
    EXPECT_TRUE(model.reset.series.empty());
}

TEST(HistoryPlot, ModelSharedProjectionMatchesDirectPreparation) {
    using namespace std::chrono_literals;
    ConditionDiagnosticsNode node;
    node.path = "score";
    node.type = "detected";
    node.measurement.target = 1;
    ConditionHistory history;
    history.path = node.path;
    history.last_observation = {2'000'000'000};
    history.samples = {{{1'000'000'000}, 0.4}, {{2'000'000'000}, 0.8}};
    SharedHistoryGroups groups;
    groups.normal.push_back({&node, &history, true});
    EvaluationHistorySnapshot snapshot;
    snapshot.sampled_at = {2'000'000'000};
    snapshot.conditions.push_back(history);

    const auto model = build_history_plot_model(snapshot, groups, 15s);
    const auto direct = prepare_shared_chart(groups.normal, snapshot.sampled_at, 15s, {});
    EXPECT_EQ(model.shared.series, direct.series);
    EXPECT_EQ(model.shared.markers, direct.markers);
    EXPECT_EQ(model.shared.seconds, direct.seconds);
    EXPECT_EQ(model.shared.sampled_at, snapshot.sampled_at);
}

TEST(HistoryPlot, PureSeriesColorKeepsContrastWithoutImGuiContext) {
    const ChartColor background{0.08f, 0.09f, 0.1f, 1.0f};
    for (int i = 0; i < 64; ++i) {
        const auto path = "split.0.r0.cond.c" + std::to_string(i);
        const auto current = shared_series_chart_color(path, background, 0.45f, true);
        const auto past = shared_series_chart_color(path, background, 0.45f, false);
        EXPECT_GE(chart_color_contrast(current, background), 4.5f) << path;
        const ChartColor blended = mix_chart_color(background, past, past.alpha);
        EXPECT_GE(chart_color_contrast(blended, background), 3.2f) << path;
    }
}

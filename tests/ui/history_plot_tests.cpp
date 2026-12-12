#include <algorithm>
#include <limits>

#include <gtest/gtest.h>
#include <imgui.h>
#include <implot.h>

#include "history_plot_model.hpp"
#include "history_plot_renderer.hpp"
#include "monitor_row.hpp"
#include "scoped_imgui_context.hpp"

using namespace divergencesplitter;
using namespace divergencesplitter::ui;

TEST(HistoryPlot, NeverJoinsMeasurementsAcrossGapsErrorsOrResets) {
    EvaluationHistorySnapshot history;
    history.conditions.push_back({"condition", {
        {{0}, 0.0, ConditionStatus::false_value, HistoryEvent::sample, false},
        {{100}, 0.7, ConditionStatus::true_value, HistoryEvent::sample, true},
        {{200}, {}, ConditionStatus::skipped, HistoryEvent::gap, {}},
        {{300}, 0.5, ConditionStatus::true_value, HistoryEvent::sample, true},
        {{400}, {}, ConditionStatus::not_evaluated, HistoryEvent::reset, {}},
        {{400}, 0.0, ConditionStatus::false_value, HistoryEvent::sample, false},
        {{500}, {}, ConditionStatus::error, HistoryEvent::error, {}},
        {{600}, 0.2, ConditionStatus::false_value, HistoryEvent::sample, false},
    }});
    const auto plots = prepare_history(history);
    const auto& plot = plots.at("condition");
    ASSERT_EQ(plot.segments.size(), 4);
    EXPECT_EQ(plot.segments[0].count, 2);
    EXPECT_EQ(plot.segments[1].begin, 3);
    EXPECT_EQ(plot.segments[2].begin, 5);
    EXPECT_EQ(plot.segments[3].begin, 7);
    EXPECT_EQ(plot.values[0], 0);
    EXPECT_EQ(plot.resets.size(), 1);
    EXPECT_EQ(plot.errors.size(), 1);
}

TEST(HistoryPlot, RendersNumericStateStairsAndComparisonWithPinnedImPlot) {
    test::ScopedImGuiContext context{ImVec2(1024, 1000)};
    EvaluationHistorySnapshot history;
    history.conditions.push_back({"condition", {
        {{1'000'000'000}, 0.0, ConditionStatus::false_value, HistoryEvent::sample, false},
        {{2'000'000'000}, 1.0, ConditionStatus::true_value, HistoryEvent::transition, true},
        {{3'000'000'000}, {}, ConditionStatus::not_evaluated, HistoryEvent::reset, {}},
        {{4'000'000'000}, 0.0, ConditionStatus::skipped, HistoryEvent::sample, {}},
        {{4'500'000'000}, {}, ConditionStatus::error, HistoryEvent::error, {}},
    }});
    const auto plots = prepare_history(history);
    ConditionDiagnosticsNode node;
    node.path = "condition";
    node.type = "detected";
    node.measurement = {1.0, 0.5, "score", false};
    node.minimum_score = 0.5;
    for (const auto mode : {theme::Mode::dark, theme::Mode::light, theme::Mode::dark}) {
        theme::apply(mode, 1);
        ImGui::NewFrame();
        ImGui::SetNextWindowSize(ImVec2(1000, 980));
        ImGui::Begin("Monitor plots");
        theme::apply_plot(mode);
        const auto& palette = theme::chart_colors(mode);
        draw_history_plot("score", node, plots, 5, 15, 65, palette);
        node.measurement.stairs = true;
        draw_history_plot("count", node, plots, 5, 30, 180, palette, true);
        draw_history_plot("state", node, plots, 5, 60, 180, palette, true, true);
        draw_detector_comparison({&node}, plots, 5, 30, 180, palette);
        ImGui::End();
        ImGui::Render();
        ASSERT_NE(ImGui::GetDrawData(), nullptr);
        EXPECT_GT(ImGui::GetDrawData()->TotalVtxCount, 0);
        const auto& style = ImPlot::GetStyle();
        const auto packed = ImGui::ColorConvertFloat4ToU32;
        EXPECT_EQ(packed(style.Colors[ImPlotCol_FrameBg]), packed(palette.frame));
        EXPECT_EQ(packed(style.Colors[ImPlotCol_PlotBorder]), packed(palette.border));
        EXPECT_EQ(packed(style.Colors[ImPlotCol_LegendBg]), packed(palette.legend));
        EXPECT_EQ(packed(style.Colors[ImPlotCol_LegendBorder]), packed(palette.border));
        EXPECT_EQ(packed(style.Colors[ImPlotCol_LegendText]), packed(palette.text));
        EXPECT_EQ(packed(style.Colors[ImPlotCol_TitleText]), packed(palette.text));
        EXPECT_EQ(packed(style.Colors[ImPlotCol_Selection]), packed(palette.selection));
        const auto& draw_data = *ImGui::GetDrawData();
        for (const auto& role : {palette.background, palette.axis_text, palette.trace,
                                 palette.reset, palette.transition, palette.error}) {
            const auto ink = packed(role);
            bool visible = false;
            for (int i = 0; i < draw_data.CmdListsCount; ++i)
                visible |= std::ranges::any_of(draw_data.CmdLists[i]->VtxBuffer,
                    [ink](const auto& vertex) { return vertex.col == ink; });
            EXPECT_TRUE(visible) << ink;
        }
    }
}

TEST(HistoryPlot, HoldDropsVerticallyAtTheObservedTimeWithoutBridgingGaps) {
    EvaluationHistorySnapshot history;
    history.conditions.push_back({"hold", {
        {{1'000'000'000}, 0.4, ConditionStatus::false_value, HistoryEvent::sample, false},
        {{2'000'000'000}, 0.0, ConditionStatus::false_value, HistoryEvent::transition, false},
        {{3'000'000'000}, {}, ConditionStatus::skipped, HistoryEvent::gap, {}},
        {{4'000'000'000}, 0.0, ConditionStatus::false_value, HistoryEvent::sample, false}
    }});
    const auto plots = prepare_history(history, {"hold"});
    const auto& plot = plots.at("hold");
    EXPECT_EQ(plot.times, (std::vector<double>{1, 2, 2, 3, 4}));
    EXPECT_EQ(plot.values[1], 0.4);
    EXPECT_EQ(plot.values[2], 0.0);
    ASSERT_EQ(plot.segments.size(), 2);
    EXPECT_EQ(plot.segments[0].count, 3);
    EXPECT_EQ(plot.segments[1].begin, 4);
    EXPECT_EQ(history.conditions[0].samples.size(), 4); // Display geometry only.
}

namespace {
struct PlotFixture {
    test::ScopedImGuiContext context;
    HistoryPlots history;
    ConditionDiagnosticsNode node;
    PlotFixture() {
        node.path = "score";
        node.measurement = {0.5, 0.5, "score", false};
        node.minimum_score = 0.5;
    }
    void begin() {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(900, 700));
        ImGui::Begin("Interaction test", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove);
    }
    void end() { ImGui::End(); ImGui::Render(); }
};

std::size_t first_trace_vertex(const ImDrawData& data, ImU32 rgb) {
    for (int i = 0; i < data.CmdListsCount; ++i) {
        const auto& vertices = data.CmdLists[i]->VtxBuffer;
        int run = 0;
        std::size_t start = 0;
        for (int vertex = 0; vertex < vertices.Size; ++vertex) {
            if (((vertices[vertex].col ^ rgb) & ~IM_COL32_A_MASK) != 0) {
                run = 0;
                continue;
            }
            if (run == 0) start = static_cast<std::size_t>(vertex);
            if (++run == 8) return start;
        }
    }
    return std::numeric_limits<std::size_t>::max();
}

std::size_t count_vertices_with_color(const ImDrawData& data, ImU32 rgb) {
    std::size_t count = 0;
    for (int i = 0; i < data.CmdListsCount; ++i)
        for (const auto& vertex : data.CmdLists[i]->VtxBuffer)
            count += ((vertex.col ^ rgb) & ~IM_COL32_A_MASK) == 0;
    return count;
}

// Add exactly `count` vertices to a draw list. Rectangles contribute four
// vertices and triangles three, which together cover every remainder.
void add_seed_vertices(ImDrawList& draw, std::size_t count) {
    const auto triangles = static_cast<std::size_t>((count * 3) % 4);
    const auto rectangles = (count - triangles * 3) / 4;
    for (std::size_t i = 0; i < rectangles; ++i)
        draw.AddRectFilled(ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE);
    const auto flags = draw.Flags;
    draw.Flags &= ~ImDrawListFlags_AntiAliasedFill;
    for (std::size_t i = 0; i < triangles; ++i)
        draw.AddTriangleFilled(ImVec2(0, 0), ImVec2(1, 0), ImVec2(0, 1), IM_COL32_WHITE);
    draw.Flags = flags;
}
}

TEST(HistoryPlot, SmallConditionAndComparisonPlotsOpenOnClick) {
    for (bool comparison : {false, true}) {
        PlotFixture fixture;
        const auto draw = [&] {
            return comparison ? draw_detector_comparison({&fixture.node}, fixture.history, 60, 30, 240, theme::chart_colors(theme::Mode::dark))
                : draw_history_plot("small", fixture.node, fixture.history, 60, 30, 240, theme::chart_colors(theme::Mode::dark));
        };
        fixture.begin();
        EXPECT_FALSE(draw());
        const auto min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
        fixture.end();
        auto& io = ImGui::GetIO();
        io.AddMousePosEvent((min.x + max.x)/2, (min.y + max.y)/2);
        fixture.begin(); (void)draw(); fixture.end();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        fixture.begin();
        EXPECT_TRUE(draw());
        fixture.end();
    }
}

TEST(HistoryPlot, DetailAndComparisonZoomFreezeTimeAndKeepTheViewportUntilReset) {
    for (bool comparison : {false, true}) {
        PlotFixture fixture;
        PlotViewport view;
        const auto draw = [&](double now, int seconds) {
            if (comparison) draw_detector_comparison({&fixture.node}, fixture.history, now, seconds, 240, theme::chart_colors(theme::Mode::dark), &view);
            else draw_history_plot("detail", fixture.node, fixture.history, now, seconds, 240, theme::chart_colors(theme::Mode::dark), true, false, &view);
        };
        fixture.begin(); draw(60, 30);
        const auto min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
        fixture.end();
        EXPECT_NEAR(view.x_max - view.x_min, 30, 1e-6);
        auto& io = ImGui::GetIO();
        io.AddMousePosEvent((min.x + max.x)/2, (min.y + max.y)/2);
        fixture.begin(); draw(60, 30); fixture.end();
        io.AddMouseWheelEvent(0, 1);
        fixture.begin(); draw(61, 30); fixture.end();
        EXPECT_FALSE(view.follow);
        EXPECT_LT(view.x_max - view.x_min, 30);
        const double left = view.x_min, right = view.x_max, anchor = view.anchor;
        fixture.begin(); draw(100, 30); fixture.end();
        EXPECT_DOUBLE_EQ(view.x_min, left);
        EXPECT_DOUBLE_EQ(view.x_max, right);
        EXPECT_DOUBLE_EQ(view.anchor, anchor);
        fixture.begin(); draw(100, 15); fixture.end();
        EXPECT_TRUE(view.follow);
        EXPECT_NEAR(view.x_max - view.x_min, 15, 1e-6);
    }
}

TEST(HistoryPlot, SharedChartNormalizesSeparateSeriesAndPreservesBoundaries) {
    using namespace std::chrono_literals;
    const auto sample = [](int t, std::optional<double> value, HistoryEvent event = HistoryEvent::sample,
                           std::optional<bool> state = false) {
        return EvaluationSample{{t * 1'000'000'000LL}, value, ConditionStatus::false_value, event, state};
    };
    ConditionDiagnosticsNode hold;
    hold.path = "hold"; hold.type = "hold"; hold.measurement.target = 2;
    ConditionDiagnosticsNode score;
    score.path = "score"; score.type = "detected"; score.measurement.target = 0.5;
    ConditionDiagnosticsNode boolean;
    boolean.path = "zero"; boolean.type = "detected"; boolean.measurement.target = 0;
    const ConditionHistory h{"hold", {sample(1, 1), sample(2, 0, HistoryEvent::transition),
        sample(3, {}, HistoryEvent::gap, {}), sample(4, 2), sample(5, {}, HistoryEvent::reset, {}),
        sample(6, {}, HistoryEvent::error, {})}, MonotonicTime{6'000'000'000}};
    const ConditionHistory d{"score", {sample(1, 0.25), sample(2, 0.9)}, MonotonicTime{2'000'000'000}};
    const ConditionHistory z{"zero", {sample(1, 7, HistoryEvent::sample, false),
        sample(2, 8, HistoryEvent::sample, true)}, MonotonicTime{2'000'000'000}};
    const auto chart = prepare_shared_chart({{&hold, &h, false}, {&score, &d, true}, {&boolean, &z, true}},
                                           {6'000'000'000}, 15s, {{5'500'000'000}});
    ASSERT_EQ(chart.series.size(), 3);
    EXPECT_EQ(chart.series[0].path, "hold");
    ASSERT_EQ(chart.series[0].segments.size(), 2);
    const auto& drop = chart.series[0].segments[0];
    ASSERT_EQ(drop.size(), 3);
    EXPECT_FLOAT_EQ(drop[0].value, 0.5f);
    EXPECT_EQ(drop[1].time, drop[2].time);
    EXPECT_FLOAT_EQ(drop[2].value, 0);
    EXPECT_FLOAT_EQ(chart.series[0].segments[1][0].value, 1);
    EXPECT_EQ(chart.series[1].path, "score");
    EXPECT_FLOAT_EQ(chart.series[1].segments[0][0].value, 0.5f);
    EXPECT_FLOAT_EQ(chart.series[1].segments[0].back().value, 1.25f);
    EXPECT_EQ(d.samples.back().value, 0.9);
    EXPECT_TRUE(chart.series[2].segments.empty());
    ASSERT_EQ(chart.series[2].states.size(), 2);
    EXPECT_EQ(chart.series[2].states[0].value, 0);
    EXPECT_EQ(chart.series[2].states[1].value, 1);
    for (const auto kind : {SharedMarkerKind::reset, SharedMarkerKind::error,
                            SharedMarkerKind::transition, SharedMarkerKind::timer_reset})
        EXPECT_NE(std::ranges::find(chart.markers, kind, &SharedHistoryMarker::kind), chart.markers.end());
}

TEST(HistoryPlot, SharedRepresentativesStayFixedAcrossPollsAndSeriesCount) {
    using namespace std::chrono_literals;
    ConditionDiagnosticsNode score;
    score.type = "detected";
    score.path = "score";
    score.measurement.target = 1;
    ConditionHistory history;
    history.path = score.path;
    const MonotonicTime bucket_start{20'000'000'000};
    const auto record = [&](std::chrono::milliseconds offset, double value) {
        history.samples.push_back({bucket_start + offset, value, ConditionStatus::false_value, HistoryEvent::sample, false});
    };
    record(20ms, 0.4);
    record(65ms, 0.8);
    record(130ms, 0.6);
    record(210ms, 0.1);
    record(450ms, 0.5);
    history.samples.push_back({bucket_start + 470ms, {}, ConditionStatus::not_evaluated, HistoryEvent::reset, {}});
    const std::vector<SharedHistorySource> sources{{&score, &history, true}};
    const auto first = prepare_shared_chart(sources, bucket_start + 600ms, 15s, {});
    ASSERT_EQ(first.series.front().segments.size(), 1);
    const std::vector<SharedHistoryPoint> expected{{bucket_start + 20ms, 0.4f}, {bucket_start + 65ms, 0.8f},
        {bucket_start + 210ms, 0.1f}, {bucket_start + 450ms, 0.5f}};
    EXPECT_EQ(first.series.front().segments.front(), expected);
    const auto later = prepare_shared_chart(sources, bucket_start + 770ms, 15s, {});
    EXPECT_EQ(later.series.front().segments, first.series.front().segments);
    EXPECT_EQ(later.markers, first.markers);
    const auto at_left_edge = prepare_shared_chart(sources, bucket_start + 15s + 200ms, 15s, {});
    EXPECT_EQ(at_left_edge.series.front().segments, first.series.front().segments);

    auto crowded = sources;
    std::vector<ConditionDiagnosticsNode> peers(80, score);
    for (std::size_t i = 0; i < peers.size(); ++i) {
        peers[i].path = "peer." + std::to_string(i);
        crowded.push_back({&peers[i], &history, true});
    }
    const auto more = prepare_shared_chart(crowded, bucket_start + 770ms, 15s, {});
    EXPECT_EQ(more.series.front().segments, first.series.front().segments);
    EXPECT_EQ(more.markers, first.markers);

    record(810ms, 0.2);
    const auto appended = prepare_shared_chart(sources, bucket_start + 900ms, 15s, {});
    ASSERT_EQ(appended.series.front().segments.size(), 2);
    EXPECT_EQ(appended.series.front().segments.front(), expected);
    EXPECT_EQ(appended.series.front().segments.back().back(), (SharedHistoryPoint{bucket_start + 810ms, 0.2f}));
}

TEST(HistoryPlot, SharedWindowsUseTheSameAbsolutePointsAndKeepNthStepsVertical) {
    using namespace std::chrono_literals;
    ConditionDiagnosticsNode nth;
    nth.type = "nth";
    nth.path = "nth";
    nth.measurement = {{}, 10, "count", true};
    ConditionHistory history;
    history.path = nth.path;
    for (const auto [seconds, count] : {std::pair{10, 1.0}, {35, 3.0}, {50, 5.0}, {59, 6.0}})
        history.samples.push_back({MonotonicTime{} + std::chrono::seconds{seconds}, count,
            ConditionStatus::false_value, HistoryEvent::sample, false});
    const std::vector<SharedHistorySource> sources{{&nth, &history, true}};
    for (const auto [window, first] : {std::pair{15s, 50s}, {30s, 35s}, {60s, 10s}}) {
        const auto chart = prepare_shared_chart(sources, MonotonicTime{} + 60s, window, {});
        EXPECT_EQ(chart.seconds, window.count());
        const auto& points = chart.series.front().segments.front();
        ASSERT_GE(points.size(), 3);
        EXPECT_EQ(points.front().time, MonotonicTime{} + first);
        EXPECT_EQ(points[points.size() - 2].time, MonotonicTime{} + 59s);
        EXPECT_EQ(points.back().time, MonotonicTime{} + 59s);
        EXPECT_FLOAT_EQ(points[points.size() - 2].value, 0.5f);
        EXPECT_FLOAT_EQ(points.back().value, 0.6f);
    }
}

TEST(HistoryPlot, StatusIconsHaveDistinctShapesInBothThemesWithoutAddingHeight) {
    for (const auto mode : {theme::Mode::dark, theme::Mode::light}) {
        for (const float scale : {1.0f, 1.5f}) {
            PlotFixture fixture;
            ConditionDiagnosticsNode node;
            node.type = "detected";
            node.path = "condition";
            const auto draw = [&](const char* status) {
                node.status = status;
                fixture.begin();
                ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4 * scale, 2 * scale));
                std::vector<std::pair<float, float>> geometry;
                auto* draw_list = ImGui::GetWindowDrawList();
                const int first = draw_list->VtxBuffer.Size;
                const float top = ImGui::GetCursorScreenPos().y;
                draw_compact_condition_row(compact_condition_row(node), false, 0, {}, false,
                    theme::colors(mode), scale);
                for (int i = first; i < draw_list->VtxBuffer.Size; ++i) {
                    const auto& pos = draw_list->VtxBuffer[i].pos;
                    geometry.emplace_back(pos.x, pos.y);
                }
                EXPECT_LE(ImGui::GetCursorScreenPos().y - top, 28 * scale);
                ImGui::PopStyleVar();
                fixture.end();
                return geometry;
            };
            (void)draw("false"); // Stabilize the window before comparing geometry.
            (void)draw("false");
            std::vector<std::vector<std::pair<float, float>>> shapes;
            for (const auto* status : {"true", "false", "not_evaluated", "skipped", "error"}) {
                auto shape = draw(status);
                ASSERT_FALSE(shape.empty());
                for (const auto& previous : shapes) EXPECT_NE(shape, previous) << status;
                shapes.push_back(std::move(shape));
            }
        }
    }
}

TEST(HistoryPlot, ChartSeriesAndEventColorsContrastAgainstBothBackgrounds) {
    const auto luminance = [](ImVec4 color) {
        const auto linear = [](float channel) {
            return channel <= 0.04045f ? channel / 12.92f : std::pow((channel + 0.055f) / 1.055f, 2.4f);
        };
        return 0.2126f * linear(color.x) + 0.7152f * linear(color.y) + 0.0722f * linear(color.z);
    };
    for (const auto mode : {theme::Mode::dark, theme::Mode::light}) {
        const auto& palette = theme::chart_colors(mode);
        const auto contrast = [&](ImVec4 ink) {
            // Measure the actual 8-bit vertex color blended onto the chart.
            ink = ImGui::ColorConvertU32ToFloat4(ImGui::ColorConvertFloat4ToU32(ink));
            const float foreground = luminance({std::lerp(palette.background.x, ink.x, ink.w),
                std::lerp(palette.background.y, ink.y, ink.w), std::lerp(palette.background.z, ink.z, ink.w), 1});
            const float background = luminance(palette.background);
            return (std::max(foreground, background) + 0.05f) / (std::min(foreground, background) + 0.05f);
        };
        for (const auto& color : {palette.reset, palette.transition, palette.error, palette.target})
            EXPECT_GE(contrast(color), 3.0f);
        EXPECT_GE(contrast(palette.axis_text), 4.5f);
        for (int i = 0; i < 256; ++i) {
            const auto path = "split.0.r0.cond.c" + std::to_string(i);
            EXPECT_GE(contrast(shared_series_color(path, palette)), 4.4f) << path;
            EXPECT_GE(contrast(shared_series_color(path, palette, false)), 3.0f) << path;
        }
    }
}

TEST(HistoryPlot, SharedChartRecolorsTheSameSnapshotAcrossThemeSwitches) {
    PlotFixture fixture;
    SharedHistoryChart chart;
    SharedPlotRenderCache cache;
    chart.seconds = 30;
    chart.series = {{"past", false, 60, {{{{35'000'000'000}, 0.5f}, {{55'000'000'000}, 0.5f}}}, {}}};
    chart.markers = {{{45'000'000'000}, SharedMarkerKind::timer_reset},
        {{47'000'000'000}, SharedMarkerKind::transition}, {{49'000'000'000}, SharedMarkerKind::error}};
    const auto& dark = theme::chart_colors(theme::Mode::dark);
    const auto& light = theme::chart_colors(theme::Mode::light);
    auto lighter_history = light;
    lighter_history.history_alpha = 1.0f;
    const auto past_ink = [&](const auto& palette) {
        return ImGui::ColorConvertFloat4ToU32(shared_series_color("past", palette, false));
    };
    ASSERT_NE(past_ink(dark), past_ink(light));
    ASSERT_NE(past_ink(light), past_ink(lighter_history));
    const auto draw = [&](const theme::ChartColors& palette, const theme::ChartColors& previous) {
        fixture.begin();
        draw_shared_chart("shared", chart, 60, 30, {300, 168}, palette, 1, &cache);
        const auto& vertices = ImGui::GetWindowDrawList()->VtxBuffer;
        const auto contains = [&](ImU32 ink) {
            return std::ranges::any_of(vertices, [ink](const auto& vertex) { return vertex.col == ink; });
        };
        EXPECT_TRUE(contains(past_ink(palette)));
        if (past_ink(previous) != past_ink(palette)) EXPECT_FALSE(contains(past_ink(previous)));
        for (const auto& role : {palette.background, palette.border, palette.axis_text,
                                 palette.reset, palette.transition, palette.error})
            EXPECT_TRUE(contains(ImGui::ColorConvertFloat4ToU32(role)));
        fixture.end();
    };
    draw(dark, dark);
    draw(light, dark);
    draw(lighter_history, light);
    draw(dark, lighter_history);
}

TEST(HistoryPlot, SharedCacheInvalidatesAReplacementProjectionAtTheSameTimestamp) {
    using namespace std::chrono_literals;
    PlotFixture fixture;
    const auto& palette = theme::chart_colors(theme::Mode::dark);

    ConditionDiagnosticsNode original_node;
    original_node.path = "original";
    original_node.type = "detected";
    original_node.measurement.target = 1;
    ConditionHistory original_history;
    original_history.path = original_node.path;
    original_history.last_observation = {59'000'000'000};
    original_history.samples = {{{55'000'000'000}, 0.4}, {{59'000'000'000}, 0.8}};
    SharedHistoryChart chart = prepare_shared_chart({{&original_node, &original_history, true}},
        {60'000'000'000}, 30s, {});

    ConditionDiagnosticsNode replacement_node;
    replacement_node.path = "replacement";
    replacement_node.type = "detected";
    replacement_node.measurement.target = 1;
    ConditionHistory replacement_history;
    replacement_history.path = replacement_node.path;
    replacement_history.last_observation = {59'500'000'000};
    replacement_history.samples = {{{56'000'000'000}, 0.2}, {{59'500'000'000}, 0.9}};
    ConditionDiagnosticsNode state_node;
    state_node.path = "replacement.state";
    state_node.type = "detected";
    state_node.measurement.target = 0;
    ConditionHistory state_history;
    state_history.path = state_node.path;
    state_history.last_observation = {59'000'000'000};
    state_history.samples = {{{58'000'000'000}, {}, ConditionStatus::false_value, HistoryEvent::sample, false},
        {{59'000'000'000}, {}, ConditionStatus::false_value, HistoryEvent::sample, true}};
    const auto replacement = prepare_shared_chart(
        {{&replacement_node, &replacement_history, true}, {&state_node, &state_history, true}},
        {60'000'000'000}, 30s, {});

    ASSERT_EQ(replacement.series.size(), 2);
    ASSERT_NE(chart.revision, replacement.revision);
    SharedPlotRenderCache cache;
    const auto draw = [&](const SharedHistoryChart& chart) {
        fixture.begin();
        draw_shared_chart("shared", chart, 60, 30, {300, 120}, palette, 1, &cache);
        std::vector<ImU32> colors;
        for (const auto& vertex : ImGui::GetWindowDrawList()->VtxBuffer) colors.push_back(vertex.col);
        fixture.end();
        return colors;
    };
    const auto contains = [](const auto& colors, ImU32 ink) {
        return std::ranges::find(colors, ink) != colors.end();
    };
    const auto original_ink = ImGui::ColorConvertFloat4ToU32(shared_series_color("original", palette));
    const auto replacement_ink = ImGui::ColorConvertFloat4ToU32(shared_series_color("replacement", palette));
    const auto state_ink = ImGui::ColorConvertFloat4ToU32(shared_series_color("replacement.state", palette));
    ASSERT_NE(original_ink, replacement_ink);
    ASSERT_NE(replacement_ink, state_ink);

    const auto before = draw(chart);
    EXPECT_TRUE(contains(before, original_ink));
    EXPECT_FALSE(contains(before, replacement_ink));

    chart = replacement;
    const auto after = draw(chart);
    EXPECT_TRUE(contains(after, replacement_ink));
    EXPECT_FALSE(contains(after, original_ink));
    EXPECT_TRUE(contains(after, state_ink));
}

TEST(HistoryPlot, SharedTraceScrollsLeftAndIncludesNewMeasurements) {
    PlotFixture fixture;
    SharedHistoryChart chart;
    SharedPlotRenderCache cache;
    chart.seconds = 30;
    chart.series = {{"clocked", true, 60,
        {{{{40'000'000'000}, 0.3f}, {{45'000'000'000}, 0.3f}, {{50'000'000'000}, 0.3f}}}, {}}};
    const auto palette = theme::chart_colors(theme::Mode::dark);
    const auto ink = ImGui::ColorConvertFloat4ToU32(shared_series_color("clocked", palette));
    const auto draw = [&](double now) {
        fixture.begin();
        draw_shared_chart("shared", chart, now, 30, {300, 120}, palette, 1, &cache);
        std::vector<ImVec2> vertices;
        for (const auto& vertex : ImGui::GetWindowDrawList()->VtxBuffer)
            if (vertex.col == ink) vertices.push_back(vertex.pos);
        fixture.end();
        return vertices;
    };
    (void)draw(60);
    const auto first = draw(60);
    const auto next = draw(60.05);
    ASSERT_GE(first.size(), 3);
    ASSERT_EQ(first.size(), next.size());
    const auto displacement = first.front().x - next.front().x;
    const auto [left, right] = std::ranges::minmax_element(first, {}, &ImVec2::x);
    const auto ten_seconds = right->x - left->x;
    ASSERT_GT(ten_seconds, 0);
    EXPECT_NEAR(displacement, ten_seconds * 0.05 / 10.0, 0.01);
    for (std::size_t i = 0; i < first.size(); ++i) {
        EXPECT_NEAR(first[i].x - next[i].x, displacement, 0.001);
        EXPECT_NEAR(first[i].y, next[i].y, 0.001);
    }

    ConditionDiagnosticsNode node;
    node.path = "clocked";
    node.type = "detected";
    node.measurement.target = 1;
    ConditionHistory history;
    history.samples = {{{40'000'000'000}, 0.3}, {{45'000'000'000}, 0.3},
        {{50'000'000'000}, 0.3}, {{60'100'000'000}, 0.9}};
    chart = prepare_shared_chart({{&node, &history, true}}, {60'100'000'000},
        std::chrono::seconds{30}, {});
    const auto updated = draw(60.1);
    ASSERT_FALSE(updated.empty());
    const auto rightmost = [](const auto& vertices) {
        return std::ranges::max_element(vertices, {}, &ImVec2::x)->x;
    };
    EXPECT_GT(rightmost(updated), rightmost(next));
}

TEST(HistoryPlot, DenseChartSubmitsValidDrawCommands) {
    PlotFixture fixture;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
    SharedHistoryChart chart;
    SharedPlotRenderCache cache;
    chart.seconds = 30;
    for (int series = 0; series < 300; ++series) {
        auto& line = chart.series.emplace_back();
        line.path = "score." + std::to_string(series);
        line.current = true;
        line.last_observation = 59;
        auto& points = line.segments.emplace_back();
        for (int i = 0; i < 120; ++i)
            points.push_back({{32'000'000'000 + i * 200'000'000LL}, i % 2 ? 0.8f : 0.2f});
    }
    for (const double now : {60.0, 60.05}) {
        fixture.begin();
        draw_shared_chart("shared", chart, now, 30, {300, 120}, theme::chart_colors(theme::Mode::dark), 1, &cache);
        fixture.end();
        const auto* data = ImGui::GetDrawData();
        ASSERT_GT(data->TotalVtxCount, 65'536);
        ASSERT_GT(data->TotalIdxCount, 0);
        bool used_vertex_offset = false;
        for (int i = 0; i < data->CmdListsCount; ++i) {
            const auto& draw = *data->CmdLists[i];
            for (const auto& command : draw.CmdBuffer) {
                used_vertex_offset |= command.ElemCount > 0 && command.VtxOffset > 0;
                const auto index_count = static_cast<unsigned int>(draw.IdxBuffer.Size);
                ASSERT_LE(command.IdxOffset, index_count);
                ASSERT_LE(command.ElemCount, index_count - command.IdxOffset);
                const auto vertex_count = static_cast<unsigned int>(draw.VtxBuffer.Size);
                for (unsigned int index = 0; index < command.ElemCount; ++index) {
                    const auto vertex = command.VtxOffset + draw.IdxBuffer[command.IdxOffset + index];
                    ASSERT_LT(vertex, vertex_count);
                }
            }
        }
        EXPECT_TRUE(used_vertex_offset);
    }
}

TEST(HistoryPlot, CachedSharedChartSplitsPastSixteenBitIndexRange) {
    PlotFixture fixture;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
    SharedHistoryChart chart;
    SharedPlotRenderCache cache;
    chart.seconds = 30;
    const auto palette = theme::chart_colors(theme::Mode::dark);
    auto& line = chart.series.emplace_back();
    line.path = "dense";
    line.current = true;
    line.last_observation = 59;
    auto& points = line.segments.emplace_back();
    constexpr int sample_count = 70'000;
    points.reserve(sample_count);
    for (int i = 0; i < sample_count; ++i)
        points.push_back({{30'000'000'000LL + static_cast<long long>(i) * 400'000LL},
            i % 2 == 0 ? 0.2f : 0.8f});
    constexpr double now = 60;
    constexpr ImVec2 plot_size{300, 120};
    const auto trace_ink = ImGui::ColorConvertFloat4ToU32(shared_series_color("dense", palette, true));
    const auto trace_rgb = trace_ink & ~IM_COL32_A_MASK;

    for (int frame = 0; frame < 2; ++frame) {
        fixture.begin();
        ImGui::GetWindowDrawList()->Flags &= ~ImDrawListFlags_AntiAliasedLinesUseTex;
        const auto origin = ImGui::GetCursorScreenPos();
        draw_shared_chart("shared", chart, 60, 30, {300, 120},
            palette, 1, &cache);
        fixture.end();
        const auto* data = ImGui::GetDrawData();
        ASSERT_NE(data, nullptr);
        ASSERT_GT(data->TotalVtxCount, 65'535);
        ASSERT_GT(data->TotalIdxCount, 65'535);
        int nonempty_commands = 0;
        int trace_triangles = 0;
        int long_trace_triangles = 0;
        float trace_left = std::numeric_limits<float>::max();
        float trace_right = std::numeric_limits<float>::lowest();
        for (int i = 0; i < data->CmdListsCount; ++i) {
            const auto& draw = *data->CmdLists[i];
            for (const auto& command : draw.CmdBuffer) {
                if (command.ElemCount == 0) continue;
                ++nonempty_commands;
                const auto index_count = static_cast<unsigned int>(draw.IdxBuffer.Size);
                ASSERT_LE(command.IdxOffset, index_count);
                ASSERT_LE(command.ElemCount, index_count - command.IdxOffset);
                const auto vertex_count = static_cast<unsigned int>(draw.VtxBuffer.Size);
                std::uint64_t minimum_vertex = std::numeric_limits<std::uint64_t>::max();
                std::uint64_t maximum_vertex = 0;
                for (unsigned int index = 0; index < command.ElemCount; ++index) {
                    const auto vertex = static_cast<std::uint64_t>(command.VtxOffset) +
                        draw.IdxBuffer[command.IdxOffset + index];
                    ASSERT_LT(vertex, static_cast<std::uint64_t>(vertex_count));
                    minimum_vertex = std::min(minimum_vertex, vertex);
                    maximum_vertex = std::max(maximum_vertex, vertex);
                }
                EXPECT_LT(maximum_vertex - minimum_vertex + 1, 65'536);

                ASSERT_EQ(command.ElemCount % 3, 0);
                for (unsigned int index = 0; index + 2 < command.ElemCount; index += 3) {
                    const auto& a = draw.VtxBuffer[command.VtxOffset + draw.IdxBuffer[command.IdxOffset + index]];
                    const auto& b = draw.VtxBuffer[command.VtxOffset + draw.IdxBuffer[command.IdxOffset + index + 1]];
                    const auto& c = draw.VtxBuffer[command.VtxOffset + draw.IdxBuffer[command.IdxOffset + index + 2]];
                    if (((a.col ^ trace_rgb) & ~IM_COL32_A_MASK) != 0 ||
                        ((b.col ^ trace_rgb) & ~IM_COL32_A_MASK) != 0 ||
                        ((c.col ^ trace_rgb) & ~IM_COL32_A_MASK) != 0)
                        continue;
                    ++trace_triangles;
                    const auto left = std::min({a.pos.x, b.pos.x, c.pos.x});
                    const auto right = std::max({a.pos.x, b.pos.x, c.pos.x});
                    trace_left = std::min(trace_left, left);
                    trace_right = std::max(trace_right, right);
                    if (right - left > 8)
                        ++long_trace_triangles;
                }
            }
        }
        EXPECT_GE(nonempty_commands, 2);
        EXPECT_GT(trace_triangles, 0);
        EXPECT_EQ(long_trace_triangles, 0);
        const auto left = origin.x + 7.0f;
        const auto right = origin.x + plot_size.x - 7.0f;
        const auto pixels_per_second = (right - left) / chart.seconds;
        const auto expected_left = right + (30.0 - now) * pixels_per_second;
        const auto expected_right = right + ((30.0 + (sample_count - 1) * 0.0004) - now) * pixels_per_second;
        EXPECT_NEAR(trace_left, expected_left, 3.0f);
        EXPECT_NEAR(trace_right, expected_right, 3.0f);
    }
}

TEST(HistoryPlot, CachedSharedChartRecalculatesCapacityAfterNearFullRebase) {
    PlotFixture fixture;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
    const auto palette = theme::chart_colors(theme::Mode::dark);
    const auto trace_ink = ImGui::ColorConvertFloat4ToU32(shared_series_color("dense", palette, true));
    const auto trace_rgb = trace_ink & ~IM_COL32_A_MASK;
    const auto make_chart = [&](int sample_count) {
        SharedHistoryChart chart;
        chart.seconds = 30;
        auto& line = chart.series.emplace_back();
        line.path = "dense";
        line.current = true;
        line.last_observation = 59;
        auto& points = line.segments.emplace_back();
        points.reserve(sample_count);
        for (int i = 0; i < sample_count; ++i)
            points.push_back({{30'000'000'000LL + static_cast<long long>(i) * 400'000LL},
                i % 2 == 0 ? 0.2f : 0.8f});
        return chart;
    };

    auto calibration = make_chart(2);
    fixture.begin();
    ImGui::GetWindowDrawList()->Flags &= ~ImDrawListFlags_AntiAliasedLinesUseTex;
    draw_shared_chart("shared", calibration, 60, 30, {300, 120}, palette, 1);
    fixture.end();
    const auto* calibration_data = ImGui::GetDrawData();
    ASSERT_NE(calibration_data, nullptr);
    const auto chart_prefix = first_trace_vertex(*calibration_data, trace_rgb);
    ASSERT_NE(chart_prefix, std::numeric_limits<std::size_t>::max());
    ASSERT_LT(chart_prefix, 65'532u);

    constexpr int sample_count = 20'000;
    auto chart = make_chart(sample_count);
    SharedPlotRenderCache cache;
    const auto seed_vertices = (65'528u - chart_prefix) / 4 * 4;
    fixture.begin();
    auto* draw = ImGui::GetWindowDrawList();
    draw->Flags &= ~ImDrawListFlags_AntiAliasedLinesUseTex;
    for (std::size_t i = 0; i < seed_vertices / 4; ++i)
        draw->AddRectFilled(ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE);
    draw_shared_chart("shared", chart, 60, 30, {300, 120}, palette, 1, &cache);
    fixture.end();
    const auto* data = ImGui::GetDrawData();
    ASSERT_NE(data, nullptr);

    const auto trace_start = first_trace_vertex(*data, trace_rgb);
    ASSERT_NE(trace_start, std::numeric_limits<std::size_t>::max());
    EXPECT_GE(trace_start, 65'528u);
    EXPECT_LT(trace_start, 65'536u);
    const auto trace_vertices = count_vertices_with_color(*data, trace_rgb);
    EXPECT_LE(trace_vertices, static_cast<std::size_t>(sample_count) * 4 + 64);
}

TEST(HistoryPlot, SharedGraphClickSelectsAVisibleHistoricalTrace) {
    using namespace std::chrono_literals;
    PlotFixture fixture;
    SharedHistoryChart chart;
    chart.seconds = 30;
    chart.series = {{"past", false, 60, {{{{35'000'000'000}, 0.5f}, {{55'000'000'000}, 0.5f}}}, {}},
                    {"current", true, 60, {{{{35'000'000'000}, 1.2f}, {{55'000'000'000}, 1.2f}}}, {}}};
    const auto palette = theme::chart_colors(theme::Mode::dark);
    ImVec2 hit;
    const auto draw = [&] {
        fixture.begin();
        const auto origin = ImGui::GetCursorScreenPos();
        hit = {origin.x + 140, origin.y + 58};
        const auto result = draw_shared_chart("shared", chart, 60, 30, {300, 120}, palette, 1);
        fixture.end();
        return result;
    };
    EXPECT_FALSE(draw().clicked);
    ImGui::GetIO().AddMousePosEvent(hit.x, hit.y);
    (void)draw();
    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    const auto clicked = draw();
    EXPECT_TRUE(clicked.clicked);
    EXPECT_EQ(clicked.path, "past");
}

TEST(HistoryPlot, NoOffsetDrawListNeverReachesSixteenBitLimit) {
    PlotFixture fixture;
    ImGui::GetIO().BackendFlags &= ~ImGuiBackendFlags_RendererHasVtxOffset;
    const auto palette = theme::chart_colors(theme::Mode::dark);
    const auto trace_ink = ImGui::ColorConvertFloat4ToU32(shared_series_color("dense", palette, true));
    const auto trace_rgb = trace_ink & ~IM_COL32_A_MASK;
    constexpr std::size_t boundary = 65'528;
    constexpr std::size_t marker_boundary = 65'522;
    constexpr ImVec2 chart_size{300, 120};

    const auto make_chart = [&](int sample_count, bool transition) {
        SharedHistoryChart chart;
        chart.seconds = 30;
        auto& line = chart.series.emplace_back();
        line.path = "dense";
        line.current = true;
        line.last_observation = 60;
        auto& points = line.segments.emplace_back();
        for (int i = 0; i < sample_count; ++i)
            points.push_back({{30'000'000'000LL + static_cast<long long>(i) * 400'000LL},
                i % 2 == 0 ? 0.2f : 0.8f});
        if (transition) chart.markers.push_back({{45'000'000'000LL}, SharedMarkerKind::transition});
        return chart;
    };

    // Keep the axis labels below the window so only chart geometry and the
    // trace itself contribute vertices at the boundary.
    const auto begin = [&] {
        fixture.begin();
        auto* list = ImGui::GetWindowDrawList();
        list->Flags &= ~ImDrawListFlags_AntiAliasedLinesUseTex;
        ImGui::SetCursorPos(ImVec2(0, 690));
        return list;
    };

    // Warm up the window so Begin() decorations stay stable while measuring the
    // chart's own prefix relative to the draw list size after Begin().
    begin();
    const auto calibration_chart = make_chart(2, false);
    draw_shared_chart("shared", calibration_chart, 60, 30, chart_size, palette, 1);
    fixture.end();

    auto* list = begin();
    const auto calibration_start = static_cast<std::size_t>(list->VtxBuffer.Size);
    draw_shared_chart("shared", calibration_chart, 60, 30, chart_size, palette, 1);
    fixture.end();
    const auto* calibration = ImGui::GetDrawData();
    ASSERT_NE(calibration, nullptr);
    const auto trace_start = first_trace_vertex(*calibration, trace_rgb);
    ASSERT_NE(trace_start, std::numeric_limits<std::size_t>::max());
    ASSERT_GE(trace_start, calibration_start);
    const auto chart_prefix = trace_start - calibration_start;

    const auto render_at = [&](const SharedHistoryChart& chart, std::size_t trace_start,
                               SharedPlotRenderCache* cache, bool warm_cache) {
        if (cache && warm_cache) {
            begin();
            draw_shared_chart("shared", chart, 60, 30, chart_size, palette, 1, cache);
            fixture.end();
        }
        list = begin();
        const auto before_chart = static_cast<std::size_t>(list->VtxBuffer.Size);
        if (before_chart + chart_prefix > trace_start) {
            ADD_FAILURE() << "chart prefix exceeds requested trace start";
            return;
        }
        add_seed_vertices(*list, trace_start - before_chart - chart_prefix);
        EXPECT_EQ(static_cast<std::size_t>(list->VtxBuffer.Size), trace_start - chart_prefix);
        draw_shared_chart("shared", chart, 60, 30, chart_size, palette, 1, cache);
        fixture.end();
        const auto* data = ImGui::GetDrawData();
        if (!data) {
            ADD_FAILURE() << "missing draw data";
            return;
        }
        for (int i = 0; i < data->CmdListsCount; ++i)
            EXPECT_LT(static_cast<unsigned>(data->CmdLists[i]->_VtxCurrentIdx), 65'536u);
    };

    const auto dense = make_chart(2, false);
    for (const bool cached : {false, true}) {
        SharedPlotRenderCache cache;
        render_at(dense, boundary, &cache, cached);
    }

    // A singleton trace submits a filled circle outside add_trace_polyline's
    // point budget, so it needs its own no-offset capacity check.
    const auto singleton = make_chart(1, false);
    for (const bool cached : {false, true}) {
        SharedPlotRenderCache cache;
        render_at(singleton, boundary, &cache, cached);
    }

    // Markers are submitted after both fresh polylines and cached meshes.
    const auto marked = make_chart(2, true);
    for (const bool cached : {false, true}) {
        SharedPlotRenderCache cache;
        render_at(marked, marker_boundary, &cache, cached);
    }
}

TEST(HistoryPlot, CapacityLimitedFreshTraceIsNotReplayedFromEmptyCache) {
    PlotFixture fixture;
    ImGui::GetIO().BackendFlags &= ~ImGuiBackendFlags_RendererHasVtxOffset;
    SharedHistoryChart chart;
    chart.seconds = 30;
    auto& line = chart.series.emplace_back();
    line.path = "dense";
    line.current = true;
    line.last_observation = 60;
    auto& points = line.segments.emplace_back();
    for (int i = 0; i < 8; ++i)
        points.push_back({{30'000'000'000LL + static_cast<long long>(i) * 400'000LL},
            i % 2 == 0 ? 0.2f : 0.8f});
    const auto palette = theme::chart_colors(theme::Mode::dark);
    const auto trace_ink = ImGui::ColorConvertFloat4ToU32(shared_series_color("dense", palette, true));
    const auto trace_rgb = trace_ink & ~IM_COL32_A_MASK;
    constexpr std::size_t boundary = 65'528;
    constexpr ImVec2 chart_size{300, 120};

    const auto begin = [&] {
        fixture.begin();
        auto* list = ImGui::GetWindowDrawList();
        list->Flags &= ~ImDrawListFlags_AntiAliasedLinesUseTex;
        ImGui::SetCursorPos(ImVec2(0, 690));
        return list;
    };

    begin();
    draw_shared_chart("shared", chart, 60, 30, chart_size, palette, 1);
    fixture.end();

    auto* list = begin();
    const auto calibration_start = static_cast<std::size_t>(list->VtxBuffer.Size);
    draw_shared_chart("shared", chart, 60, 30, chart_size, palette, 1);
    fixture.end();
    const auto* calibration = ImGui::GetDrawData();
    ASSERT_NE(calibration, nullptr);
    const auto trace_start = first_trace_vertex(*calibration, trace_rgb);
    ASSERT_NE(trace_start, std::numeric_limits<std::size_t>::max());
    ASSERT_GE(trace_start, calibration_start);
    const auto chart_prefix = trace_start - calibration_start;
    const auto full_trace_vertices = count_vertices_with_color(*calibration, trace_rgb);
    ASSERT_GT(full_trace_vertices, 0u);

    SharedPlotRenderCache cache;
    list = begin();
    const auto before_chart = static_cast<std::size_t>(list->VtxBuffer.Size);
    ASSERT_LE(before_chart + chart_prefix, boundary);
    add_seed_vertices(*list, boundary - before_chart - chart_prefix);
    draw_shared_chart("shared", chart, 60, 30, chart_size, palette, 1, &cache);
    fixture.end();
    const auto* constrained = ImGui::GetDrawData();
    ASSERT_NE(constrained, nullptr);
    EXPECT_EQ(count_vertices_with_color(*constrained, trace_rgb), 0u);
    for (int i = 0; i < constrained->CmdListsCount; ++i)
        EXPECT_LT(static_cast<unsigned>(constrained->CmdLists[i]->_VtxCurrentIdx), 65'536u);

    begin();
    draw_shared_chart("shared", chart, 60, 30, chart_size, palette, 1, &cache);
    fixture.end();
    const auto* recovered = ImGui::GetDrawData();
    ASSERT_NE(recovered, nullptr);
    EXPECT_EQ(count_vertices_with_color(*recovered, trace_rgb), full_trace_vertices);
}

TEST(HistoryPlot, CapacityLimitedWarmTraceFallsBackToLiveDrawing) {
    PlotFixture fixture;
    ImGui::GetIO().BackendFlags &= ~ImGuiBackendFlags_RendererHasVtxOffset;
    SharedHistoryChart chart;
    chart.seconds = 30;
    auto& line = chart.series.emplace_back();
    line.path = "dense";
    line.current = true;
    line.last_observation = 60;
    auto& points = line.segments.emplace_back();
    for (int i = 0; i < 8; ++i)
        points.push_back({{30'000'000'000LL + static_cast<long long>(i) * 400'000LL},
            i % 2 == 0 ? 0.2f : 0.8f});
    const auto palette = theme::chart_colors(theme::Mode::dark);
    const auto trace_ink = ImGui::ColorConvertFloat4ToU32(shared_series_color("dense", palette, true));
    const auto trace_rgb = trace_ink & ~IM_COL32_A_MASK;
    constexpr ImVec2 chart_size{300, 120};

    const auto begin = [&] {
        fixture.begin();
        auto* list = ImGui::GetWindowDrawList();
        list->Flags &= ~ImDrawListFlags_AntiAliasedLinesUseTex;
        ImGui::SetCursorPos(ImVec2(0, 690));
        return list;
    };

    begin();
    draw_shared_chart("shared", chart, 60, 30, chart_size, palette, 1);
    fixture.end();

    auto* list = begin();
    const auto calibration_start = static_cast<std::size_t>(list->VtxBuffer.Size);
    draw_shared_chart("shared", chart, 60, 30, chart_size, palette, 1);
    fixture.end();
    const auto* calibration = ImGui::GetDrawData();
    ASSERT_NE(calibration, nullptr);
    const auto trace_start = first_trace_vertex(*calibration, trace_rgb);
    ASSERT_NE(trace_start, std::numeric_limits<std::size_t>::max());
    ASSERT_GE(trace_start, calibration_start);
    const auto chart_prefix = trace_start - calibration_start;
    const auto full_trace_vertices = count_vertices_with_color(*calibration, trace_rgb);
    ASSERT_EQ(full_trace_vertices, std::size_t{32});

    // Warm and replay the mesh once at full capacity.
    SharedPlotRenderCache cache;
    for (int frame = 0; frame < 2; ++frame) {
        begin();
        draw_shared_chart("shared", chart, 60, 30, chart_size, palette, 1, &cache);
        fixture.end();
        const auto* data = ImGui::GetDrawData();
        ASSERT_NE(data, nullptr);
        EXPECT_EQ(count_vertices_with_color(*data, trace_rgb), full_trace_vertices);
    }

    // Leave room for only 16 trace vertices. The warm mesh cannot be replayed,
    // so the frame must fall back to guarded live drawing instead of vanishing.
    constexpr std::size_t trace_limit = 16;
    constexpr std::size_t boundary = 65'535 - trace_limit;
    list = begin();
    const auto before_chart = static_cast<std::size_t>(list->VtxBuffer.Size);
    ASSERT_LE(before_chart + chart_prefix, boundary);
    add_seed_vertices(*list, boundary - before_chart - chart_prefix);
    draw_shared_chart("shared", chart, 60, 30, chart_size, palette, 1, &cache);
    fixture.end();
    const auto* constrained = ImGui::GetDrawData();
    ASSERT_NE(constrained, nullptr);
    EXPECT_EQ(count_vertices_with_color(*constrained, trace_rgb), trace_limit);
    for (int i = 0; i < constrained->CmdListsCount; ++i)
        EXPECT_LT(static_cast<unsigned>(constrained->CmdLists[i]->_VtxCurrentIdx), 65'536u);

    // The truncated capture stays invalid, so the next frame warms a complete
    // mesh at full capacity and recovers the full trace.
    begin();
    draw_shared_chart("shared", chart, 60, 30, chart_size, palette, 1, &cache);
    fixture.end();
    const auto* recovered = ImGui::GetDrawData();
    ASSERT_NE(recovered, nullptr);
    EXPECT_EQ(count_vertices_with_color(*recovered, trace_rgb), full_trace_vertices);
}

TEST(HistoryPlot, ShortBentTraceStaysOneStrokeNearSpanBoundaryAndOnReplay) {
    PlotFixture fixture;
    ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
    const auto palette = theme::chart_colors(theme::Mode::dark);
    const auto trace_ink = ImGui::ColorConvertFloat4ToU32(shared_series_color("bent", palette, true));
    const auto trace_rgb = trace_ink & ~IM_COL32_A_MASK;
    constexpr ImVec2 chart_size{300, 120};
    constexpr double now = 60;
    constexpr double seconds = 30;

    const auto make_chart = [&](int trailing_points) {
        SharedHistoryChart chart;
        chart.seconds = seconds;
        auto& line = chart.series.emplace_back();
        line.path = "bent";
        line.current = true;
        line.last_observation = now;
        auto& points = line.segments.emplace_back();
        // Right-angle bend: horizontal, then vertical.
        points.push_back({{50'000'000'000LL}, 0.2f});
        points.push_back({{52'000'000'000LL}, 0.2f});
        points.push_back({{52'000'000'000LL}, 0.8f});
        for (int i = 0; i < trailing_points; ++i)
            points.push_back({{52'000'000'000LL + (i + 1) * 400'000LL}, 0.8f});
        return chart;
    };

    const auto begin = [&] {
        fixture.begin();
        auto* list = ImGui::GetWindowDrawList();
        // Match the Direct3D 11 backend: textured antialiased lines.
        list->Flags |= ImDrawListFlags_AntiAliasedLines | ImDrawListFlags_AntiAliasedLinesUseTex;
        ImGui::SetCursorPos(ImVec2(0, 690));
        return list;
    };

    const auto trace_vertices = [&](const ImDrawData& data) {
        std::vector<ImDrawVert> result;
        for (int i = 0; i < data.CmdListsCount; ++i)
            for (const auto& vertex : data.CmdLists[i]->VtxBuffer)
                if (((vertex.col ^ trace_rgb) & ~IM_COL32_A_MASK) == 0)
                    result.push_back(vertex);
        return result;
    };

    // Locate the chart geometry preceding the trace. Four textured-AA points
    // produce the eight-vertex run that first_trace_vertex expects.
    const auto calibration = make_chart(1);
    begin();
    const auto calibration_start = static_cast<std::size_t>(ImGui::GetWindowDrawList()->VtxBuffer.Size);
    draw_shared_chart("shared", calibration, now, seconds, chart_size, palette, 1);
    fixture.end();
    const auto* calibration_data = ImGui::GetDrawData();
    ASSERT_NE(calibration_data, nullptr);
    const auto calibration_trace = first_trace_vertex(*calibration_data, trace_rgb);
    ASSERT_NE(calibration_trace, std::numeric_limits<std::size_t>::max());
    ASSERT_GE(calibration_trace, calibration_start);
    const auto chart_prefix = calibration_trace - calibration_start;

    const auto chart = make_chart(0);
    // Leave nine slots in the current ImDrawIdx span. The complete three-point
    // stroke needs six vertices, so it must not be split into two strokes.
    constexpr std::size_t trace_current = 65'526;

    const auto draw_at = [&](std::size_t requested_current, SharedPlotRenderCache* cache) -> const ImDrawData* {
        auto* list = begin();
        const auto before_chart = static_cast<std::size_t>(list->VtxBuffer.Size);
        if (requested_current != 0) {
            if (requested_current < chart_prefix + before_chart) {
                ADD_FAILURE() << "chart prefix exceeds requested trace start";
                return nullptr;
            }
            add_seed_vertices(*list, requested_current - chart_prefix - before_chart);
            EXPECT_EQ(static_cast<std::size_t>(list->VtxBuffer.Size) + chart_prefix, requested_current);
            EXPECT_LT(static_cast<unsigned>(list->_VtxCurrentIdx), 65'536u);
        }
        draw_shared_chart("shared", chart, now, seconds, chart_size, palette, 1, cache);
        fixture.end();
        const auto* data = ImGui::GetDrawData();
        if (!data) ADD_FAILURE() << "missing draw data";
        return data;
    };

    const auto expect_same_geometry = [](const std::vector<ImDrawVert>& expected,
                                          const std::vector<ImDrawVert>& actual) {
        ASSERT_EQ(actual.size(), expected.size());
        for (std::size_t i = 0; i < expected.size(); ++i) {
            EXPECT_FLOAT_EQ(actual[i].pos.x, expected[i].pos.x);
            EXPECT_FLOAT_EQ(actual[i].pos.y, expected[i].pos.y);
            EXPECT_FLOAT_EQ(actual[i].uv.x, expected[i].uv.x);
            EXPECT_FLOAT_EQ(actual[i].uv.y, expected[i].uv.y);
            EXPECT_EQ(actual[i].col, expected[i].col);
        }
    };

    const auto* ordinary_data = draw_at(0, nullptr);
    ASSERT_NE(ordinary_data, nullptr);
    const auto ordinary = trace_vertices(*ordinary_data);
    ASSERT_EQ(ordinary.size(), std::size_t{6});

    const auto* boundary_data = draw_at(trace_current, nullptr);
    ASSERT_NE(boundary_data, nullptr);
    expect_same_geometry(ordinary, trace_vertices(*boundary_data));
    for (int i = 0; i < boundary_data->CmdListsCount; ++i)
        EXPECT_LT(static_cast<unsigned>(boundary_data->CmdLists[i]->_VtxCurrentIdx), 65'536u);

    // Warm the cache with the trace at the boundary, then replay it at ordinary
    // capacity. The old code captured two butt-ended strokes and replayed them.
    SharedPlotRenderCache cache;
    const auto* warm_data = draw_at(trace_current, &cache);
    ASSERT_NE(warm_data, nullptr);
    expect_same_geometry(ordinary, trace_vertices(*warm_data));

    const auto* replay_data = draw_at(0, &cache);
    ASSERT_NE(replay_data, nullptr);
    expect_same_geometry(ordinary, trace_vertices(*replay_data));
}

TEST(HistoryPlot, NoOffsetHighDpiRoundedBorderFitsSixteenBitIndexLimit) {
    PlotFixture fixture;
    ImGui::GetIO().BackendFlags &= ~ImGuiBackendFlags_RendererHasVtxOffset;
    SharedHistoryChart chart;
    chart.seconds = 30;
    auto& line = chart.series.emplace_back();
    line.path = "dense";
    line.current = true;
    line.last_observation = 60;
    auto& points = line.segments.emplace_back();
    points.push_back({{30'000'000'000LL}, 0.2f});
    points.push_back({{30'400'000'000LL}, 0.8f});
    const auto palette = theme::chart_colors(theme::Mode::dark);
    constexpr ImVec2 chart_size{400, 200};
    constexpr float scale = 4.0f;

    const auto begin = [&] {
        fixture.begin();
        auto* list = ImGui::GetWindowDrawList();
        list->Flags &= ~ImDrawListFlags_AntiAliasedLinesUseTex;
        ImGui::SetCursorPos(ImVec2(0, 560));
        return list;
    };

    // Sweep the chart start across the range where its background fill leaves
    // the rounded border within 64..83 vertices of the 16-bit limit. The old
    // fixed 64-vertex budget admitted the stroke and overflowed the index range.
    for (std::size_t chart_start = 65'360; chart_start <= 65'460; ++chart_start) {
        auto* list = begin();
        EXPECT_NE(list->Flags & ImDrawListFlags_AntiAliasedLines, 0);
        EXPECT_EQ(list->Flags & ImDrawListFlags_AntiAliasedLinesUseTex, 0);
        const auto before_chart = static_cast<std::size_t>(list->VtxBuffer.Size);
        ASSERT_LE(before_chart, chart_start);
        add_seed_vertices(*list, chart_start - before_chart);
        ASSERT_EQ(static_cast<std::size_t>(list->VtxBuffer.Size), chart_start);
        draw_shared_chart("shared", chart, 60, 30, chart_size, palette, scale);
        fixture.end();
        const auto* data = ImGui::GetDrawData();
        ASSERT_NE(data, nullptr);
        for (int i = 0; i < data->CmdListsCount; ++i)
            EXPECT_LT(static_cast<unsigned>(data->CmdLists[i]->_VtxCurrentIdx), 65'536u);
    }
}

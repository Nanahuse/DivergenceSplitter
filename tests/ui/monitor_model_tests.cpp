#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <memory>
#include <string>

#include "history_plot_model.hpp"
#include "monitor_model.hpp"

using namespace divergencesplitter;
using namespace divergencesplitter::ui;

TEST(MonitorModel, GraphTreeRetainsSkippedThenChildrenAndInactiveSequenceRules) {
    InstanceDiagnosticsSnapshot instance;
    instance.scenario.emplace();
    instance.scenario->snapshot = LiveSplitSnapshot{1, 1, 1, TimerPhase::running, 0, 1};
    RuleDiagnosticsNode sequence;
    sequence.path = "split.0.r0";
    sequence.active_rule_index = 1;
    for (std::size_t i = 0; i < 2; ++i) {
        RuleDiagnosticsNode rule;
        rule.path = sequence.path + ".s" + std::to_string(i);
        rule.condition.type = "then";
        rule.condition.children.resize(2);
        rule.condition.children[0].type = "detected";
        rule.condition.children[0].status = "skipped";
        rule.condition.children[1].type = "elapsed";
        rule.condition.children[1].status = "false";
        sequence.sequence_rules.push_back(rule);
    }
    instance.scenario->splits.push_back({"split.0", 0, true, {sequence}});
    const auto model = card_model(instance);
    ASSERT_EQ(model.rule_groups.size(), 1);
    const auto& rules = model.rule_groups[0].rules[0].sequence_rules;
    ASSERT_EQ(rules.size(), 2);
    ASSERT_EQ(rules[0].condition.children.size(), 2);
    EXPECT_EQ(rules[0].condition.children[0].status, "skipped");
}

TEST(MonitorModel, EvaluationRatesAreIndependentAndResetOnNewHistoryIdentity) {
    MonitorEvaluationRate first, second;
    first.update(1, 0, 0);
    second.update(2, 0, 0);
    first.update(1, 30, 0.5);
    second.update(2, 10, 0.5);
    EXPECT_DOUBLE_EQ(first.fps(), 60);
    EXPECT_DOUBLE_EQ(second.fps(), 20);
    first.update(3, 0, 0.6);
    EXPECT_DOUBLE_EQ(first.fps(), 0);
    EXPECT_DOUBLE_EQ(second.fps(), 20);
    second.update(2, 10, 1);
    EXPECT_DOUBLE_EQ(second.fps(), 0);
}

TEST(MonitorModel, PastSplitsRemainSelectableAcrossSplitEndAndResetTransitions) {
    InstanceDiagnosticsSnapshot instance;
    auto& scenario = instance.scenario.emplace();
    scenario.snapshot = LiveSplitSnapshot{1, 1, 1, TimerPhase::running, 0, 2};
    const auto make_rule = [](const std::string& path) {
        RuleDiagnosticsNode rule;
        rule.path = path + ".r0";
        rule.condition.path = rule.path + ".cond";
        rule.condition.type = "detected";
        return rule;
    };
    scenario.start.push_back({"start", {make_rule("start")}});
    scenario.reset.push_back({"reset", {make_rule("reset")}});
    scenario.incomplete.push_back({"incomplete", {make_rule("incomplete")}});
    scenario.splits.push_back({"split.0", 0, true, {make_rule("split.0")}});
    scenario.splits.push_back({"split.1", 1, true, {make_rule("split.1")}});
    const auto current = [](const auto& model, const std::string& path) {
        for (const auto& group : model.rule_groups) if (group.path == path) return group.current;
        return false;
    };
    auto model = card_model(instance);
    ASSERT_EQ(model.rule_groups.size(), 5);
    EXPECT_TRUE(current(model, "split.0"));
    EXPECT_TRUE(current(model, "reset"));
    EXPECT_FALSE(current(model, "split.1"));
    scenario.snapshot->split_index = 1;
    model = card_model(instance);
    EXPECT_NE(find_condition(model, "split.0.r0.cond"), nullptr);
    EXPECT_FALSE(current(model, "split.0"));
    EXPECT_TRUE(current(model, "split.1"));
    scenario.snapshot->phase = TimerPhase::ended;
    model = card_model(instance);
    EXPECT_NE(find_condition(model, "split.0.r0.cond"), nullptr);
    EXPECT_TRUE(current(model, "incomplete"));
    EXPECT_FALSE(current(model, "split.1"));
    scenario.snapshot->phase = TimerPhase::not_running;
    scenario.snapshot->split_index = -1;
    model = card_model(instance);
    EXPECT_NE(find_condition(model, "split.1.r0.cond"), nullptr);
    EXPECT_TRUE(current(model, "start"));
    EXPECT_FALSE(current(model, "reset"));
}

TEST(MonitorModel, UnaryConditionsMergeIntoOneRowWithoutDiscardingTheChild) {
    for (const auto* type : {"hold", "nth", "once", "rising_edge", "falling_edge", "not"}) {
        ConditionDiagnosticsNode root;
        root.type = type;
        root.path = "root";
        root.description = "hidden numeric configuration 0.95";
        root.children.resize(1);
        root.children[0].type = "detected";
        root.children[0].path = "root.c0";
        root.children[0].detector_type = "mean_brightness";
        const auto row = compact_condition_row(root);
        EXPECT_EQ(row.anchor, &root);
        EXPECT_EQ(row.label.find("0.95"), std::string::npos);
        EXPECT_EQ(row.label.find("mean_brightness"), std::string::npos);
        EXPECT_NE(row.label.find("detected"), std::string::npos);
        EXPECT_TRUE(compact_condition_children(row).empty());
        EXPECT_EQ(root.children.size(), 1);
    }
}

TEST(MonitorModel, CurrentCardsExcludeHistoryWithoutRemovingInspectorRoots) {
    ScenarioCardModel card;
    for (int i = 0; i < 3; ++i) {
        RuleDiagnosticsNode rule;
        rule.condition.type = "detected";
        rule.condition.path = "split." + std::to_string(i) + ".r0.cond";
        card.rule_groups.push_back({"Split " + std::to_string(i + 1) + " - Segment name",
            {rule}, "split." + std::to_string(i), i == 1});
    }
    const auto current = current_monitor_groups(card);
    ASSERT_EQ(current.size(), 1);
    EXPECT_EQ(current[0].label, "Split 2");
    EXPECT_EQ(current[0].source, &card.rule_groups[1]);
    EXPECT_EQ(inspector_rule_roots(card).size(), 3);
    EXPECT_NE(find_condition(card, "split.0.r0.cond"), nullptr);
    card.rule_groups[1].current = false;
    EXPECT_TRUE(current_monitor_groups(card).empty());
}

TEST(MonitorModel, CardsUseAvailableWidthAndRespectDpiAndInstanceCount) {
    EXPECT_EQ(monitor_card_columns(980, 1, 2), 2);
    EXPECT_EQ(monitor_card_columns(600, 1, 2), 1);
    EXPECT_EQ(monitor_card_columns(980, 1, 1), 1);
    EXPECT_EQ(monitor_card_columns(1470, 1.5, 2), 2);
    EXPECT_EQ(monitor_card_columns(900, 1.5, 2), 1);
}

TEST(MonitorModel, CompactThenShowsOnlyItsCurrentStepAndNoChildrenWhenComplete) {
    ConditionDiagnosticsNode node;
    node.type = "then";
    node.active_step = 1;
    node.children.resize(3);
    node.children[0].type = "detected";
    node.children[1].type = "all";
    node.children[1].children.resize(2);
    node.children[2].type = "elapsed";
    auto row = compact_condition_row(node);
    EXPECT_NE(row.label.find("2 / 3"), std::string::npos);
    auto children = compact_condition_children(row);
    ASSERT_EQ(children.size(), 2);
    EXPECT_EQ(row.branch, &node.children[1]);
    EXPECT_EQ(children[0].condition, &node.children[1].children[0]);
    EXPECT_NE(row.label.find("all"), std::string::npos);
    node.completed = true;
    node.active_step.reset();
    row = compact_condition_row(node);
    EXPECT_TRUE(compact_condition_children(row).empty());
    EXPECT_NE(row.label.find("Complete 3 / 3"), std::string::npos);
    node.completed = false;
    node.active_step = 0;
    row = compact_condition_row(node);
    EXPECT_TRUE(compact_condition_children(row).empty());
}

TEST(MonitorModel, WrapperAroundABranchKeepsHierarchyAndResetWhenRoles) {
    ConditionDiagnosticsNode hold;
    hold.type = "hold";
    hold.children.resize(1);
    hold.children[0].type = "any";
    hold.children[0].children.resize(2);
    const auto row = compact_condition_row(hold);
    EXPECT_EQ(compact_condition_children(row).size(), 2);
    ConditionDiagnosticsNode reset;
    reset.type = "reset_when";
    reset.children.resize(2);
    const auto roles = compact_condition_children(compact_condition_row(reset));
    ASSERT_EQ(roles.size(), 2);
    EXPECT_EQ(roles[0].role, "Condition");
    EXPECT_EQ(roles[1].role, "Reset");
}

TEST(MonitorModel, InspectorRetainsPastSequenceRulesAndAllThenSteps) {
    ScenarioCardModel card;
    RuleDiagnosticsNode sequence;
    sequence.path = "split.0.r0";
    sequence.active_rule_index = 1;
    for (int i = 0; i < 3; ++i) {
        RuleDiagnosticsNode rule;
        rule.index = static_cast<std::size_t>(i);
        rule.condition.type = "then";
        rule.condition.path = sequence.path + ".s" + std::to_string(i) + ".cond";
        rule.condition.active_step = 1;
        for (int j = 0; j < 3; ++j) {
            ConditionDiagnosticsNode child;
            child.type = "detected";
            child.path = rule.condition.path + ".c" + std::to_string(j);
            rule.condition.children.push_back(child);
        }
        sequence.sequence_rules.push_back(rule);
    }
    card.rule_groups.push_back({"Split 1", {sequence}, "split.0", true});
    const auto& source = card.rule_groups[0].rules[0];
    EXPECT_EQ(compact_sequence_rule(source), &source.sequence_rules[1]);
    const auto roots = inspector_rule_roots(card);
    ASSERT_EQ(roots.size(), 3);
    EXPECT_FALSE(roots[0].current);
    EXPECT_TRUE(roots[1].current);
    EXPECT_NE(find_condition(card, roots[0].condition->children[0].path), nullptr);
    EXPECT_FALSE(condition_is_current(card, roots[0].condition->children[1].path));
    EXPECT_FALSE(condition_is_current(card, roots[1].condition->children[0].path));
    EXPECT_TRUE(condition_is_current(card, roots[1].condition->children[1].path));
    EXPECT_FALSE(condition_is_current(card, roots[1].condition->children[2].path));
}

TEST(MonitorModel, SharedChartKeepsPastStartAndThenStepWhileResetStaysSeparate) {
    using namespace std::chrono_literals;
    ScenarioCardModel card;
    auto history = std::make_shared<EvaluationHistorySnapshot>();
    history->sampled_at = {30'000'000'000};
    card.history = history;
    const auto node = [&](const std::string& path, MonotonicTime time) {
        ConditionDiagnosticsNode condition;
        condition.type = "detected";
        condition.path = path;
        condition.measurement.target = 0.5;
        history->conditions.push_back({path,
            {{time, 0.25, ConditionStatus::false_value, HistoryEvent::sample, false}}, time});
        return condition;
    };
    RuleDiagnosticsNode start, split, reset, expired;
    start.condition = node("start.r0.cond", {19'000'000'000});
    reset.condition = node("reset.r0.cond", {28'000'000'000});
    expired.condition = node("split.1.r0.cond", {1'000'000'000});
    split.condition.path = "split.0.r0.cond";
    split.condition.type = "then";
    split.condition.active_step = 0;
    split.condition.children = {node("split.0.r0.cond.c0", {22'000'000'000}),
                                node("split.0.r0.cond.c1", {29'000'000'000})};
    card.rule_groups = {{"Start", {start}, "start", true}, {"Split 1", {split}, "split.0", false},
                        {"Reset", {reset}, "reset", false}, {"Split 2", {expired}, "split.1", false}};
    const auto before = shared_history_groups(card, 15s);
    ASSERT_EQ(before.normal.size(), 3);
    EXPECT_TRUE(before.normal.front().current);
    const auto before_chart = prepare_shared_chart(before.normal, history->sampled_at, 15s, {});
    card.rule_groups[0].current = false;
    card.rule_groups[1].current = true;
    card.rule_groups[1].rules[0].condition.active_step = 1;
    card.rule_groups[2].current = true;
    // The active step may skip a frame while another branch short-circuits.
    auto& step_two = history->conditions.back();
    step_two.samples.push_back({{30'000'000'000}, {}, ConditionStatus::skipped, HistoryEvent::gap, {}});
    card.rule_groups[1].rules[0].condition.children[1].status = "skipped";
    const auto after = shared_history_groups(card, 15s);
    ASSERT_EQ(after.normal.size(), 3);
    ASSERT_EQ(after.reset.size(), 1);
    EXPECT_EQ(after.reset.front().condition->path, "reset.r0.cond");
    EXPECT_FALSE(after.normal[0].current);
    EXPECT_FALSE(after.normal[1].current);
    EXPECT_TRUE(after.normal[2].current);
    const auto after_chart = prepare_shared_chart(after.normal, history->sampled_at, 15s, {});
    const auto reset_chart = prepare_shared_chart(after.reset, history->sampled_at, 15s, {});
    ASSERT_EQ(reset_chart.series.size(), 1);
    EXPECT_EQ(reset_chart.series.front().path, "reset.r0.cond");
    for (const auto& line : before_chart.series) {
        const auto found = std::ranges::find(after_chart.series, line.path, &SharedHistorySeries::path);
        ASSERT_NE(found, after_chart.series.end());
        EXPECT_EQ(found->segments, line.segments);
    }
    EXPECT_EQ(shared_history_groups(card, 60s).normal.size(), 4);
}

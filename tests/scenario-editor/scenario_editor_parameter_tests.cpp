#include "scenario_editor_test_helpers.hpp"

using namespace divergencesplitter::test::scenario_editor_helpers;

TEST(ScenarioEditorV2, ExplicitExposureAllowsPerUsageOverrideAndReset) {
    EditorSession session = new_editor_session();
    apply_editor_command(session, nlohmann::json{
        {"type", "create_condition_definition"},
        {"name", "wait"},
        {"value", {{"type", "elapsed"}, {"duration", "1s"}}},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "use_condition"},
        {"path", path({"start_condition"})},
        {"name", "wait"},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "expose_parameter"},
        {"kind", "condition"},
        {"name", "wait"},
        {"setting_path", path({"duration"})},
    });

    auto* definition = find_condition_definition(session.document, "wait");
    ASSERT_NE(definition, nullptr);
    ASSERT_EQ(definition->parameters.size(), 1U);
    const auto parameter = definition->parameters[0].name;
    EXPECT_EQ(definition->parameters[0].default_value.scalar, "1s");
    const auto* raw_duration = definition->condition.find("duration");
    ASSERT_NE(raw_duration, nullptr);
    EXPECT_TRUE(raw_duration->is_parameter_reference());
    EXPECT_EQ(raw_duration->scalar, parameter);

    apply_editor_command(session, nlohmann::json{
        {"type", "expose_parameter"},
        {"kind", "condition"},
        {"name", "wait"},
        {"setting_path", path({"duration"})},
    });
    EXPECT_EQ(definition->parameters.size(), 1U);

    apply_editor_command(session, nlohmann::json{
        {"type", "set_usage_setting"},
        {"path", path({"start_condition"})},
        {"setting_path", path({"duration"})},
        {"value", "2s"},
    });
    ASSERT_TRUE(session.document.start_condition.has_value());
    const auto* with = session.document.start_condition->with();
    ASSERT_NE(with, nullptr);
    ASSERT_NE(with->find(parameter), nullptr);
    EXPECT_EQ(with->find(parameter)->scalar, "2s");
    EXPECT_EQ(
        scalar_setting(resolved_condition(session.document, session.document.start_condition->value),
                       "duration"),
        "2s"
    );

    apply_editor_command(session, nlohmann::json{
        {"type", "reset_usage_setting"},
        {"path", path({"start_condition"})},
        {"setting_path", path({"duration"})},
    });
    EXPECT_EQ(session.document.start_condition->with(), nullptr);
    EXPECT_EQ(
        scalar_setting(resolved_condition(session.document, session.document.start_condition->value),
                       "duration"),
        "1s"
    );

    apply_editor_command(session, nlohmann::json{{"type", "undo"}});
    EXPECT_NE(session.document.start_condition->with(), nullptr);
    apply_editor_command(session, nlohmann::json{{"type", "redo"}});
    EXPECT_EQ(session.document.start_condition->with(), nullptr);
}

TEST(ScenarioEditorV2, DefinitionDefaultChangeAppliesOnlyToUnboundUsages) {
    EditorSession session = new_editor_session();
    apply_editor_command(session, nlohmann::json{
        {"type", "create_condition_definition"},
        {"name", "wait"},
        {"value", {{"type", "elapsed"}, {"duration", "1s"}}},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "use_condition"},
        {"path", path({"start_condition"})},
        {"name", "wait"},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "expose_parameter"},
        {"kind", "condition"},
        {"name", "wait"},
        {"setting_path", path({"duration"})},
    });
    apply_editor_command(session, nlohmann::json{{"type", "add_split"}, {"index", 0}});
    apply_editor_command(session, nlohmann::json{{"type", "add_rule"}, {"split", 0}});
    apply_editor_command(session, nlohmann::json{
        {"type", "use_condition"},
        {"path", path({"splits", 0, "rules", 0, "condition"})},
        {"name", "wait"},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "set_usage_setting"},
        {"path", path({"splits", 0, "rules", 0, "condition"})},
        {"setting_path", path({"duration"})},
        {"value", "2s"},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "set_definition_setting"},
        {"kind", "condition"},
        {"name", "wait"},
        {"setting_path", path({"duration"})},
        {"value", "3s"},
    });

    const auto start = resolved_condition(session.document, session.document.start_condition->value);
    const auto rule = resolved_condition(
        session.document,
        session.document.splits[0]->rules[0].rule.condition.value
    );
    EXPECT_EQ(scalar_setting(start, "duration"), "3s");
    EXPECT_EQ(scalar_setting(rule, "duration"), "2s");
}
TEST(ScenarioEditorV2, DefinitionStructureChangesPropagateToUsages) {
    EditorSession session = new_editor_session();
    apply_editor_command(session, nlohmann::json{
        {"type", "create_condition_definition"},
        {"name", "both"},
        {"value", {
            {"type", "all"},
            {"conditions", nlohmann::json::array({
                {{"type", "elapsed"}, {"duration", "1s"}},
                {{"type", "elapsed"}, {"duration", "2s"}},
            })},
        }},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "use_condition"},
        {"path", path({"start_condition"})},
        {"name", "both"},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "add_condition"},
        {"path", path({"definitions", "conditions", "both"})},
        {"index", 2},
        {"value", {{"type", "elapsed"}, {"duration", "3s"}}},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "move_condition"},
        {"path", path({"definitions", "conditions", "both"})},
        {"from", 2},
        {"to", 0},
    });
    auto resolved = resolved_condition(session.document, session.document.start_condition->value);
    ASSERT_EQ(resolved.find("conditions")->sequence.size(), 3U);
    EXPECT_EQ(scalar_setting(require_condition(resolved, 0), "duration"), "3s");

    apply_editor_command(session, nlohmann::json{
        {"type", "remove_condition"},
        {"path", path({"definitions", "conditions", "both"})},
        {"index", 0},
    });
    resolved = resolved_condition(session.document, session.document.start_condition->value);
    ASSERT_EQ(resolved.find("conditions")->sequence.size(), 2U);
    EXPECT_EQ(scalar_setting(require_condition(resolved, 0), "duration"), "1s");
}

TEST(ScenarioEditorV2, ExposesNestedDetectorParameterThroughCondition) {
    EditorSession session = new_editor_session();
    apply_editor_command(session, nlohmann::json{
        {"type", "create_detector_definition"},
        {"name", "bright"},
        {"value", {
            {"type", "mean_brightness"},
            {"roi", {{"x", "0"}, {"y", "0"}, {"width", "8"}, {"height", "8"}}},
        }},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "expose_parameter"},
        {"kind", "detector"},
        {"name", "bright"},
        {"setting_path", path({"roi", "x"})},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "create_condition_definition"},
        {"name", "detect"},
        {"value", {
            {"type", "detected"},
            {"minimum_score", "0.5"},
            {"detector", {{"type", "mean_brightness"}}},
        }},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "use_detector"},
        {"path", path({"definitions", "conditions", "detect", "detector"})},
        {"name", "bright"},
    });
    EXPECT_THROW(
        apply_editor_command(session, nlohmann::json{
            {"type", "expose_parameter"},
            {"kind", "condition"},
            {"name", "detect"},
            {"setting_path", path({"detector", "roi", "y"})},
        }),
        ScenarioEditorError
    );
    apply_editor_command(session, nlohmann::json{
        {"type", "expose_parameter"},
        {"kind", "condition"},
        {"name", "detect"},
        {"setting_path", path({"detector", "roi", "x"})},
    });

    auto* detector = find_detector_definition(session.document, "bright");
    ASSERT_NE(detector, nullptr);
    ASSERT_EQ(detector->parameters.size(), 1U);
    const auto detector_parameter = detector->parameters[0].name;
    EXPECT_EQ(detector->parameters[0].default_value.scalar, "0");
    ASSERT_TRUE(detector->detector.find("roi")->find("x")->is_parameter_reference());
    EXPECT_EQ(
        detector->detector.find("roi")->find("x")->scalar,
        detector_parameter
    );

    auto* condition = find_condition_definition(session.document, "detect");
    ASSERT_NE(condition, nullptr);
    ASSERT_EQ(condition->parameters.size(), 1U);
    const auto condition_parameter = condition->parameters[0].name;
    const auto* detector_use = condition->condition.find("detector");
    ASSERT_NE(detector_use, nullptr);
    const auto* with = detector_use->find("with");
    ASSERT_NE(with, nullptr);
    ASSERT_NE(with->find(detector_parameter), nullptr);
    EXPECT_TRUE(with->find(detector_parameter)->is_parameter_reference());
    EXPECT_EQ(with->find(detector_parameter)->scalar, condition_parameter);

    apply_editor_command(session, nlohmann::json{
        {"type", "use_condition"},
        {"path", path({"start_condition"})},
        {"name", "detect"},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "set_usage_setting"},
        {"path", path({"start_condition"})},
        {"setting_path", path({"detector", "roi", "x"})},
        {"value", "2"},
    });
    apply_editor_command(session, nlohmann::json{{"type", "add_split"}, {"index", 0}});
    apply_editor_command(session, nlohmann::json{{"type", "add_rule"}, {"split", 0}});
    apply_editor_command(session, nlohmann::json{
        {"type", "use_condition"},
        {"path", path({"splits", 0, "rules", 0, "condition"})},
        {"name", "detect"},
    });

    const auto start = resolved_condition(session.document, session.document.start_condition->value);
    const auto unbound = resolved_condition(
        session.document,
        session.document.splits[0]->rules[0].rule.condition.value
    );
    EXPECT_EQ(scalar_setting(*start.find("detector")->find("roi"), "x"), "2");
    EXPECT_EQ(scalar_setting(*unbound.find("detector")->find("roi"), "x"), "0");
    const auto state = editor_state_json(session);
    const auto usages = state["document"]["condition_usages"];
    const auto start_usage = std::find_if(
        usages.begin(),
        usages.end(),
        [&](const auto& item) {
            return item["path"] == path({"start_condition"});
        }
    );
    ASSERT_NE(start_usage, usages.end());
    const auto start_overrides = (*start_usage)["overrides"];
    ASSERT_EQ(start_overrides.size(), 1U);
    EXPECT_EQ(start_overrides[0]["path"], path({"detector", "roi", "x"}));
    EXPECT_EQ(start_overrides[0]["default"], "0");
    EXPECT_EQ(start_overrides[0]["value"], "2");

    apply_editor_command(session, nlohmann::json{
        {"type", "set_definition_setting"},
        {"kind", "condition"},
        {"name", "detect"},
        {"setting_path", path({"detector", "roi", "x"})},
        {"value", "3"},
    });
    const auto updated_start = resolved_condition(
        session.document, session.document.start_condition->value
    );
    const auto updated_unbound = resolved_condition(
        session.document,
        session.document.splits[0]->rules[0].rule.condition.value
    );
    EXPECT_EQ(scalar_setting(*updated_start.find("detector")->find("roi"), "x"), "2");
    EXPECT_EQ(scalar_setting(*updated_unbound.find("detector")->find("roi"), "x"), "3");

    apply_editor_command(session, nlohmann::json{
        {"type", "unexpose_parameter"},
        {"kind", "condition"},
        {"name", "detect"},
        {"setting_path", path({"detector", "roi", "x"})},
    });
    auto* unexposed = find_condition_definition(session.document, "detect");
    ASSERT_NE(unexposed, nullptr);
    EXPECT_TRUE(unexposed->parameters.empty());
    const auto* fixed_use = unexposed->condition.find("detector");
    ASSERT_NE(fixed_use, nullptr);
    const auto* fixed_with = fixed_use->find("with");
    ASSERT_NE(fixed_with, nullptr);
    EXPECT_EQ(fixed_with->find(detector_parameter)->scalar, "3");
    EXPECT_EQ(session.document.start_condition->with(), nullptr);
    EXPECT_EQ(
        scalar_setting(
            *resolved_condition(session.document, session.document.start_condition->value)
                 .find("detector")->find("roi"),
            "x"
        ),
        "3"
    );
}

TEST(ScenarioEditorV2, UnexposeRestoresDefaultAndClearsUsageOverrides) {
    EditorSession session = new_editor_session();
    apply_editor_command(session, nlohmann::json{
        {"type", "create_condition_definition"},
        {"name", "wait"},
        {"value", {{"type", "elapsed"}, {"duration", "1s"}}},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "expose_parameter"},
        {"kind", "condition"},
        {"name", "wait"},
        {"setting_path", path({"duration"})},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "use_condition"},
        {"path", path({"start_condition"})},
        {"name", "wait"},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "set_usage_setting"},
        {"path", path({"start_condition"})},
        {"setting_path", path({"duration"})},
        {"value", "2s"},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "unexpose_parameter"},
        {"kind", "condition"},
        {"name", "wait"},
        {"setting_path", path({"duration"})},
    });

    auto* definition = find_condition_definition(session.document, "wait");
    ASSERT_NE(definition, nullptr);
    EXPECT_TRUE(definition->parameters.empty());
    EXPECT_EQ(scalar_setting(definition->condition, "duration"), "1s");
    EXPECT_EQ(session.document.start_condition->with(), nullptr);
    EXPECT_EQ(
        scalar_setting(
            resolved_condition(session.document, session.document.start_condition->value),
            "duration"
        ),
        "1s"
    );

    apply_editor_command(session, nlohmann::json{{"type", "undo"}});
    definition = find_condition_definition(session.document, "wait");
    ASSERT_NE(definition, nullptr);
    ASSERT_EQ(definition->parameters.size(), 1U);
    EXPECT_TRUE(definition->condition.find("duration")->is_parameter_reference());
    EXPECT_NE(session.document.start_condition->with(), nullptr);
}
TEST(ScenarioEditorV2, UnexposeReplacesEveryReferenceToTheParameter) {
    EditorSession session = new_editor_session();
    apply_editor_command(session, nlohmann::json{
        {"type", "create_detector_definition"},
        {"name", "bright"},
        {"value", {
            {"type", "mean_brightness"},
            {"roi", {{"x", "0"}, {"y", "0"}, {"width", "8"}, {"height", "8"}}},
        }},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "expose_parameter"},
        {"kind", "detector"},
        {"name", "bright"},
        {"setting_path", path({"roi", "x"})},
    });
    auto* definition = find_detector_definition(session.document, "bright");
    ASSERT_NE(definition, nullptr);
    ASSERT_EQ(definition->parameters.size(), 1U);
    const auto parameter = definition->parameters[0].name;
    apply_editor_command(session, nlohmann::json{
        {"type", "set_value"},
        {"path", path({"definitions", "detectors", "bright", "roi", "y"})},
        {"value", {{"$param", parameter}}},
    });
    definition = find_detector_definition(session.document, "bright");
    ASSERT_NE(definition, nullptr);
    EXPECT_TRUE(
        definition->detector.find("roi")->find("y")->is_parameter_reference()
    );

    apply_editor_command(session, nlohmann::json{
        {"type", "unexpose_parameter"},
        {"kind", "detector"},
        {"name", "bright"},
        {"setting_path", path({"roi", "x"})},
    });
    definition = find_detector_definition(session.document, "bright");
    ASSERT_NE(definition, nullptr);
    EXPECT_TRUE(definition->parameters.empty());
    const auto* roi = definition->detector.find("roi");
    ASSERT_NE(roi, nullptr);
    EXPECT_EQ(scalar_setting(*roi, "x"), "0");
    EXPECT_EQ(scalar_setting(*roi, "y"), "0");
}

TEST(ScenarioEditorV2, UnexposeIsRejectedWhileParentForwardsParameter) {
    EditorSession session = new_editor_session();
    apply_editor_command(session, nlohmann::json{
        {"type", "create_detector_definition"},
        {"name", "bright"},
        {"value", {
            {"type", "mean_brightness"},
            {"roi", {{"x", "0"}, {"y", "0"}, {"width", "8"}, {"height", "8"}}},
        }},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "expose_parameter"},
        {"kind", "detector"},
        {"name", "bright"},
        {"setting_path", path({"roi", "x"})},
    });
    auto* detector = find_detector_definition(session.document, "bright");
    ASSERT_NE(detector, nullptr);
    const auto detector_parameter = detector->parameters[0].name;

    apply_editor_command(session, nlohmann::json{
        {"type", "create_condition_definition"},
        {"name", "detect"},
        {"value", {
            {"type", "detected"},
            {"minimum_score", "0.5"},
            {"detector", {{"type", "mean_brightness"}}},
        }},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "use_detector"},
        {"path", path({"definitions", "conditions", "detect", "detector"})},
        {"name", "bright"},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "expose_parameter"},
        {"kind", "condition"},
        {"name", "detect"},
        {"setting_path", path({"detector", "roi", "x"})},
    });
    EXPECT_THROW(
        apply_editor_command(session, nlohmann::json{
            {"type", "unexpose_parameter"},
            {"kind", "detector"},
            {"name", "bright"},
            {"setting_path", path({"roi", "x"})},
        }),
        ScenarioEditorError
    );
    EXPECT_TRUE(
        find_detector_definition(session.document, "bright")
            ->detector.find("roi")->find("x")->is_parameter_reference()
    );

    apply_editor_command(session, nlohmann::json{
        {"type", "unexpose_parameter"},
        {"kind", "condition"},
        {"name", "detect"},
        {"setting_path", path({"detector", "roi", "x"})},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "unexpose_parameter"},
        {"kind", "detector"},
        {"name", "bright"},
        {"setting_path", path({"roi", "x"})},
    });
    detector = find_detector_definition(session.document, "bright");
    ASSERT_NE(detector, nullptr);
    EXPECT_TRUE(detector->parameters.empty());
    EXPECT_EQ(scalar_setting(*detector->detector.find("roi"), "x"), "0");
}



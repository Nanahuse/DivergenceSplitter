#include "scenario_editor_test_helpers.hpp"

using namespace divergencesplitter::test::scenario_editor_helpers;

TEST(ScenarioEditorV2, RenameAndDetachUpdateReferences) {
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
        {"type", "rename_condition_definition"},
        {"from", "wait"},
        {"to", "delay"},
    });
    EXPECT_EQ(session.document.start_condition->use_name(), "delay");
    EXPECT_THROW(
        apply_editor_command(session, nlohmann::json{
            {"type", "delete_condition_definition"},
            {"name", "delay"},
        }),
        ScenarioEditorError
    );
    apply_editor_command(session, nlohmann::json{
        {"type", "inline_condition"},
        {"path", path({"start_condition"})},
    });
    EXPECT_FALSE(session.document.start_condition->is_shared_use());
    apply_editor_command(session, nlohmann::json{
        {"type", "delete_condition_definition"},
        {"name", "delay"},
    });
    EXPECT_TRUE(session.document.definitions.conditions.empty());
}

TEST(ScenarioEditorV2, RejectsUnknownFieldsAndLegacyYaml) {
    EditorSession session = new_editor_session();
    EXPECT_THROW(
        apply_editor_command(session, nlohmann::json{
            {"type", "set_setting"},
            {"path", path({"start_condition"})},
            {"key", "unknown"},
            {"value", "1"},
        }),
        ScenarioEditorError
    );
    EXPECT_THROW(
        (void)import_scenario_yaml(R"(
start_condition: {type: elapsed, duration: 1s}
splits: []
)"),
        ScenarioEditorError
    );
}

TEST(ScenarioEditorV2, RoundTripKeepsExtraRootAndQuotedScalars) {
    const auto document = import_scenario_yaml(R"(
schema_version: 2
metadata:
  title: My Scenario
  note: "null"
start_condition:
  type: detected
  minimum_score: 0.5
  detector:
    type: template_match
    reference: "null"
splits: []
)");
    ASSERT_EQ(document.extra_root.size(), 1U);
    const auto exported = export_scenario_yaml(document);
    const auto reloaded = import_scenario_yaml(exported);
    ASSERT_EQ(reloaded.extra_root.size(), 1U);
    EXPECT_EQ(reloaded.extra_root[0].first, "metadata");
    const auto& metadata = reloaded.extra_root[0].second;
    EXPECT_EQ(scalar_setting(metadata, "title"), "My Scenario");
    EXPECT_EQ(scalar_setting(metadata, "note"), "null");
    ASSERT_TRUE(reloaded.start_condition);
    const auto& detector = require_setting(reloaded.start_condition->value, "detector");
    EXPECT_EQ(scalar_setting(detector, "reference"), "null");
}

TEST(ScenarioEditorV2, SaveValidatesAndKeepsOriginalFileOnFailure) {
    TemporaryDirectory directory;
    const auto path = directory.path() / "scenario.yaml";
    const std::string original = R"(
schema_version: 2
start_condition: {type: elapsed, duration: 1s}
splits: []
)";
    write_text(path, original);
    auto document = import_scenario_yaml(original);
    save_scenario_document(document, path);
    EXPECT_EQ(read_text(path), export_scenario_yaml(document));
    (void)load_scenario(path);

    document.start_condition->value.set("type", Value::make_scalar("unsupported"));
    EXPECT_THROW(save_scenario_document(document, path), ScenarioEditorError);
    EXPECT_EQ(read_text(path), export_scenario_yaml(import_scenario_yaml(original)));
}

TEST(ScenarioEditorV2, JsonStateExposesDefinitionsParametersAndResolvedValues) {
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
    const auto state = editor_state_json(session);
    EXPECT_EQ(state["version"], 3);
    ASSERT_TRUE(state["document"]["definitions"]["conditions"].is_array());
    EXPECT_EQ(state["document"]["definitions"]["conditions"][0]["name"], "wait");
    EXPECT_EQ(state["document"]["start_condition"]["use"], "wait");
    EXPECT_EQ(state["document"]["start_condition_resolved"]["type"], "elapsed");
    EXPECT_TRUE(state["schema"]["conditionFields"].contains("elapsed"));
}

TEST(ScenarioEditorV2, ExposureIsOneUndoStep) {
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
    const std::size_t undo_before = session.undo_stack.size();
    apply_editor_command(session, nlohmann::json{
        {"type", "expose_parameter"},
        {"kind", "condition"},
        {"name", "wait"},
        {"setting_path", path({"duration"})},
    });
    EXPECT_EQ(session.undo_stack.size(), undo_before + 1);
    EXPECT_EQ(find_condition_definition(session.document, "wait")->parameters.size(), 1U);
    apply_editor_command(session, nlohmann::json{{"type", "undo"}});
    EXPECT_TRUE(find_condition_definition(session.document, "wait")->parameters.empty());
    EXPECT_FALSE(
        find_condition_definition(session.document, "wait")->condition.find("duration")
            ->is_parameter_reference()
    );
    apply_editor_command(session, nlohmann::json{{"type", "redo"}});
    EXPECT_EQ(find_condition_definition(session.document, "wait")->parameters.size(), 1U);
}
TEST(ScenarioEditorV2, RejectsUsageChangeForUnexposedSetting) {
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
    EXPECT_THROW(
        apply_editor_command(session, nlohmann::json{
            {"type", "set_usage_setting"},
            {"path", path({"start_condition"})},
            {"setting_path", path({"duration"})},
            {"value", "2s"},
        }),
        ScenarioEditorError
    );
    EXPECT_EQ(session.undo_stack.size(), 2U);
    EXPECT_EQ(session.document.start_condition->with(), nullptr);
    EXPECT_TRUE(find_condition_definition(session.document, "wait")->parameters.empty());
}

TEST(ScenarioEditorV2, RejectsMismatchedParameterValues) {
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
    EXPECT_THROW(
        apply_editor_command(session, nlohmann::json{
            {"type", "set_usage_setting"},
            {"path", path({"start_condition"})},
            {"setting_path", path({"duration"})},
            {"value", {{"not", "a duration"}}},
        }),
        ScenarioEditorError
    );
    EXPECT_EQ(session.undo_stack.size(), 3U);
    EXPECT_EQ(session.document.start_condition->with(), nullptr);
}

TEST(ScenarioEditorV2, RemovesOptionalDefinitionFields) {
    EditorSession session = new_editor_session();
    apply_editor_command(session, nlohmann::json{
        {"type", "create_condition_definition"},
        {"name", "sequence"},
        {"value", {
            {"type", "then"},
            {"within", "2s"},
            {"conditions", nlohmann::json::array({
                {{"type", "elapsed"}, {"duration", "1s"}},
            })},
        }},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "remove_definition_setting"},
        {"kind", "condition"},
        {"name", "sequence"},
        {"setting_path", path({"within"})},
    });
    const auto* definition = find_condition_definition(session.document, "sequence");
    ASSERT_NE(definition, nullptr);
    EXPECT_EQ(definition->condition.find("within"), nullptr);
}

TEST(ScenarioEditorV2, AddsMissingOptionalFieldsToInlineAndDefinitionConditions) {
    EditorSession session = new_editor_session();
    apply_editor_command(session, nlohmann::json{
        {"type", "set_condition_type"},
        {"path", path({"start_condition"})},
        {"value", "then"},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "set_value"},
        {"path", path({"start_condition", "within"})},
        {"value", "3s"},
    });
    EXPECT_EQ(
        scalar_setting(session.document.start_condition->value, "within"),
        "3s"
    );

    apply_editor_command(session, nlohmann::json{
        {"type", "create_condition_definition"},
        {"name", "sequence"},
        {"value", {
            {"type", "then"},
            {"conditions", nlohmann::json::array({
                {{"type", "elapsed"}, {"duration", "1s"}},
            })},
        }},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "set_definition_setting"},
        {"kind", "condition"},
        {"name", "sequence"},
        {"setting_path", path({"within"})},
        {"value", "2s"},
    });
    const auto* definition = find_condition_definition(session.document, "sequence");
    ASSERT_NE(definition, nullptr);
    EXPECT_EQ(scalar_setting(definition->condition, "within"), "2s");
}

TEST(ScenarioEditorV2, OptionalExposureUsesAnOmittedDefault) {
    EditorSession session = new_editor_session();
    apply_editor_command(session, nlohmann::json{
        {"type", "create_condition_definition"},
        {"name", "sequence"},
        {"value", {
            {"type", "then"},
            {"conditions", nlohmann::json::array({
                {{"type", "elapsed"}, {"duration", "1s"}},
            })},
        }},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "set_definition_setting"},
        {"kind", "condition"},
        {"name", "sequence"},
        {"setting_path", path({"within"})},
        {"value", "2s"},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "expose_parameter"},
        {"kind", "condition"},
        {"name", "sequence"},
        {"setting_path", path({"within"})},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "set_definition_setting"},
        {"kind", "condition"},
        {"name", "sequence"},
        {"setting_path", path({"within"})},
        {"value", nullptr},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "use_condition"},
        {"path", path({"start_condition"})},
        {"name", "sequence"},
    });
    apply_editor_command(session, nlohmann::json{{"type", "add_split"}, {"index", 0}});
    apply_editor_command(session, nlohmann::json{{"type", "add_rule"}, {"split", 0}});
    apply_editor_command(session, nlohmann::json{
        {"type", "use_condition"},
        {"path", path({"splits", 0, "rules", 0, "condition"})},
        {"name", "sequence"},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "set_usage_setting"},
        {"path", path({"start_condition"})},
        {"setting_path", path({"within"})},
        {"value", "3s"},
    });

    auto* definition = find_condition_definition(session.document, "sequence");
    ASSERT_NE(definition, nullptr);
    ASSERT_EQ(definition->parameters.size(), 1U);
    EXPECT_TRUE(definition->parameters[0].default_value.is_null());
    EXPECT_TRUE(definition->condition.find("within")->is_parameter_reference());

    const auto start = resolved_condition(session.document, session.document.start_condition->value);
    EXPECT_EQ(scalar_setting(start, "within"), "3s");
    const auto unbound = resolved_condition(
        session.document,
        session.document.splits[0]->rules[0].rule.condition.value
    );
    EXPECT_EQ(unbound.find("within"), nullptr);

    apply_editor_command(session, nlohmann::json{
        {"type", "reset_usage_setting"},
        {"path", path({"start_condition"})},
        {"setting_path", path({"within"})},
    });
    EXPECT_EQ(
        resolved_condition(session.document, session.document.start_condition->value)
            .find("within"),
        nullptr
    );
}

TEST(ScenarioEditorV2, RoundTripKeepsExplicitExposureAndNestedForwarding) {
    const std::string source = R"(
schema_version: 2
definitions:
  detectors:
    course_name_detector:
      parameters:
        image: Asset/YI1.png
      detector:
        type: root_mean_square_similarity
        reference: {param: image}
  conditions:
    course_name_condition:
      parameters:
        image: Asset/YI1.png
      condition:
        type: detected
        minimum_score: 0.9
        detector:
          use: course_name_detector
          with:
            image: {param: image}
start_condition:
  use: course_name_condition
  with:
    image: Asset/DPC.png
splits: []
)";
    auto document = import_scenario_yaml(source);
    const auto exported = export_scenario_yaml(document);
    const auto reloaded = import_scenario_yaml(exported);

    const auto* condition = find_condition_definition(reloaded, "course_name_condition");
    ASSERT_NE(condition, nullptr);
    ASSERT_EQ(condition->parameters.size(), 1U);
    EXPECT_EQ(condition->parameters[0].name, "image");
    const auto* detector_use = condition->condition.find("detector");
    ASSERT_NE(detector_use, nullptr);
    const auto* with = detector_use->find("with");
    ASSERT_NE(with, nullptr);
    ASSERT_NE(with->find("image"), nullptr);
    EXPECT_TRUE(with->find("image")->is_parameter_reference());

    const auto resolved = resolved_condition(
        reloaded,
        reloaded.start_condition->value
    );
    const auto* detector = resolved.find("detector");
    ASSERT_NE(detector, nullptr);
    EXPECT_EQ(detector->find("reference")->scalar, "Asset/DPC.png");
}


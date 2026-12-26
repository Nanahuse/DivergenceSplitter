#include "scenario_editor_test_helpers.hpp"

#include "divergencesplitter/scenario/editor/workspace.hpp"

#include <string_view>
#include <vector>

using namespace divergencesplitter::test::scenario_editor_helpers;

namespace {

constexpr const char* shared_common_yaml = R"(
schema_version: 2
definitions:
  conditions:
    wait:
      parameters:
        duration: 1s
      condition:
        type: elapsed
        duration: {param: duration}
    branch:
      condition:
        type: all
        conditions:
          - use: wait
            with:
              duration: 2s
  detectors:
    green:
      detector:
        type: color_range
        lower: [0, 120, 0]
        upper: [100, 255, 100]
)";

constexpr const char* shared_read_only_yaml = R"(
schema_version: 2
definitions:
  conditions:
    ext_child:
      parameters:
        child_duration: 1s
      condition:
        type: elapsed
        duration: {param: child_duration}
    ext_parent:
      condition:
        use: ext_child
    ext_cond:
      parameters:
        duration: 1s
      condition:
        type: elapsed
        duration: {param: duration}
    ext_usage:
      condition:
        use: ext_cond
        with:
          duration: 2s
    ext_list:
      condition:
        type: all
        conditions:
          - type: elapsed
            duration: 2s
    ext_detect:
      condition:
        type: detected
        minimum_score: 0.5
        detector:
          use: ext_det
  detectors:
    ext_det:
      parameters:
        lower: [0, 120, 0]
      detector:
        type: color_range
        lower: {param: lower}
        upper: [100, 255, 100]
)";

nlohmann::json find_definition(
    const nlohmann::json& state,
    const char* kind,
    std::string_view name
) {
    for (const auto& definition : state["document"]["definitions"][kind]) {
        if (definition["name"].get<std::string>() == name) {
            return definition;
        }
    }
    ADD_FAILURE() << "definition was not found in editor state: " << name;
    return nlohmann::json{};
}

nlohmann::json find_usage(const nlohmann::json& state, const nlohmann::json& usage_path) {
    for (const auto& usage : state["document"]["condition_usages"]) {
        if (usage["path"] == usage_path) {
            return usage;
        }
    }
    ADD_FAILURE() << "usage was not found in editor state: " << usage_path.dump();
    return nlohmann::json{};
}

}  // namespace

TEST(ScenarioEditorSharedDefinitions, LoadsExportsAndReportsState)
{
    TemporaryDirectory directory;
    const auto shared_file = directory.path() / "shared.yaml";
    write_text(shared_file, shared_common_yaml);
    const auto scenario_file = directory.path() / "scenario.yaml";
    write_text(scenario_file, R"(
schema_version: 2
shared_definitions: shared.yaml
start_condition:
  use: wait
  with:
    duration: 2s
splits: []
)");

    const auto document = load_scenario_document(scenario_file);
    ASSERT_TRUE(document.shared_definitions.has_value());
    EXPECT_EQ(*document.shared_definitions, "shared.yaml");
    EXPECT_TRUE(document.definitions.conditions.empty());
    EXPECT_TRUE(document.definitions.detectors.empty());
    ASSERT_EQ(document.external_definitions.conditions.size(), 2U);
    ASSERT_EQ(document.external_definitions.detectors.size(), 1U);
    const auto resolved = resolved_condition(document, document.start_condition->value);
    EXPECT_EQ(scalar_setting(resolved, "duration"), "2s");

    const auto exported = export_scenario_yaml(document);
    EXPECT_NE(exported.find("shared_definitions"), std::string::npos);
    EXPECT_EQ(exported.find("type: elapsed"), std::string::npos);
    EXPECT_EQ(exported.find("color_range"), std::string::npos);
    const auto exported_file = directory.path() / "exported.yaml";
    write_text(exported_file, exported);
    const auto reloaded = load_scenario_document(exported_file);
    ASSERT_TRUE(reloaded.shared_definitions.has_value());
    EXPECT_EQ(*reloaded.shared_definitions, "shared.yaml");
    ASSERT_TRUE(reloaded.start_condition.has_value());
    EXPECT_EQ(
        scalar_setting(
            resolved_condition(reloaded, reloaded.start_condition->value),
            "duration"
        ),
        "2s"
    );
    ASSERT_EQ(reloaded.external_definitions.conditions.size(), 2U);
    EXPECT_NO_THROW((void)load_scenario(exported_file));

    auto session = open_editor_session(scenario_file);
    const auto state = editor_state_json(session);
    EXPECT_EQ(state["version"], 3);
    EXPECT_EQ(state["document"]["shared_definitions"], "shared.yaml");

    const auto wait = find_definition(state, "conditions", "wait");
    EXPECT_EQ(wait["read_only"], true);
    EXPECT_EQ(wait["external"], true);
    EXPECT_EQ(wait["condition_resolved"]["duration"], "1s");
    const auto branch = find_definition(state, "conditions", "branch");
    EXPECT_EQ(branch["read_only"], true);
    EXPECT_EQ(branch["external"], true);
    const auto green = find_definition(state, "detectors", "green");
    EXPECT_EQ(green["read_only"], true);
    EXPECT_EQ(green["external"], true);
    EXPECT_EQ(green["detector_resolved"]["type"], "color_range");

    const auto start = find_usage(state, path({"start_condition"}));
    EXPECT_EQ(start["name"], "wait");
    EXPECT_EQ(start["read_only"], false);
    EXPECT_EQ(start["resolved"]["duration"], "2s");
    ASSERT_EQ(start["overrides"].size(), 1U);
    EXPECT_EQ(start["overrides"][0]["default"], "1s");
    EXPECT_EQ(start["overrides"][0]["value"], "2s");

    const auto external_usage = find_usage(
        state,
        path({"definitions", "conditions", "branch", "conditions", 0})
    );
    EXPECT_EQ(external_usage["name"], "wait");
    EXPECT_EQ(external_usage["read_only"], true);
    EXPECT_EQ(external_usage["resolved"]["duration"], "2s");
    ASSERT_EQ(external_usage["overrides"].size(), 1U);
    EXPECT_EQ(external_usage["overrides"][0]["value"], "2s");
}

TEST(ScenarioEditorSharedDefinitions, LocalDefinitionsAndUsagesResolveExternalDefinitions)
{
    TemporaryDirectory directory;
    write_text(directory.path() / "shared.yaml", shared_common_yaml);
    const auto scenario_file = directory.path() / "scenario.yaml";
    write_text(scenario_file, R"(
schema_version: 2
shared_definitions: shared.yaml
definitions:
  conditions:
    local:
      condition:
        use: wait
        with:
          duration: 3s
start_condition:
  use: local
splits: []
)");
    auto session = open_editor_session(scenario_file);
    const auto state = editor_state_json(session);

    const auto local = find_definition(state, "conditions", "local");
    EXPECT_EQ(local["read_only"], false);
    EXPECT_EQ(local["external"], false);
    EXPECT_EQ(local["condition_resolved"]["duration"], "3s");
    const auto wait = find_definition(state, "conditions", "wait");
    EXPECT_EQ(wait["read_only"], true);
    EXPECT_EQ(wait["external"], true);

    const auto local_usage = find_usage(
        state,
        path({"definitions", "conditions", "local"})
    );
    EXPECT_EQ(local_usage["name"], "wait");
    EXPECT_EQ(local_usage["read_only"], false);
    EXPECT_EQ(local_usage["resolved"]["duration"], "3s");
    ASSERT_EQ(local_usage["overrides"].size(), 1U);
    EXPECT_EQ(local_usage["overrides"][0]["default"], "1s");
    EXPECT_EQ(local_usage["overrides"][0]["value"], "3s");

    const auto start = find_usage(state, path({"start_condition"}));
    EXPECT_EQ(start["name"], "local");
    EXPECT_EQ(start["read_only"], false);
    EXPECT_EQ(start["resolved"]["duration"], "3s");
}

TEST(ScenarioEditorSharedDefinitions, RejectsMutationsOfExternalDefinitionsWithoutHistory)
{
    TemporaryDirectory directory;
    write_text(directory.path() / "shared.yaml", shared_read_only_yaml);
    const auto scenario_file = directory.path() / "scenario.yaml";
    write_text(scenario_file, R"(
schema_version: 2
shared_definitions: shared.yaml
definitions:
  conditions:
    local_alias:
      condition:
        use: ext_parent
    local_usage:
      condition:
        use: ext_cond
        with:
          duration: 3s
start_condition:
  use: ext_cond
  with:
    duration: 2s
splits:
  - rules:
      - condition:
          type: detected
          minimum_score: 0.9
          detector:
            use: ext_det
        action: split
)");
    auto session = open_editor_session(scenario_file);
    const auto before = editor_state_json(session);

    struct RejectedCommand {
        nlohmann::json command;
        std::string_view expected;
    };
    const std::vector<RejectedCommand> rejected{
        {
            {
                {"type", "set_value"},
                {"path", path({"definitions", "conditions", "ext_cond", "condition", "duration"})},
                {"value", "5s"},
            },
            "read-only",
        },
        {
            {
                {"type", "set_setting"},
                {"path", path({"definitions", "conditions", "ext_cond", "condition"})},
                {"key", "duration"},
                {"value", "5s"},
            },
            "read-only",
        },
        {
            {
                {"type", "set_condition_type"},
                {"path", path({"definitions", "conditions", "ext_cond", "condition"})},
                {"value", "elapsed"},
            },
            "read-only",
        },
        {
            {
                {"type", "remove_setting"},
                {"path", path({"definitions", "conditions", "ext_cond", "condition"})},
                {"key", "duration"},
            },
            "read-only",
        },
        {
            {
                {"type", "set_detector_type"},
                {"path", path({"definitions", "detectors", "ext_det", "detector"})},
                {"value", "color_range"},
            },
            "read-only",
        },
        {
            {
                {"type", "set_setting"},
                {"path", path({"definitions", "detectors", "ext_det", "detector"})},
                {"key", "lower"},
                {"value", nlohmann::json::array({0, 0, 0})},
            },
            "read-only",
        },
        {
            {
                {"type", "use_condition"},
                {"path", path({"definitions", "conditions", "ext_list", "condition", "conditions", 0})},
                {"name", "ext_cond"},
            },
            "read-only",
        },
        {
            {
                {"type", "inline_condition"},
                {"path", path({"definitions", "conditions", "ext_list", "condition", "conditions", 0})},
            },
            "read-only",
        },
        {
            {
                {"type", "use_detector"},
                {"path", path({"definitions", "conditions", "ext_list", "condition", "conditions", 0})},
                {"name", "ext_det"},
            },
            "read-only",
        },
        {
            {
                {"type", "inline_detector"},
                {"path", path({"definitions", "conditions", "ext_detect", "condition", "detector"})},
            },
            "read-only",
        },
        {
            {
                {"type", "extract_condition_definition"},
                {"path", path({"definitions", "conditions", "ext_list", "condition", "conditions", 0})},
                {"name", "extracted"},
            },
            "read-only",
        },
        {
            {
                {"type", "expose_parameter"},
                {"kind", "condition"},
                {"name", "ext_cond"},
                {"setting_path", path({"duration"})},
            },
            "read-only",
        },
        {
            {
                {"type", "unexpose_parameter"},
                {"kind", "condition"},
                {"name", "ext_cond"},
                {"setting_path", path({"duration"})},
            },
            "read-only",
        },
        {
            {
                {"type", "set_definition_setting"},
                {"kind", "condition"},
                {"name", "ext_cond"},
                {"setting_path", path({"duration"})},
                {"value", "4s"},
            },
            "read-only",
        },
        {
            {
                {"type", "remove_definition_setting"},
                {"kind", "condition"},
                {"name", "ext_cond"},
                {"setting_path", path({"duration"})},
            },
            "read-only",
        },
        {
            {
                {"type", "expose_parameter"},
                {"kind", "detector"},
                {"name", "ext_det"},
                {"setting_path", path({"lower"})},
            },
            "read-only",
        },
        {
            {
                {"type", "set_definition_setting"},
                {"kind", "detector"},
                {"name", "ext_det"},
                {"setting_path", path({"lower"})},
                {"value", nlohmann::json::array({0, 0, 0})},
            },
            "read-only",
        },
        {
            {
                {"type", "set_usage_setting"},
                {"path", path({"definitions", "conditions", "ext_usage", "condition"})},
                {"setting_path", path({"duration"})},
                {"value", "4s"},
            },
            "read-only",
        },
        {
            {
                {"type", "reset_usage_setting"},
                {"path", path({"definitions", "conditions", "ext_usage", "condition"})},
                {"setting_path", path({"duration"})},
            },
            "read-only",
        },
        {
            {
                {"type", "set_detector_usage_setting"},
                {"path", path({"definitions", "conditions", "ext_detect", "condition", "detector"})},
                {"setting_path", path({"lower"})},
                {"value", nlohmann::json::array({0, 0, 0})},
            },
            "read-only",
        },
        {
            {
                {"type", "reset_detector_usage_setting"},
                {"path", path({"definitions", "conditions", "ext_detect", "condition", "detector"})},
                {"setting_path", path({"lower"})},
            },
            "read-only",
        },
        {
            {
                {"type", "expose_parameter"},
                {"kind", "condition"},
                {"name", "local_alias"},
                {"setting_path", path({"duration"})},
            },
            "read-only",
        },
        {
            {
                {"type", "create_condition_definition"},
                {"name", "ext_cond"},
                {"value", nlohmann::json{{"type", "elapsed"}, {"duration", "1s"}}},
            },
            "already exists",
        },
        {
            {
                {"type", "create_detector_definition"},
                {"name", "ext_det"},
                {"value", nlohmann::json{{"type", "mean_brightness"}}},
            },
            "already exists",
        },
        {
            {
                {"type", "rename_condition_definition"},
                {"from", "ext_cond"},
                {"to", "renamed_external"},
            },
            "read-only",
        },
        {
            {
                {"type", "rename_detector_definition"},
                {"from", "ext_det"},
                {"to", "renamed_external_detector"},
            },
            "read-only",
        },
        {
            {
                {"type", "rename_condition_definition"},
                {"from", "local_usage"},
                {"to", "ext_cond"},
            },
            "already exists",
        },
        {
            {
                {"type", "delete_condition_definition"},
                {"name", "ext_cond"},
            },
            "read-only",
        },
        {
            {
                {"type", "delete_detector_definition"},
                {"name", "ext_det"},
            },
            "read-only",
        },
    };

    for (const auto& item : rejected) {
        const auto description = item.command.dump();
        try {
            apply_editor_command(session, item.command);
            FAIL() << "expected command rejection: " << description;
        } catch (const ScenarioEditorError& error) {
            EXPECT_NE(
                std::string_view{error.what()}.find(item.expected),
                std::string_view::npos
            ) << description << ": " << error.what();
        }
        EXPECT_EQ(editor_state_json(session), before) << description;
    }
    EXPECT_TRUE(session.undo_stack.empty());
    EXPECT_TRUE(session.redo_stack.empty());
}

TEST(ScenarioEditorSharedDefinitions, AllowsUsageOverridesAndLocalEditsAroundExternalDefinitions)
{
    TemporaryDirectory directory;
    write_text(directory.path() / "shared.yaml", shared_read_only_yaml);
    const auto scenario_file = directory.path() / "scenario.yaml";
    write_text(scenario_file, R"(
schema_version: 2
shared_definitions: shared.yaml
definitions:
  conditions:
    local_usage:
      condition:
        use: ext_cond
        with:
          duration: 3s
start_condition:
  use: ext_cond
  with:
    duration: 2s
splits: []
)");
    auto session = open_editor_session(scenario_file);

    apply_editor_command(session, nlohmann::json{
        {"type", "set_usage_setting"},
        {"path", path({"start_condition"})},
        {"setting_path", path({"duration"})},
        {"value", "5s"},
    });
    EXPECT_EQ(
        scalar_setting(
            resolved_condition(session.document, session.document.start_condition->value),
            "duration"
        ),
        "5s"
    );
    apply_editor_command(session, nlohmann::json{
        {"type", "reset_usage_setting"},
        {"path", path({"start_condition"})},
        {"setting_path", path({"duration"})},
    });
    EXPECT_EQ(
        scalar_setting(
            resolved_condition(session.document, session.document.start_condition->value),
            "duration"
        ),
        "1s"
    );

    apply_editor_command(session, nlohmann::json{
        {"type", "expose_parameter"},
        {"kind", "condition"},
        {"name", "local_usage"},
        {"setting_path", path({"duration"})},
    });
    auto* local_usage = find_condition_definition(session.document, "local_usage");
    ASSERT_NE(local_usage, nullptr);
    EXPECT_EQ(local_usage->parameters.size(), 1U);
    apply_editor_command(session, nlohmann::json{
        {"type", "set_definition_setting"},
        {"kind", "condition"},
        {"name", "local_usage"},
        {"setting_path", path({"duration"})},
        {"value", "6s"},
    });
    EXPECT_EQ(
        scalar_setting(
            resolved_condition(
                session.document,
                Value::make_mapping({{"use", Value::make_scalar("local_usage")}})
            ),
            "duration"
        ),
        "6s"
    );

    apply_editor_command(session, nlohmann::json{
        {"type", "create_condition_definition"},
        {"name", "new_local"},
        {"value", nlohmann::json{{"type", "elapsed"}, {"duration", "1s"}}},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "rename_condition_definition"},
        {"from", "new_local"},
        {"to", "renamed_local"},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "delete_condition_definition"},
        {"name", "renamed_local"},
    });

    apply_editor_command(session, nlohmann::json{
        {"type", "set_value"},
        {"path", path({"start_condition"})},
        {"value", nlohmann::json{
            {"type", "detected"},
            {"minimum_score", 0.5},
            {"detector", nlohmann::json{{"type", "mean_brightness"}}},
        }},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "use_detector"},
        {"path", path({"start_condition", "detector"})},
        {"name", "ext_det"},
    });
    EXPECT_EQ(
        session.document.start_condition->value.find("detector")->find("use")->scalar,
        "ext_det"
    );
    EXPECT_NO_THROW((void)editor_state_json(session));
}

TEST(ScenarioEditorSharedDefinitions, ReportsImportAndLoadErrors)
{
    TemporaryDirectory directory;
    const auto scenario_file = directory.path() / "scenario.yaml";
    write_text(scenario_file, R"(
schema_version: 2
shared_definitions: shared.yaml
start_condition: {type: elapsed, duration: 1s}
splits: []
)");
    EXPECT_THROW(
        (void)import_scenario_yaml(read_text(scenario_file), "memory.yaml"),
        ScenarioEditorError
    );
    try {
        (void)import_scenario_yaml(read_text(scenario_file), "memory.yaml");
    } catch (const ScenarioEditorError& error) {
        EXPECT_NE(
            std::string_view{error.what()}.find("in-memory scenario"),
            std::string_view::npos
        ) << error.what();
    }
    try {
        (void)load_scenario_document(scenario_file);
        FAIL() << "expected missing shared definitions error";
    } catch (const ScenarioEditorError& error) {
        EXPECT_NE(
            std::string_view{error.what()}.find("shared definitions file"),
            std::string_view::npos
        ) << error.what();
    }

    write_text(directory.path() / "shared.txt", "schema_version: 2\ndefinitions: {}\n");
    write_text(scenario_file, R"(
schema_version: 2
shared_definitions: shared.txt
start_condition: {type: elapsed, duration: 1s}
splits: []
)");
    try {
        (void)load_scenario_document(scenario_file);
        FAIL() << "expected non-YAML shared definitions error";
    } catch (const ScenarioEditorError& error) {
        EXPECT_NE(
            std::string_view{error.what()}.find("must be a .yaml or .yml file"),
            std::string_view::npos
        ) << error.what();
    }

    write_text(directory.path() / "nested.yaml", R"(
schema_version: 2
shared_definitions: other.yaml
definitions:
  conditions:
    nested:
      condition: {type: elapsed, duration: 1s}
)");
    write_text(scenario_file, R"(
schema_version: 2
shared_definitions: nested.yaml
start_condition: {type: elapsed, duration: 1s}
splits: []
)");
    try {
        (void)load_scenario_document(scenario_file);
        FAIL() << "expected nested shared definitions error";
    } catch (const ScenarioEditorError& error) {
        EXPECT_NE(
            std::string_view{error.what()}.find(
                "cannot reference another shared definitions file"
            ),
            std::string_view::npos
        ) << error.what();
    }

    write_text(directory.path() / "duplicate.yaml", R"(
schema_version: 2
definitions:
  conditions:
    wait:
      condition: {type: elapsed, duration: 1s}
)");
    write_text(scenario_file, R"(
schema_version: 2
shared_definitions: duplicate.yaml
definitions:
  conditions:
    wait:
      condition: {type: elapsed, duration: 2s}
start_condition: {use: wait}
splits: []
)");
    try {
        (void)load_scenario_document(scenario_file);
        FAIL() << "expected duplicate definition error";
    } catch (const ScenarioEditorError& error) {
        EXPECT_NE(
            std::string_view{error.what()}.find("condition definition is duplicated: wait"),
            std::string_view::npos
        ) << error.what();
    }

    write_text(directory.path() / "uses_local.yaml", R"(
schema_version: 2
definitions:
  conditions:
    remote:
      condition: {use: local_only}
)");
    write_text(scenario_file, R"(
schema_version: 2
shared_definitions: uses_local.yaml
definitions:
  conditions:
    local_only:
      condition: {type: elapsed, duration: 1s}
start_condition: {use: remote}
splits: []
)");
    try {
        (void)load_scenario_document(scenario_file);
        FAIL() << "expected external definition validation error";
    } catch (const ScenarioEditorError& error) {
        EXPECT_NE(
            std::string_view{error.what()}.find(
                "condition definition was not found: local_only"
            ),
            std::string_view::npos
        ) << error.what();
    }
}

TEST(ScenarioEditorSharedDefinitions, ResolvesAbsoluteSharedDefinitionsPath)
{
    TemporaryDirectory directory;
    const auto shared_file = directory.path() / "shared.yaml";
    write_text(shared_file, shared_common_yaml);
    const auto scenario_file = directory.path() / "scenario.yaml";
    write_text(
        scenario_file,
        "schema_version: 2\n"
        "shared_definitions: '" + path_to_utf8(shared_file) + "'\n"
        "start_condition: {use: wait}\n"
        "splits: []\n"
    );
    const auto document = load_scenario_document(scenario_file);
    ASSERT_TRUE(document.start_condition.has_value());
    EXPECT_EQ(
        scalar_setting(
            resolved_condition(document, document.start_condition->value),
            "duration"
        ),
        "1s"
    );
}

TEST(ScenarioEditorSharedDefinitions, ValidatesAssetReferencesInReferencedDefinitions)
{
    TemporaryDirectory directory;
    ScenarioWorkspace workspace;
    workspace.open(directory.path());
    write_image(workspace.asset_directory() / "ok.png");
    write_image(workspace.asset_directory() / "repaired.png");
    const auto shared_file = directory.path() / "shared.yaml";
    const std::string ok_shared_text = R"(
schema_version: 2
definitions:
  detectors:
    reference_detector:
      detector:
        type: template_match
        reference: Asset/ok.png
)";
    const std::string missing_shared_text = R"(
schema_version: 2
definitions:
  detectors:
    reference_detector:
      detector:
        type: template_match
        reference: Asset/missing.png
)";
    const std::string repaired_shared_text = R"(
schema_version: 2
definitions:
  detectors:
    reference_detector:
      detector:
        type: template_match
        reference: Asset/repaired.png
)";
    write_text(shared_file, ok_shared_text);
    const auto scenario_file = directory.path() / "scenario.yaml";
    const std::string scenario_text = R"(
schema_version: 2
shared_definitions: shared.yaml
start_condition: {type: elapsed, duration: 1s}
splits: []
)";
    write_text(scenario_file, scenario_text);
    auto session = open_editor_session(scenario_file, workspace.root());
    apply_editor_command(session, nlohmann::json{
        {"type", "set_value"},
        {"path", path({"start_condition", "duration"})},
        {"value", "2s"},
    });
    const auto original_path = session.path;
    ASSERT_TRUE(session.dirty);

    write_text(shared_file, missing_shared_text);
    try {
        save_editor_session(session, scenario_file);
        FAIL() << "expected invalid external asset reference error";
    } catch (const ScenarioEditorError& error) {
        EXPECT_NE(
            std::string_view{error.what()}.find("Asset/missing.png"),
            std::string_view::npos
        ) << error.what();
    }
    EXPECT_EQ(read_text(scenario_file), scenario_text);
    EXPECT_EQ(session.path, original_path);
    EXPECT_TRUE(session.dirty);

    write_text(shared_file, repaired_shared_text);
    EXPECT_NO_THROW(save_editor_session(session, scenario_file));
    EXPECT_FALSE(session.dirty);
    EXPECT_EQ(read_text(shared_file), repaired_shared_text);
    const auto saved = load_scenario_document(scenario_file);
    ASSERT_TRUE(saved.start_condition.has_value());
    EXPECT_EQ(
        scalar_setting(resolved_condition(saved, saved.start_condition->value), "duration"),
        "2s"
    );
}

TEST(ScenarioEditorSharedDefinitions, SavesWorkspaceSessionAfterReferencedAssetIsRepaired)
{
    TemporaryDirectory directory;
    ScenarioWorkspace workspace;
    workspace.open(directory.path());
    write_image(workspace.asset_directory() / "ok.png");
    const auto shared_file = directory.path() / "shared.yaml";
    write_text(shared_file, R"(
schema_version: 2
definitions:
  detectors:
    reference_detector:
      detector:
        type: template_match
        reference: Asset/missing.png
)");
    const auto scenario_file = directory.path() / "scenario.yaml";
    write_text(scenario_file, R"(
schema_version: 2
shared_definitions: shared.yaml
definitions:
  conditions:
    checks_reference:
      condition:
        type: detected
        minimum_score: 0.5
        detector:
          use: reference_detector
start_condition: {type: elapsed, duration: 1s}
splits: []
)");
    auto session = open_editor_session(scenario_file, workspace.root());
    apply_editor_command(session, nlohmann::json{
        {"type", "set_value"},
        {"path", path({"start_condition", "duration"})},
        {"value", "2s"},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "set_value"},
        {"path", path({"start_condition", "duration"})},
        {"value", "3s"},
    });
    apply_editor_command(session, nlohmann::json{{"type", "undo"}});
    ASSERT_TRUE(session.dirty);

    write_text(shared_file, R"(
schema_version: 2
definitions:
  detectors:
    reference_detector:
      detector:
        type: template_match
        reference: Asset/ok.png
)");

    EXPECT_NO_THROW(save_editor_session(session, scenario_file));
    EXPECT_FALSE(session.dirty);

    const auto expect_repaired_reference = [&]() {
        const auto resolved = resolved_detector(
            session.document,
            Value::make_mapping({{"use", Value::make_scalar("reference_detector")}})
        );
        EXPECT_EQ(scalar_setting(resolved, "reference"), "Asset/ok.png");
        const auto state = editor_state_json(session);
        const auto detector = find_definition(state, "detectors", "reference_detector");
        EXPECT_EQ(detector["detector_resolved"]["reference"], "Asset/ok.png");
        const auto condition = find_definition(state, "conditions", "checks_reference");
        EXPECT_EQ(
            condition["condition_resolved"]["detector"]["reference"],
            "Asset/ok.png"
        );
    };
    expect_repaired_reference();

    apply_editor_command(session, nlohmann::json{{"type", "undo"}});
    ASSERT_TRUE(session.document.start_condition.has_value());
    EXPECT_EQ(
        scalar_setting(
            resolved_condition(session.document, session.document.start_condition->value),
            "duration"
        ),
        "1s"
    );
    expect_repaired_reference();
    apply_editor_command(session, nlohmann::json{{"type", "redo"}});
    EXPECT_EQ(
        scalar_setting(
            resolved_condition(session.document, session.document.start_condition->value),
            "duration"
        ),
        "2s"
    );
    expect_repaired_reference();
    apply_editor_command(session, nlohmann::json{{"type", "redo"}});
    EXPECT_EQ(
        scalar_setting(
            resolved_condition(session.document, session.document.start_condition->value),
            "duration"
        ),
        "3s"
    );
    expect_repaired_reference();

    apply_editor_command(session, nlohmann::json{
        {"type", "inline_detector"},
        {"path", path({"definitions", "conditions", "checks_reference", "detector"})},
    });
    ASSERT_EQ(session.document.definitions.conditions.size(), 1U);
    const auto* inlined = session.document.definitions.conditions[0].condition.find("detector");
    ASSERT_NE(inlined, nullptr);
    ASSERT_TRUE(inlined->is_mapping());
    EXPECT_EQ(scalar_setting(*inlined, "reference"), "Asset/ok.png");
    EXPECT_EQ(inlined->find("use"), nullptr);
    EXPECT_TRUE(session.dirty);

    EXPECT_NO_THROW(save_editor_session(session, scenario_file));
    EXPECT_FALSE(session.dirty);
    const auto saved = load_scenario_document(scenario_file);
    ASSERT_TRUE(saved.start_condition.has_value());
    EXPECT_EQ(
        scalar_setting(resolved_condition(saved, saved.start_condition->value), "duration"),
        "3s"
    );
    const auto saved_condition = resolved_condition(
        saved,
        Value::make_mapping({{"use", Value::make_scalar("checks_reference")}})
    );
    const auto* saved_detector = saved_condition.find("detector");
    ASSERT_NE(saved_detector, nullptr);
    ASSERT_TRUE(saved_detector->is_mapping());
    EXPECT_EQ(scalar_setting(*saved_detector, "reference"), "Asset/ok.png");
}

TEST(ScenarioEditorSharedDefinitions, DropsIncompatibleUndoSnapshotWhenSaveRefreshesDefinitions)
{
    TemporaryDirectory directory;
    const auto shared_file = directory.path() / "shared.yaml";
    const auto scenario_file = directory.path() / "scenario.yaml";
    write_text(shared_file, R"(
schema_version: 2
definitions:
  conditions:
    wait:
      parameters:
        duration: 5s
      condition:
        type: elapsed
        duration: {param: duration}
)");
    write_text(scenario_file, R"(
schema_version: 2
shared_definitions: shared.yaml
start_condition: {type: elapsed, duration: 1s}
splits: []
)");
    auto session = open_editor_session(scenario_file);
    apply_editor_command(session, nlohmann::json{
        {"type", "set_value"},
        {"path", path({"start_condition", "duration"})},
        {"value", "2s"},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "use_condition"},
        {"path", path({"start_condition"})},
        {"name", "wait"},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "inline_condition"},
        {"path", path({"start_condition"})},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "set_value"},
        {"path", path({"start_condition", "duration"})},
        {"value", "4s"},
    });

    write_text(shared_file, R"(
schema_version: 2
definitions:
  conditions:
    fallback:
      condition:
        type: elapsed
        duration: 1s
)");
    EXPECT_NO_THROW(save_editor_session(session, scenario_file));
    EXPECT_FALSE(session.dirty);
    EXPECT_EQ(session.undo_stack.size(), 3U);

    const auto current_duration = [&]() {
        return scalar_setting(
            resolved_condition(session.document, session.document.start_condition->value),
            "duration"
        );
    };
    EXPECT_NO_THROW((void)editor_state_json(session));
    const auto state = editor_state_json(session);
    EXPECT_TRUE(state["canUndo"]);
    EXPECT_FALSE(state["canRedo"]);

    apply_editor_command(session, nlohmann::json{{"type", "undo"}});
    EXPECT_EQ(current_duration(), "5s");
    EXPECT_NO_THROW((void)editor_state_json(session));
    apply_editor_command(session, nlohmann::json{{"type", "undo"}});
    EXPECT_EQ(current_duration(), "2s");
    apply_editor_command(session, nlohmann::json{{"type", "undo"}});
    EXPECT_EQ(current_duration(), "1s");
    EXPECT_NO_THROW((void)editor_state_json(session));
    EXPECT_THROW(
        apply_editor_command(session, nlohmann::json{{"type", "undo"}}),
        ScenarioEditorError
    );
}

TEST(ScenarioEditorSharedDefinitions, DropsIncompatibleRedoSnapshotWhenSaveRefreshesDefinitions)
{
    TemporaryDirectory directory;
    const auto shared_file = directory.path() / "shared.yaml";
    const auto scenario_file = directory.path() / "scenario.yaml";
    write_text(shared_file, R"(
schema_version: 2
definitions:
  conditions:
    wait:
      parameters:
        duration: 5s
      condition:
        type: elapsed
        duration: {param: duration}
)");
    write_text(scenario_file, R"(
schema_version: 2
shared_definitions: shared.yaml
start_condition: {type: elapsed, duration: 1s}
splits: []
)");
    auto session = open_editor_session(scenario_file);
    apply_editor_command(session, nlohmann::json{
        {"type", "set_value"},
        {"path", path({"start_condition", "duration"})},
        {"value", "2s"},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "use_condition"},
        {"path", path({"start_condition"})},
        {"name", "wait"},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "inline_condition"},
        {"path", path({"start_condition"})},
    });
    apply_editor_command(session, nlohmann::json{{"type", "undo"}});
    apply_editor_command(session, nlohmann::json{{"type", "undo"}});
    ASSERT_EQ(session.redo_stack.size(), 2U);

    write_text(shared_file, R"(
schema_version: 2
definitions:
  conditions:
    fallback:
      condition:
        type: elapsed
        duration: 1s
)");
    EXPECT_NO_THROW(save_editor_session(session, scenario_file));
    EXPECT_FALSE(session.dirty);
    EXPECT_EQ(session.redo_stack.size(), 1U);

    const auto current_duration = [&]() {
        return scalar_setting(
            resolved_condition(session.document, session.document.start_condition->value),
            "duration"
        );
    };
    EXPECT_EQ(current_duration(), "2s");
    EXPECT_NO_THROW((void)editor_state_json(session));
    const auto state = editor_state_json(session);
    EXPECT_TRUE(state["canUndo"]);
    EXPECT_TRUE(state["canRedo"]);

    apply_editor_command(session, nlohmann::json{{"type", "redo"}});
    EXPECT_EQ(current_duration(), "5s");
    EXPECT_NO_THROW((void)editor_state_json(session));
    EXPECT_FALSE(editor_state_json(session)["canRedo"]);
    EXPECT_THROW(
        apply_editor_command(session, nlohmann::json{{"type", "redo"}}),
        ScenarioEditorError
    );
}

TEST(ScenarioEditorSharedDefinitions, ComparesEquivalentAliasesWhenPruningHistory)
{
    TemporaryDirectory directory;
    const auto shared_file = directory.path() / "shared.yaml";
    const auto scenario_file = directory.path() / "scenario.yaml";
    write_text(shared_file, R"(
schema_version: 2
definitions:
  conditions:
    wait:
      parameters:
        duration: 1s
      condition:
        type: elapsed
        duration: {param: duration}
    removable:
      parameters:
        duration: 2s
      condition:
        type: elapsed
        duration: {param: duration}
)");
    write_text(scenario_file, R"(
schema_version: 2
shared_definitions: ./shared.yaml
start_condition:
  use: removable
  with:
    duration: 3s
splits: []
)");

    auto session = open_editor_session(scenario_file);
    ASSERT_TRUE(session.document.shared_definitions.has_value());
    EXPECT_EQ(*session.document.shared_definitions, "./shared.yaml");
    apply_editor_command(session, nlohmann::json{
        {"type", "use_condition"},
        {"path", path({"start_condition"})},
        {"name", "wait"},
    });
    set_shared_definitions(session, shared_file);
    ASSERT_TRUE(session.document.shared_definitions.has_value());
    EXPECT_EQ(*session.document.shared_definitions, "shared.yaml");
    ASSERT_EQ(session.undo_stack.size(), 2U);

    write_text(shared_file, R"(
schema_version: 2
definitions:
  conditions:
    wait:
      parameters:
        duration: 5s
      condition:
        type: elapsed
        duration: {param: duration}
)");
    EXPECT_NO_THROW(save_editor_session(session, scenario_file));
    EXPECT_FALSE(session.dirty);
    ASSERT_EQ(session.undo_stack.size(), 1U);

    undo_editor(session);
    ASSERT_TRUE(session.document.shared_definitions.has_value());
    EXPECT_EQ(*session.document.shared_definitions, "./shared.yaml");
    EXPECT_EQ(
        find_definition(editor_state_json(session), "conditions", "wait")
            ["condition_resolved"]["duration"],
        "5s"
    );
    EXPECT_THROW(undo_editor(session), ScenarioEditorError);

    redo_editor(session);
    ASSERT_TRUE(session.document.shared_definitions.has_value());
    EXPECT_EQ(*session.document.shared_definitions, "shared.yaml");
    EXPECT_EQ(
        find_definition(editor_state_json(session), "conditions", "wait")
            ["condition_resolved"]["duration"],
        "5s"
    );
}

TEST(ScenarioEditorSharedDefinitions, RebasesHistoricalReferencesWhenStandaloneSessionMoves)
{
    TemporaryDirectory directory;
    const auto source = directory.path() / "source";
    const auto destination = directory.path() / "destination";
    std::filesystem::create_directories(source);
    std::filesystem::create_directories(destination);
    const auto source_shared = source / "shared.yaml";
    const auto destination_shared = destination / "shared.yaml";
    write_text(source_shared, R"(
schema_version: 2
definitions:
  conditions:
    wait:
      parameters:
        duration: 5s
      condition:
        type: elapsed
        duration: {param: duration}
)");
    write_text(destination_shared, R"(
schema_version: 2
definitions:
  conditions:
    wait:
      parameters:
        duration: 9s
      condition:
        type: elapsed
        duration: {param: duration}
)");

    auto session = new_editor_session(source);
    set_shared_definitions(session, source_shared);
    ASSERT_TRUE(session.document.shared_definitions.has_value());
    EXPECT_EQ(*session.document.shared_definitions, "shared.yaml");
    apply_editor_command(session, nlohmann::json{
        {"type", "use_condition"},
        {"path", path({"start_condition"})},
        {"name", "wait"},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "inline_condition"},
        {"path", path({"start_condition"})},
    });
    clear_shared_definitions(session);
    ASSERT_FALSE(session.document.shared_definitions.has_value());
    session.workspace_root.clear();

    const auto destination_scenario = destination / "scenario.yaml";
    EXPECT_NO_THROW(save_editor_session(session, destination_scenario));
    undo_editor(session);
    ASSERT_TRUE(session.document.shared_definitions.has_value());
    EXPECT_NE(session.document.shared_definitions, "shared.yaml");

    EXPECT_NO_THROW(save_editor_session(session, destination_scenario));
    EXPECT_EQ(
        find_definition(editor_state_json(session), "conditions", "wait")
            ["condition_resolved"]["duration"],
        "5s"
    );
    const auto saved = load_scenario_document(destination_scenario);
    EXPECT_EQ(
        resolved_condition(
            saved,
            Value::make_mapping({{"use", Value::make_scalar("wait")}})
        ).find("duration")->scalar,
        "5s"
    );
}

TEST(ScenarioEditorSharedDefinitions, PreservesPickedDefinitionsInUndoAcrossSave)
{
    TemporaryDirectory directory;
    const auto first_file = directory.path() / "first.yaml";
    const auto scenario_file = directory.path() / "scenario.yaml";
    write_text(first_file, shared_common_yaml);
    write_text(scenario_file, R"(
schema_version: 2
start_condition: {type: elapsed, duration: 1s}
splits: []
)");
    auto session = open_editor_session(scenario_file);
    set_shared_definitions(session, first_file);
    ASSERT_TRUE(session.document.shared_definitions.has_value());
    EXPECT_EQ(*session.document.shared_definitions, "first.yaml");

    EXPECT_NO_THROW(save_editor_session(session, scenario_file));
    undo_editor(session);
    EXPECT_FALSE(session.document.shared_definitions.has_value());
    EXPECT_TRUE(session.document.external_definitions.conditions.empty());
    EXPECT_NO_THROW((void)editor_state_json(session));

    redo_editor(session);
    ASSERT_TRUE(session.document.shared_definitions.has_value());
    EXPECT_EQ(*session.document.shared_definitions, "first.yaml");
    EXPECT_EQ(
        find_definition(editor_state_json(session), "conditions", "wait")
            ["condition_resolved"]["duration"],
        "1s"
    );
}

TEST(ScenarioEditorSharedDefinitions, PreservesChangedDefinitionsInUndoAcrossSave)
{
    TemporaryDirectory directory;
    const auto first_file = directory.path() / "first.yaml";
    const auto second_file = directory.path() / "second.yaml";
    const auto scenario_file = directory.path() / "scenario.yaml";
    write_text(first_file, shared_common_yaml);
    write_text(second_file, R"(
schema_version: 2
definitions:
  conditions:
    wait:
      condition:
        type: elapsed
        duration: 5s
)");
    write_text(scenario_file, R"(
schema_version: 2
start_condition: {type: elapsed, duration: 1s}
splits: []
)");
    auto session = open_editor_session(scenario_file);
    set_shared_definitions(session, first_file);
    set_shared_definitions(session, second_file);
    ASSERT_TRUE(session.document.shared_definitions.has_value());
    EXPECT_EQ(*session.document.shared_definitions, "second.yaml");

    EXPECT_NO_THROW(save_editor_session(session, scenario_file));
    undo_editor(session);
    ASSERT_TRUE(session.document.shared_definitions.has_value());
    EXPECT_EQ(*session.document.shared_definitions, "first.yaml");
    EXPECT_EQ(
        find_definition(editor_state_json(session), "conditions", "wait")
            ["condition_resolved"]["duration"],
        "1s"
    );

    redo_editor(session);
    ASSERT_TRUE(session.document.shared_definitions.has_value());
    EXPECT_EQ(*session.document.shared_definitions, "second.yaml");
    EXPECT_EQ(
        find_definition(editor_state_json(session), "conditions", "wait")
            ["condition_resolved"]["duration"],
        "5s"
    );
}

TEST(ScenarioEditorSharedDefinitions, PreservesClearedDefinitionsInUndoAcrossSave)
{
    TemporaryDirectory directory;
    const auto first_file = directory.path() / "first.yaml";
    const auto scenario_file = directory.path() / "scenario.yaml";
    write_text(first_file, shared_common_yaml);
    write_text(scenario_file, R"(
schema_version: 2
start_condition: {type: elapsed, duration: 1s}
splits: []
)");
    auto session = open_editor_session(scenario_file);
    set_shared_definitions(session, first_file);
    clear_shared_definitions(session);
    EXPECT_FALSE(session.document.shared_definitions.has_value());

    EXPECT_NO_THROW(save_editor_session(session, scenario_file));
    undo_editor(session);
    ASSERT_TRUE(session.document.shared_definitions.has_value());
    EXPECT_EQ(*session.document.shared_definitions, "first.yaml");
    EXPECT_EQ(
        find_definition(editor_state_json(session), "conditions", "wait")
            ["condition_resolved"]["duration"],
        "1s"
    );

    redo_editor(session);
    EXPECT_FALSE(session.document.shared_definitions.has_value());
    EXPECT_TRUE(session.document.external_definitions.conditions.empty());
}

TEST(ScenarioEditorSharedDefinitions, PreservesPendingRedoAcrossSave)
{
    TemporaryDirectory directory;
    const auto first_file = directory.path() / "first.yaml";
    const auto scenario_file = directory.path() / "scenario.yaml";
    write_text(first_file, shared_common_yaml);
    write_text(scenario_file, R"(
schema_version: 2
start_condition: {type: elapsed, duration: 1s}
splits: []
)");
    auto session = open_editor_session(scenario_file);
    set_shared_definitions(session, first_file);
    undo_editor(session);
    ASSERT_TRUE(session.redo_stack.size() == 1U);
    EXPECT_FALSE(session.document.shared_definitions.has_value());

    EXPECT_NO_THROW(save_editor_session(session, scenario_file));
    ASSERT_EQ(session.redo_stack.size(), 1U);
    redo_editor(session);
    ASSERT_TRUE(session.document.shared_definitions.has_value());
    EXPECT_EQ(*session.document.shared_definitions, "first.yaml");
    EXPECT_EQ(
        find_definition(editor_state_json(session), "conditions", "wait")
            ["condition_resolved"]["duration"],
        "1s"
    );
}

TEST(ScenarioEditorSharedDefinitions, PreservesDuplicateSplitIdentityInHistoryAcrossSave)
{
    TemporaryDirectory directory;
    const auto shared_file = directory.path() / "shared.yaml";
    const auto scenario_file = directory.path() / "scenario.yaml";
    write_text(shared_file, R"(
schema_version: 2
definitions:
  conditions:
    wait:
      condition:
        type: elapsed
        duration: 1s
)");
    write_text(scenario_file, R"(
schema_version: 2
shared_definitions: shared.yaml
start_condition: {type: elapsed, duration: 1s}
splits:
  - rules: []
  - rules: []
)");
    auto session = open_editor_session(scenario_file);
    ASSERT_EQ(
        session.document.split_ids,
        (std::vector<std::uint64_t>{1, 2})
    );
    apply_editor_command(session, nlohmann::json{
        {"type", "add_split"},
        {"index", 2},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "move_split"},
        {"from", 2},
        {"to", 0},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "use_condition"},
        {"path", path({"start_condition"})},
        {"name", "wait"},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "inline_condition"},
        {"path", path({"start_condition"})},
    });
    ASSERT_EQ(session.undo_stack.size(), 4U);

    write_text(shared_file, R"(
schema_version: 2
definitions:
  conditions:
    fallback:
      condition:
        type: elapsed
        duration: 1s
)");
    EXPECT_NO_THROW(save_editor_session(session, scenario_file));
    EXPECT_EQ(session.undo_stack.size(), 3U);
    EXPECT_EQ(
        session.document.split_ids,
        (std::vector<std::uint64_t>{3, 1, 2})
    );
    const nlohmann::json empty_split{{"rules", nlohmann::json::array()}};
    const auto saved_state = editor_state_json(session);
    ASSERT_EQ(saved_state["document"]["splits"].size(), 3U);
    EXPECT_EQ(saved_state["document"]["splits"][0], empty_split);
    EXPECT_EQ(saved_state["document"]["splits"][1], empty_split);
    EXPECT_EQ(saved_state["document"]["splits"][2], empty_split);
    EXPECT_EQ(
        saved_state["document"]["split_ids"],
        nlohmann::json::array({3, 1, 2})
    );

    apply_editor_command(session, nlohmann::json{{"type", "undo"}});
    EXPECT_EQ(
        editor_state_json(session)["document"]["split_ids"],
        nlohmann::json::array({3, 1, 2})
    );
    apply_editor_command(session, nlohmann::json{{"type", "undo"}});
    EXPECT_EQ(
        editor_state_json(session)["document"]["split_ids"],
        nlohmann::json::array({1, 2, 3})
    );
    apply_editor_command(session, nlohmann::json{{"type", "undo"}});
    EXPECT_EQ(
        editor_state_json(session)["document"]["split_ids"],
        nlohmann::json::array({1, 2})
    );
    apply_editor_command(session, nlohmann::json{{"type", "redo"}});
    EXPECT_EQ(
        editor_state_json(session)["document"]["split_ids"],
        nlohmann::json::array({1, 2, 3})
    );
    apply_editor_command(session, nlohmann::json{{"type", "redo"}});
    EXPECT_EQ(
        editor_state_json(session)["document"]["split_ids"],
        nlohmann::json::array({3, 1, 2})
    );
}

TEST(ScenarioEditorSharedDefinitions, PrunesHistoryAcrossMultipleStructuralEdits)
{
    TemporaryDirectory directory;
    const auto shared_file = directory.path() / "shared.yaml";
    const auto scenario_file = directory.path() / "scenario.yaml";
    write_text(shared_file, R"(
schema_version: 2
definitions:
  conditions:
    wait:
      condition:
        type: elapsed
        duration: 1s
)");
    write_text(scenario_file, R"(
schema_version: 2
shared_definitions: shared.yaml
start_condition: {type: elapsed, duration: 1s}
splits:
  - rules: []
  - rules: []
  - rules: []
)");
    auto session = open_editor_session(scenario_file);
    ASSERT_EQ(
        session.document.split_ids,
        (std::vector<std::uint64_t>{1, 2, 3})
    );

    apply_editor_command(session, nlohmann::json{
        {"type", "use_condition"},
        {"path", path({"start_condition"})},
        {"name", "wait"},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "move_split"},
        {"from", 2},
        {"to", 0},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "move_split"},
        {"from", 2},
        {"to", 1},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "inline_condition"},
        {"path", path({"start_condition"})},
    });
    ASSERT_EQ(session.undo_stack.size(), 4U);
    EXPECT_EQ(
        session.document.split_ids,
        (std::vector<std::uint64_t>{3, 2, 1})
    );

    write_text(shared_file, R"(
schema_version: 2
definitions:
  conditions:
    fallback:
      condition:
        type: elapsed
        duration: 1s
)");
    EXPECT_NO_THROW(save_editor_session(session, scenario_file));
    EXPECT_EQ(session.undo_stack.size(), 1U);
    EXPECT_EQ(
        editor_state_json(session)["document"]["split_ids"],
        nlohmann::json::array({3, 2, 1})
    );

    apply_editor_command(session, nlohmann::json{{"type", "undo"}});
    EXPECT_EQ(
        editor_state_json(session)["document"]["split_ids"],
        nlohmann::json::array({1, 2, 3})
    );
    apply_editor_command(session, nlohmann::json{{"type", "redo"}});
    EXPECT_EQ(
        editor_state_json(session)["document"]["split_ids"],
        nlohmann::json::array({3, 2, 1})
    );
}

TEST(ScenarioEditorSharedDefinitions, PrunedUndoDoesNotReuseReplacementSplitId)
{
    TemporaryDirectory directory;
    const auto shared_file = directory.path() / "shared.yaml";
    const auto scenario_file = directory.path() / "scenario.yaml";
    write_text(shared_file, R"(
schema_version: 2
definitions:
  conditions:
    wait:
      condition:
        type: elapsed
        duration: 1s
)");
    write_text(scenario_file, R"(
schema_version: 2
shared_definitions: shared.yaml
start_condition: {type: elapsed, duration: 1s}
splits:
  - rules: []
  - rules: []
  - rules: []
)");
    auto session = open_editor_session(scenario_file);
    ASSERT_EQ(
        session.document.split_ids,
        (std::vector<std::uint64_t>{1, 2, 3})
    );

    apply_editor_command(session, nlohmann::json{
        {"type", "use_condition"},
        {"path", path({"start_condition"})},
        {"name", "wait"},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "remove_split"},
        {"index", 2},
    });
    EXPECT_EQ(
        session.document.split_ids,
        (std::vector<std::uint64_t>{1, 2})
    );
    apply_editor_command(session, nlohmann::json{
        {"type", "add_split"},
        {"index", 2},
    });
    EXPECT_EQ(
        session.document.split_ids,
        (std::vector<std::uint64_t>{1, 2, 4})
    );
    apply_editor_command(session, nlohmann::json{
        {"type", "inline_condition"},
        {"path", path({"start_condition"})},
    });
    ASSERT_EQ(session.undo_stack.size(), 4U);

    write_text(shared_file, R"(
schema_version: 2
definitions:
  conditions:
    fallback:
      condition:
        type: elapsed
        duration: 1s
)");
    EXPECT_NO_THROW(save_editor_session(session, scenario_file));
    EXPECT_EQ(session.undo_stack.size(), 1U);
    EXPECT_EQ(
        editor_state_json(session)["document"]["split_ids"],
        nlohmann::json::array({1, 2, 4})
    );

    apply_editor_command(session, nlohmann::json{{"type", "undo"}});
    EXPECT_EQ(
        editor_state_json(session)["document"]["split_ids"],
        nlohmann::json::array({1, 2, 3})
    );
    apply_editor_command(session, nlohmann::json{{"type", "redo"}});
    EXPECT_EQ(
        editor_state_json(session)["document"]["split_ids"],
        nlohmann::json::array({1, 2, 4})
    );
    apply_editor_command(session, nlohmann::json{{"type", "undo"}});
    EXPECT_EQ(
        editor_state_json(session)["document"]["split_ids"],
        nlohmann::json::array({1, 2, 3})
    );
    apply_editor_command(session, nlohmann::json{
        {"type", "set_value"},
        {"path", path({"start_condition", "duration"})},
        {"value", "3s"},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "add_split"},
        {"index", 3},
    });
    EXPECT_EQ(
        editor_state_json(session)["document"]["split_ids"],
        nlohmann::json::array({1, 2, 3, 5})
    );
}

TEST(ScenarioEditorSharedDefinitions, RejectsSavingOverSharedDefinitionsThroughEquivalentPath) {
    TemporaryDirectory directory;
    const auto shared_file = directory.path() / "shared.yaml";
    const auto scenario_file = directory.path() / "scenario.yaml";
    const std::string shared_text = R"(
schema_version: 2
definitions:
  conditions:
    wait:
      condition:
        type: elapsed
        duration: 1s
)";
    const std::string scenario_text = R"(
schema_version: 2
shared_definitions: shared.yaml
start_condition:
  type: elapsed
  duration: 1s
splits: []
)";
    write_text(shared_file, shared_text);
    write_text(scenario_file, scenario_text);
    std::filesystem::create_directories(directory.path() / "nested");
    auto session = open_editor_session(scenario_file);
    apply_editor_command(session, nlohmann::json{
        {"type", "set_value"},
        {"path", nlohmann::json::array({"start_condition", "duration"})},
        {"value", "5s"},
    });
    const auto original_path = session.path;
    const auto equivalent_destination = directory.path() / "nested" / ".." / "shared.yaml";
    try {
        save_editor_session(session, equivalent_destination);
        FAIL() << "expected shared definitions destination rejection";
    } catch (const ScenarioEditorError& error) {
        EXPECT_NE(
            std::string_view{error.what()}.find(
                "cannot save over the referenced shared definitions file"
            ),
            std::string_view::npos
        ) << error.what();
    }
    EXPECT_EQ(read_text(shared_file), shared_text);
    EXPECT_EQ(read_text(scenario_file), scenario_text);
    EXPECT_EQ(session.path, original_path);
    EXPECT_TRUE(session.dirty);
}

TEST(ScenarioEditorSharedDefinitions, ResolvesSharedDefinitionsRelativeToOpenScenario) {
    TemporaryDirectory directory;
    const auto shared_directory = directory.path() / "shared";
    const auto shared_file = shared_directory / "definitions.yaml";
    const auto scenario_file = directory.path() / "scenario.yaml";
    const std::string shared_text = R"(
schema_version: 2
definitions:
  conditions:
    wait:
      condition:
        type: elapsed
        duration: 1s
)";
    const std::string scenario_text = R"(
schema_version: 2
shared_definitions: shared/definitions.yaml
start_condition:
  type: elapsed
  duration: 1s
splits: []
)";
    std::filesystem::create_directories(shared_directory);
    write_text(shared_file, shared_text);
    write_text(scenario_file, scenario_text);
    auto session = open_editor_session(scenario_file);
    apply_editor_command(session, nlohmann::json{
        {"type", "set_value"},
        {"path", nlohmann::json::array({"start_condition", "duration"})},
        {"value", "5s"},
    });
    const auto original_path = session.path;
    try {
        save_editor_session(session, shared_file);
        FAIL() << "expected shared definitions destination rejection";
    } catch (const ScenarioEditorError& error) {
        EXPECT_NE(
            std::string_view{error.what()}.find(
                "cannot save over the referenced shared definitions file"
            ),
            std::string_view::npos
        ) << error.what();
    }
    EXPECT_EQ(read_text(shared_file), shared_text);
    EXPECT_EQ(read_text(scenario_file), scenario_text);
    EXPECT_EQ(session.path, original_path);
    EXPECT_TRUE(session.dirty);
}

TEST(ScenarioEditorSharedDefinitions, RejectsSavingWhereRelativeSharedDefinitionsWouldChangeFile) {
    TemporaryDirectory directory;
    const auto source_directory = directory.path() / "source";
    const auto destination_directory = directory.path() / "destination";
    const auto missing_directory = directory.path() / "missing";
    std::filesystem::create_directories(source_directory);
    std::filesystem::create_directories(destination_directory);
    std::filesystem::create_directories(missing_directory);
    const std::string source_shared_text = R"(
schema_version: 2
definitions:
  conditions:
    wait:
      parameters:
        duration: 1s
      condition:
        type: elapsed
        duration: {param: duration}
)";
    const std::string destination_shared_text = R"(
schema_version: 2
definitions:
  conditions:
    wait:
      parameters:
        duration: 5s
      condition:
        type: elapsed
        duration: {param: duration}
)";
    const std::string scenario_text = R"(
schema_version: 2
shared_definitions: shared.yaml
start_condition:
  use: wait
splits: []
)";
    const auto source_shared = source_directory / "shared.yaml";
    const auto destination_shared = destination_directory / "shared.yaml";
    const auto source_scenario = source_directory / "scenario.yaml";
    const auto destination_scenario = destination_directory / "scenario.yaml";
    write_text(source_shared, source_shared_text);
    write_text(destination_shared, destination_shared_text);
    write_text(source_scenario, scenario_text);

    auto session = open_editor_session(source_scenario);
    ASSERT_TRUE(session.document.start_condition.has_value());
    EXPECT_EQ(
        scalar_setting(
            resolved_condition(session.document, session.document.start_condition->value),
            "duration"
        ),
        "1s"
    );
    apply_editor_command(session, nlohmann::json{
        {"type", "set_usage_setting"},
        {"path", path({"start_condition"})},
        {"setting_path", path({"duration"})},
        {"value", "2s"},
    });
    EXPECT_EQ(
        scalar_setting(
            resolved_condition(session.document, session.document.start_condition->value),
            "duration"
        ),
        "2s"
    );
    const auto original_path = session.path;
    EXPECT_TRUE(session.dirty);

    try {
        save_editor_session(session, destination_scenario);
        FAIL() << "expected cross-directory shared definitions rejection";
    } catch (const ScenarioEditorError& error) {
        EXPECT_NE(
            std::string_view{error.what()}.find(
                "saving here would change the referenced shared definitions file"
            ),
            std::string_view::npos
        ) << error.what();
    }
    EXPECT_FALSE(std::filesystem::exists(destination_scenario));
    EXPECT_EQ(read_text(source_shared), source_shared_text);
    EXPECT_EQ(read_text(destination_shared), destination_shared_text);
    EXPECT_EQ(read_text(source_scenario), scenario_text);
    EXPECT_EQ(session.path, original_path);
    EXPECT_TRUE(session.dirty);
    EXPECT_EQ(
        scalar_setting(
            resolved_condition(session.document, session.document.start_condition->value),
            "duration"
        ),
        "2s"
    );

    try {
        save_editor_session(session, missing_directory / "scenario.yaml");
        FAIL() << "expected missing shared definitions destination rejection";
    } catch (const ScenarioEditorError& error) {
        EXPECT_NE(
            std::string_view{error.what()}.find(
                "saving here would change the referenced shared definitions file"
            ),
            std::string_view::npos
        ) << error.what();
    }
    EXPECT_FALSE(std::filesystem::exists(missing_directory / "scenario.yaml"));
    EXPECT_EQ(session.path, original_path);
    EXPECT_TRUE(session.dirty);

    const auto copy_scenario = source_directory / "copy.yaml";
    EXPECT_NO_THROW(save_editor_session(session, copy_scenario));
    EXPECT_EQ(session.path, copy_scenario);
    EXPECT_FALSE(session.dirty);
    const auto copy = load_scenario_document(copy_scenario);
    ASSERT_TRUE(copy.start_condition.has_value());
    EXPECT_EQ(
        scalar_setting(
            resolved_condition(copy, copy.start_condition->value),
            "duration"
        ),
        "2s"
    );
}

TEST(ScenarioEditorSharedDefinitions, RejectsSavingAfterReferencedSharedFileWasRemoved) {
    TemporaryDirectory directory;
    const auto shared_file = directory.path() / "shared.yaml";
    const auto scenario_file = directory.path() / "scenario.yaml";
    const std::string scenario_text = R"(
schema_version: 2
shared_definitions: shared.yaml
start_condition:
  use: wait
splits: []
)";
    write_text(shared_file, shared_common_yaml);
    write_text(scenario_file, scenario_text);

    auto session = open_editor_session(scenario_file);
    apply_editor_command(session, nlohmann::json{
        {"type", "set_usage_setting"},
        {"path", path({"start_condition"})},
        {"setting_path", path({"duration"})},
        {"value", "3s"},
    });
    const auto original_path = session.path;
    EXPECT_TRUE(session.dirty);
    ASSERT_TRUE(std::filesystem::remove(shared_file));

    try {
        save_editor_session(session, original_path);
        FAIL() << "expected missing shared definitions save failure";
    } catch (const ScenarioEditorError& error) {
        EXPECT_NE(
            std::string_view{error.what()}.find(
                "could not validate the referenced shared definitions before saving"
            ),
            std::string_view::npos
        ) << error.what();
        EXPECT_NE(
            std::string_view{error.what()}.find("could not open shared definitions file"),
            std::string_view::npos
        ) << error.what();
    }
    EXPECT_EQ(read_text(scenario_file), scenario_text);
    EXPECT_FALSE(std::filesystem::exists(shared_file));
    EXPECT_EQ(session.path, original_path);
    EXPECT_TRUE(session.dirty);
    EXPECT_EQ(
        scalar_setting(
            resolved_condition(session.document, session.document.start_condition->value),
            "duration"
        ),
        "3s"
    );

    write_text(shared_file, shared_common_yaml);
    EXPECT_NO_THROW(save_editor_session(session, original_path));
    EXPECT_FALSE(session.dirty);
    const auto saved = load_scenario_document(scenario_file);
    ASSERT_TRUE(saved.start_condition.has_value());
    EXPECT_EQ(
        scalar_setting(resolved_condition(saved, saved.start_condition->value), "duration"),
        "3s"
    );
}

TEST(ScenarioEditorSharedDefinitions, RejectsSavingAfterReferencedSharedFileBecameIncompatible) {
    TemporaryDirectory directory;
    const auto shared_file = directory.path() / "shared.yaml";
    const auto scenario_file = directory.path() / "scenario.yaml";
    const std::string scenario_text = R"(
schema_version: 2
shared_definitions: shared.yaml
start_condition:
  use: wait
splits: []
)";
    write_text(shared_file, shared_common_yaml);
    write_text(scenario_file, scenario_text);

    auto session = open_editor_session(scenario_file);
    apply_editor_command(session, nlohmann::json{
        {"type", "set_usage_setting"},
        {"path", path({"start_condition"})},
        {"setting_path", path({"duration"})},
        {"value", "3s"},
    });
    const auto original_path = session.path;
    EXPECT_TRUE(session.dirty);
    write_text(shared_file, R"(
schema_version: 2
definitions:
  conditions:
    wait:
      condition:
        type: elapsed
        duration: 1s
)");

    try {
        save_editor_session(session, original_path);
        FAIL() << "expected incompatible shared definitions save failure";
    } catch (const ScenarioEditorError& error) {
        EXPECT_NE(
            std::string_view{error.what()}.find("unknown parameter"),
            std::string_view::npos
        ) << error.what();
        EXPECT_EQ(
            std::string_view{error.what()}.find("the original file was not changed"),
            std::string_view::npos
        ) << error.what();
    }
    EXPECT_EQ(read_text(scenario_file), scenario_text);
    EXPECT_EQ(session.path, original_path);
    EXPECT_TRUE(session.dirty);
    EXPECT_EQ(
        scalar_setting(
            resolved_condition(session.document, session.document.start_condition->value),
            "duration"
        ),
        "3s"
    );
}

TEST(ScenarioEditorSharedDefinitions, SetSharedDefinitionsPrefersWorkspaceRelativePath) {
    TemporaryDirectory directory;
    const auto workspace = directory.path() / "workspace";
    const auto shared_directory = workspace / "shared";
    const auto shared_file = shared_directory / "definitions.yaml";
    std::filesystem::create_directories(shared_directory);
    write_text(shared_file, shared_common_yaml);

    auto session = new_editor_session(workspace);
    set_shared_definitions(session, shared_file);

    ASSERT_TRUE(session.document.shared_definitions.has_value());
    EXPECT_EQ(*session.document.shared_definitions, "shared/definitions.yaml");
    ASSERT_EQ(session.document.external_definitions.conditions.size(), 2U);
    ASSERT_EQ(session.document.external_definitions.detectors.size(), 1U);
    EXPECT_TRUE(session.dirty);
    EXPECT_EQ(session.undo_stack.size(), 1U);

    const auto scenario_file = workspace / "scenario.yaml";
    save_editor_session(session, scenario_file);
    const auto reloaded = load_scenario_document(scenario_file);
    ASSERT_TRUE(reloaded.shared_definitions.has_value());
    EXPECT_EQ(*reloaded.shared_definitions, "shared/definitions.yaml");
    ASSERT_EQ(reloaded.external_definitions.conditions.size(), 2U);
}

TEST(ScenarioEditorSharedDefinitions, SetSharedDefinitionsUsesAbsolutePathOutsideWorkspace) {
    TemporaryDirectory directory;
    const auto workspace = directory.path() / "workspace";
    const auto external_directory = directory.path() / "external";
    const auto shared_file = external_directory / "definitions.yaml";
    std::filesystem::create_directories(workspace);
    std::filesystem::create_directories(external_directory);
    write_text(shared_file, shared_common_yaml);

    auto session = new_editor_session(workspace);
    set_shared_definitions(session, shared_file);

    ASSERT_TRUE(session.document.shared_definitions.has_value());
    EXPECT_EQ(
        *session.document.shared_definitions,
        path_to_utf8(std::filesystem::weakly_canonical(shared_file))
    );
    EXPECT_TRUE(path_from_utf8(*session.document.shared_definitions).is_absolute());
    ASSERT_EQ(session.document.external_definitions.conditions.size(), 2U);
    EXPECT_TRUE(session.dirty);
}

TEST(ScenarioEditorSharedDefinitions, SetSharedDefinitionsRejectsInvalidFileWithoutMutation) {
    TemporaryDirectory directory;
    const auto invalid_file = directory.path() / "broken.yaml";
    write_text(invalid_file, "schema_version: 2\ndefinitions: [\n");

    auto session = new_editor_session();
    const auto before = editor_state_json(session);
    try {
        set_shared_definitions(session, invalid_file);
        FAIL() << "expected invalid shared definitions error";
    } catch (const ScenarioEditorError& error) {
        EXPECT_NE(
            std::string_view{error.what()}.find("shared definitions"),
            std::string_view::npos
        ) << error.what();
    }
    EXPECT_EQ(editor_state_json(session), before);
    EXPECT_FALSE(session.document.shared_definitions.has_value());
    EXPECT_TRUE(session.document.external_definitions.conditions.empty());
    EXPECT_TRUE(session.document.external_definitions.detectors.empty());
    EXPECT_FALSE(session.dirty);
    EXPECT_TRUE(session.undo_stack.empty());
}

TEST(ScenarioEditorSharedDefinitions, SetSharedDefinitionsRejectsIncompatibleFileWithoutMutation) {
    TemporaryDirectory directory;
    const auto workspace = directory.path() / "workspace";
    const auto original_file = workspace / "original.yaml";
    const auto replacement_file = workspace / "replacement.yaml";
    const auto scenario_file = workspace / "scenario.yaml";
    std::filesystem::create_directories(workspace);
    write_text(original_file, shared_common_yaml);
    write_text(replacement_file, R"(
schema_version: 2
definitions:
  conditions:
    other:
      condition:
        type: elapsed
        duration: 1s
)");
    write_text(scenario_file, R"(
schema_version: 2
shared_definitions: original.yaml
start_condition:
  use: wait
splits: []
)");

    auto session = open_editor_session(scenario_file, workspace);
    const auto before = editor_state_json(session);
    try {
        set_shared_definitions(session, replacement_file);
        FAIL() << "expected incompatible shared definitions error";
    } catch (const ScenarioEditorError& error) {
        EXPECT_NE(
            std::string_view{error.what()}.find("condition definition was not found: wait"),
            std::string_view::npos
        ) << error.what();
    }
    EXPECT_EQ(editor_state_json(session), before);
    ASSERT_TRUE(session.document.shared_definitions.has_value());
    EXPECT_EQ(*session.document.shared_definitions, "original.yaml");
    EXPECT_FALSE(session.dirty);
    EXPECT_TRUE(session.undo_stack.empty());
}

TEST(ScenarioEditorSharedDefinitions, SwitchingSharedDefinitionsIsUndoable) {
    TemporaryDirectory directory;
    const auto workspace = directory.path() / "workspace";
    const auto first_file = workspace / "first.yaml";
    const auto second_file = workspace / "second.yaml";
    std::filesystem::create_directories(workspace);
    write_text(first_file, shared_common_yaml);
    write_text(second_file, R"(
schema_version: 2
definitions:
  conditions:
    wait:
      condition:
        type: elapsed
        duration: 5s
)");

    auto session = new_editor_session(workspace);
    set_shared_definitions(session, first_file);
    EXPECT_EQ(
        find_definition(editor_state_json(session), "conditions", "wait")
            ["condition_resolved"]["duration"],
        "1s"
    );
    set_shared_definitions(session, second_file);
    ASSERT_TRUE(session.document.shared_definitions.has_value());
    EXPECT_EQ(*session.document.shared_definitions, "second.yaml");
    EXPECT_EQ(
        find_definition(editor_state_json(session), "conditions", "wait")
            ["condition_resolved"]["duration"],
        "5s"
    );

    undo_editor(session);
    ASSERT_TRUE(session.document.shared_definitions.has_value());
    EXPECT_EQ(*session.document.shared_definitions, "first.yaml");
    EXPECT_EQ(
        find_definition(editor_state_json(session), "conditions", "wait")
            ["condition_resolved"]["duration"],
        "1s"
    );

    redo_editor(session);
    ASSERT_TRUE(session.document.shared_definitions.has_value());
    EXPECT_EQ(*session.document.shared_definitions, "second.yaml");
    EXPECT_EQ(
        find_definition(editor_state_json(session), "conditions", "wait")
            ["condition_resolved"]["duration"],
        "5s"
    );
}

TEST(ScenarioEditorSharedDefinitions, ClearSharedDefinitionsIsNoOpWhenUnsetAndUndoable) {
    TemporaryDirectory directory;
    const auto workspace = directory.path() / "workspace";
    const auto shared_file = workspace / "shared.yaml";
    std::filesystem::create_directories(workspace);
    write_text(shared_file, shared_common_yaml);

    auto session = new_editor_session(workspace);
    clear_shared_definitions(session);
    EXPECT_FALSE(session.dirty);
    EXPECT_TRUE(session.undo_stack.empty());

    set_shared_definitions(session, shared_file);
    ASSERT_TRUE(session.document.shared_definitions.has_value());
    ASSERT_EQ(session.document.external_definitions.conditions.size(), 2U);
    const auto set_state = editor_state_json(session);

    clear_shared_definitions(session);
    EXPECT_FALSE(session.document.shared_definitions.has_value());
    EXPECT_TRUE(session.document.external_definitions.conditions.empty());
    EXPECT_TRUE(session.document.external_definitions.detectors.empty());
    EXPECT_TRUE(session.dirty);
    const auto cleared_state = editor_state_json(session);
    EXPECT_TRUE(cleared_state["document"]["shared_definitions"].is_null());
    EXPECT_TRUE(cleared_state["document"]["definitions"]["conditions"].empty());

    undo_editor(session);
    const auto restored_state = editor_state_json(session);
    EXPECT_EQ(restored_state["document"], set_state["document"]);
    EXPECT_TRUE(restored_state["canUndo"].get<bool>());
    EXPECT_TRUE(restored_state["canRedo"].get<bool>());
    ASSERT_TRUE(session.document.shared_definitions.has_value());
    EXPECT_EQ(*session.document.shared_definitions, "shared.yaml");
    ASSERT_EQ(session.document.external_definitions.conditions.size(), 2U);

    redo_editor(session);
    const auto redone_state = editor_state_json(session);
    EXPECT_EQ(redone_state["document"], cleared_state["document"]);
    EXPECT_TRUE(redone_state["canUndo"].get<bool>());
    EXPECT_FALSE(redone_state["canRedo"].get<bool>());
    EXPECT_FALSE(session.document.shared_definitions.has_value());
    EXPECT_TRUE(session.document.external_definitions.conditions.empty());
}

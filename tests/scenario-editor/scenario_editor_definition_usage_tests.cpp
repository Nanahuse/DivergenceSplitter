#include "scenario_editor_test_helpers.hpp"

using namespace divergencesplitter::test::scenario_editor_helpers;

TEST(ScenarioEditorV2, ExposesNestedConditionParameter) {
    EditorSession session = new_editor_session();
    apply_editor_command(session, nlohmann::json{
        {"type", "create_condition_definition"},
        {"name", "child"},
        {"value", {{"type", "elapsed"}, {"duration", "1s"}}},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "expose_parameter"},
        {"kind", "condition"},
        {"name", "child"},
        {"setting_path", path({"duration"})},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "create_condition_definition"},
        {"name", "parent"},
        {"value", {
            {"type", "all"},
            {"conditions", nlohmann::json::array({
                {{"type", "elapsed"}, {"duration", "1s"}},
            })},
        }},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "use_condition"},
        {"path", path({"definitions", "conditions", "parent", "conditions", 0})},
        {"name", "child"},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "expose_parameter"},
        {"kind", "condition"},
        {"name", "parent"},
        {"setting_path", path({"conditions", 0, "duration"})},
    });

    auto* parent = find_condition_definition(session.document, "parent");
    ASSERT_NE(parent, nullptr);
    ASSERT_EQ(parent->parameters.size(), 1U);
    const auto* child_use = parent->condition.find("conditions")->find_index(0);
    ASSERT_NE(child_use, nullptr);
    const auto* with = child_use->find("with");
    ASSERT_NE(with, nullptr);
    const auto* child = find_condition_definition(session.document, "child");
    ASSERT_NE(child, nullptr);
    ASSERT_EQ(child->parameters.size(), 1U);
    ASSERT_NE(with->find(child->parameters[0].name), nullptr);
    EXPECT_TRUE(with->find(child->parameters[0].name)->is_parameter_reference());

    apply_editor_command(session, nlohmann::json{
        {"type", "use_condition"},
        {"path", path({"start_condition"})},
        {"name", "parent"},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "set_usage_setting"},
        {"path", path({"start_condition"})},
        {"setting_path", path({"conditions", 0, "duration"})},
        {"value", "4s"},
    });
    const auto resolved = resolved_condition(
        session.document,
        session.document.start_condition->value
    );
    EXPECT_EQ(
        scalar_setting(require_condition(resolved, 0), "duration"),
        "4s"
    );

    const auto state = editor_state_json(session);
    const auto usages = state["document"]["condition_usages"];
    const auto nested_usage = std::find_if(
        usages.begin(),
        usages.end(),
        [&](const auto& item) {
            return item["path"] == path({
                "definitions", "conditions", "parent", "conditions", 0
            });
        }
    );
    ASSERT_NE(nested_usage, usages.end());
    EXPECT_EQ((*nested_usage)["name"], "child");
    EXPECT_TRUE((*nested_usage)["overrides"].empty());
    EXPECT_EQ((*nested_usage)["resolved"]["duration"], "1s");
    const auto start_usage = std::find_if(
        usages.begin(),
        usages.end(),
        [&](const auto& item) {
            return item["path"] == path({"start_condition"});
        }
    );
    ASSERT_NE(start_usage, usages.end());
    ASSERT_EQ((*start_usage)["overrides"].size(), 1U);
    EXPECT_EQ(
        (*start_usage)["overrides"][0]["path"],
        path({"conditions", 0, "duration"})
    );
    EXPECT_EQ((*start_usage)["overrides"][0]["default"], "1s");
    EXPECT_EQ((*start_usage)["overrides"][0]["value"], "4s");
}

TEST(ScenarioEditorV2, EditorStateResolvesNestedSharedConditionInsideAny) {
    EditorSession session = new_editor_session();
    apply_editor_command(session, nlohmann::json{
        {"type", "create_condition_definition"},
        {"name", "child"},
        {"value", {{"type", "elapsed"}, {"duration", "1s"}}},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "expose_parameter"},
        {"kind", "condition"},
        {"name", "child"},
        {"setting_path", path({"duration"})},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "create_condition_definition"},
        {"name", "parent"},
        {"value", {
            {"type", "any"},
            {"conditions", nlohmann::json::array({
                {{"type", "elapsed"}, {"duration", "1s"}},
            })},
        }},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "use_condition"},
        {"path", path({"definitions", "conditions", "parent", "conditions", 0})},
        {"name", "child"},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "expose_parameter"},
        {"kind", "condition"},
        {"name", "parent"},
        {"setting_path", path({"conditions", 0, "duration"})},
    });

    const auto state = editor_state_json(session);
    const auto usages = state["document"]["condition_usages"];
    const auto usage = std::find_if(
        usages.begin(),
        usages.end(),
        [&](const auto& item) {
            return item["path"] == path({
                "definitions", "conditions", "parent", "conditions", 0
            });
        }
    );
    ASSERT_NE(usage, usages.end());
    EXPECT_EQ((*usage)["resolved"]["duration"], "1s");
    EXPECT_TRUE((*usage)["overrides"].empty());
}

TEST(ScenarioEditorV2, AppendingConditionWithoutIndexKeepsEditorStateValid) {
    EditorSession session = new_editor_session();
    apply_editor_command(session, nlohmann::json{
        {"type", "set_value"},
        {"path", path({"start_condition"})},
        {"value", {
            {"type", "then"},
            {"conditions", nlohmann::json::array({
                {{"type", "elapsed"}, {"duration", "1s"}},
                {{"type", "elapsed"}, {"duration", "2s"}},
                {{"type", "elapsed"}, {"duration", "3s"}},
            })},
        }},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "add_condition"},
        {"path", path({"start_condition"})},
        {"value", {{"type", "elapsed"}, {"duration", "4s"}}},
    });
    const auto& conditions = session.document.start_condition->value
        .find("conditions")->sequence;
    ASSERT_EQ(conditions.size(), 4U);
    EXPECT_EQ(conditions.back().find("duration")->scalar, "4s");
    EXPECT_NO_THROW((void)editor_state_json(session));
}

TEST(ScenarioEditorV2, NestedSharedConditionUsageUpdatesChildWith) {
    EditorSession session = new_editor_session();
    apply_editor_command(session, nlohmann::json{
        {"type", "create_condition_definition"},
        {"name", "child"},
        {"value", {{"type", "elapsed"}, {"duration", "1s"}}},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "set_value"},
        {"path", path({"start_condition"})},
        {"value", {
            {"type", "then"},
            {"conditions", nlohmann::json::array({
                {{"use", "child"}},
                {{"type", "elapsed"}, {"duration", "1s"}},
            })},
        }},
    });
    EXPECT_THROW(
        apply_editor_command(session, nlohmann::json{
            {"type", "set_usage_setting"},
            {"path", path({"start_condition", "conditions", 0})},
            {"setting_path", path({"duration"})},
            {"value", "3s"},
        }),
        ScenarioEditorError
    );

    apply_editor_command(session, nlohmann::json{
        {"type", "expose_parameter"},
        {"kind", "condition"},
        {"name", "child"},
        {"setting_path", path({"duration"})},
    });
    auto* child = find_condition_definition(session.document, "child");
    ASSERT_NE(child, nullptr);
    const auto parameter = child->parameters[0].name;
    apply_editor_command(session, nlohmann::json{
        {"type", "set_usage_setting"},
        {"path", path({"start_condition", "conditions", 0})},
        {"setting_path", path({"duration"})},
        {"value", "3s"},
    });
    auto* child_use = session.document.start_condition->value
        .find("conditions")->find_index(0);
    ASSERT_NE(child_use, nullptr);
    const auto* with = child_use->find("with");
    ASSERT_NE(with, nullptr);
    ASSERT_NE(with->find(parameter), nullptr);
    EXPECT_EQ(with->find(parameter)->scalar, "3s");
    const auto resolved = resolved_condition(
        session.document,
        session.document.start_condition->value
    );
    const auto* resolved_child = resolved.find("conditions")->find_index(0);
    ASSERT_NE(resolved_child, nullptr);
    EXPECT_EQ(scalar_setting(*resolved_child, "duration"), "3s");

    apply_editor_command(session, nlohmann::json{{"type", "undo"}});
    child_use = session.document.start_condition->value.find("conditions")->find_index(0);
    EXPECT_EQ(child_use->find("with"), nullptr);
    apply_editor_command(session, nlohmann::json{{"type", "redo"}});
    child_use = session.document.start_condition->value.find("conditions")->find_index(0);
    EXPECT_NE(child_use->find("with"), nullptr);
}

TEST(ScenarioEditorV2, DefinitionNestedSharedConditionUsageUpdatesChildWith) {
    EditorSession session = new_editor_session();
    apply_editor_command(session, nlohmann::json{
        {"type", "create_condition_definition"},
        {"name", "child"},
        {"value", {{"type", "elapsed"}, {"duration", "1s"}}},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "expose_parameter"},
        {"kind", "condition"},
        {"name", "child"},
        {"setting_path", path({"duration"})},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "create_condition_definition"},
        {"name", "parent"},
        {"value", {
            {"type", "then"},
            {"conditions", nlohmann::json::array({
                {{"type", "elapsed"}, {"duration", "1s"}},
            })},
        }},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "use_condition"},
        {"path", path({"definitions", "conditions", "parent", "conditions", 0})},
        {"name", "child"},
    });
    auto* child = find_condition_definition(session.document, "child");
    ASSERT_NE(child, nullptr);
    const auto parameter = child->parameters[0].name;
    apply_editor_command(session, nlohmann::json{
        {"type", "set_usage_setting"},
        {"path", path({"definitions", "conditions", "parent", "conditions", 0})},
        {"setting_path", path({"duration"})},
        {"value", "4s"},
    });

    auto* parent = find_condition_definition(session.document, "parent");
    ASSERT_NE(parent, nullptr);
    auto* child_use = parent->condition.find("conditions")->find_index(0);
    ASSERT_NE(child_use, nullptr);
    const auto* with = child_use->find("with");
    ASSERT_NE(with, nullptr);
    ASSERT_NE(with->find(parameter), nullptr);
    EXPECT_EQ(with->find(parameter)->scalar, "4s");
    const auto resolved = resolved_condition(
        session.document,
        Value::make_mapping({{"use", Value::make_scalar("parent")}})
    );
    EXPECT_EQ(
        scalar_setting(*resolved.find("conditions")->find_index(0), "duration"),
        "4s"
    );
}

TEST(ScenarioEditorV2, NestedSharedConditionUsageStoresAssetReference) {
    EditorSession session = new_editor_session();
    apply_editor_command(session, nlohmann::json{
        {"type", "create_condition_definition"},
        {"name", "child"},
        {"value", {
            {"type", "detected"},
            {"minimum_score", "0.5"},
            {"detector", {
                {"type", "template_match"},
                {"reference", "Asset/YI1.png"},
            }},
        }},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "expose_parameter"},
        {"kind", "condition"},
        {"name", "child"},
        {"setting_path", path({"detector", "reference"})},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "set_value"},
        {"path", path({"start_condition"})},
        {"value", {
            {"type", "then"},
            {"conditions", nlohmann::json::array({
                {{"use", "child"}},
            })},
        }},
    });
    apply_editor_command(session, nlohmann::json{
        {"type", "set_usage_setting"},
        {"path", path({"start_condition", "conditions", 0})},
        {"setting_path", path({"detector", "reference"})},
        {"value", "Asset/DPC.png"},
    });

    const auto resolved = resolved_condition(
        session.document,
        session.document.start_condition->value
    );
    EXPECT_EQ(
        scalar_setting(
            *resolved.find("conditions")->find_index(0)->find("detector"),
            "reference"
        ),
        "Asset/DPC.png"
    );
    const auto state = editor_state_json(session);
    const auto usages = state["document"]["condition_usages"];
    ASSERT_TRUE(usages.is_array());
    const auto usage_path = path({"start_condition", "conditions", 0});
    const auto usage = std::find_if(
        usages.begin(),
        usages.end(),
        [&](const auto& item) { return item["path"] == usage_path; }
    );
    ASSERT_NE(usage, usages.end());
    EXPECT_EQ((*usage)["name"], "child");
    const auto overrides = (*usage)["overrides"];
    ASSERT_EQ(overrides.size(), 1U);
    EXPECT_EQ(overrides[0]["path"], path({"detector", "reference"}));
    EXPECT_EQ(overrides[0]["default"], "Asset/YI1.png");
    EXPECT_EQ(overrides[0]["value"], "Asset/DPC.png");
    const auto exported = export_scenario_yaml(session.document);
    const auto reloaded = import_scenario_yaml(exported);
    ASSERT_TRUE(reloaded.start_condition);
    const auto reloaded_resolved = resolved_condition(
        reloaded,
        reloaded.start_condition->value
    );
    EXPECT_EQ(
        scalar_setting(
            *reloaded_resolved.find("conditions")->find_index(0)->find("detector"),
            "reference"
        ),
        "Asset/DPC.png"
    );
}



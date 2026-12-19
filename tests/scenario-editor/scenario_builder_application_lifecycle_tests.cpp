#include <gtest/gtest.h>

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <string>

#include <nlohmann/json.hpp>

#include "divergencesplitter/scenario/limits.hpp"
#include "scenario_builder_test_helpers.hpp"

namespace {

using namespace divergencesplitter::test::scenario_builder_helpers;

TEST(ScenarioEditorBridge, ReadyPublishesWarningAndRequestsSmokeExitWhenWorkspaceDisappears) {
    TemporaryDirectory workspace_directory;
    Harness harness({}, true);
    harness.platform.workspace_path = workspace_directory.path();
    const auto opened = harness.send(json{{"type", "openWorkspace"}});
    ASSERT_EQ(opened.messages.size(), 1U);
    ASSERT_FALSE(opened.messages[0]["workspace"].is_null());

    std::filesystem::remove_all(workspace_directory.path());

    const auto result = harness.send(json{{"type", "ready"}});
    ASSERT_EQ(result.messages.size(), 1U);
    EXPECT_EQ(result.messages[0]["type"], "state");
    ASSERT_FALSE(result.messages[0]["workspace"].is_null());
    ASSERT_TRUE(result.messages[0].contains("warning"));
    EXPECT_FALSE(result.messages[0]["warning"].get<std::string>().empty());
    ASSERT_TRUE(result.exit_code.has_value());
    EXPECT_EQ(*result.exit_code, 0);
}

TEST(ScenarioEditorBridge, NewDiscardsDirtySessionWhenConfirmed) {
    Harness harness;
    mark_dirty(harness);
    harness.platform.decision = DiscardChangesDecision::discard;

    const auto result = harness.send(json{{"type", "new"}});
    ASSERT_EQ(result.messages.size(), 1U);
    EXPECT_EQ(result.messages[0]["type"], "state");
    EXPECT_FALSE(result.messages[0]["document"]["dirty"].get<bool>());
    EXPECT_TRUE(result.messages[0]["document"]["path"].get<std::string>().empty());
    EXPECT_FALSE(harness.application.session().dirty);
    EXPECT_TRUE(harness.application.session().path.empty());
    ASSERT_TRUE(result.title.has_value());
    EXPECT_EQ(*result.title, "Scenario Builder - Untitled");
    EXPECT_EQ(harness.platform.confirm_calls, 1);
}

TEST(ScenarioEditorBridge, NewStopsWhenConfirmationIsCancelled) {
    Harness harness;
    mark_dirty(harness);
    harness.platform.decision = DiscardChangesDecision::cancel;

    const auto result = harness.send(json{{"type", "new"}});
    EXPECT_TRUE(result.messages.empty());
    EXPECT_TRUE(harness.application.session().dirty);
    EXPECT_EQ(harness.platform.confirm_calls, 1);
}

TEST(ScenarioEditorBridge, NewSavesDirtySessionBeforeResetting) {
    TemporaryDirectory directory;
    Harness harness;
    mark_dirty(harness);
    const auto target = directory.path() / "before-new.yaml";
    harness.platform.decision = DiscardChangesDecision::save;
    harness.platform.save_path = target;

    const auto result = harness.send(json{{"type", "new"}});
    ASSERT_EQ(result.messages.size(), 2U);
    ASSERT_EQ(result.messages[0]["type"], "state");
    ASSERT_EQ(result.messages[1]["type"], "state");
    EXPECT_EQ(result.messages[0]["document"]["path"], path_to_utf8(target));
    EXPECT_FALSE(result.messages[0]["document"]["dirty"].get<bool>());
    EXPECT_TRUE(result.messages[1]["document"]["path"].get<std::string>().empty());
    EXPECT_FALSE(result.messages[1]["document"]["dirty"].get<bool>());
    EXPECT_TRUE(std::filesystem::is_regular_file(target));
    EXPECT_FALSE(harness.application.session().dirty);
}

TEST(ScenarioEditorBridge, NewPublishesReplacementStateWhenListingFails) {
#ifdef _WIN32
    TemporaryDirectory workspace_directory;
    Harness harness;
    harness.platform.workspace_path = workspace_directory.path();
    (void)harness.send(json{{"type", "openWorkspace"}});
    mark_dirty(harness);
    harness.platform.decision = DiscardChangesDecision::discard;

    DirectoryListingDenial denial(workspace_directory.path());
    if (!denial.active()) {
        GTEST_SKIP() << denial.error();
    }

    const auto result = harness.send(json{{"type", "new"}});
    ASSERT_EQ(result.messages.size(), 1U);
    ASSERT_EQ(result.messages[0]["type"], "state");
    EXPECT_TRUE(result.messages[0]["document"]["path"].get<std::string>().empty());
    EXPECT_FALSE(result.messages[0]["document"]["dirty"].get<bool>());
    ASSERT_FALSE(result.messages[0]["workspace"].is_null());
    EXPECT_EQ(result.messages[0]["warning"], "could not list workspace scenarios");
    ASSERT_TRUE(result.title.has_value());
    EXPECT_EQ(*result.title, "Scenario Builder - Untitled");
    EXPECT_TRUE(harness.application.session().path.empty());
    EXPECT_FALSE(harness.application.session().dirty);
#else
    GTEST_SKIP() << "directory permission denial is Windows-specific";
#endif
}

TEST(ScenarioEditorBridge, OpenScenarioByNameUsesWorkspaceRoot) {
    TemporaryDirectory workspace_directory;
    write_scenario(workspace_directory.path() / "level.yaml");
    Harness harness;
    harness.platform.workspace_path = workspace_directory.path();
    (void)harness.send(json{{"type", "openWorkspace"}});

    const auto result = harness.send(json{
        {"type", "openScenario"},
        {"name", "level.yaml"},
    });
    ASSERT_EQ(result.messages.size(), 1U);
    EXPECT_EQ(
        result.messages[0]["document"]["path"],
        path_to_utf8(canonical_path(workspace_directory.path()) / "level.yaml")
    );
    ASSERT_TRUE(result.title.has_value());
    EXPECT_EQ(*result.title, "Scenario Builder - level.yaml");
}

TEST(ScenarioEditorBridge, OpenScenarioEnumerationFailureKeepsActiveDocument) {
#ifdef _WIN32
    TemporaryDirectory workspace_directory;
    const auto first = workspace_directory.path() / "first.yaml";
    const auto second = workspace_directory.path() / "second.yaml";
    write_scenario(first);
    write_scenario(second);

    Harness harness;
    harness.platform.workspace_path = workspace_directory.path();
    (void)harness.send(json{{"type", "openWorkspace"}});
    const auto opened = harness.send(json{
        {"type", "openScenario"},
        {"name", "first.yaml"},
    });
    ASSERT_EQ(opened.messages.size(), 1U);
    EXPECT_EQ(harness.application.session().path, canonical_path(first));

    DirectoryListingDenial denial(workspace_directory.path() / "Asset");
    if (!denial.active()) {
        GTEST_SKIP() << denial.error();
    }

    const auto result = harness.send(json{
        {"type", "openScenario"},
        {"name", "second.yaml"},
    });
    ASSERT_EQ(result.messages.size(), 1U);
    EXPECT_EQ(result.messages[0]["type"], "error");
    EXPECT_EQ(result.messages[0]["message"], "could not list workspace assets");
    EXPECT_EQ(harness.application.session().path, canonical_path(first));
    EXPECT_FALSE(result.title.has_value());
#else
    GTEST_SKIP() << "directory permission denial is Windows-specific";
#endif
}

TEST(ScenarioEditorBridge, OpenDialogEnumerationFailureKeepsActiveDocument) {
#ifdef _WIN32
    TemporaryDirectory workspace_directory;
    const auto first = workspace_directory.path() / "first.yaml";
    const auto second = workspace_directory.path() / "second.yaml";
    write_scenario(first);
    write_scenario(second);

    Harness harness;
    harness.platform.workspace_path = workspace_directory.path();
    (void)harness.send(json{{"type", "openWorkspace"}});
    const auto opened = harness.send(json{
        {"type", "openScenario"},
        {"name", "first.yaml"},
    });
    ASSERT_EQ(opened.messages.size(), 1U);
    EXPECT_EQ(harness.application.session().path, canonical_path(first));

    DirectoryListingDenial denial(workspace_directory.path() / "Asset");
    if (!denial.active()) {
        GTEST_SKIP() << denial.error();
    }
    harness.platform.open_path = second;

    const auto result = harness.send(json{{"type", "open"}});
    ASSERT_EQ(result.messages.size(), 1U);
    EXPECT_EQ(result.messages[0]["type"], "error");
    EXPECT_EQ(result.messages[0]["message"], "could not list workspace assets");
    EXPECT_EQ(harness.application.session().path, canonical_path(first));
    EXPECT_FALSE(result.title.has_value());
    EXPECT_EQ(harness.platform.open_calls, 1);
#else
    GTEST_SKIP() << "directory permission denial is Windows-specific";
#endif
}

TEST(ScenarioEditorBridge, OpenScenarioWithoutWorkspaceReturnsError) {
    Harness harness;
    const auto result = harness.send(json{
        {"type", "openScenario"},
        {"name", "level.yaml"},
    });
    ASSERT_EQ(result.messages.size(), 1U);
    EXPECT_EQ(result.messages[0]["type"], "error");
    EXPECT_EQ(result.messages[0]["message"], "workspace is not open");
}

TEST(ScenarioEditorBridge, OpenScenarioFailureKeepsSavedStateAndTitle) {
    TemporaryDirectory directory;
    const auto saved = directory.path() / "saved.yaml";
    const auto broken = directory.path() / "broken.yaml";
    {
        std::ofstream stream{broken, std::ios::binary};
        stream << "schema_version: [\n";
    }

    Harness harness;
    harness.platform.workspace_path = directory.path();
    (void)harness.send(json{{"type", "openWorkspace"}});
    mark_dirty(harness);
    harness.platform.decision = DiscardChangesDecision::save;
    harness.platform.save_path = saved;

    const auto result = harness.send(json{
        {"type", "openScenario"},
        {"name", "broken.yaml"},
    });
    ASSERT_EQ(result.messages.size(), 2U);
    EXPECT_EQ(result.messages[0]["type"], "state");
    EXPECT_EQ(result.messages[0]["document"]["path"], path_to_utf8(saved));
    EXPECT_FALSE(result.messages[0]["document"]["dirty"].get<bool>());
    EXPECT_EQ(result.messages[1]["type"], "error");
    ASSERT_TRUE(result.title.has_value());
    EXPECT_EQ(*result.title, "Scenario Builder - saved.yaml");
    EXPECT_FALSE(harness.application.session().dirty);
    EXPECT_EQ(harness.application.session().path, saved);
    EXPECT_TRUE(std::filesystem::is_regular_file(saved));
}

TEST(ScenarioEditorBridge, OpenDialogOpensSelectedFileAndWorkspace) {
    TemporaryDirectory directory;
    const auto scenario_path = directory.path() / "scene.yaml";
    write_scenario(scenario_path);
    Harness harness;
    harness.platform.open_path = scenario_path;

    const auto result = harness.send(json{{"type", "open"}});
    ASSERT_EQ(result.messages.size(), 1U);
    EXPECT_EQ(result.messages[0]["document"]["path"], path_to_utf8(scenario_path));
    ASSERT_FALSE(result.messages[0]["workspace"].is_null());
    EXPECT_EQ(
        result.messages[0]["workspace"]["root"],
        path_to_utf8(canonical_path(directory.path()))
    );
    EXPECT_EQ(harness.platform.open_calls, 1);
    ASSERT_TRUE(result.title.has_value());
    EXPECT_EQ(*result.title, "Scenario Builder - scene.yaml");
}

TEST(ScenarioEditorBridge, OpenDialogCancellationPublishesNothing) {
    Harness harness;
    const auto result = harness.send(json{{"type", "open"}});
    EXPECT_TRUE(result.messages.empty());
    EXPECT_FALSE(result.title.has_value());
    EXPECT_EQ(harness.platform.open_calls, 1);
    EXPECT_TRUE(harness.application.session().path.empty());
}

TEST(ScenarioEditorBridge, OpenDialogFailureKeepsSavedStateAndTitle) {
    TemporaryDirectory directory;
    const auto saved = directory.path() / "saved.yaml";
    const auto broken = directory.path() / "broken.yaml";
    {
        std::ofstream stream{broken, std::ios::binary};
        stream << "schema_version: [\n";
    }

    Harness harness;
    mark_dirty(harness);
    harness.platform.decision = DiscardChangesDecision::save;
    harness.platform.save_path = saved;
    harness.platform.open_path = broken;

    const auto result = harness.send(json{{"type", "open"}});
    ASSERT_EQ(result.messages.size(), 2U);
    EXPECT_EQ(result.messages[0]["type"], "state");
    EXPECT_EQ(result.messages[0]["document"]["path"], path_to_utf8(saved));
    EXPECT_FALSE(result.messages[0]["document"]["dirty"].get<bool>());
    EXPECT_EQ(result.messages[1]["type"], "error");
    ASSERT_TRUE(result.title.has_value());
    EXPECT_EQ(*result.title, "Scenario Builder - saved.yaml");
    EXPECT_EQ(harness.application.session().path, saved);
    EXPECT_TRUE(std::filesystem::is_regular_file(saved));
}

TEST(ScenarioEditorBridge, UndoPublishesRestoredStateAfterSaveRefreshesNestedDefaults) {
    TemporaryDirectory directory;
    const auto shared_file = directory.path() / "shared.yaml";
    const auto scenario_file = directory.path() / "scenario.yaml";
    divergencesplitter::test::write_text(shared_file, R"(
schema_version: 2
definitions:
  conditions:
    detect:
      parameters:
        roi: null
      condition:
        type: detected
        minimum_score: 0.5
        detector:
          type: color_range
          lower: [0, 0, 0]
          upper: [255, 255, 255]
          roi: {param: roi}
)");
    constexpr std::size_t nested_not_depth =
        divergencesplitter::scenario::max_nesting_depth - 5;
    std::string scenario_text =
        "schema_version: 2\n"
        "shared_definitions: shared.yaml\n"
        "start_condition:\n";
    for (std::size_t depth = 0; depth < nested_not_depth; ++depth) {
        const std::string indent((depth + 1) * 2, ' ');
        scenario_text += indent + "type: not\n";
        scenario_text += indent + "condition:\n";
    }
    const std::string leaf_indent((nested_not_depth + 1) * 2, ' ');
    scenario_text += leaf_indent + "use: detect\n";
    scenario_text += leaf_indent + "with:\n";
    scenario_text += leaf_indent + "  roi: null\n";
    scenario_text += "splits: []\n";
    divergencesplitter::test::write_text(scenario_file, scenario_text);

    Harness harness;
    harness.platform.open_path = scenario_file;
    const auto opened = harness.send(json{{"type", "open"}});
    ASSERT_EQ(opened.messages.size(), 1U);
    ASSERT_EQ(opened.messages[0]["type"], "state");

    const auto edited = harness.send(json{
        {"type", "command"},
        {"command", json{
            {"type", "set_value"},
            {"path", json::array({"start_condition"})},
            {"value", json{{"type", "elapsed"}, {"duration", "1s"}}},
        }},
    });
    ASSERT_EQ(edited.messages.size(), 1U);
    ASSERT_EQ(edited.messages[0]["type"], "state");
    EXPECT_TRUE(edited.messages[0]["canUndo"].get<bool>());

    divergencesplitter::test::write_text(shared_file, R"(
schema_version: 2
definitions:
  conditions:
    detect:
      parameters:
        roi: {x: 0, y: 0, width: 10, height: 10}
      condition:
        type: detected
        minimum_score: 0.5
        detector:
          type: color_range
          lower: [0, 0, 0]
          upper: [255, 255, 255]
          roi: {param: roi}
)");
    const auto saved = harness.send(json{{"type", "save"}});
    ASSERT_EQ(saved.messages.size(), 1U);
    ASSERT_EQ(saved.messages[0]["type"], "state");
    EXPECT_FALSE(saved.messages[0]["document"]["dirty"].get<bool>());
    EXPECT_TRUE(saved.messages[0]["canUndo"].get<bool>());

    const auto undone = harness.send(json{
        {"type", "command"},
        {"command", json{{"type", "undo"}}},
    });
    ASSERT_EQ(undone.messages.size(), 1U);
    ASSERT_EQ(undone.messages[0]["type"], "state");
    EXPECT_FALSE(undone.messages[0]["canUndo"].get<bool>());
    EXPECT_TRUE(undone.messages[0]["canRedo"].get<bool>());
    EXPECT_TRUE(undone.messages[0]["document"]["dirty"].get<bool>());
    const json* restored = &undone.messages[0]["document"]["start_condition"];
    for (std::size_t depth = 0; depth < nested_not_depth; ++depth) {
        ASSERT_TRUE(restored->is_object()) << depth;
        ASSERT_TRUE(restored->contains("type")) << depth;
        EXPECT_EQ((*restored)["type"], "not") << depth;
        ASSERT_TRUE(restored->contains("condition")) << depth;
        restored = &(*restored)["condition"];
    }
    ASSERT_TRUE(restored->is_object());
    EXPECT_EQ((*restored)["use"], "detect");
    ASSERT_TRUE(restored->contains("with"));
    EXPECT_TRUE((*restored)["with"]["roi"].is_null());
    EXPECT_TRUE(harness.application.session().undo_stack.empty());
    EXPECT_EQ(harness.application.session().redo_stack.size(), 1U);
}

TEST(ScenarioEditorBridge, SaveWritesFileAndClearsDirtyState) {
    TemporaryDirectory directory;
    Harness harness;
    mark_dirty(harness);
    const auto target = directory.path() / "saved.yaml";
    harness.platform.save_path = target;

    const auto result = harness.send(json{{"type", "save"}});
    ASSERT_EQ(result.messages.size(), 1U);
    ASSERT_EQ(result.messages[0]["type"], "state");
    EXPECT_EQ(result.messages[0]["document"]["path"], path_to_utf8(target));
    EXPECT_FALSE(result.messages[0]["document"]["dirty"].get<bool>());
    ASSERT_FALSE(result.messages[0]["workspace"].is_null());
    EXPECT_EQ(
        result.messages[0]["workspace"]["root"],
        path_to_utf8(canonical_path(directory.path()))
    );
    EXPECT_TRUE(std::filesystem::is_regular_file(target));
    EXPECT_FALSE(harness.application.session().dirty);
    ASSERT_TRUE(result.title.has_value());
    EXPECT_EQ(*result.title, "Scenario Builder - saved.yaml");
}

TEST(ScenarioEditorBridge, SaveCancellationPublishesNothing) {
    Harness harness;
    mark_dirty(harness);
    harness.platform.save_path = std::filesystem::path{};

    const auto result = harness.send(json{{"type", "save"}});
    EXPECT_TRUE(result.messages.empty());
    EXPECT_FALSE(result.title.has_value());
    EXPECT_TRUE(harness.application.session().dirty);
    EXPECT_TRUE(harness.application.session().path.empty());
    EXPECT_FALSE(harness.application.workspace().is_open());
    EXPECT_EQ(harness.platform.save_calls, 1);
}

TEST(ScenarioEditorBridge, SaveAsForcesTheSaveDialog) {
    TemporaryDirectory directory;
    Harness harness;
    mark_dirty(harness);
    const auto first = directory.path() / "first.yaml";
    harness.platform.save_path = first;
    (void)harness.send(json{{"type", "save"}});
    ASSERT_EQ(harness.platform.save_calls, 1);

    mark_dirty(harness);
    const auto second = directory.path() / "second.yaml";
    harness.platform.save_path = second;
    const auto result = harness.send(json{{"type", "saveAs"}});
    ASSERT_EQ(result.messages.size(), 1U);
    ASSERT_EQ(result.messages[0]["type"], "state");
    EXPECT_EQ(result.messages[0]["document"]["path"], path_to_utf8(second));
    EXPECT_EQ(harness.platform.save_calls, 2);
    EXPECT_EQ(harness.platform.last_save_current, first);
    EXPECT_TRUE(std::filesystem::is_regular_file(second));
}

TEST(ScenarioEditorBridge, SaveAsCannotOverwriteReferencedSharedDefinitionsFile) {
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
    divergencesplitter::test::write_text(shared_file, shared_text);
    divergencesplitter::test::write_text(scenario_file, scenario_text);

    Harness harness;
    harness.platform.open_path = scenario_file;
    const auto opened = harness.send(json{{"type", "open"}});
    ASSERT_EQ(opened.messages.size(), 1U);
    ASSERT_EQ(opened.messages[0]["type"], "state");
    mark_dirty(harness);
    const auto original_path = harness.application.session().path;

    harness.platform.save_path = shared_file;
    const auto result = harness.send(json{{"type", "saveAs"}});
    ASSERT_EQ(result.messages.size(), 1U);
    ASSERT_EQ(result.messages[0]["type"], "error");
    const std::string message = result.messages[0]["message"].get<std::string>();
    EXPECT_NE(
        message.find("cannot save over the referenced shared definitions file"),
        std::string::npos
    ) << message;
    EXPECT_EQ(divergencesplitter::test::read_text(shared_file), shared_text);
    EXPECT_EQ(divergencesplitter::test::read_text(scenario_file), scenario_text);
    EXPECT_EQ(harness.application.session().path, original_path);
    EXPECT_TRUE(harness.application.session().dirty);
    const auto reopened =
        divergencesplitter::scenario_editor::load_scenario_document(scenario_file);
    EXPECT_TRUE(reopened.start_condition.has_value());
}

TEST(ScenarioEditorBridge, RejectedFirstSaveDoesNotBindWorkspaceForRetry) {
    TemporaryDirectory directory;
    const auto shared_directory = directory.path() / "shared";
    const auto scenario_directory = directory.path() / "scenarios";
    ASSERT_TRUE(std::filesystem::create_directories(shared_directory));
    ASSERT_TRUE(std::filesystem::create_directories(scenario_directory));
    const auto shared_file = shared_directory / "shared.yaml";
    divergencesplitter::test::write_text(shared_file, R"(
schema_version: 2
definitions:
  conditions:
    wait:
      condition:
        type: elapsed
        duration: 1s
)");

    Harness harness;
    EXPECT_FALSE(harness.application.workspace().is_open());
    harness.platform.shared_definitions_path = shared_file;
    const auto selected = harness.send(json{{"type", "pickSharedDefinitions"}});
    ASSERT_EQ(selected.messages.size(), 1U);
    ASSERT_EQ(selected.messages[0]["type"], "state");
    ASSERT_TRUE(
        harness.application.session().document.shared_definitions.has_value()
    );
    EXPECT_EQ(
        *harness.application.session().document.shared_definitions,
        path_to_utf8(std::filesystem::weakly_canonical(shared_file))
    );
    EXPECT_FALSE(harness.application.workspace().is_open());
    EXPECT_TRUE(harness.application.session().path.empty());
    EXPECT_TRUE(harness.application.session().dirty);

    harness.platform.save_path = shared_file;
    const auto rejected = harness.send(json{{"type", "save"}});
    ASSERT_EQ(rejected.messages.size(), 1U);
    ASSERT_EQ(rejected.messages[0]["type"], "error");
    const std::string message = rejected.messages[0]["message"].get<std::string>();
    EXPECT_NE(
        message.find("cannot save over the referenced shared definitions file"),
        std::string::npos
    ) << message;
    EXPECT_FALSE(harness.application.workspace().is_open());
    EXPECT_TRUE(harness.application.session().path.empty());
    EXPECT_TRUE(harness.application.session().dirty);

    const auto scenario_file = scenario_directory / "level.yaml";
    harness.platform.save_path = scenario_file;
    const auto saved = harness.send(json{{"type", "save"}});
    ASSERT_EQ(saved.messages.size(), 1U);
    ASSERT_EQ(saved.messages[0]["type"], "state");
    EXPECT_EQ(saved.messages[0]["document"]["path"], path_to_utf8(scenario_file));
    EXPECT_FALSE(saved.messages[0]["document"]["dirty"].get<bool>());
    ASSERT_FALSE(saved.messages[0]["workspace"].is_null());
    EXPECT_EQ(
        saved.messages[0]["workspace"]["root"],
        path_to_utf8(canonical_path(scenario_directory))
    );
    EXPECT_TRUE(harness.application.workspace().is_open());
    EXPECT_EQ(harness.application.session().path, scenario_file);
    EXPECT_FALSE(harness.application.session().dirty);
    EXPECT_TRUE(std::filesystem::is_regular_file(scenario_file));
}

TEST(ScenarioEditorBridge, SaveAsPublishesDocumentStateWhenListingFails) {
#ifdef _WIN32
    TemporaryDirectory workspace_directory;
    Harness harness;
    harness.platform.workspace_path = workspace_directory.path();
    (void)harness.send(json{{"type", "openWorkspace"}});
    mark_dirty(harness);
    const auto target = workspace_directory.path() / "saved-as.yaml";
    harness.platform.save_path = target;

    DirectoryListingDenial denial(workspace_directory.path());
    if (!denial.active()) {
        GTEST_SKIP() << denial.error();
    }

    const auto result = harness.send(json{{"type", "saveAs"}});
    ASSERT_EQ(result.messages.size(), 1U);
    ASSERT_EQ(result.messages[0]["type"], "state");
    EXPECT_EQ(result.messages[0]["document"]["path"], path_to_utf8(target));
    EXPECT_FALSE(result.messages[0]["document"]["dirty"].get<bool>());
    ASSERT_FALSE(result.messages[0]["workspace"].is_null());
    EXPECT_EQ(result.messages[0]["warning"], "could not list workspace scenarios");
    ASSERT_TRUE(result.title.has_value());
    EXPECT_EQ(*result.title, "Scenario Builder - saved-as.yaml");
    EXPECT_TRUE(std::filesystem::is_regular_file(target));
    EXPECT_EQ(harness.application.session().path, target);
    EXPECT_FALSE(harness.application.session().dirty);
#else
    GTEST_SKIP() << "directory permission denial is Windows-specific";
#endif
}

TEST(ScenarioEditorBridge, WindowTitlePreservesUtf8FileNames) {
    TemporaryDirectory directory;
    const auto scenario_path = directory.path() / std::filesystem::path{L"シーン.yaml"};
    write_scenario(scenario_path);
    Harness harness;
    harness.platform.open_path = scenario_path;
    const auto opened = harness.send(json{{"type", "open"}});
    ASSERT_TRUE(opened.title.has_value());
    EXPECT_EQ(*opened.title, "Scenario Builder - シーン.yaml");

    const auto edited = harness.send(json{
        {"type", "command"},
        {"command", json{
            {"type", "set_value"},
            {"path", json::array({"start_condition", "duration"})},
            {"value", "5s"},
        }},
    });
    ASSERT_TRUE(edited.title.has_value());
    EXPECT_EQ(*edited.title, "Scenario Builder - シーン.yaml *");
}

TEST(ScenarioEditorBridge, InitialDocumentFailureStopsSmokeTest) {
    TemporaryDirectory directory;
    FakePlatform platform;
    ScenarioBuilderApplication application(directory.path() / "missing.yaml", true, platform);
    EXPECT_FALSE(application.initialize());
    EXPECT_TRUE(platform.warnings.empty());
    EXPECT_TRUE(platform.errors.empty());
}

TEST(ScenarioEditorBridge, InitialDocumentFailureWarnsAndStartsFreshSession) {
    TemporaryDirectory directory;
    FakePlatform platform;
    ScenarioBuilderApplication application(directory.path() / "missing.yaml", false, platform);
    EXPECT_TRUE(application.initialize());
    ASSERT_EQ(platform.warnings.size(), 1U);
    EXPECT_TRUE(application.session().path.empty());
    EXPECT_TRUE(application.workspace().is_open());
}

TEST(ScenarioEditorBridge, InitialDocumentOpensSessionAndWorkspace) {
    TemporaryDirectory directory;
    const auto scenario_path = directory.path() / "scene.yaml";
    write_scenario(scenario_path);
    FakePlatform platform;
    ScenarioBuilderApplication application(scenario_path, false, platform);
    EXPECT_TRUE(application.initialize());
    EXPECT_EQ(application.session().path, scenario_path);
    EXPECT_FALSE(application.session().dirty);
    EXPECT_TRUE(application.workspace().is_open());
    EXPECT_EQ(application.workspace().root(), canonical_path(directory.path()));
}

TEST(ScenarioEditorBridge, ReadyPublishesLoadedDocumentWhenWorkspaceListingIsDenied) {
#ifdef _WIN32
    TemporaryDirectory directory;
    const auto scenario_path = directory.path() / "scene.yaml";
    write_scenario(scenario_path);
    ASSERT_TRUE(std::filesystem::create_directories(directory.path() / "Asset"));

    DirectoryListingDenial denial(directory.path());
    if (!denial.active()) {
        GTEST_SKIP() << denial.error();
    }
    {
        std::error_code enumeration_error;
        (void)std::filesystem::directory_iterator(directory.path(), enumeration_error);
        if (!enumeration_error) {
            GTEST_SKIP() << "workspace enumeration is still permitted";
        }
    }

    Harness harness(scenario_path);
    EXPECT_TRUE(harness.platform.warnings.empty());
    EXPECT_EQ(harness.application.session().path, scenario_path);

    const auto result = harness.send(json{{"type", "ready"}});
    ASSERT_EQ(result.messages.size(), 1U);
    ASSERT_EQ(result.messages[0]["type"], "state");
    EXPECT_EQ(result.messages[0]["document"]["path"], path_to_utf8(scenario_path));
    EXPECT_FALSE(result.messages[0]["document"]["dirty"].get<bool>());
    ASSERT_FALSE(result.messages[0]["workspace"].is_null());
    EXPECT_TRUE(result.messages[0]["workspace"]["scenarios"].empty());
    EXPECT_TRUE(result.messages[0]["workspace"]["assets"].empty());
    EXPECT_EQ(result.messages[0]["warning"], "could not list workspace scenarios");
#else
    GTEST_SKIP() << "directory permission denial is Windows-specific";
#endif
}

}  // namespace

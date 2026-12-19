#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>

#include <nlohmann/json.hpp>

#include "scenario_builder_test_helpers.hpp"

namespace {

using namespace divergencesplitter::test::scenario_builder_helpers;

constexpr const char* shared_definitions_yaml = R"(
schema_version: 2
definitions:
  conditions:
    wait:
      parameters:
        duration: 1s
      condition:
        type: elapsed
        duration: {param: duration}
  detectors:
    green:
      detector:
        type: color_range
        lower: [0, 120, 0]
        upper: [100, 255, 100]
)";

bool has_definition(const json& state, const char* kind, std::string_view name) {
    for (const auto& definition : state["document"]["definitions"][kind]) {
        if (definition["name"].get<std::string>() == name) {
            return true;
        }
    }
    return false;
}

TEST(ScenarioEditorBridge, OpenWorkspaceCreatesWorkspaceState) {
    TemporaryDirectory workspace_directory;
    Harness harness;
    harness.platform.workspace_path = workspace_directory.path();

    const auto result = harness.send(json{{"type", "openWorkspace"}});
    ASSERT_EQ(result.messages.size(), 1U);
    const auto& state = result.messages[0];
    ASSERT_EQ(state["type"], "state");
    ASSERT_FALSE(state["workspace"].is_null());
    EXPECT_EQ(state["workspace"]["root"], path_to_utf8(canonical_path(workspace_directory.path())));
    EXPECT_TRUE(state["workspace"]["assets"].is_array());
    EXPECT_TRUE(state["workspace"]["scenarios"].is_array());
    EXPECT_TRUE(std::filesystem::is_directory(workspace_directory.path() / "Asset"));
    ASSERT_TRUE(result.title.has_value());
    EXPECT_EQ(*result.title, "Scenario Builder - Untitled");
    EXPECT_EQ(harness.platform.workspace_calls, 1);
}

TEST(ScenarioEditorBridge, OpenWorkspaceFailureKeepsSavedStateAndTitle) {
    TemporaryDirectory directory;
    const auto saved = directory.path() / "saved.yaml";

    Harness harness;
    mark_dirty(harness);
    harness.platform.decision = DiscardChangesDecision::save;
    harness.platform.save_path = saved;
    harness.platform.workspace_path = directory.path() / "missing";

    const auto result = harness.send(json{{"type", "openWorkspace"}});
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

TEST(ScenarioEditorBridge, OpenWorkspaceFailureAfterValidationKeepsActiveWorkspace) {
    TemporaryDirectory active_directory;
    TemporaryDirectory rejected_directory;
    {
        std::ofstream stream{rejected_directory.path() / "Asset", std::ios::binary};
        stream << "not a directory";
    }

    Harness harness;
    harness.platform.workspace_path = active_directory.path();
    const auto opened = harness.send(json{{"type", "openWorkspace"}});
    ASSERT_EQ(opened.messages.size(), 1U);
    EXPECT_EQ(
        opened.messages[0]["workspace"]["root"],
        path_to_utf8(canonical_path(active_directory.path()))
    );

    mark_dirty(harness);
    const auto saved = active_directory.path() / "saved.yaml";
    harness.platform.decision = DiscardChangesDecision::save;
    harness.platform.save_path = saved;
    harness.platform.workspace_path = rejected_directory.path();

    const auto result = harness.send(json{{"type", "openWorkspace"}});
    ASSERT_EQ(result.messages.size(), 2U);
    EXPECT_EQ(result.messages[0]["type"], "state");
    EXPECT_EQ(result.messages[0]["document"]["path"], path_to_utf8(saved));
    EXPECT_FALSE(result.messages[0]["document"]["dirty"].get<bool>());
    EXPECT_EQ(result.messages[1]["type"], "error");
    EXPECT_EQ(
        result.messages[1]["message"],
        "Asset must be a directory inside the workspace"
    );
    ASSERT_TRUE(result.title.has_value());
    EXPECT_EQ(*result.title, "Scenario Builder - saved.yaml");
    EXPECT_EQ(
        harness.application.workspace().root(),
        canonical_path(active_directory.path())
    );

    const auto ready = harness.send(json{{"type", "ready"}});
    ASSERT_EQ(ready.messages.size(), 1U);
    EXPECT_EQ(ready.messages[0]["type"], "state");
    EXPECT_EQ(
        ready.messages[0]["workspace"]["root"],
        path_to_utf8(canonical_path(active_directory.path()))
    );

    mark_dirty(harness);
    const auto saved_again = harness.send(json{{"type", "save"}});
    ASSERT_EQ(saved_again.messages.size(), 1U);
    EXPECT_EQ(saved_again.messages[0]["type"], "state");
    EXPECT_EQ(saved_again.messages[0]["document"]["path"], path_to_utf8(saved));
    EXPECT_FALSE(saved_again.messages[0]["document"]["dirty"].get<bool>());
}

TEST(ScenarioEditorBridge, OpenWorkspaceEnumerationFailureKeepsActiveWorkspace) {
#ifdef _WIN32
    TemporaryDirectory active_directory;
    TemporaryDirectory rejected_directory;
    std::filesystem::create_directory(rejected_directory.path() / "Asset");
    DirectoryListingDenial denial(rejected_directory.path() / "Asset");
    if (!denial.active()) {
        GTEST_SKIP() << denial.error();
    }

    Harness harness;
    harness.platform.workspace_path = active_directory.path();
    const auto opened = harness.send(json{{"type", "openWorkspace"}});
    ASSERT_EQ(opened.messages.size(), 1U);

    mark_dirty(harness);
    const auto saved = active_directory.path() / "saved.yaml";
    harness.platform.decision = DiscardChangesDecision::save;
    harness.platform.save_path = saved;
    harness.platform.workspace_path = rejected_directory.path();

    const auto result = harness.send(json{{"type", "openWorkspace"}});
    ASSERT_EQ(result.messages.size(), 2U);
    EXPECT_EQ(result.messages[0]["type"], "state");
    EXPECT_EQ(result.messages[0]["document"]["path"], path_to_utf8(saved));
    EXPECT_FALSE(result.messages[0]["document"]["dirty"].get<bool>());
    EXPECT_EQ(result.messages[1]["type"], "error");
    EXPECT_EQ(result.messages[1]["scope"], "state");
    EXPECT_EQ(result.messages[1]["message"], "could not list workspace assets");
    ASSERT_TRUE(result.title.has_value());
    EXPECT_EQ(*result.title, "Scenario Builder - saved.yaml");
    EXPECT_EQ(harness.application.session().path, saved);
    EXPECT_EQ(
        harness.application.workspace().root(),
        canonical_path(active_directory.path())
    );

    const auto ready = harness.send(json{{"type", "ready"}});
    ASSERT_EQ(ready.messages.size(), 1U);
    EXPECT_EQ(ready.messages[0]["type"], "state");
    EXPECT_EQ(
        ready.messages[0]["workspace"]["root"],
        path_to_utf8(canonical_path(active_directory.path()))
    );
#else
    GTEST_SKIP() << "directory permission denial is Windows-specific";
#endif
}

TEST(ScenarioEditorBridge, OpenWorkspacePickerFailureKeepsSavedStateAndTitle) {
    TemporaryDirectory directory;
    const auto saved = directory.path() / "saved.yaml";

    Harness harness;
    mark_dirty(harness);
    harness.platform.decision = DiscardChangesDecision::save;
    harness.platform.save_path = saved;
    harness.platform.throw_on_workspace_pick = true;

    const auto result = harness.send(json{{"type", "openWorkspace"}});
    ASSERT_EQ(result.messages.size(), 2U);
    EXPECT_EQ(result.messages[0]["type"], "state");
    EXPECT_EQ(result.messages[0]["document"]["path"], path_to_utf8(saved));
    EXPECT_FALSE(result.messages[0]["document"]["dirty"].get<bool>());
    EXPECT_EQ(result.messages[1]["type"], "error");
    EXPECT_EQ(
        result.messages[1]["message"],
        "could not configure the workspace folder picker"
    );
    ASSERT_TRUE(result.title.has_value());
    EXPECT_EQ(*result.title, "Scenario Builder - saved.yaml");
    EXPECT_EQ(harness.application.session().path, saved);
    EXPECT_TRUE(std::filesystem::is_regular_file(saved));
    EXPECT_EQ(harness.platform.workspace_calls, 1);
    EXPECT_EQ(
        harness.application.workspace().root(),
        canonical_path(directory.path())
    );
}

TEST(ScenarioEditorBridge, AddAssetImportsImageAndPublishesMessages) {
    TemporaryDirectory workspace_directory;
    TemporaryDirectory source_directory;
    Harness harness;
    harness.platform.workspace_path = workspace_directory.path();
    (void)harness.send(json{{"type", "openWorkspace"}});

    const auto source = source_directory.path() / "source.png";
    write_image(source);
    harness.platform.image_path = source;

    const auto result = harness.send(json{{"type", "addAsset"}});
    ASSERT_EQ(result.messages.size(), 2U);
    EXPECT_EQ(result.messages[0]["type"], "state");
    EXPECT_EQ(result.messages[1]["type"], "assetAdded");
    EXPECT_EQ(result.messages[1]["asset"], "Asset/source.png");
    ASSERT_TRUE(result.messages[0]["workspace"]["assets"].is_array());
    EXPECT_EQ(result.messages[0]["workspace"]["assets"].size(), 1U);
    EXPECT_TRUE(std::filesystem::is_regular_file(
        workspace_directory.path() / "Asset" / "source.png"
    ));
    EXPECT_EQ(harness.platform.image_calls, 1);
}

TEST(ScenarioEditorBridge, AddAssetCancellationReturnsRequestMatchedResponse) {
    TemporaryDirectory workspace_directory;
    Harness harness;
    harness.platform.workspace_path = workspace_directory.path();
    (void)harness.send(json{{"type", "openWorkspace"}});
    const auto before = harness.application.state();

    const auto result = harness.send(json{
        {"type", "addAsset"},
        {"requestId", 41},
    });
    ASSERT_EQ(result.messages.size(), 1U);
    EXPECT_EQ(result.messages[0]["type"], "cancelled");
    EXPECT_EQ(result.messages[0]["requestId"], 41);
    EXPECT_FALSE(result.title.has_value());
    EXPECT_EQ(harness.application.state(), before);
    EXPECT_EQ(harness.platform.image_calls, 1);
}

TEST(ScenarioEditorBridge, AddAssetAcknowledgesImportAfterStatePublicationError) {
#ifdef _WIN32
    TemporaryDirectory workspace_directory;
    TemporaryDirectory source_directory;
    Harness harness;
    harness.platform.workspace_path = workspace_directory.path();
    write_image_scenario(workspace_directory.path() / "level.yaml");
    const auto opened_workspace = harness.send(json{{"type", "openWorkspace"}});
    ASSERT_EQ(opened_workspace.messages.size(), 1U);
    ASSERT_EQ(opened_workspace.messages[0]["type"], "state");
    const auto opened_scenario = harness.send(json{
        {"type", "openScenario"},
        {"name", "level.yaml"},
    });
    ASSERT_EQ(opened_scenario.messages.size(), 1U);
    ASSERT_EQ(opened_scenario.messages[0]["type"], "state");
    EXPECT_EQ(
        opened_scenario.messages[0]["document"]["start_condition"]["detector"]["reference"],
        "reference.png"
    );
    ASSERT_TRUE(opened_scenario.title.has_value());
    EXPECT_EQ(*opened_scenario.title, "Scenario Builder - level.yaml");

    const auto source = source_directory.path() / "source.png";
    write_image(source);
    harness.platform.image_path = source;
    DirectoryListingDenial denial(workspace_directory.path());
    if (!denial.active()) {
        GTEST_SKIP() << denial.error();
    }

    const auto result = harness.send(json{{"type", "addAsset"}});
    ASSERT_EQ(result.messages.size(), 2U);
    EXPECT_EQ(result.messages[0]["type"], "error");
    EXPECT_EQ(result.messages[0]["scope"], "state");
    EXPECT_EQ(result.messages[0]["message"], "could not list workspace scenarios");
    EXPECT_EQ(result.messages[1]["type"], "assetAdded");
    EXPECT_EQ(result.messages[1]["asset"], "Asset/source.png");
    EXPECT_TRUE(std::filesystem::is_regular_file(
        workspace_directory.path() / "Asset" / "source.png"
    ));

    const auto stored = harness.send(json{
        {"type", "command"},
        {"command", json{
            {"type", "set_value"},
            {"path", json::array({"start_condition", "detector", "reference"})},
            {"value", "Asset/source.png"},
        }},
    });
    ASSERT_EQ(stored.messages.size(), 1U);
    EXPECT_EQ(stored.messages[0]["type"], "state");
    EXPECT_EQ(stored.messages[0]["warning"], "could not list workspace scenarios");
    EXPECT_EQ(
        stored.messages[0]["document"]["start_condition"]["detector"]["reference"],
        "Asset/source.png"
    );
#else
    GTEST_SKIP() << "directory permission denial is Windows-specific";
#endif
}

TEST(ScenarioEditorBridge, AddAssetWithoutWorkspaceReturnsError) {
    TemporaryDirectory source_directory;
    const auto source = source_directory.path() / "source.png";
    write_image(source);
    Harness harness;
    harness.platform.image_path = source;

    const auto result = harness.send(json{{"type", "addAsset"}});
    ASSERT_EQ(result.messages.size(), 1U);
    EXPECT_EQ(result.messages[0]["type"], "error");
    EXPECT_EQ(result.messages[0]["message"], "open a workspace before adding an image");
    EXPECT_EQ(harness.platform.image_calls, 0);
}

TEST(ScenarioEditorBridge, PickInputImageReturnsPreviewData) {
    TemporaryDirectory directory;
    const auto image = directory.path() / "input.png";
    write_image(image);
    Harness harness;
    harness.platform.image_path = image;

    const auto result = harness.send(json{{"type", "pickInputImage"}});
    ASSERT_EQ(result.messages.size(), 1U);
    const auto& message = result.messages[0];
    EXPECT_EQ(message["type"], "inputImage");
    EXPECT_EQ(message["name"], "input.png");
    EXPECT_EQ(message["path"], path_to_utf8(image));
    const std::string url = message["url"].get<std::string>();
    EXPECT_EQ(url.rfind(image_prefix, 0), 0U);
    EXPECT_GT(url.size(), image_prefix.size());
}

TEST(ScenarioEditorBridge, PickInputImageDecodeFailureReturnsErrorJson) {
    TemporaryDirectory directory;
    const auto image = directory.path() / "broken.png";
    {
        std::ofstream stream{image, std::ios::binary};
        stream << "this is not an image";
    }
    Harness harness;
    harness.platform.image_path = image;

    const auto result = harness.send(json{{"type", "pickInputImage"}});
    ASSERT_EQ(result.messages.size(), 1U);
    EXPECT_EQ(result.messages[0]["type"], "error");
    const std::string message = result.messages[0]["message"].get<std::string>();
    EXPECT_NE(message.find("could not decode image"), std::string::npos);
}

TEST(ScenarioEditorBridge, PickInputImageMissingFileReturnsErrorJson) {
    TemporaryDirectory directory;
    Harness harness;
    harness.platform.image_path = directory.path() / "missing.png";

    const auto result = harness.send(json{{"type", "pickInputImage"}});
    ASSERT_EQ(result.messages.size(), 1U);
    EXPECT_EQ(result.messages[0]["type"], "error");
    const std::string message = result.messages[0]["message"].get<std::string>();
    EXPECT_NE(message.find("could not open image file"), std::string::npos);
}

TEST(ScenarioEditorBridge, LoadReferenceImageResolvesWorkspaceAsset) {
    TemporaryDirectory workspace_directory;
    Harness harness;
    harness.platform.workspace_path = workspace_directory.path();
    (void)harness.send(json{{"type", "openWorkspace"}});
    write_image(workspace_directory.path() / "Asset" / "reference.png");

    const auto result = harness.send(json{
        {"type", "loadReferenceImage"},
        {"reference", "Asset/reference.png"},
    });
    ASSERT_EQ(result.messages.size(), 1U);
    EXPECT_EQ(result.messages[0]["type"], "referenceImage");
    EXPECT_EQ(result.messages[0]["reference"], "Asset/reference.png");
    const std::string url = result.messages[0]["url"].get<std::string>();
    EXPECT_EQ(url.rfind(image_prefix, 0), 0U);

    const auto missing = harness.send(json{
        {"type", "loadReferenceImage"},
        {"reference", "Asset/missing.png"},
    });
    ASSERT_EQ(missing.messages.size(), 1U);
    EXPECT_EQ(missing.messages[0]["type"], "error");
    const std::string message = missing.messages[0]["message"].get<std::string>();
    EXPECT_NE(message.find("could not open image file"), std::string::npos) << message;
}

TEST(ScenarioEditorBridge, LoadReferenceImageValidatesWorkspaceAndReference) {
    Harness harness;
    const auto closed = harness.send(json{
        {"type", "loadReferenceImage"},
        {"reference", "Asset/reference.png"},
    });
    ASSERT_EQ(closed.messages.size(), 1U);
    EXPECT_EQ(closed.messages[0]["message"], "open a workspace before previewing an image");

    TemporaryDirectory workspace_directory;
    harness.platform.workspace_path = workspace_directory.path();
    (void)harness.send(json{{"type", "openWorkspace"}});
    const auto empty = harness.send(json{{"type", "loadReferenceImage"}});
    ASSERT_EQ(empty.messages.size(), 1U);
    EXPECT_EQ(empty.messages[0]["message"], "reference image is empty");
}

TEST(ScenarioEditorBridge, PickSharedDefinitionsUsesWorkspaceRelativeReference) {
    TemporaryDirectory workspace_directory;
    std::filesystem::create_directories(workspace_directory.path() / "shared");
    const auto shared_file = workspace_directory.path() / "shared" / "definitions.yaml";
    divergencesplitter::test::write_text(shared_file, shared_definitions_yaml);

    Harness harness;
    harness.platform.workspace_path = workspace_directory.path();
    (void)harness.send(json{{"type", "openWorkspace"}});
    harness.platform.shared_definitions_path = shared_file;

    const auto result = harness.send(json{{"type", "pickSharedDefinitions"}});
    ASSERT_EQ(result.messages.size(), 1U);
    const auto& state = result.messages[0];
    EXPECT_EQ(state["type"], "state");
    EXPECT_EQ(state["document"]["shared_definitions"], "shared/definitions.yaml");
    EXPECT_TRUE(state["document"]["dirty"].get<bool>());
    EXPECT_TRUE(state["canUndo"].get<bool>());
    EXPECT_TRUE(has_definition(state, "conditions", "wait"));
    EXPECT_TRUE(has_definition(state, "detectors", "green"));
    ASSERT_TRUE(result.title.has_value());
    EXPECT_EQ(*result.title, "Scenario Builder - Untitled *");
    EXPECT_EQ(harness.platform.shared_definitions_calls, 1);
    EXPECT_EQ(
        harness.platform.last_shared_definitions_directory,
        canonical_path(workspace_directory.path())
    );
}

TEST(ScenarioEditorBridge, PickSharedDefinitionsUsesAbsoluteReferenceOutsideWorkspace) {
    TemporaryDirectory directory;
    const auto workspace_directory = directory.path() / "workspace";
    std::filesystem::create_directories(workspace_directory);
    const auto shared_file = directory.path() / "shared.yaml";
    divergencesplitter::test::write_text(shared_file, shared_definitions_yaml);

    Harness harness;
    harness.platform.workspace_path = workspace_directory;
    (void)harness.send(json{{"type", "openWorkspace"}});
    harness.platform.shared_definitions_path = shared_file;

    const auto result = harness.send(json{{"type", "pickSharedDefinitions"}});
    ASSERT_EQ(result.messages.size(), 1U);
    EXPECT_EQ(result.messages[0]["type"], "state");
    EXPECT_EQ(
        result.messages[0]["document"]["shared_definitions"],
        path_to_utf8(canonical_path(shared_file))
    );
    EXPECT_TRUE(has_definition(result.messages[0], "conditions", "wait"));
}

TEST(ScenarioEditorBridge, PickSharedDefinitionsCancellationKeepsState) {
    TemporaryDirectory workspace_directory;
    Harness harness;
    harness.platform.workspace_path = workspace_directory.path();
    (void)harness.send(json{{"type", "openWorkspace"}});
    const auto before = harness.application.state();

    const auto result = harness.send(json{{"type", "pickSharedDefinitions"}});
    ASSERT_EQ(result.messages.size(), 1U);
    EXPECT_EQ(result.messages[0]["type"], "cancelled");
    EXPECT_FALSE(result.title.has_value());
    EXPECT_EQ(harness.application.state(), before);
    EXPECT_EQ(harness.platform.shared_definitions_calls, 1);
    EXPECT_EQ(
        harness.platform.last_shared_definitions_directory,
        canonical_path(workspace_directory.path())
    );
    EXPECT_FALSE(harness.application.session().dirty);
}

TEST(ScenarioEditorBridge, PickSharedDefinitionsRejectsInvalidFileKeepsState) {
    TemporaryDirectory workspace_directory;
    const auto valid_file = workspace_directory.path() / "shared.yaml";
    const auto invalid_file = workspace_directory.path() / "broken.yaml";
    divergencesplitter::test::write_text(valid_file, shared_definitions_yaml);
    divergencesplitter::test::write_text(
        invalid_file,
        "schema_version: 2\ndefinitions: [\n"
    );

    Harness harness;
    harness.platform.workspace_path = workspace_directory.path();
    (void)harness.send(json{{"type", "openWorkspace"}});
    harness.platform.shared_definitions_path = valid_file;
    const auto accepted = harness.send(json{{"type", "pickSharedDefinitions"}});
    ASSERT_EQ(accepted.messages.size(), 1U);
    ASSERT_EQ(accepted.messages[0]["type"], "state");
    const auto before = harness.application.state();

    harness.platform.shared_definitions_path = invalid_file;
    const auto result = harness.send(json{{"type", "pickSharedDefinitions"}});
    ASSERT_EQ(result.messages.size(), 1U);
    EXPECT_EQ(result.messages[0]["type"], "error");
    EXPECT_NE(
        result.messages[0]["message"].get<std::string>().find("shared definitions"),
        std::string::npos
    );
    EXPECT_FALSE(result.title.has_value());
    EXPECT_EQ(harness.application.state(), before);
    ASSERT_TRUE(
        harness.application.session().document.shared_definitions.has_value()
    );
    EXPECT_EQ(
        *harness.application.session().document.shared_definitions,
        "shared.yaml"
    );
    EXPECT_EQ(harness.application.session().undo_stack.size(), 1U);
    EXPECT_EQ(harness.platform.shared_definitions_calls, 2);
}

TEST(ScenarioEditorBridge, ClearSharedDefinitionsIsUndoableAndRedoable) {
    TemporaryDirectory workspace_directory;
    const auto shared_file = workspace_directory.path() / "shared.yaml";
    divergencesplitter::test::write_text(shared_file, shared_definitions_yaml);

    Harness harness;
    harness.platform.workspace_path = workspace_directory.path();
    (void)harness.send(json{{"type", "openWorkspace"}});

    const auto no_reference = harness.send(json{{"type", "clearSharedDefinitions"}});
    ASSERT_EQ(no_reference.messages.size(), 1U);
    EXPECT_EQ(no_reference.messages[0]["type"], "cancelled");
    EXPECT_FALSE(no_reference.title.has_value());

    harness.platform.shared_definitions_path = shared_file;
    const auto selected = harness.send(json{{"type", "pickSharedDefinitions"}});
    ASSERT_EQ(selected.messages.size(), 1U);
    ASSERT_EQ(selected.messages[0]["type"], "state");

    const auto cleared = harness.send(json{{"type", "clearSharedDefinitions"}});
    ASSERT_EQ(cleared.messages.size(), 1U);
    EXPECT_EQ(cleared.messages[0]["type"], "state");
    EXPECT_TRUE(cleared.messages[0]["document"]["shared_definitions"].is_null());
    EXPECT_FALSE(has_definition(cleared.messages[0], "conditions", "wait"));
    EXPECT_TRUE(cleared.messages[0]["document"]["dirty"].get<bool>());
    ASSERT_TRUE(cleared.title.has_value());
    EXPECT_EQ(*cleared.title, "Scenario Builder - Untitled *");

    const auto undone = harness.send(json{
        {"type", "command"},
        {"command", json{{"type", "undo"}}},
    });
    ASSERT_EQ(undone.messages.size(), 1U);
    EXPECT_EQ(undone.messages[0]["type"], "state");
    EXPECT_EQ(undone.messages[0]["document"]["shared_definitions"], "shared.yaml");
    EXPECT_TRUE(has_definition(undone.messages[0], "conditions", "wait"));
    EXPECT_TRUE(has_definition(undone.messages[0], "detectors", "green"));

    const auto redone = harness.send(json{
        {"type", "command"},
        {"command", json{{"type", "redo"}}},
    });
    ASSERT_EQ(redone.messages.size(), 1U);
    EXPECT_EQ(redone.messages[0]["type"], "state");
    EXPECT_TRUE(redone.messages[0]["document"]["shared_definitions"].is_null());
    EXPECT_FALSE(has_definition(redone.messages[0], "conditions", "wait"));
}

}  // namespace

#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "divergencesplitter/scenario/editor/document.hpp"
#include "divergencesplitter/scenario/editor/workspace.hpp"
#include "scenario_builder_platform.hpp"

namespace divergencesplitter::scenario_builder {

struct ScenarioBuilderOperationResult {
    bool proceed{true};
    std::vector<nlohmann::json> messages;
    std::optional<std::string> title;
};

// Host-independent Scenario Builder behavior. Every method corresponds to a
// message from the WebView bridge and returns the messages that must be sent
// back to the frontend.
class ScenarioBuilderApplication {
public:
    ScenarioBuilderApplication(
        std::filesystem::path initial_document,
        bool smoke_test,
        ScenarioBuilderPlatform& platform
    );

    // Loads the optional initial document. Returns false only when a smoke test
    // could not open the requested document; interactive failures fall back to
    // a fresh session after showing a warning.
    [[nodiscard]] bool initialize();

    [[nodiscard]] ScenarioBuilderOperationResult confirm_discard_changes();
    [[nodiscard]] ScenarioBuilderOperationResult apply_command(
        const nlohmann::json& command
    );
    [[nodiscard]] ScenarioBuilderOperationResult new_document();
    [[nodiscard]] ScenarioBuilderOperationResult open_workspace();
    [[nodiscard]] ScenarioBuilderOperationResult open_scenario(std::string_view name);
    [[nodiscard]] ScenarioBuilderOperationResult open_scenario_dialog();
    [[nodiscard]] ScenarioBuilderOperationResult add_asset();
    [[nodiscard]] ScenarioBuilderOperationResult pick_input_image();
    [[nodiscard]] ScenarioBuilderOperationResult pick_shared_definitions();
    [[nodiscard]] ScenarioBuilderOperationResult clear_shared_definitions();
    [[nodiscard]] ScenarioBuilderOperationResult load_reference_image(
        std::string_view reference
    );
    [[nodiscard]] ScenarioBuilderOperationResult save(bool force_picker);

    [[nodiscard]] nlohmann::json state(bool tolerate_listing_errors = false) const;
    [[nodiscard]] std::string window_title() const;
    [[nodiscard]] bool smoke_test() const noexcept { return smoke_test_; }
    [[nodiscard]] const scenario_editor::EditorSession& session() const noexcept {
        return session_;
    }
    [[nodiscard]] const scenario_editor::ScenarioWorkspace& workspace() const noexcept {
        return workspace_;
    }

private:
    [[nodiscard]] nlohmann::json state_for(
        const scenario_editor::EditorSession& session,
        const scenario_editor::ScenarioWorkspace& workspace,
        bool tolerate_listing_errors = false
    ) const;
    [[nodiscard]] nlohmann::json workspace_json(
        const scenario_editor::ScenarioWorkspace& workspace,
        bool tolerate_listing_errors,
        std::string& warning
    ) const;
    void append_state_or_error(
        ScenarioBuilderOperationResult& result,
        bool tolerate_listing_errors = false
    );

    std::filesystem::path initial_document_;
    bool smoke_test_;
    ScenarioBuilderPlatform& platform_;
    scenario_editor::EditorSession session_;
    scenario_editor::ScenarioWorkspace workspace_;
};

}  // namespace divergencesplitter::scenario_builder

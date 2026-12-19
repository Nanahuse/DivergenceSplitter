#include "scenario_builder_application.hpp"

#include <exception>
#include <stdexcept>
#include <utility>

#include "image_data_url.hpp"
#include "scenario_builder_error.hpp"

namespace divergencesplitter::scenario_builder {
namespace {

using nlohmann::json;
using scenario_editor::EditorSession;
using scenario_editor::apply_editor_command;
using scenario_editor::editor_state_json;
using scenario_editor::new_editor_session;
using scenario_editor::open_editor_session;
using scenario_editor::path_to_utf8;
using scenario_editor::save_editor_session;
using scenario_editor::set_shared_definitions;

}  // namespace

ScenarioBuilderApplication::ScenarioBuilderApplication(
    std::filesystem::path initial_document,
    bool smoke_test,
    ScenarioBuilderPlatform& platform
)
    : initial_document_(std::move(initial_document)),
      smoke_test_(smoke_test),
      platform_(platform) {}

bool ScenarioBuilderApplication::initialize() {
    if (initial_document_.empty()) {
        session_ = new_editor_session();
        return true;
    }
    try {
        workspace_.open(initial_document_.parent_path());
        session_ = open_editor_session(initial_document_, workspace_.root());
    } catch (const std::exception& error) {
        if (smoke_test_) {
            return false;
        }
        platform_.show_warning(error.what());
        session_ = new_editor_session();
    }
    return true;
}

ScenarioBuilderOperationResult ScenarioBuilderApplication::confirm_discard_changes() {
    ScenarioBuilderOperationResult result;
    if (!session_.dirty) {
        return result;
    }
    switch (platform_.confirm_discard_changes()) {
    case DiscardChangesDecision::cancel:
        result.proceed = false;
        return result;
    case DiscardChangesDecision::discard:
        return result;
    case DiscardChangesDecision::save:
        break;
    }
    try {
        ScenarioBuilderOperationResult saved = save(false);
        result.proceed = saved.proceed;
        result.messages = std::move(saved.messages);
        result.title = std::move(saved.title);
    } catch (const std::exception& error) {
        platform_.show_error(error.what());
        result.proceed = false;
    }
    return result;
}

ScenarioBuilderOperationResult ScenarioBuilderApplication::apply_command(
    const json& command
) {
    EditorSession next = session_;
    apply_editor_command(next, command);
    json state = state_for(next, workspace_, true);
    session_ = std::move(next);
    ScenarioBuilderOperationResult result;
    result.messages.push_back(std::move(state));
    result.title = window_title();
    return result;
}

ScenarioBuilderOperationResult ScenarioBuilderApplication::new_document() {
    ScenarioBuilderOperationResult result = confirm_discard_changes();
    if (!result.proceed) {
        return result;
    }
    EditorSession candidate_session = new_editor_session(
        workspace_.is_open() ? workspace_.root() : std::filesystem::path{}
    );
    json candidate_state = state_for(candidate_session, workspace_, true);
    session_ = std::move(candidate_session);
    result.title = window_title();
    result.messages.push_back(std::move(candidate_state));
    return result;
}

ScenarioBuilderOperationResult ScenarioBuilderApplication::open_workspace() {
    ScenarioBuilderOperationResult result = confirm_discard_changes();
    if (!result.proceed) {
        return result;
    }
    bool publishing_state = false;
    try {
        const auto directory = platform_.pick_workspace();
        if (directory.empty()) {
            return result;
        }
        scenario_editor::ScenarioWorkspace candidate_workspace;
        candidate_workspace.open(directory);
        EditorSession candidate_session = new_editor_session(candidate_workspace.root());
        publishing_state = true;
        json candidate_state = state_for(candidate_session, candidate_workspace);
        workspace_ = std::move(candidate_workspace);
        session_ = std::move(candidate_session);
        result.title = window_title();
        result.messages.push_back(std::move(candidate_state));
    } catch (const std::exception& error) {
        result.messages.push_back(
            error_message(error.what(), publishing_state)
        );
    }
    return result;
}

ScenarioBuilderOperationResult ScenarioBuilderApplication::open_scenario(
    std::string_view name
) {
    if (!workspace_.is_open()) {
        throw std::runtime_error("workspace is not open");
    }
    ScenarioBuilderOperationResult result = confirm_discard_changes();
    if (!result.proceed) {
        return result;
    }
    try {
        const auto path = workspace_.scenario_path(name);
        EditorSession candidate_session = open_editor_session(path, workspace_.root());
        json candidate_state = state_for(candidate_session, workspace_);
        session_ = std::move(candidate_session);
        result.title = window_title();
        result.messages.push_back(std::move(candidate_state));
    } catch (const std::exception& error) {
        result.messages.push_back(error_message(error.what()));
    }
    return result;
}

ScenarioBuilderOperationResult ScenarioBuilderApplication::open_scenario_dialog() {
    ScenarioBuilderOperationResult result = confirm_discard_changes();
    if (!result.proceed) {
        return result;
    }
    const auto path = platform_.pick_open_scenario(
        workspace_.is_open() ? workspace_.root() : std::filesystem::path{}
    );
    if (path.empty()) {
        return result;
    }
    try {
        scenario_editor::ScenarioWorkspace candidate_workspace = workspace_;
        if (!workspace_.is_open()) {
            candidate_workspace.open(path.parent_path());
        } else {
            candidate_workspace.validate_scenario_destination(path);
        }
        EditorSession candidate_session = open_editor_session(path, candidate_workspace.root());
        json candidate_state = state_for(candidate_session, candidate_workspace);
        workspace_ = std::move(candidate_workspace);
        session_ = std::move(candidate_session);
        result.title = window_title();
        result.messages.push_back(std::move(candidate_state));
    } catch (const std::exception& error) {
        result.messages.push_back(error_message(error.what()));
    }
    return result;
}

ScenarioBuilderOperationResult ScenarioBuilderApplication::add_asset() {
    if (!workspace_.is_open()) {
        throw std::runtime_error("open a workspace before adding an image");
    }
    const auto source = platform_.pick_image(workspace_.asset_directory());
    if (source.empty()) {
        ScenarioBuilderOperationResult result;
        result.messages.push_back(json{{"type", "cancelled"}});
        return result;
    }
    const std::string asset = workspace_.import_asset(source);
    ScenarioBuilderOperationResult result;
    append_state_or_error(result);
    result.messages.push_back(json{{"type", "assetAdded"}, {"asset", asset}});
    return result;
}

ScenarioBuilderOperationResult ScenarioBuilderApplication::pick_input_image() {
    const auto source = platform_.pick_image({});
    if (source.empty()) {
        return {};
    }
    ScenarioBuilderOperationResult result;
    result.messages.push_back(json{
        {"type", "inputImage"},
        {"name", path_to_utf8(source.filename())},
        {"path", path_to_utf8(source)},
        {"url", image_data_url(source)},
    });
    return result;
}

ScenarioBuilderOperationResult ScenarioBuilderApplication::pick_shared_definitions() {
    const std::filesystem::path initial_directory = workspace_.is_open()
        ? workspace_.root()
        : (session_.path.empty() ? std::filesystem::path{} : session_.path.parent_path());
    const auto selected = platform_.pick_shared_definitions(initial_directory);
    if (selected.empty()) {
        ScenarioBuilderOperationResult result;
        result.messages.push_back(json{{"type", "cancelled"}});
        return result;
    }
    ScenarioBuilderOperationResult result;
    try {
        EditorSession next = session_;
        set_shared_definitions(next, selected);
        json candidate_state = state_for(next, workspace_, true);
        session_ = std::move(next);
        result.title = window_title();
        result.messages.push_back(std::move(candidate_state));
    } catch (const std::exception& error) {
        result.messages.push_back(error_message(error.what()));
    }
    return result;
}

ScenarioBuilderOperationResult ScenarioBuilderApplication::clear_shared_definitions() {
    if (!session_.document.shared_definitions) {
        ScenarioBuilderOperationResult result;
        result.messages.push_back(json{{"type", "cancelled"}});
        return result;
    }
    ScenarioBuilderOperationResult result;
    try {
        EditorSession next = session_;
        scenario_editor::clear_shared_definitions(next);
        json candidate_state = state_for(next, workspace_, true);
        session_ = std::move(next);
        result.title = window_title();
        result.messages.push_back(std::move(candidate_state));
    } catch (const std::exception& error) {
        result.messages.push_back(error_message(error.what()));
    }
    return result;
}

ScenarioBuilderOperationResult ScenarioBuilderApplication::load_reference_image(
    std::string_view reference
) {
    if (!workspace_.is_open()) {
        throw std::runtime_error("open a workspace before previewing an image");
    }
    if (reference.empty()) {
        throw std::runtime_error("reference image is empty");
    }
    const std::string asset_reference{reference};
    const auto path = workspace_.resolve_asset_reference(asset_reference);
    ScenarioBuilderOperationResult result;
    result.messages.push_back(json{
        {"type", "referenceImage"},
        {"reference", asset_reference},
        {"url", image_data_url(path)},
    });
    return result;
}

ScenarioBuilderOperationResult ScenarioBuilderApplication::save(bool force_picker) {
    ScenarioBuilderOperationResult result;
    scenario_editor::ScenarioWorkspace candidate_workspace = workspace_;
    EditorSession candidate_session = session_;
    std::filesystem::path path = session_.path;
    if (!candidate_workspace.is_open()) {
        if (force_picker || path.empty()) {
            path = platform_.pick_save_scenario(path, {});
        }
        if (path.empty()) {
            result.proceed = false;
            return result;
        }
        candidate_workspace.open(path.parent_path());
        candidate_session.workspace_root = candidate_workspace.root();
    } else {
        if (force_picker || path.empty()) {
            path = platform_.pick_save_scenario(path, candidate_workspace.root());
        }
        if (path.empty()) {
            result.proceed = false;
            return result;
        }
        candidate_workspace.validate_scenario_destination(path);
        candidate_session.workspace_root = candidate_workspace.root();
    }
    save_editor_session(candidate_session, path);
    workspace_ = std::move(candidate_workspace);
    session_ = std::move(candidate_session);
    result.title = window_title();
    append_state_or_error(result, true);
    return result;
}

json ScenarioBuilderApplication::state(bool tolerate_listing_errors) const {
    return state_for(session_, workspace_, tolerate_listing_errors);
}

std::string ScenarioBuilderApplication::window_title() const {
    const std::string name = session_.path.empty()
        ? std::string{"Untitled"}
        : path_to_utf8(session_.path.filename());
    return "Scenario Builder - " + name + (session_.dirty ? " *" : "");
}

json ScenarioBuilderApplication::state_for(
    const EditorSession& session,
    const scenario_editor::ScenarioWorkspace& workspace,
    bool tolerate_listing_errors
) const {
    json state = editor_state_json(session);
    state["type"] = "state";
    if (workspace.is_open()) {
        std::string warning;
        state["workspace"] = workspace_json(workspace, tolerate_listing_errors, warning);
        if (!warning.empty()) {
            state["warning"] = warning;
        }
    } else {
        state["workspace"] = json(nullptr);
    }
    return state;
}

json ScenarioBuilderApplication::workspace_json(
    const scenario_editor::ScenarioWorkspace& workspace,
    bool tolerate_listing_errors,
    std::string& warning
) const {
    json result{
        {"root", path_to_utf8(workspace.root())},
        {"assets", json::array()},
        {"scenarios", json::array()},
    };
    try {
        result["assets"] = workspace.list_assets();
    } catch (const std::exception& error) {
        if (!tolerate_listing_errors) {
            throw;
        }
        warning = error.what();
    }
    try {
        for (const auto& scenario : workspace.list_scenarios()) {
            result["scenarios"].push_back(path_to_utf8(scenario));
        }
    } catch (const std::exception& error) {
        if (!tolerate_listing_errors) {
            throw;
        }
        if (warning.empty()) {
            warning = error.what();
        }
    }
    return result;
}

void ScenarioBuilderApplication::append_state_or_error(
    ScenarioBuilderOperationResult& result,
    bool tolerate_listing_errors
) {
    try {
        result.messages.push_back(state_for(session_, workspace_, tolerate_listing_errors));
    } catch (const std::exception& error) {
        result.messages.push_back(error_message(error.what(), true));
    }
}

}  // namespace divergencesplitter::scenario_builder

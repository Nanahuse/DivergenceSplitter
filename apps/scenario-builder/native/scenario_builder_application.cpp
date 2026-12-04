#include "scenario_builder_application.hpp"

#include <exception>
#include <stdexcept>
#include <utility>

#include "image_data_url.hpp"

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

json error_message(const std::string& message) {
    return json{{"type", "error"}, {"message", message}};
}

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
    json state = state_for(next);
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
    session_ = new_editor_session(
        workspace_.is_open() ? workspace_.root() : std::filesystem::path{}
    );
    result.title = window_title();
    append_state_or_error(result);
    return result;
}

ScenarioBuilderOperationResult ScenarioBuilderApplication::open_workspace() {
    ScenarioBuilderOperationResult result = confirm_discard_changes();
    if (!result.proceed) {
        return result;
    }
    try {
        const auto directory = platform_.pick_workspace();
        if (directory.empty()) {
            return result;
        }
        workspace_.open(directory);
        session_ = new_editor_session(workspace_.root());
        result.title = window_title();
        append_state_or_error(result);
    } catch (const std::exception& error) {
        result.messages.push_back(error_message(error.what()));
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
        session_ = open_editor_session(path, workspace_.root());
        result.title = window_title();
        append_state_or_error(result);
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
        if (!workspace_.is_open()) {
            workspace_.open(path.parent_path());
        } else {
            workspace_.validate_scenario_destination(path);
        }
        session_ = open_editor_session(path, workspace_.root());
        result.title = window_title();
        append_state_or_error(result);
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
        return {};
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
    std::filesystem::path path = session_.path;
    if (!workspace_.is_open()) {
        if (force_picker || path.empty()) {
            path = platform_.pick_save_scenario(path, {});
        }
        if (path.empty()) {
            result.proceed = false;
            return result;
        }
        workspace_.open(path.parent_path());
        session_.workspace_root = workspace_.root();
    } else {
        if (force_picker || path.empty()) {
            path = platform_.pick_save_scenario(path, workspace_.root());
        }
        if (path.empty()) {
            result.proceed = false;
            return result;
        }
        workspace_.validate_scenario_destination(path);
        session_.workspace_root = workspace_.root();
    }
    save_editor_session(session_, path);
    result.title = window_title();
    append_state_or_error(result);
    return result;
}

json ScenarioBuilderApplication::state() const {
    return state_for(session_);
}

std::string ScenarioBuilderApplication::window_title() const {
    const std::string name = session_.path.empty()
        ? std::string{"Untitled"}
        : path_to_utf8(session_.path.filename());
    return "Scenario Builder - " + name + (session_.dirty ? " *" : "");
}

json ScenarioBuilderApplication::state_for(const EditorSession& session) const {
    json state = editor_state_json(session);
    state["type"] = "state";
    state["workspace"] = workspace_.is_open() ? workspace_json() : json(nullptr);
    return state;
}

json ScenarioBuilderApplication::workspace_json() const {
    json result{
        {"root", path_to_utf8(workspace_.root())},
        {"assets", workspace_.list_assets()},
        {"scenarios", json::array()},
    };
    for (const auto& scenario : workspace_.list_scenarios()) {
        result["scenarios"].push_back(path_to_utf8(scenario));
    }
    return result;
}

void ScenarioBuilderApplication::append_state_or_error(
    ScenarioBuilderOperationResult& result
) {
    try {
        result.messages.push_back(state());
    } catch (const std::exception& error) {
        result.messages.push_back(error_message(error.what()));
    }
}

}  // namespace divergencesplitter::scenario_builder

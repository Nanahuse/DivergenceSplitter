#include "divergencesplitter/scenario/editor/document.hpp"

#include "commands/command_handlers.hpp"
#include "editor_detail.hpp"

#include <string>
#include <unordered_map>

namespace divergencesplitter::scenario_editor {
namespace {

using commands::CommandHandler;

const std::unordered_map<std::string, CommandHandler>& command_registry() {
    static const std::unordered_map<std::string, CommandHandler> registry{
        {"set_value", commands::settings::handle_set_value},
        {"set_setting", commands::settings::handle_set_setting},
        {"set_condition_type", commands::settings::handle_set_condition_type},
        {"set_detector_type", commands::settings::handle_set_detector_type},
        {"remove_setting", commands::settings::handle_remove_setting},
        {"add_condition", commands::rules::handle_add_condition},
        {"insert_condition", commands::rules::handle_add_condition},
        {"remove_condition", commands::rules::handle_remove_condition},
        {"move_condition", commands::rules::handle_move_condition},
        {"set_optional_condition", commands::rules::handle_set_optional_condition},
        {"remove_split", commands::rules::handle_remove_split},
        {"move_split", commands::rules::handle_move_split},
        {"set_split_manual", commands::rules::handle_set_split_manual},
        {"add_rule", commands::rules::handle_add_rule},
        {"remove_rule", commands::rules::handle_remove_rule},
        {"move_rule", commands::rules::handle_move_rule},
        {"set_action", commands::rules::handle_set_action},
        {"extract_condition_definition", commands::definitions::handle_extract_condition_definition},
        {"use_condition", commands::definitions::handle_use_condition},
        {"use_detector", commands::definitions::handle_use_detector},
        {"inline_condition", commands::definitions::handle_inline_condition},
        {"inline_detector", commands::definitions::handle_inline_detector},
        {"set_usage_setting", commands::parameters::handle_set_usage_setting},
        {"reset_usage_setting", commands::parameters::handle_reset_usage_setting},
        {
            "set_detector_usage_setting",
            commands::parameters::handle_set_detector_usage_setting,
        },
        {
            "reset_detector_usage_setting",
            commands::parameters::handle_reset_detector_usage_setting,
        },
        {"expose_parameter", commands::parameters::handle_expose_parameter},
        {"unexpose_parameter", commands::parameters::handle_unexpose_parameter},
        {"set_definition_setting", commands::parameters::handle_set_definition_setting},
        {
            "remove_definition_setting",
            commands::parameters::handle_remove_definition_setting,
        },
        {
            "create_condition_definition",
            commands::definitions::handle_create_condition_definition,
        },
        {
            "create_detector_definition",
            commands::definitions::handle_create_detector_definition,
        },
        {
            "rename_condition_definition",
            commands::definitions::handle_rename_condition_definition,
        },
        {
            "rename_detector_definition",
            commands::definitions::handle_rename_detector_definition,
        },
        {
            "delete_condition_definition",
            commands::definitions::handle_delete_condition_definition,
        },
        {
            "delete_detector_definition",
            commands::definitions::handle_delete_detector_definition,
        },
    };
    return registry;
}

}  // namespace

void detail::mutate_document(
    ScenarioDocument& document,
    const nlohmann::json& command,
    std::optional<std::uint64_t> allocated_split_id
) {
    const std::string type = command.at("type").get<std::string>();
    if (type == "add_split") {
        commands::rules::handle_add_split(
            document,
            command,
            allocated_split_id
        );
        return;
    }
    const auto& registry = command_registry();
    const auto handler = registry.find(type);
    if (handler == registry.end()) {
        throw ScenarioEditorError("unknown editor command: " + type);
    }
    handler->second(document, command);
}

}  // namespace divergencesplitter::scenario_editor

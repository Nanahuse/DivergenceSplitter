#pragma once

#include "editor_detail.hpp"

#include <nlohmann/json.hpp>

namespace divergencesplitter::scenario_editor::commands {

using CommandHandler = void (*)(ScenarioDocument&, const nlohmann::json&);

namespace settings {

void handle_set_value(ScenarioDocument& document, const nlohmann::json& command);
void handle_set_setting(ScenarioDocument& document, const nlohmann::json& command);
void handle_set_condition_type(ScenarioDocument& document, const nlohmann::json& command);
void handle_set_detector_type(ScenarioDocument& document, const nlohmann::json& command);
void handle_remove_setting(ScenarioDocument& document, const nlohmann::json& command);

}  // namespace settings

namespace rules {

void handle_add_condition(ScenarioDocument& document, const nlohmann::json& command);
void handle_remove_condition(ScenarioDocument& document, const nlohmann::json& command);
void handle_move_condition(ScenarioDocument& document, const nlohmann::json& command);
void handle_set_optional_condition(ScenarioDocument& document, const nlohmann::json& command);
void handle_add_split(
    ScenarioDocument& document,
    const nlohmann::json& command,
    std::optional<std::uint64_t> allocated_split_id
);
void handle_remove_split(ScenarioDocument& document, const nlohmann::json& command);
void handle_move_split(ScenarioDocument& document, const nlohmann::json& command);
void handle_set_split_manual(ScenarioDocument& document, const nlohmann::json& command);
void handle_add_rule(ScenarioDocument& document, const nlohmann::json& command);
void handle_remove_rule(ScenarioDocument& document, const nlohmann::json& command);
void handle_move_rule(ScenarioDocument& document, const nlohmann::json& command);
void handle_set_action(ScenarioDocument& document, const nlohmann::json& command);

}  // namespace rules

namespace definitions {

void handle_extract_condition_definition(
    ScenarioDocument& document,
    const nlohmann::json& command
);
void handle_use_condition(ScenarioDocument& document, const nlohmann::json& command);
void handle_use_detector(ScenarioDocument& document, const nlohmann::json& command);
void handle_inline_condition(ScenarioDocument& document, const nlohmann::json& command);
void handle_inline_detector(ScenarioDocument& document, const nlohmann::json& command);
void handle_create_condition_definition(
    ScenarioDocument& document,
    const nlohmann::json& command
);
void handle_create_detector_definition(
    ScenarioDocument& document,
    const nlohmann::json& command
);
void handle_rename_condition_definition(
    ScenarioDocument& document,
    const nlohmann::json& command
);
void handle_rename_detector_definition(
    ScenarioDocument& document,
    const nlohmann::json& command
);
void handle_delete_condition_definition(
    ScenarioDocument& document,
    const nlohmann::json& command
);
void handle_delete_detector_definition(
    ScenarioDocument& document,
    const nlohmann::json& command
);

}  // namespace definitions

namespace parameters {

void handle_set_usage_setting(ScenarioDocument& document, const nlohmann::json& command);
void handle_reset_usage_setting(ScenarioDocument& document, const nlohmann::json& command);
void handle_set_detector_usage_setting(
    ScenarioDocument& document,
    const nlohmann::json& command
);
void handle_reset_detector_usage_setting(
    ScenarioDocument& document,
    const nlohmann::json& command
);
void handle_expose_parameter(ScenarioDocument& document, const nlohmann::json& command);
void handle_unexpose_parameter(ScenarioDocument& document, const nlohmann::json& command);
void handle_set_definition_setting(ScenarioDocument& document, const nlohmann::json& command);
void handle_remove_definition_setting(
    ScenarioDocument& document,
    const nlohmann::json& command
);

}  // namespace parameters

}  // namespace divergencesplitter::scenario_editor::commands

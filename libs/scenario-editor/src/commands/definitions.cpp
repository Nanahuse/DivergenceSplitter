#include "command_handlers.hpp"

#include "command_helpers.hpp"

#include <string>
#include <utility>

namespace divergencesplitter::scenario_editor::commands::definitions {
namespace {

void use_definition(
    ScenarioDocument& document,
    const nlohmann::json& command,
    DefinitionKind kind
) {
    Value* target = resolve_path(document, parse_path(command));
    const std::string name = command.at("name").get<std::string>();
    (void)require_definition(document, kind, name);

    Value replacement = Value::make_mapping();
    replacement.set("use", Value::make_scalar(name));
    if (target->is_mapping()) {
        const auto* old_use = target->find("use");
        const auto* old_with = target->find("with");
        if (old_use != nullptr && old_use->is_scalar() && old_use->scalar == name
            && old_with != nullptr) {
            replacement.set("with", *old_with);
        }
    }
    *target = std::move(replacement);
}

}  // namespace

void handle_extract_condition_definition(
    ScenarioDocument& document,
    const nlohmann::json& command
) {
    const Path path = parse_path(command);
    const std::string name = command.at("name").get<std::string>();
    if (name.empty()) {
        throw ScenarioEditorError("condition definition names must not be empty");
    }
    if (find_condition_definition(document, name) != nullptr) {
        throw ScenarioEditorError("condition definition already exists: " + name);
    }
    if (path.size() == 3 && !path[0].is_index && path[0].key == "definitions"
        && !path[1].is_index && path[1].key == "conditions") {
        throw ScenarioEditorError("a condition definition itself cannot be extracted");
    }
    Value* target = resolve_path(document, path);
    if (detail::is_usage_value(*target)) {
        throw ScenarioEditorError("shared definition usages cannot be extracted");
    }
    if (!target->is_mapping() || target->find("type") == nullptr) {
        throw ScenarioEditorError("only inline conditions can be extracted");
    }
    if (contains_parameter_reference(*target)) {
        throw ScenarioEditorError(
            "conditions that reference parent parameters cannot be extracted"
        );
    }

    Value condition = *target;
    *target = Value::make_mapping({{"use", Value::make_scalar(name)}});
    document.definitions.conditions.push_back(
        scenario::v2::SharedCondition{name, {}, std::move(condition)}
    );
}

void handle_use_condition(ScenarioDocument& document, const nlohmann::json& command) {
    use_definition(document, command, DefinitionKind::condition);
}

void handle_use_detector(ScenarioDocument& document, const nlohmann::json& command) {
    use_definition(document, command, DefinitionKind::detector);
}

void handle_inline_condition(ScenarioDocument& document, const nlohmann::json& command) {
    Value* target = resolve_path(document, parse_path(command));
    if (!detail::is_usage_value(*target)) {
        return;
    }
    Value inlined = instantiate_condition_once(document, *target);
    *target = std::move(inlined);
}

void handle_inline_detector(ScenarioDocument& document, const nlohmann::json& command) {
    Value* target = resolve_path(document, parse_path(command));
    if (!detail::is_usage_value(*target)) {
        return;
    }
    *target = resolved_detector(document, *target);
}

void handle_create_condition_definition(
    ScenarioDocument& document,
    const nlohmann::json& command
) {
    create_definition(document, DefinitionKind::condition, command);
}

void handle_create_detector_definition(
    ScenarioDocument& document,
    const nlohmann::json& command
) {
    create_definition(document, DefinitionKind::detector, command);
}

void handle_rename_condition_definition(
    ScenarioDocument& document,
    const nlohmann::json& command
) {
    rename_definition(document, DefinitionKind::condition, command);
}

void handle_rename_detector_definition(
    ScenarioDocument& document,
    const nlohmann::json& command
) {
    rename_definition(document, DefinitionKind::detector, command);
}

void handle_delete_condition_definition(
    ScenarioDocument& document,
    const nlohmann::json& command
) {
    delete_definition(document, DefinitionKind::condition, command);
}

void handle_delete_detector_definition(
    ScenarioDocument& document,
    const nlohmann::json& command
) {
    delete_definition(document, DefinitionKind::detector, command);
}

}  // namespace divergencesplitter::scenario_editor::commands::definitions

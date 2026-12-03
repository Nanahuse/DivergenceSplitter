#include "command_handlers.hpp"

#include "command_helpers.hpp"

#include <string>
#include <utility>
#include <vector>

namespace divergencesplitter::scenario_editor::commands::settings {
namespace {

const std::vector<FieldSchema>& condition_fields_or_throw(const std::string& type) {
    const auto found = editor_schema().condition_fields.find(type);
    if (found == editor_schema().condition_fields.end()) {
        throw ScenarioEditorError("unsupported condition type: " + type);
    }
    return found->second;
}

const std::vector<FieldSchema>& detector_fields_or_throw(const std::string& type) {
    const auto found = editor_schema().detector_fields.find(type);
    if (found == editor_schema().detector_fields.end()) {
        throw ScenarioEditorError("unsupported detector type: " + type);
    }
    return found->second;
}

Value build_typed_mapping(
    const std::string& type,
    const std::vector<FieldSchema>& fields,
    const Value* old_value
) {
    Value result = Value::make_mapping();
    result.set("type", Value::make_scalar(type));
    for (const auto& field : fields) {
        const auto* previous = old_value != nullptr && old_value->is_mapping()
            ? old_value->find(field.name)
            : nullptr;
        if (previous != nullptr) {
            result.set(field.name, *previous);
        } else if (field.required) {
            result.set(field.name, field.default_value);
        }
    }
    return result;
}

}  // namespace

void handle_set_value(ScenarioDocument& document, const nlohmann::json& command) {
    const Path edit_path = parse_path(command);
    Value value = value_from_json(command.at("value"));
    try {
        *resolve_path(document, edit_path) = std::move(value);
        return;
    } catch (const ScenarioEditorError&) {
        if (edit_path.back().is_index || edit_path.size() < 2) {
            throw;
        }
        Path parent_path = edit_path;
        parent_path.pop_back();
        Value* parent = resolve_path(document, parent_path);
        if (!parent->is_mapping()) {
            throw ScenarioEditorError("set_value parent must be a mapping");
        }
        parent->set(edit_path.back().key, std::move(value));
    }
}

void handle_set_setting(ScenarioDocument& document, const nlohmann::json& command) {
    Value* target = resolve_path(document, parse_path(command));
    if (!target->is_mapping()) {
        throw ScenarioEditorError("set_setting target must be a mapping");
    }
    const std::string key = command.at("key").get<std::string>();
    if (key == "use" || key == "with") {
        throw ScenarioEditorError("use use_condition/use_detector to change shared references");
    }
    target->set(key, value_from_json(command.at("value")));
}

void handle_set_condition_type(ScenarioDocument& document, const nlohmann::json& command) {
    Value* target = resolve_inline_container(document, parse_path(command));
    if (!target->is_mapping()) {
        throw ScenarioEditorError("condition type can only be changed on a condition mapping");
    }
    const std::string next_type = command.at("value").get<std::string>();
    const auto& fields = condition_fields_or_throw(next_type);
    *target = build_typed_mapping(next_type, fields, target);
}

void handle_set_detector_type(ScenarioDocument& document, const nlohmann::json& command) {
    Value* target = resolve_inline_container(document, parse_path(command));
    if (!target->is_mapping() || target->find("type") == nullptr) {
        throw ScenarioEditorError("detector type can only be changed on a detector mapping");
    }
    const std::string next_type = command.at("value").get<std::string>();
    const auto& fields = detector_fields_or_throw(next_type);
    *target = build_typed_mapping(next_type, fields, target);
}

void handle_remove_setting(ScenarioDocument& document, const nlohmann::json& command) {
    Value* target = resolve_path(document, parse_path(command));
    if (!target->is_mapping()) {
        throw ScenarioEditorError("remove_setting target must be a mapping");
    }
    const std::string key = command.at("key").get<std::string>();
    if (key == "use" || key == "with") {
        throw ScenarioEditorError("shared definition references cannot be removed directly");
    }
    target->erase(key);
}

}  // namespace divergencesplitter::scenario_editor::commands::settings

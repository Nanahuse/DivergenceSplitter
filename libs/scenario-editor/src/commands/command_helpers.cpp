#include "command_helpers.hpp"

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>

namespace divergencesplitter::scenario_editor::commands {
namespace {

using detail::definition_kind_name;
using detail::is_usage_value;
using detail::traverse;

const PathToken& require_key(const Path& path, std::size_t index, std::string_view command) {
    if (index >= path.size() || path[index].is_index) {
        throw ScenarioEditorError(std::string(command) + " path is incomplete");
    }
    return path[index];
}

const PathToken& require_index(const Path& path, std::size_t index, std::string_view command) {
    if (index >= path.size() || !path[index].is_index) {
        throw ScenarioEditorError(std::string(command) + " path requires an index");
    }
    return path[index];
}

Path parse_path_field(const nlohmann::json& command, std::string_view field) {
    const auto found = command.find(field);
    if (found == command.end() || !found->is_array()) {
        throw ScenarioEditorError(std::string(field) + " must be an array");
    }
    Path path;
    for (const auto& token : *found) {
        if (token.is_number_integer() && token.get<std::int64_t>() >= 0) {
            path.push_back(PathToken{
                true,
                static_cast<std::size_t>(token.get<std::int64_t>()),
                {},
            });
        } else if (token.is_string()) {
            path.push_back(PathToken{false, 0, token.get<std::string>()});
        } else {
            throw ScenarioEditorError(
                std::string(field) + " entries must be strings or indexes"
            );
        }
    }
    if (path.empty()) {
        throw ScenarioEditorError(std::string(field) + " must not be empty");
    }
    return path;
}

scenario::v2::ParameterDefinition* find_parameter_in(
    std::vector<scenario::v2::ParameterDefinition>& parameters,
    std::string_view name
) {
    const auto found = std::find_if(
        parameters.begin(),
        parameters.end(),
        [&](const auto& parameter) { return parameter.name == name; }
    );
    return found == parameters.end() ? nullptr : &*found;
}

void visit_condition_usages(Value& value, const std::function<void(Value&)>& visit) {
    if (is_usage_value(value)) {
        visit(value);
        return;
    }
    if (value.is_sequence()) {
        for (auto& item : value.sequence) {
            visit_condition_usages(item, visit);
        }
        return;
    }
    if (!value.is_mapping()) {
        return;
    }
    for (const auto key : {"condition", "reset_condition"}) {
        if (auto* child = value.find(key); child != nullptr) {
            visit_condition_usages(*child, visit);
        }
    }
    if (auto* conditions = value.find("conditions"); conditions != nullptr) {
        visit_condition_usages(*conditions, visit);
    }
}

void visit_scenario_conditions(
    ScenarioDocument& document,
    const std::function<void(Value&)>& visit
) {
    if (document.start_condition) {
        visit_condition_usages(document.start_condition->value, visit);
    }
    if (document.reset_condition) {
        visit_condition_usages(document.reset_condition->value, visit);
    }
    if (document.incomplete_condition) {
        visit_condition_usages(document.incomplete_condition->value, visit);
    }
    for (auto& split : document.splits) {
        if (!split) {
            continue;
        }
        for (auto& rule : split->rules) {
            if (rule.sequence) {
                for (auto& step : rule.sequence_rules) {
                    visit_condition_usages(step.condition.value, visit);
                }
            } else {
                visit_condition_usages(rule.rule.condition.value, visit);
            }
        }
    }
}

void visit_all_conditions(
    ScenarioDocument& document,
    const std::function<void(Value&)>& visit
) {
    for (auto& definition : document.definitions.conditions) {
        visit_condition_usages(definition.condition, visit);
    }
    visit_scenario_conditions(document, visit);
}

void visit_detector_usages(Value& condition, const std::function<void(Value&)>& visit) {
    if (condition.is_sequence()) {
        for (auto& item : condition.sequence) {
            visit_detector_usages(item, visit);
        }
        return;
    }
    if (!condition.is_mapping() || is_usage_value(condition)) {
        return;
    }
    if (auto* detector = condition.find("detector"); detector != nullptr) {
        if (is_usage_value(*detector)) {
            visit(*detector);
        }
    }
    for (const auto key : {"condition", "reset_condition"}) {
        if (auto* child = condition.find(key); child != nullptr) {
            visit_detector_usages(*child, visit);
        }
    }
    if (auto* conditions = condition.find("conditions"); conditions != nullptr) {
        visit_detector_usages(*conditions, visit);
    }
}

void visit_all_detector_usages(
    ScenarioDocument& document,
    const std::function<void(Value&)>& visit
) {
    for (auto& definition : document.definitions.conditions) {
        visit_detector_usages(definition.condition, visit);
    }
    for (auto& definition : document.definitions.detectors) {
        if (is_usage_value(definition.detector)) {
            visit(definition.detector);
        }
    }
    if (document.start_condition) {
        visit_detector_usages(document.start_condition->value, visit);
    }
    if (document.reset_condition) {
        visit_detector_usages(document.reset_condition->value, visit);
    }
    if (document.incomplete_condition) {
        visit_detector_usages(document.incomplete_condition->value, visit);
    }
    for (auto& split : document.splits) {
        if (!split) {
            continue;
        }
        for (auto& rule : split->rules) {
            if (rule.sequence) {
                for (auto& step : rule.sequence_rules) {
                    visit_detector_usages(step.condition.value, visit);
                }
            } else {
                visit_detector_usages(rule.rule.condition.value, visit);
            }
        }
    }
}

void substitute_with_values(
    Value& value,
    const std::map<std::string, Value>& bindings
) {
    if (value.is_parameter_reference()) {
        const auto found = bindings.find(value.scalar);
        if (found == bindings.end()) {
            throw ScenarioEditorError("parameter definition was not found: " + value.scalar);
        }
        value = found->second;
        return;
    }
    for (auto& item : value.sequence) {
        substitute_with_values(item, bindings);
    }
    for (auto& [key, item] : value.mapping) {
        (void)key;
        substitute_with_values(item, bindings);
    }
}

void substitute_condition_parameters(
    Value& value,
    const std::map<std::string, Value>& bindings
) {
    if (value.is_parameter_reference()) {
        const auto found = bindings.find(value.scalar);
        if (found == bindings.end()) {
            throw ScenarioEditorError("parameter definition was not found: " + value.scalar);
        }
        value = found->second;
        return;
    }
    if (value.is_sequence()) {
        for (auto& item : value.sequence) {
            substitute_condition_parameters(item, bindings);
        }
        return;
    }
    if (!value.is_mapping()) {
        return;
    }
    auto& mapping = value.mapping;
    for (auto item = mapping.begin(); item != mapping.end();) {
        if (item->first == "with") {
            substitute_with_values(item->second, bindings);
            ++item;
            continue;
        }
        if (item->second.is_parameter_reference()) {
            const auto found = bindings.find(item->second.scalar);
            if (found == bindings.end()) {
                throw ScenarioEditorError(
                    "parameter definition was not found: " + item->second.scalar
                );
            }
            if (found->second.is_null()) {
                item = mapping.erase(item);
                continue;
            }
            item->second = found->second;
            ++item;
            continue;
        }
        substitute_condition_parameters(item->second, bindings);
        ++item;
    }
}

}  // namespace

Path parse_path(const nlohmann::json& command) {
    return parse_path_field(command, "path");
}

Path setting_path_from_json(const nlohmann::json& command) {
    return parse_path_field(command, "setting_path");
}

Value* resolve_path(ScenarioDocument& document, const Path& path) {
    const auto& first = require_key(path, 0, "edit");
    if (first.key == "definitions") {
        const auto& section = require_key(path, 1, "edit");
        const auto& name = require_key(path, 2, "edit");
        DefinitionKind kind;
        if (section.key == "conditions") {
            kind = DefinitionKind::condition;
        } else if (section.key == "detectors") {
            kind = DefinitionKind::detector;
        } else {
            throw ScenarioEditorError("definitions path must use conditions or detectors");
        }
        DefinitionRef definition = require_definition(document, kind, name.key);
        if (definition.readOnly) {
            throw ScenarioEditorError(
                "referenced shared definitions are read-only: " + definition.name
            );
        }
        if (path.size() == 3) {
            return definition.root;
        }
        if (!path[3].is_index && path[3].key == "parameters") {
            const auto& parameter_name = require_key(path, 4, "edit");
            auto* parameter = find_parameter_in(*definition.parameters, parameter_name.key);
            if (parameter == nullptr) {
                throw ScenarioEditorError(
                    "parameter definition was not found: " + parameter_name.key
                );
            }
            return &parameter->default_value;
        }
        return traverse(definition.root, path, 3);
    }
    if (first.key == "start_condition" || first.key == "reset_condition"
        || first.key == "incomplete_condition") {
        std::optional<ConditionUsage>* slot = nullptr;
        if (first.key == "start_condition") {
            slot = &document.start_condition;
        } else if (first.key == "reset_condition") {
            slot = &document.reset_condition;
        } else {
            slot = &document.incomplete_condition;
        }
        if (!slot->has_value()) {
            throw ScenarioEditorError(first.key + " is not configured");
        }
        ConditionUsage& usage = slot->value();
        return traverse(&usage.value, path, 1);
    }
    if (first.key == "splits") {
        const auto split_index = require_index(path, 1, "splits").index;
        if (split_index >= document.splits.size() || !document.splits[split_index]) {
            throw ScenarioEditorError("split was not found or is manual");
        }
        auto& split = *document.splits[split_index];
        if (require_key(path, 2, "splits").key != "rules") {
            throw ScenarioEditorError("only split rules can be edited");
        }
        const auto rule_index = require_index(path, 3, "splits").index;
        if (rule_index >= split.rules.size()) {
            throw ScenarioEditorError("rule index is out of range");
        }
        auto& rule = split.rules[rule_index];
        const auto& condition_segment = require_key(path, 4, "splits");
        if (rule.sequence) {
            if (condition_segment.key != "sequence") {
                throw ScenarioEditorError("sequence rules must address a condition step");
            }
            const auto step_index = require_index(path, 5, "splits").index;
            if (step_index >= rule.sequence_rules.size()) {
                throw ScenarioEditorError("sequence step is out of range");
            }
            if (require_key(path, 6, "splits").key != "condition") {
                throw ScenarioEditorError("only sequence step conditions can be edited");
            }
            return traverse(&rule.sequence_rules[step_index].condition.value, path, 7);
        }
        if (condition_segment.key != "condition") {
            throw ScenarioEditorError("only rule conditions can be edited");
        }
        return traverse(&rule.rule.condition.value, path, 5);
    }
    throw ScenarioEditorError("unknown edit path root: " + first.key);
}

Value* resolve_inline_container(ScenarioDocument& document, const Path& path) {
    Value* value = resolve_path(document, path);
    if (is_usage_value(*value)) {
        throw ScenarioEditorError("shared definition usages cannot change their structure");
    }
    return value;
}

DefinitionKind definition_kind_from_command(const nlohmann::json& command) {
    const std::string kind = command.at("kind").get<std::string>();
    if (kind == "condition") {
        return DefinitionKind::condition;
    }
    if (kind == "detector") {
        return DefinitionKind::detector;
    }
    throw ScenarioEditorError("kind must be condition or detector");
}

DefinitionRef require_definition(
    ScenarioDocument& document,
    DefinitionKind kind,
    const std::string& name
) {
    if (kind == DefinitionKind::condition) {
        if (auto* definition = find_condition_definition(document, name)) {
            return DefinitionRef{
                kind,
                definition->name,
                &definition->condition,
                &definition->parameters,
                false,
            };
        }
        if (auto* definition = scenario::v2::find_condition(
                document.external_definitions,
                name
            )) {
            return DefinitionRef{
                kind,
                definition->name,
                &definition->condition,
                &definition->parameters,
                true,
            };
        }
        throw ScenarioEditorError("condition definition was not found: " + name);
    }
    if (auto* definition = find_detector_definition(document, name)) {
        return DefinitionRef{
            kind,
            definition->name,
            &definition->detector,
            &definition->parameters,
            false,
        };
    }
    if (auto* definition = scenario::v2::find_detector(
            document.external_definitions,
            name
        )) {
        return DefinitionRef{
            kind,
            definition->name,
            &definition->detector,
            &definition->parameters,
            true,
        };
    }
    throw ScenarioEditorError("detector definition was not found: " + name);
}

void visit_definition_usages(
    ScenarioDocument& document,
    DefinitionKind kind,
    const std::function<void(Value&)>& visit
) {
    if (kind == DefinitionKind::condition) {
        visit_all_conditions(document, visit);
    } else {
        visit_all_detector_usages(document, visit);
    }
}

std::size_t count_definition_uses(
    ScenarioDocument& document,
    DefinitionKind kind,
    std::string_view name
) {
    std::size_t count = 0;
    visit_definition_usages(document, kind, [&](Value& value) {
        const auto* use = value.find("use");
        if (use != nullptr && use->is_scalar() && use->scalar == name) {
            ++count;
        }
    });
    return count;
}

void replace_definition_references(
    ScenarioDocument& document,
    DefinitionKind kind,
    std::string_view from,
    std::string_view to
) {
    visit_definition_usages(document, kind, [&](Value& value) {
        auto* use = value.find("use");
        if (use != nullptr && use->is_scalar() && use->scalar == from) {
            use->scalar = to;
        }
    });
}

Value instantiate_condition_once(ScenarioDocument& document, const Value& usage) {
    const auto* use = usage.find("use");
    if (use == nullptr || !use->is_scalar()) {
        throw ScenarioEditorError("shared condition use is missing a name");
    }
    auto* definition = find_condition_definition(document, use->scalar);
    if (definition == nullptr) {
        definition = scenario::v2::find_condition(
            document.external_definitions,
            use->scalar
        );
    }
    if (definition == nullptr) {
        if (find_detector_definition(document, use->scalar) != nullptr
            || scenario::v2::find_detector(document.external_definitions, use->scalar)
                != nullptr) {
            throw ScenarioEditorError(
                "condition use refers to a detector definition: " + use->scalar
            );
        }
        throw ScenarioEditorError("condition definition was not found: " + use->scalar);
    }

    std::map<std::string, Value> bindings;
    for (const auto& parameter : definition->parameters) {
        bindings[parameter.name] = parameter.default_value;
    }
    if (const auto* with = usage.find("with"); with != nullptr) {
        if (!with->is_mapping()) {
            throw ScenarioEditorError("usage.with must be a mapping");
        }
        for (const auto& [name, value] : with->mapping) {
            if (!bindings.contains(name)) {
                throw ScenarioEditorError(
                    "usage.with contains an unknown parameter: " + name
                );
            }
            bindings[name] = value;
        }
    }

    Value result = definition->condition;
    substitute_condition_parameters(result, bindings);
    return result;
}

bool contains_parameter_reference(const Value& value) {
    if (value.is_parameter_reference()) {
        return true;
    }
    for (const auto& item : value.sequence) {
        if (contains_parameter_reference(item)) {
            return true;
        }
    }
    for (const auto& [key, item] : value.mapping) {
        (void)key;
        if (contains_parameter_reference(item)) {
            return true;
        }
    }
    return false;
}

void create_definition(
    ScenarioDocument& document,
    DefinitionKind kind,
    const nlohmann::json& command
) {
    const std::string name = command.at("name").get<std::string>();
    const std::string prefix = std::string(definition_kind_name(kind)) + " definition";
    if (name.empty()) {
        throw ScenarioEditorError(prefix + " names must not be empty");
    }
    const bool exists = kind == DefinitionKind::condition
        ? find_effective_condition(document, name) != nullptr
        : find_effective_detector(document, name) != nullptr;
    if (exists) {
        throw ScenarioEditorError(prefix + " already exists: " + name);
    }
    Value value = command.contains("value")
        ? value_from_json(command.at("value"))
        : kind == DefinitionKind::condition
            ? Value::make_mapping({
                {"type", Value::make_scalar("elapsed")},
                {"duration", Value::make_scalar("1s")},
            })
            : Value::make_mapping({{"type", Value::make_scalar("mean_brightness")}});
    if (!value.is_mapping()) {
        throw ScenarioEditorError(prefix + " must be a mapping");
    }
    if (kind == DefinitionKind::condition) {
        document.definitions.conditions.push_back(
            scenario::v2::SharedCondition{name, {}, std::move(value)}
        );
    } else {
        document.definitions.detectors.push_back(
            scenario::v2::SharedDetector{name, {}, std::move(value)}
        );
    }
}

void rename_definition(
    ScenarioDocument& document,
    DefinitionKind kind,
    const nlohmann::json& command
) {
    const std::string from = command.at("from").get<std::string>();
    const std::string to = command.at("to").get<std::string>();
    const std::string prefix = std::string(definition_kind_name(kind)) + " definition";
    if (to.empty()) {
        throw ScenarioEditorError(prefix + " names must not be empty");
    }
    if (kind == DefinitionKind::condition) {
        auto* definition = find_condition_definition(document, from);
        if (definition == nullptr) {
            if (scenario::v2::find_condition(document.external_definitions, from)
                != nullptr) {
                throw ScenarioEditorError(
                    prefix + " is read-only because it comes from referenced "
                    "shared definitions: " + from
                );
            }
            throw ScenarioEditorError(prefix + " was not found: " + from);
        }
        if (find_effective_condition(document, to) != nullptr) {
            throw ScenarioEditorError(prefix + " already exists: " + to);
        }
        definition->name = to;
    } else {
        auto* definition = find_detector_definition(document, from);
        if (definition == nullptr) {
            if (scenario::v2::find_detector(document.external_definitions, from)
                != nullptr) {
                throw ScenarioEditorError(
                    prefix + " is read-only because it comes from referenced "
                    "shared definitions: " + from
                );
            }
            throw ScenarioEditorError(prefix + " was not found: " + from);
        }
        if (find_effective_detector(document, to) != nullptr) {
            throw ScenarioEditorError(prefix + " already exists: " + to);
        }
        definition->name = to;
    }
    replace_definition_references(document, kind, from, to);
}

void delete_definition(
    ScenarioDocument& document,
    DefinitionKind kind,
    const nlohmann::json& command
) {
    const std::string name = command.at("name").get<std::string>();
    const std::string prefix = std::string(definition_kind_name(kind)) + " definition";
    const bool local_exists = kind == DefinitionKind::condition
        ? find_condition_definition(document, name) != nullptr
        : find_detector_definition(document, name) != nullptr;
    if (!local_exists) {
        const bool external_exists = kind == DefinitionKind::condition
            ? scenario::v2::find_condition(document.external_definitions, name) != nullptr
            : scenario::v2::find_detector(document.external_definitions, name) != nullptr;
        if (external_exists) {
            throw ScenarioEditorError(
                prefix + " is read-only because it comes from referenced "
                "shared definitions: " + name
            );
        }
    }
    if (count_definition_uses(document, kind, name) != 0) {
        throw ScenarioEditorError(prefix + " is still in use: " + name);
    }
    if (kind == DefinitionKind::condition) {
        auto& definitions = document.definitions.conditions;
        const auto found = std::find_if(
            definitions.begin(),
            definitions.end(),
            [&](const auto& definition) { return definition.name == name; }
        );
        if (found == definitions.end()) {
            throw ScenarioEditorError(prefix + " was not found: " + name);
        }
        definitions.erase(found);
        return;
    }
    auto& definitions = document.definitions.detectors;
    const auto found = std::find_if(
        definitions.begin(),
        definitions.end(),
        [&](const auto& definition) { return definition.name == name; }
    );
    if (found == definitions.end()) {
        throw ScenarioEditorError(prefix + " was not found: " + name);
    }
    definitions.erase(found);
}

}  // namespace divergencesplitter::scenario_editor::commands

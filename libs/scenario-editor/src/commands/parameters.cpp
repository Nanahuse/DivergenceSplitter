#include "command_handlers.hpp"

#include "command_helpers.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace divergencesplitter::scenario_editor::commands::parameters {
namespace {

using detail::definition_kind_name;
using detail::expected_kind_for_key;
using detail::find_use_definition;
using detail::is_usage_value;
using detail::value_at_path;

void require_mutable_definition(const DefinitionRef& definition) {
    if (definition.readOnly) {
        throw ScenarioEditorError(
            "referenced shared definitions are read-only: " + definition.name
        );
    }
}

scenario::v2::ParameterDefinition* find_mutable_parameter(
    DefinitionRef definition,
    std::string_view name
) {
    const auto found = std::find_if(
        definition.parameters->begin(),
        definition.parameters->end(),
        [&](const auto& parameter) { return parameter.name == name; }
    );
    return found == definition.parameters->end() ? nullptr : &*found;
}

const scenario::v2::ParameterDefinition* find_parameter(
    const DefinitionRef& definition,
    std::string_view name
) {
    const auto found = std::find_if(
        definition.parameters->begin(),
        definition.parameters->end(),
        [&](const auto& parameter) { return parameter.name == name; }
    );
    return found == definition.parameters->end() ? nullptr : &*found;
}

struct UseStep {
    DefinitionRef parent;
    DefinitionRef child;
    Value* use{};
};

struct LocatedSetting {
    DefinitionRef owner;
    Value* parent{};
    std::string key;
    Value* field{};
    std::vector<UseStep> chain;
};

LocatedSetting locate_setting(
    ScenarioDocument& document,
    DefinitionRef requested,
    const Path& setting_path
) {
    if (setting_path.empty()) {
        throw ScenarioEditorError("setting_path must not be empty");
    }
    DefinitionRef owner = requested;
    Value* current = owner.root;
    DefinitionKind expected = owner.kind;
    std::vector<UseStep> chain;
    std::size_t index = 0;
    while (true) {
        if (is_usage_value(*current)) {
            auto child = find_use_definition(document, *current, expected);
            if (!child) {
                throw ScenarioEditorError("shared definition use is missing a name");
            }
            chain.push_back(UseStep{owner, *child, current});
            owner = *child;
            current = owner.root;
            expected = owner.kind;
            continue;
        }
        const auto& token = setting_path[index];
        if (index + 1 == setting_path.size()) {
            if (token.is_index) {
                throw ScenarioEditorError("setting_path must end with a string key");
            }
            if (!current->is_mapping()) {
                throw ScenarioEditorError("setting path parent must be a mapping");
            }
            return LocatedSetting{
                owner,
                current,
                token.key,
                current->find(token.key),
                std::move(chain),
            };
        }
        if (token.is_index) {
            if (!current->is_sequence() || token.index >= current->sequence.size()) {
                throw ScenarioEditorError("setting path index is out of range");
            }
            current = &current->sequence[token.index];
        } else {
            if (!current->is_mapping()) {
                throw ScenarioEditorError("setting path expected a mapping");
            }
            current = current->find(token.key);
            if (current == nullptr) {
                throw ScenarioEditorError("setting path field was not found: " + token.key);
            }
            expected = expected_kind_for_key(token.key, expected);
        }
        ++index;
    }
}

std::optional<std::string> exposed_parameter_at(
    ScenarioDocument& document,
    DefinitionRef requested,
    const Path& setting_path
) {
    LocatedSetting located = locate_setting(document, requested, setting_path);
    if (located.field == nullptr || !located.field->is_parameter_reference()) {
        return std::nullopt;
    }
    std::string parameter = located.field->scalar;
    if (find_parameter(located.owner, parameter) == nullptr) {
        throw ScenarioEditorError(
            "parameter definition was not found: " + parameter
        );
    }
    for (auto step = located.chain.rbegin(); step != located.chain.rend(); ++step) {
        const auto* with = step->use->find("with");
        if (with == nullptr || !with->is_mapping()) {
            return std::nullopt;
        }
        const auto* forwarded = with->find(parameter);
        if (forwarded == nullptr || !forwarded->is_parameter_reference()) {
            return std::nullopt;
        }
        if (find_parameter(step->parent, forwarded->scalar) == nullptr) {
            throw ScenarioEditorError(
                "parameter definition was not found: " + forwarded->scalar
            );
        }
        parameter = forwarded->scalar;
    }
    return parameter;
}

Value effective_setting_value(
    const ScenarioDocument& document,
    DefinitionRef requested,
    const Path& setting_path,
    const Value& fallback
) {
    Value usage = Value::make_mapping({{"use", Value::make_scalar(requested.name)}});
    const auto definitions = effective_definitions(document);
    const Value resolved = requested.kind == DefinitionKind::condition
        ? scenario::v2::resolve_condition(definitions, usage)
        : scenario::v2::resolve_detector(definitions, usage);
    const Value* value = value_at_path(resolved, setting_path);
    return value == nullptr ? fallback : *value;
}

Value* ensure_usage_with(Value& usage) {
    Value* with = usage.find("with");
    if (with == nullptr) {
        usage.set("with", Value::make_mapping());
        with = usage.find("with");
    }
    if (!with->is_mapping()) {
        throw ScenarioEditorError("usage.with must be a mapping");
    }
    return with;
}

std::string unique_parameter_name(
    const std::string& definition_name,
    const Path& setting_path,
    const std::vector<scenario::v2::ParameterDefinition>& parameters
) {
    std::string base = definition_name;
    for (const auto& token : setting_path) {
        base += "_";
        if (token.is_index) {
            base += std::to_string(token.index);
        } else {
            base += token.key;
        }
    }
    std::string sanitized;
    sanitized.reserve(base.size());
    for (const unsigned char character : base) {
        if (std::isalnum(character) || character == '_') {
            sanitized.push_back(static_cast<char>(character));
        } else {
            sanitized.push_back('_');
        }
    }
    if (sanitized.empty() || std::isdigit(static_cast<unsigned char>(sanitized.front()))) {
        sanitized.insert(sanitized.begin(), 'p');
    }
    std::string candidate = sanitized;
    std::size_t suffix = 2;
    const auto exists = [&](const std::string& name) {
        return std::any_of(parameters.begin(), parameters.end(), [&](const auto& parameter) {
            return parameter.name == name;
        });
    };
    while (exists(candidate)) {
        candidate = sanitized + "_" + std::to_string(suffix++);
    }
    return candidate;
}

std::string add_parameter(
    DefinitionRef definition,
    const Path& setting_path,
    const Value& default_value
) {
    const std::string parameter = unique_parameter_name(
        definition.name, setting_path, *definition.parameters
    );
    definition.parameters->push_back(scenario::v2::ParameterDefinition{
        parameter,
        default_value,
    });
    return parameter;
}

DefinitionRef require_usage_definition(
    ScenarioDocument& document,
    Value& usage,
    DefinitionKind kind
) {
    if (!is_usage_value(usage)) {
        throw ScenarioEditorError(
            std::string("this command requires a shared ")
            + std::string(definition_kind_name(kind)) + " usage"
        );
    }
    const auto* use = usage.find("use");
    if (use == nullptr || !use->is_scalar()) {
        throw ScenarioEditorError("shared definition use must have a name");
    }
    return require_definition(document, kind, use->scalar);
}

std::string require_exposed_parameter(
    ScenarioDocument& document,
    DefinitionRef definition,
    const Path& setting_path
) {
    const auto exposed = exposed_parameter_at(document, definition, setting_path);
    if (!exposed) {
        throw ScenarioEditorError(
            "setting is not exposed by the shared definition: "
            + definition.name
        );
    }
    return *exposed;
}

void set_usage_with(Value& usage, const std::string& parameter, const Value& value) {
    Value* with = ensure_usage_with(usage);
    with->set(parameter, value);
}

void erase_usage_with(Value& usage, const std::string& parameter) {
    auto* with = usage.find("with");
    if (with == nullptr || !with->is_mapping()) {
        return;
    }
    with->erase(parameter);
    if (with->mapping.empty()) {
        usage.erase("with");
    }
}

void set_usage_setting(
    ScenarioDocument& document,
    Value& usage,
    DefinitionKind kind,
    const Path& setting_path,
    const Value& value
) {
    const DefinitionRef definition = require_usage_definition(document, usage, kind);
    const std::string parameter = require_exposed_parameter(
        document, definition, setting_path
    );
    set_usage_with(usage, parameter, value);
}

void reset_usage_setting(
    ScenarioDocument& document,
    Value& usage,
    DefinitionKind kind,
    const Path& setting_path
) {
    const DefinitionRef definition = require_usage_definition(document, usage, kind);
    const std::string parameter = require_exposed_parameter(
        document, definition, setting_path
    );
    erase_usage_with(usage, parameter);
}

void expose_parameter(ScenarioDocument& document, const nlohmann::json& command) {
    const DefinitionKind kind = definition_kind_from_command(command);
    const std::string name = command.at("name").get<std::string>();
    const Path setting_path = setting_path_from_json(command);
    const DefinitionRef requested = require_definition(document, kind, name);
    require_mutable_definition(requested);

    LocatedSetting located = locate_setting(document, requested, setting_path);
    if (located.field == nullptr) {
        throw ScenarioEditorError("setting field was not found");
    }
    if (is_usage_value(*located.field)) {
        throw ScenarioEditorError("shared definition references cannot be parameters");
    }
    if (exposed_parameter_at(document, requested, setting_path).has_value()) {
        return;
    }

    const Value fallback = located.field->is_parameter_reference()
        ? find_parameter(located.owner, located.field->scalar)->default_value
        : *located.field;
    const Value effective = effective_setting_value(
        document,
        requested,
        setting_path,
        fallback
    );

    if (located.chain.empty()) {
        const std::string parameter = add_parameter(requested, setting_path, effective);
        located.parent->set(located.key, Value::make_parameter_reference(parameter));
        return;
    }

    if (!located.field->is_parameter_reference()) {
        throw ScenarioEditorError(
            "a nested definition setting can only be exposed when the nested definition "
            "already exposes it"
        );
    }
    std::string child_parameter = located.field->scalar;
    if (find_parameter(located.owner, child_parameter) == nullptr) {
        throw ScenarioEditorError(
            "parameter definition was not found: " + child_parameter
        );
    }

    for (auto step = located.chain.rbegin(); step != located.chain.rend(); ++step) {
        if (step->parent.readOnly) {
            const auto* existing_with = step->use->find("with");
            const Value* forwarded = existing_with != nullptr && existing_with->is_mapping()
                ? existing_with->find(child_parameter)
                : nullptr;
            if (forwarded == nullptr || !forwarded->is_parameter_reference()
                || find_parameter(step->parent, forwarded->scalar) == nullptr) {
                throw ScenarioEditorError(
                    "referenced shared definitions are read-only: " + step->parent.name
                );
            }
            child_parameter = forwarded->scalar;
            continue;
        }
        Value* with = ensure_usage_with(*step->use);
        Value* forwarded = with->find(child_parameter);
        if (forwarded != nullptr && forwarded->is_parameter_reference()) {
            if (find_parameter(step->parent, forwarded->scalar) == nullptr) {
                throw ScenarioEditorError(
                    "parameter definition was not found: " + forwarded->scalar
                );
            }
            child_parameter = forwarded->scalar;
            continue;
        }
        const std::string parameter = add_parameter(step->parent, setting_path, effective);
        with->set(child_parameter, Value::make_parameter_reference(parameter));
        child_parameter = parameter;
    }
}

void replace_parameter_references(
    Value& value,
    std::string_view parameter,
    const Value& replacement
) {
    if (value.is_parameter_reference() && value.scalar == parameter) {
        value = replacement;
        return;
    }
    for (auto& item : value.sequence) {
        replace_parameter_references(item, parameter, replacement);
    }
    for (auto& [key, item] : value.mapping) {
        (void)key;
        replace_parameter_references(item, parameter, replacement);
    }
}

void unexpose_parameter(ScenarioDocument& document, const nlohmann::json& command) {
    const DefinitionKind kind = definition_kind_from_command(command);
    const std::string name = command.at("name").get<std::string>();
    const Path setting_path = setting_path_from_json(command);
    const DefinitionRef requested = require_definition(document, kind, name);
    require_mutable_definition(requested);

    const auto exposed = exposed_parameter_at(document, requested, setting_path);
    if (!exposed) {
        return;
    }
    auto* parameter = find_mutable_parameter(requested, *exposed);
    if (parameter == nullptr) {
        throw ScenarioEditorError("parameter definition was not found: " + *exposed);
    }

    const auto inspect = [&](Value& usage) {
        const auto* use = usage.find("use");
        if (use == nullptr || !use->is_scalar() || use->scalar != name) {
            return;
        }
        const auto* with = usage.find("with");
        if (with == nullptr || !with->is_mapping()) {
            return;
        }
        const auto* forwarded = with->find(*exposed);
        if (forwarded != nullptr && forwarded->is_parameter_reference()) {
            throw ScenarioEditorError(
                "parameter is exposed by a parent definition; unexpose it there first"
            );
        }
    };
    visit_definition_usages(document, kind, inspect);

    const Value default_value = parameter->default_value;
    replace_parameter_references(*requested.root, *exposed, default_value);
    const auto clear = [&](Value& usage) {
        const auto* use = usage.find("use");
        if (use != nullptr && use->is_scalar() && use->scalar == name) {
            erase_usage_with(usage, *exposed);
        }
    };
    visit_definition_usages(document, kind, clear);
    requested.parameters->erase(
        std::remove_if(
            requested.parameters->begin(),
            requested.parameters->end(),
            [&](const auto& item) { return item.name == *exposed; }
        ),
        requested.parameters->end()
    );
}

void set_definition_setting(ScenarioDocument& document, const nlohmann::json& command) {
    const DefinitionKind kind = definition_kind_from_command(command);
    const std::string name = command.at("name").get<std::string>();
    const Path setting_path = setting_path_from_json(command);
    const Value value = value_from_json(command.at("value"));
    const DefinitionRef requested = require_definition(document, kind, name);
    require_mutable_definition(requested);

    const auto exposed = exposed_parameter_at(document, requested, setting_path);
    if (exposed) {
        auto* parameter = find_mutable_parameter(requested, *exposed);
        if (parameter == nullptr) {
            throw ScenarioEditorError("parameter definition was not found: " + *exposed);
        }
        parameter->default_value = value;
        return;
    }

    LocatedSetting located = locate_setting(document, requested, setting_path);
    if (!located.chain.empty()) {
        throw ScenarioEditorError(
            "nested definition settings can only be changed when exposed by the "
            "outer definition"
        );
    }
    if (located.field != nullptr) {
        *located.field = value;
    } else {
        located.parent->set(located.key, value);
    }
}

}  // namespace

void handle_set_usage_setting(ScenarioDocument& document, const nlohmann::json& command) {
    Value* usage = resolve_path(document, parse_path(command));
    set_usage_setting(
        document,
        *usage,
        DefinitionKind::condition,
        setting_path_from_json(command),
        value_from_json(command.at("value"))
    );
}

void handle_reset_usage_setting(ScenarioDocument& document, const nlohmann::json& command) {
    Value* usage = resolve_path(document, parse_path(command));
    reset_usage_setting(
        document,
        *usage,
        DefinitionKind::condition,
        setting_path_from_json(command)
    );
}

void handle_set_detector_usage_setting(
    ScenarioDocument& document,
    const nlohmann::json& command
) {
    Value* usage = resolve_path(document, parse_path(command));
    set_usage_setting(
        document,
        *usage,
        DefinitionKind::detector,
        setting_path_from_json(command),
        value_from_json(command.at("value"))
    );
}

void handle_reset_detector_usage_setting(
    ScenarioDocument& document,
    const nlohmann::json& command
) {
    Value* usage = resolve_path(document, parse_path(command));
    reset_usage_setting(
        document,
        *usage,
        DefinitionKind::detector,
        setting_path_from_json(command)
    );
}

void handle_expose_parameter(ScenarioDocument& document, const nlohmann::json& command) {
    expose_parameter(document, command);
}

void handle_unexpose_parameter(ScenarioDocument& document, const nlohmann::json& command) {
    unexpose_parameter(document, command);
}

void handle_set_definition_setting(
    ScenarioDocument& document,
    const nlohmann::json& command
) {
    set_definition_setting(document, command);
}

void handle_remove_definition_setting(
    ScenarioDocument& document,
    const nlohmann::json& command
) {
    const DefinitionKind kind = definition_kind_from_command(command);
    const std::string name = command.at("name").get<std::string>();
    const Path setting_path = setting_path_from_json(command);
    const DefinitionRef requested = require_definition(document, kind, name);
    require_mutable_definition(requested);
    LocatedSetting located = locate_setting(document, requested, setting_path);
    if (!located.chain.empty()) {
        throw ScenarioEditorError(
            "nested definition settings cannot be removed from the outer definition"
        );
    }
    if (located.field != nullptr && located.field->is_parameter_reference()) {
        throw ScenarioEditorError(
            "unexpose the setting before removing the field"
        );
    }
    if (located.field != nullptr) {
        located.parent->erase(located.key);
    }
}

}  // namespace divergencesplitter::scenario_editor::commands::parameters

#pragma once

#include "editor_detail.hpp"

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>

namespace divergencesplitter::scenario_editor::commands {

using detail::DefinitionKind;
using detail::DefinitionRef;
using detail::Path;
using detail::PathToken;

[[nodiscard]] Path parse_path(const nlohmann::json& command);
[[nodiscard]] Path setting_path_from_json(const nlohmann::json& command);
[[nodiscard]] Value* resolve_path(ScenarioDocument& document, const Path& path);
[[nodiscard]] Value* resolve_inline_container(ScenarioDocument& document, const Path& path);

[[nodiscard]] DefinitionKind definition_kind_from_command(const nlohmann::json& command);
[[nodiscard]] DefinitionRef require_definition(
    ScenarioDocument& document,
    DefinitionKind kind,
    const std::string& name
);

void visit_definition_usages(
    ScenarioDocument& document,
    DefinitionKind kind,
    const std::function<void(Value&)>& visit
);
[[nodiscard]] std::size_t count_definition_uses(
    ScenarioDocument& document,
    DefinitionKind kind,
    std::string_view name
);
void replace_definition_references(
    ScenarioDocument& document,
    DefinitionKind kind,
    std::string_view from,
    std::string_view to
);

void create_definition(
    ScenarioDocument& document,
    DefinitionKind kind,
    const nlohmann::json& command
);
void rename_definition(
    ScenarioDocument& document,
    DefinitionKind kind,
    const nlohmann::json& command
);
void delete_definition(
    ScenarioDocument& document,
    DefinitionKind kind,
    const nlohmann::json& command
);

[[nodiscard]] Value instantiate_condition_once(
    ScenarioDocument& document,
    const Value& usage
);
[[nodiscard]] bool contains_parameter_reference(const Value& value);

}  // namespace divergencesplitter::scenario_editor::commands

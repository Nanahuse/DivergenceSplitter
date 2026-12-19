#include "divergencesplitter/scenario/editor/document.hpp"

#include <ryml/ryml.hpp>
#include <ryml/ryml_std.hpp>

#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "divergencesplitter/scenario/limits.hpp"
#include "divergencesplitter/scenario/yaml_limits.hpp"
#include "divergencesplitter/scenario/yaml_value.hpp"
#include "shared_definitions.hpp"

namespace divergencesplitter::scenario_editor {
namespace {

using ryml::ConstNodeRef;

std::string copy_scalar(ryml::csubstr value) {
    return value.len ? std::string{value.str, value.len} : std::string{};
}

[[noreturn]] void yaml_error(const std::string& message) {
    throw ScenarioEditorError("could not parse scenario YAML: " + message);
}

ryml::Callbacks yaml_callbacks() {
    ryml::Callbacks callbacks;
    callbacks.set_error_basic([](ryml::csubstr message, const ryml::ErrorDataBasic&, void*) {
        yaml_error(copy_scalar(message));
    });
    callbacks.set_error_parse([](ryml::csubstr message, const ryml::ErrorDataParse& data, void*) {
        yaml_error(
            copy_scalar(message) + " at line " + std::to_string(data.ymlloc.line + 1)
            + ", column " + std::to_string(data.ymlloc.col + 1)
        );
    });
    callbacks.set_error_visit([](ryml::csubstr message, const ryml::ErrorDataVisit&, void*) {
        yaml_error(copy_scalar(message));
    });
    return callbacks;
}

void validate_and_resolve_yaml(ryml::Tree& tree, ConstNodeRef root) {
    enum class AliasBinding {
        key,
        value,
    };
    std::map<std::string, ConstNodeRef> anchors;
    std::map<std::pair<ryml::id_type, AliasBinding>, ConstNodeRef> alias_targets;
    scenario::TraversalBudget budget;
    const auto target_for = [&](ConstNodeRef alias, ryml::csubstr name,
                                AliasBinding binding) {
        const auto key = std::make_pair(alias.id(), binding);
        const auto bound = alias_targets.find(key);
        if (bound != alias_targets.end()) {
            return bound->second;
        }
        const auto found = anchors.find(copy_scalar(name));
        if (found == anchors.end()) {
            yaml_error("anchor not found: " + copy_scalar(name));
        }
        const auto value = found->second;
        if (!value.invalid()
            && (value.id() == alias.id()
                || alias.tree()->is_ancestor(alias.id(), value.id()))) {
            yaml_error("cyclic alias: " + copy_scalar(name));
        }
        alias_targets.emplace(key, value);
        return value;
    };
    const auto value_target_for = [&](ConstNodeRef alias, ryml::csubstr name) {
        return target_for(alias, name, AliasBinding::value);
    };

    const auto visit = [&](auto&& self, ConstNodeRef node, std::size_t depth) -> void {
        const auto status = budget.consume(depth);
        if (status != scenario::TraversalBudget::Status::within_limits) {
            throw ScenarioEditorError(scenario::limit_message(status, "scenario YAML"));
        }
        if (node.is_key_ref()) {
            const auto value = target_for(node, node.key_ref(), AliasBinding::key);
            if (!value.invalid() && value.is_container()) {
                yaml_error("mapping keys must be strings");
            }
        }
        if (node.is_val_ref()) {
            const auto value = target_for(node, node.val_ref(), AliasBinding::value);
            const auto parent = node.parent();
            const bool merge = (node.has_key() && node.key() == "<<")
                || (!parent.invalid() && parent.is_seq() && parent.has_key()
                    && parent.key() == "<<");
            if (merge && (value.invalid() || !value.is_map())) {
                yaml_error("merge aliases must refer to mappings");
            }
            const auto expansion_status = scenario::account_yaml_alias_expansion(
                node,
                depth,
                budget,
                value_target_for
            );
            if (expansion_status == scenario::YamlExpansionStatus::cyclic_alias) {
                yaml_error("cyclic alias: " + copy_scalar(node.val_ref()));
            }
            if (expansion_status != scenario::YamlExpansionStatus::within_limits) {
                const auto limit_status = expansion_status == scenario::YamlExpansionStatus::depth_exceeded
                    ? scenario::TraversalBudget::Status::depth_exceeded
                    : scenario::TraversalBudget::Status::node_budget_exceeded;
                throw ScenarioEditorError(scenario::limit_message(
                    limit_status,
                    "scenario YAML after alias expansion"
                ));
            }
        }
        if (node.has_key_anchor()) {
            anchors[copy_scalar(node.key_anchor())] = {};
        }
        if (node.has_val_anchor()) {
            anchors[copy_scalar(node.val_anchor())] = node;
        }
        if (node.has_key() && node.key() == "<<") {
            if (node.is_seq()) {
                for (const auto item : node.children()) {
                    if (!item.is_val_ref()) {
                        yaml_error("merge sequences must contain mapping aliases");
                    }
                }
            } else if (!node.is_val_ref() && node.is_container()) {
                yaml_error("merge values must be mapping aliases or lists of mapping aliases");
            }
        }
        std::set<std::string> keys;
        for (const auto item : node.children()) {
            if (node.is_map() && !item.is_key_ref()) {
                if (item.key_is_null()) {
                    yaml_error("mapping keys must be strings");
                }
                const std::string key = copy_scalar(item.key());
                if (!keys.insert(key).second) {
                    yaml_error("duplicate scenario field: " + key);
                }
            }
            self(self, item, depth + 1);
        }
    };
    visit(visit, root, 0);
    tree.resolve();

    scenario::TraversalBudget resolved_budget;
    const auto validate_resolved = [&](auto&& self, ConstNodeRef node, std::size_t depth) -> void {
        const auto status = resolved_budget.consume(depth);
        if (status != scenario::TraversalBudget::Status::within_limits) {
            throw ScenarioEditorError(scenario::limit_message(status, "resolved scenario YAML"));
        }
        for (const auto child : node.children()) {
            self(self, child, depth + 1);
        }
    };
    validate_resolved(validate_resolved, root, 0);
}

std::string scalar_field(const Value& value, std::string_view key, const std::string& path) {
    const auto* item = value.find(key);
    if (item == nullptr || !item->is_scalar()) {
        throw ScenarioEditorError(path + "." + std::string(key) + " must be a string");
    }
    return item->scalar;
}

RuleDefinition parse_rule(const Value& value, const std::string& path) {
    if (!value.is_mapping()) {
        throw ScenarioEditorError(path + " must be a rule mapping");
    }
    for (const auto& [key, item] : value.mapping) {
        (void)item;
        if (key != "condition" && key != "action") {
            throw ScenarioEditorError(path + "." + key + " is an unknown rule field");
        }
    }
    const auto* condition = value.find("condition");
    if (condition == nullptr) {
        throw ScenarioEditorError(path + ".condition is missing");
    }
    RuleDefinition rule;
    rule.condition.value = *condition;
    rule.action = scalar_field(value, "action", path);
    return rule;
}

ScenarioRule parse_scenario_rule(const Value& value, const std::string& path) {
    if (!value.is_mapping()) {
        throw ScenarioEditorError(path + " must be a rule mapping");
    }
    const auto* sequence = value.find("sequence");
    if (sequence != nullptr) {
        if (value.mapping.size() != 1 || !sequence->is_sequence()) {
            throw ScenarioEditorError(path + ".sequence must be the only field and a list");
        }
        ScenarioRule result;
        result.sequence = true;
        std::size_t index = 0;
        for (const auto& step : sequence->sequence) {
            result.sequence_rules.push_back(parse_rule(
                step,
                path + ".sequence[" + std::to_string(index++) + "]"
            ));
        }
        return result;
    }
    ScenarioRule result;
    result.rule = parse_rule(value, path);
    return result;
}

std::vector<std::optional<SplitDefinition>> parse_splits(const Value& value) {
    if (!value.is_sequence()) {
        throw ScenarioEditorError("scenario.splits must be a list");
    }
    std::vector<std::optional<SplitDefinition>> splits;
    std::size_t split_index = 0;
    for (const auto& split : value.sequence) {
        const std::string split_path = "splits[" + std::to_string(split_index++) + "]";
        if (split.is_null()) {
            splits.emplace_back(std::nullopt);
            continue;
        }
        if (!split.is_mapping()) {
            throw ScenarioEditorError(split_path + " must be a mapping or null");
        }
        for (const auto& [key, item] : split.mapping) {
            (void)item;
            if (key != "rules") {
                throw ScenarioEditorError(split_path + "." + key + " is an unknown split field");
            }
        }
        const auto* rules = split.find("rules");
        if (rules == nullptr || !rules->is_sequence()) {
            throw ScenarioEditorError(split_path + ".rules must be a list");
        }
        SplitDefinition definition;
        std::size_t rule_index = 0;
        for (const auto& rule : rules->sequence) {
            definition.rules.push_back(parse_scenario_rule(
                rule,
                split_path + ".rules[" + std::to_string(rule_index++) + "]"
            ));
        }
        splits.emplace_back(std::move(definition));
    }
    return splits;
}

ScenarioDocument document_from_v2(scenario::v2::Document source) {
    ScenarioDocument document;
    document.definitions = std::move(source.definitions);
    document.shared_definitions = std::move(source.shared_definitions);
    document.start_condition = ConditionUsage{std::move(source.start_condition)};
    if (source.reset_condition) {
        document.reset_condition = ConditionUsage{std::move(*source.reset_condition)};
    }
    if (source.incomplete_condition) {
        document.incomplete_condition = ConditionUsage{std::move(*source.incomplete_condition)};
    }
    document.splits = parse_splits(source.splits);
    document.split_ids.reserve(document.splits.size());
    for (std::size_t index = 0; index < document.splits.size(); ++index) {
        document.split_ids.push_back(static_cast<std::uint64_t>(index + 1));
    }
    document.extra_root = std::move(source.extra_root);
    return document;
}

std::string lower_extension(const std::filesystem::path& path) {
    std::string extension = path_to_utf8(path.extension());
    for (char& character : extension) {
        if (character >= 'A' && character <= 'Z') {
            character = static_cast<char>(character - 'A' + 'a');
        }
    }
    return extension;
}

std::string read_shared_file(const std::filesystem::path& path) {
    std::ifstream stream{path, std::ios::binary};
    if (!stream) {
        throw ScenarioEditorError(
            "could not open shared definitions file: " + path_to_utf8(path)
        );
    }
    std::string source{
        std::istreambuf_iterator<char>{stream},
        std::istreambuf_iterator<char>{},
    };
    if (stream.bad()) {
        throw ScenarioEditorError(
            "could not read shared definitions file: " + path_to_utf8(path)
        );
    }
    return source;
}

Value parse_yaml_root_value(
    std::string_view source,
    const std::string& source_name,
    const std::string& subject
) {
    const auto callbacks = yaml_callbacks();
    ryml::Tree tree{callbacks};
    ryml::EventHandlerTree handler{callbacks};
    ryml::Parser parser{&handler};
    std::string_view text = source;
    if (text.size() >= 3
        && static_cast<unsigned char>(text[0]) == 0xEF
        && static_cast<unsigned char>(text[1]) == 0xBB
        && static_cast<unsigned char>(text[2]) == 0xBF) {
        text.remove_prefix(3);
    }
    ryml::parse_in_arena(
        &parser,
        ryml::csubstr{source_name.data(), source_name.size()},
        ryml::csubstr{text.data(), text.size()},
        &tree
    );

    ConstNodeRef root = tree.crootref();
    if (root.is_stream()) {
        if (root.num_children() == 0) {
            throw ScenarioEditorError(subject + " must be a mapping");
        }
        root = root.first_child();
        while (!root.next_sibling().invalid()) {
            scenario::remove_yaml_subtree_iteratively(tree, root.next_sibling().id());
        }
    }
    if (root.invalid() || !root.is_map()) {
        throw ScenarioEditorError(subject + " must be a mapping");
    }
    validate_and_resolve_yaml(tree, root);
    return scenario::value_from_yaml(root);
}

scenario::v2::Definitions load_shared_definitions_from_directory(
    const std::filesystem::path& scenario_directory,
    const std::string& reference
) {
    std::filesystem::path shared_path = path_from_utf8(reference);
    if (shared_path.is_relative()) {
        shared_path = scenario_directory / shared_path;
    }
    return detail::load_shared_definitions_file(shared_path, reference);
}

ScenarioDocument import_scenario_yaml_impl(
    std::string_view source,
    std::string source_name,
    const std::filesystem::path* base_directory
) {
    try {
        const Value value = parse_yaml_root_value(source, source_name, "scenario");
        if (value.find("schema_version") == nullptr) {
            throw ScenarioEditorError(
                "Scenario Builder requires YAML v2 (schema_version: 2). "
                "Legacy YAML remains supported by DivergenceSplitter, but legacy import "
                "into the builder is not implemented yet."
            );
        }
        auto document = document_from_v2(scenario::v2::parse_document(value));
        if (document.shared_definitions) {
            if (base_directory == nullptr) {
                throw ScenarioEditorError(
                    "shared_definitions cannot be resolved for an in-memory scenario; "
                    "open the scenario from a file"
                );
            }
            document.external_definitions = load_shared_definitions_from_directory(
                *base_directory,
                *document.shared_definitions
            );
        }
        validate_scenario_document(document);
        return document;
    } catch (const ScenarioEditorError&) {
        throw;
    } catch (const std::exception& error) {
        throw ScenarioEditorError(error.what());
    }
}

}  // namespace

namespace detail {

scenario::v2::Definitions load_shared_definitions_file(
    const std::filesystem::path& shared_path,
    std::string_view display_reference
) {
    const std::string extension = lower_extension(shared_path);
    if (extension != ".yaml" && extension != ".yml") {
        const std::string shown = display_reference.empty()
            ? path_to_utf8(shared_path)
            : std::string{display_reference};
        throw ScenarioEditorError(
            "shared definitions must be a .yaml or .yml file: " + shown
        );
    }
    try {
        const std::string source = read_shared_file(shared_path);
        const Value value = parse_yaml_root_value(
            source,
            path_to_utf8(shared_path),
            "shared definitions"
        );
        return scenario::v2::parse_shared_definitions(value);
    } catch (const ScenarioEditorError& error) {
        throw ScenarioEditorError(
            "shared definitions (" + path_to_utf8(shared_path) + "): " + error.what()
        );
    } catch (const std::exception& error) {
        throw ScenarioEditorError(
            "shared definitions (" + path_to_utf8(shared_path) + "): " + error.what()
        );
    }
}

ScenarioDocument refresh_shared_definitions_for_save(
    const ScenarioDocument& document,
    const std::filesystem::path& scenario_directory
) {
    ScenarioDocument refreshed = document;
    if (!document.shared_definitions || document.shared_definitions->empty()) {
        return refreshed;
    }
    try {
        refreshed.external_definitions = load_shared_definitions_from_directory(
            scenario_directory,
            *document.shared_definitions
        );
    } catch (const ScenarioEditorError& error) {
        throw ScenarioEditorError(
            "could not validate the referenced shared definitions before saving: "
            + std::string{error.what()}
        );
    }
    return refreshed;
}

}  // namespace detail

ScenarioDocument import_scenario_yaml(std::string_view source, std::string source_name) {
    return import_scenario_yaml_impl(source, std::move(source_name), nullptr);
}

ScenarioDocument load_scenario_document(const std::filesystem::path& path) {
    std::ifstream stream{path, std::ios::binary};
    if (!stream) {
        throw ScenarioEditorError("could not open scenario file: " + path_to_utf8(path));
    }
    const std::string source{
        std::istreambuf_iterator<char>{stream},
        std::istreambuf_iterator<char>{},
    };
    if (stream.bad()) {
        throw ScenarioEditorError("could not read scenario file: " + path_to_utf8(path));
    }
    const auto base_directory = path.parent_path();
    return import_scenario_yaml_impl(source, path_to_utf8(path), &base_directory);
}

}  // namespace divergencesplitter::scenario_editor

#include "command_handlers.hpp"

#include "command_helpers.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace divergencesplitter::scenario_editor::commands::rules {
namespace {

RuleDefinition default_rule() {
    RuleDefinition rule;
    rule.condition.value = Value::make_mapping({
        {"type", Value::make_scalar("elapsed")},
        {"duration", Value::make_scalar("1s")},
    });
    rule.action = "split";
    return rule;
}

void ensure_split_ids(ScenarioDocument& document) {
    if (document.split_ids.size() == document.splits.size()) {
        return;
    }
    document.split_ids.clear();
    document.split_ids.reserve(document.splits.size());
    for (std::size_t index = 0; index < document.splits.size(); ++index) {
        document.split_ids.push_back(static_cast<std::uint64_t>(index + 1));
    }
}

std::uint64_t next_split_id(const ScenarioDocument& document) {
    std::uint64_t next = 1;
    for (const auto id : document.split_ids) {
        if (id >= next) {
            next = id + 1;
        }
    }
    return next;
}

Value* require_condition_mapping(ScenarioDocument& document, const nlohmann::json& command) {
    Value* target = resolve_inline_container(document, parse_path(command));
    if (!target->is_mapping()) {
        throw ScenarioEditorError("condition node must be a mapping");
    }
    return target;
}

Value* require_conditions_sequence(Value& target, bool create) {
    Value* conditions = target.find("conditions");
    if (conditions == nullptr && create) {
        target.set("conditions", Value::make_sequence());
        conditions = target.find("conditions");
    }
    if (conditions == nullptr || !conditions->is_sequence()) {
        throw ScenarioEditorError("conditions must be a sequence");
    }
    return conditions;
}

std::vector<ScenarioRule>& require_rules(
    ScenarioDocument& document,
    const nlohmann::json& command
) {
    const std::size_t split_index = command.at("split").get<std::size_t>();
    if (split_index >= document.splits.size() || !document.splits[split_index]) {
        throw ScenarioEditorError("split was not found or is manual");
    }
    return document.splits[split_index]->rules;
}

}  // namespace

void handle_add_condition(ScenarioDocument& document, const nlohmann::json& command) {
    Value* target = require_condition_mapping(document, command);
    Value* conditions = require_conditions_sequence(*target, true);
    const std::size_t index = command.contains("index")
        ? command.at("index").get<std::size_t>()
        : conditions->sequence.size();
    if (index > conditions->sequence.size()) {
        throw ScenarioEditorError("condition index is out of range");
    }
    Value value = command.contains("value")
        ? value_from_json(command.at("value"))
        : default_rule().condition.value;
    conditions->sequence.insert(
        conditions->sequence.begin() + static_cast<std::ptrdiff_t>(index),
        std::move(value)
    );
}

void handle_remove_condition(ScenarioDocument& document, const nlohmann::json& command) {
    Value* target = require_condition_mapping(document, command);
    Value* conditions = require_conditions_sequence(*target, false);
    const std::size_t index = command.at("index").get<std::size_t>();
    if (index >= conditions->sequence.size()) {
        throw ScenarioEditorError("condition index is out of range");
    }
    conditions->sequence.erase(
        conditions->sequence.begin() + static_cast<std::ptrdiff_t>(index)
    );
}

void handle_move_condition(ScenarioDocument& document, const nlohmann::json& command) {
    Value* target = require_condition_mapping(document, command);
    Value* conditions = require_conditions_sequence(*target, false);
    const std::size_t from = command.at("from").get<std::size_t>();
    const std::size_t to = command.at("to").get<std::size_t>();
    if (from >= conditions->sequence.size() || to >= conditions->sequence.size()) {
        throw ScenarioEditorError("condition move index is out of range");
    }
    if (from == to) {
        return;
    }
    Value moved = std::move(conditions->sequence[from]);
    conditions->sequence.erase(
        conditions->sequence.begin() + static_cast<std::ptrdiff_t>(from)
    );
    conditions->sequence.insert(
        conditions->sequence.begin() + static_cast<std::ptrdiff_t>(to),
        std::move(moved)
    );
}

void handle_set_optional_condition(
    ScenarioDocument& document,
    const nlohmann::json& command
) {
    const std::string name = command.at("name").get<std::string>();
    std::optional<ConditionUsage>* slot = nullptr;
    if (name == "start_condition") {
        slot = &document.start_condition;
    } else if (name == "reset_condition") {
        slot = &document.reset_condition;
    } else if (name == "incomplete_condition") {
        slot = &document.incomplete_condition;
    } else {
        throw ScenarioEditorError("unknown optional condition: " + name);
    }
    if (!command.at("enabled").get<bool>()) {
        slot->reset();
        return;
    }
    Value fallback = Value::make_mapping({
        {"type", Value::make_scalar("elapsed")},
        {"duration", Value::make_scalar("1s")},
    });
    Value value = command.contains("value") ? value_from_json(command.at("value")) : fallback;
    if (!value.is_mapping()) {
        throw ScenarioEditorError("a Condition must be a mapping");
    }
    if (!slot->has_value() || command.value("replace", false)) {
        *slot = ConditionUsage{std::move(value)};
    }
}

void handle_add_split(
    ScenarioDocument& document,
    const nlohmann::json& command,
    std::optional<std::uint64_t> allocated_split_id
) {
    ensure_split_ids(document);
    const std::size_t index = command.contains("index")
        ? command.at("index").get<std::size_t>()
        : document.splits.size();
    if (index > document.splits.size()) {
        throw ScenarioEditorError("split index is out of range");
    }
    const std::uint64_t split_id = allocated_split_id.value_or(next_split_id(document));
    if (command.value("manual", false)) {
        document.splits.insert(
            document.splits.begin() + static_cast<std::ptrdiff_t>(index),
            std::nullopt
        );
    } else {
        document.splits.insert(
            document.splits.begin() + static_cast<std::ptrdiff_t>(index),
            SplitDefinition{}
        );
    }
    document.split_ids.insert(
        document.split_ids.begin() + static_cast<std::ptrdiff_t>(index),
        split_id
    );
}

void handle_remove_split(ScenarioDocument& document, const nlohmann::json& command) {
    ensure_split_ids(document);
    const std::size_t index = command.at("index").get<std::size_t>();
    if (index >= document.splits.size()) {
        throw ScenarioEditorError("split index is out of range");
    }
    document.splits.erase(document.splits.begin() + static_cast<std::ptrdiff_t>(index));
    document.split_ids.erase(
        document.split_ids.begin() + static_cast<std::ptrdiff_t>(index)
    );
}

void handle_move_split(ScenarioDocument& document, const nlohmann::json& command) {
    ensure_split_ids(document);
    const std::size_t from = command.at("from").get<std::size_t>();
    const std::size_t to = command.at("to").get<std::size_t>();
    if (from >= document.splits.size() || to >= document.splits.size()) {
        throw ScenarioEditorError("split move index is out of range");
    }
    if (from == to) {
        return;
    }
    auto moved = std::move(document.splits[from]);
    const std::uint64_t moved_id = document.split_ids[from];
    document.splits.erase(document.splits.begin() + static_cast<std::ptrdiff_t>(from));
    document.split_ids.erase(
        document.split_ids.begin() + static_cast<std::ptrdiff_t>(from)
    );
    document.splits.insert(
        document.splits.begin() + static_cast<std::ptrdiff_t>(to),
        std::move(moved)
    );
    document.split_ids.insert(
        document.split_ids.begin() + static_cast<std::ptrdiff_t>(to),
        moved_id
    );
}

void handle_set_split_manual(ScenarioDocument& document, const nlohmann::json& command) {
    ensure_split_ids(document);
    const std::size_t index = command.at("index").get<std::size_t>();
    if (index >= document.splits.size()) {
        throw ScenarioEditorError("split index is out of range");
    }
    if (command.at("manual").get<bool>()) {
        document.splits[index] = std::nullopt;
    } else if (!document.splits[index]) {
        document.splits[index] = SplitDefinition{};
    }
}

void handle_add_rule(ScenarioDocument& document, const nlohmann::json& command) {
    auto& rules = require_rules(document, command);
    const std::size_t index = command.contains("index")
        ? command.at("index").get<std::size_t>()
        : rules.size();
    if (index > rules.size()) {
        throw ScenarioEditorError("rule index is out of range");
    }
    ScenarioRule rule;
    if (command.value("sequence", false)) {
        rule.sequence = true;
        rule.sequence_rules.push_back(default_rule());
    } else {
        rule.rule = default_rule();
    }
    rules.insert(rules.begin() + static_cast<std::ptrdiff_t>(index), std::move(rule));
}

void handle_remove_rule(ScenarioDocument& document, const nlohmann::json& command) {
    auto& rules = require_rules(document, command);
    const std::size_t index = command.at("index").get<std::size_t>();
    if (index >= rules.size()) {
        throw ScenarioEditorError("rule index is out of range");
    }
    rules.erase(rules.begin() + static_cast<std::ptrdiff_t>(index));
}

void handle_move_rule(ScenarioDocument& document, const nlohmann::json& command) {
    auto& rules = require_rules(document, command);
    const std::size_t from = command.at("from").get<std::size_t>();
    const std::size_t to = command.at("to").get<std::size_t>();
    if (from >= rules.size() || to >= rules.size()) {
        throw ScenarioEditorError("rule move index is out of range");
    }
    if (from == to) {
        return;
    }
    ScenarioRule moved = std::move(rules[from]);
    rules.erase(rules.begin() + static_cast<std::ptrdiff_t>(from));
    rules.insert(rules.begin() + static_cast<std::ptrdiff_t>(to), std::move(moved));
}

void handle_set_action(ScenarioDocument& document, const nlohmann::json& command) {
    auto& rules = require_rules(document, command);
    const std::size_t index = command.at("index").get<std::size_t>();
    if (index >= rules.size()) {
        throw ScenarioEditorError("rule index is out of range");
    }
    const std::string action = command.at("action").get<std::string>();
    if (rules[index].sequence) {
        const std::size_t step = command.contains("step")
            ? command.at("step").get<std::size_t>()
            : 0;
        if (step >= rules[index].sequence_rules.size()) {
            throw ScenarioEditorError("sequence step is out of range");
        }
        rules[index].sequence_rules[step].action = action;
    } else {
        rules[index].rule.action = action;
    }
}

}  // namespace divergencesplitter::scenario_editor::commands::rules

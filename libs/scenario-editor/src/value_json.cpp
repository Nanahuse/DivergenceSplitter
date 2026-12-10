#include "divergencesplitter/scenario/editor/document.hpp"

#include <algorithm>
#include <cctype>
#include <locale>
#include <set>
#include <sstream>
#include <string_view>

#include "divergencesplitter/scenario/limits.hpp"

namespace divergencesplitter::scenario_editor {
namespace {

bool yaml_ambiguous_string(std::string_view text) {
    if (text.empty()) {
        return true;
    }
    std::string lowered{text};
    std::transform(lowered.begin(), lowered.end(), lowered.begin(), [](unsigned char value) {
        return static_cast<char>(std::tolower(value));
    });
    static const std::set<std::string> ambiguous{
        "~", "null", "true", "false", "yes", "no", "on", "off",
        ".nan", ".inf", "-.inf", "+.inf",
    };
    if (ambiguous.contains(lowered)) {
        return true;
    }
    std::istringstream stream{std::string{text}};
    stream.imbue(std::locale::classic());
    stream.unsetf(std::ios::dec);
    double number{};
    if ((stream >> std::noskipws >> number) && (stream >> std::ws).eof()) {
        return true;
    }
    return false;
}

void check_budget(
    scenario::TraversalBudget& budget,
    std::size_t depth,
    std::string_view subject
) {
    const auto status = budget.consume(depth);
    if (status != scenario::TraversalBudget::Status::within_limits) {
        throw ScenarioEditorError(scenario::limit_message(status, subject));
    }
}

nlohmann::json value_to_json_impl(
    const Value& value,
    scenario::TraversalBudget& budget,
    std::size_t depth
) {
    check_budget(budget, depth, "scenario editor JSON value");
    switch (value.kind) {
    case ValueKind::null_value:
        return nullptr;
    case ValueKind::scalar:
        return value.scalar;
    case ValueKind::alias:
        return nlohmann::json{{"$alias", value.scalar}};
    case ValueKind::parameter_reference:
        return nlohmann::json{{"$param", value.scalar}};
    case ValueKind::sequence: {
        nlohmann::json result = nlohmann::json::array();
        for (const auto& item : value.sequence) {
            result.push_back(value_to_json_impl(item, budget, depth + 1));
        }
        return result;
    }
    case ValueKind::mapping: {
        nlohmann::json result = nlohmann::json::object();
        for (const auto& [key, item] : value.mapping) {
            check_budget(budget, depth, "scenario editor JSON value");
            result[key] = value_to_json_impl(item, budget, depth + 1);
        }
        return result;
    }
    }
    return nullptr;
}

Value value_from_json_impl(
    const nlohmann::json& value,
    scenario::TraversalBudget& budget,
    std::size_t depth
) {
    check_budget(budget, depth, "scenario editor JSON value");
    if (value.is_null()) {
        return Value::make_null();
    }
    if (value.is_string()) {
        Value result = Value::make_scalar(value.get<std::string>());
        result.quoted = yaml_ambiguous_string(result.scalar);
        return result;
    }
    if (value.is_boolean()) {
        return Value::make_scalar(value.get<bool>() ? "true" : "false");
    }
    if (value.is_number()) {
        return Value::make_scalar(value.dump());
    }
    if (value.is_array()) {
        Value result = Value::make_sequence();
        result.sequence.reserve(value.size());
        for (const auto& item : value) {
            result.sequence.push_back(value_from_json_impl(item, budget, depth + 1));
        }
        return result;
    }
    if (value.is_object()) {
        if (value.size() == 1 && value.contains("$param") && value["$param"].is_string()) {
            return Value::make_parameter_reference(value["$param"].get<std::string>());
        }
        if (value.size() == 1 && value.contains("$alias") && value["$alias"].is_string()) {
            return Value::make_alias(value["$alias"].get<std::string>());
        }
        Value result = Value::make_mapping();
        for (const auto& [key, item] : value.items()) {
            check_budget(budget, depth, "scenario editor JSON value");
            result.mapping.emplace_back(key, value_from_json_impl(item, budget, depth + 1));
        }
        return result;
    }
    throw ScenarioEditorError("unsupported JSON value");
}

}  // namespace

nlohmann::json value_to_json(const Value& value) {
    scenario::TraversalBudget budget;
    return value_to_json_impl(value, budget, 0);
}

Value value_from_json(const nlohmann::json& value) {
    scenario::TraversalBudget budget;
    return value_from_json_impl(value, budget, 0);
}

}  // namespace divergencesplitter::scenario_editor

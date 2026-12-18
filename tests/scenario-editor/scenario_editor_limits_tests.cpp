#include "scenario_editor_test_helpers.hpp"

#include <string_view>

#include "divergencesplitter/scenario/limits.hpp"

using namespace divergencesplitter::test::scenario_editor_helpers;

namespace {

std::string indent(std::size_t depth) {
    return std::string(depth * 2, ' ');
}

std::string deep_mapping_scenario(std::size_t nesting) {
    std::string source =
        "schema_version: 2\n"
        "start_condition: {type: elapsed, duration: 1s}\n"
        "splits: []\n"
        "extra:\n";
    for (std::size_t depth = 0; depth < nesting; ++depth) {
        source += indent(depth + 1) + "level" + std::to_string(depth) + ":\n";
    }
    source += indent(nesting + 1) + "value: leaf\n";
    return source;
}

std::string deep_condition_scenario(std::size_t nesting) {
    std::string source = "schema_version: 2\nstart_condition:\n";
    for (std::size_t depth = 0; depth < nesting; ++depth) {
        source += indent(depth + 1) + "type: not\n";
        source += indent(depth + 1) + "condition:\n";
    }
    source += indent(nesting + 1) + "type: elapsed\n";
    source += indent(nesting + 1) + "duration: 1s\n";
    source += "splits: []\n";
    return source;
}

std::string wide_aliased_scenario(std::size_t fields, bool merge) {
    std::string source = "schema_version: 2\nbase: &base\n";
    for (std::size_t index = 0; index < fields; ++index) {
        source += "  field" + std::to_string(index) + ": 0\n";
    }
    if (merge) {
        source += "aliased:\n  <<: *base\n";
    } else {
        source += "aliased: *base\n";
    }
    source += "start_condition: {type: elapsed, duration: 1s}\nsplits: []\n";
    return source;
}

std::string deep_aliased_scenario(bool merge) {
    std::string source = "schema_version: 2\nbase: &base\n";
    for (std::size_t depth = 0; depth < 60; ++depth) {
        source += indent(depth + 1) + "level" + std::to_string(depth) + ":\n";
    }
    source += indent(61) + "leaf: 0\n";
    source += "deep:\n";
    for (std::size_t depth = 0; depth < 45; ++depth) {
        source += indent(depth + 1) + "level" + std::to_string(depth) + ":\n";
    }
    source += indent(46) + "aliased:";
    if (merge) {
        source += "\n" + indent(47) + "<<: *base\n";
    } else {
        source += " *base\n";
    }
    source += "start_condition: {type: elapsed, duration: 1s}\nsplits: []\n";
    return source;
}

std::string deep_keyed_aliased_scenario() {
    std::string source =
        "schema_version: 2\n"
        "metadata:\n"
        "  ? &key label\n"
        "  : value\n"
        "base: &base\n";
    for (std::size_t depth = 0; depth < 60; ++depth) {
        source += indent(depth + 1) + "level" + std::to_string(depth) + ":\n";
    }
    source += indent(61) + "leaf: 0\n";
    source += "deep:\n";
    for (std::size_t depth = 0; depth < 45; ++depth) {
        source += indent(depth + 1) + "level" + std::to_string(depth) + ":\n";
    }
    source += indent(46) + "aliased:\n";
    source += indent(47) + "? *key\n";
    source += indent(47) + ": *base\n";
    source += "start_condition: {type: elapsed, duration: 1s}\nsplits: []\n";
    return source;
}

std::string deeply_nested_later_document() {
    // Flow style keeps the fixture compact while making the discarded document
    // deep enough that recursive removal would exhaust the stack.
    constexpr std::size_t depth = 100'000;
    std::string source =
        "schema_version: 2\n"
        "start_condition: {type: elapsed, duration: 1s}\n"
        "splits: []\n"
        "---\n";
    source.append(depth, '[');
    source.append(depth, ']');
    source.push_back('\n');
    return source;
}

std::string wide_metadata_scenario(std::size_t fields) {
    std::string source =
        "schema_version: 2\n"
        "metadata:\n";
    for (std::size_t index = 0; index < fields; ++index) {
        source += "  field" + std::to_string(index) + ": 0\n";
    }
    source += "start_condition: {type: elapsed, duration: 1s}\nsplits: []\n";
    return source;
}

std::string deep_definition_chain_scenario(std::size_t definitions) {
    std::string source = "schema_version: 2\ndefinitions:\n  conditions:\n";
    source += "    c0:\n      condition: {type: elapsed, duration: 1s}\n";
    for (std::size_t index = 1; index < definitions; ++index) {
        source += "    c" + std::to_string(index) + ":\n";
        source += "      condition: {use: c" + std::to_string(index - 1) + "}\n";
    }
    source += "start_condition: {use: c" + std::to_string(definitions - 1) + "}\n";
    source += "splits: []\n";
    return source;
}

std::string deep_parameter_reference_scenario(std::size_t parameters) {
    std::string source =
        "schema_version: 2\n"
        "definitions:\n"
        "  conditions:\n"
        "    chained:\n"
        "      parameters:\n"
        "        p0: 1s\n";
    for (std::size_t index = 1; index < parameters; ++index) {
        source += "        p" + std::to_string(index) + ": {param: p"
            + std::to_string(index - 1) + "}\n";
    }
    source += "      condition:\n";
    source += "        type: elapsed\n";
    source += "        duration: {param: p" + std::to_string(parameters - 1) + "}\n";
    source += "start_condition: {use: chained}\n";
    source += "splits: []\n";
    return source;
}

ScenarioDocument expect_import_error(std::string_view source, std::string_view expected) {
    try {
        (void)import_scenario_yaml(source);
    } catch (const ScenarioEditorError& error) {
        EXPECT_NE(std::string_view{error.what()}.find(expected), std::string_view::npos)
            << error.what();
        throw;
    }
    ADD_FAILURE() << "expected ScenarioEditorError";
    return {};
}

const Value* find_extra_root(const ScenarioDocument& document, std::string_view key) {
    for (const auto& [name, value] : document.extra_root) {
        if (name == key) {
            return &value;
        }
    }
    return nullptr;
}

Value deeply_nested_value(std::size_t nesting) {
    Value value = Value::make_scalar("leaf");
    for (std::size_t depth = 0; depth < nesting; ++depth) {
        value = Value::make_mapping({
            {"level" + std::to_string(depth), std::move(value)},
        });
    }
    return value;
}

nlohmann::json deeply_nested_json(std::size_t nesting) {
    nlohmann::json value = "leaf";
    for (std::size_t depth = 0; depth < nesting; ++depth) {
        value = nlohmann::json::object({
            {"level" + std::to_string(depth), std::move(value)},
        });
    }
    return value;
}

}  // namespace

TEST(ScenarioEditorLimits, ImportRejectsDeeplyNestedMappings) {
    EXPECT_THROW(
        expect_import_error(
            deep_mapping_scenario(scenario::max_nesting_depth + 5),
            "maximum nesting depth"
        ),
        ScenarioEditorError
    );
}

TEST(ScenarioEditorLimits, ImportRejectsAliasAndMergeExpansionBeyondNodeBudget) {
    const std::size_t fields = scenario::max_traversal_nodes / 2 + 10;
    EXPECT_THROW(
        expect_import_error(
            wide_aliased_scenario(fields, false),
            "maximum traversal node budget"
        ),
        ScenarioEditorError
    );
    EXPECT_THROW(
        expect_import_error(
            wide_aliased_scenario(fields, true),
            "maximum traversal node budget"
        ),
        ScenarioEditorError
    );
}

TEST(ScenarioEditorLimits, ImportRejectsAliasAndMergeExpansionBeyondDepthLimit) {
    EXPECT_THROW(
        expect_import_error(
            deep_aliased_scenario(false),
            "maximum nesting depth"
        ),
        ScenarioEditorError
    );
    EXPECT_THROW(
        expect_import_error(
            deep_aliased_scenario(true),
            "maximum nesting depth"
        ),
        ScenarioEditorError
    );
}

TEST(ScenarioEditorLimits, ImportRejectsKeyAndValueAliasExpansionBeyondDepthLimit) {
    EXPECT_THROW(
        expect_import_error(
            deep_keyed_aliased_scenario(),
            "scenario YAML after alias expansion exceeds the maximum nesting depth"
        ),
        ScenarioEditorError
    );
}

TEST(ScenarioEditorLimits, ImportPreservesAliasBindingsAcrossAnchorRedefinition) {
    const auto document = import_scenario_yaml(R"(
schema_version: 2
first: &base
  value: 1
shared: &shared
  reference: *base
second: &base
  reference: *shared
selected: *shared
start_condition: {type: elapsed, duration: 1s}
splits: []
)");
    const Value* selected = find_extra_root(document, "selected");
    ASSERT_NE(selected, nullptr);
    ASSERT_TRUE(selected->is_mapping());
    const Value* reference = selected->find("reference");
    ASSERT_NE(reference, nullptr);
    ASSERT_TRUE(reference->is_mapping());
    const Value* value = reference->find("value");
    ASSERT_NE(value, nullptr);
    ASSERT_TRUE(value->is_scalar());
    EXPECT_EQ(value->scalar, "1");
}

TEST(ScenarioEditorLimits, ImportAcceptsAliasToScalarKeyAnchor) {
    const auto document = import_scenario_yaml(R"(
schema_version: 2
metadata:
  ? &key label
  : value
  alias: *key
start_condition: {type: elapsed, duration: 1s}
splits: []
)");
    const Value* metadata = find_extra_root(document, "metadata");
    ASSERT_NE(metadata, nullptr);
    ASSERT_TRUE(metadata->is_mapping());
    const Value* alias = metadata->find("alias");
    ASSERT_NE(alias, nullptr);
    ASSERT_TRUE(alias->is_scalar());
    EXPECT_EQ(alias->scalar, "label");
}

TEST(ScenarioEditorLimits, ImportRejectsDeepConditionsAndParameterExpansion) {
    EXPECT_THROW(
        expect_import_error(
            deep_condition_scenario(scenario::max_nesting_depth + 5),
            "maximum nesting depth"
        ),
        ScenarioEditorError
    );
    EXPECT_THROW(
        expect_import_error(
            deep_definition_chain_scenario(scenario::max_nesting_depth + 5),
            "maximum nesting depth"
        ),
        ScenarioEditorError
    );
    EXPECT_THROW(
        expect_import_error(
            deep_parameter_reference_scenario(scenario::max_nesting_depth + 5),
            "maximum nesting depth"
        ),
        ScenarioEditorError
    );
}

TEST(ScenarioEditorLimits, ImportAcceptsNestedConditionsBelowTheDepthLimit) {
    EXPECT_NO_THROW((void)import_scenario_yaml(deep_condition_scenario(60)));
}

TEST(ScenarioEditorLimits, ImportIgnoresDeeplyNestedLaterDocuments) {
    EXPECT_NO_THROW((void)import_scenario_yaml(deeply_nested_later_document()));
}

TEST(ScenarioEditorLimits, EditorStateSerializesAcceptedWideMetadataMapping) {
    EditorSession session = new_editor_session();
    session.document = import_scenario_yaml(wide_metadata_scenario(5'000));
    const auto state = editor_state_json(session);
    EXPECT_EQ(state["document"]["extra_root"]["metadata"].size(), 5'000U);
}

TEST(ScenarioEditorLimits, SchemaValidationRejectsDeepConditions) {
    Value condition = Value::make_mapping({
        {"type", Value::make_scalar("elapsed")},
        {"duration", Value::make_scalar("1s")},
    });
    for (std::size_t depth = 0; depth < scenario::max_nesting_depth + 5; ++depth) {
        condition = Value::make_mapping({
            {"type", Value::make_scalar("not")},
            {"condition", std::move(condition)},
        });
    }

    EXPECT_THROW(validate_condition_schema(condition), ScenarioEditorError);
}

TEST(ScenarioEditorLimits, JsonConversionRejectsExcessiveDepthAndNodeBudget) {
    EXPECT_THROW(
        value_to_json(deeply_nested_value(scenario::max_nesting_depth + 5)),
        ScenarioEditorError
    );
    EXPECT_THROW(
        value_from_json(deeply_nested_json(scenario::max_nesting_depth + 5)),
        ScenarioEditorError
    );

    Value wide = Value::make_mapping();
    wide.mapping.reserve(scenario::max_traversal_nodes + 1);
    for (std::size_t index = 0; index <= scenario::max_traversal_nodes; ++index) {
        wide.mapping.emplace_back(
            "field" + std::to_string(index),
            Value::make_scalar("0")
        );
    }
    EXPECT_THROW(value_to_json(wide), ScenarioEditorError);
}

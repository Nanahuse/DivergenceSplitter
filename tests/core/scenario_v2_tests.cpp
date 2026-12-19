#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <string>
#include <string_view>

#include "divergencesplitter/scenario/limits.hpp"
#include "divergencesplitter/scenario/scenario.hpp"
#include "divergencesplitter/scenario/v2.hpp"
#include "test_filesystem.hpp"

using namespace divergencesplitter;

namespace {

using namespace std::chrono_literals;
using divergencesplitter::test::TemporaryDirectory;
using divergencesplitter::test::write_text;

FrameContext frame_at(std::chrono::nanoseconds time, const cv::Mat& image) {
    const MonotonicTime timestamp{time.count()};
    return FrameContext{Frame{image, timestamp}, timestamp};
}

void expect_elapsed(const ConditionPtr& condition, std::chrono::nanoseconds duration) {
    ASSERT_TRUE(condition);
    const cv::Mat image(1, 1, CV_8UC3, cv::Scalar::all(0));
    auto first = frame_at(0s, image);
    auto before = frame_at(duration - 1ms, image);
    auto at = frame_at(duration, image);
    EXPECT_EQ(condition->evaluate(first), false);
    EXPECT_EQ(condition->evaluate(before), false);
    EXPECT_EQ(condition->evaluate(at), true);
}

std::filesystem::path write_scenario(
    TemporaryDirectory& directory,
    std::string_view text
) {
    const auto path = directory.path() / "scenario.yaml";
    write_text(path, text);
    return path;
}

void expect_load_error(
    const std::filesystem::path& path,
    std::string_view expected,
    ScenarioErrorKind kind = ScenarioErrorKind::schema
) {
    try {
        (void)load_scenario(path);
        FAIL() << "expected ScenarioLoadError";
    } catch (const ScenarioLoadError& error) {
        EXPECT_EQ(error.kind(), kind) << error.what();
        EXPECT_NE(std::string_view{error.what()}.find(expected), std::string_view::npos)
            << error.what();
    }
}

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

std::string wide_mapping_scenario(std::size_t fields) {
    std::string source =
        "schema_version: 2\n"
        "start_condition: {type: elapsed, duration: 1s}\n"
        "splits: []\n"
        "extra:\n";
    for (std::size_t index = 0; index < fields; ++index) {
        source += "  field" + std::to_string(index) + ": 0\n";
    }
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

}  // namespace

TEST(ScenarioV2, ResolvesDefaultsWithAndNestedDefinitions) {
    TemporaryDirectory directory;
    const auto path = write_scenario(directory, R"(
schema_version: 2

definitions:
  detectors:
    green:
      parameters:
        lower: [0, 100, 0]
        upper: [100, 255, 100]
      detector:
        type: color_range
        lower: {param: lower}
        upper: {param: upper}
  conditions:
    finish:
      parameters:
        score: 0.9
        lower: [0, 120, 0]
      condition:
        type: detected
        minimum_score: {param: score}
        detector:
          use: green
          with:
            lower: {param: lower}

start_condition:
  use: finish
  with:
    score: 0.75
    lower: [0, 140, 0]
splits: []
)");
    const auto loaded = load_scenario(path);
    ASSERT_TRUE(loaded.scenario.start_condition);
    cv::Mat image(1, 4, CV_8UC3, cv::Scalar{0, 140, 0});
    image.at<cv::Vec3b>(0, 0) = {101, 140, 0};
    auto at_minimum = frame_at(0s, image);
    EXPECT_EQ(loaded.scenario.start_condition->evaluate(at_minimum), true);

    cv::Mat below = image.clone();
    below.at<cv::Vec3b>(0, 1) = {0, 139, 0};
    auto below_minimum = frame_at(1ms, below);
    EXPECT_EQ(loaded.scenario.start_condition->evaluate(below_minimum), false);
}

TEST(ScenarioV2, DefinitionOrderDoesNotMatter) {
    TemporaryDirectory directory;
    const auto path = write_scenario(directory, R"(
schema_version: 2
definitions:
  conditions:
    outer:
      condition:
        use: inner
    inner:
      parameters:
        duration: 1s
      condition:
        type: elapsed
        duration: {param: duration}
start_condition:
  use: outer
splits: []
)");
    const auto loaded = load_scenario(path);
    expect_elapsed(loaded.scenario.start_condition, 1s);
}

TEST(ScenarioV2, ASharedSplitConditionStartsItsOwnTimer) {
    TemporaryDirectory directory;
    const auto path = write_scenario(directory, R"(
schema_version: 2
definitions:
  conditions:
    wait:
      condition:
        type: elapsed
        duration: 2s
start_condition:
  use: wait
splits:
  - rules:
      - condition:
          use: wait
        action: split
)");
    const auto loaded = load_scenario(path);
    ASSERT_TRUE(loaded.scenario.start_condition);
    ASSERT_EQ(loaded.scenario.splits.size(), 1U);
    ASSERT_TRUE(loaded.scenario.splits[0]);
    ASSERT_EQ(loaded.scenario.splits[0]->size(), 1U);
    const auto& rule = loaded.scenario.splits[0]->at(0);
    const cv::Mat image(1, 1, CV_8UC3, cv::Scalar::all(0));
    auto first = frame_at(0s, image);
    auto second = frame_at(2s, image);
    auto third = frame_at(4s, image);
    EXPECT_EQ(loaded.scenario.start_condition->evaluate(first), false);
    EXPECT_EQ(loaded.scenario.start_condition->evaluate(second), true);
    EXPECT_EQ(rule->evaluate(second), std::nullopt);
    EXPECT_EQ(rule->evaluate(third), (Action{ActionOperation::split}));
}

TEST(ScenarioV2, RejectsUnknownDefinitionsParametersAndTypeMismatches) {
    TemporaryDirectory directory;
    expect_load_error(
        write_scenario(directory, R"(
schema_version: 2
start_condition: {use: missing}
splits: []
)"),
        "definition was not found"
    );
    expect_load_error(
        write_scenario(directory, R"(
schema_version: 2
definitions:
  conditions:
    wait:
      parameters:
        duration: 1s
      condition:
        type: elapsed
        duration: {param: duration}
start_condition:
  use: wait
  with:
    unknown: 2s
splits: []
)"),
        "unknown parameter"
    );
    expect_load_error(
        write_scenario(directory, R"(
schema_version: 2
definitions:
  detectors:
    bright:
      detector:
        type: mean_brightness
start_condition:
  use: bright
splits: []
)"),
        "detector definition"
    );
    expect_load_error(
        write_scenario(directory, R"(
schema_version: 2
definitions:
  conditions:
    wait:
      condition:
        type: detected
        minimum_score: 0.5
        detector:
          use: wait
start_condition:
  use: wait
splits: []
)"),
        "condition definition"
    );
    expect_load_error(
        write_scenario(directory, R"(
schema_version: 2
start_condition:
  type: elapsed
  duration: {param: missing}
splits: []
)"),
        "parameter is not defined"
    );
}

TEST(ScenarioV2, RejectsDefinitionAndParameterCycles) {
    TemporaryDirectory directory;
    expect_load_error(
        write_scenario(directory, R"(
schema_version: 2
definitions:
  conditions:
    first:
      condition:
        use: second
    second:
      condition:
        use: first
start_condition:
  use: first
splits: []
)"),
        "cyclic condition definition"
    );
    expect_load_error(
        write_scenario(directory, R"(
schema_version: 2
definitions:
  conditions:
    wait:
      parameters:
        first: {param: second}
        second: {param: first}
      condition:
        type: elapsed
        duration: {param: first}
start_condition:
  use: wait
splits: []
)"),
        "cyclic parameter reference"
    );
}

TEST(ScenarioV2, ExtendsCanNestDetectorParametersPerUsage) {
    TemporaryDirectory directory;
    const auto path = write_scenario(directory, R"(
schema_version: 2
definitions:
  detectors:
    mixed:
      parameters:
        lower: [0, 100, 0]
      detector:
        type: color_range
        lower: {param: lower}
        upper: [120, 255, 120]
  conditions:
    frame:
      parameters:
        lower: [0, 110, 0]
      condition:
        type: detected
        minimum_score: 0.8
        detector:
          use: mixed
          with:
            lower: {param: lower}
start_condition:
  use: frame
  with:
    lower: [0, 130, 0]
splits: []
)");
    const auto loaded = load_scenario(path);
    ASSERT_TRUE(loaded.scenario.start_condition);
    auto below = frame_at(0s, cv::Mat(1, 1, CV_8UC3, cv::Scalar{0, 129, 0}));
    auto at = frame_at(1ms, cv::Mat(1, 1, CV_8UC3, cv::Scalar{0, 130, 0}));
    EXPECT_EQ(loaded.scenario.start_condition->evaluate(below), false);
    EXPECT_EQ(loaded.scenario.start_condition->evaluate(at), true);
}

TEST(ScenarioV2, LegacyScenariosStillLoad) {
    TemporaryDirectory directory;
    const auto path = write_scenario(directory, R"(
start_condition:
  type: elapsed
  duration: 1s
splits: []
)");
    const auto loaded = load_scenario(path);
    expect_elapsed(loaded.scenario.start_condition, 1s);
}

TEST(ScenarioV2, LegacyAndV2StartAndSplitOnTheSameInputs) {
    TemporaryDirectory legacy_directory;
    const auto legacy = write_scenario(legacy_directory, R"(
start_condition:
  type: detected
  minimum_score: 0.5
  detector:
    type: color_range
    lower: [0, 100, 0]
    upper: [100, 255, 100]
splits:
  - rules:
      - condition:
          type: elapsed
          duration: 5s
        action: split
)");
    TemporaryDirectory v2_directory;
    const auto v2 = write_scenario(v2_directory, R"(
schema_version: 2
definitions:
  conditions:
    main:
      parameters:
        lower: [0, 100, 0]
      condition:
        type: detected
        minimum_score: 0.5
        detector:
          type: color_range
          lower: {param: lower}
          upper: [100, 255, 100]
start_condition:
  use: main
splits:
  - rules:
      - condition:
          type: elapsed
          duration: 5s
        action: split
)");
    for (const auto& path : {legacy, v2}) {
        SCOPED_TRACE(path.string());
        const auto loaded = load_scenario(path);
        ASSERT_TRUE(loaded.scenario.start_condition);
        ASSERT_EQ(loaded.scenario.splits.size(), 1U);
        ASSERT_TRUE(loaded.scenario.splits[0]);
        ASSERT_EQ(loaded.scenario.splits[0]->size(), 1U);
        const auto& rule = loaded.scenario.splits[0]->at(0);
        const cv::Mat green(1, 1, CV_8UC3, cv::Scalar{0, 128, 0});
        const cv::Mat dark(1, 1, CV_8UC3, cv::Scalar::all(0));
        auto before_start = frame_at(0s, dark);
        auto start = frame_at(1s, green);
        auto before_split = frame_at(5999ms, dark);
        auto split = frame_at(6s, dark);
        EXPECT_EQ(loaded.scenario.start_condition->evaluate(before_start), false);
        EXPECT_EQ(loaded.scenario.start_condition->evaluate(start), true);
        EXPECT_EQ(rule->evaluate(start), std::nullopt);
        EXPECT_EQ(rule->evaluate(before_split), std::nullopt);
        EXPECT_EQ(rule->evaluate(split), (Action{ActionOperation::split}));
    }
}

TEST(ScenarioV2, AcceptsUtf8Bom) {
    TemporaryDirectory directory;
    const auto path = write_scenario(directory, "\xEF\xBB\xBFschema_version: 2\nstart_condition: {type: elapsed, duration: 1s}\nsplits: []\n");
    const auto loaded = load_scenario(path);
    expect_elapsed(loaded.scenario.start_condition, 1s);
}

TEST(ScenarioV2, NullTimeLimitAllowsASequenceToCompleteAfterTheOverrideExpires) {
    TemporaryDirectory directory;
    const auto path = write_scenario(directory, R"(
schema_version: 2
definitions:
  conditions:
    sequence:
      parameters:
        within_value: null
      condition:
        type: then
        within: {param: within_value}
        conditions:
          - type: detected
            detector: {type: mean_brightness}
            minimum_score: 0.8
          - type: detected
            detector: {type: mean_brightness}
            minimum_score: 0.3
start_condition:
  use: sequence
  with:
    within_value: 3s
splits:
  - rules:
      - condition:
          use: sequence
        action: split
)");
    const auto loaded = load_scenario(path);
    ASSERT_TRUE(loaded.scenario.start_condition);
    ASSERT_EQ(loaded.scenario.splits.size(), 1U);
    ASSERT_TRUE(loaded.scenario.splits[0]);
    ASSERT_EQ(loaded.scenario.splits[0]->size(), 1U);
    const auto& rule = loaded.scenario.splits[0]->at(0);
    auto bright = frame_at(0s, cv::Mat(1, 1, CV_8UC3, cv::Scalar::all(255)));
    auto dim = frame_at(4s, cv::Mat(1, 1, CV_8UC3, cv::Scalar::all(128)));
    EXPECT_EQ(loaded.scenario.start_condition->evaluate(bright), false);
    EXPECT_EQ(rule->evaluate(bright), std::nullopt);
    EXPECT_EQ(loaded.scenario.start_condition->evaluate(dim), false);
    EXPECT_EQ(rule->evaluate(dim), (Action{ActionOperation::split}));
}

TEST(ScenarioV2, RejectsDeepMappingsConditionsAndParameterExpansion) {
    TemporaryDirectory directory;

    expect_load_error(
        write_scenario(directory, deep_mapping_scenario(scenario::max_nesting_depth + 5)),
        "maximum nesting depth"
    );
    expect_load_error(
        write_scenario(directory, deep_condition_scenario(scenario::max_nesting_depth + 5)),
        "maximum nesting depth"
    );
    expect_load_error(
        write_scenario(
            directory,
            deep_definition_chain_scenario(scenario::max_nesting_depth + 5)
        ),
        "maximum nesting depth"
    );
    expect_load_error(
        write_scenario(
            directory,
            deep_parameter_reference_scenario(scenario::max_nesting_depth + 5)
        ),
        "maximum nesting depth"
    );
}

TEST(ScenarioV2, RejectsDocumentsThatExceedTheTraversalNodeBudget) {
    TemporaryDirectory directory;
    expect_load_error(
        write_scenario(
            directory,
            wide_mapping_scenario(scenario::max_traversal_nodes + 1)
        ),
        "maximum traversal node budget"
    );
}

TEST(ScenarioV2, RejectsAliasAndMergeExpansionBeyondNodeBudget) {
    TemporaryDirectory directory;
    const std::size_t fields = scenario::max_traversal_nodes / 2 + 10;
    expect_load_error(
        write_scenario(directory, wide_aliased_scenario(fields, false)),
        "maximum traversal node budget"
    );
    expect_load_error(
        write_scenario(directory, wide_aliased_scenario(fields, true)),
        "maximum traversal node budget"
    );
}

TEST(ScenarioV2, RejectsAliasAndMergeExpansionBeyondDepthLimit) {
    TemporaryDirectory directory;
    expect_load_error(
        write_scenario(directory, deep_aliased_scenario(false)),
        "maximum nesting depth"
    );
    expect_load_error(
        write_scenario(directory, deep_aliased_scenario(true)),
        "maximum nesting depth"
    );
}

TEST(ScenarioV2, RejectsKeyAndValueAliasExpansionBeyondDepthLimit) {
    TemporaryDirectory directory;
    expect_load_error(
        write_scenario(directory, deep_keyed_aliased_scenario()),
        "scenario YAML after alias expansion exceeds the maximum nesting depth"
    );
}

TEST(ScenarioV2, PreservesAliasBindingsAcrossAnchorRedefinition) {
    TemporaryDirectory directory;
    const auto loaded = load_scenario(write_scenario(directory, R"(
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
)"));
    ASSERT_TRUE(loaded.scenario.start_condition);
}

TEST(ScenarioV2, AcceptsAliasToScalarKeyAnchor) {
    TemporaryDirectory directory;
    const auto loaded = load_scenario(write_scenario(directory, R"(
schema_version: 2
metadata:
  ? &key label
  : value
  alias: *key
start_condition: {type: elapsed, duration: 1s}
splits: []
)"));
    ASSERT_TRUE(loaded.scenario.start_condition);
}

TEST(ScenarioV2, AcceptsNestedConditionsBelowTheDepthLimit) {
    TemporaryDirectory directory;
    const auto loaded = load_scenario(
        write_scenario(directory, deep_condition_scenario(60))
    );
    ASSERT_TRUE(loaded.scenario.start_condition);
}

TEST(ScenarioV2, IgnoresDeeplyNestedLaterDocuments) {
    TemporaryDirectory directory;
    const auto loaded = load_scenario(
        write_scenario(directory, deeply_nested_later_document())
    );
    ASSERT_TRUE(loaded.scenario.start_condition);
}

TEST(ScenarioV2, ParsesSharedDefinitionsFileAndMergesDefinitions) {
    using namespace divergencesplitter::scenario;
    const Value shared_root = Value::make_mapping({
        {"schema_version", Value::make_scalar("2")},
        {"definitions", Value::make_mapping({
            {"conditions", Value::make_mapping({
                {"remote", Value::make_mapping({
                    {"condition", Value::make_mapping({
                        {"type", Value::make_scalar("elapsed")},
                        {"duration", Value::make_scalar("1s")},
                    })},
                })},
            })},
            {"detectors", Value::make_mapping({
                {"remote_green", Value::make_mapping({
                    {"detector", Value::make_mapping({
                        {"type", Value::make_scalar("color_range")},
                        {"lower", Value::make_sequence({
                            Value::make_scalar("0"),
                            Value::make_scalar("120"),
                            Value::make_scalar("0"),
                        })},
                        {"upper", Value::make_sequence({
                            Value::make_scalar("100"),
                            Value::make_scalar("255"),
                            Value::make_scalar("100"),
                        })},
                    })},
                })},
            })},
        })},
    });
    const auto external = v2::parse_shared_definitions(shared_root);
    ASSERT_EQ(external.conditions.size(), 1U);
    EXPECT_EQ(external.conditions[0].name, "remote");
    ASSERT_EQ(external.detectors.size(), 1U);
    EXPECT_EQ(external.detectors[0].name, "remote_green");

    v2::Definitions local;
    local.conditions.push_back(v2::SharedCondition{
        "local",
        {},
        Value::make_mapping({
            {"type", Value::make_scalar("elapsed")},
            {"duration", Value::make_scalar("2s")},
        }),
    });
    const auto merged = v2::merge_definitions(local, external);
    ASSERT_EQ(merged.conditions.size(), 2U);
    ASSERT_EQ(merged.detectors.size(), 1U);
    EXPECT_EQ(merged.conditions[0].name, "local");
    EXPECT_EQ(merged.conditions[1].name, "remote");

    v2::Definitions duplicate;
    duplicate.conditions.push_back(external.conditions[0]);
    try {
        (void)v2::merge_definitions(duplicate, external);
        FAIL() << "expected duplicate condition definition error";
    } catch (const std::exception& error) {
        EXPECT_NE(
            std::string_view{error.what()}.find("condition definition is duplicated: remote"),
            std::string_view::npos
        ) << error.what();
    }

    v2::Definitions duplicate_detectors;
    duplicate_detectors.detectors.push_back(external.detectors[0]);
    try {
        (void)v2::merge_definitions(duplicate_detectors, external);
        FAIL() << "expected duplicate detector definition error";
    } catch (const std::exception& error) {
        EXPECT_NE(
            std::string_view{error.what()}.find("detector definition is duplicated: remote_green"),
            std::string_view::npos
        ) << error.what();
    }
}

TEST(ScenarioV2, ParseSharedDefinitionsRejectsInvalidRoots) {
    using namespace divergencesplitter::scenario;
    const auto expect_error = [](const Value& root, std::string_view expected) {
        try {
            (void)v2::parse_shared_definitions(root);
            FAIL() << "expected shared definitions error";
        } catch (const std::exception& error) {
            EXPECT_NE(
                std::string_view{error.what()}.find(expected),
                std::string_view::npos
            ) << error.what();
        }
    };

    expect_error(
        Value::make_mapping({
            {"schema_version", Value::make_scalar("2")},
            {"shared_definitions", Value::make_scalar("other.yaml")},
            {"definitions", Value::make_mapping()},
        }),
        "cannot reference another shared definitions file"
    );
    expect_error(
        Value::make_mapping({
            {"schema_version", Value::make_scalar("2")},
            {"start_condition", Value::make_scalar("1s")},
            {"definitions", Value::make_mapping()},
        }),
        "unknown field"
    );
    expect_error(
        Value::make_mapping({
            {"schema_version", Value::make_scalar("1")},
            {"definitions", Value::make_mapping()},
        }),
        "schema_version must be 2"
    );
    expect_error(
        Value::make_mapping({
            {"schema_version", Value::make_scalar("2")},
        }),
        "must contain definitions"
    );
    expect_error(
        Value::make_mapping({
            {"definitions", Value::make_mapping()},
        }),
        "schema_version is required"
    );
}

TEST(ScenarioV2, ValidateDocumentRejectsExternalDefinitionsUsingLocalDefinitions) {
    using namespace divergencesplitter::scenario;
    v2::Document document;
    document.definitions.conditions.push_back(v2::SharedCondition{
        "local_only",
        {},
        Value::make_mapping({
            {"type", Value::make_scalar("elapsed")},
            {"duration", Value::make_scalar("1s")},
        }),
    });
    document.external_definitions.conditions.push_back(v2::SharedCondition{
        "remote",
        {},
        Value::make_mapping({{"use", Value::make_scalar("local_only")}}),
    });
    document.start_condition = Value::make_mapping({{"use", Value::make_scalar("remote")}});
    document.splits = Value::make_sequence();
    try {
        v2::validate_document(document);
        FAIL() << "expected external definition validation error";
    } catch (const std::exception& error) {
        EXPECT_NE(
            std::string_view{error.what()}.find("condition definition was not found: local_only"),
            std::string_view::npos
        ) << error.what();
    }
}

TEST(ScenarioV2, ResolvesExternalDefinitionsAndOverrides) {
    TemporaryDirectory directory;
    write_text(directory.path() / "shared.yaml", R"(
schema_version: 2
definitions:
  detectors:
    green:
      parameters:
        lower: [0, 100, 0]
        upper: [100, 255, 100]
      detector:
        type: color_range
        lower: {param: lower}
        upper: {param: upper}
  conditions:
    finish:
      parameters:
        score: 0.9
        lower: [0, 120, 0]
      condition:
        type: detected
        minimum_score: {param: score}
        detector:
          use: green
          with:
            lower: {param: lower}
)");
    const auto loaded = load_scenario(write_scenario(directory, R"(
schema_version: 2
shared_definitions: shared.yaml
start_condition:
  use: finish
  with:
    score: 0.75
    lower: [0, 140, 0]
splits: []
)"));
    ASSERT_TRUE(loaded.scenario.start_condition);
    cv::Mat image(1, 4, CV_8UC3, cv::Scalar{0, 140, 0});
    image.at<cv::Vec3b>(0, 0) = {101, 140, 0};
    auto at_start = frame_at(0s, image);
    EXPECT_EQ(loaded.scenario.start_condition->evaluate(at_start), true);
    cv::Mat below = image.clone();
    below.at<cv::Vec3b>(0, 1) = {0, 139, 0};
    auto later = frame_at(1ms, below);
    EXPECT_EQ(loaded.scenario.start_condition->evaluate(later), false);
}

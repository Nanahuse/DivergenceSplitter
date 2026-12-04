#include "scenario_editor_test_helpers.hpp"

using namespace divergencesplitter::test::scenario_editor_helpers;

TEST(ScenarioEditorV2, ImportsDefinitionsParametersAndUses) {
    auto document = import_scenario_yaml(R"(
schema_version: 2
definitions:
  conditions:
    wait:
      parameters:
        wait_duration: 1s
      condition:
        type: elapsed
        duration: {param: wait_duration}
start_condition:
  use: wait
  with:
    wait_duration: 2s
splits: []
)");
    ASSERT_EQ(document.definitions.conditions.size(), 1U);
    EXPECT_EQ(document.definitions.conditions[0].name, "wait");
    ASSERT_EQ(document.definitions.conditions[0].parameters.size(), 1U);
    EXPECT_EQ(document.definitions.conditions[0].parameters[0].name, "wait_duration");
    ASSERT_TRUE(document.start_condition.has_value());
    EXPECT_TRUE(document.start_condition->is_shared_use());
    EXPECT_EQ(document.start_condition->use_name(), "wait");
    const auto resolved = resolved_condition(document, document.start_condition->value);
    EXPECT_EQ(scalar_setting(resolved, "duration"), "2s");
}

TEST(ScenarioEditorV2, ExportPreservesSharedUsageAndRunsWithTheOverriddenDuration) {
    TemporaryDirectory directory;
    const auto path = directory.path() / "scenario.yaml";
    write_text(path, R"(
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
    duration: 3s
splits: []
)");
    const auto document = load_scenario_document(path);
    const auto exported = export_scenario_yaml(document);
    const auto exported_path = directory.path() / "exported.yaml";
    write_text(exported_path, exported);

    const auto reloaded = load_scenario_document(exported_path);
    const auto* definition = find_condition_definition(reloaded, "wait");
    ASSERT_NE(definition, nullptr);
    ASSERT_TRUE(reloaded.start_condition);
    EXPECT_EQ(reloaded.start_condition->use_name(), "wait");
    const auto& parameter = require_setting(definition->condition, "duration");
    ASSERT_TRUE(parameter.is_parameter_reference());
    EXPECT_EQ(parameter.scalar, "duration");

    const auto loaded = load_scenario(exported_path);
    ASSERT_TRUE(loaded.scenario.start_condition);
    using namespace std::chrono_literals;
    const cv::Mat image(1, 1, CV_8UC3, cv::Scalar::all(0));
    const auto evaluate_at = [&](std::chrono::nanoseconds time) {
        const MonotonicTime timestamp{time.count()};
        FrameContext context{Frame{image, timestamp}, timestamp};
        return loaded.scenario.start_condition->evaluate(context);
    };
    EXPECT_EQ(evaluate_at(0s), false);
    EXPECT_EQ(evaluate_at(2999ms), false);
    EXPECT_EQ(evaluate_at(3s), true);
}



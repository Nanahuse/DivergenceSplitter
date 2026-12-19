#include <gtest/gtest.h>

#include <string>
#include <utility>

#include <nlohmann/json.hpp>

#include "divergencesplitter/text.hpp"
#include "scenario_builder_test_helpers.hpp"

namespace {

using namespace divergencesplitter::test::scenario_builder_helpers;
using divergencesplitter::scenario_builder::error_message;
using divergencesplitter::scenario_builder::prepare_response;

TEST(ScenarioEditorBridge, ReadyPublishesStateAndRequestsSmokeExit) {
    Harness smoke({}, true);
    const auto result = smoke.send(json{{"type", "ready"}});
    ASSERT_EQ(result.messages.size(), 1U);
    EXPECT_EQ(result.messages[0]["type"], "state");
    EXPECT_FALSE(result.messages[0]["document"]["dirty"].get<bool>());
    EXPECT_TRUE(result.messages[0]["workspace"].is_null());
    ASSERT_TRUE(result.exit_code.has_value());
    EXPECT_EQ(*result.exit_code, 0);
    EXPECT_FALSE(result.title.has_value());

    Harness interactive;
    const auto interactive_result = interactive.send(json{{"type", "ready"}});
    ASSERT_EQ(interactive_result.messages.size(), 1U);
    EXPECT_FALSE(interactive_result.exit_code.has_value());
}

TEST(ScenarioEditorBridge, ErrorMessageBuildsScopedErrors) {
    const json plain = error_message("could not open");
    EXPECT_EQ(plain["type"], "error");
    EXPECT_EQ(plain["message"], "could not open");
    EXPECT_FALSE(plain.contains("scope"));

    const json state = error_message("could not list workspace assets", true);
    EXPECT_EQ(state["type"], "error");
    EXPECT_EQ(state["message"], "could not list workspace assets");
    EXPECT_EQ(state["scope"], "state");
}

TEST(ScenarioEditorBridge, ResponseSerializationConvertsInvalidUtf8ToError) {
    ScenarioBuilderBridgeResult response;
    response.messages.push_back(json{
        {"type", "state"},
        {"extra_root", json{{"memo", std::string{"\x81\x40", 2}}}},
    });
    response.title = "Scenario Builder - cp932.yaml";
    response.exit_code = 0;

    const auto prepared = prepare_response(std::move(response));
    ASSERT_EQ(prepared.messages.size(), 1U);
    const auto message = json::parse(prepared.messages[0]);
    EXPECT_EQ(message["type"], "error");
    EXPECT_FALSE(message["message"].get<std::string>().empty());
    ASSERT_TRUE(prepared.title.has_value());
    EXPECT_EQ(*prepared.title, "Scenario Builder - cp932.yaml");
    ASSERT_TRUE(prepared.exit_code.has_value());
    EXPECT_EQ(*prepared.exit_code, 0);
}

TEST(ScenarioEditorBridge, ResponseSerializationKeepsMessagesAfterInvalidUtf8) {
    ScenarioBuilderBridgeResult response;
    response.messages.push_back(json{
        {"type", "state"},
        {"extra_root", json{{"memo", std::string{"\x81\x40", 2}}}},
    });
    response.messages.push_back(json{
        {"type", "assetAdded"},
        {"asset", "Asset/source.png"},
    });

    const auto prepared = prepare_response(std::move(response));
    ASSERT_EQ(prepared.messages.size(), 2U);
    const auto error = json::parse(prepared.messages[0]);
    EXPECT_EQ(error["type"], "error");
    EXPECT_EQ(error["scope"], "state");
    EXPECT_FALSE(error["message"].get<std::string>().empty());
    const auto added = json::parse(prepared.messages[1]);
    EXPECT_EQ(added["type"], "assetAdded");
    EXPECT_EQ(added["asset"], "Asset/source.png");
}

TEST(ScenarioEditorBridge, ResponseSerializationPreservesRequestIdForErrors) {
    ScenarioBuilderBridgeResult response;
    response.messages.push_back(json{
        {"type", "state"},
        {"requestId", 37},
        {"extra_root", json{{"memo", std::string{"\x81\x40", 2}}}},
    });

    const auto prepared = prepare_response(std::move(response));
    ASSERT_EQ(prepared.messages.size(), 1U);
    const auto error = json::parse(prepared.messages[0]);
    EXPECT_EQ(error["type"], "error");
    EXPECT_EQ(error["scope"], "state");
    EXPECT_EQ(error["requestId"], 37);
}

TEST(ScenarioEditorBridge, NativeDiagnosticsFallbackOnMalformedUtf8) {
    const std::string malformed{"\x81\x40", 2};
    EXPECT_EQ(
        divergencesplitter::to_wide_strict(malformed, L"invalid UTF-8"),
        L"invalid UTF-8"
    );
    EXPECT_EQ(
        divergencesplitter::to_wide_strict(
            "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E",
            L"invalid UTF-8"
        ),
        L"\u65E5\u672C\u8A9E"
    );
    EXPECT_EQ(
        divergencesplitter::to_wide_strict("valid diagnostic", L"invalid UTF-8"),
        L"valid diagnostic"
    );
}

TEST(ScenarioEditorBridge, CommandCommitsOnlyWhenValid) {
    Harness harness;
    const auto accepted = harness.send(json{
        {"type", "command"},
        {"command", json{
            {"type", "set_value"},
            {"path", json::array({"start_condition", "duration"})},
            {"value", "3s"},
        }},
    });
    ASSERT_EQ(accepted.messages.size(), 1U);
    EXPECT_EQ(accepted.messages[0]["type"], "state");
    EXPECT_EQ(accepted.messages[0]["document"]["start_condition"]["duration"], "3s");
    EXPECT_TRUE(accepted.messages[0]["document"]["dirty"].get<bool>());
    ASSERT_TRUE(accepted.title.has_value());
    EXPECT_EQ(*accepted.title, "Scenario Builder - Untitled *");
    EXPECT_EQ(harness.application.state()["document"]["start_condition"]["duration"], "3s");

    const auto rejected = harness.send(json{
        {"type", "command"},
        {"command", json{{"type", "not_a_command"}}},
    });
    ASSERT_EQ(rejected.messages.size(), 1U);
    EXPECT_EQ(rejected.messages[0]["type"], "error");
    EXPECT_FALSE(rejected.messages[0]["message"].get<std::string>().empty());
    EXPECT_EQ(harness.application.state()["document"]["start_condition"]["duration"], "3s");
    EXPECT_FALSE(rejected.title.has_value());
}

TEST(ScenarioEditorBridge, MissingCommandAndMalformedMessagesBecomeErrors) {
    Harness harness;
    const auto missing = harness.send(json{{"type", "command"}});
    ASSERT_EQ(missing.messages.size(), 1U);
    EXPECT_EQ(missing.messages[0]["type"], "error");

    const auto malformed = harness.send_raw("not json");
    ASSERT_EQ(malformed.messages.size(), 1U);
    EXPECT_EQ(malformed.messages[0]["type"], "error");
    EXPECT_FALSE(malformed.messages[0]["message"].get<std::string>().empty());

    const auto unknown = harness.send(json{{"type", "unknown"}});
    EXPECT_TRUE(unknown.messages.empty());
    EXPECT_FALSE(unknown.exit_code.has_value());
}

TEST(ScenarioEditorBridge, PreservesRequestIdsOnStateErrorsAndCancellations) {
    Harness harness;
    const auto ready = harness.send(json{
        {"type", "ready"},
        {"requestId", 7},
    });
    ASSERT_EQ(ready.messages.size(), 1U);
    EXPECT_EQ(ready.messages[0]["type"], "state");
    EXPECT_EQ(ready.messages[0]["requestId"], 7);

    const auto accepted = harness.send(json{
        {"type", "command"},
        {"requestId", "save-1"},
        {"command", json{
            {"type", "set_value"},
            {"path", json::array({"start_condition", "duration"})},
            {"value", "3s"},
        }},
    });
    ASSERT_EQ(accepted.messages.size(), 1U);
    EXPECT_EQ(accepted.messages[0]["type"], "state");
    EXPECT_EQ(accepted.messages[0]["requestId"], "save-1");

    const auto rejected = harness.send(json{
        {"type", "command"},
        {"requestId", 23},
        {"command", json{{"type", "not_a_command"}}},
    });
    ASSERT_EQ(rejected.messages.size(), 1U);
    EXPECT_EQ(rejected.messages[0]["type"], "error");
    EXPECT_EQ(rejected.messages[0]["requestId"], 23);

    const auto cancelled = harness.send(json{
        {"type", "clearSharedDefinitions"},
        {"requestId", 29},
    });
    ASSERT_EQ(cancelled.messages.size(), 1U);
    EXPECT_EQ(cancelled.messages[0]["type"], "cancelled");
    EXPECT_EQ(cancelled.messages[0]["requestId"], 29);
}

}  // namespace

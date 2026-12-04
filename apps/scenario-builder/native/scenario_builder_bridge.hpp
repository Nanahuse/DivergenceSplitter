#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "scenario_builder_application.hpp"

namespace divergencesplitter::scenario_builder {

struct ScenarioBuilderBridgeResult {
    std::vector<nlohmann::json> messages;
    std::optional<std::string> title;
    std::optional<int> exit_code;
};

struct ScenarioBuilderPreparedResponse {
    std::vector<std::string> messages;
    std::optional<std::string> title;
    std::optional<int> exit_code;
};

// Serializes every message before the WebView callback returns. A malformed
// JSON value becomes an error response while the remaining response state is
// preserved, including a pending smoke-test exit code.
[[nodiscard]] ScenarioBuilderPreparedResponse prepare_response(
    ScenarioBuilderBridgeResult result
);
[[nodiscard]] ScenarioBuilderPreparedResponse prepare_response(
    ScenarioBuilderOperationResult result
);

// Translates WebView JSON requests into ScenarioBuilderApplication operations.
// It has no dependency on HWND or WebView2, so the protocol can be tested with
// a fake platform.
class ScenarioBuilderBridge {
public:
    explicit ScenarioBuilderBridge(ScenarioBuilderApplication& application)
        : application_(application) {}

    [[nodiscard]] ScenarioBuilderBridgeResult handle_message(std::string_view text);

private:
    ScenarioBuilderApplication& application_;
};

}  // namespace divergencesplitter::scenario_builder

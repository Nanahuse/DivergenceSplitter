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
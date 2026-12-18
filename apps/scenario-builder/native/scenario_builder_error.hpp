#pragma once

#include <string>

#include <nlohmann/json.hpp>

namespace divergencesplitter::scenario_builder {

// Builds the WebView protocol error message shared by the application and the
// bridge. A state-scoped error tells the frontend that the published state is
// incomplete while the rest of the response is still delivered.
[[nodiscard]] inline nlohmann::json error_message(
    const std::string& message,
    bool state_scope = false
) {
    nlohmann::json error{{"type", "error"}, {"message", message}};
    if (state_scope) {
        error["scope"] = "state";
    }
    return error;
}

}  // namespace divergencesplitter::scenario_builder

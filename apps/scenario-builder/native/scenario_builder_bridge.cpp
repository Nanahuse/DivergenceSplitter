#include "scenario_builder_bridge.hpp"

#include <exception>
#include <string>
#include <utility>

namespace divergencesplitter::scenario_builder {
namespace {

using nlohmann::json;

json error_message(const std::string& message) {
    return json{{"type", "error"}, {"message", message}};
}

json state_error_message(const std::string& message) {
    return json{{"type", "error"}, {"message", message}, {"scope", "state"}};
}

std::string serialized_error(const std::string& message, bool state_publication) noexcept {
    try {
        json error = error_message(message);
        if (state_publication) {
            error["scope"] = "state";
        }
        return error.dump();
    } catch (...) {
        return state_publication
            ? R"({"type":"error","message":"could not serialize response","scope":"state"})"
            : R"({"type":"error","message":"could not serialize response"})";
    }
}

bool is_state_message(const json& message) noexcept {
    try {
        return message.is_object() && message.value("type", std::string{}) == "state";
    } catch (...) {
        return false;
    }
}

}  // namespace

ScenarioBuilderPreparedResponse prepare_response(ScenarioBuilderBridgeResult result) {
    ScenarioBuilderPreparedResponse prepared;
    for (const auto& message : result.messages) {
        try {
            prepared.messages.push_back(message.dump());
        } catch (const std::exception& error) {
            prepared.messages.push_back(serialized_error(error.what(), is_state_message(message)));
        }
    }
    prepared.title = std::move(result.title);
    prepared.exit_code = result.exit_code;
    return prepared;
}

ScenarioBuilderPreparedResponse prepare_response(ScenarioBuilderOperationResult result) {
    ScenarioBuilderBridgeResult bridge_result;
    bridge_result.messages = std::move(result.messages);
    bridge_result.title = std::move(result.title);
    return prepare_response(std::move(bridge_result));
}

ScenarioBuilderBridgeResult ScenarioBuilderBridge::handle_message(std::string_view text) {
    ScenarioBuilderBridgeResult result;
    try {
        const json message = json::parse(text.begin(), text.end());
        const std::string type = message.value("type", std::string{});
        if (type == "ready") {
            if (application_.smoke_test()) {
                result.exit_code = 0;
            }
            try {
                result.messages.push_back(application_.state(true));
            } catch (const std::exception& error) {
                result.messages.push_back(state_error_message(error.what()));
            }
            return result;
        }

        ScenarioBuilderOperationResult operation;
        if (type == "command") {
            operation = application_.apply_command(message.at("command"));
        } else if (type == "new") {
            operation = application_.new_document();
        } else if (type == "openWorkspace") {
            operation = application_.open_workspace();
        } else if (type == "openScenario") {
            operation = application_.open_scenario(
                message.value("name", std::string{})
            );
        } else if (type == "open") {
            operation = application_.open_scenario_dialog();
        } else if (type == "addAsset") {
            operation = application_.add_asset();
        } else if (type == "pickInputImage") {
            operation = application_.pick_input_image();
        } else if (type == "loadReferenceImage") {
            operation = application_.load_reference_image(
                message.value("reference", std::string{})
            );
        } else if (type == "save" || type == "saveAs") {
            operation = application_.save(type == "saveAs");
        } else {
            return result;
        }

        result.messages = std::move(operation.messages);
        result.title = std::move(operation.title);
        return result;
    } catch (const std::exception& error) {
        result.messages.push_back(error_message(error.what()));
        return result;
    }
}

}  // namespace divergencesplitter::scenario_builder

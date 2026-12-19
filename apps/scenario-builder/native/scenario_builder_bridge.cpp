#include "scenario_builder_bridge.hpp"

#include <exception>
#include <optional>
#include <string>
#include <utility>

#include "scenario_builder_error.hpp"

namespace divergencesplitter::scenario_builder {
namespace {

using nlohmann::json;

std::optional<json> request_id_from(const json& message) {
    if (!message.is_object() || !message.contains("requestId")) {
        return std::nullopt;
    }
    const json& request_id = message["requestId"];
    if (!request_id.is_number_integer() && !request_id.is_string()) {
        return std::nullopt;
    }
    return std::optional<json>{json{request_id}};
}

void attach_request_id(
    ScenarioBuilderBridgeResult& result,
    const std::optional<json>& request_id
) {
    if (!request_id) {
        return;
    }
    for (auto& message : result.messages) {
        if (message.is_object()) {
            message["requestId"] = *request_id;
        }
    }
}

bool is_state_message(const json& message) noexcept {
    try {
        return message.is_object() && message.value("type", std::string{}) == "state";
    } catch (...) {
        return false;
    }
}

std::string serialized_error(
    const std::string& message,
    const json& response
) noexcept {
    try {
        json error = error_message(message, is_state_message(response));
        const auto request_id = request_id_from(response);
        if (request_id) {
            error["requestId"] = *request_id;
        }
        return error.dump();
    } catch (...) {
        return is_state_message(response)
            ? R"({"type":"error","message":"could not serialize response","scope":"state"})"
            : R"({"type":"error","message":"could not serialize response"})";
    }
}

}  // namespace

ScenarioBuilderPreparedResponse prepare_response(ScenarioBuilderBridgeResult result) {
    ScenarioBuilderPreparedResponse prepared;
    for (const auto& message : result.messages) {
        try {
            prepared.messages.push_back(message.dump());
        } catch (const std::exception& error) {
            prepared.messages.push_back(serialized_error(error.what(), message));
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
    std::optional<json> request_id;
    try {
        const json message = json::parse(text.begin(), text.end());
        request_id = request_id_from(message);
        const std::string type = message.value("type", std::string{});
        if (type == "ready") {
            if (application_.smoke_test()) {
                result.exit_code = 0;
            }
            try {
                result.messages.push_back(application_.state(true));
            } catch (const std::exception& error) {
                result.messages.push_back(error_message(error.what(), true));
            }
            attach_request_id(result, request_id);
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
        } else if (type == "pickSharedDefinitions") {
            operation = application_.pick_shared_definitions();
        } else if (type == "clearSharedDefinitions") {
            operation = application_.clear_shared_definitions();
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
        attach_request_id(result, request_id);
        return result;
    } catch (const std::exception& error) {
        result.messages.push_back(error_message(error.what()));
        attach_request_id(result, request_id);
        return result;
    }
}

}  // namespace divergencesplitter::scenario_builder

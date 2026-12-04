#include "profile_draft_validator.hpp"

#include <utility>
#include <variant>

#include "divergencesplitter/runtime/session.hpp"
#include "divergencesplitter/text.hpp"

namespace divergencesplitter::ui {
namespace {

void validate_scenario_with_runtime(
    const std::filesystem::path& path,
    const SourceConfiguration& source
) {
    (void)load_profile_scenario(path, source);
}

ProfileValidationResult invalid(std::string message) {
    return {false, std::move(message)};
}

}  // namespace

ProfileDraftValidator::ProfileDraftValidator(ScenarioLoader scenario_loader)
    : scenario_loader_(
          scenario_loader ? std::move(scenario_loader) : validate_scenario_with_runtime
      ) {}

ProfileValidationResult ProfileDraftValidator::validate(
    const Profile& profile,
    const ProfileValidationEnvironment& environment
) const {
    if (std::holds_alternative<CameraSourceConfiguration>(profile.source)) {
        const auto& camera = std::get<CameraSourceConfiguration>(profile.source);
        if (camera.device.name.empty()) {
            return invalid("A camera device name is required. Use Detect cameras to select one.");
        }
        if (camera.mode.width <= 0 || camera.mode.height <= 0 || camera.mode.fps <= 0.0) {
            return invalid(
                "A camera capture mode is required. Use Detect cameras to select one."
            );
        }
        if (camera.mode.subtype_guid.empty()) {
            return invalid(
                "A camera subtype GUID is required. Use Detect cameras to select a mode."
            );
        }
    }
    if (std::holds_alternative<NdiSourceConfiguration>(profile.source)) {
        if (!environment.ndi_available) {
            return invalid(
                "NDI Runtime is unavailable: " + environment.ndi_unavailable_message
            );
        }
        if (std::get<NdiSourceConfiguration>(profile.source).name.empty()) {
            return invalid("An NDI source name is required.");
        }
    }
    if (std::holds_alternative<VideoSourceConfiguration>(profile.source)) {
        const auto& video = std::get<VideoSourceConfiguration>(profile.source);
        if (video.path.empty()) {
            return invalid("A video file path is required.");
        }
        if (!path_from_utf8(video.path).is_absolute()) {
            return invalid("The video file path must be absolute.");
        }
    }

    if (profile.instances.empty()) {
        return invalid("Add at least one LiveSplit instance.");
    }
    for (const auto& instance : profile.instances) {
        if (instance.connection.port < 1 || instance.connection.port > 65535) {
            return invalid("Bridge ports must be between 1 and 65535.");
        }
        const std::filesystem::path scenario = path_from_utf8(instance.scenario);
        if (instance.scenario.empty() || !scenario.is_absolute()) {
            return invalid("Every scenario path must be absolute.");
        }
        if (scenario.extension() == ".py") {
            return invalid("Python scenario modules are not supported: " + instance.scenario);
        }
        try {
            scenario_loader_(scenario, profile.source);
        } catch (const std::exception& error) {
            return invalid(std::string{"Scenario validation failed: "} + error.what());
        }
    }
    return {true, {}};
}

}  // namespace divergencesplitter::ui

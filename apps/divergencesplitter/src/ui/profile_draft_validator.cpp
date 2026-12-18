#include "profile_draft_validator.hpp"

#include <utility>

#include "divergencesplitter/capture/source_readiness.hpp"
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

ProfileValidationResult invalid_source(
    SourceReadinessIssue issue,
    const ProfileValidationEnvironment& environment
) {
    switch (issue) {
        case SourceReadinessIssue::camera_device_name_missing:
            return invalid("A camera device name is required. Use Detect cameras to select one.");
        case SourceReadinessIssue::camera_capture_mode_invalid:
            return invalid(
                "A camera capture mode is required. Use Detect cameras to select one."
            );
        case SourceReadinessIssue::camera_subtype_guid_missing:
            return invalid(
                "A camera subtype GUID is required. Use Detect cameras to select a mode."
            );
        case SourceReadinessIssue::video_path_missing:
            return invalid("A video file path is required.");
        case SourceReadinessIssue::video_path_invalid:
            return invalid("The video file path is invalid.");
        case SourceReadinessIssue::video_path_not_absolute:
            return invalid("The video file path must be absolute.");
        case SourceReadinessIssue::ndi_runtime_unavailable:
            return invalid(
                "NDI Runtime is unavailable: " + environment.ndi_unavailable_message
            );
        case SourceReadinessIssue::ndi_source_name_missing:
            return invalid("An NDI source name is required.");
        case SourceReadinessIssue::none:
            return {true, {}};
    }
    return {true, {}};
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
    SourceReadinessEnvironment source_environment;
    source_environment.ndi_available = environment.ndi_available;
    const auto readiness = check_source_readiness(profile.source, source_environment);
    if (!readiness.ready()) {
        return invalid_source(readiness.issue, environment);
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

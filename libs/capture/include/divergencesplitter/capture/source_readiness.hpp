#pragma once

#include "divergencesplitter/capture/source_configuration.hpp"

namespace divergencesplitter {

struct SourceReadinessEnvironment {
    bool ndi_available{};
};

enum class SourceReadinessIssue {
    none,
    camera_device_name_missing,
    camera_capture_mode_invalid,
    camera_subtype_guid_missing,
    video_path_missing,
    video_path_invalid,
    video_path_not_absolute,
    ndi_runtime_unavailable,
    ndi_source_name_missing,
};

struct SourceReadiness {
    SourceReadinessIssue issue{SourceReadinessIssue::none};

    [[nodiscard]] bool ready() const noexcept {
        return issue == SourceReadinessIssue::none;
    }
    [[nodiscard]] explicit operator bool() const noexcept { return ready(); }
};

// Pure source validation shared by Apply-time draft validation and live preview.
[[nodiscard]] SourceReadiness check_source_readiness(
    const SourceConfiguration& source,
    const SourceReadinessEnvironment& environment
);

}  // namespace divergencesplitter

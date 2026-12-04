#include "divergencesplitter/capture/source_readiness.hpp"

#include <cmath>
#include <exception>
#include <type_traits>
#include <variant>

#include "divergencesplitter/text.hpp"

namespace divergencesplitter {

SourceReadiness check_source_readiness(
    const SourceConfiguration& source,
    const SourceReadinessEnvironment& environment
) {
    return std::visit(
        [&environment](const auto& value) -> SourceReadiness {
            using Value = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<Value, CameraSourceConfiguration>) {
                if (value.device.name.empty()) {
                    return {SourceReadinessIssue::camera_device_name_missing};
                }
                if (value.mode.width <= 0 || value.mode.height <= 0 ||
                    !std::isfinite(value.mode.fps) || value.mode.fps <= 0.0) {
                    return {SourceReadinessIssue::camera_capture_mode_invalid};
                }
                if (value.mode.subtype_guid.empty()) {
                    return {SourceReadinessIssue::camera_subtype_guid_missing};
                }
            } else if constexpr (std::is_same_v<Value, VideoSourceConfiguration>) {
                if (value.path.empty()) {
                    return {SourceReadinessIssue::video_path_missing};
                }
                try {
                    if (!path_from_utf8(value.path).is_absolute()) {
                        return {SourceReadinessIssue::video_path_not_absolute};
                    }
                } catch (const std::exception&) {
                    return {SourceReadinessIssue::video_path_invalid};
                }
            } else {
                if (!environment.ndi_available) {
                    return {SourceReadinessIssue::ndi_runtime_unavailable};
                }
                if (value.name.empty()) {
                    return {SourceReadinessIssue::ndi_source_name_missing};
                }
            }
            return {};
        },
        source
    );
}

}  // namespace divergencesplitter

#include "source_discovery_state.hpp"

#include <algorithm>
#include <exception>
#include <string>
#include <utility>

#include "divergencesplitter/capture/ndi.hpp"

namespace divergencesplitter::ui {
namespace {

CameraModeConfiguration mode_configuration(const CameraModeInfo& mode) {
    return {mode.width, mode.height, mode.fps, mode.subtype_guid};
}

std::string mode_note(const CameraModeInfo& mode) {
    return mode.subtype_selectable
        ? "The capture backend can select and verify this exact subtype."
        : "This mode verifies width/height/FPS only; OpenCV does not expose exact "
          "subtype selection for this backend.";
}

}  // namespace

SourceDiscoveryState::SourceDiscoveryState(
    bool ndi_available,
    NdiDiscovery ndi_discovery,
    CameraEnumerator camera_enumerator
)
    : camera_enumerator_(
          camera_enumerator
              ? std::move(camera_enumerator)
              : CameraEnumerator{[] { return list_camera_devices(); }}
      ),
      ndi_discovery_available_(ndi_available || static_cast<bool>(ndi_discovery)),
      ndi_worker_(
          ndi_discovery ? std::move(ndi_discovery) : [] { return discover_ndi_sources(); }
      ) {}

void SourceDiscoveryState::reset_cameras() {
    camera_devices_loaded_ = false;
    camera_devices_.clear();
    camera_modes_.clear();
    camera_note_.clear();
}

void SourceDiscoveryState::ensure_camera_devices(const CameraSourceConfiguration& camera) {
    if (!camera_devices_loaded_) {
        refresh_camera_devices(camera);
    }
}

void SourceDiscoveryState::refresh_camera_devices(const CameraSourceConfiguration& camera) {
    try {
        camera_devices_ = camera_enumerator_();
        camera_devices_loaded_ = true;
    } catch (const std::exception& error) {
        camera_devices_.clear();
        camera_modes_.clear();
        camera_devices_loaded_ = true;
        camera_note_ = std::string{"Could not enumerate cameras: "} + error.what();
        return;
    }
    if (camera_devices_.empty()) {
        camera_modes_.clear();
        camera_note_ = "No camera devices were found.";
        return;
    }
    const auto resolved = resolve_camera_device(camera.device, camera_devices_);
    if (!resolved.has_value()) {
        camera_modes_.clear();
        camera_note_ = "The configured camera is not connected.";
        return;
    }
    populate_camera_modes(resolved->modes, camera.mode);
}

std::optional<int> SourceDiscoveryState::selected_camera_index(
    const CameraDeviceConfiguration& configured
) const {
    const auto resolved = resolve_camera_device(configured, camera_devices_);
    if (!resolved.has_value()) {
        return std::nullopt;
    }
    for (std::size_t index = 0; index < camera_devices_.size(); ++index) {
        if (camera_devices_[index].backend == resolved->backend &&
            camera_devices_[index].index == resolved->index) {
            return static_cast<int>(index);
        }
    }
    return std::nullopt;
}

std::optional<int> SourceDiscoveryState::selected_camera_mode_index(
    const CameraModeConfiguration& configured
) const {
    const auto resolved = try_resolve_camera_mode(configured, camera_modes_);
    if (!resolved.has_value()) {
        return std::nullopt;
    }
    for (std::size_t index = 0; index < camera_modes_.size(); ++index) {
        if (camera_modes_[index] == *resolved) {
            return static_cast<int>(index);
        }
    }
    return std::nullopt;
}

SourceDiscoveryState::CameraSelection SourceDiscoveryState::selection_for_device(
    const CameraDeviceInfo& device
) {
    CameraSelection selection;
    selection.device = {device.backend, device.name, device.index};
    camera_modes_ = device.modes;
    camera_note_.clear();
    if (camera_modes_.empty()) {
        camera_note_ = "The selected camera reports no capture modes.";
        return selection;
    }
    selection.mode = mode_configuration(camera_modes_.front());
    camera_note_ = mode_note(camera_modes_.front());
    return selection;
}

std::optional<SourceDiscoveryState::CameraSelection>
SourceDiscoveryState::select_camera_device(
    int index,
    const CameraModeConfiguration& configured_mode
) {
    if (index < 0 || index >= static_cast<int>(camera_devices_.size())) {
        return std::nullopt;
    }
    const auto& device = camera_devices_[static_cast<std::size_t>(index)];
    const auto resolved = try_resolve_camera_mode(configured_mode, device.modes);
    auto selection = selection_for_device(device);
    if (resolved.has_value()) {
        selection.mode.reset();
        camera_note_ = mode_note(*resolved);
    }
    return selection;
}

std::optional<CameraModeConfiguration> SourceDiscoveryState::select_camera_mode(int index) {
    if (index < 0 || index >= static_cast<int>(camera_modes_.size())) {
        return std::nullopt;
    }
    const auto& mode = camera_modes_[static_cast<std::size_t>(index)];
    camera_note_ = mode_note(mode);
    return mode_configuration(mode);
}

void SourceDiscoveryState::populate_camera_modes(
    const std::vector<CameraModeInfo>& modes,
    const std::optional<CameraModeConfiguration>& configured
) {
    camera_modes_ = modes;
    camera_note_.clear();
    if (modes.empty()) {
        camera_note_ = "The selected camera reports no capture modes.";
        return;
    }
    if (configured.has_value()) {
        const auto resolved = try_resolve_camera_mode(*configured, modes);
        if (!resolved.has_value()) {
            camera_note_ = "The configured capture mode is unavailable.";
            return;
        }
        camera_note_ = mode_note(*resolved);
    }
}

void SourceDiscoveryState::refresh_ndi_sources(double now) {
    if (!ndi_discovery_available_ || ndi_worker_.busy()) {
        return;
    }
    ndi_last_search_ = now;
    ndi_notice_ = "Searching for NDI sources...";
    ndi_worker_.start();
}

bool SourceDiscoveryState::poll_ndi_discovery(const std::string& selected_source) {
    auto result = ndi_worker_.take_result();
    if (!result.has_value()) {
        return false;
    }
    ndi_sources_ = std::move(result->sources);
    if (!result->error.empty()) {
        ndi_notice_ = "NDI discovery failed: " + result->error;
        return true;
    }
    if (ndi_sources_.empty()) {
        ndi_notice_ = "No NDI sources found. The saved name is retained.";
    } else if (!selected_source.empty() &&
               std::find(ndi_sources_.begin(), ndi_sources_.end(), selected_source) ==
                   ndi_sources_.end()) {
        ndi_notice_ = "Saved source is currently offline: " + selected_source;
    } else {
        ndi_notice_ = std::to_string(ndi_sources_.size()) + " NDI source(s) found.";
    }
    return true;
}

}  // namespace divergencesplitter::ui

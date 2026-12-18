#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "divergencesplitter/capture/camera_devices.hpp"
#include "divergencesplitter/configuration/configuration.hpp"
#include "ndi_discovery.hpp"

namespace divergencesplitter::ui {

class SourceDiscoveryState {
public:
    using CameraEnumerator = std::function<std::vector<CameraDeviceInfo>()>;
    using NdiDiscovery = std::function<std::vector<std::string>()>;

    struct CameraSelection {
        CameraDeviceConfiguration device;
        std::optional<CameraModeConfiguration> mode;
    };

    explicit SourceDiscoveryState(
        bool ndi_available,
        NdiDiscovery ndi_discovery = {},
        CameraEnumerator camera_enumerator = {}
    );

    void reset_cameras();
    void ensure_camera_devices(const CameraSourceConfiguration& camera);
    void refresh_camera_devices(const CameraSourceConfiguration& camera);

    [[nodiscard]] bool camera_devices_loaded() const noexcept {
        return camera_devices_loaded_;
    }
    [[nodiscard]] const std::vector<CameraDeviceInfo>& camera_devices() const noexcept {
        return camera_devices_;
    }
    [[nodiscard]] const std::vector<CameraModeInfo>& camera_modes() const noexcept {
        return camera_modes_;
    }
    [[nodiscard]] const std::string& camera_note() const noexcept { return camera_note_; }
    [[nodiscard]] std::optional<int> selected_camera_index(
        const CameraDeviceConfiguration& configured
    ) const;
    [[nodiscard]] std::optional<int> selected_camera_mode_index(
        const CameraModeConfiguration& configured
    ) const;
    [[nodiscard]] std::optional<CameraSelection> select_camera_device(
        int index,
        const CameraModeConfiguration& configured_mode
    );
    [[nodiscard]] std::optional<CameraModeConfiguration> select_camera_mode(int index);

    [[nodiscard]] bool ndi_available() const noexcept { return ndi_discovery_available_; }
    [[nodiscard]] bool ndi_search_busy() const noexcept { return ndi_worker_.busy(); }
    [[nodiscard]] double ndi_last_search() const noexcept { return ndi_last_search_; }
    [[nodiscard]] const std::vector<std::string>& ndi_sources() const noexcept {
        return ndi_sources_;
    }
    [[nodiscard]] const std::string& ndi_notice() const noexcept { return ndi_notice_; }
    void refresh_ndi_sources(double now);
    bool poll_ndi_discovery(const std::string& selected_source);

private:
    void populate_camera_modes(
        const std::vector<CameraModeInfo>& modes,
        const std::optional<CameraModeConfiguration>& configured
    );
    [[nodiscard]] CameraSelection selection_for_device(const CameraDeviceInfo& device);

    CameraEnumerator camera_enumerator_;
    std::vector<CameraDeviceInfo> camera_devices_;
    std::vector<CameraModeInfo> camera_modes_;
    bool camera_devices_loaded_{};
    std::string camera_note_;

    bool ndi_discovery_available_{};
    std::vector<std::string> ndi_sources_;
    std::string ndi_notice_;
    double ndi_last_search_{};
    NdiDiscoveryWorker ndi_worker_;
};

}  // namespace divergencesplitter::ui

#include "camera_source_editor.hpp"

#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <string>

#include "source_discovery_state.hpp"
#include "ui_helpers.hpp"

namespace divergencesplitter::ui {
namespace {

std::string backend_name(CameraBackend backend) {
    return backend == CameraBackend::direct_show ? "DirectShow" : "Media Foundation";
}

std::string camera_device_label(const CameraDeviceInfo& device) {
    return device.name + " [" + backend_name(device.backend) + "]";
}

std::string camera_mode_label(const CameraModeInfo& mode) {
    char fps[32]{};
    std::snprintf(fps, sizeof(fps), "%.3f", mode.fps);
    return std::to_string(mode.width) + "x" + std::to_string(mode.height) + " @ " + fps +
           " " + mode.format + " (" + (mode.subtype_selectable ? "exact subtype" : "size/FPS") +
           ")";
}

}  // namespace

CameraSourceEditor::CameraSourceEditor(SourceDiscoveryState& source_discovery)
    : source_discovery_(source_discovery) {}

std::optional<CameraSourceConfiguration> CameraSourceEditor::draw(
    const CameraSourceConfiguration& source,
    float dpi_scale
) {
    CameraSourceConfiguration camera = source;
    source_discovery_.ensure_camera_devices(camera);

    const auto selected_device = source_discovery_.selected_camera_index(camera.device);
    const auto& devices = source_discovery_.camera_devices();
    const std::string device_label = selected_device.has_value()
        ? camera_device_label(devices[static_cast<std::size_t>(*selected_device)])
        : "Select a camera";
    const float detect_width =
        ImGui::CalcTextSize("Detect cameras").x + ImGui::GetStyle().FramePadding.x * 2.0f;
    ImGui::SetNextItemWidth(
        std::max(
            160.0f * dpi_scale,
            ImGui::GetContentRegionAvail().x - detect_width -
                ImGui::GetStyle().ItemSpacing.x
        )
    );
    if (ImGui::BeginCombo("Device", device_label.c_str())) {
        for (int index = 0; index < static_cast<int>(devices.size()); ++index) {
            const bool selected = selected_device.has_value() && index == *selected_device;
            const std::string label = camera_device_label(
                devices[static_cast<std::size_t>(index)]
            );
            if (ImGui::Selectable(label.c_str(), selected)) {
                if (auto selection = source_discovery_.select_camera_device(
                        index,
                        camera.mode
                    )) {
                    camera.device = selection->device;
                    if (selection->mode.has_value()) {
                        camera.mode = *selection->mode;
                    }
                }
            }
            if (selected) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }
    if (ImGui::Button("Detect cameras")) {
        source_discovery_.refresh_camera_devices(camera);
    }

    input_text("Device name", camera.device.name);

    const auto selected_mode = source_discovery_.selected_camera_mode_index(camera.mode);
    const auto& modes = source_discovery_.camera_modes();
    const std::string mode_label = selected_mode.has_value()
        ? camera_mode_label(modes[static_cast<std::size_t>(*selected_mode)])
        : "Select a mode";
    if (ImGui::BeginCombo("Mode", mode_label.c_str())) {
        for (int index = 0; index < static_cast<int>(modes.size()); ++index) {
            const bool selected = selected_mode.has_value() && index == *selected_mode;
            const std::string label = camera_mode_label(
                modes[static_cast<std::size_t>(index)]
            );
            if (ImGui::Selectable(label.c_str(), selected)) {
                if (auto mode = source_discovery_.select_camera_mode(index)) {
                    camera.mode = *mode;
                }
            }
            if (selected) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }

    const int backend_index = camera.device.backend == CameraBackend::direct_show ? 1 : 0;
    const char* backends[] = {"Media Foundation", "DirectShow"};
    if (ImGui::BeginCombo("Backend", backends[backend_index])) {
        for (int index = 0; index < 2; ++index) {
            const bool selected = index == backend_index;
            if (ImGui::Selectable(backends[index], selected)) {
                camera.device.backend = index == 1 ? CameraBackend::direct_show
                                                   : CameraBackend::media_foundation;
            }
            if (selected) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }

    ImGui::SetNextItemWidth(120.0f * dpi_scale);
    ImGui::InputInt("Device index", &camera.device.index);
    camera.device.index = std::max(0, camera.device.index);

    ImGui::SetNextItemWidth(120.0f * dpi_scale);
    ImGui::InputInt("Width", &camera.mode.width);
    camera.mode.width = std::max(1, camera.mode.width);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120.0f * dpi_scale);
    ImGui::InputInt("Height", &camera.mode.height);
    camera.mode.height = std::max(1, camera.mode.height);

    ImGui::SetNextItemWidth(120.0f * dpi_scale);
    ImGui::InputDouble("FPS", &camera.mode.fps, 1.0, 10.0, "%.3f");
    camera.mode.fps = std::max(0.1, camera.mode.fps);

    input_text("Subtype GUID", camera.mode.subtype_guid);
    ImGui::Checkbox("Request 60 fps", &camera.request_60_fps);

    if (!source_discovery_.camera_note().empty()) {
        ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x);
        text_muted(source_discovery_.camera_note());
        ImGui::PopTextWrapPos();
    }
    if (camera == source) {
        return std::nullopt;
    }
    return camera;
}

}  // namespace divergencesplitter::ui

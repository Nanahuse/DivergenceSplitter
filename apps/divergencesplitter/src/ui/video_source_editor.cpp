#include "video_source_editor.hpp"

#include <imgui.h>

#include <algorithm>
#include <utility>

#include "ui_helpers.hpp"

namespace divergencesplitter::ui {

VideoSourceEditor::VideoSourceEditor(Browse browse) : browse_(std::move(browse)) {}

std::optional<VideoSourceConfiguration> VideoSourceEditor::draw(
    const VideoSourceConfiguration& source,
    float dpi_scale
) {
    VideoSourceConfiguration video = source;
    ImGui::SetNextItemWidth(
        std::max(
            180.0f * dpi_scale,
            ImGui::GetContentRegionAvail().x - 90.0f * dpi_scale
        )
    );
    input_text("##video_path", video.path, 0, "Absolute path to a video file");
    ImGui::SameLine();
    if (ImGui::Button("Browse...") && browse_) {
        if (auto path = browse_(video.path)) {
            video.path = std::move(*path);
        }
    }
    if (video == source) {
        return std::nullopt;
    }
    return video;
}

}  // namespace divergencesplitter::ui

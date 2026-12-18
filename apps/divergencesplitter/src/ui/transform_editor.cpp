#include "transform_editor.hpp"

#include <imgui.h>

#include <algorithm>

namespace divergencesplitter::ui {

std::optional<TransformConfiguration> TransformEditor::draw(
    const TransformConfiguration& source,
    float dpi_scale
) {
    ImGui::SeparatorText("Frame Processing");
    TransformConfiguration transform = source;

    bool crop = transform.crop.has_value();
    if (ImGui::Checkbox("Crop margins", &crop)) {
        if (crop) {
            transform.crop = CropConfiguration{};
        } else {
            transform.crop.reset();
        }
    }
    if (transform.crop.has_value()) {
        ImGui::SameLine();
        const float width = 80.0f * dpi_scale;
        ImGui::TextUnformatted("L");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(width);
        ImGui::InputInt("##crop_left", &transform.crop->left, 0, 0);
        ImGui::SameLine();
        ImGui::TextUnformatted("R");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(width);
        ImGui::InputInt("##crop_right", &transform.crop->right, 0, 0);
        ImGui::SameLine();
        ImGui::TextUnformatted("T");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(width);
        ImGui::InputInt("##crop_top", &transform.crop->top, 0, 0);
        ImGui::SameLine();
        ImGui::TextUnformatted("B");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(width);
        ImGui::InputInt("##crop_bottom", &transform.crop->bottom, 0, 0);
        transform.crop->left = std::max(0, transform.crop->left);
        transform.crop->right = std::max(0, transform.crop->right);
        transform.crop->top = std::max(0, transform.crop->top);
        transform.crop->bottom = std::max(0, transform.crop->bottom);
    }

    bool resize = transform.resize.has_value();
    if (ImGui::Checkbox("Resize", &resize)) {
        if (resize) {
            transform.resize = ResizeConfiguration{1280, 720};
        } else {
            transform.resize.reset();
        }
    }
    if (transform.resize.has_value()) {
        ImGui::SameLine();
        ImGui::TextUnformatted("W");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(90.0f * dpi_scale);
        ImGui::InputInt("##resize_width", &transform.resize->width, 0, 0);
        ImGui::SameLine();
        ImGui::TextUnformatted("H");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(90.0f * dpi_scale);
        ImGui::InputInt("##resize_height", &transform.resize->height, 0, 0);
        transform.resize->width = std::max(1, transform.resize->width);
        transform.resize->height = std::max(1, transform.resize->height);

        ImGui::SameLine();
        const char* interpolations[] = {"area", "nearest", "linear", "cubic", "lanczos4"};
        const int current = std::clamp(
            static_cast<int>(transform.resize->interpolation),
            0,
            4
        );
        if (ImGui::BeginCombo("Interpolation", interpolations[current])) {
            for (int index = 0; index < 5; ++index) {
                const bool selected = index == current;
                if (ImGui::Selectable(interpolations[index], selected)) {
                    transform.resize->interpolation =
                        static_cast<ResizeInterpolation>(index);
                }
                if (selected) {
                    ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }
        ImGui::Checkbox(
            "Resize reference images",
            &transform.resize->resize_references
        );
    }
    if (transform == source) {
        return std::nullopt;
    }
    return transform;
}

}  // namespace divergencesplitter::ui

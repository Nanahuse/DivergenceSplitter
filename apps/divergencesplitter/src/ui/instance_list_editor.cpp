#include "instance_list_editor.hpp"

#include <imgui.h>

#include <string>
#include <utility>

#include "ui_helpers.hpp"

namespace divergencesplitter::ui {

InstanceListEditor::InstanceListEditor(BrowseScenario browse_scenario)
    : browse_scenario_(std::move(browse_scenario)) {}

std::optional<std::vector<InstanceConfiguration>> InstanceListEditor::draw(
    const std::vector<InstanceConfiguration>& source
) {
    std::vector<InstanceConfiguration> instances = source;
    int remove_index = -1;
    if (ImGui::BeginTable(
            "##instances",
            4,
            ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_Resizable
        )) {
        ImGui::TableSetupColumn("Bridge port", ImGuiTableColumnFlags_WidthFixed, 110.0f);
        ImGui::TableSetupColumn("Scenario YAML", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Browse", ImGuiTableColumnFlags_WidthFixed, 80.0f);
        ImGui::TableSetupColumn("Remove", ImGuiTableColumnFlags_WidthFixed, 80.0f);
        ImGui::TableHeadersRow();
        for (std::size_t index = 0; index < instances.size(); ++index) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputInt(
                ("##port_" + std::to_string(index)).c_str(),
                &instances[index].connection.port
            );
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1.0f);
            input_text(
                ("##scenario_" + std::to_string(index)).c_str(),
                instances[index].scenario,
                0,
                "Absolute path to scenario YAML"
            );
            ImGui::TableNextColumn();
            if (ImGui::Button(("Browse##" + std::to_string(index)).c_str()) &&
                browse_scenario_) {
                if (auto path = browse_scenario_(instances[index].scenario)) {
                    instances[index].scenario = std::move(*path);
                }
            }
            ImGui::TableNextColumn();
            if (ImGui::Button(("Remove##" + std::to_string(index)).c_str())) {
                remove_index = static_cast<int>(index);
            }
        }
        ImGui::EndTable();
    }
    if (remove_index >= 0 && remove_index < static_cast<int>(instances.size())) {
        instances.erase(instances.begin() + remove_index);
    }
    if (ImGui::Button("Add instance")) {
        InstanceConfiguration instance;
        instance.connection.port = 54000 + static_cast<int>(instances.size());
        instances.push_back(std::move(instance));
    }
    if (instances == source) {
        return std::nullopt;
    }
    return instances;
}

}  // namespace divergencesplitter::ui

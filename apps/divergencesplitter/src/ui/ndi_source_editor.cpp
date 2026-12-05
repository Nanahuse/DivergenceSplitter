#include "ndi_source_editor.hpp"

#include <imgui.h>

#include <algorithm>
#include <string>
#include <utility>

#include "divergencesplitter/capture/ndi.hpp"
#include "source_discovery_state.hpp"
#include "ui_helpers.hpp"

namespace divergencesplitter::ui {

void draw_ndi_runtime_help() {
    text_muted(ndi_runtime_status().message);
    ImGui::TextUnformatted("Install NDI Runtime from");
    ImGui::SameLine();
    ImGui::TextLinkOpenURL("ndi.video", "https://ndi.video/");
    ImGui::SameLine();
    ImGui::TextUnformatted("and restart DivergenceSplitter.");
}

NdiSourceEditor::NdiSourceEditor(SourceDiscoveryState& source_discovery)
    : source_discovery_(source_discovery) {}

std::optional<NdiSourceConfiguration> NdiSourceEditor::draw(
    const NdiSourceConfiguration& source,
    bool ndi_available,
    float dpi_scale
) {
    NdiSourceConfiguration ndi = source;
    ImGui::SetNextItemWidth(
        std::max(
            220.0f * dpi_scale,
            ImGui::GetContentRegionAvail().x - 110.0f * dpi_scale
        )
    );
    input_text(
        "##ndi_name",
        ndi.name,
        0,
        "Advertised source name (kept when offline)"
    );
    ImGui::SameLine();
    ImGui::BeginDisabled(
        !source_discovery_.ndi_available() || source_discovery_.ndi_search_busy()
    );
    if (ImGui::Button("Search again")) {
        source_discovery_.refresh_ndi_sources(ImGui::GetTime());
    }
    ImGui::EndDisabled();

    if (!ndi_available) {
        ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x);
        draw_ndi_runtime_help();
        ImGui::PopTextWrapPos();
    } else if (!source_discovery_.ndi_notice().empty()) {
        ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x);
        text_muted(source_discovery_.ndi_notice());
        ImGui::PopTextWrapPos();
    } else {
        text_muted("Select a source or enter its saved name.");
    }

    const auto& ndi_sources = source_discovery_.ndi_sources();
    if (!ndi_sources.empty()) {
        ImGui::BeginChild("##ndi_sources", ImVec2(0.0f, 120.0f * dpi_scale), true);
        for (const auto& name : ndi_sources) {
            const bool selected = ndi.name == name;
            if (ImGui::Selectable(name.c_str(), selected)) {
                ndi.name = name;
            }
        }
        ImGui::EndChild();
    }

    ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x);
    text_muted(
        "NDI® is a registered trademark of Vizrt NDI AB. The NDI runtime is not "
        "bundled and is separately licensed. See the terms installed with the NDI "
        "Runtime or the official NDI SDK license agreement at "
        "https://ndi.link/ndisdk_license."
    );
    ImGui::PopTextWrapPos();
    if (ndi == source) {
        return std::nullopt;
    }
    return ndi;
}

}  // namespace divergencesplitter::ui

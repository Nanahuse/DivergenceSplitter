#pragma once

#include <imgui.h>
#include <implot.h>

namespace divergencesplitter::ui::test {

class ScopedImGuiContext {
public:
    explicit ScopedImGuiContext(ImVec2 display_size = {1000.0f, 800.0f})
        : gui_(ImGui::CreateContext()), plot_(ImPlot::CreateContext()) {
        ImGui::SetCurrentContext(gui_);
        ImPlot::SetCurrentContext(plot_);
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = display_size;
        io.DeltaTime = 1.0f / 60.0f;
        unsigned char* pixels = nullptr;
        int width = 0;
        int height = 0;
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    }

    ScopedImGuiContext(const ScopedImGuiContext&) = delete;
    ScopedImGuiContext& operator=(const ScopedImGuiContext&) = delete;

    ~ScopedImGuiContext() {
        ImPlot::DestroyContext(plot_);
        ImGui::DestroyContext(gui_);
    }

private:
    ImGuiContext* gui_;
    ImPlotContext* plot_;
};

}  // namespace divergencesplitter::ui::test

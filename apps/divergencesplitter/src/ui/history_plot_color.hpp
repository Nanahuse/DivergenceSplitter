#pragma once

#include <string_view>

namespace divergencesplitter::ui {

struct ChartColor {
    float red{};
    float green{};
    float blue{};
    float alpha{1.0f};
    bool operator==(const ChartColor&) const = default;
};

[[nodiscard]] ChartColor hsv_to_chart_color(float hue, float saturation, float brightness);
[[nodiscard]] float chart_color_luminance(const ChartColor& color);
[[nodiscard]] float chart_color_contrast(const ChartColor& foreground, const ChartColor& background);
[[nodiscard]] ChartColor mix_chart_color(const ChartColor& from, const ChartColor& to, float amount);

// Pure path-to-color projection shared by every history chart. The caller only
// supplies the chart background and the historical alpha, keeping the color
// policy testable without an ImGui context.
[[nodiscard]] ChartColor shared_series_chart_color(std::string_view path,
    const ChartColor& background, float history_alpha, bool current = true);

} // namespace divergencesplitter::ui

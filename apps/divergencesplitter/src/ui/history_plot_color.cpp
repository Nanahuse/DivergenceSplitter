#include "history_plot_color.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace divergencesplitter::ui {
namespace {
template<class MeetsTarget>
float contrast_adjustment(float initial, const MeetsTarget& meets) {
    if (meets(initial)) return initial;
    float low = initial, high = 1.0f;
    for (int i = 0; i < 8; ++i) {
        const float mid = (low + high) / 2;
        if (meets(mid)) high = mid;
        else low = mid;
    }
    return high;
}
} // namespace

ChartColor hsv_to_chart_color(float hue, float saturation, float brightness) {
    if (saturation == 0.0f) return {brightness, brightness, brightness, 1.0f};
    hue = std::fmod(hue, 1.0f);
    if (hue < 0.0f) hue += 1.0f;
    hue *= 6.0f;
    const int sector = static_cast<int>(hue);
    const float fraction = hue - static_cast<float>(sector);
    const float p = brightness * (1.0f - saturation);
    const float q = brightness * (1.0f - saturation * fraction);
    const float t = brightness * (1.0f - saturation * (1.0f - fraction));
    switch (sector) {
    case 0: return {brightness, t, p, 1.0f};
    case 1: return {q, brightness, p, 1.0f};
    case 2: return {p, brightness, t, 1.0f};
    case 3: return {p, q, brightness, 1.0f};
    case 4: return {t, p, brightness, 1.0f};
    default: return {brightness, p, q, 1.0f};
    }
}

float chart_color_luminance(const ChartColor& color) {
    const auto linear = [](float channel) {
        return channel <= 0.04045f ? channel / 12.92f : std::pow((channel + 0.055f) / 1.055f, 2.4f);
    };
    return 0.2126f * linear(color.red) + 0.7152f * linear(color.green) + 0.0722f * linear(color.blue);
}

float chart_color_contrast(const ChartColor& foreground, const ChartColor& background) {
    const float ink = chart_color_luminance(foreground);
    const float paper = chart_color_luminance(background);
    return (std::max(paper, ink) + 0.05f) / (std::min(paper, ink) + 0.05f);
}

ChartColor mix_chart_color(const ChartColor& from, const ChartColor& to, float amount) {
    return {std::lerp(from.red, to.red, amount), std::lerp(from.green, to.green, amount),
        std::lerp(from.blue, to.blue, amount), 1.0f};
}

ChartColor shared_series_chart_color(std::string_view path, const ChartColor& background,
    float history_alpha, bool current) {
    std::uint32_t hash = 2166136261u;
    for (const unsigned char ch : path) hash = (hash ^ ch) * 16777619u;
    // Mix neighbouring paths before mapping to hue, so sibling indices spread out.
    hash ^= hash >> 16;
    hash *= 0x7feb352du;
    hash ^= hash >> 15;
    const float hue = static_cast<float>((hash & 0x00ffffffu) / 16777216.0);
    const float background_luminance = chart_color_luminance(background);
    const bool light = background_luminance > 0.5f;
    const float saturation = (light ? 0.72f : 0.56f) + 0.18f * ((hash >> 24) & 15u) / 15.0f;
    const float brightness = (light ? 0.51f : 0.83f) + 0.15f * (hash >> 28) / 15.0f;
    auto color = hsv_to_chart_color(hue, saturation, brightness);
    const ChartColor endpoint = light ? ChartColor{0, 0, 0, 1} : ChartColor{1, 1, 1, 1};
    color = mix_chart_color(color, endpoint, contrast_adjustment(0.0f, [&](float amount) {
        return chart_color_contrast(mix_chart_color(color, endpoint, amount), background) >= 4.5f;
    }));
    if (!current) {
        color.alpha = contrast_adjustment(history_alpha, [&](float alpha) {
            return chart_color_contrast(mix_chart_color(background, color, alpha), background) >= 3.2f;
        });
    }
    return color;
}

} // namespace divergencesplitter::ui

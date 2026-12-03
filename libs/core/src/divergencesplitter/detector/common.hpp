#pragma once

#include <opencv2/core.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "divergencesplitter/detector/types.hpp"
#include "divergencesplitter/frame.hpp"

namespace divergencesplitter::detail {

struct PreparedReference {
    cv::Mat image;
    cv::Mat mask;
};

[[nodiscard]] PreparedReference prepare_reference_alpha(const cv::Mat& reference);
[[nodiscard]] cv::Mat to_gray(const cv::Mat& image);
[[nodiscard]] double clamp_unit(double value);
[[nodiscard]] cv::Mat frame_region(const cv::Mat& image, const std::optional<Region>& region);
[[nodiscard]] cv::Mat frame_gray(
    FrameContext& context,
    const std::optional<Region>& region
);
[[nodiscard]] std::string region_key(const std::optional<Region>& region);
[[nodiscard]] std::string detector_description(
    std::string_view name,
    std::string_view details
);
[[nodiscard]] std::string detector_description(
    std::string_view name,
    const std::optional<Region>& region
);
[[nodiscard]] std::string mat_hash(const cv::Mat& image);
[[nodiscard]] std::string make_detector_key(
    std::string_view type,
    const std::optional<Region>& region,
    std::string_view extra,
    const cv::Mat& reference = {}
);

void require_finite(const cv::Mat& image, std::string_view context);
[[nodiscard]] int channel_count(const cv::Mat& image);
void require_bgr8(const cv::Mat& image);
void validate_masked_frame(const cv::Mat& image, const cv::Mat& mask);
[[nodiscard]] cv::Mat to_float64(const cv::Mat& image);
[[nodiscard]] double masked_sum(const cv::Mat& image, const cv::Mat& mask, bool squared);
[[nodiscard]] std::size_t rms_8bit_component_count(const cv::Mat& reference);
[[nodiscard]] std::uint64_t rms_8bit_squared_error(
    const cv::Mat& frame,
    const cv::Mat& reference,
    std::size_t component_count
);
[[nodiscard]] std::string sanitize_double(double value);

}  // namespace divergencesplitter::detail

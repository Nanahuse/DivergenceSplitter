#include "divergencesplitter/detector/detectors.hpp"

#include <opencv2/imgproc.hpp>

#include <cmath>
#include <cstddef>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "divergencesplitter/detector/common.hpp"

namespace divergencesplitter {

MeanAbsoluteSimilarityDetector::MeanAbsoluteSimilarityDetector(
    cv::Mat reference,
    std::optional<Region> roi
)
    : reference_(reference.clone()), roi_(roi) {
    auto prepared = detail::prepare_reference_alpha(reference_);
    prepared_ = detail::to_float64(prepared.image);
    mask_ = std::move(prepared.mask);
    const std::size_t pixels = mask_.empty()
        ? static_cast<std::size_t>(prepared_.rows) * prepared_.cols
        : static_cast<std::size_t>(cv::countNonZero(mask_));
    component_count_ = pixels * static_cast<std::size_t>(prepared_.channels());
    if (component_count_ == 0) {
        throw std::invalid_argument("reference mask has no pixels");
    }
    key_ = detail::make_detector_key(
        "mean_absolute_similarity",
        roi_,
        std::to_string(component_count_),
        reference_
    );
}

DetectionResult MeanAbsoluteSimilarityDetector::detect(FrameContext& context) const {
    cv::Mat frame = detail::frame_region(context.frame().image, roi_);
    detail::require_finite(frame, "mean absolute similarity");
    if (frame.size() != prepared_.size() || frame.channels() != prepared_.channels()) {
        throw std::invalid_argument("shape mismatch between frame and reference");
    }
    cv::Mat frame_float = detail::to_float64(frame);
    cv::Mat difference;
    cv::subtract(frame_float, prepared_, difference);
    const double total = detail::masked_sum(difference, mask_, false);
    const double error = total / static_cast<double>(component_count_);
    return DetectionResult{detail::clamp_unit(1.0 - error / 255.0)};
}

std::vector<ReferenceImage> MeanAbsoluteSimilarityDetector::reference_images() const {
    return {ReferenceImage{"reference", reference_.clone()}};
}

std::string MeanAbsoluteSimilarityDetector::describe() const {
    return detail::detector_description("mean absolute similarity", roi_);
}

RootMeanSquareSimilarityDetector::RootMeanSquareSimilarityDetector(
    cv::Mat reference,
    std::optional<Region> roi
)
    : reference_(reference.clone()), roi_(roi) {
    if (reference_.depth() == CV_8U) {
        component_count_ = detail::rms_8bit_component_count(reference_);
    } else {
        const auto& prepared =
            floating_reference_.emplace(prepare_floating_reference(reference_));
        const auto pixels = prepared.mask.empty()
            ? prepared.pixels.total()
            : static_cast<std::size_t>(cv::countNonZero(prepared.mask));
        component_count_ = pixels * prepared.pixels.channels();
        if (component_count_ == 0) {
            throw std::invalid_argument("reference mask has no pixels");
        }
    }
    key_ = detail::make_detector_key(
        "root_mean_square_similarity",
        roi_,
        std::to_string(component_count_),
        reference_
    );
}

RootMeanSquareSimilarityDetector::FloatingReference
RootMeanSquareSimilarityDetector::prepare_floating_reference(const cv::Mat& reference) {
    auto prepared = detail::prepare_reference_alpha(reference);
    return {detail::to_float64(prepared.image), std::move(prepared.mask)};
}

DetectionResult RootMeanSquareSimilarityDetector::detect(FrameContext& context) const {
    cv::Mat frame = detail::frame_region(context.frame().image, roi_);
    const int frame_channels = frame.channels() == 4 ? 3 : frame.channels();
    const int reference_channels = reference_.channels() == 4 ? 3 : reference_.channels();
    if (frame.dims != 2 || frame.size() != reference_.size() ||
        frame_channels != reference_channels) {
        throw std::invalid_argument("shape mismatch between frame and reference");
    }
    double total = 0.0;
    if (!floating_reference_ && frame.depth() == CV_8U) {
        total = static_cast<double>(
            detail::rms_8bit_squared_error(frame, reference_, component_count_)
        );
    } else {
        if (frame.channels() == 4) {
            cv::Mat bgr(frame.rows, frame.cols, CV_MAKETYPE(frame.depth(), 3));
            constexpr int channels[]{0, 0, 1, 1, 2, 2};
            cv::mixChannels(&frame, 1, &bgr, 1, channels, 3);
            frame = std::move(bgr);
        }
        detail::require_finite(frame, "root mean square similarity");
        // An 8-bit reference can still be compared with legacy non-8-bit frames.
        const auto prepared = floating_reference_
            ? *floating_reference_
            : prepare_floating_reference(reference_);
        cv::Mat difference;
        cv::subtract(detail::to_float64(frame), prepared.pixels, difference);
        total = detail::masked_sum(difference, prepared.mask, true);
    }
    const double error =
        std::sqrt(total) / std::sqrt(static_cast<double>(component_count_));
    return DetectionResult{detail::clamp_unit(1.0 - error / 255.0)};
}

std::vector<ReferenceImage> RootMeanSquareSimilarityDetector::reference_images() const {
    return {ReferenceImage{"reference", reference_.clone()}};
}

std::string RootMeanSquareSimilarityDetector::describe() const {
    return detail::detector_description("root mean square similarity", roi_);
}

}  // namespace divergencesplitter

#include "divergencesplitter/detector/detectors.hpp"

#include <opencv2/imgproc.hpp>

#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "divergencesplitter/detector/common.hpp"

namespace divergencesplitter {
namespace {

cv::Mat color_histogram(const cv::Mat& image, const cv::Mat& mask) {
    const int channels[] = {2, 1, 0};
    const int bins[] = {8, 8, 8};
    const float range[] = {0.0F, 256.0F};
    const float* ranges[] = {range, range, range};
    cv::Mat histogram;
    cv::calcHist(&image, 1, channels, mask, histogram, 3, bins, ranges);
    cv::normalize(histogram, histogram);
    return histogram;
}

}  // namespace

HistogramSimilarityDetector::HistogramSimilarityDetector(
    cv::Mat reference,
    std::optional<Region> roi
)
    : reference_(reference.clone()), roi_(roi) {
    if (reference_.depth() != CV_8U) {
        throw std::invalid_argument("reference must be an 8-bit image");
    }
    auto prepared = detail::prepare_reference_alpha(reference_);
    detail::require_bgr8(prepared.image);
    mask_ = std::move(prepared.mask);
    histogram_ = color_histogram(prepared.image, mask_);
    key_ = detail::make_detector_key("histogram_similarity", roi_, "v1", reference_);
}

DetectionResult HistogramSimilarityDetector::detect(FrameContext& context) const {
    const cv::Mat frame = detail::frame_region(context.frame().image, roi_);
    detail::validate_masked_frame(frame, mask_);
    const double distance = cv::compareHist(
        histogram_, color_histogram(frame, mask_), cv::HISTCMP_BHATTACHARYYA
    );
    return DetectionResult{detail::clamp_unit(1.0 - distance)};
}

std::vector<ReferenceImage> HistogramSimilarityDetector::reference_images() const {
    return {ReferenceImage{"reference", reference_.clone()}};
}

std::string HistogramSimilarityDetector::describe() const {
    return detail::detector_description("histogram similarity", roi_);
}

}  // namespace divergencesplitter

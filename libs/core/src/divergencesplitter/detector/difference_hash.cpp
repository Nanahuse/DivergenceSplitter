#include "divergencesplitter/detector/detectors.hpp"

#include <opencv2/imgproc.hpp>

#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "divergencesplitter/detector/common.hpp"

namespace divergencesplitter {
namespace {

constexpr int kMaximumHashSize = std::numeric_limits<int>::max() - 1;

void validate_hash_size(int hash_size) {
    if (hash_size <= 0 || hash_size > kMaximumHashSize) {
        throw std::invalid_argument("hash_size must be a positive integer below INT_MAX");
    }
}

cv::Mat dhash_bits(const cv::Mat& gray, int hash_size) {
    validate_hash_size(hash_size);
    cv::Mat resized;
    cv::resize(
        gray,
        resized,
        cv::Size{hash_size + 1, hash_size},
        0.0,
        0.0,
        cv::INTER_AREA
    );
    cv::Mat bits(resized.rows, resized.cols - 1, CV_8U);
    for (int row = 0; row < resized.rows; ++row) {
        const float* source = resized.ptr<float>(row);
        auto* target = bits.ptr<std::uint8_t>(row);
        for (int column = 0; column < bits.cols; ++column) {
            target[column] = source[column + 1] > source[column] ? 1 : 0;
        }
    }
    return bits;
}

cv::Mat frame_dhash_cached(
    FrameContext& context,
    int hash_size,
    const std::optional<Region>& region
) {
    const std::string key =
        "frame-dhash:" + std::to_string(hash_size) + ':' + detail::region_key(region);
    return context.cache().gray(key, [&context, hash_size, &region]() {
        return dhash_bits(detail::frame_gray(context, region), hash_size);
    });
}

}  // namespace

DifferenceHashSimilarityDetector::DifferenceHashSimilarityDetector(
    cv::Mat reference,
    int hash_size,
    std::optional<Region> roi
)
    : reference_(reference.clone()), hash_size_(hash_size), roi_(roi) {
    validate_hash_size(hash_size_);
    auto prepared = detail::prepare_reference_alpha(reference_);
    reference_hash_ = dhash_bits(detail::to_gray(prepared.image), hash_size_);
    key_ = detail::make_detector_key(
        "difference_hash_similarity",
        roi_,
        std::to_string(hash_size_),
        reference_
    );
}

DetectionResult DifferenceHashSimilarityDetector::detect(FrameContext& context) const {
    const cv::Mat frame_hash = frame_dhash_cached(context, hash_size_, roi_);
    if (frame_hash.size() != reference_hash_.size()) {
        throw std::invalid_argument("difference hash size mismatch");
    }
    cv::Mat difference;
    cv::absdiff(frame_hash, reference_hash_, difference);
    const double different = cv::sum(difference)[0];
    const double denominator = static_cast<double>(hash_size_) * hash_size_;
    return DetectionResult{detail::clamp_unit(1.0 - different / denominator)};
}

std::vector<ReferenceImage> DifferenceHashSimilarityDetector::reference_images() const {
    return {ReferenceImage{"reference", reference_.clone()}};
}

std::string DifferenceHashSimilarityDetector::describe() const {
    return detail::detector_description(
        "difference hash",
        "hash_size=" + std::to_string(hash_size_)
    );
}

}  // namespace divergencesplitter

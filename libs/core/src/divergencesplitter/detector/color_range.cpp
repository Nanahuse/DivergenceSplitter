#include "divergencesplitter/detector/detectors.hpp"

#include <opencv2/imgproc.hpp>

#include <cmath>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "divergencesplitter/detector/common.hpp"

namespace divergencesplitter {

ColorRangeDetector::ColorRangeDetector(
    std::vector<double> lower,
    std::vector<double> upper,
    std::optional<Region> roi
)
    : lower_(std::move(lower)), upper_(std::move(upper)), roi_(roi) {
    if (lower_.size() != 1 && lower_.size() != 3) {
        throw std::invalid_argument("color bound length must be 1 or 3");
    }
    if (lower_.size() != upper_.size()) {
        throw std::invalid_argument("color bound length mismatch");
    }
    for (std::size_t index = 0; index < lower_.size(); ++index) {
        if (!std::isfinite(lower_[index]) || !std::isfinite(upper_[index])) {
            throw std::invalid_argument("color bounds must be finite");
        }
        if (lower_[index] > upper_[index]) {
            throw std::invalid_argument("lower bound exceeds upper bound");
        }
    }
    std::string extra;
    for (std::size_t index = 0; index < lower_.size(); ++index) {
        extra += detail::sanitize_double(lower_[index]);
        extra += '/';
        extra += detail::sanitize_double(upper_[index]);
        extra += ';';
    }
    key_ = detail::make_detector_key("color_range", roi_, extra);
}

DetectionResult ColorRangeDetector::detect(FrameContext& context) const {
    cv::Mat frame = detail::frame_region(context.frame().image, roi_);
    detail::require_finite(frame, "color range");
    const int channels = detail::channel_count(frame);
    if (channels != static_cast<int>(lower_.size())) {
        throw std::invalid_argument("frame channel count does not match color bounds");
    }
    const cv::Scalar lower{lower_[0], lower_.size() > 1 ? lower_[1] : 0.0,
                           lower_.size() > 2 ? lower_[2] : 0.0, 0.0};
    const cv::Scalar upper{upper_[0], upper_.size() > 1 ? upper_[1] : 0.0,
                           upper_.size() > 2 ? upper_[2] : 0.0, 0.0};
    cv::Mat mask;
    cv::inRange(frame, lower, upper, mask);
    const double ratio = static_cast<double>(cv::countNonZero(mask)) /
                         static_cast<double>(mask.rows * mask.cols);
    return DetectionResult{detail::clamp_unit(ratio)};
}

std::string ColorRangeDetector::describe() const {
    return detail::detector_description("color range", roi_);
}

}  // namespace divergencesplitter

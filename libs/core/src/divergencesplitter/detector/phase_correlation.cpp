#include "divergencesplitter/detector/detectors.hpp"

#include <opencv2/imgproc.hpp>

#include <cmath>
#include <stdexcept>
#include <string>
#include <vector>

#include "divergencesplitter/detector/common.hpp"

namespace divergencesplitter {

PhaseCorrelationDetector::PhaseCorrelationDetector(cv::Mat reference, std::optional<Region> roi)
    : reference_(reference.clone()), roi_(roi) {
    auto prepared = detail::prepare_reference_alpha(reference_);
    reference_gray_ = detail::to_gray(prepared.image);
    key_ = detail::make_detector_key("phase_correlation", roi_, "v1", reference_);
}

DetectionResult PhaseCorrelationDetector::detect(FrameContext& context) const {
    const cv::Mat frame = detail::frame_gray(context, roi_);
    if (frame.size() != reference_gray_.size()) {
        throw std::invalid_argument("shape mismatch between frame and reference");
    }
    double response = 0.0;
    cv::phaseCorrelate(frame, reference_gray_, cv::noArray(), &response);
    if (!std::isfinite(response)) {
        throw std::invalid_argument("phase correlation produced a non-finite response");
    }
    return DetectionResult{detail::clamp_unit(response)};
}

std::vector<ReferenceImage> PhaseCorrelationDetector::reference_images() const {
    return {ReferenceImage{"reference", reference_.clone()}};
}

std::string PhaseCorrelationDetector::describe() const {
    return detail::detector_description("phase correlation", roi_);
}

}  // namespace divergencesplitter

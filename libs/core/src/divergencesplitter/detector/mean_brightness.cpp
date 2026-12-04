#include "divergencesplitter/detector/detectors.hpp"

#include <string>

#include "divergencesplitter/detector/common.hpp"

namespace divergencesplitter {

MeanBrightnessDetector::MeanBrightnessDetector(std::optional<Region> roi) : roi_(roi) {
    key_ = detail::make_detector_key("mean_brightness", roi_, "v1");
}

DetectionResult MeanBrightnessDetector::detect(FrameContext& context) const {
    cv::Mat frame = detail::frame_region(context.frame().image, roi_);
    detail::require_finite(frame, "mean brightness");
    const cv::Scalar mean = cv::mean(frame);
    double sum = 0.0;
    for (int channel = 0; channel < frame.channels(); ++channel) {
        sum += mean[channel];
    }
    const double value = sum / static_cast<double>(frame.channels());
    return DetectionResult{detail::clamp_unit(value / 255.0)};
}

std::string MeanBrightnessDetector::describe() const {
    return detail::detector_description("mean brightness", roi_);
}

}  // namespace divergencesplitter

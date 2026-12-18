#include "divergencesplitter/detector/detectors.hpp"

#include <opencv2/imgproc.hpp>

#include <cmath>
#include <stdexcept>
#include <utility>
#include <vector>

#include "divergencesplitter/detector/common.hpp"

namespace divergencesplitter {

TemplateMatchDetector::TemplateMatchDetector(cv::Mat reference, std::optional<Region> roi)
    : reference_(reference.clone()), roi_(roi) {
    auto prepared = detail::prepare_reference_alpha(reference_);
    double minimum = 0.0;
    double maximum = 0.0;
    bool byte_image = true;
    for (int channel = 0; channel < prepared.image.channels(); ++channel) {
        cv::Mat plane;
        cv::extractChannel(prepared.image, plane, channel);
        cv::minMaxLoc(plane, &minimum, &maximum);
        if ((prepared.image.depth() != CV_8U && prepared.image.depth() != CV_16U) ||
            minimum < 0.0 || maximum > 255.0) {
            byte_image = false;
        }
    }
    if (byte_image) {
        prepared.image.convertTo(template_, CV_8U);
    } else {
        prepared.image.convertTo(template_, CV_32F);
    }

    bool any_variation = false;
    for (int channel = 0; channel < template_.channels(); ++channel) {
        cv::Mat plane;
        cv::extractChannel(template_, plane, channel);
        cv::minMaxLoc(plane, &minimum, &maximum);
        if (minimum != maximum) {
            any_variation = true;
            break;
        }
    }
    if (!any_variation) {
        throw std::invalid_argument("template must contain spatial variation");
    }

    mask_ = std::move(prepared.mask);
    key_ = detail::make_detector_key("template_match", roi_, "v1", reference_);
}

DetectionResult TemplateMatchDetector::detect(FrameContext& context) const {
    cv::Mat frame = detail::frame_region(context.frame().image, roi_);
    detail::require_finite(frame, "template match");
    if (frame.dims != template_.dims) {
        throw std::invalid_argument("channel layout mismatch");
    }
    if (frame.channels() != template_.channels()) {
        throw std::invalid_argument("channel count mismatch");
    }
    if (template_.rows > frame.rows || template_.cols > frame.cols) {
        throw std::invalid_argument("template is larger than frame");
    }
    if (frame.depth() != template_.depth()) {
        cv::Mat converted;
        frame.convertTo(converted, template_.depth());
        frame = std::move(converted);
    }

    cv::Mat response;
    if (!mask_.empty()) {
        cv::matchTemplate(frame, template_, response, cv::TM_CCORR_NORMED, mask_);
    } else {
        cv::matchTemplate(frame, template_, response, cv::TM_CCOEFF_NORMED);
    }
    double minimum = 0.0;
    double score = 0.0;
    cv::minMaxLoc(response, &minimum, &score);
    if (!std::isfinite(score)) {
        throw std::invalid_argument("template match produced a non-finite score");
    }
    if (mask_.empty()) {
        score = (score + 1.0) / 2.0;
    }
    return DetectionResult{detail::clamp_unit(score)};
}

std::vector<ReferenceImage> TemplateMatchDetector::reference_images() const {
    return {ReferenceImage{"reference", reference_.clone()}};
}

std::string TemplateMatchDetector::describe() const {
    return detail::detector_description("template match", roi_);
}

}  // namespace divergencesplitter

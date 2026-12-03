#include "divergencesplitter/detector/common.hpp"

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cstdint>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <vector>

#include "divergencesplitter/detector/detector.hpp"

namespace divergencesplitter {
namespace {

constexpr std::uint64_t kFnvOffset = 1469598103934665603ULL;
constexpr std::uint64_t kFnvPrime = 1099511628211ULL;

std::uint64_t fnv1a(std::uint64_t hash, const void* data, std::size_t size) {
    const auto* bytes = static_cast<const unsigned char*>(data);
    for (std::size_t index = 0; index < size; ++index) {
        hash ^= bytes[index];
        hash *= kFnvPrime;
    }
    return hash;
}

void validate_region(const cv::Mat& image, const std::optional<Region>& region) {
    if (!region.has_value()) {
        return;
    }
    if (!region->valid()) {
        throw std::invalid_argument("region must be non-negative with positive dimensions");
    }
    if (region->x + region->width > image.cols || region->y + region->height > image.rows) {
        throw std::invalid_argument("region does not fit in image");
    }
}

std::string roi_suffix(const std::optional<Region>& region) {
    if (!region.has_value()) {
        return "full";
    }
    std::ostringstream stream;
    stream << region->x << ',' << region->y << ',' << region->width << ',' << region->height;
    return stream.str();
}

unsigned int squared_byte_difference(unsigned char frame, unsigned char reference) {
    const int difference = static_cast<int>(frame) - static_cast<int>(reference);
    return static_cast<unsigned int>(difference * difference);
}

}  // namespace

namespace detail {

PreparedReference prepare_reference_alpha(const cv::Mat& reference) {
    if (reference.empty()) {
        throw std::invalid_argument("reference image is empty");
    }
    if (reference.dims != 2) {
        throw std::invalid_argument("reference image must be two-dimensional");
    }

    const int channels = reference.channels();
    if (channels == 4) {
        std::vector<cv::Mat> parts;
        cv::split(reference, parts);
        const cv::Mat& alpha = parts[3];
        double minimum = 0.0;
        double maximum = 0.0;
        cv::minMaxLoc(alpha, &minimum, &maximum);
        if (maximum <= 0.0) {
            throw std::invalid_argument("reference alpha mask has no valid pixels");
        }
        cv::Mat binary;
        cv::compare(alpha, 255, binary, cv::CMP_EQ);
        if (cv::countNonZero(binary) != cv::countNonZero(alpha)) {
            throw std::invalid_argument("reference alpha must contain only 0 or 255");
        }
        if (cv::countNonZero(binary) == alpha.total()) {
            cv::Mat bgr;
            cv::cvtColor(reference, bgr, cv::COLOR_BGRA2BGR);
            return PreparedReference{std::move(bgr), {}};
        }
        cv::Mat bgr;
        cv::cvtColor(reference, bgr, cv::COLOR_BGRA2BGR);
        return PreparedReference{std::move(bgr), std::move(binary)};
    }
    if (channels != 1 && channels != 3) {
        throw std::invalid_argument("unsupported reference channel layout");
    }
    return PreparedReference{reference, {}};
}

cv::Mat to_gray(const cv::Mat& image) {
    require_finite(image, "grayscale conversion");
    cv::Mat float_image;
    image.convertTo(float_image, CV_32F);
    cv::Mat gray;
    switch (float_image.channels()) {
        case 1:
            gray = float_image;
            break;
        case 3:
            cv::cvtColor(float_image, gray, cv::COLOR_BGR2GRAY);
            break;
        case 4:
            cv::cvtColor(float_image, gray, cv::COLOR_BGRA2GRAY);
            break;
        default:
            throw std::invalid_argument("unsupported image shape for grayscale");
    }
    return gray;
}

double clamp_unit(double value) {
    return std::clamp(value, 0.0, 1.0);
}

cv::Mat frame_region(const cv::Mat& image, const std::optional<Region>& region) {
    if (image.empty()) {
        throw std::invalid_argument("frame is empty");
    }
    validate_region(image, region);
    if (!region.has_value()) {
        return image;
    }
    return image(cv::Rect{region->x, region->y, region->width, region->height});
}

cv::Mat frame_gray(FrameContext& context, const std::optional<Region>& region) {
    const std::string key = "frame-gray:" + region_key(region);
    return context.cache().gray(key, [&context, &region]() {
        return to_gray(frame_region(context.frame().image, region));
    });
}

std::string region_key(const std::optional<Region>& region) {
    return roi_suffix(region);
}

std::string detector_description(std::string_view name, std::string_view details) {
    std::string description{name};
    description += " (";
    description += details;
    description += ')';
    return description;
}

std::string detector_description(
    std::string_view name,
    const std::optional<Region>& region
) {
    return detector_description(name, region_key(region));
}

std::string mat_hash(const cv::Mat& image) {
    if (image.empty()) {
        return "empty";
    }
    std::uint64_t hash = kFnvOffset;
    hash = fnv1a(hash, &image.rows, sizeof(image.rows));
    hash = fnv1a(hash, &image.cols, sizeof(image.cols));
    const int type = image.type();
    hash = fnv1a(hash, &type, sizeof(type));
    for (int row = 0; row < image.rows; ++row) {
        hash = fnv1a(
            hash,
            image.ptr(row),
            static_cast<std::size_t>(image.cols) * image.elemSize()
        );
    }
    std::ostringstream stream;
    stream << std::hex << hash;
    return stream.str();
}

std::string make_detector_key(
    std::string_view type,
    const std::optional<Region>& region,
    std::string_view extra,
    const cv::Mat& reference
) {
    std::string key{type};
    key += ':';
    key += region_key(region);
    key += ':';
    key += extra;
    if (!reference.empty()) {
        key += ':';
        key += mat_hash(reference);
    }
    return key;
}

void require_finite(const cv::Mat& image, std::string_view context) {
    if (image.empty()) {
        throw std::invalid_argument(std::string(context) + ": image is empty");
    }
    if (image.depth() == CV_32F || image.depth() == CV_64F) {
        if (!cv::checkRange(image, true)) {
            throw std::invalid_argument(std::string(context) + ": image values must be finite");
        }
    }
}

int channel_count(const cv::Mat& image) {
    if (image.dims != 2) {
        throw std::invalid_argument("unsupported image dimensions");
    }
    return image.channels();
}

void require_bgr8(const cv::Mat& image) {
    if (image.empty() || image.dims != 2 || image.type() != CV_8UC3) {
        throw std::invalid_argument("image must be a non-empty 8-bit 3-channel BGR image");
    }
}

void validate_masked_frame(const cv::Mat& image, const cv::Mat& mask) {
    require_bgr8(image);
    if (!mask.empty() && image.size() != mask.size()) {
        throw std::invalid_argument("frame shape must match reference shape when masked");
    }
}

cv::Mat to_float64(const cv::Mat& image) {
    cv::Mat result;
    image.convertTo(result, CV_64F);
    return result;
}

double masked_sum(const cv::Mat& image, const cv::Mat& mask, bool squared) {
    cv::Mat values;
    if (squared) {
        cv::multiply(image, image, values);
    } else {
        cv::absdiff(image, cv::Mat::zeros(image.size(), image.type()), values);
    }
    if (!mask.empty()) {
        cv::Mat mask_float;
        mask.convertTo(mask_float, CV_64F, 1.0 / 255.0);
        if (values.channels() > 1) {
            std::vector<cv::Mat> channels;
            cv::split(values, channels);
            cv::Mat total = cv::Mat::zeros(values.size(), CV_64F);
            for (auto& channel : channels) {
                cv::Mat weighted;
                cv::multiply(channel, mask_float, weighted);
                total += weighted;
            }
            values = std::move(total);
        } else {
            cv::multiply(values, mask_float, values);
        }
    }
    double total = 0.0;
    for (int channel = 0; channel < values.channels(); ++channel) {
        total += cv::sum(values)[channel];
    }
    return total;
}

std::size_t rms_8bit_component_count(const cv::Mat& reference) {
    if (reference.empty()) {
        throw std::invalid_argument("reference image is empty");
    }
    if (reference.dims != 2) {
        throw std::invalid_argument("reference image must be two-dimensional");
    }
    const int channels = reference.channels();
    if (channels == 1 || channels == 3) {
        return reference.total() * channels;
    }
    if (channels != 4) {
        throw std::invalid_argument("unsupported reference channel layout");
    }
    std::size_t pixels = 0;
    for (int row = 0; row < reference.rows; ++row) {
        const auto* data = reference.ptr<cv::Vec4b>(row);
        for (int col = 0; col < reference.cols; ++col) {
            const auto alpha = data[col][3];
            if (alpha != 0 && alpha != 255) {
                throw std::invalid_argument("reference alpha must contain only 0 or 255");
            }
            pixels += alpha == 255;
        }
    }
    if (pixels == 0) {
        throw std::invalid_argument("reference alpha mask has no valid pixels");
    }
    return pixels * 3;
}

std::uint64_t rms_8bit_squared_error(
    const cv::Mat& frame,
    const cv::Mat& reference,
    std::size_t component_count
) {
    const int frame_channels = frame.channels();
    const int reference_channels = reference.channels();
    std::uint64_t total = 0;
    if (frame_channels == reference_channels && reference_channels != 4) {
        const auto row_components = static_cast<std::size_t>(frame.cols) * frame_channels;
        for (int row = 0; row < frame.rows; ++row) {
            const auto* input = frame.ptr<unsigned char>(row);
            const auto* target = reference.ptr<unsigned char>(row);
            for (std::size_t i = 0; i < row_components; ++i) {
                total += squared_byte_difference(input[i], target[i]);
            }
        }
        return total;
    }

    const bool masked = reference_channels == 4 && component_count < reference.total() * 3;
    for (int row = 0; row < frame.rows; ++row) {
        const auto* input = frame.ptr<unsigned char>(row);
        const auto* target = reference.ptr<unsigned char>(row);
        for (int col = 0; col < frame.cols;
             ++col, input += frame_channels, target += reference_channels) {
            if (!masked || target[3] == 255) {
                total += squared_byte_difference(input[0], target[0])
                    + squared_byte_difference(input[1], target[1])
                    + squared_byte_difference(input[2], target[2]);
            }
        }
    }
    return total;
}

std::string sanitize_double(double value) {
    std::ostringstream stream;
    stream.precision(17);
    stream << value;
    return stream.str();
}

}  // namespace detail

DetectionResult detect_cached(FrameContext& context, const DetectorPtr& detector) {
    if (!detector) {
        throw std::invalid_argument("detector is null");
    }
    return context.cache().detection(detector->cache_key(), [&context, &detector]() {
        return detector->detect(context);
    });
}

}  // namespace divergencesplitter

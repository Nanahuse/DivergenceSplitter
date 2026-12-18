#include "image_data_url.hpp"

#include <opencv2/imgcodecs.hpp>

#include <cstdint>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

#include "divergencesplitter/scenario/editor/document.hpp"

namespace divergencesplitter::scenario_builder {
namespace {

std::vector<unsigned char> read_binary_file(const std::filesystem::path& path) {
    std::ifstream stream{path, std::ios::binary};
    if (!stream) {
        throw std::runtime_error(
            "could not open image file: " + scenario_editor::path_to_utf8(path)
        );
    }
    return {
        std::istreambuf_iterator<char>{stream},
        std::istreambuf_iterator<char>{},
    };
}

std::string base64_encode(const std::vector<unsigned char>& bytes) {
    static constexpr char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string result;
    result.reserve((bytes.size() + 2) / 3 * 4);
    for (std::size_t index = 0; index < bytes.size(); index += 3) {
        const std::uint32_t first = bytes[index];
        const std::uint32_t second = index + 1 < bytes.size() ? bytes[index + 1] : 0;
        const std::uint32_t third = index + 2 < bytes.size() ? bytes[index + 2] : 0;
        const std::uint32_t value = (first << 16) | (second << 8) | third;
        result.push_back(alphabet[(value >> 18) & 0x3F]);
        result.push_back(alphabet[(value >> 12) & 0x3F]);
        result.push_back(index + 1 < bytes.size() ? alphabet[(value >> 6) & 0x3F] : '=');
        result.push_back(index + 2 < bytes.size() ? alphabet[value & 0x3F] : '=');
    }
    return result;
}

}  // namespace

std::string image_data_url(const std::filesystem::path& path) {
    const auto bytes = read_binary_file(path);
    if (bytes.empty()) {
        throw std::runtime_error(
            "image file is empty: " + scenario_editor::path_to_utf8(path)
        );
    }
    cv::Mat image = cv::imdecode(bytes, cv::IMREAD_UNCHANGED);
    if (image.empty()) {
        throw std::runtime_error(
            "could not decode image: " + scenario_editor::path_to_utf8(path)
        );
    }
    std::vector<unsigned char> png;
    if (!cv::imencode(".png", image, png)) {
        throw std::runtime_error(
            "could not encode image for preview: " + scenario_editor::path_to_utf8(path)
        );
    }
    return "data:image/png;base64," + base64_encode(png);
}

}  // namespace divergencesplitter::scenario_builder
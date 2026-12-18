#include "divergencesplitter/configuration/configuration.hpp"

#include <nlohmann/json.hpp>

#include "divergencesplitter/configuration/configuration_codec.hpp"

#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace divergencesplitter {
namespace {

using json = nlohmann::json;

[[noreturn]] void fail(const std::string& message) {
    throw ConfigurationError(message);
}

std::string read_file(const std::filesystem::path& path) {
    try {
        std::ifstream stream{path, std::ios::binary};
        if (!stream) {
            fail("could not open configuration file: " + path.string());
        }
        std::ostringstream content;
        content << stream.rdbuf();
        return content.str();
    } catch (const ConfigurationError&) {
        throw;
    } catch (const std::exception& error) {
        fail("could not parse configuration file: " + std::string(error.what()));
    }
}

void write_json_file(
    const std::filesystem::path& path,
    const json& document,
    std::string_view failure_prefix
) {
    std::ofstream stream{path, std::ios::binary};
    if (!stream) {
        fail(std::string(failure_prefix) + ": " + path.string());
    }
    stream << document.dump(2) << '\n';
}

}  // namespace

ProfileLoadResult load_profile(const std::filesystem::path& path) {
    return decode_profile(read_file(path));
}

void save_profile(const std::filesystem::path& path, const Profile& profile) {
    write_json_file(path, encode_profile(profile), "could not write profile");
}

AppSettings load_app_settings(const std::filesystem::path& path) {
    return decode_app_settings(read_file(path));
}

void save_app_settings(const std::filesystem::path& path, const AppSettings& settings) {
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path());
    }
    write_json_file(path, encode_app_settings(settings), "could not write app settings");
}

std::optional<CameraBackend> parse_camera_backend_string(std::string_view value) {
    return parse_camera_backend(value);
}

ResizeInterpolation parse_interpolation_string(std::string_view value) {
    const auto parsed = try_parse_interpolation_string(value);
    if (!parsed.has_value()) {
        fail("unsupported interpolation: " + std::string(value));
    }
    return *parsed;
}

std::optional<ResizeInterpolation> try_parse_interpolation_string(std::string_view value) {
    return parse_resize_interpolation(value);
}

}  // namespace divergencesplitter

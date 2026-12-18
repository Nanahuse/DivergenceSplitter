#include "divergencesplitter/configuration/environment.hpp"

#include <chrono>
#include <cstdlib>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>

namespace divergencesplitter {
namespace {

std::filesystem::path path_from_environment(std::string_view value) {
    return std::filesystem::path{std::string{value}};
}

std::string environment_value(const char* name) {
    const char* value = std::getenv(name);
    return value == nullptr ? std::string{} : std::string{value};
}

}  // namespace

std::filesystem::path windows_application_data_directory(
    std::string_view appdata,
    std::string_view userprofile
) {
    const bool appdata_available = !appdata.empty();
    const std::filesystem::path base = appdata_available
        ? path_from_environment(appdata)
        : path_from_environment(userprofile) / "AppData" / "Roaming";
    return base / "DivergenceSplitter";
}

std::filesystem::path non_windows_application_data_directory(
    std::string_view xdg_config_home,
    std::string_view home
) {
    const bool xdg_available = !xdg_config_home.empty();
    const std::filesystem::path base = xdg_available
        ? path_from_environment(xdg_config_home)
        : path_from_environment(home) / ".config";
    return base / "DivergenceSplitter";
}

std::filesystem::path application_data_directory() {
#ifdef _WIN32
    return windows_application_data_directory(
        environment_value("APPDATA"),
        environment_value("USERPROFILE")
    );
#else
    return non_windows_application_data_directory(
        environment_value("XDG_CONFIG_HOME"),
        environment_value("HOME")
    );
#endif
}

std::filesystem::path default_settings_path() {
    return application_data_directory() / "settings.json";
}

std::filesystem::path default_log_path() {
    return application_data_directory() / "diagnostics.log";
}

std::string current_timestamp() {
    const auto now = std::chrono::system_clock::now();
    const auto time = std::chrono::system_clock::to_time_t(now);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &time);
#else
    localtime_r(&time, &local);
#endif
    std::ostringstream stream;
    stream << std::put_time(&local, "%Y-%m-%dT%H:%M:%S");
    return stream.str();
}

}  // namespace divergencesplitter

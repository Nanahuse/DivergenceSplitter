#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace divergencesplitter {

// Platform-neutral entry points used by application_data_directory().
[[nodiscard]] std::filesystem::path windows_application_data_directory(
    std::string_view appdata,
    std::string_view userprofile
);
[[nodiscard]] std::filesystem::path non_windows_application_data_directory(
    std::string_view xdg_config_home,
    std::string_view home
);

[[nodiscard]] std::filesystem::path application_data_directory();
[[nodiscard]] std::filesystem::path default_settings_path();
[[nodiscard]] std::filesystem::path default_log_path();
[[nodiscard]] std::string current_timestamp();

}  // namespace divergencesplitter

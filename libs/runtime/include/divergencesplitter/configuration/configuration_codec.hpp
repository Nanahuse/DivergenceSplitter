#pragma once

#include <nlohmann/json.hpp>

#include <string_view>

#include "divergencesplitter/configuration/configuration.hpp"

namespace divergencesplitter {

// Parses a Profile JSON document without touching the filesystem.
[[nodiscard]] ProfileLoadResult decode_profile(std::string_view json_text);
[[nodiscard]] ProfileLoadResult decode_profile_json(const nlohmann::json& document);

// Converts a Profile to its JSON representation. The result does not contain a trailing newline.
[[nodiscard]] nlohmann::json encode_profile(const Profile& profile);

// Parses an AppSettings JSON document without touching the filesystem.
[[nodiscard]] AppSettings decode_app_settings(std::string_view json_text);
[[nodiscard]] AppSettings decode_app_settings_json(const nlohmann::json& document);

// Converts AppSettings to its JSON representation. The result does not contain a trailing newline.
[[nodiscard]] nlohmann::json encode_app_settings(const AppSettings& settings);

}  // namespace divergencesplitter

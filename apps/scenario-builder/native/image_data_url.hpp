#pragma once

#include <filesystem>
#include <string>

namespace divergencesplitter::scenario_builder {

[[nodiscard]] std::string image_data_url(const std::filesystem::path& path);

}  // namespace divergencesplitter::scenario_builder

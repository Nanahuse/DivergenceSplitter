#pragma once

#include <filesystem>
#include <string_view>

#include "divergencesplitter/scenario/editor/document.hpp"

namespace divergencesplitter::scenario_editor::detail {

[[nodiscard]] scenario::v2::Definitions load_shared_definitions_file(
    const std::filesystem::path& shared_path,
    std::string_view display_reference = {}
);

// Re-reads the referenced shared definitions from disk so save validation uses
// the current file instead of the definitions cached when the scenario opened.
[[nodiscard]] ScenarioDocument refresh_shared_definitions_for_save(
    const ScenarioDocument& document,
    const std::filesystem::path& scenario_directory
);

// Applies save-time shared-definition safety checks and returns a copy with
// external definitions refreshed from disk. Callers must use the returned
// document for both workspace asset validation and export.
[[nodiscard]] ScenarioDocument prepare_scenario_document_for_save(
    const ScenarioDocument& document,
    const std::filesystem::path& path,
    const std::filesystem::path& shared_definitions_directory
);

// Writes a prepared document atomically after validating the exported YAML.
void save_prepared_scenario_document(
    const ScenarioDocument& document,
    const std::filesystem::path& path
);

}  // namespace divergencesplitter::scenario_editor::detail

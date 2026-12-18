#pragma once

#include <filesystem>

#include "divergencesplitter/scenario/editor/document.hpp"

namespace divergencesplitter::scenario_editor::detail {

// Re-reads the referenced shared definitions from disk so save validation uses
// the current file instead of the definitions cached when the scenario opened.
[[nodiscard]] ScenarioDocument refresh_shared_definitions_for_save(
    const ScenarioDocument& document,
    const std::filesystem::path& scenario_directory
);

}  // namespace divergencesplitter::scenario_editor::detail

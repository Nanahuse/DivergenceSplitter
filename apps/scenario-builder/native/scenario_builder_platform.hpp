#pragma once

#include <filesystem>
#include <string_view>

namespace divergencesplitter::scenario_builder {

enum class DiscardChangesDecision {
    save,
    discard,
    cancel,
};

class ScenarioBuilderPlatform {
public:
    virtual ~ScenarioBuilderPlatform() = default;

    [[nodiscard]] virtual std::filesystem::path pick_open_scenario(
        const std::filesystem::path& initial_directory
    ) = 0;
    [[nodiscard]] virtual std::filesystem::path pick_save_scenario(
        const std::filesystem::path& current,
        const std::filesystem::path& initial_directory
    ) = 0;
    [[nodiscard]] virtual std::filesystem::path pick_image(
        const std::filesystem::path& initial_directory
    ) = 0;
    [[nodiscard]] virtual std::filesystem::path pick_shared_definitions(
        const std::filesystem::path& initial_directory
    ) = 0;
    [[nodiscard]] virtual std::filesystem::path pick_workspace() = 0;
    [[nodiscard]] virtual DiscardChangesDecision confirm_discard_changes() = 0;
    virtual void show_warning(std::string_view message) = 0;
    virtual void show_error(std::string_view message) = 0;
};

}  // namespace divergencesplitter::scenario_builder

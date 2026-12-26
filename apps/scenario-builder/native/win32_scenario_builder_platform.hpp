#pragma once

#include <windows.h>

#include <filesystem>
#include <string_view>

#include "scenario_builder_platform.hpp"

namespace divergencesplitter::scenario_builder {

// Win32 implementation of the host services used by ScenarioBuilderApplication.
// File and message dialogs are the only user-visible side effects.
class Win32ScenarioBuilderPlatform final : public ScenarioBuilderPlatform {
public:
    Win32ScenarioBuilderPlatform() = default;
    explicit Win32ScenarioBuilderPlatform(HWND owner) noexcept : owner_(owner) {}

    void set_owner(HWND owner) noexcept { owner_ = owner; }

    [[nodiscard]] std::filesystem::path pick_open_scenario(
        const std::filesystem::path& initial_directory
    ) override;
    [[nodiscard]] std::filesystem::path pick_save_scenario(
        const std::filesystem::path& current,
        const std::filesystem::path& initial_directory
    ) override;
    [[nodiscard]] std::filesystem::path pick_image(
        const std::filesystem::path& initial_directory
    ) override;
    [[nodiscard]] std::filesystem::path pick_shared_definitions(
        const std::filesystem::path& initial_directory
    ) override;
    [[nodiscard]] std::filesystem::path pick_workspace() override;
    [[nodiscard]] DiscardChangesDecision confirm_discard_changes() override;
    void show_warning(std::string_view message) override;
    void show_error(std::string_view message) override;

private:
    HWND owner_{};
};

}  // namespace divergencesplitter::scenario_builder

#pragma once

#include <filesystem>
#include <functional>
#include <string>

#include "divergencesplitter/configuration/configuration.hpp"

namespace divergencesplitter::ui {

struct ProfileValidationEnvironment {
    bool ndi_available{};
    std::string ndi_unavailable_message;
};

struct ProfileValidationResult {
    bool valid{};
    std::string message;

    [[nodiscard]] explicit operator bool() const noexcept { return valid; }
};

class ProfileDraftValidator {
public:
    using ScenarioLoader =
        std::function<void(const std::filesystem::path&, const SourceConfiguration&)>;

    explicit ProfileDraftValidator(ScenarioLoader scenario_loader = {});

    [[nodiscard]] ProfileValidationResult validate(
        const Profile& profile,
        const ProfileValidationEnvironment& environment
    ) const;

private:
    ScenarioLoader scenario_loader_;
};

}  // namespace divergencesplitter::ui

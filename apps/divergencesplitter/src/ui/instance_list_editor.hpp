#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "divergencesplitter/configuration/configuration.hpp"

namespace divergencesplitter::ui {

class InstanceListEditor {
public:
    using BrowseScenario =
        std::function<std::optional<std::string>(const std::string& current)>;

    explicit InstanceListEditor(BrowseScenario browse_scenario = {});

    [[nodiscard]] std::optional<std::vector<InstanceConfiguration>> draw(
        const std::vector<InstanceConfiguration>& instances
    );

private:
    BrowseScenario browse_scenario_;
};

}  // namespace divergencesplitter::ui

#pragma once

#include <optional>

#include "divergencesplitter/configuration/configuration.hpp"

namespace divergencesplitter::ui {

class TransformEditor {
public:
    [[nodiscard]] std::optional<TransformConfiguration> draw(
        const TransformConfiguration& source,
        float dpi_scale
    );
};

}  // namespace divergencesplitter::ui

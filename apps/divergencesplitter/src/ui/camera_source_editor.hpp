#pragma once

#include <optional>

#include "divergencesplitter/configuration/configuration.hpp"

namespace divergencesplitter::ui {

class SourceDiscoveryState;

class CameraSourceEditor {
public:
    explicit CameraSourceEditor(SourceDiscoveryState& source_discovery);

    [[nodiscard]] std::optional<CameraSourceConfiguration> draw(
        const CameraSourceConfiguration& source,
        float dpi_scale
    );

private:
    SourceDiscoveryState& source_discovery_;
};

}  // namespace divergencesplitter::ui

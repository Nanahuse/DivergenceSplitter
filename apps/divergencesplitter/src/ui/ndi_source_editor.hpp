#pragma once

#include <optional>

#include "divergencesplitter/configuration/configuration.hpp"

namespace divergencesplitter::ui {

class SourceDiscoveryState;

void draw_ndi_runtime_help();

class NdiSourceEditor {
public:
    explicit NdiSourceEditor(SourceDiscoveryState& source_discovery);

    [[nodiscard]] std::optional<NdiSourceConfiguration> draw(
        const NdiSourceConfiguration& source,
        bool ndi_available,
        float dpi_scale
    );

private:
    SourceDiscoveryState& source_discovery_;
};

}  // namespace divergencesplitter::ui

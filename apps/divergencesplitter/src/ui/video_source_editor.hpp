#pragma once

#include <functional>
#include <optional>
#include <string>

#include "divergencesplitter/configuration/configuration.hpp"

namespace divergencesplitter::ui {

class VideoSourceEditor {
public:
    using Browse = std::function<std::optional<std::string>(const std::string& current)>;

    explicit VideoSourceEditor(Browse browse = {});

    [[nodiscard]] std::optional<VideoSourceConfiguration> draw(
        const VideoSourceConfiguration& source,
        float dpi_scale
    );

private:
    Browse browse_;
};

}  // namespace divergencesplitter::ui

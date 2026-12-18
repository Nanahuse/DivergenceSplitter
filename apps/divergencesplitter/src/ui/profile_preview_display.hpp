#pragma once

#include <d3d11.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include <opencv2/core.hpp>

#include "image_texture.hpp"

namespace divergencesplitter::ui {

struct ProfilePreviewSnapshot;

class ProfilePreviewDisplay {
public:
    using Uploader = std::function<bool(
        ImageTexture& texture,
        ID3D11Device* device,
        ID3D11DeviceContext* context,
        const cv::Mat& image
    )>;

    explicit ProfilePreviewDisplay(Uploader uploader = {});

    void reset();
    void update(
        const ProfilePreviewSnapshot& snapshot,
        ID3D11Device* device,
        ID3D11DeviceContext* context
    );

    [[nodiscard]] const ImageTexture& texture() const noexcept { return texture_; }
    [[nodiscard]] const std::string& upload_status() const noexcept {
        return upload_status_;
    }

private:
    Uploader uploader_;
    ImageTexture texture_;
    std::string upload_status_;
    std::optional<std::uint64_t> uploaded_revision_;
};

}  // namespace divergencesplitter::ui

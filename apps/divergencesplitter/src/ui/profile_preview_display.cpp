#include "profile_preview_display.hpp"

#include <utility>

#include "profile_preview.hpp"

namespace divergencesplitter::ui {
namespace {

bool upload_preview(
    ImageTexture& texture,
    ID3D11Device* device,
    ID3D11DeviceContext* context,
    const cv::Mat& image
) {
    return texture.update(device, context, image);
}

}  // namespace

ProfilePreviewDisplay::ProfilePreviewDisplay(Uploader uploader)
    : uploader_(uploader ? std::move(uploader) : Uploader{upload_preview}) {}

void ProfilePreviewDisplay::reset() {
    texture_.clear();
    upload_status_.clear();
    next_upload_ = 0.0;
}

void ProfilePreviewDisplay::update(
    const ProfilePreviewSnapshot& snapshot,
    ID3D11Device* device,
    ID3D11DeviceContext* context,
    double now
) {
    if (snapshot.image.empty()) {
        texture_.clear();
        upload_status_.clear();
        next_upload_ = now + 0.1;
        return;
    }
    if (now < next_upload_) {
        return;
    }
    next_upload_ = now + 0.1;
    if (!uploader_(texture_, device, context, snapshot.image)) {
        upload_status_ = "Could not upload the preview image.";
        return;
    }
    upload_status_.clear();
}

}  // namespace divergencesplitter::ui

#include <gtest/gtest.h>

#include <d3d11.h>
#include <wrl/client.h>

#include <opencv2/core.hpp>

#include <string>

#include "profile_preview.hpp"
#include "profile_preview_display.hpp"

namespace divergencesplitter::ui {

TEST(ProfilePreviewDisplayTest, ResetClearsTextureAndUploadStatus) {
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(
        nullptr,
        D3D_DRIVER_TYPE_WARP,
        nullptr,
        0,
        nullptr,
        0,
        D3D11_SDK_VERSION,
        &device,
        nullptr,
        &context
    )));

    bool fail_upload = true;
    ProfilePreviewDisplay display(
        [&fail_upload](
            ImageTexture& texture,
            ID3D11Device* device,
            ID3D11DeviceContext* context,
            const cv::Mat& image
        ) {
            if (fail_upload) {
                return false;
            }
            return texture.update(device, context, image);
        }
    );
    ProfilePreviewSnapshot snapshot;
    snapshot.image = cv::Mat(8, 16, CV_8UC3, cv::Scalar::all(10));

    display.update(snapshot, device.Get(), context.Get(), 1.0);
    EXPECT_FALSE(display.texture().valid());
    EXPECT_EQ(display.upload_status(), "Could not upload the preview image.");

    fail_upload = false;
    display.update(snapshot, device.Get(), context.Get(), 1.1);
    EXPECT_TRUE(display.texture().valid());
    EXPECT_TRUE(display.upload_status().empty());

    display.reset();
    EXPECT_FALSE(display.texture().valid());
    EXPECT_TRUE(display.upload_status().empty());
}

}  // namespace divergencesplitter::ui

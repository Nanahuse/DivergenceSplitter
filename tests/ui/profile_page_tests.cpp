#include <gtest/gtest.h>

#include <d3d11.h>
#include <wrl/client.h>

#include <opencv2/core.hpp>

#include <string>

#include "profile_preview.hpp"
#include "profile_preview_display.hpp"

namespace divergencesplitter::ui {

class ProfilePreviewDisplayTest : public ::testing::Test {
protected:
    void SetUp() override {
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
    }

    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
};

TEST_F(ProfilePreviewDisplayTest, ResetClearsTextureAndUploadStatus) {
    bool fail_upload = false;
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
    EXPECT_TRUE(display.texture().valid());
    EXPECT_TRUE(display.upload_status().empty());

    fail_upload = true;
    display.update(snapshot, device.Get(), context.Get(), 1.1);
    EXPECT_TRUE(display.texture().valid());
    EXPECT_EQ(display.upload_status(), "Could not upload the preview image.");

    display.reset();
    EXPECT_FALSE(display.texture().valid());
    EXPECT_TRUE(display.upload_status().empty());
}

TEST_F(ProfilePreviewDisplayTest, EmptySnapshotPreservesUploadInterval) {
    int upload_count = 0;
    ProfilePreviewDisplay display(
        [&upload_count](
            ImageTexture& texture,
            ID3D11Device* device,
            ID3D11DeviceContext* context,
            const cv::Mat& image
        ) {
            ++upload_count;
            return texture.update(device, context, image);
        }
    );
    ProfilePreviewSnapshot snapshot;
    snapshot.image = cv::Mat(8, 16, CV_8UC3, cv::Scalar::all(10));
    const ProfilePreviewSnapshot empty_snapshot;

    display.update(snapshot, device.Get(), context.Get(), 1.0);
    ASSERT_EQ(upload_count, 1);
    ASSERT_TRUE(display.texture().valid());

    display.update(empty_snapshot, device.Get(), context.Get(), 1.02);
    EXPECT_EQ(upload_count, 1);
    EXPECT_FALSE(display.texture().valid());
    EXPECT_TRUE(display.upload_status().empty());

    display.update(snapshot, device.Get(), context.Get(), 1.04);
    EXPECT_EQ(upload_count, 1);
    EXPECT_FALSE(display.texture().valid());

    display.update(snapshot, device.Get(), context.Get(), 1.12);
    EXPECT_EQ(upload_count, 2);
    EXPECT_TRUE(display.texture().valid());

    display.reset();
    display.update(snapshot, device.Get(), context.Get(), 1.13);
    EXPECT_EQ(upload_count, 3);
    EXPECT_TRUE(display.texture().valid());
}

}  // namespace divergencesplitter::ui

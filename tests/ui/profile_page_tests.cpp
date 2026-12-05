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
    snapshot.revision = 1;
    snapshot.image = cv::Mat(8, 16, CV_8UC3, cv::Scalar::all(10));

    display.update(snapshot, device.Get(), context.Get());
    EXPECT_TRUE(display.texture().valid());
    EXPECT_TRUE(display.upload_status().empty());

    fail_upload = true;
    snapshot.revision = 2;
    snapshot.image = cv::Mat(8, 16, CV_8UC3, cv::Scalar::all(20));
    display.update(snapshot, device.Get(), context.Get());
    EXPECT_TRUE(display.texture().valid());
    EXPECT_EQ(display.upload_status(), "Could not upload the preview image.");

    display.reset();
    EXPECT_FALSE(display.texture().valid());
    EXPECT_TRUE(display.upload_status().empty());
}

TEST_F(ProfilePreviewDisplayTest, UploadsNewRevisionsImmediatelyAndOnce) {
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
    snapshot.revision = 1;
    snapshot.image = cv::Mat(8, 16, CV_8UC3, cv::Scalar::all(10));

    display.update(snapshot, device.Get(), context.Get());
    EXPECT_EQ(upload_count, 1);
    EXPECT_TRUE(display.texture().valid());

    display.update(snapshot, device.Get(), context.Get());
    EXPECT_EQ(upload_count, 1);
    EXPECT_TRUE(display.upload_status().empty());

    snapshot.revision = 2;
    snapshot.image = cv::Mat(8, 16, CV_8UC3, cv::Scalar::all(20));
    display.update(snapshot, device.Get(), context.Get());
    EXPECT_EQ(upload_count, 2);
    EXPECT_TRUE(display.texture().valid());
}

TEST_F(ProfilePreviewDisplayTest, RetriesFailedUploadBeforeSuppressingRevision) {
    int upload_count = 0;
    bool fail_upload = true;
    ProfilePreviewDisplay display(
        [&upload_count, &fail_upload](
            ImageTexture& texture,
            ID3D11Device* device,
            ID3D11DeviceContext* context,
            const cv::Mat& image
        ) {
            ++upload_count;
            if (fail_upload) {
                return false;
            }
            return texture.update(device, context, image);
        }
    );
    ProfilePreviewSnapshot snapshot;
    snapshot.revision = 1;
    snapshot.image = cv::Mat(8, 16, CV_8UC3, cv::Scalar::all(10));

    display.update(snapshot, device.Get(), context.Get());
    EXPECT_EQ(upload_count, 1);
    EXPECT_FALSE(display.texture().valid());
    EXPECT_EQ(display.upload_status(), "Could not upload the preview image.");

    fail_upload = false;
    display.update(snapshot, device.Get(), context.Get());
    EXPECT_EQ(upload_count, 2);
    EXPECT_TRUE(display.texture().valid());
    EXPECT_TRUE(display.upload_status().empty());

    display.update(snapshot, device.Get(), context.Get());
    EXPECT_EQ(upload_count, 2);
    EXPECT_TRUE(display.texture().valid());
    EXPECT_TRUE(display.upload_status().empty());
}

TEST_F(ProfilePreviewDisplayTest, EmptySnapshotClearsTextureAndAllowsImmediateUpload) {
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
    snapshot.revision = 1;
    snapshot.image = cv::Mat(8, 16, CV_8UC3, cv::Scalar::all(10));

    display.update(snapshot, device.Get(), context.Get());
    ASSERT_EQ(upload_count, 1);
    ASSERT_TRUE(display.texture().valid());

    ProfilePreviewSnapshot empty_snapshot;
    empty_snapshot.revision = 2;
    display.update(empty_snapshot, device.Get(), context.Get());
    EXPECT_EQ(upload_count, 1);
    EXPECT_FALSE(display.texture().valid());
    EXPECT_TRUE(display.upload_status().empty());

    snapshot.image = cv::Mat(8, 16, CV_8UC3, cv::Scalar::all(20));
    display.update(snapshot, device.Get(), context.Get());
    EXPECT_EQ(upload_count, 2);
    EXPECT_TRUE(display.texture().valid());
    EXPECT_TRUE(display.upload_status().empty());
}

TEST_F(ProfilePreviewDisplayTest, ResetAllowsRevisionToUploadAgain) {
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
    snapshot.revision = 1;
    snapshot.image = cv::Mat(8, 16, CV_8UC3, cv::Scalar::all(10));

    display.update(snapshot, device.Get(), context.Get());
    ASSERT_EQ(upload_count, 1);
    ASSERT_TRUE(display.texture().valid());
    display.update(snapshot, device.Get(), context.Get());
    ASSERT_EQ(upload_count, 1);

    display.reset();
    EXPECT_FALSE(display.texture().valid());
    EXPECT_TRUE(display.upload_status().empty());

    display.update(snapshot, device.Get(), context.Get());
    EXPECT_EQ(upload_count, 2);
    EXPECT_TRUE(display.texture().valid());
}

}  // namespace divergencesplitter::ui

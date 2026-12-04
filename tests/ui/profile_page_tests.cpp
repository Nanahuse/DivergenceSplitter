#include <gtest/gtest.h>

#include <d3d11.h>
#include <wrl/client.h>

#include <opencv2/core.hpp>

#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#include "app.hpp"
#include "profile_page.hpp"

namespace divergencesplitter::ui {

struct ProfilePageTestAccess {
    static ImageTexture& texture(ProfilePage& page) { return page.preview_texture_; }
    static std::string& texture_status(ProfilePage& page) {
        return page.preview_texture_status_;
    }
};

namespace {

class ProfilePageTest : public ::testing::Test {
protected:
    void SetUp() override {
        char* value = nullptr;
        std::size_t size = 0;
        if (_dupenv_s(&value, &size, "APPDATA") == 0 && value != nullptr) {
            previous_appdata_ = value;
            had_appdata_ = true;
            std::free(value);
        }
        temp_appdata_ = std::filesystem::temp_directory_path() /
            ("divergencesplitter-profile-page-" + std::to_string(GetCurrentProcessId()));
        std::filesystem::remove_all(temp_appdata_);
        std::filesystem::create_directories(temp_appdata_);
        _putenv_s("APPDATA", temp_appdata_.string().c_str());
    }

    void TearDown() override {
        _putenv_s("APPDATA", had_appdata_ ? previous_appdata_.c_str() : "");
        std::error_code ignored;
        std::filesystem::remove_all(temp_appdata_, ignored);
    }

private:
    bool had_appdata_{};
    std::string previous_appdata_;
    std::filesystem::path temp_appdata_;
};

TEST_F(ProfilePageTest, HidingClearsPageOwnedPreviewTextureAndUploadStatus) {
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

    App app;
    ProfilePage page(&app, [] { return std::vector<std::string>{}; });
    auto& texture = ProfilePageTestAccess::texture(page);
    auto& upload_status = ProfilePageTestAccess::texture_status(page);
    const cv::Mat frame(8, 16, CV_8UC3, cv::Scalar::all(10));
    ASSERT_TRUE(texture.update(device.Get(), context.Get(), frame));
    ASSERT_TRUE(texture.valid());
    upload_status = "Could not upload the preview image.";

    page.update(false, 1.0);

    EXPECT_FALSE(texture.valid());
    EXPECT_TRUE(upload_status.empty());
}

}  // namespace
}  // namespace divergencesplitter::ui

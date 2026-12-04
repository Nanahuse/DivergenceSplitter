#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "divergencesplitter/configuration/configuration.hpp"
#include "image_texture.hpp"
#include "profile_draft_validator.hpp"
#include "profile_preview_controller.hpp"
#include "source_discovery_state.hpp"

namespace divergencesplitter::ui {

class App;

class ProfilePage {
public:
    using NdiDiscovery = std::function<std::vector<std::string>()>;

    explicit ProfilePage(App* app, NdiDiscovery ndi_discovery = {});
    ~ProfilePage();

    ProfilePage(const ProfilePage&) = delete;
    ProfilePage& operator=(const ProfilePage&) = delete;

    void update(bool visible, double now);
    void draw();
    void load_draft(const Profile& profile);
    void reload_draft();
    void suspend_preview();
    void resume_preview();
    [[nodiscard]] Profile draft_profile() const;

private:
    friend struct ProfilePageTestAccess;

    void draw_toolbar();
    void draw_input_tab();
    void draw_source_controls();
    [[nodiscard]] std::optional<CameraSourceConfiguration> draw_camera_source(
        const CameraSourceConfiguration& camera
    );
    [[nodiscard]] std::optional<VideoSourceConfiguration> draw_video_source(
        const VideoSourceConfiguration& video
    );
    [[nodiscard]] std::optional<NdiSourceConfiguration> draw_ndi_source(
        const NdiSourceConfiguration& ndi
    );
    [[nodiscard]] std::optional<TransformConfiguration> draw_transform_controls(
        const TransformConfiguration& transform
    );
    void draw_preview();
    void draw_scenarios_tab();
    void draw_actions();
    void apply();

    void commit_source(SourceConfiguration source);
    void commit_transform(TransformConfiguration transform);
    void commit_instances(std::vector<InstanceConfiguration> instances);
    void sync_preview_texture(const ProfilePreviewSnapshot& snapshot);
    [[nodiscard]] std::optional<std::string> browse_scenario(const std::string& current);
    [[nodiscard]] std::optional<std::string> browse_video(const std::string& current);

    App* app_;
    ProfileDraftValidator validator_;
    SourceDiscoveryState source_discovery_;
    ProfilePreviewController preview_;
    ImageTexture preview_texture_;
    std::uint64_t preview_texture_revision_{};
    std::string preview_texture_status_;
    std::string status_;
};

}  // namespace divergencesplitter::ui

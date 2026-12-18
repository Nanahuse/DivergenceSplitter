#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "camera_source_editor.hpp"
#include "divergencesplitter/configuration/configuration.hpp"
#include "instance_list_editor.hpp"
#include "ndi_source_editor.hpp"
#include "profile_draft_validator.hpp"
#include "profile_preview_controller.hpp"
#include "profile_preview_display.hpp"
#include "source_discovery_state.hpp"
#include "transform_editor.hpp"
#include "video_source_editor.hpp"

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
    void draw_toolbar();
    void draw_input_tab();
    void draw_source_controls();
    void draw_preview();
    void draw_scenarios_tab();
    void draw_actions();
    void apply();

    void commit_source(SourceConfiguration source);
    void commit_transform(TransformConfiguration transform);
    void commit_instances(std::vector<InstanceConfiguration> instances);
    [[nodiscard]] std::optional<std::string> browse_scenario(const std::string& current);
    [[nodiscard]] std::optional<std::string> browse_video(const std::string& current);

    App* app_;
    ProfileDraftValidator validator_;
    SourceDiscoveryState source_discovery_;
    CameraSourceEditor camera_source_editor_;
    VideoSourceEditor video_source_editor_;
    NdiSourceEditor ndi_source_editor_;
    TransformEditor transform_editor_;
    InstanceListEditor instance_list_editor_;
    ProfilePreviewController preview_;
    ProfilePreviewDisplay preview_display_;
    std::string status_;
};

}  // namespace divergencesplitter::ui

#include "profile_page.hpp"

#include <imgui.h>

#include "profile_source_ui.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <variant>

#include "app.hpp"
#include "divergencesplitter/capture/ndi.hpp"
#include "divergencesplitter/text.hpp"
#include "theme.hpp"
#include "ui_helpers.hpp"

namespace divergencesplitter::ui {
namespace {

constexpr FileDialogFilter kVideoFilters[] = {
    {L"Video files", L"*.mp4;*.mkv;*.avi;*.mov"},
    {L"All files", L"*.*"},
};

constexpr FileDialogFilter kScenarioFilters[] = {
    {L"Scenario YAML", L"*.yaml;*.yml"},
    {L"All files", L"*.*"},
};

std::string backend_name(CameraBackend backend) {
    return backend == CameraBackend::direct_show ? "DirectShow" : "Media Foundation";
}

std::string camera_device_label(const CameraDeviceInfo& device) {
    return device.name + " [" + backend_name(device.backend) + "]";
}

std::string camera_mode_label(const CameraModeInfo& mode) {
    char fps[32]{};
    std::snprintf(fps, sizeof(fps), "%.3f", mode.fps);
    return std::to_string(mode.width) + "x" + std::to_string(mode.height) + " @ " + fps +
           " " + mode.format + " (" + (mode.subtype_selectable ? "exact subtype" : "size/FPS") +
           ")";
}

void draw_ndi_runtime_help() {
    text_muted(ndi_runtime_status().message);
    ImGui::TextUnformatted("Install NDI Runtime from");
    ImGui::SameLine();
    ImGui::TextLinkOpenURL("ndi.video", "https://ndi.video/");
    ImGui::SameLine();
    ImGui::TextUnformatted("and restart DivergenceSplitter.");
}

std::string selected_ndi_name(const SourceConfiguration& source) {
    return std::holds_alternative<NdiSourceConfiguration>(source)
        ? std::get<NdiSourceConfiguration>(source).name
        : std::string{};
}

TransformConfiguration source_transform(const SourceConfiguration& source) {
    return std::visit([](const auto& value) { return value.transform; }, source);
}

}  // namespace

ProfilePage::ProfilePage(App* app, NdiDiscovery ndi_discovery)
    : app_(app),
      source_discovery_(ndi_enabled(), std::move(ndi_discovery)) {
    load_draft(app_->document().draft);
}

ProfilePage::~ProfilePage() = default;

Profile ProfilePage::draft_profile() const {
    return app_->document().draft;
}

void ProfilePage::load_draft(const Profile& profile) {
    preview_.load_draft();
    preview_texture_.clear();
    preview_texture_status_.clear();
    preview_texture_revision_ = 0;
    app_->document().draft = profile;
    source_discovery_.reset_cameras();
}

void ProfilePage::reload_draft() {
    load_draft(app_->document().draft);
}

void ProfilePage::suspend_preview() {
    preview_.suspend();
}

void ProfilePage::resume_preview() {
    preview_.resume();
}

void ProfilePage::update(bool visible, double now) {
    if (!visible) {
        preview_.update(app_->document().draft.source, false, false, now);
        preview_texture_.clear();
        preview_texture_status_.clear();
        preview_texture_revision_ = preview_.snapshot_revision();
        return;
    }

    const auto& source = app_->document().draft.source;
    source_discovery_.poll_ndi_discovery(selected_ndi_name(source));
    if (std::holds_alternative<CameraSourceConfiguration>(source) &&
        !source_discovery_.camera_devices_loaded()) {
        source_discovery_.ensure_camera_devices(
            std::get<CameraSourceConfiguration>(source)
        );
    }
    preview_.update(source, true, app_->controller().session().running(), now);
    const auto snapshot_revision = preview_.snapshot_revision();
    if (snapshot_revision != preview_texture_revision_) {
        preview_texture_revision_ = snapshot_revision;
        sync_preview_texture(preview_.snapshot());
    }
    if (std::holds_alternative<NdiSourceConfiguration>(source) &&
        source_discovery_.ndi_available() && !source_discovery_.ndi_search_busy() &&
        now - source_discovery_.ndi_last_search() >= 5.0) {
        source_discovery_.refresh_ndi_sources(now);
    }
}

void ProfilePage::commit_source(SourceConfiguration source) {
    if (app_->document().draft.source == source) {
        return;
    }
    app_->document().draft.source = std::move(source);
    preview_.source_edited();
}

void ProfilePage::commit_transform(TransformConfiguration transform) {
    auto& current = std::visit(
        [](auto& source) -> TransformConfiguration& { return source.transform; },
        app_->document().draft.source
    );
    if (current == transform) {
        return;
    }
    current = std::move(transform);
    preview_.source_edited();
}

void ProfilePage::commit_instances(std::vector<InstanceConfiguration> instances) {
    if (app_->document().draft.instances == instances) {
        return;
    }
    app_->document().draft.instances = std::move(instances);
}

void ProfilePage::sync_preview_texture(const ProfilePreviewSnapshot& snapshot) {
    if (snapshot.image.empty()) {
        preview_texture_.clear();
        preview_texture_status_.clear();
        return;
    }
    if (!preview_texture_.update(app_->device(), app_->context(), snapshot.image)) {
        preview_texture_status_ = "Could not upload the preview image.";
        return;
    }
    preview_texture_status_.clear();
}

void ProfilePage::draw() {
    draw_toolbar();
    const float scale = app_->dpi_scale();
    const float actions_height = 76.0f * scale;
    const float tab_height =
        std::max(120.0f * scale, ImGui::GetContentRegionAvail().y - actions_height);
    ImGui::BeginChild("##profile_tab_area", ImVec2(0.0f, tab_height), false);
    if (ImGui::BeginTabBar("##profile_tabs")) {
        if (ImGui::BeginTabItem("Input")) {
            draw_input_tab();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Scenarios & Connections")) {
            draw_scenarios_tab();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::EndChild();
    draw_actions();
}

void ProfilePage::draw_toolbar() {
    const auto palette = theme::colors(app_->theme_mode());
    const float scale = app_->dpi_scale();
    ImGui::Indent(12.0f * scale);
    ImGui::Dummy(ImVec2(0.0f, 6.0f * scale));
    ImGui::PushStyleColor(ImGuiCol_Text, palette.text);
    ImGui::TextUnformatted("Profile");
    ImGui::PopStyleColor();
    if (app_->document().dirty()) {
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text, palette.warning);
        ImGui::TextUnformatted("Unsaved changes");
        ImGui::PopStyleColor();
    }

    std::string path_text = app_->document().path.has_value()
        ? path_to_utf8(*app_->document().path)
        : "No profile selected";
    const float buttons_width = 300.0f * scale;
    ImGui::SetNextItemWidth(
        std::max(180.0f * scale, ImGui::GetContentRegionAvail().x - buttons_width)
    );
    input_text("##profile_path", path_text, ImGuiInputTextFlags_ReadOnly);
    ImGui::SameLine();
    if (ImGui::Button("New")) {
        app_->new_profile();
    }
    ImGui::SameLine();
    if (ImGui::Button("Open")) {
        app_->open_profile();
    }
    ImGui::SameLine();
    if (ImGui::Button("Save")) {
        app_->save_profile();
    }
    ImGui::SameLine();
    if (ImGui::Button("Save As")) {
        app_->save_profile_as();
    }
    ImGui::Dummy(ImVec2(0.0f, 4.0f * scale));
    ImGui::Unindent(12.0f * scale);
}

void ProfilePage::draw_input_tab() {
    ImGui::BeginChild("##input_scroll", ImVec2(0.0f, 0.0f), false);
    const auto palette = theme::colors(app_->theme_mode());
    const float scale = app_->dpi_scale();
    const float gap = 12.0f * scale;
    ImGui::Indent(12.0f * scale);
    const float available = ImGui::GetContentRegionAvail().x;
    const float source_width = std::max(320.0f * scale, (available - gap) * 0.55f);
    const float panel_height = 430.0f * scale;

    ImGui::PushStyleColor(ImGuiCol_ChildBg, palette.surface);
    ImGui::BeginChild("##source_panel", ImVec2(source_width, panel_height), true);
    ImGui::PopStyleColor();
    ImGui::Indent(8.0f * scale);
    draw_source_controls();
    ImGui::Unindent(8.0f * scale);
    ImGui::EndChild();

    ImGui::SameLine(0.0f, gap);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, palette.surface);
    ImGui::BeginChild("##preview_panel", ImVec2(0.0f, panel_height), true);
    ImGui::PopStyleColor();
    ImGui::Indent(8.0f * scale);
    draw_preview();
    ImGui::Unindent(8.0f * scale);
    ImGui::EndChild();

    if (auto transform = draw_transform_controls(
            source_transform(app_->document().draft.source)
        )) {
        commit_transform(std::move(*transform));
    }
    ImGui::Unindent(12.0f * scale);
    ImGui::EndChild();
}

void ProfilePage::draw_source_controls() {
    ImGui::SeparatorText("Input source");
    Profile source_scope;
    source_scope.source = app_->document().draft.source;
    const int type = draw_source_type_radio(source_scope, ndi_enabled());
    SourceConfiguration source = std::move(source_scope.source);

    ImGui::Dummy(ImVec2(0.0f, 4.0f * app_->dpi_scale()));
    if (!ndi_enabled() && type != 2) {
        ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x);
        draw_ndi_runtime_help();
        ImGui::PopTextWrapPos();
        ImGui::Dummy(ImVec2(0.0f, 4.0f * app_->dpi_scale()));
    }
    switch (type) {
        case 0:
            if (auto edited = draw_camera_source(
                    std::get<CameraSourceConfiguration>(source)
                )) {
                source = std::move(*edited);
            }
            break;
        case 1:
            if (auto edited = draw_video_source(
                    std::get<VideoSourceConfiguration>(source)
                )) {
                source = std::move(*edited);
            }
            break;
        default:
            if (auto edited = draw_ndi_source(std::get<NdiSourceConfiguration>(source))) {
                source = std::move(*edited);
            }
            break;
    }
    commit_source(std::move(source));
}

std::optional<CameraSourceConfiguration> ProfilePage::draw_camera_source(
    const CameraSourceConfiguration& source
) {
    CameraSourceConfiguration camera = source;
    source_discovery_.ensure_camera_devices(camera);

    const auto selected_device = source_discovery_.selected_camera_index(camera.device);
    const auto& devices = source_discovery_.camera_devices();
    const std::string device_label = selected_device.has_value()
        ? camera_device_label(devices[static_cast<std::size_t>(*selected_device)])
        : "Select a camera";
    const float detect_width =
        ImGui::CalcTextSize("Detect cameras").x + ImGui::GetStyle().FramePadding.x * 2.0f;
    ImGui::SetNextItemWidth(
        std::max(
            160.0f * app_->dpi_scale(),
            ImGui::GetContentRegionAvail().x - detect_width -
                ImGui::GetStyle().ItemSpacing.x
        )
    );
    if (ImGui::BeginCombo("Device", device_label.c_str())) {
        for (int index = 0; index < static_cast<int>(devices.size()); ++index) {
            const bool selected = selected_device.has_value() && index == *selected_device;
            const std::string label = camera_device_label(
                devices[static_cast<std::size_t>(index)]
            );
            if (ImGui::Selectable(label.c_str(), selected)) {
                if (auto selection = source_discovery_.select_camera_device(
                        index,
                        camera.mode
                    )) {
                    camera.device = selection->device;
                    if (selection->mode.has_value()) {
                        camera.mode = *selection->mode;
                    }
                }
            }
            if (selected) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }
    if (ImGui::Button("Detect cameras")) {
        source_discovery_.refresh_camera_devices(camera);
    }

    input_text("Device name", camera.device.name);

    const auto selected_mode = source_discovery_.selected_camera_mode_index(camera.mode);
    const auto& modes = source_discovery_.camera_modes();
    const std::string mode_label = selected_mode.has_value()
        ? camera_mode_label(modes[static_cast<std::size_t>(*selected_mode)])
        : "Select a mode";
    if (ImGui::BeginCombo("Mode", mode_label.c_str())) {
        for (int index = 0; index < static_cast<int>(modes.size()); ++index) {
            const bool selected = selected_mode.has_value() && index == *selected_mode;
            const std::string label = camera_mode_label(
                modes[static_cast<std::size_t>(index)]
            );
            if (ImGui::Selectable(label.c_str(), selected)) {
                if (auto mode = source_discovery_.select_camera_mode(index)) {
                    camera.mode = *mode;
                }
            }
            if (selected) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }

    const int backend_index = camera.device.backend == CameraBackend::direct_show ? 1 : 0;
    const char* backends[] = {"Media Foundation", "DirectShow"};
    if (ImGui::BeginCombo("Backend", backends[backend_index])) {
        for (int index = 0; index < 2; ++index) {
            const bool selected = index == backend_index;
            if (ImGui::Selectable(backends[index], selected)) {
                camera.device.backend = index == 1 ? CameraBackend::direct_show
                                                   : CameraBackend::media_foundation;
            }
            if (selected) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }

    ImGui::SetNextItemWidth(120.0f * app_->dpi_scale());
    ImGui::InputInt("Device index", &camera.device.index);
    camera.device.index = std::max(0, camera.device.index);

    ImGui::SetNextItemWidth(120.0f * app_->dpi_scale());
    ImGui::InputInt("Width", &camera.mode.width);
    camera.mode.width = std::max(1, camera.mode.width);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120.0f * app_->dpi_scale());
    ImGui::InputInt("Height", &camera.mode.height);
    camera.mode.height = std::max(1, camera.mode.height);

    ImGui::SetNextItemWidth(120.0f * app_->dpi_scale());
    ImGui::InputDouble("FPS", &camera.mode.fps, 1.0, 10.0, "%.3f");
    camera.mode.fps = std::max(0.1, camera.mode.fps);

    input_text("Subtype GUID", camera.mode.subtype_guid);
    ImGui::Checkbox("Request 60 fps", &camera.request_60_fps);

    if (!source_discovery_.camera_note().empty()) {
        ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x);
        text_muted(source_discovery_.camera_note());
        ImGui::PopTextWrapPos();
    }
    if (camera == source) {
        return std::nullopt;
    }
    return camera;
}

std::optional<VideoSourceConfiguration> ProfilePage::draw_video_source(
    const VideoSourceConfiguration& source
) {
    VideoSourceConfiguration video = source;
    ImGui::SetNextItemWidth(
        std::max(
            180.0f * app_->dpi_scale(),
            ImGui::GetContentRegionAvail().x - 90.0f * app_->dpi_scale()
        )
    );
    input_text("##video_path", video.path, 0, "Absolute path to a video file");
    ImGui::SameLine();
    if (ImGui::Button("Browse...")) {
        if (auto path = browse_video(video.path)) {
            video.path = std::move(*path);
        }
    }
    if (video == source) {
        return std::nullopt;
    }
    return video;
}

std::optional<NdiSourceConfiguration> ProfilePage::draw_ndi_source(
    const NdiSourceConfiguration& source
) {
    NdiSourceConfiguration ndi = source;
    ImGui::SetNextItemWidth(
        std::max(
            220.0f * app_->dpi_scale(),
            ImGui::GetContentRegionAvail().x - 110.0f * app_->dpi_scale()
        )
    );
    input_text(
        "##ndi_name",
        ndi.name,
        0,
        "Advertised source name (kept when offline)"
    );
    ImGui::SameLine();
    ImGui::BeginDisabled(
        !source_discovery_.ndi_available() || source_discovery_.ndi_search_busy()
    );
    if (ImGui::Button("Search again")) {
        source_discovery_.refresh_ndi_sources(ImGui::GetTime());
    }
    ImGui::EndDisabled();

    if (!ndi_enabled()) {
        ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x);
        draw_ndi_runtime_help();
        ImGui::PopTextWrapPos();
    } else if (!source_discovery_.ndi_notice().empty()) {
        ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x);
        text_muted(source_discovery_.ndi_notice());
        ImGui::PopTextWrapPos();
    } else {
        text_muted("Select a source or enter its saved name.");
    }

    const auto& ndi_sources = source_discovery_.ndi_sources();
    if (!ndi_sources.empty()) {
        ImGui::BeginChild("##ndi_sources", ImVec2(0.0f, 120.0f * app_->dpi_scale()), true);
        for (const auto& name : ndi_sources) {
            const bool selected = ndi.name == name;
            if (ImGui::Selectable(name.c_str(), selected)) {
                ndi.name = name;
            }
        }
        ImGui::EndChild();
    }

    ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x);
    text_muted(
        "NDI® is a registered trademark of Vizrt NDI AB. The NDI runtime is not "
        "bundled and is separately licensed. See licenses/NDI-TERMS.txt in the "
        "distribution for its use terms."
    );
    ImGui::PopTextWrapPos();
    if (ndi == source) {
        return std::nullopt;
    }
    return ndi;
}

std::optional<TransformConfiguration> ProfilePage::draw_transform_controls(
    const TransformConfiguration& source
) {
    ImGui::SeparatorText("Frame Processing");
    TransformConfiguration transform = source;

    bool crop = transform.crop.has_value();
    if (ImGui::Checkbox("Crop margins", &crop)) {
        if (crop) {
            transform.crop = CropConfiguration{};
        } else {
            transform.crop.reset();
        }
    }
    if (transform.crop.has_value()) {
        ImGui::SameLine();
        const float width = 80.0f * app_->dpi_scale();
        ImGui::TextUnformatted("L");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(width);
        ImGui::InputInt("##crop_left", &transform.crop->left, 0, 0);
        ImGui::SameLine();
        ImGui::TextUnformatted("R");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(width);
        ImGui::InputInt("##crop_right", &transform.crop->right, 0, 0);
        ImGui::SameLine();
        ImGui::TextUnformatted("T");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(width);
        ImGui::InputInt("##crop_top", &transform.crop->top, 0, 0);
        ImGui::SameLine();
        ImGui::TextUnformatted("B");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(width);
        ImGui::InputInt("##crop_bottom", &transform.crop->bottom, 0, 0);
        transform.crop->left = std::max(0, transform.crop->left);
        transform.crop->right = std::max(0, transform.crop->right);
        transform.crop->top = std::max(0, transform.crop->top);
        transform.crop->bottom = std::max(0, transform.crop->bottom);
    }

    bool resize = transform.resize.has_value();
    if (ImGui::Checkbox("Resize", &resize)) {
        if (resize) {
            transform.resize = ResizeConfiguration{1280, 720};
        } else {
            transform.resize.reset();
        }
    }
    if (transform.resize.has_value()) {
        ImGui::SameLine();
        ImGui::TextUnformatted("W");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(90.0f * app_->dpi_scale());
        ImGui::InputInt("##resize_width", &transform.resize->width, 0, 0);
        ImGui::SameLine();
        ImGui::TextUnformatted("H");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(90.0f * app_->dpi_scale());
        ImGui::InputInt("##resize_height", &transform.resize->height, 0, 0);
        transform.resize->width = std::max(1, transform.resize->width);
        transform.resize->height = std::max(1, transform.resize->height);

        ImGui::SameLine();
        const char* interpolations[] = {"area", "nearest", "linear", "cubic", "lanczos4"};
        const int current = std::clamp(
            static_cast<int>(transform.resize->interpolation),
            0,
            4
        );
        if (ImGui::BeginCombo("Interpolation", interpolations[current])) {
            for (int index = 0; index < 5; ++index) {
                const bool selected = index == current;
                if (ImGui::Selectable(interpolations[index], selected)) {
                    transform.resize->interpolation =
                        static_cast<ResizeInterpolation>(index);
                }
                if (selected) {
                    ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }
        ImGui::Checkbox(
            "Resize reference images",
            &transform.resize->resize_references
        );
    }
    if (transform == source) {
        return std::nullopt;
    }
    return transform;
}

void ProfilePage::draw_preview() {
    ImGui::SeparatorText("Input Preview");
    bool preview_enabled = preview_.enabled();
    if (ImGui::Checkbox("Preview input", &preview_enabled)) {
        preview_.set_enabled(preview_enabled);
    }
    image_fit(preview_texture_, 270.0f * app_->dpi_scale(), "No input");
    const std::string& preview_status = preview_texture_status_.empty()
        ? preview_.status()
        : preview_texture_status_;
    if (!preview_status.empty()) {
        ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x);
        text_muted(preview_status);
        ImGui::PopTextWrapPos();
    }
    if (app_->controller().session().running()) {
        if (ImGui::Button("Stop Session and preview draft")) {
            app_->controller().stop();
            preview_.resume();
            app_->notify("Session stopped.");
        }
    }
}

void ProfilePage::draw_scenarios_tab() {
    ImGui::BeginChild("##scenarios_scroll", ImVec2(0.0f, 0.0f), false);
    ImGui::Indent(12.0f * app_->dpi_scale());
    ImGui::SeparatorText("LiveSplit Instances");

    std::vector<InstanceConfiguration> instances = app_->document().draft.instances;
    int remove_index = -1;
    if (ImGui::BeginTable(
            "##instances",
            4,
            ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_Resizable
        )) {
        ImGui::TableSetupColumn("Bridge port", ImGuiTableColumnFlags_WidthFixed, 110.0f);
        ImGui::TableSetupColumn("Scenario YAML", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Browse", ImGuiTableColumnFlags_WidthFixed, 80.0f);
        ImGui::TableSetupColumn("Remove", ImGuiTableColumnFlags_WidthFixed, 80.0f);
        ImGui::TableHeadersRow();
        for (std::size_t index = 0; index < instances.size(); ++index) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputInt(
                ("##port_" + std::to_string(index)).c_str(),
                &instances[index].connection.port
            );
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1.0f);
            input_text(
                ("##scenario_" + std::to_string(index)).c_str(),
                instances[index].scenario,
                0,
                "Absolute path to scenario YAML"
            );
            ImGui::TableNextColumn();
            if (ImGui::Button(("Browse##" + std::to_string(index)).c_str())) {
                if (auto path = browse_scenario(instances[index].scenario)) {
                    instances[index].scenario = std::move(*path);
                }
            }
            ImGui::TableNextColumn();
            if (ImGui::Button(("Remove##" + std::to_string(index)).c_str())) {
                remove_index = static_cast<int>(index);
            }
        }
        ImGui::EndTable();
    }
    if (remove_index >= 0 && remove_index < static_cast<int>(instances.size())) {
        instances.erase(instances.begin() + remove_index);
    }
    if (ImGui::Button("Add instance")) {
        InstanceConfiguration instance;
        instance.connection.port = 54000 + static_cast<int>(instances.size());
        instances.push_back(std::move(instance));
    }
    ImGui::Unindent(12.0f * app_->dpi_scale());
    ImGui::EndChild();
    commit_instances(std::move(instances));
}

void ProfilePage::draw_actions() {
    ImGui::Indent(12.0f * app_->dpi_scale());
    if (!status_.empty()) {
        ImGui::PushTextWrapPos(ImGui::GetContentRegionAvail().x);
        text_muted(status_);
        ImGui::PopTextWrapPos();
    }
    ImGui::Dummy(ImVec2(0.0f, 2.0f * app_->dpi_scale()));
    if (ImGui::Button("Revert draft")) {
        auto& document = app_->document();
        document.revert_draft(app_->controller().profile());
        load_draft(document.draft);
        status_ = "Draft reverted.";
    }
    ImGui::SameLine();
    ImGui::Dummy(ImVec2(
        std::max(0.0f, ImGui::GetContentRegionAvail().x - 100.0f * app_->dpi_scale()),
        0.0f
    ));
    ImGui::SameLine();
    if (primary_button("Apply")) {
        apply();
    }
    ImGui::Dummy(ImVec2(0.0f, 6.0f * app_->dpi_scale()));
    ImGui::Unindent(12.0f * app_->dpi_scale());
}

void ProfilePage::apply() {
    const Profile profile = draft_profile();
    const auto fail = [this](const std::string& message) {
        status_ = message;
        app_->notify(message, true);
    };

    ProfileValidationEnvironment environment;
    environment.ndi_available = ndi_enabled();
    environment.ndi_unavailable_message = ndi_runtime_status().message;
    const auto validation = validator_.validate(profile, environment);
    if (!validation) {
        fail(validation.message);
        return;
    }

    preview_.stop();
    preview_.resume();
    std::string error;
    if (!app_->controller().apply_profile(profile, &error)) {
        fail("Could not apply profile: " + error);
        preview_.source_edited();
        return;
    }
    status_ = "Profile applied.";
    app_->notify("Profile applied.");
    preview_.source_edited();
}

std::optional<std::string> ProfilePage::browse_video(const std::string& current) {
    std::optional<std::filesystem::path> initial;
    if (!current.empty()) {
        initial = path_from_utf8(current);
    }
    const auto path = app_->pick_open_file(L"Select video", kVideoFilters, initial);
    if (!path.has_value()) {
        return std::nullopt;
    }
    return path_to_utf8(*path);
}

std::optional<std::string> ProfilePage::browse_scenario(const std::string& current) {
    std::optional<std::filesystem::path> initial;
    if (!current.empty()) {
        initial = path_from_utf8(current);
    }
    const auto path = app_->pick_open_file(L"Select scenario", kScenarioFilters, initial);
    if (!path.has_value()) {
        return std::nullopt;
    }
    return path_to_utf8(*path);
}

}  // namespace divergencesplitter::ui

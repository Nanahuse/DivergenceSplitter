#include "profile_page.hpp"

#include <imgui.h>

#include "profile_source_ui.hpp"

#include <algorithm>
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

TransformConfiguration source_transform(const SourceConfiguration& source) {
    return std::visit([](const auto& value) { return value.transform; }, source);
}

std::string selected_ndi_name(const SourceConfiguration& source) {
    return std::holds_alternative<NdiSourceConfiguration>(source)
        ? std::get<NdiSourceConfiguration>(source).name
        : std::string{};
}

}  // namespace

ProfilePage::ProfilePage(App* app, NdiDiscovery ndi_discovery)
    : app_(app),
      source_discovery_(ndi_enabled(), std::move(ndi_discovery)),
      camera_source_editor_(source_discovery_),
      video_source_editor_(
          [this](const std::string& current) { return browse_video(current); }
      ),
      ndi_source_editor_(source_discovery_),
      instance_list_editor_(
          [this](const std::string& current) { return browse_scenario(current); }
      ) {
    load_draft(app_->document().draft);
}

ProfilePage::~ProfilePage() = default;

Profile ProfilePage::draft_profile() const {
    return app_->document().draft;
}

void ProfilePage::load_draft(const Profile& profile) {
    preview_.load_draft();
    preview_display_.reset();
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
        preview_display_.reset();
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
    preview_display_.update(
        preview_.snapshot(),
        app_->device(),
        app_->context(),
        now
    );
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

    if (auto transform = transform_editor_.draw(
            source_transform(app_->document().draft.source),
            scale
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
    const float scale = app_->dpi_scale();
    switch (type) {
        case 0:
            if (auto edited = camera_source_editor_.draw(
                    std::get<CameraSourceConfiguration>(source),
                    scale
                )) {
                source = std::move(*edited);
            }
            break;
        case 1:
            if (auto edited = video_source_editor_.draw(
                    std::get<VideoSourceConfiguration>(source),
                    scale
                )) {
                source = std::move(*edited);
            }
            break;
        default:
            if (auto edited = ndi_source_editor_.draw(
                    std::get<NdiSourceConfiguration>(source),
                    ndi_enabled(),
                    scale
                )) {
                source = std::move(*edited);
            }
            break;
    }
    commit_source(std::move(source));
}

void ProfilePage::draw_preview() {
    ImGui::SeparatorText("Input Preview");
    bool preview_enabled = preview_.enabled();
    if (ImGui::Checkbox("Preview input", &preview_enabled)) {
        preview_.set_enabled(preview_enabled);
    }
    image_fit(
        preview_display_.texture(),
        270.0f * app_->dpi_scale(),
        "No input"
    );
    const std::string& upload_status = preview_display_.upload_status();
    const std::string& preview_status =
        upload_status.empty() ? preview_.status() : upload_status;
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

    auto instances = instance_list_editor_.draw(app_->document().draft.instances);
    ImGui::Unindent(12.0f * app_->dpi_scale());
    ImGui::EndChild();
    if (instances) {
        commit_instances(std::move(*instances));
    }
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

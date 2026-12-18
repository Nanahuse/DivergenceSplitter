#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "divergencesplitter/configuration/configuration.hpp"
#include "profile_preview.hpp"

namespace divergencesplitter::ui {

class ProfilePreviewController {
public:
    explicit ProfilePreviewController(
        ProfilePreview::SourceFactory source_factory = create_frame_source
    );

    void load_draft();
    void update(
        const SourceConfiguration& source,
        bool visible,
        bool session_running,
        double now
    );
    void set_enabled(bool enabled);
    void source_edited();
    void suspend();
    void resume();
    void stop();

    [[nodiscard]] bool enabled() const noexcept { return preview_enabled_; }
    [[nodiscard]] const std::string& status() const noexcept { return status_; }
    [[nodiscard]] const ProfilePreviewSnapshot& snapshot() const noexcept { return snapshot_; }
    [[nodiscard]] std::uint64_t snapshot_revision() const noexcept {
        return snapshot_.revision;
    }

private:
    static bool source_ready(const SourceConfiguration& source);
    void stop_preview();

    ProfilePreview preview_;
    ProfilePreviewSnapshot snapshot_;
    std::optional<SourceConfiguration> configured_source_;
    bool preview_active_{};
    bool preview_enabled_{true};
    bool preview_suspended_{};
    bool visible_{};
    std::string status_;
};

}  // namespace divergencesplitter::ui

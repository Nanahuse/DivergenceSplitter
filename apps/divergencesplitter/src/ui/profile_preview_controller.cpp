#include "profile_preview_controller.hpp"

#include <cstdio>
#include <utility>
#include <variant>

#include "divergencesplitter/capture/ndi.hpp"

namespace divergencesplitter::ui {

ProfilePreviewController::ProfilePreviewController(
    ProfilePreview::SourceFactory source_factory
)
    : preview_(std::move(source_factory)) {}

void ProfilePreviewController::load_draft() {
    stop();
    next_preview_ = 0.0;
}

void ProfilePreviewController::update(
    const SourceConfiguration& source,
    bool visible,
    bool session_running,
    double now
) {
    if (!visible) {
        if (visible_) {
            stop();
        }
        visible_ = false;
        return;
    }
    if (!visible_) {
        visible_ = true;
        next_preview_ = 0.0;
    }
    if (!preview_enabled_) {
        stop();
        return;
    }
    if (preview_suspended_) {
        stop();
        status_ = "Preview paused while the Session starts.";
        return;
    }
    if (session_running) {
        stop();
        status_ =
            "Preview stopped while a Session is active. Stop the Session to preview "
            "draft settings.";
        return;
    }
    if (!source_ready(source)) {
        stop();
        status_ = "Select an input source to preview.";
        return;
    }
    if (now < next_preview_) {
        return;
    }
    next_preview_ = now + 0.1;
    preview_.configure(source);
    const auto snapshot = preview_.snapshot();
    if (!snapshot.error.empty()) {
        status_ = "Preview: " + snapshot.error +
                  ". Edit the source or toggle Preview input to retry.";
        return;
    }
    if (snapshot.image.empty()) {
        status_ = "Opening input / waiting for a frame...";
        return;
    }
    char text[256]{};
    std::snprintf(
        text,
        sizeof(text),
        "Opened input: %d x %d, %.2f fps reported | %.1f fps received | Output: %d x %d",
        snapshot.input.width,
        snapshot.input.height,
        snapshot.input.fps,
        snapshot.measured_fps,
        snapshot.image.cols,
        snapshot.image.rows
    );
    status_ = text;
}

void ProfilePreviewController::set_enabled(bool enabled) {
    if (preview_enabled_ == enabled) {
        return;
    }
    preview_enabled_ = enabled;
    stop();
    next_preview_ = 0.0;
}

void ProfilePreviewController::source_edited() {
    next_preview_ = 0.0;
}

void ProfilePreviewController::suspend() {
    preview_suspended_ = true;
    stop();
    status_ = "Preview paused while the Session starts.";
}

void ProfilePreviewController::resume() {
    preview_suspended_ = false;
    next_preview_ = 0.0;
}

void ProfilePreviewController::stop() {
    preview_.stop();
    status_ = "Preview stopped.";
}

bool ProfilePreviewController::source_ready(const SourceConfiguration& source) {
    if (std::holds_alternative<CameraSourceConfiguration>(source)) {
        const auto& camera = std::get<CameraSourceConfiguration>(source);
        return !camera.device.name.empty() && camera.mode.width > 0 &&
               camera.mode.height > 0 && camera.mode.fps > 0.0;
    }
    if (std::holds_alternative<VideoSourceConfiguration>(source)) {
        return !std::get<VideoSourceConfiguration>(source).path.empty();
    }
    return ndi_enabled() && !std::get<NdiSourceConfiguration>(source).name.empty();
}

}  // namespace divergencesplitter::ui

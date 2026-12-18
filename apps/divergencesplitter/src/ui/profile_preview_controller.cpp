#include "profile_preview_controller.hpp"

#include <cstdio>
#include <utility>

#include "divergencesplitter/capture/ndi.hpp"
#include "divergencesplitter/capture/source_readiness.hpp"

namespace divergencesplitter::ui {

ProfilePreviewController::ProfilePreviewController(
    ProfilePreview::SourceFactory source_factory
)
    : preview_(std::move(source_factory)) {}

void ProfilePreviewController::load_draft() {
    stop();
}

void ProfilePreviewController::update(
    const SourceConfiguration& source,
    bool visible,
    bool session_running,
    double now
) {
    (void)now;
    if (!visible) {
        if (visible_) {
            stop_preview();
        }
        visible_ = false;
        return;
    }
    if (!visible_) {
        visible_ = true;
    }
    if (!preview_enabled_) {
        stop_preview();
        return;
    }
    if (preview_suspended_) {
        stop_preview();
        status_ = "Preview paused while the Session starts.";
        return;
    }
    if (session_running) {
        stop_preview();
        status_ =
            "Preview stopped while a Session is active. Stop the Session to preview "
            "draft settings.";
        return;
    }
    if (!source_ready(source)) {
        stop_preview();
        status_ = "Select an input source to preview.";
        return;
    }
    if (configured_source_ != source) {
        preview_.configure(source);
        configured_source_ = source;
        preview_active_ = true;
    }
    const auto revision = preview_.snapshot_revision();
    if (revision == snapshot_.revision) {
        return;
    }
    snapshot_ = preview_.snapshot();
    if (!snapshot_.error.empty()) {
        status_ = "Preview: " + snapshot_.error +
                  ". Edit the source or toggle Preview input to retry.";
        return;
    }
    if (snapshot_.image.empty()) {
        status_ = "Opening input / waiting for a frame...";
        return;
    }
    char text[256]{};
    std::snprintf(
        text,
        sizeof(text),
        "Opened input: %d x %d, %.2f fps reported | %.1f fps received | Output: %d x %d",
        snapshot_.input.width,
        snapshot_.input.height,
        snapshot_.input.fps,
        snapshot_.measured_fps,
        snapshot_.image.cols,
        snapshot_.image.rows
    );
    status_ = text;
}

void ProfilePreviewController::set_enabled(bool enabled) {
    if (preview_enabled_ == enabled) {
        return;
    }
    preview_enabled_ = enabled;
    stop();
}

void ProfilePreviewController::source_edited() {
    configured_source_.reset();
}

void ProfilePreviewController::suspend() {
    preview_suspended_ = true;
    stop();
    status_ = "Preview paused while the Session starts.";
}

void ProfilePreviewController::resume() {
    preview_suspended_ = false;
}

void ProfilePreviewController::stop() {
    stop_preview();
    status_ = "Preview stopped.";
}

void ProfilePreviewController::stop_preview() {
    if (!preview_active_) {
        return;
    }
    preview_.stop();
    preview_active_ = false;
    configured_source_.reset();
    snapshot_ = preview_.snapshot();
}

bool ProfilePreviewController::source_ready(const SourceConfiguration& source) {
    SourceReadinessEnvironment environment;
    environment.ndi_available = ndi_enabled();
    return check_source_readiness(source, environment).ready();
}

}  // namespace divergencesplitter::ui

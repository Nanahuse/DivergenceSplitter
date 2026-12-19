#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "divergencesplitter/capture/ndi.hpp"
#include "divergencesplitter/capture/source_readiness.hpp"
#include "divergencesplitter/configuration/configuration.hpp"
#include "divergencesplitter/text.hpp"

#include "profile_draft_validator.hpp"
#include "profile_document.hpp"
#include "profile_preview_controller.hpp"
#include "source_discovery_state.hpp"
#include "test_filesystem.hpp"

namespace divergencesplitter::ui {
namespace {

template <typename Predicate>
bool wait_until(Predicate predicate, std::chrono::milliseconds timeout = std::chrono::seconds{5}) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{5});
    }
    return predicate();
}

std::string absolute_path(std::string_view name) {
    return path_to_utf8(std::filesystem::temp_directory_path() / name);
}

Profile valid_video_profile() {
    Profile profile;
    profile.source = VideoSourceConfiguration{absolute_path("input.mp4"), {}};
    profile.instances.push_back({{54000}, absolute_path("scenario.yaml")});
    return profile;
}

struct PreviewProbe {
    std::atomic_int opens{};
    std::atomic_int closes{};
    std::atomic_bool active{};
};

class PreviewSource final : public FrameSource {
public:
    explicit PreviewSource(std::shared_ptr<PreviewProbe> probe) : probe_(std::move(probe)) {}

    void open() override {
        ++probe_->opens;
        probe_->active = true;
    }

    cv::Mat read(MonotonicTime& captured_at) override {
        std::this_thread::sleep_for(std::chrono::milliseconds{2});
        captured_at = monotonic_now();
        return cv::Mat(4, 8, CV_8UC3, cv::Scalar::all(10));
    }

    void close() noexcept override {
        if (probe_->active.exchange(false)) {
            ++probe_->closes;
        }
    }

    std::string describe() const override { return "preview fixture"; }
    Format opened_format() const override { return {8, 4, 60.0}; }

private:
    std::shared_ptr<PreviewProbe> probe_;
};

struct FrameCounterProbe {
    std::atomic_int opens{};
    std::atomic_int closes{};
    std::atomic_uint reads{};
    std::atomic_bool active{};
};

class FrameCounterSource final : public FrameSource {
public:
    explicit FrameCounterSource(std::shared_ptr<FrameCounterProbe> probe)
        : probe_(std::move(probe)) {}

    void open() override {
        ++probe_->opens;
        probe_->active = true;
    }

    cv::Mat read(MonotonicTime& captured_at) override {
        std::this_thread::sleep_for(std::chrono::milliseconds{2});
        captured_at = monotonic_now();
        const auto frame = ++probe_->reads;
        return cv::Mat(
            4,
            8,
            CV_8UC3,
            cv::Scalar(
                static_cast<double>(frame & 0xFF),
                static_cast<double>((frame >> 8) & 0xFF),
                static_cast<double>((frame >> 16) & 0xFF)
            )
        );
    }

    void close() noexcept override {
        if (probe_->active.exchange(false)) {
            ++probe_->closes;
        }
    }

    std::string describe() const override { return "frame counter fixture"; }
    Format opened_format() const override { return {8, 4, 60.0}; }

private:
    std::shared_ptr<FrameCounterProbe> probe_;
};

struct GatedFrameControl {
    std::atomic_int opens{};
    std::atomic_int closes{};
    std::atomic_uint reads{};
    std::atomic_bool active{};
    std::mutex mutex;
    std::condition_variable cv;
    bool gate_closed{};
    bool blocked{};
    bool released{};

    void close_gate() {
        std::scoped_lock lock{mutex};
        gate_closed = true;
    }

    void open_gate() {
        std::scoped_lock lock{mutex};
        gate_closed = false;
        released = false;
        cv.notify_all();
    }

    void release_one() {
        std::scoped_lock lock{mutex};
        released = true;
        blocked = false;
        cv.notify_all();
    }

    bool wait_until_blocked(
        std::chrono::milliseconds timeout = std::chrono::seconds{2}
    ) {
        std::unique_lock lock{mutex};
        return cv.wait_for(lock, timeout, [&] { return blocked; });
    }
};

class GatedFrameSource final : public FrameSource {
public:
    explicit GatedFrameSource(std::shared_ptr<GatedFrameControl> control)
        : control_(std::move(control)) {}

    void open() override {
        ++control_->opens;
        control_->active = true;
    }

    cv::Mat read(MonotonicTime& captured_at) override {
        const auto frame = ++control_->reads;
        {
            std::unique_lock lock{control_->mutex};
            if (control_->gate_closed) {
                control_->blocked = true;
                control_->cv.notify_all();
                control_->cv.wait(lock, [&] {
                    return !control_->gate_closed || control_->released;
                });
                control_->released = false;
                control_->blocked = false;
            }
        }
        captured_at = monotonic_now();
        return cv::Mat(
            4,
            8,
            CV_8UC3,
            cv::Scalar(
                static_cast<double>(frame & 0xFF),
                static_cast<double>((frame >> 8) & 0xFF),
                static_cast<double>((frame >> 16) & 0xFF)
            )
        );
    }

    void close() noexcept override {
        if (control_->active.exchange(false)) {
            ++control_->closes;
        }
    }

    std::string describe() const override { return "gated frame fixture"; }
    Format opened_format() const override { return {8, 4, 60.0}; }

private:
    std::shared_ptr<GatedFrameControl> control_;
};

}  // namespace

TEST(ProfileDraftValidator, PreservesExistingDraftFailureMessages) {
    ProfileDraftValidator validator([](const auto&, const auto&) {});
    ProfileValidationEnvironment environment;
    environment.ndi_available = false;
    environment.ndi_unavailable_message = "NDI runtime missing";

    Profile profile;
    auto result = validator.validate(profile, environment);
    EXPECT_FALSE(result);
    EXPECT_NE(result.message.find("camera device name"), std::string::npos);

    CameraSourceConfiguration camera;
    camera.device.name = "Camera";
    profile.source = camera;
    result = validator.validate(profile, environment);
    EXPECT_FALSE(result);
    EXPECT_EQ(
        result.message,
        "A camera capture mode is required. Use Detect cameras to select one."
    );

    camera.mode = {1920, 1080, 60.0, ""};
    profile.source = camera;
    result = validator.validate(profile, environment);
    EXPECT_FALSE(result);
    EXPECT_EQ(
        result.message,
        "A camera subtype GUID is required. Use Detect cameras to select a mode."
    );

    profile.source = VideoSourceConfiguration{"", {}};
    result = validator.validate(profile, environment);
    EXPECT_FALSE(result);
    EXPECT_EQ(result.message, "A video file path is required.");

    profile.source = VideoSourceConfiguration{"relative.mp4", {}};
    result = validator.validate(profile, environment);
    EXPECT_FALSE(result);
    EXPECT_EQ(result.message, "The video file path must be absolute.");

    profile = valid_video_profile();
    profile.instances[0].connection.port = 0;
    result = validator.validate(profile, environment);
    EXPECT_FALSE(result);
    EXPECT_EQ(result.message, "Bridge ports must be between 1 and 65535.");

    profile = valid_video_profile();
    profile.instances[0].scenario = "scenario.yaml";
    result = validator.validate(profile, environment);
    EXPECT_FALSE(result);
    EXPECT_EQ(result.message, "Every scenario path must be absolute.");

    profile = valid_video_profile();
    profile.instances[0].scenario = absolute_path("scenario.py");
    result = validator.validate(profile, environment);
    EXPECT_FALSE(result);
    EXPECT_NE(result.message.find("Python scenario modules are not supported"), std::string::npos);

    profile = valid_video_profile();
    profile.instances.clear();
    result = validator.validate(profile, environment);
    EXPECT_FALSE(result);
    EXPECT_EQ(result.message, "Add at least one LiveSplit instance.");

    profile.source = NdiSourceConfiguration{"sender", {}};
    result = validator.validate(profile, environment);
    EXPECT_FALSE(result);
    EXPECT_EQ(result.message, "NDI Runtime is unavailable: NDI runtime missing");

    environment.ndi_available = true;
    profile.source = NdiSourceConfiguration{"", {}};
    result = validator.validate(profile, environment);
    EXPECT_FALSE(result);
    EXPECT_EQ(result.message, "An NDI source name is required.");
}

TEST(ProfileDraftValidator, UsesInjectedScenarioLoaderForEveryInstance) {
    std::vector<std::filesystem::path> loaded;
    ProfileDraftValidator validator([&](const std::filesystem::path& path, const auto&) {
        loaded.push_back(path);
        if (path.filename() == "missing.yaml") {
            throw ConfigurationError("missing scenario");
        }
    });
    ProfileValidationEnvironment environment;
    environment.ndi_available = true;

    Profile profile = valid_video_profile();
    profile.instances.push_back({{54001}, absolute_path("second.yaml")});
    auto result = validator.validate(profile, environment);
    EXPECT_TRUE(result);
    ASSERT_EQ(loaded.size(), 2U);
    EXPECT_EQ(loaded[0].filename().string(), "scenario.yaml");
    EXPECT_EQ(loaded[1].filename().string(), "second.yaml");

    loaded.clear();
    profile.instances[0].scenario = absolute_path("missing.yaml");
    result = validator.validate(profile, environment);
    EXPECT_FALSE(result);
    EXPECT_EQ(result.message, "Scenario validation failed: missing scenario");
    ASSERT_EQ(loaded.size(), 1U);
}

TEST(ProfileDraftValidator, DefaultValidatorLoadsReferencedSharedDefinitions) {
    test::TemporaryDirectory directory;
    std::filesystem::create_directories(directory.path() / "shared");
    std::filesystem::create_directories(directory.path() / "scenarios");
    const auto shared_path = directory.path() / "shared" / "common.yaml";
    test::write_text(shared_path, R"(
schema_version: 2
definitions:
  conditions:
    wait:
      parameters:
        duration: 1s
      condition:
        type: elapsed
        duration: {param: duration}
)");
    const auto scenario_path = directory.path() / "scenarios" / "scenario.yaml";
    test::write_text(scenario_path, R"(
schema_version: 2
shared_definitions: ../shared/common.yaml
start_condition:
  use: wait
  with:
    duration: 2s
splits: []
)");

    Profile profile = valid_video_profile();
    profile.instances[0].scenario = path_to_utf8(scenario_path);
    ProfileValidationEnvironment environment;
    environment.ndi_available = true;
    ProfileDraftValidator validator;

    auto result = validator.validate(profile, environment);
    EXPECT_TRUE(result) << result.message;

    test::write_text(shared_path, "schema_version: 2\nunknown: value\n");
    result = validator.validate(profile, environment);
    EXPECT_FALSE(result);
    EXPECT_NE(result.message.find("Scenario validation failed:"), std::string::npos);
    EXPECT_NE(result.message.find("shared definitions"), std::string::npos);

    std::filesystem::remove(shared_path);
    result = validator.validate(profile, environment);
    EXPECT_FALSE(result);
    EXPECT_NE(result.message.find("Scenario validation failed:"), std::string::npos);
    EXPECT_NE(result.message.find("shared definitions file"), std::string::npos);
}

TEST(ProfileDraftValidator, InvalidDraftDoesNotReachApplyOrSavedState) {
    const Profile saved = valid_video_profile();
    ProfileDocument document;
    document.adopt_saved(saved, std::filesystem::path{L"C:/profiles/profile.json"});
    document.draft.instances[0].connection.port = 0;

    int apply_calls{};
    Profile applied = saved;
    const auto apply_if_valid = [&](const Profile& profile) {
        ProfileValidationEnvironment environment;
        environment.ndi_available = true;
        ProfileDraftValidator validator([](const auto&, const auto&) {});
        if (!validator.validate(profile, environment)) {
            return false;
        }
        ++apply_calls;
        applied = profile;
        return true;
    };

    EXPECT_FALSE(apply_if_valid(document.draft));
    EXPECT_EQ(apply_calls, 0);
    EXPECT_EQ(applied.instances[0].connection.port, 54000);
    ASSERT_TRUE(document.saved.has_value());
    EXPECT_TRUE(*document.saved == saved);
    EXPECT_TRUE(document.dirty());
}

TEST(SourceDiscoveryState, LoadsCameraSelectionAndModesWithFakeEnumerator) {
    const CameraModeInfo mode{1920, 1080, 60.0, "NV12", "subtype", true};
    const std::vector<CameraDeviceInfo> devices{
        {CameraBackend::media_foundation, 0, "Camera A", {mode}},
    };
    int enumerations{};
    SourceDiscoveryState state(false, {}, [&] {
        ++enumerations;
        return devices;
    });

    CameraSourceConfiguration camera;
    camera.device.name = "Camera A";
    camera.device.index = 0;
    camera.mode = {1920, 1080, 60.0, "subtype"};
    state.ensure_camera_devices(camera);

    EXPECT_EQ(enumerations, 1);
    EXPECT_TRUE(state.camera_devices_loaded());
    ASSERT_TRUE(state.selected_camera_index(camera.device).has_value());
    ASSERT_TRUE(state.selected_camera_mode_index(camera.mode).has_value());

    CameraSourceConfiguration mismatched = camera;
    mismatched.mode = {1280, 720, 30.0, "other"};
    auto selection = state.select_camera_device(0, mismatched.mode);
    ASSERT_TRUE(selection.has_value());
    EXPECT_EQ(selection->device.name, "Camera A");
    ASSERT_TRUE(selection->mode.has_value());
    EXPECT_EQ(selection->mode->width, 1920);
    EXPECT_EQ(selection->mode->subtype_guid, "subtype");
}

TEST(SourceDiscoveryState, CameraEnumeratorFailureBecomesANote) {
    SourceDiscoveryState state(false, {}, []() -> std::vector<CameraDeviceInfo> {
        throw std::runtime_error("enumeration failed");
    });
    CameraSourceConfiguration camera;
    state.refresh_camera_devices(camera);
    EXPECT_TRUE(state.camera_devices_loaded());
    EXPECT_TRUE(state.camera_devices().empty());
    EXPECT_NE(state.camera_note().find("enumeration failed"), std::string::npos);
}

TEST(SourceDiscoveryState, PollsNdiResultsAndReportsOfflineSelection) {
    std::atomic_int calls{};
    SourceDiscoveryState state(
        true,
        [&] {
            ++calls;
            return std::vector<std::string>{"sender A", "sender B"};
        },
        [] { return std::vector<CameraDeviceInfo>{}; }
    );

    state.refresh_ndi_sources(10.0);
    EXPECT_EQ(state.ndi_last_search(), 10.0);
    ASSERT_TRUE(wait_until([&] { return !state.ndi_search_busy(); }));
    ASSERT_TRUE(state.poll_ndi_discovery("offline sender"));
    EXPECT_EQ(calls.load(), 1);
    ASSERT_EQ(state.ndi_sources().size(), 2U);
    EXPECT_EQ(state.ndi_notice(), "Saved source is currently offline: offline sender");
}

TEST(SourceDiscoveryState, NdiDiscoveryErrorsAreReportedWithoutStartingWhenUnavailable) {
    SourceDiscoveryState unavailable(false, {}, [] { return std::vector<CameraDeviceInfo>{}; });
    unavailable.refresh_ndi_sources(20.0);
    EXPECT_FALSE(unavailable.ndi_search_busy());
    EXPECT_EQ(unavailable.ndi_last_search(), 0.0);

    SourceDiscoveryState failing(
        true,
        []() -> std::vector<std::string> { throw std::runtime_error("driver unavailable"); },
        [] { return std::vector<CameraDeviceInfo>{}; }
    );
    failing.refresh_ndi_sources(30.0);
    ASSERT_TRUE(wait_until([&] { return !failing.ndi_search_busy(); }));
    ASSERT_TRUE(failing.poll_ndi_discovery({}));
    EXPECT_EQ(failing.ndi_notice(), "NDI discovery failed: driver unavailable");
}

TEST(ProfilePreviewController, FailedInputOnlyRetriesAfterSourceEdit) {
    std::atomic_int attempts{};
    auto probe = std::make_shared<PreviewProbe>();
    const std::string first_path = absolute_path("first.mp4");
    const std::string second_path = absolute_path("second.mp4");
    ProfilePreviewController controller([&](const SourceConfiguration& source) {
        ++attempts;
        const auto& video = std::get<VideoSourceConfiguration>(source);
        if (video.path == first_path) {
            throw FrameSourceError("offline input", true);
        }
        return std::make_unique<PreviewSource>(probe);
    });
    SourceConfiguration source = VideoSourceConfiguration{first_path, {}};

    controller.update(source, true, false, 0.0);
    ASSERT_TRUE(wait_until([&] {
        controller.update(source, true, false, 0.0);
        return controller.snapshot().error == "offline input";
    }));
    for (int index = 0; index < 20; ++index) {
        controller.update(source, true, false, 1.0 + static_cast<double>(index) * 0.1);
    }
    EXPECT_EQ(attempts.load(), 1);

    std::get<VideoSourceConfiguration>(source).path = second_path;
    controller.source_edited();
    controller.update(source, true, false, 4.0);
    ASSERT_TRUE(wait_until([&] {
        controller.update(source, true, false, 4.0);
        return !controller.snapshot().image.empty();
    }));
    EXPECT_EQ(attempts.load(), 2);
}

TEST(ProfilePreviewController, RetoggleRetriesTheSameFailedInput) {
    std::atomic_int attempts{};
    ProfilePreviewController controller([&](const auto&) -> std::unique_ptr<FrameSource> {
        ++attempts;
        throw FrameSourceError("still offline", true);
    });
    SourceConfiguration source = VideoSourceConfiguration{absolute_path("input.mp4"), {}};
    controller.update(source, true, false, 0.0);
    ASSERT_TRUE(wait_until([&] {
        controller.update(source, true, false, 0.0);
        return controller.snapshot().error == "still offline";
    }));
    for (int index = 0; index < 10; ++index) {
        controller.update(source, true, false, 1.0 + static_cast<double>(index) * 0.1);
    }
    EXPECT_EQ(attempts.load(), 1);

    controller.set_enabled(false);
    controller.update(source, true, false, 3.0);
    controller.set_enabled(true);
    controller.update(source, true, false, 3.1);
    ASSERT_TRUE(wait_until([&] { return attempts.load() == 2; }));
}

TEST(ProfilePreviewController, ReusesInputAndPublishesNewFrames) {
    auto probe = std::make_shared<FrameCounterProbe>();
    int attempts{};
    ProfilePreviewController controller([&](const auto&) {
        ++attempts;
        return std::make_unique<FrameCounterSource>(probe);
    });
    SourceConfiguration source = VideoSourceConfiguration{absolute_path("input.mp4"), {}};

    ASSERT_TRUE(wait_until([&] {
        controller.update(source, true, false, 0.0);
        return !controller.snapshot().image.empty();
    }));
    EXPECT_EQ(attempts, 1);
    const auto first_revision = controller.snapshot_revision();
    const auto first_pixel = controller.snapshot().image.at<cv::Vec3b>(0, 0);

    ASSERT_TRUE(wait_until([&] {
        controller.update(source, true, false, 0.0);
        const auto& snapshot = controller.snapshot();
        return snapshot.revision > first_revision && !snapshot.image.empty() &&
               snapshot.image.at<cv::Vec3b>(0, 0) != first_pixel;
    }));
    EXPECT_EQ(attempts, 1);
    EXPECT_EQ(probe->opens.load(), 1);
}

TEST(ProfilePreviewController, KeepsAcquiringWhilePublicationIsThrottled) {
    auto probe = std::make_shared<FrameCounterProbe>();
    ProfilePreviewController controller([probe](const auto&) {
        return std::make_unique<FrameCounterSource>(probe);
    });
    SourceConfiguration source = VideoSourceConfiguration{absolute_path("input.mp4"), {}};

    ASSERT_TRUE(wait_until([&] {
        controller.update(source, true, false, 0.0);
        return !controller.snapshot().image.empty();
    }));

    const auto reads_before = probe->reads.load();
    const auto revision_before = controller.snapshot_revision();
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds{500};
    while (std::chrono::steady_clock::now() < deadline) {
        controller.update(source, true, false, 0.0);
        std::this_thread::sleep_for(std::chrono::milliseconds{5});
    }

    const auto reads =
        static_cast<int>(probe->reads.load() - reads_before);
    const auto publications = static_cast<int>(
        controller.snapshot_revision() - revision_before
    );
    EXPECT_GE(publications, 2);
    EXPECT_GT(reads, publications * 2);
}

TEST(ProfilePreviewController, ThrottlesRapidTransformEdits) {
    auto probe = std::make_shared<FrameCounterProbe>();
    ProfilePreviewController controller([probe](const auto&) {
        return std::make_unique<FrameCounterSource>(probe);
    });
    SourceConfiguration source = VideoSourceConfiguration{absolute_path("input.mp4"), {}};

    ASSERT_TRUE(wait_until([&] {
        controller.update(source, true, false, 0.0);
        return !controller.snapshot().image.empty();
    }));

    auto last_revision = controller.snapshot_revision();
    auto last_publication = std::chrono::steady_clock::now();
    std::vector<std::chrono::milliseconds> intervals;
    int publications = 0;
    int empty_revisions = 0;
    int step = 0;
    auto next_edit = std::chrono::steady_clock::now();
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds{650};
    while (std::chrono::steady_clock::now() < deadline) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= next_edit) {
            auto& video = std::get<VideoSourceConfiguration>(source);
            video.transform.resize = ResizeConfiguration{
                9 + step % 5,
                5 + step % 3,
                ResizeInterpolation::area,
                false,
            };
            ++step;
            next_edit = now + std::chrono::milliseconds{31 + step % 17};
        }
        controller.update(source, true, false, 0.0);
        const auto& snapshot = controller.snapshot();
        if (snapshot.revision != last_revision) {
            if (!snapshot.image.empty()) {
                const auto published_at = std::chrono::steady_clock::now();
                intervals.push_back(
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        published_at - last_publication
                    )
                );
                last_publication = published_at;
                ++publications;
            } else {
                ++empty_revisions;
            }
            last_revision = snapshot.revision;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{5});
    }

    EXPECT_GE(publications, 3);
    EXPECT_EQ(empty_revisions, 0);
    for (const auto interval : intervals) {
        EXPECT_GE(interval.count(), 80);
    }

    auto& video = std::get<VideoSourceConfiguration>(source);
    video.transform.resize = ResizeConfiguration{37, 19, ResizeInterpolation::area, false};
    const auto final_edit_at = std::chrono::steady_clock::now();
    ASSERT_TRUE(wait_until([&] {
        controller.update(source, true, false, 0.0);
        const auto& snapshot = controller.snapshot();
        return snapshot.image.cols == 37 && snapshot.image.rows == 19;
    }));
    const auto final_published_at = std::chrono::steady_clock::now();
    const auto final_transform_delay =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            final_published_at - final_edit_at
        );
    EXPECT_LE(final_transform_delay.count(), 300);
    const auto final_interval = std::chrono::duration_cast<std::chrono::milliseconds>(
        final_published_at - last_publication
    );
    EXPECT_GE(final_interval.count(), 80);
}

TEST(ProfilePreviewController, PublishesWhileTransformEditsOverlapProcessing) {
    auto control = std::make_shared<GatedFrameControl>();
    ProfilePreviewController controller([control](const auto&) {
        return std::make_unique<GatedFrameSource>(control);
    });
    SourceConfiguration source = VideoSourceConfiguration{absolute_path("input.mp4"), {}};

    ASSERT_TRUE(wait_until([&] {
        controller.update(source, true, false, 0.0);
        return !controller.snapshot().image.empty();
    }));
    const auto baseline_revision = controller.snapshot_revision();

    control->close_gate();
    if (!control->wait_until_blocked()) {
        control->open_gate();
        FAIL();
    }

    for (int step = 0; step < 12; ++step) {
        auto& video = std::get<VideoSourceConfiguration>(source);
        video.transform.resize = ResizeConfiguration{
            9 + step % 5,
            5 + step % 3,
            ResizeInterpolation::area,
            false,
        };
        controller.update(source, true, false, 0.0);
        control->release_one();
        std::this_thread::sleep_for(std::chrono::milliseconds{50});
        if (step + 1 < 12 && !control->wait_until_blocked()) {
            control->open_gate();
            FAIL();
        }
    }

    const auto published_during_edits =
        controller.snapshot_revision() - baseline_revision;
    EXPECT_GE(static_cast<int>(published_during_edits), 2);

    control->open_gate();
    ASSERT_TRUE(wait_until([&] {
        controller.update(source, true, false, 0.0);
        const auto& image = controller.snapshot().image;
        return image.cols == 10 && image.rows == 7;
    }, std::chrono::seconds{2}));
}

TEST(ProfilePreviewController, HiddenAndSessionStopPublishingInput) {
    auto probe = std::make_shared<FrameCounterProbe>();
    ProfilePreviewController controller([probe](const auto&) {
        return std::make_unique<FrameCounterSource>(probe);
    });
    SourceConfiguration source = VideoSourceConfiguration{absolute_path("input.mp4"), {}};

    ASSERT_TRUE(wait_until([&] {
        controller.update(source, true, false, 0.0);
        return !controller.snapshot().image.empty();
    }));
    const auto visible_revision = controller.snapshot_revision();
    controller.source_edited();
    controller.update(source, false, false, 0.1);
    EXPECT_EQ(probe->closes.load(), 1);
    EXPECT_TRUE(controller.snapshot().image.empty());
    EXPECT_GT(controller.snapshot_revision(), visible_revision);
    const auto hidden_revision = controller.snapshot_revision();
    for (int index = 0; index < 20; ++index) {
        controller.update(source, false, false, 0.1);
    }
    EXPECT_EQ(probe->opens.load(), 1);
    EXPECT_EQ(controller.snapshot_revision(), hidden_revision);

    ASSERT_TRUE(wait_until([&] {
        controller.update(source, true, false, 0.2);
        return probe->opens.load() == 2 && !controller.snapshot().image.empty();
    }));
    const auto resumed_revision = controller.snapshot_revision();
    EXPECT_GT(resumed_revision, hidden_revision);
    controller.source_edited();
    controller.update(source, true, true, 0.3);
    EXPECT_EQ(probe->closes.load(), 2);
    EXPECT_TRUE(controller.snapshot().image.empty());
    EXPECT_GT(controller.snapshot_revision(), resumed_revision);
    const auto session_revision = controller.snapshot_revision();
    for (int index = 0; index < 20; ++index) {
        controller.update(source, true, true, 0.3);
    }
    EXPECT_EQ(probe->opens.load(), 2);
    EXPECT_EQ(controller.snapshot_revision(), session_revision);
}

TEST(ProfilePreviewController, HiddenTabsSuspendAndSessionStopArePreserved) {
    auto probe = std::make_shared<PreviewProbe>();
    ProfilePreviewController controller([probe](const auto&) {
        return std::make_unique<PreviewSource>(probe);
    });
    SourceConfiguration source = VideoSourceConfiguration{absolute_path("input.mp4"), {}};

    controller.update(source, true, false, 0.0);
    ASSERT_TRUE(wait_until([&] { return probe->opens.load() == 1; }));
    controller.update(source, false, false, 1.0);
    EXPECT_EQ(probe->closes.load(), 1);

    controller.update(source, true, false, 2.0);
    ASSERT_TRUE(wait_until([&] { return probe->opens.load() == 2; }));
    controller.suspend();
    controller.update(source, true, false, 3.0);
    EXPECT_EQ(probe->closes.load(), 2);
    EXPECT_EQ(controller.status(), "Preview paused while the Session starts.");

    controller.resume();
    controller.update(source, true, false, 4.0);
    ASSERT_TRUE(wait_until([&] { return probe->opens.load() == 3; }));
    controller.update(source, true, true, 5.0);
    EXPECT_EQ(probe->closes.load(), 3);
    EXPECT_NE(controller.status().find("Session is active"), std::string::npos);
}

TEST(ProfilePreviewController, UsesSameSourceReadinessAsDraftValidation) {
    const std::string video_path = absolute_path("input.mp4");

    CameraSourceConfiguration camera;
    camera.device.name = "Camera";
    camera.mode = {1920, 1080, 60.0, "subtype"};

    CameraSourceConfiguration camera_without_device = camera;
    camera_without_device.device.name.clear();

    CameraSourceConfiguration camera_without_mode = camera;
    camera_without_mode.mode = {};

    CameraSourceConfiguration camera_without_subtype = camera;
    camera_without_subtype.mode.subtype_guid.clear();

    CameraSourceConfiguration camera_with_nan_fps = camera;
    camera_with_nan_fps.mode.fps = std::numeric_limits<double>::quiet_NaN();

    CameraSourceConfiguration camera_with_infinite_fps = camera;
    camera_with_infinite_fps.mode.fps = std::numeric_limits<double>::infinity();

    struct ReadinessCase {
        const char* name;
        SourceConfiguration source;
        bool expected_ready;
    };
    std::vector<ReadinessCase> cases{
        {"ready camera", camera, true},
        {"camera without device", camera_without_device, false},
        {"camera without mode", camera_without_mode, false},
        {"camera without subtype", camera_without_subtype, false},
        {"camera with NaN fps", camera_with_nan_fps, false},
        {"camera with infinite fps", camera_with_infinite_fps, false},
        {"ready video", VideoSourceConfiguration{video_path, {}}, true},
        {"video without path", VideoSourceConfiguration{"", {}}, false},
        {"relative video", VideoSourceConfiguration{"relative.mp4", {}}, false},
        {"ndi with name", NdiSourceConfiguration{"sender", {}}, ndi_enabled()},
        {"ndi without name", NdiSourceConfiguration{"", {}}, false},
    };
#ifdef _WIN32
    std::string malformed_video_path = "C:/";
    malformed_video_path.push_back(static_cast<char>(0xC3));
    malformed_video_path.push_back(static_cast<char>(0x28));
    malformed_video_path += ".mp4";
    cases.push_back(
        {"video with malformed UTF-8", VideoSourceConfiguration{malformed_video_path, {}}, false}
    );
#endif

    for (const auto& test_case : cases) {
        SCOPED_TRACE(test_case.name);

        Profile profile;
        profile.source = test_case.source;
        profile.instances.push_back({{54000}, absolute_path("scenario.yaml")});

        ProfileValidationEnvironment validation_environment;
        validation_environment.ndi_available = ndi_enabled();
        validation_environment.ndi_unavailable_message = "NDI runtime missing";
        ProfileDraftValidator validator([](const auto&, const auto&) {});
        const bool validator_ready = validator.validate(profile, validation_environment).valid;

        SourceReadinessEnvironment readiness_environment;
        readiness_environment.ndi_available = ndi_enabled();
        const bool readiness_ready =
            check_source_readiness(test_case.source, readiness_environment).ready();

        std::atomic_int attempts{};
        auto probe = std::make_shared<PreviewProbe>();
        ProfilePreviewController controller([&](const auto&) {
            ++attempts;
            return std::make_unique<PreviewSource>(probe);
        });
        controller.update(test_case.source, true, false, 0.0);

        if (validator_ready) {
            ASSERT_TRUE(wait_until([&] { return attempts == 1; }));
            controller.stop();
        } else {
            EXPECT_EQ(controller.status(), "Select an input source to preview.");
            controller.stop();
            EXPECT_EQ(attempts.load(), 0);
        }
        EXPECT_EQ(validator_ready, readiness_ready);
        EXPECT_EQ(validator_ready, test_case.expected_ready);
        controller.stop();
    }
}

}  // namespace divergencesplitter::ui

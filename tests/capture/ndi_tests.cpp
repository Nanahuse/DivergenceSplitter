#include <gtest/gtest.h>

#include <atomic>
#include <condition_variable>
#include <future>
#include <memory>
#include <string>
#include <mutex>
#include <new>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <vector>

#include "divergencesplitter/capture/ndi.hpp"
#include "divergencesplitter/capture/frame_source.hpp"
#include "divergencesplitter/capture/capture_pipeline.hpp"
#include "ndi_sdk_testing.hpp"
#include "test_support.hpp"

using namespace divergencesplitter;
using namespace std::chrono_literals;

namespace {
struct SdkAdapterState;
SdkAdapterState* sdk_adapter_state{};

struct SdkAdapterState {
    std::vector<std::string> events;
    bool receiver_created{true};
    void* receiver_handle{};
    NDIlib_v5 functions{};

    SdkAdapterState() {
        receiver_handle = &functions;
        functions.initialize = [] {
            sdk_adapter_state->events.emplace_back("initialize");
            return true;
        };
        functions.destroy = [] { sdk_adapter_state->events.emplace_back("destroy"); };
        functions.version = [] { return "instrumented"; };
        functions.recv_create_v3 = [](const NDIlib_recv_create_v3_t*) {
            sdk_adapter_state->events.emplace_back("create");
            return sdk_adapter_state->receiver_created
                ? static_cast<NDIlib_recv_instance_t>(sdk_adapter_state->receiver_handle)
                : nullptr;
        };
        functions.recv_destroy = [](NDIlib_recv_instance_t instance) {
            EXPECT_EQ(instance, sdk_adapter_state->receiver_handle);
            sdk_adapter_state->events.emplace_back("destroy_receiver");
        };
        functions.recv_capture_v2 = [](NDIlib_recv_instance_t, NDIlib_video_frame_v2_t* video,
                                       NDIlib_audio_frame_v2_t*, NDIlib_metadata_frame_t*,
                                       std::uint32_t) {
            sdk_adapter_state->events.emplace_back("capture");
            video->xres = 1;
            video->yres = 1;
            video->line_stride_in_bytes = 4;
            video->FourCC = NDIlib_FourCC_video_type_BGRA;
            return NDIlib_frame_type_video;
        };
        functions.recv_free_video_v2 = [](NDIlib_recv_instance_t,
                                          const NDIlib_video_frame_v2_t*) {
            sdk_adapter_state->events.emplace_back("free_video");
        };
    }
};

std::shared_ptr<NdiApi> make_instrumented_api(
    SdkAdapterState& state,
    bool fail_receiver_owner_allocation = false
) {
    sdk_adapter_state = &state;
    auto library = std::shared_ptr<void>(
        &state,
        [&state](void*) { state.events.emplace_back("unload"); }
    );
    return detail::make_ndi_sdk_api_for_testing(
        &state.functions,
        std::move(library),
        fail_receiver_owner_allocation
    );
}

struct FakeApi final : NdiApi {
    int initialized{}, destroyed{}, finders{}, freed_finders{}, receivers{}, freed_receivers{}, freed_frames{};
    bool init_ok{true}, finder_ok{true}, receiver_ok{true}, fail_sources{};
    std::vector<std::string> names{"PC (B)", "PC (A)", "PC (A)"};
    std::string selected;
    NdiFrameType next_type{NdiFrameType::none};
    NdiPixelFormat next_format{NdiPixelFormat::bgra};
    std::vector<std::uint8_t> pixels{1, 2, 3, 255, 4, 5, 6, 255};
    std::uint32_t last_timeout{};
    bool initialize() override { ++initialized; return init_ok; }
    void destroy() noexcept override { ++destroyed; }
    std::string version() const override { return "fake"; }
    Handle create_finder() override { ++finders; return finder_ok ? this : nullptr; }
    void destroy_finder(Handle) noexcept override { ++freed_finders; }
    void wait_for_sources(Handle, std::uint32_t ms) override { std::this_thread::sleep_for(std::chrono::milliseconds{ms}); }
    std::vector<std::string> sources(Handle) override {
        if (fail_sources) throw std::runtime_error("discovery failed");
        return names;
    }
    Receiver create_receiver(const std::string& name) override {
        ++receivers;
        selected = name;
        if (!receiver_ok) return {};
        return Receiver{this, [this](void*) { ++freed_receivers; }};
    }
    NdiCapturedFrame capture(Receiver receiver, std::uint32_t timeout) override {
        last_timeout = timeout;
        struct Lease {
            std::shared_ptr<void> receiver;
        };
        auto lease = std::shared_ptr<void>(new Lease{std::move(receiver)}, [this](void* value) {
            ++freed_frames;
            delete static_cast<Lease*>(value);
        });
        return {next_type, {2, 1, 8, next_format, pixels.data()},
            std::move(lease)};
    }
};
}



TEST(NdiSdkAdapter, FailedReceiverCreationDoesNotDestroyANullInstance) {
    SdkAdapterState state;
    auto api = make_instrumented_api(state);
    auto runtime = std::make_shared<NdiRuntime>(api);
    state.receiver_created = false;

    EXPECT_FALSE(api->create_receiver("offline source"));
    runtime.reset();
    api.reset();

    EXPECT_EQ(state.events, (std::vector<std::string>{
        "initialize", "create", "destroy", "unload"
    }));
    sdk_adapter_state = nullptr;
}

TEST(NdiSdkAdapter, ReceiverOwnerAllocationFailureDestroysReceiver) {
    SdkAdapterState state;
    auto api = make_instrumented_api(state, true);
    auto runtime = std::make_shared<NdiRuntime>(api);

    EXPECT_THROW((void)api->create_receiver("offline source"), std::bad_alloc);
    runtime.reset();
    api.reset();

    EXPECT_EQ(state.events, (std::vector<std::string>{
        "initialize", "create", "destroy_receiver", "destroy", "unload"
    }));
    sdk_adapter_state = nullptr;
}

TEST(NdiSdkAdapter, FrameLeaseOwnsSdkAndLibraryThroughShutdown) {
    SdkAdapterState state;
    auto api = make_instrumented_api(state);
    auto runtime = std::make_shared<NdiRuntime>(api);
    auto receiver = api->create_receiver("sender");
    ASSERT_TRUE(receiver);
    auto frame = api->capture(receiver, 0);
    ASSERT_EQ(frame.type, NdiFrameType::video);
    ASSERT_TRUE(frame.lease);
    receiver.reset();

    runtime.reset();
    api.reset();
    EXPECT_EQ(state.events, (std::vector<std::string>{"initialize", "create", "capture"}));

    frame.lease.reset();
    EXPECT_EQ(state.events, (std::vector<std::string>{
        "initialize", "create", "capture", "free_video", "destroy_receiver",
        "destroy", "unload"
    }));
    sdk_adapter_state = nullptr;
}

TEST(NdiRuntime, AvailabilityIsConsistent) {
    const auto& status = ndi_runtime_status();
    EXPECT_EQ(ndi_enabled(), status.availability == NdiAvailability::available);
    EXPECT_FALSE(status.message.empty());
}

TEST(Ndi, SharedRuntimeOutlivesFindersAndReceivers) {
    auto api = std::make_shared<FakeApi>();
    {
        auto runtime = std::make_shared<NdiRuntime>(api);
        EXPECT_EQ(api->initialized, 1);
        auto source = std::make_unique<NdiFrameSource>(NdiSourceOptions{"saved offline source"}, runtime);
        source->open();
        EXPECT_EQ(api->selected, "saved offline source");
        EXPECT_EQ(discover_ndi_sources(0ms, runtime), (std::vector<std::string>{"PC (A)", "PC (B)"}));
        EXPECT_EQ(api->freed_finders, 1);
        runtime.reset();
        EXPECT_EQ(api->destroyed, 0);
        source.reset();
        EXPECT_EQ(api->freed_receivers, 1);
    }
    EXPECT_EQ(api->destroyed, 1);
}

TEST(Ndi, FailedInitializationDoesNotDestroyAnUninitializedSdk) {
    auto api = std::make_shared<FakeApi>();
    api->init_ok = false;
    EXPECT_THROW((void)std::make_shared<NdiRuntime>(api), FrameSourceError);
    EXPECT_EQ(api->initialized, 1);
    EXPECT_EQ(api->destroyed, 0);
}

TEST(Ndi, DiscoveryCopiesNamesAndCleansUpOnExceptions) {
    auto api = std::make_shared<FakeApi>();
    auto runtime = std::make_shared<NdiRuntime>(api);
    auto names = discover_ndi_sources(0ms, runtime);
    api->names = {"new source"};
    EXPECT_EQ(names.front(), "PC (A)");
    EXPECT_EQ(discover_ndi_sources(0ms, runtime), api->names);
    api->fail_sources = true;
    EXPECT_THROW((void)discover_ndi_sources(0ms, runtime), std::runtime_error);
    EXPECT_EQ(api->finders, 3);
    EXPECT_EQ(api->freed_finders, 3);
    api->finder_ok = false;
    EXPECT_THROW((void)discover_ndi_sources(0ms, runtime), FrameSourceError);
    EXPECT_EQ(api->freed_finders, 3);
}

TEST(Ndi, ReceiverCreationFailureAndIdempotentClose) {
    auto api = std::make_shared<FakeApi>();
    auto runtime = std::make_shared<NdiRuntime>(api);
    NdiFrameSource source{{"sender"}, runtime};
    api->receiver_ok = false;
    EXPECT_THROW(source.open(), FrameSourceError);
    EXPECT_EQ(api->freed_receivers, 0);
    api->receiver_ok = true;
    source.open();
    source.open();
    source.close();
    source.close();
    EXPECT_EQ(api->receivers, 2);
    EXPECT_EQ(api->freed_receivers, 1);
}

TEST(Ndi, FrameLeaseKeepsReceiverAliveAfterHandleIsReleased) {
    auto api = std::make_shared<FakeApi>();
    api->next_type = NdiFrameType::video;
    auto receiver = api->create_receiver("sender");
    auto frame = api->capture(receiver, 50);
    receiver.reset();
    EXPECT_EQ(api->freed_receivers, 0);
    frame.lease.reset();
    EXPECT_EQ(api->freed_frames, 1);
    EXPECT_EQ(api->freed_receivers, 1);
}

TEST(Ndi, TimeoutAndSenderReturnKeepTheSameReceiver) {
    auto api = std::make_shared<FakeApi>();
    NdiFrameSource source{{"sender"}, std::make_shared<NdiRuntime>(api)};
    source.open();
    MonotonicTime captured_at;
    for (int i = 0; i < 10; ++i) EXPECT_TRUE(source.read(captured_at).empty());
    api->next_type = NdiFrameType::video;
    const auto image = source.read(captured_at);
    EXPECT_EQ(image.at<cv::Vec3b>(0, 0), (cv::Vec3b{1, 2, 3}));
    std::fill(api->pixels.begin(), api->pixels.end(), 0);
    EXPECT_EQ(image.at<cv::Vec3b>(0, 0), (cv::Vec3b{1, 2, 3}));
    EXPECT_EQ(api->receivers, 1);
    EXPECT_LE(api->last_timeout, 50u);
    EXPECT_EQ(api->freed_frames, 11);
}

TEST(Ndi, AllNonVideoBuffersAndConversionFailuresAreReleased) {
    auto api = std::make_shared<FakeApi>();
    NdiFrameSource source{{"sender"}, std::make_shared<NdiRuntime>(api)};
    source.open();
    MonotonicTime captured_at;
    for (auto type : {NdiFrameType::audio, NdiFrameType::metadata, NdiFrameType::status_change}) {
        api->next_type = type;
        EXPECT_TRUE(source.read(captured_at).empty());
    }
    api->next_type = NdiFrameType::video;
    api->next_format = NdiPixelFormat::unsupported;
    EXPECT_THROW((void)source.read(captured_at), FrameSourceError);
    api->next_type = NdiFrameType::error;
    EXPECT_THROW((void)source.read(captured_at), FrameSourceError);
    EXPECT_EQ(api->freed_frames, 5);
}

TEST(Ndi, RgbFormatsHonorPaddedStrideAndOwnTheirData) {
    std::vector<std::uint8_t> data{10, 20, 30, 0, 99, 99, 99, 99, 40, 50, 60, 255, 99, 99, 99, 99};
    for (auto format : {NdiPixelFormat::bgra, NdiPixelFormat::bgrx, NdiPixelFormat::rgba, NdiPixelFormat::rgbx}) {
        const auto output = ndi_video_to_bgr({1, 2, 8, format, data.data()});
        const bool blue = format == NdiPixelFormat::bgra || format == NdiPixelFormat::bgrx;
        EXPECT_EQ(output.at<cv::Vec3b>(1, 0), blue ? (cv::Vec3b{40, 50, 60}) : (cv::Vec3b{60, 50, 40}));
    }
    auto output = ndi_video_to_bgr({1, 2, 8, NdiPixelFormat::bgra, data.data()});
    std::fill(data.begin(), data.end(), 0);
    EXPECT_EQ(output.at<cv::Vec3b>(0, 0), (cv::Vec3b{10, 20, 30}));
}

TEST(Ndi, UyvyAndUyvaHonorStrideAndIgnoreAlphaPlane) {
    std::vector<std::uint8_t> data{128, 16, 128, 235, 99, 99, 128, 235, 128, 16, 99, 99, 0, 0, 0, 0};
    for (auto format : {NdiPixelFormat::uyvy, NdiPixelFormat::uyva}) {
        const auto output = ndi_video_to_bgr({2, 2, 6, format, data.data()});
        EXPECT_EQ(output.at<cv::Vec3b>(0, 0), (cv::Vec3b{0, 0, 0}));
        EXPECT_EQ(output.at<cv::Vec3b>(1, 0), (cv::Vec3b{255, 255, 255}));
    }
}

TEST(Ndi, RejectsInvalidDimensionsFormatsAndStride) {
    std::uint8_t data[8]{};
    EXPECT_THROW((void)ndi_video_to_bgr({2, 1, 7, NdiPixelFormat::bgra, data}), FrameSourceError);
    EXPECT_THROW((void)ndi_video_to_bgr({1, 1, 4, NdiPixelFormat::uyvy, data}), FrameSourceError);
    EXPECT_THROW((void)ndi_video_to_bgr({2, 0, 8, NdiPixelFormat::bgra, data}), FrameSourceError);
    EXPECT_THROW((void)ndi_video_to_bgr({2, 1, 8, NdiPixelFormat::bgra, nullptr}), FrameSourceError);
    EXPECT_THROW((void)ndi_video_to_bgr({2, 1, -8, NdiPixelFormat::bgra, data}), FrameSourceError);
}

namespace {
struct PipelineState {
    std::atomic_int opened{}, closed{}, reads{};
    std::mutex mutex;
    std::condition_variable changed;
    bool resume{}, fatal{};
};
class ControlledSource final : public FrameSource {
public:
    explicit ControlledSource(std::shared_ptr<PipelineState> state) : state_(std::move(state)) {}
    void open() override { ++state_->opened; }
    cv::Mat read(MonotonicTime& captured_at) override {
        std::unique_lock lock{state_->mutex};
        state_->changed.wait_for(lock, 20ms, [this] { return state_->resume || state_->fatal; });
        ++state_->reads;
        state_->changed.notify_all();
        if (state_->fatal) throw FrameSourceError("fatal receiver failure", false);
        if (!state_->resume) return {};
        state_->resume = false;
        captured_at = monotonic_now();
        return cv::Mat(2, 2, CV_8UC3, cv::Scalar{10, 20, 30});
    }
    void close() noexcept override { ++state_->closed; }
    std::string describe() const override { return "controlled"; }
private:
    std::shared_ptr<PipelineState> state_;
};

struct RestartRaceState {
    std::atomic<long long> stop_returned_ns{};
    std::atomic<long long> restart_launch_ns{};
    std::mutex completion_mutex;
    std::condition_variable completion_changed;
    int launched{};
    int finished{};

    int begin_launch() {
        std::scoped_lock lock{completion_mutex};
        return ++launched;
    }
    void cancel_launch() {
        {
            std::scoped_lock lock{completion_mutex};
            --launched;
        }
        completion_changed.notify_all();
    }
    void finish_worker() {
        {
            std::scoped_lock lock{completion_mutex};
            ++finished;
        }
        completion_changed.notify_all();
    }
    bool wait_for_workers(std::chrono::milliseconds timeout = 5s) {
        std::unique_lock lock{completion_mutex};
        return completion_changed.wait_for(lock, timeout, [this] {
            return finished == launched;
        });
    }
};
}

TEST(CapturePipeline, TimeoutResumeAndPromptStopWithoutReopen) {
    auto state = std::make_shared<PipelineState>();
    std::promise<void> delivered;
    auto received = delivered.get_future();
    CapturePipeline pipeline{std::make_unique<ControlledSource>(state), FrameNormalizer{},
        [&](auto) { delivered.set_value(); }, [](auto error) { ADD_FAILURE() << error; }};
    pipeline.start();
    {
        std::unique_lock lock{state->mutex};
        ASSERT_TRUE(state->changed.wait_for(lock, 2s, [&] { return state->reads >= 3; }));
        state->resume = true;
    }
    state->changed.notify_all();
    EXPECT_EQ(received.wait_for(2s), std::future_status::ready);
    const auto start = std::chrono::steady_clock::now();
    pipeline.stop();
    EXPECT_LT(std::chrono::steady_clock::now() - start, 500ms);
    EXPECT_EQ(state->opened, 1);
    EXPECT_EQ(state->closed, 1);
    EXPECT_EQ(pipeline.stats().frames_published, 1u);
}

TEST(CapturePipeline, FatalErrorIsReportedAndStopsCapture) {
    auto state = std::make_shared<PipelineState>();
    state->fatal = true;
    std::promise<std::string> reported;
    auto error = reported.get_future();
    CapturePipeline pipeline{std::make_unique<ControlledSource>(state), FrameNormalizer{},
        [](auto) { ADD_FAILURE(); }, [&](auto message) { reported.set_value(message); }};
    pipeline.start();
    ASSERT_EQ(error.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(error.get(), "fatal receiver failure");
    pipeline.stop();
    EXPECT_FALSE(pipeline.stats().running);
    EXPECT_GE(state->closed, 1);
}

TEST(CapturePipeline, RestartsAfterFatalError) {
    auto state = std::make_shared<PipelineState>();
    state->fatal = true;
    std::promise<std::string> reported;
    auto error = reported.get_future();
    std::promise<void> delivered;
    auto received = delivered.get_future();
    CapturePipeline pipeline{std::make_unique<ControlledSource>(state), FrameNormalizer{},
        [&](auto) { delivered.set_value(); },
        [&](auto message) { reported.set_value(message); }};

    pipeline.start();
    ASSERT_EQ(error.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(error.get(), "fatal receiver failure");
    const auto stopped = pipeline.stats();
    EXPECT_FALSE(stopped.running);
    EXPECT_EQ(stopped.last_error, "fatal receiver failure");

    {
        std::unique_lock lock{state->mutex};
        state->fatal = false;
        state->resume = true;
    }
    state->changed.notify_all();

    pipeline.start();
    EXPECT_EQ(received.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(state->opened, 2);
    pipeline.stop();
    EXPECT_GE(state->closed, 2);
}

TEST(CapturePipeline, RestartLaunchFailureRestoresStateAndJoinsWorker) {
    auto state = std::make_shared<PipelineState>();
    state->fatal = true;
    std::atomic_int launch_calls{};
    std::atomic_int fail_on_call{2};
    CapturePipeline::ThreadLauncher launcher =
        [&](std::function<void()> entry) -> std::thread {
            const int call = launch_calls.fetch_add(1) + 1;
            if (call == fail_on_call.load()) {
                throw std::runtime_error("capture thread launch failure");
            }
            return std::thread(std::move(entry));
        };

    std::mutex error_mutex;
    std::condition_variable error_changed;
    std::atomic_bool launch_failure_reported{};
    std::atomic_bool frame_delivered{};
    std::promise<void> delivered;
    auto received = delivered.get_future();
    CapturePipeline* pipeline_ptr{};
    CapturePipeline pipeline{std::make_unique<ControlledSource>(state), FrameNormalizer{},
        [&](auto) {
            if (!frame_delivered.exchange(true)) {
                delivered.set_value();
            }
        },
        [&](const std::string& message) {
            if (message == "capture thread launch failure") {
                launch_failure_reported = true;
            } else {
                {
                    std::scoped_lock lock{state->mutex};
                    state->fatal = false;
                    state->resume = true;
                }
                state->changed.notify_all();
                pipeline_ptr->start();
            }
            error_changed.notify_all();
        },
        nullptr,
        launcher};
    pipeline_ptr = &pipeline;

    pipeline.start();
    {
        std::unique_lock lock{error_mutex};
        ASSERT_TRUE(error_changed.wait_for(lock, 2s, [&] {
            return launch_failure_reported.load();
        }));
    }
    const auto failed = pipeline.stats();
    EXPECT_FALSE(failed.running);
    EXPECT_EQ(failed.last_error, "capture thread launch failure");

    // stop() must join the retained worker handle rather than leave it detached.
    pipeline.stop();
    EXPECT_FALSE(pipeline.stats().running);

    fail_on_call = 0;
    pipeline.start();
    ASSERT_EQ(received.wait_for(2s), std::future_status::ready);
    pipeline.stop();
}

TEST(CapturePipeline, ExternalStartLaunchFailureRestoresStateForRetry) {
    auto state = std::make_shared<PipelineState>();
    state->fatal = true;
    std::atomic_int launch_calls{};
    std::atomic_int fail_on_call{2};
    const std::system_error launch_failure{
        std::make_error_code(std::errc::resource_unavailable_try_again),
        "capture thread launch failure"};
    const std::string launch_failure_message = launch_failure.what();
    CapturePipeline::ThreadLauncher launcher =
        [&](std::function<void()> entry) -> std::thread {
            const int call = launch_calls.fetch_add(1) + 1;
            if (call == fail_on_call.load()) {
                throw launch_failure;
            }
            return std::thread(std::move(entry));
        };

    std::promise<std::string> reported;
    auto error = reported.get_future();
    std::promise<void> delivered;
    auto received = delivered.get_future();
    CapturePipeline pipeline{std::make_unique<ControlledSource>(state), FrameNormalizer{},
        [&](auto) { delivered.set_value(); },
        [&](auto message) { reported.set_value(message); },
        nullptr,
        launcher};

    pipeline.start();
    ASSERT_EQ(error.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(error.get(), "fatal receiver failure");
    EXPECT_FALSE(pipeline.stats().running);

    // The external restart cannot launch a worker; state must roll back so a
    // caller can retry without an intervening stop().
    EXPECT_THROW(pipeline.start(), std::system_error);
    EXPECT_FALSE(pipeline.stats().running);
    EXPECT_EQ(pipeline.stats().last_error, launch_failure_message);
    EXPECT_EQ(launch_calls.load(), 2);

    {
        std::scoped_lock lock{state->mutex};
        state->fatal = false;
        state->resume = true;
    }
    state->changed.notify_all();

    fail_on_call = 0;
    pipeline.start();
    ASSERT_EQ(received.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(launch_calls.load(), 3);
    pipeline.stop();
    EXPECT_GE(state->closed, 2);
}

TEST(CapturePipeline, StartFromLaunchFailureCallbackRestarts) {
    auto state = std::make_shared<PipelineState>();
    state->fatal = true;
    std::atomic_int launch_calls{};
    std::atomic_int fail_on_call{2};
    const std::system_error launch_failure{
        std::make_error_code(std::errc::resource_unavailable_try_again),
        "capture thread launch failure"};
    const std::string launch_failure_message = launch_failure.what();
    CapturePipeline::ThreadLauncher launcher =
        [&](std::function<void()> entry) -> std::thread {
            const int call = launch_calls.fetch_add(1) + 1;
            if (call == fail_on_call.load()) {
                throw launch_failure;
            }
            return std::thread(std::move(entry));
        };

    std::promise<void> delivered;
    auto received = delivered.get_future();
    std::atomic_bool fatal_retry_requested{};
    std::atomic_bool launch_retry_requested{};
    std::atomic_bool start_returned{};
    CapturePipeline* pipeline_ptr{};
    CapturePipeline pipeline{std::make_unique<ControlledSource>(state), FrameNormalizer{},
        [&](auto) { delivered.set_value(); },
        [&](const std::string& message) {
            if (message == "fatal receiver failure") {
                {
                    std::scoped_lock lock{state->mutex};
                    state->fatal = false;
                    state->resume = true;
                }
                state->changed.notify_all();
                pipeline_ptr->start();
                fatal_retry_requested = true;
                return;
            }
            EXPECT_EQ(message, launch_failure_message);
            if (!launch_retry_requested.exchange(true)) {
                pipeline_ptr->start();
                start_returned = true;
            }
        },
        nullptr,
        launcher};
    pipeline_ptr = &pipeline;

    pipeline.start();
    ASSERT_EQ(received.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(fatal_retry_requested.load());
    EXPECT_TRUE(launch_retry_requested.load());
    EXPECT_TRUE(start_returned.load());
    EXPECT_EQ(launch_calls.load(), 3);
    EXPECT_EQ(state->opened.load(), 2);
    pipeline.stop();
}

TEST(CapturePipeline, StartFromFatalErrorCallbackRestarts) {
    auto state = std::make_shared<PipelineState>();
    state->fatal = true;
    std::promise<void> reported;
    auto error_done = reported.get_future();
    std::promise<void> delivered;
    auto received = delivered.get_future();
    std::atomic_bool start_returned{};
    CapturePipeline* pipeline_ptr{};
    CapturePipeline pipeline{std::make_unique<ControlledSource>(state), FrameNormalizer{},
        [&](auto) { delivered.set_value(); },
        [&](auto message) {
            EXPECT_EQ(message, "fatal receiver failure");
            const auto stats = pipeline_ptr->stats();
            EXPECT_FALSE(stats.running);
            EXPECT_EQ(stats.last_error, "fatal receiver failure");
            {
                std::scoped_lock lock{state->mutex};
                state->fatal = false;
                state->resume = true;
            }
            state->changed.notify_all();
            pipeline_ptr->start();
            start_returned = true;
            reported.set_value();
        }};
    pipeline_ptr = &pipeline;

    pipeline.start();
    ASSERT_EQ(error_done.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(start_returned.load());
    EXPECT_EQ(received.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(state->opened, 2);
    pipeline.stop();
    EXPECT_GE(state->closed, 2);
}

TEST(CapturePipeline, StartFromFrameCallbackDoesNotBlockStop) {
    auto state = std::make_shared<PipelineState>();
    state->resume = true;
    auto gate = std::make_shared<test::CallbackGate>();
    auto start_returned = std::make_shared<std::atomic_bool>(false);
    auto pipeline_weak = std::make_shared<std::weak_ptr<CapturePipeline>>();
    auto pipeline = std::make_shared<CapturePipeline>(
        std::make_unique<ControlledSource>(state), FrameNormalizer{},
        [gate, start_returned, pipeline_weak](auto) {
            gate->enter_and_wait();
            if (auto current = pipeline_weak->lock()) {
                current->start();
            }
            start_returned->store(true);
        },
        [](auto error) { ADD_FAILURE() << error; });
    *pipeline_weak = pipeline;

    // Keep ownership on this thread and join the blocked worker on every exit,
    // including an assertion that returns before the stopper is created.
    [[maybe_unused]] test::StopOnExit cleanup{pipeline, gate};
    pipeline->start();
    ASSERT_TRUE(gate->wait_entered(2s));

    auto stop_completed = std::make_shared<std::atomic_bool>(false);
    std::thread stopper{[pipeline, stop_completed] {
        pipeline->stop();
        stop_completed->store(true);
    }};

    const bool stop_observed = test::observe_before_gate_release(*gate, [pipeline] {
        return !pipeline->stats().running;
    });
    if (!stop_observed) {
        cleanup.disarm();
        stopper.detach();
        FAIL() << "stop() did not publish its request while the frame callback was blocked";
    }
    if (!test::wait_until([&] { return stop_completed->load(); }, 2s)) {
        cleanup.disarm();
        stopper.detach();
        FAIL() << "stop() deadlocked while the frame callback restarted the pipeline";
    }
    stopper.join();

    EXPECT_TRUE(start_returned->load());
    EXPECT_EQ(state->opened.load(), 1);
}

TEST(CapturePipeline, EarlyExitWhileCallbackBlockedJoinsWorker) {
    auto state = std::make_shared<PipelineState>();
    state->resume = true;
    auto gate = std::make_shared<test::CallbackGate>();
    auto start_returned = std::make_shared<std::atomic_bool>(false);
    auto pipeline_weak = std::make_shared<std::weak_ptr<CapturePipeline>>();
    auto pipeline = std::make_shared<CapturePipeline>(
        std::make_unique<ControlledSource>(state), FrameNormalizer{},
        [gate, start_returned, pipeline_weak](auto) {
            gate->enter_and_wait();
            if (auto current = pipeline_weak->lock()) {
                current->start();
            }
            start_returned->store(true);
        },
        [](auto error) { ADD_FAILURE() << error; });
    *pipeline_weak = pipeline;

    bool callback_blocked = false;
    {
        [[maybe_unused]] test::StopOnExit cleanup{pipeline, gate};
        pipeline->start();
        callback_blocked = gate->wait_entered(2s);
        // Return from the guarded scope before creating a stopper, matching an
        // early assertion failure while the callback still owns a weak_ptr.
    }

    EXPECT_TRUE(callback_blocked);
    EXPECT_TRUE(start_returned->load());
    EXPECT_EQ(state->opened.load(), 1);
    EXPECT_EQ(state->closed.load(), 1);
}

TEST(CapturePipeline, StartFromFatalErrorCallbackDoesNotBlockStop) {
    auto state = std::make_shared<PipelineState>();
    state->fatal = true;
    std::mutex callback_mutex;
    std::condition_variable callback_changed;
    bool callback_entered{};
    bool allow_start{};
    bool start_returned{};
    CapturePipeline* pipeline_ptr{};
    CapturePipeline pipeline{std::make_unique<ControlledSource>(state), FrameNormalizer{},
        [](auto) { ADD_FAILURE(); },
        [&](auto) {
            std::unique_lock lock{callback_mutex};
            callback_entered = true;
            callback_changed.notify_all();
            callback_changed.wait(lock, [&] { return allow_start; });
            pipeline_ptr->start();
            start_returned = true;
        }};
    pipeline_ptr = &pipeline;

    pipeline.start();
    {
        std::unique_lock lock{callback_mutex};
        ASSERT_TRUE(callback_changed.wait_for(lock, 2s, [&] { return callback_entered; }));
    }

    std::thread stopper{[&] { pipeline.stop(); }};
    std::this_thread::sleep_for(50ms);
    {
        std::scoped_lock lock{callback_mutex};
        allow_start = true;
    }
    callback_changed.notify_all();
    stopper.join();

    {
        std::scoped_lock lock{callback_mutex};
        EXPECT_TRUE(start_returned);
    }
    EXPECT_FALSE(pipeline.stats().running);
    EXPECT_GE(state->closed, 1);
}

TEST(CapturePipeline, StopFromFrameCallbackStopsWithoutJoiningWorker) {
    auto state = std::make_shared<PipelineState>();
    state->resume = true;
    std::promise<void> stopped;
    auto stop_done = stopped.get_future();
    std::atomic_bool stop_called{};
    CapturePipeline* pipeline_ptr{};
    CapturePipeline pipeline{std::make_unique<ControlledSource>(state), FrameNormalizer{},
        [&](auto) {
            if (!stop_called.exchange(true)) {
                pipeline_ptr->stop();
                stopped.set_value();
            }
        },
        [](auto error) { ADD_FAILURE() << error; }};
    pipeline_ptr = &pipeline;

    pipeline.start();
    ASSERT_EQ(stop_done.wait_for(2s), std::future_status::ready);

    // The callback must leave the join handle in place for an external stop.
    pipeline.stop();
    EXPECT_FALSE(pipeline.stats().running);
}

TEST(CapturePipeline, StopFromFrameCallbackDuringExternalStopDoesNotBlock) {
    auto state = std::make_shared<PipelineState>();
    state->resume = true;
    auto gate = std::make_shared<test::CallbackGate>();
    auto callback_stop_returned = std::make_shared<std::atomic_bool>(false);
    auto pipeline_weak = std::make_shared<std::weak_ptr<CapturePipeline>>();
    auto pipeline = std::make_shared<CapturePipeline>(
        std::make_unique<ControlledSource>(state), FrameNormalizer{},
        [gate, callback_stop_returned, pipeline_weak](auto) {
            gate->enter_and_wait();
            if (auto current = pipeline_weak->lock()) {
                current->stop();
            }
            callback_stop_returned->store(true);
        },
        [](auto error) { ADD_FAILURE() << error; });
    *pipeline_weak = pipeline;

    [[maybe_unused]] test::StopOnExit cleanup{pipeline, gate};
    pipeline->start();
    ASSERT_TRUE(gate->wait_entered(2s));

    auto stop_completed = std::make_shared<std::atomic_bool>(false);
    std::thread stopper{[pipeline, stop_completed] {
        pipeline->stop();
        stop_completed->store(true);
    }};

    // stop() has published its request and moved the join handle; the worker
    // is now waiting for the callback to return before the external join ends.
    const bool stopped_before_release = test::observe_before_gate_release(*gate, [pipeline] {
        return !pipeline->stats().running;
    });
    const bool stop_finished = test::wait_until([&] { return stop_completed->load(); }, 2s);
    if (!stop_finished) {
        stopper.detach();
    } else {
        stopper.join();
    }
    if (!stopped_before_release || !stop_finished) {
        cleanup.disarm();
    }

    ASSERT_TRUE(stopped_before_release);
    ASSERT_TRUE(stop_finished);
    EXPECT_TRUE(callback_stop_returned->load());
    EXPECT_FALSE(pipeline->stats().running);
}

TEST(CapturePipeline, ExternalStopKeepsStoppingUntilWorkerJoinCompletes) {
    auto state = std::make_shared<PipelineState>();
    auto worker_gate = std::make_shared<test::CallbackGate>();
    CapturePipeline::ThreadLauncher launcher =
        [worker_gate](std::function<void()> entry) -> std::thread {
            return std::thread([entry = std::move(entry), worker_gate]() mutable {
                entry();
                // Keep the worker thread alive after run() has published its
                // teardown state so an external stop is still joining it.
                worker_gate->enter_and_wait();
            });
        };
    auto pipeline = std::make_shared<CapturePipeline>(
        std::make_unique<ControlledSource>(state), FrameNormalizer{},
        [](auto) {},
        [](auto error) { ADD_FAILURE() << error; },
        nullptr,
        launcher);

    [[maybe_unused]] test::StopOnExit cleanup{pipeline, worker_gate};
    pipeline->start();
    ASSERT_TRUE(test::wait_until([&] { return state->opened.load() == 1; }));

    auto stop_completed = std::make_shared<std::atomic_bool>(false);
    std::thread stopper{[pipeline, stop_completed] {
        pipeline->stop();
        stop_completed->store(true);
    }};

    const bool worker_exited = worker_gate->wait_entered(2s);
    if (!worker_exited) {
        worker_gate->release();
        stopper.detach();
        cleanup.disarm();
    }
    ASSERT_TRUE(worker_exited);

    auto start_completed = std::make_shared<std::atomic_bool>(false);
    std::thread starter{[pipeline, start_completed] {
        pipeline->start();
        start_completed->store(true);
    }};
    const bool start_returned_during_join =
        test::wait_until([&] { return start_completed->load(); }, 2s);

    worker_gate->release();
    const bool stop_finished = test::wait_until([&] { return stop_completed->load(); }, 2s);
    if (!stop_finished) {
        stopper.detach();
    } else {
        stopper.join();
    }
    const bool start_finished = test::wait_until([&] { return start_completed->load(); }, 2s);
    if (!start_finished) {
        starter.detach();
    } else {
        starter.join();
    }
    if (!start_returned_during_join || !stop_finished || !start_finished) {
        cleanup.disarm();
    } else {
        pipeline->stop();
    }

    EXPECT_TRUE(start_returned_during_join);
    EXPECT_TRUE(stop_finished);
    EXPECT_TRUE(start_finished);
    EXPECT_EQ(state->opened.load(), 1);
    EXPECT_EQ(state->closed.load(), 1);
    EXPECT_FALSE(pipeline->stats().running);
}

TEST(CapturePipeline, StartFromFatalErrorCallbackRacesWithStopWithoutDeadlock) {
    for (int attempt = 0; attempt < 100; ++attempt) {
        auto state = std::make_shared<PipelineState>();
        state->fatal = true;
        std::atomic_bool callback_entered{};
        std::atomic_bool callback_handled{};
        std::atomic_bool go{};
        std::atomic_bool start_returned{};
        CapturePipeline* pipeline_ptr{};
        CapturePipeline pipeline{std::make_unique<ControlledSource>(state), FrameNormalizer{},
            [](auto) { ADD_FAILURE(); },
            [&](auto) {
                if (callback_handled.exchange(true)) {
                    return;
                }
                callback_entered = true;
                while (!go.load()) {
                    std::this_thread::yield();
                }
                pipeline_ptr->start();
                start_returned = true;
            }};
        pipeline_ptr = &pipeline;

        pipeline.start();
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        while (!callback_entered.load() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        ASSERT_TRUE(callback_entered.load());

        std::thread stopper{[&] {
            while (!go.load()) {
                std::this_thread::yield();
            }
            pipeline.stop();
        }};
        go = true;
        stopper.join();

        EXPECT_TRUE(start_returned.load());
        EXPECT_FALSE(pipeline.stats().running);
    }
}

TEST(CapturePipeline, StopFromFatalErrorCallbackCancelsExternalRestart) {
    auto state = std::make_shared<PipelineState>();
    state->fatal = true;
    std::mutex callback_mutex;
    std::condition_variable callback_changed;
    bool error_entered{};
    bool allow_error{};
    std::atomic_bool stop_called{};
    std::atomic_int launch_calls{};
    CapturePipeline* pipeline_ptr{};
    CapturePipeline::ThreadLauncher launcher =
        [&](std::function<void()> entry) -> std::thread {
            ++launch_calls;
            return std::thread(std::move(entry));
        };
    CapturePipeline pipeline{std::make_unique<ControlledSource>(state), FrameNormalizer{},
        [](auto) { ADD_FAILURE(); },
        [&](auto) {
            if (stop_called.exchange(true)) {
                return;
            }
            std::unique_lock lock{callback_mutex};
            error_entered = true;
            callback_changed.notify_all();
            callback_changed.wait(lock, [&] { return allow_error; });
            // The external start() reserved a run and is joining this worker.
            pipeline_ptr->stop();
        },
        nullptr,
        launcher};
    pipeline_ptr = &pipeline;

    pipeline.start();
    {
        std::unique_lock lock{callback_mutex};
        ASSERT_TRUE(callback_changed.wait_for(lock, 2s, [&] { return error_entered; }));
    }
    ASSERT_FALSE(pipeline.stats().running);

    std::thread starter{[&] { pipeline.start(); }};
    bool reserved = false;
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (std::chrono::steady_clock::now() < deadline) {
        if (pipeline.stats().running) {
            reserved = true;
            break;
        }
        std::this_thread::yield();
    }
    {
        std::scoped_lock lock{callback_mutex};
        allow_error = true;
    }
    callback_changed.notify_all();
    starter.join();

    ASSERT_TRUE(reserved);
    EXPECT_TRUE(stop_called.load());
    EXPECT_EQ(launch_calls.load(), 1);
    EXPECT_FALSE(pipeline.stats().running);
}

TEST(CapturePipeline, StopWaitsForRestartHandleTransfer) {
    auto state = std::make_shared<PipelineState>();
    state->fatal = true;
    std::atomic_int launch_calls{};
    std::atomic_bool restart_launch_entered{};
    std::atomic_bool allow_restart_launch{};
    std::atomic_bool stop_started{};
    std::atomic_bool stop_returned{};
    std::atomic_bool replacement_finished{};
    std::mutex restart_launch_mutex;
    std::condition_variable restart_launch_changed;
    struct RestartLaunchGate {
        RestartLaunchGate(std::atomic_bool& allowed, std::mutex& mutex,
                          std::condition_variable& changed)
            : allowed_(allowed), mutex_(mutex), changed_(changed) {}
        ~RestartLaunchGate() { release(); }
        RestartLaunchGate(const RestartLaunchGate&) = delete;
        RestartLaunchGate& operator=(const RestartLaunchGate&) = delete;
        void release() {
            {
                std::lock_guard lock{mutex_};
                allowed_ = true;
            }
            changed_.notify_all();
        }

    private:
        std::atomic_bool& allowed_;
        std::mutex& mutex_;
        std::condition_variable& changed_;
    };
    CapturePipeline::ThreadLauncher launcher =
        [&](std::function<void()> entry) -> std::thread {
            const int call = launch_calls.fetch_add(1) + 1;
            if (call == 2) {
                restart_launch_entered = true;
                {
                    std::unique_lock lock{restart_launch_mutex};
                    restart_launch_changed.notify_all();
                    restart_launch_changed.wait(lock, [&] {
                        return allow_restart_launch.load();
                    });
                }
                return std::thread(
                    [entry = std::move(entry), &replacement_finished]() mutable {
                        entry();
                        replacement_finished = true;
                    }
                );
            }
            return std::thread(std::move(entry));
        };

    std::atomic_bool retry_requested{};
    CapturePipeline* pipeline_ptr{};
    CapturePipeline pipeline{std::make_unique<ControlledSource>(state), FrameNormalizer{},
        [](auto) { ADD_FAILURE(); },
        [&](const std::string& message) {
            EXPECT_EQ(message, "fatal receiver failure");
            if (!retry_requested.exchange(true)) {
                pipeline_ptr->start();
            }
        },
        nullptr,
        launcher};
    RestartLaunchGate restart_launch_gate{
        allow_restart_launch, restart_launch_mutex, restart_launch_changed};
    pipeline_ptr = &pipeline;

    pipeline.start();
    {
        std::unique_lock lock{restart_launch_mutex};
        ASSERT_TRUE(restart_launch_changed.wait_for(lock, 2s, [&] {
            return restart_launch_entered.load();
        }));
    }
    ASSERT_EQ(launch_calls.load(), 2);

    std::thread stopper{[&] {
        stop_started = true;
        pipeline.stop();
        stop_returned = true;
    }};
    while (!stop_started.load()) {
        std::this_thread::yield();
    }

    // stop() must not return while the worker has moved its join handle out
    // but has not yet installed the replacement.
    std::this_thread::sleep_for(100ms);
    const bool stop_returned_early = stop_returned.load();

    restart_launch_gate.release();
    stopper.join();

    EXPECT_FALSE(stop_returned_early);
    EXPECT_TRUE(stop_returned.load());
    EXPECT_TRUE(replacement_finished.load());
    EXPECT_EQ(launch_calls.load(), 2);
    EXPECT_FALSE(pipeline.stats().running);
    EXPECT_LE(state->opened.load(), 2);
}

TEST(CapturePipeline, StopDoesNotReturnAcrossRestartHandleTransfer) {
    using Clock = std::chrono::steady_clock;
    constexpr int max_attempts = 100;
    auto now_ns = [] {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(
            Clock::now().time_since_epoch()
        ).count();
    };

    bool saw_restart_launch{};
    bool launch_after_stop{};
    for (int attempt = 0; attempt < max_attempts && !launch_after_stop; ++attempt) {
        auto state = std::make_shared<PipelineState>();
        state->fatal = true;
        auto race = std::make_shared<RestartRaceState>();
        CapturePipeline::ThreadLauncher launcher =
            [race, now_ns](std::function<void()> entry) -> std::thread {
                const int call = race->begin_launch();
                try {
                    if (call == 2) {
                        // Let stop() finish publishing its return timestamp if it
                        // won the gap between the handle transfer and this launch.
                        std::this_thread::sleep_for(1ms);
                        race->restart_launch_ns = now_ns();
                    }
                    return std::thread(
                        [entry = std::move(entry), race]() mutable {
                            entry();
                            race->finish_worker();
                        }
                    );
                } catch (...) {
                    // A failed launch never starts a worker, so release its
                    // completion slot before propagating the error.
                    race->cancel_launch();
                    throw;
                }
            };

        std::atomic_bool retry_requested{};
        std::atomic_bool stop_requested{};
        CapturePipeline* pipeline_ptr{};
        CapturePipeline pipeline{std::make_unique<ControlledSource>(state), FrameNormalizer{},
            [](auto) { ADD_FAILURE(); },
            [&](const std::string& message) {
                EXPECT_EQ(message, "fatal receiver failure");
                if (retry_requested.exchange(true)) {
                    return;
                }
                pipeline_ptr->start();
                stop_requested = true;
            },
            nullptr,
            launcher};
        pipeline_ptr = &pipeline;

        const auto stopper_delay = attempt < 50 ? 0ms : 1ms;
        std::thread stopper{[&, stopper_delay] {
            while (!stop_requested.load()) {
                std::this_thread::yield();
            }
            std::this_thread::sleep_for(stopper_delay);
            pipeline_ptr->stop();
            race->stop_returned_ns = now_ns();
        }};
        std::atomic_bool contenders_done{};
        std::vector<std::thread> contenders;
        for (int index = 0; index < 3; ++index) {
            contenders.emplace_back([&] {
                while (!contenders_done.load()) {
                    (void)pipeline_ptr->stats();
                    std::this_thread::yield();
                }
            });
        }

        auto join_contenders = [&] {
            contenders_done = true;
            for (auto& contender : contenders) {
                if (contender.joinable()) {
                    contender.join();
                }
            }
        };

        try {
            pipeline.start();
            stopper.join();
        } catch (...) {
            // Release and join every helper thread before reporting the failure.
            stop_requested = true;
            if (stopper.joinable()) {
                stopper.join();
            }
            join_contenders();
            throw;
        }

        // Wait for every launched worker to finish before reading the timestamps
        // or letting the pipeline and test locals go out of scope. Workers that
        // were detached by a successful replacement still run entry() and may
        // touch the pipeline after either stop() call returns.
        const bool workers_finished = race->wait_for_workers(5s);

        const auto stopped_ns = race->stop_returned_ns.load();
        const auto launched_ns = race->restart_launch_ns.load();
        if (launched_ns != 0) {
            saw_restart_launch = true;
        }
        if (stopped_ns != 0 && launched_ns > stopped_ns) {
            launch_after_stop = true;
        }

        join_contenders();
        pipeline.stop();
        EXPECT_TRUE(workers_finished);
    }

    EXPECT_TRUE(saw_restart_launch);
    EXPECT_FALSE(launch_after_stop);
}

TEST(CapturePipeline, FailedReplacementLaunchReleasesWorkerCompletionSlot) {
    auto state = std::make_shared<PipelineState>();
    state->fatal = true;
    auto race = std::make_shared<RestartRaceState>();
    const std::system_error launch_failure{
        std::make_error_code(std::errc::resource_unavailable_try_again),
        "replacement launch failure"};
    const std::string launch_failure_message = launch_failure.what();

    CapturePipeline::ThreadLauncher launcher =
        [race, launch_failure](std::function<void()> entry) -> std::thread {
            const int call = race->begin_launch();
            try {
                if (call == 2) {
                    throw launch_failure;
                }
                return std::thread(
                    [entry = std::move(entry), race]() mutable {
                        entry();
                        race->finish_worker();
                    }
                );
            } catch (...) {
                race->cancel_launch();
                throw;
            }
        };

    std::promise<void> failure_reported;
    auto failure_done = failure_reported.get_future();
    std::atomic_bool launch_failure_reported{};
    CapturePipeline* pipeline_ptr{};
    CapturePipeline pipeline{std::make_unique<ControlledSource>(state), FrameNormalizer{},
        [](auto) { ADD_FAILURE(); },
        [&](const std::string& message) {
            if (message == "fatal receiver failure") {
                pipeline_ptr->start();
                return;
            }
            EXPECT_EQ(message, launch_failure_message);
            if (!launch_failure_reported.exchange(true)) {
                failure_reported.set_value();
            }
        },
        nullptr,
        launcher};
    pipeline_ptr = &pipeline;

    pipeline.start();
    ASSERT_EQ(failure_done.wait_for(2s), std::future_status::ready);

    // The original worker still owns the restored join handle. External stop()
    // must join it, and the failed replacement slot must not block the wait.
    pipeline.stop();
    EXPECT_TRUE(race->wait_for_workers(2s));
    EXPECT_FALSE(pipeline.stats().running);
}

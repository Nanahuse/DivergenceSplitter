#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "divergencesplitter/frame.hpp"
#include "divergencesplitter/livesplit/adapter.hpp"
#include "divergencesplitter/livesplit/bridge_client.hpp"
#include "divergencesplitter/runtime/logging.hpp"
#include "divergencesplitter/runtime/diagnostics.hpp"
#include "divergencesplitter/runtime/scenario_runtime.hpp"
#include "divergencesplitter/scenario/scenario.hpp"

namespace divergencesplitter {

struct InstanceRuntimeOptions {
    using ThreadLauncher = std::function<std::thread(std::function<void()>)>;

    std::chrono::milliseconds reaction_time{0};
    std::chrono::milliseconds idle_wait{5};
    std::shared_ptr<Logger> logger;
    std::shared_ptr<TimeProvider> time_provider;
    ThreadLauncher thread_launcher;
};

class InstanceRuntime {
public:
    InstanceRuntime(
        int index,
        Scenario scenario,
        std::unique_ptr<BridgeClient> client,
        InstanceRuntimeOptions options = {}
    );
    ~InstanceRuntime();

    InstanceRuntime(const InstanceRuntime&) = delete;
    InstanceRuntime& operator=(const InstanceRuntime&) = delete;

    void start();
    void stop();
    void publish_frame(std::shared_ptr<SharedFrameEvaluation> shared);
    void request_manual_reset();

    [[nodiscard]] int index() const noexcept { return index_; }
    [[nodiscard]] InstanceState state() const;
    [[nodiscard]] InstanceDiagnosticsSnapshot diagnostics(bool include_history = false, const HistoryPaths* paths = nullptr,
        std::chrono::seconds recent_window = {}) const;

private:
    void run();
    void restart_run();
    std::thread launch_worker(std::function<void()> entry);
    void reopen_bridge();
    void close_bridge() noexcept;
    void run_connected();
    void set_state(InstanceState state, std::string error = {});
    void apply_update(const LiveSplitUpdate& update);
    void dispatch_action(const Action& action);
    void cancel_scheduled_action(std::string reason);
    void handle_manual_reset();
    [[nodiscard]] bool take_manual_reset_request();
    [[nodiscard]] std::shared_ptr<SharedFrameEvaluation> take_frame();
    [[nodiscard]] bool wait_for_frame(std::chrono::milliseconds timeout);
    void set_runtime(std::shared_ptr<ScenarioRuntime> runtime);
    [[nodiscard]] std::shared_ptr<ScenarioRuntime> runtime() const;
    void record_action(const Action& action, std::string result);
    [[nodiscard]] bool stop_requested() const;
    void request_stop();

    int index_;
    Scenario scenario_;
    std::unique_ptr<BridgeClient> client_;
    InstanceRuntimeOptions options_;

    mutable std::mutex state_mutex_;
    InstanceState state_{InstanceState::connecting};
    std::string error_;
    std::optional<RunInfo> run_;
    std::uint64_t generation_{};
    std::uint64_t action_count_{};
    std::optional<ActionOperation> last_action_;
    std::string last_action_result_;

    mutable std::mutex runtime_mutex_;
    std::shared_ptr<ScenarioRuntime> runtime_;

    mutable std::mutex frame_mutex_;
    std::mutex lifecycle_mutex_;
    std::thread::id lifecycle_owner_{};
    std::condition_variable frame_cv_;
    std::shared_ptr<SharedFrameEvaluation> pending_frame_;
    std::uint64_t stop_generation_{};
    bool frame_intake_open_{true};
    bool manual_reset_requested_{false};
    bool restart_requested_{false};
    bool stopping_{false};
    bool stop_requested_{false};
    bool running_{false};
    bool has_run_{false};
    bool bridge_needs_reopen_{false};
    std::uint64_t last_dropped_count_{};
    struct ScheduledAction {
        Action action;
        LiveSplitSnapshot expected;
        MonotonicTime due;
    };
    std::optional<ScheduledAction> scheduled_action_;
    struct UnknownControlGuard {
        ActionOperation operation;
        LiveSplitSnapshot snapshot;
    };
    std::optional<UnknownControlGuard> unknown_guard_;

    std::thread thread_;
    std::thread::id worker_thread_id_{};
    std::unique_ptr<LiveSplitBridgeAdapter> adapter_;
};

}  // namespace divergencesplitter

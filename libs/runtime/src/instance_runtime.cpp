#include "divergencesplitter/runtime/instance_runtime.hpp"

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <thread>

namespace divergencesplitter {

std::string_view to_string(TimerPhase phase) noexcept {
    switch (phase) {
        case TimerPhase::not_running:
            return "not_running";
        case TimerPhase::running:
            return "running";
        case TimerPhase::paused:
            return "paused";
        case TimerPhase::ended:
            return "ended";
        case TimerPhase::unspecified:
            return "unspecified";
    }
    return "unspecified";
}

std::string_view to_string(UpdateKind kind) noexcept {
    switch (kind) {
        case UpdateKind::initial:
            return "initial";
        case UpdateKind::resync:
            return "resync";
        case UpdateKind::periodic:
            return "periodic";
        case UpdateKind::transition:
            return "transition";
    }
    return "periodic";
}

std::string_view to_string(InstanceState state) noexcept {
    switch (state) {
        case InstanceState::connecting:
            return "connecting";
        case InstanceState::ready:
            return "ready";
        case InstanceState::failed:
            return "failed";
        case InstanceState::stopped:
            return "stopped";
    }
    return "unknown";
}

namespace {

bool fatal_bridge_error(BridgeErrorKind kind) {
    return kind == BridgeErrorKind::protocol_error ||
           kind == BridgeErrorKind::remote_error ||
           kind == BridgeErrorKind::internal_error;
}

bool transient_bridge_error(BridgeErrorKind kind) {
    return kind == BridgeErrorKind::timeout ||
           kind == BridgeErrorKind::not_ready ||
           kind == BridgeErrorKind::connection_lost ||
           kind == BridgeErrorKind::unstable_state ||
           kind == BridgeErrorKind::control_result_unknown;
}

bool same_control_state(const LiveSplitSnapshot& left, const LiveSplitSnapshot& right) {
    return left.session_id == right.session_id && left.run_revision == right.run_revision &&
           left.phase == right.phase && left.split_index == right.split_index &&
           left.split_count == right.split_count;
}

}  // namespace

InstanceRuntime::InstanceRuntime(
    int index,
    Scenario scenario,
    std::unique_ptr<BridgeClient> client,
    InstanceRuntimeOptions options
)
    : index_(index),
      scenario_(std::move(scenario)),
      client_(std::move(client)),
      options_(options) {
    if (!client_) {
        throw std::invalid_argument("client must not be null");
    }
}

InstanceRuntime::~InstanceRuntime() {
    stop();
}

void InstanceRuntime::start() {
    std::uint64_t observed_stop_generation{};
    {
        std::scoped_lock lock{frame_mutex_};
        const auto self = std::this_thread::get_id();
        if (worker_thread_id_ == self) {
            if (!running_ && !stopping_ && !stop_requested_) {
                // A bridge callback runs on the worker. Defer the restart until
                // cleanup has published its terminal state; taking lifecycle_mutex_
                // here can deadlock with a caller joining this thread.
                restart_requested_ = true;
            }
            return;
        }
        if (lifecycle_owner_ == self) {
            // close() can run bridge callbacks on the thread that owns the
            // lifecycle. A callback must not reenter start() while this call
            // is still publishing its terminal state.
            return;
        }
        if (running_ || stopping_) {
            return;
        }
        observed_stop_generation = stop_generation_;
    }
    std::scoped_lock lifecycle{lifecycle_mutex_};
    {
        std::scoped_lock lock{frame_mutex_};
        lifecycle_owner_ = std::this_thread::get_id();
    }
    // Clear the ownership marker on every exit, including the early returns
    // below and any exception thrown by reopen().
    struct LifecycleOwnerReset {
        InstanceRuntime& self;
        ~LifecycleOwnerReset() {
            std::scoped_lock lock{self.frame_mutex_};
            self.lifecycle_owner_ = {};
        }
    };
    [[maybe_unused]] LifecycleOwnerReset lifecycle_owner_reset{*this};
    std::thread previous;
    {
        std::scoped_lock lock{frame_mutex_};
        if (running_ || stopping_ || stop_generation_ != observed_stop_generation) {
            return;
        }
        running_ = true;
        stop_requested_ = false;
        restart_requested_ = false;
        previous = std::move(thread_);
    }
    if (previous.joinable()) {
        previous.join();
    }
    {
        // A bridge callback may have requested stop() while this call waited
        // for the previous worker to finish. That stop owns the cleanup, so
        // undo the reservation instead of starting a second worker.
        std::scoped_lock lock{frame_mutex_};
        if (stop_generation_ != observed_stop_generation || stopping_ || stop_requested_) {
            running_ = false;
            frame_intake_open_ = false;
            pending_frame_.reset();
            stopping_ = false;
            return;
        }
        // Keep intake closed while the previous worker is joining so frames
        // published during a fatal cleanup cannot leak into the fresh run.
        frame_intake_open_ = true;
    }
    try {
        // A stop before the first start closes the initially open bridge
        // without setting has_run_. Only reopen a bridge that a previous
        // lifecycle actually closed; an initially connecting bridge must keep
        // its asynchronous handshake instead of being torn down here.
        bool needs_reopen = false;
        {
            std::scoped_lock lock{frame_mutex_};
            needs_reopen = bridge_needs_reopen_;
        }
        if (has_run_ || needs_reopen) {
            reopen_bridge();
        }
        has_run_ = true;
        bool canceled = false;
        {
            // reopen() runs bridge callbacks on this thread. If one published
            // a stop request, do not launch a worker for the canceled start.
            std::scoped_lock lock{frame_mutex_};
            canceled = stop_generation_ != observed_stop_generation || stopping_ || stop_requested_;
        }
        if (canceled) {
            // reopen() returned an open bridge. Roll it back so a canceled
            // start cannot leave an orphaned connection and I/O thread alive.
            close_bridge();
            // Finalize after close(): a bridge callback may have requested
            // stop() while cleanup was in progress, and those flags must not
            // survive into the next start().
            std::scoped_lock lock{frame_mutex_};
            running_ = false;
            stopping_ = false;
            frame_intake_open_ = false;
            pending_frame_.reset();
            return;
        }
        set_state(InstanceState::connecting);
        std::scoped_lock lock{frame_mutex_};
        thread_ = launch_worker([this] { run(); });
        worker_thread_id_ = thread_.get_id();
    } catch (const std::exception& error) {
        // The bridge may already have been reopened before the worker launch
        // failed. Close it before propagating so a retry starts cleanly.
        close_bridge();
        {
            std::scoped_lock lock{frame_mutex_};
            running_ = false;
            stopping_ = false;
            frame_intake_open_ = false;
            pending_frame_.reset();
        }
        set_state(InstanceState::failed, error.what());
        throw;
    } catch (...) {
        close_bridge();
        {
            std::scoped_lock lock{frame_mutex_};
            running_ = false;
            stopping_ = false;
            frame_intake_open_ = false;
            pending_frame_.reset();
        }
        set_state(InstanceState::failed, "failed to start bridge");
        throw;
    }
}

void InstanceRuntime::stop() {
    bool defer = false;
    {
        std::scoped_lock lock{frame_mutex_};
        // A bridge callback runs on the worker thread. Taking lifecycle_mutex_
        // here can deadlock with an external stop() that holds it while
        // joining this worker, and moving thread_ into a local would
        // self-join (terminating the process during unwinding). Publish the
        // stop request here and leave the handle for an external join.
        //
        // reopen() runs on the thread that holds lifecycle_mutex_, so a
        // callback that calls stop() there must also defer: reacquiring the
        // lifecycle mutex from the same thread would deadlock.
        const auto self = std::this_thread::get_id();
        defer = worker_thread_id_ == self || lifecycle_owner_ == self;
        if (defer) {
            stopping_ = true;
            ++stop_generation_;
            restart_requested_ = false;
            stop_requested_ = true;
        }
    }
    if (defer) {
        frame_cv_.notify_all();
        return;
    }

    std::scoped_lock lifecycle{lifecycle_mutex_};
    {
        std::scoped_lock lock{frame_mutex_};
        lifecycle_owner_ = std::this_thread::get_id();
    }
    // close() runs bridge callbacks on this thread. Mark ownership for the
    // same reason start() does, so callback stop()/start() calls defer instead
    // of trying to reacquire lifecycle_mutex_.
    struct LifecycleOwnerReset {
        InstanceRuntime& self;
        ~LifecycleOwnerReset() {
            std::scoped_lock lock{self.frame_mutex_};
            self.lifecycle_owner_ = {};
        }
    };
    [[maybe_unused]] LifecycleOwnerReset lifecycle_owner_reset{*this};
    std::thread previous;
    {
        std::scoped_lock lock{frame_mutex_};
        stopping_ = true;
        ++stop_generation_;
        restart_requested_ = false;
        previous = std::move(thread_);
    }
    request_stop();
    if (previous.joinable()) {
        previous.join();
    }
    // An external stop can race a canceled start that never launched a worker.
    // Close the bridge here as well so it cannot survive without an owner.
    close_bridge();
    {
        std::scoped_lock lock{frame_mutex_};
        running_ = false;
        stopping_ = false;
        frame_intake_open_ = false;
        pending_frame_.reset();
        worker_thread_id_ = {};
    }
}

void InstanceRuntime::request_stop() {
    {
        std::scoped_lock lock{frame_mutex_};
        stop_requested_ = true;
    }
    frame_cv_.notify_all();
}

bool InstanceRuntime::stop_requested() const {
    std::scoped_lock lock{frame_mutex_};
    return stop_requested_;
}

void InstanceRuntime::publish_frame(std::shared_ptr<SharedFrameEvaluation> shared) {
    {
        std::scoped_lock lock{frame_mutex_};
        if (stop_requested_ || !frame_intake_open_) {
            return;
        }
        pending_frame_ = std::move(shared);
    }
    frame_cv_.notify_all();
}

void InstanceRuntime::request_manual_reset() {
    {
        std::scoped_lock lock{frame_mutex_};
        if (stop_requested_) {
            return;
        }
        manual_reset_requested_ = true;
    }
    frame_cv_.notify_all();
}

std::shared_ptr<SharedFrameEvaluation> InstanceRuntime::take_frame() {
    std::scoped_lock lock{frame_mutex_};
    auto result = std::move(pending_frame_);
    pending_frame_.reset();
    return result;
}

bool InstanceRuntime::wait_for_frame(std::chrono::milliseconds timeout) {
    std::unique_lock lock{frame_mutex_};
    frame_cv_.wait_for(lock, timeout, [this]() {
        return pending_frame_ != nullptr || manual_reset_requested_ || stop_requested_;
    });
    return pending_frame_ != nullptr;
}

void InstanceRuntime::set_state(InstanceState state, std::string error) {
    InstanceState previous = InstanceState::connecting;
    const std::string error_text = error;
    {
        std::scoped_lock lock{state_mutex_};
        previous = state_;
        state_ = state;
        error_ = std::move(error);
    }
    if (options_.logger && previous != state) {
        std::string message = "instance[" + std::to_string(index_) + "] " +
                              std::string{to_string(state)};
        if (!error_text.empty()) {
            message += ": " + error_text;
        }
        options_.logger->log(
            state == InstanceState::failed ? LogLevel::error : LogLevel::info,
            "instance.state",
            message
        );
    }
}

InstanceState InstanceRuntime::state() const {
    std::scoped_lock lock{state_mutex_};
    return state_;
}

void InstanceRuntime::set_runtime(std::shared_ptr<ScenarioRuntime> runtime) {
    std::scoped_lock lock{runtime_mutex_};
    runtime_ = std::move(runtime);
}

std::shared_ptr<ScenarioRuntime> InstanceRuntime::runtime() const {
    std::scoped_lock lock{runtime_mutex_};
    return runtime_;
}

InstanceDiagnosticsSnapshot InstanceRuntime::diagnostics(bool include_history, const HistoryPaths* paths,
    std::chrono::seconds recent_window) const {
    InstanceDiagnosticsSnapshot result;
    std::shared_ptr<ScenarioRuntime> current_runtime;
    {
        std::scoped_lock lock{state_mutex_, runtime_mutex_};
        current_runtime = runtime_;
        result.index = index_;
        result.state = state_;
        result.error = error_;
        result.run = run_;
        result.generation = generation_;
        result.action_count = action_count_;
        result.last_action = last_action_;
        result.last_action_result = last_action_result_;
    }
    {
        std::scoped_lock lock{frame_mutex_};
        result.running = running_;
        result.stopping = stopping_;
    }
    if (current_runtime) {
        result.scenario = current_runtime->diagnostics(include_history, paths, recent_window);
    }
    return result;
}

void InstanceRuntime::run() {
    std::optional<std::string> fatal_error;
    try {
        while (!stop_requested()) {
            if (!client_->is_ready()) {
                try {
                    client_->wait_until_ready(std::chrono::milliseconds{100});
                } catch (const BridgeError& error) {
                    if (fatal_bridge_error(error.kind())) {
                        fatal_error = error.what();
                        break;
                    }
                    if (error.kind() == BridgeErrorKind::closed) {
                        break;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds{50});
                    continue;
                }
                if (!client_->is_ready()) {
                    continue;
                }
            }

            try {
                adapter_ = std::make_unique<LiveSplitBridgeAdapter>(*client_);
                auto initial = adapter_->attach();
                auto scenario_runtime = std::make_shared<ScenarioRuntime>(scenario_, options_.time_provider);
                scenario_runtime->apply_update(initial);
                {
                    std::scoped_lock lock{state_mutex_, runtime_mutex_};
                    runtime_ = scenario_runtime;
                    run_ = initial.run_info;
                    error_.clear();
                    ++generation_;
                }
                last_dropped_count_ = client_->dropped_event_count();
                scheduled_action_.reset();
                {
                    std::scoped_lock lock{frame_mutex_};
                    manual_reset_requested_ = false;
                }
                if (options_.logger) {
                    options_.logger->log(LogLevel::info, "instance.ready", "instance[" + std::to_string(index_) + "]");
                }
                set_state(InstanceState::ready);
                run_connected();
            } catch (const BridgeError& error) {
                set_runtime(nullptr);
                adapter_.reset();
                if (fatal_bridge_error(error.kind())) {
                    fatal_error = error.what();
                    break;
                }
                if (error.kind() == BridgeErrorKind::closed) {
                    break;
                }
                if (transient_bridge_error(error.kind())) {
                    set_state(InstanceState::connecting, error.what());
                } else {
                    fatal_error = error.what();
                    break;
                }
            } catch (const std::exception& error) {
                set_runtime(nullptr);
                adapter_.reset();
                fatal_error = error.what();
                break;
            }

            if (!stop_requested()) {
                std::this_thread::sleep_for(std::chrono::milliseconds{50});
            }
        }
    } catch (const std::exception& error) {
        fatal_error = error.what();
    }

    {
        std::scoped_lock lock{frame_mutex_};
        running_ = false;
        frame_intake_open_ = false;
        pending_frame_.reset();
    }

    scheduled_action_.reset();
    set_runtime(nullptr);
    adapter_.reset();
    {
        std::scoped_lock lock{state_mutex_};
        run_.reset();
    }
    close_bridge();
    const auto decide_restart = [this]() {
        std::scoped_lock lock{frame_mutex_};
        const auto self = std::this_thread::get_id();
        const bool owns_worker_handle = thread_.joinable() && thread_.get_id() == self;
        const bool restart =
            restart_requested_ && !stopping_ && !stop_requested_ && owns_worker_handle;
        if (!restart) {
            restart_requested_ = false;
            if (worker_thread_id_ == self) {
                worker_thread_id_ = {};
                // A worker-side stop returns without joining and leaves the
                // handle in thread_ for an external join. Clear stopping_
                // before publishing the terminal state so an immediate restart
                // can reserve a new run. If an external stop moved the handle,
                // that stop still owns shutdown and clears stopping_ only
                // after its final close, so a concurrent start() cannot reopen
                // the bridge underneath it.
                if (owns_worker_handle) {
                    stopping_ = false;
                }
            }
        }
        return restart;
    };

    bool launch_restart = decide_restart();
    if (fatal_error.has_value()) {
        set_state(InstanceState::failed, *fatal_error);
    } else {
        set_state(InstanceState::stopped);
    }
    if (!launch_restart) {
        return;
    }

    std::thread replaced;
    bool launched_restart = false;
    std::string restart_launch_error;
    {
        std::scoped_lock lock{frame_mutex_};
        // A callback invoked during the terminal state transition may have
        // requested stop; revalidate before replacing this worker.
        const auto self = std::this_thread::get_id();
        const bool owns_worker_handle = thread_.joinable() && thread_.get_id() == self;
        if (!(restart_requested_ && !stopping_ && !stop_requested_ &&
              owns_worker_handle)) {
            restart_requested_ = false;
            if (worker_thread_id_ == self) {
                worker_thread_id_ = {};
                if (owns_worker_handle) {
                    stopping_ = false;
                }
            }
            launch_restart = false;
        } else {
            restart_requested_ = false;
            running_ = true;
            stop_requested_ = false;
            frame_intake_open_ = true;
            replaced = std::move(thread_);
            try {
                thread_ = launch_worker([this] { restart_run(); });
                worker_thread_id_ = thread_.get_id();
                launched_restart = true;
            } catch (const std::exception& error) {
                // Keep this worker's handle joinable so a concurrent stop() or
                // destructor waits for the failure publication below.
                thread_ = std::move(replaced);
                running_ = false;
                frame_intake_open_ = false;
                pending_frame_.reset();
                restart_launch_error = error.what();
            } catch (...) {
                thread_ = std::move(replaced);
                running_ = false;
                frame_intake_open_ = false;
                pending_frame_.reset();
                restart_launch_error = "failed to restart bridge";
            }
        }
    }
    if (!launch_restart) {
        return;
    }
    if (launched_restart && replaced.joinable()) {
        replaced.detach();
    }
    if (!restart_launch_error.empty()) {
        set_state(InstanceState::failed, restart_launch_error);
    }
}

std::thread InstanceRuntime::launch_worker(std::function<void()> entry) {
    if (options_.thread_launcher) {
        return options_.thread_launcher(std::move(entry));
    }
    return std::thread(std::move(entry));
}

void InstanceRuntime::reopen_bridge() {
    client_->reopen();
    std::scoped_lock lock{frame_mutex_};
    bridge_needs_reopen_ = false;
}

void InstanceRuntime::close_bridge() noexcept {
    {
        std::scoped_lock lock{frame_mutex_};
        bridge_needs_reopen_ = true;
    }
    client_->close();
}

void InstanceRuntime::restart_run() {
    try {
        reopen_bridge();
        set_state(InstanceState::connecting);
        run();
    } catch (const std::exception& error) {
        {
            std::scoped_lock lock{frame_mutex_};
            running_ = false;
            frame_intake_open_ = false;
            pending_frame_.reset();
            if (worker_thread_id_ == std::this_thread::get_id()) {
                // An external stop may already have moved this worker's join
                // handle and still own the final close. Only release the stop
                // state when this worker still owns the handle; otherwise a
                // start() could reopen the bridge underneath that shutdown.
                const bool owns_worker_handle =
                    thread_.joinable() && thread_.get_id() == std::this_thread::get_id();
                worker_thread_id_ = {};
                if (owns_worker_handle) {
                    stopping_ = false;
                }
            }
        }
        set_state(InstanceState::failed, error.what());
    } catch (...) {
        {
            std::scoped_lock lock{frame_mutex_};
            running_ = false;
            frame_intake_open_ = false;
            pending_frame_.reset();
            if (worker_thread_id_ == std::this_thread::get_id()) {
                const bool owns_worker_handle =
                    thread_.joinable() && thread_.get_id() == std::this_thread::get_id();
                worker_thread_id_ = {};
                if (owns_worker_handle) {
                    stopping_ = false;
                }
            }
        }
        set_state(InstanceState::failed, "failed to restart bridge");
    }
}

void InstanceRuntime::run_connected() {
    auto scenario_runtime = runtime();
    if (!scenario_runtime) {
        return;
    }

    while (!stop_requested() && client_->is_ready()) {
        // Process queued state before controls; unrelated events leave the
        // reaction wait intact. Bound each batch so Stop/Reset stay responsive.
        bool events_drained = false;
        for (int count = 0; count < 64 && !stop_requested(); ++count) {
            const auto event = client_->next_event(std::chrono::milliseconds{0});
            if (!event.has_value()) {
                events_drained = true;
                break;
            }
            if (auto update = adapter_->apply_event(*event); update.has_value()) {
                apply_update(*update);
            }
        }
        if (!events_drained) {
            if (take_manual_reset_request()) {
                handle_manual_reset();
            }
            // Do not Query or send a normal control ahead of queued Events.
            continue;
        }

        const auto dropped = client_->dropped_event_count();
        if (dropped > last_dropped_count_) {
            last_dropped_count_ = dropped;
            auto update = adapter_->synchronize(BridgeEventKind::run_changed);
            apply_update(update);
        }

        const auto deadline = scenario_runtime->state_wait_deadline();
        if (deadline.has_value() && monotonic_now() >= *deadline) {
            // Query only on an expired confirmation wait, including when no
            // frames arrive. A missing event must not cause a duplicate control.
            apply_update(adapter_->synchronize(BridgeEventKind::other));
            scenario_runtime->state_wait_timed_out(monotonic_now());
        }

        if (scheduled_action_.has_value()) {
            const auto current = scenario_runtime->current_snapshot();
            if (!scenario_runtime->action_pending(scheduled_action_->action) ||
                !current.has_value() || !same_control_state(*current, scheduled_action_->expected)) {
                cancel_scheduled_action("cancelled (state changed)");
            }
        }

        if (take_manual_reset_request()) {
            handle_manual_reset();
        }

        if (stop_requested() || !client_->is_ready()) {
            break;
        }
        auto shared = take_frame();
        if (shared) {
            FrameContext context{std::move(shared)};
            auto action = scenario_runtime->evaluate(context);
            if (action.has_value()) {
                const bool reset_interrupts_reaction = action->operation == ActionOperation::reset &&
                    scheduled_action_.has_value() &&
                    scheduled_action_->action.operation != ActionOperation::reset;
                if (scheduled_action_.has_value()) {
                    cancel_scheduled_action("cancelled (reset priority)");
                }
                scheduled_action_ = ScheduledAction{
                    *action, *scenario_runtime->current_snapshot(),
                    reset_interrupts_reaction ? monotonic_now()
                                              : context.frame().captured_at + options_.reaction_time,
                };
                // Revisit Events and manual Reset before sending a newly
                // decided action, even when evaluation used the entire delay.
                continue;
            }
        }
        if (take_manual_reset_request()) {
            handle_manual_reset();
        }
        if (scheduled_action_.has_value() && monotonic_now() >= scheduled_action_->due) {
            const auto action = scheduled_action_->action;
            scheduled_action_.reset();
            dispatch_action(action);
        }
        (void)wait_for_frame(options_.idle_wait);
    }

    cancel_scheduled_action("cancelled (stop or disconnect)");
    if (!stop_requested() && !client_->is_ready()) {
        set_runtime(nullptr);
        adapter_.reset();
        set_state(InstanceState::connecting, "connection lost");
    }
}

void InstanceRuntime::apply_update(const LiveSplitUpdate& update) {
    auto current_runtime = runtime();
    if (current_runtime) {
        current_runtime->apply_update(update);
    }
    if (update.run_info.has_value()) {
        std::scoped_lock lock{state_mutex_};
        if (!run_.has_value() || !(*run_ == *update.run_info)) {
            run_ = *update.run_info;
        }
    }
}

void InstanceRuntime::cancel_scheduled_action(std::string reason) {
    if (!scheduled_action_.has_value()) {
        return;
    }
    const auto action = scheduled_action_->action;
    scheduled_action_.reset();
    if (auto current_runtime = runtime()) {
        current_runtime->action_not_dispatched(action);
    }
    record_action(action, std::move(reason));
}

void InstanceRuntime::dispatch_action(const Action& action) {
    auto current_runtime = runtime();
    if (!current_runtime) {
        return;
    }
    const auto expected = current_runtime->current_snapshot();
    if (!expected.has_value() || !current_runtime->action_pending(action)) {
        return;
    }

    if (stop_requested() || !client_->is_ready()) {
        current_runtime->action_not_dispatched(action);
        record_action(action, "cancelled (stop or disconnect)");
        return;
    }
    if (unknown_guard_.has_value()) {
        if (unknown_guard_->operation != action.operation ||
            !same_control_state(unknown_guard_->snapshot, *expected)) {
            unknown_guard_.reset();
        } else {
            current_runtime->action_not_dispatched(action);
            record_action(action, "suppressed (unknown control outcome)");
            return;
        }
    }

    const auto result = client_->execute(action.operation);
    switch (result.status) {
        case BridgeControlStatus::ok: {
            current_runtime->action_accepted(action, monotonic_now());
            record_action(action, "ok");
            return;
        }
        case BridgeControlStatus::unknown:
            record_action(action, "unknown");
            unknown_guard_ = UnknownControlGuard{action.operation, *expected};
            throw BridgeError(
                BridgeErrorKind::control_result_unknown,
                result.message.empty() ? "control result unknown" : result.message
            );
        case BridgeControlStatus::connection_lost:
            current_runtime->action_not_dispatched(action);
            record_action(action, "connection lost");
            throw BridgeError(
                BridgeErrorKind::connection_lost,
                result.message.empty() ? "connection lost" : result.message
            );
        case BridgeControlStatus::error:
            if (action.operation != ActionOperation::reset) {
                current_runtime->action_not_dispatched(action);
            }
            record_action(action, result.message.empty() ? "error" : result.message);
            if (action.operation == ActionOperation::reset) {
                // A rejected Reset can race a completed Split or an external
                // timer change. Query before releasing either confirmation wait.
                // Query failure follows the normal reconnect path without
                // evaluating another frame against an unconfirmed snapshot.
                const auto update = adapter_->synchronize(BridgeEventKind::other);
                current_runtime->settle_rejected_reset(update);
                apply_update(update);
            }
            return;
    }
}

void InstanceRuntime::handle_manual_reset() {
    auto current_runtime = runtime();
    if (!current_runtime) {
        return;
    }
    // An explicit Reset also cancels an automatic Reset's reaction wait.
    cancel_scheduled_action("cancelled (manual reset)");
    if (auto action = current_runtime->request_reset()) {
        dispatch_action(*action);
    }
}

bool InstanceRuntime::take_manual_reset_request() {
    std::scoped_lock lock{frame_mutex_};
    const bool requested = manual_reset_requested_;
    manual_reset_requested_ = false;
    return requested;
}

void InstanceRuntime::record_action(const Action& action, std::string result) {
    {
        std::scoped_lock lock{state_mutex_};
        last_action_ = action.operation;
        last_action_result_ = result;
        ++action_count_;
    }
    if (options_.logger) {
        options_.logger->log(
            LogLevel::info,
            "instance.action",
            "instance[" + std::to_string(index_) + "] " +
                std::string{to_string(action.operation)} + " -> " + result
        );
    }
}

}  // namespace divergencesplitter

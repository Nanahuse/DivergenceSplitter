#include <gtest/gtest.h>

#include <chrono>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>

#include "divergencesplitter/condition/conditions.hpp"
#include "divergencesplitter/detector/detectors.hpp"
#include "divergencesplitter/livesplit/adapter.hpp"
#include "divergencesplitter/runtime/instance_runtime.hpp"
#include "test_support.hpp"

using namespace divergencesplitter;
using namespace std::chrono_literals;

namespace {

ConditionPtr visible() {
    return std::make_shared<DetectedCondition>(
        std::make_shared<MeanBrightnessDetector>(),
        0.5
    );
}

std::shared_ptr<SharedFrameEvaluation> frame_with_gray(int gray) {
    const auto now = monotonic_now();
    return std::make_shared<SharedFrameEvaluation>(
        SharedFrameEvaluation{
            Frame{test::solid(4, 4, gray), now},
            now,
            {},
        }
    );
}

std::shared_ptr<SharedFrameEvaluation> white_frame() {
    return frame_with_gray(255);
}

void pump(
    InstanceRuntime& runtime,
    const std::function<bool()>& done,
    std::chrono::milliseconds timeout = 3s
) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (done()) {
            return;
        }
        runtime.publish_frame(white_frame());
        std::this_thread::sleep_for(5ms);
    }
}

Scenario split_scenario(bool automatic_reset = false) {
    Scenario scenario;
    scenario.start_condition = std::make_shared<NotCondition>(visible());
    if (automatic_reset) {
        scenario.reset_condition = std::make_shared<NotCondition>(visible());
    }
    scenario.splits.push_back(std::vector<ScenarioRulePtr>{
        std::make_shared<Rule>(visible(), Action{ActionOperation::split}),
    });
    scenario.splits.push_back(std::nullopt);
    return scenario;
}

bool pending(const InstanceRuntime& runtime, ActionOperation operation) {
    const auto diagnostics = runtime.diagnostics();
    return diagnostics.scenario.has_value() &&
           (diagnostics.scenario->pending_action == operation ||
            diagnostics.scenario->reset_pending == operation);
}

BridgeEvent timer_event(TimerPhase phase, int index) {
    BridgeEvent event;
    event.session_id = 1;
    event.kind = phase == TimerPhase::not_running ? BridgeEventKind::reset : BridgeEventKind::timer;
    event.phase = phase;
    event.split_index = index;
    return event;
}

struct ControlledThreadLauncher {
    struct State {
        std::atomic_int calls{};
        std::atomic_int fail_on_call{0};
        std::atomic_bool failed{};
    };

    std::shared_ptr<State> state{std::make_shared<State>()};
    std::atomic_int& calls = state->calls;
    std::atomic_int& fail_on_call = state->fail_on_call;
    std::atomic_bool& failed = state->failed;

    std::function<std::thread(std::function<void()>)> launcher() {
        auto shared = state;
        return [shared](std::function<void()> entry) -> std::thread {
            const int call = shared->calls.fetch_add(1) + 1;
            if (call == shared->fail_on_call.load()) {
                shared->failed = true;
                throw std::runtime_error("thread launch failure");
            }
            return std::thread(std::move(entry));
        };
    }
};

// A timed-out worker is detached and may outlive the test body, so the
// callable must own every fixture it can still reach. Capture shared state by
// value instead of referencing stack locals from the test.
template <typename Callable>
bool run_bounded(std::thread& worker, Callable callable, std::chrono::milliseconds timeout = 2s) {
    auto completed = std::make_shared<std::atomic_bool>(false);
    worker = std::thread([completed, callable = std::move(callable)]() mutable {
        try {
            callable();
        } catch (...) {
        }
        completed->store(true);
    });
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (completed->load()) {
            return true;
        }
        std::this_thread::sleep_for(5ms);
    }
    return completed->load();
}

}  // namespace

TEST(InstanceRuntime, ExecutesStartWhenNotRunning) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::not_running, -1, 2)
    );
    auto* bridge = fake.get();
    bridge->on_execute = [bridge](ActionOperation operation) {
        if (operation == ActionOperation::start) {
            bridge->set_snapshot(test::make_snapshot(TimerPhase::running, 0, 2));
        }
        return BridgeControlResult{BridgeControlStatus::ok, {}};
    };

    Scenario scenario;
    scenario.start_condition = visible();
    InstanceRuntime runtime{0, std::move(scenario), std::move(fake)};
    runtime.start();

    pump(runtime, [&]() { return !bridge->actions().empty(); });
    ASSERT_EQ(bridge->actions().size(), 1U);
    EXPECT_EQ(bridge->actions().front(), ActionOperation::start);
    const auto diagnostics = runtime.diagnostics();
    EXPECT_EQ(diagnostics.state, InstanceState::ready);
    ASSERT_TRUE(diagnostics.last_action.has_value());
    EXPECT_EQ(*diagnostics.last_action, ActionOperation::start);

    runtime.stop();
    EXPECT_EQ(runtime.state(), InstanceState::stopped);
}

TEST(InstanceRuntime, LatestPublishedFrameWins) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::not_running, -1, 2)
    );
    auto* bridge = fake.get();
    bridge->on_execute = [bridge](ActionOperation operation) {
        if (operation == ActionOperation::start) {
            bridge->set_snapshot(test::make_snapshot(TimerPhase::running, 0, 2));
        }
        return BridgeControlResult{BridgeControlStatus::ok, {}};
    };

    Scenario scenario;
    scenario.start_condition = visible();
    InstanceRuntime runtime{0, std::move(scenario), std::move(fake)};
    runtime.publish_frame(frame_with_gray(0));
    runtime.publish_frame(frame_with_gray(255));
    runtime.start();

    pump(runtime, [&]() { return !bridge->actions().empty(); });
    ASSERT_EQ(bridge->actions().size(), 1U);
    EXPECT_EQ(bridge->actions().front(), ActionOperation::start);
    runtime.stop();
}

TEST(InstanceRuntime, ExecutesSplitForCurrentIndex) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::running, 0, 2)
    );
    auto* bridge = fake.get();
    bridge->on_execute = [bridge](ActionOperation operation) {
        if (operation == ActionOperation::split) {
            bridge->set_snapshot(test::make_snapshot(TimerPhase::running, 1, 2));
        }
        return BridgeControlResult{BridgeControlStatus::ok, {}};
    };

    Scenario scenario;
    scenario.start_condition = visible();
    scenario.splits.push_back(
        std::vector<ScenarioRulePtr>{std::make_shared<Rule>(
            visible(),
            Action{ActionOperation::split}
        )}
    );
    scenario.splits.push_back(std::nullopt);
    InstanceRuntime runtime{0, std::move(scenario), std::move(fake)};
    runtime.start();

    pump(runtime, [&]() { return !bridge->actions().empty(); });
    ASSERT_EQ(bridge->actions().size(), 1U);
    EXPECT_EQ(bridge->actions().front(), ActionOperation::split);

    runtime.stop();
}

TEST(InstanceRuntime, ManualResetSendsAResetWithoutAnInputFrame) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::running, 0, 2)
    );
    auto* bridge = fake.get();
    bridge->on_execute = [bridge](ActionOperation operation) {
        if (operation == ActionOperation::reset) {
            bridge->set_snapshot(test::make_snapshot(TimerPhase::not_running, -1, 2));
        }
        return BridgeControlResult{BridgeControlStatus::ok, {}};
    };

    Scenario scenario;
    scenario.start_condition = std::make_shared<NotCondition>(visible());
    InstanceRuntime runtime{0, std::move(scenario), std::move(fake)};
    runtime.start();
    ASSERT_TRUE(test::wait_until([&]() {
        return runtime.diagnostics().state == InstanceState::ready;
    }));
    runtime.request_manual_reset();

    ASSERT_TRUE(test::wait_until([&]() { return !bridge->actions().empty(); }));
    ASSERT_EQ(bridge->actions().size(), 1U);
    EXPECT_EQ(bridge->actions().front(), ActionOperation::reset);

    runtime.stop();
}

TEST(InstanceRuntime, UnknownControlIsNotAutomaticallyResent) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::not_running, -1, 2)
    );
    auto* bridge = fake.get();
    bridge->on_execute = [](ActionOperation) {
        return BridgeControlResult{BridgeControlStatus::unknown, "unknown"};
    };

    Scenario scenario;
    scenario.start_condition = visible();
    InstanceRuntime runtime{0, std::move(scenario), std::move(fake)};
    runtime.start();

    pump(runtime, [&]() { return !bridge->actions().empty(); });
    ASSERT_EQ(bridge->actions().size(), 1U);
    pump(runtime, []() { return false; }, 300ms);
    EXPECT_EQ(bridge->actions().size(), 1U);

    runtime.stop();
}

TEST(Adapter, TimerEventUpdatesStateWithoutQuery) {
    test::FakeBridgeClient client{test::make_snapshot(TimerPhase::running, 0, 2)};
    LiveSplitBridgeAdapter adapter{client};
    (void)adapter.attach();
    EXPECT_EQ(client.sync_count(), 1U);

    BridgeEvent event;
    event.kind = BridgeEventKind::timer;
    event.session_id = 1;
    event.phase = TimerPhase::paused;
    event.split_index = 2;
    const auto update = adapter.apply_event(event);
    ASSERT_TRUE(update.has_value());
    EXPECT_EQ(update->snapshot.phase, TimerPhase::paused);
    EXPECT_EQ(update->snapshot.split_index, 2);
    EXPECT_EQ(client.sync_count(), 1U);
}

TEST(Adapter, ContextEventDoesNotQuery) {
    test::FakeBridgeClient client{test::make_snapshot(TimerPhase::running, 0, 2)};
    LiveSplitBridgeAdapter adapter{client};
    (void)adapter.attach();
    BridgeEvent event;
    event.kind = BridgeEventKind::context_changed;
    event.session_id = 1;
    EXPECT_FALSE(adapter.apply_event(event).has_value());
    EXPECT_EQ(client.sync_count(), 1U);
}

TEST(InstanceRuntime, TimerEventUpdatesThePausedStateWhenSnapshotQueriesAreUnavailable) {
    std::atomic_bool snapshot_available{true};
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::running, 0, 2)
    );
    auto* bridge = fake.get();
    bridge->on_synchronize = [&] {
        if (!snapshot_available) {
            throw BridgeError{BridgeErrorKind::timeout, "snapshot query unavailable"};
        }
        return bridge->snapshot();
    };

    Scenario scenario;
    scenario.start_condition = visible();
    InstanceRuntime runtime{0, std::move(scenario), std::move(fake)};
    runtime.start();
    ASSERT_TRUE(test::wait_until([&]() {
        return runtime.diagnostics().state == InstanceState::ready;
    }));
    snapshot_available = false;
    BridgeEvent event;
    event.kind = BridgeEventKind::timer;
    event.session_id = 1;
    event.phase = TimerPhase::paused;
    event.split_index = 1;
    bridge->push_event(event);
    ASSERT_TRUE(test::wait_until([&]() {
        const auto diagnostics = runtime.diagnostics();
        return diagnostics.scenario.has_value() &&
               diagnostics.scenario->snapshot.has_value() &&
               diagnostics.scenario->snapshot->phase == TimerPhase::paused &&
               diagnostics.scenario->snapshot->split_index == 1;
    }));
    runtime.stop();
}

TEST(InstanceRuntime, ReconnectsAfterConnectionLoss) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::running, 0, 2)
    );
    auto* bridge = fake.get();

    Scenario scenario;
    scenario.start_condition = visible();
    InstanceRuntime runtime{0, std::move(scenario), std::move(fake)};
    runtime.start();
    ASSERT_TRUE(test::wait_until([&]() { return runtime.diagnostics().state == InstanceState::ready; }));

    const auto before = runtime.diagnostics(true);
    ASSERT_TRUE(before.scenario && before.scenario->history);
    bridge->set_ready(false);
    runtime.publish_frame(white_frame());
    ASSERT_TRUE(test::wait_until([&]() {
        return runtime.diagnostics().state == InstanceState::connecting;
    }));

    bridge->set_snapshot(test::make_snapshot(TimerPhase::running, 1, 2, 2));
    bridge->set_ready(true);
    ASSERT_TRUE(test::wait_until([&]() {
        return runtime.diagnostics().state == InstanceState::ready;
    }));

    const auto after = runtime.diagnostics(true);
    ASSERT_TRUE(after.scenario && after.scenario->history);
    EXPECT_GT(after.generation, before.generation);
    EXPECT_NE(after.scenario->history->identity, before.scenario->history->identity);
    runtime.stop();
}

TEST(InstanceRuntime, HistoryUsesTheInjectedSessionClock) {
    auto clock = std::make_shared<test::ManualTimeProvider>();
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::not_running, -1, 2));
    Scenario scenario;
    scenario.start_condition = std::make_shared<DetectedCondition>(
        std::make_shared<MeanBrightnessDetector>(), 2.0);
    InstanceRuntimeOptions options;
    options.time_provider = clock;
    InstanceRuntime runtime{0, std::move(scenario), std::move(fake), options};
    runtime.start();
    ASSERT_TRUE(test::wait_until([&] { return runtime.state() == InstanceState::ready; }));
    runtime.publish_frame(std::make_shared<SharedFrameEvaluation>(
        SharedFrameEvaluation{Frame{test::solid(2, 2, 0), clock->now()}, clock->now(), {}}));
    ASSERT_TRUE(test::wait_until([&] {
        const auto data = runtime.diagnostics();
        return data.scenario && data.scenario->evaluation_count == 1;
    }));
    const auto data = runtime.diagnostics(true);
    ASSERT_TRUE(data.scenario && data.scenario->history);
    const auto& history = *data.scenario->history;
    ASSERT_FALSE(history.conditions.empty());
    ASSERT_FALSE(history.conditions.front().samples.empty());
    EXPECT_EQ(history.sampled_at, clock->now());
    EXPECT_EQ(history.conditions.front().samples.back().value, 0.0);
    HistoryPaths none;
    const auto filtered = runtime.diagnostics(true, &none);
    ASSERT_TRUE(filtered.scenario && filtered.scenario->history);
    EXPECT_TRUE(filtered.scenario->history->conditions.empty());
    EXPECT_EQ(filtered.scenario->history->identity, history.identity);
    runtime.stop();
}

TEST(InstanceRuntime, UnrelatedEventsDoNotCancelReactionWait) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::running, 0, 2)
    );
    auto* bridge = fake.get();
    InstanceRuntime runtime{0, split_scenario(), std::move(fake), {300ms}};
    runtime.start();
    runtime.publish_frame(white_frame());
    ASSERT_TRUE(test::wait_until([&]() { return pending(runtime, ActionOperation::split); }));
    ASSERT_TRUE(bridge->actions().empty());
    BridgeEvent event;
    event.session_id = 1;
    event.kind = BridgeEventKind::context_changed;
    bridge->push_event(event);
    event.kind = BridgeEventKind::other;
    bridge->push_event(event);

    ASSERT_TRUE(test::wait_until([&]() { return runtime.diagnostics().action_count == 1; }));
    EXPECT_EQ(bridge->actions(), std::vector{ActionOperation::split});
    EXPECT_EQ(bridge->sync_count(), 2U);  // Attach and the "other" event only.
    runtime.stop();
}

TEST(InstanceRuntime, ManualResetCancelsUnsentSplitWithoutAnotherFrame) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::running, 0, 2)
    );
    auto* bridge = fake.get();
    InstanceRuntime runtime{0, split_scenario(), std::move(fake), {500ms}};
    runtime.start();
    runtime.publish_frame(white_frame());
    ASSERT_TRUE(test::wait_until([&]() { return pending(runtime, ActionOperation::split); }));
    ASSERT_TRUE(bridge->actions().empty());
    runtime.request_manual_reset();
    ASSERT_TRUE(test::wait_until([&]() { return pending(runtime, ActionOperation::reset); }));
    // A repeated request must not send another Reset while confirmation is pending.
    runtime.request_manual_reset();
    bridge->push_event(timer_event(TimerPhase::not_running, -1));
    ASSERT_TRUE(test::wait_until([&]() { return !pending(runtime, ActionOperation::reset); }));
    runtime.stop();
    EXPECT_EQ(bridge->actions(), std::vector{ActionOperation::reset});
}

TEST(InstanceRuntime, RestartsAfterFatalBridgeError) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::not_running, -1, 2)
    );
    auto* bridge = fake.get();
    std::atomic_int synchronize_count{};
    bridge->on_synchronize = [bridge, &synchronize_count] {
        if (synchronize_count.fetch_add(1) == 0) {
            throw BridgeError{BridgeErrorKind::protocol_error, "fatal protocol failure"};
        }
        return bridge->snapshot();
    };

    Scenario scenario;
    scenario.start_condition = visible();
    InstanceRuntime runtime{0, std::move(scenario), std::move(fake)};
    runtime.start();
    ASSERT_TRUE(test::wait_until([&]() {
        return runtime.state() == InstanceState::failed;
    }));
    EXPECT_EQ(runtime.diagnostics().error, "fatal protocol failure");

    runtime.start();
    ASSERT_TRUE(test::wait_until([&]() {
        return runtime.state() == InstanceState::ready;
    }));
    EXPECT_EQ(synchronize_count.load(), 2);
    EXPECT_EQ(runtime.diagnostics().generation, 1U);
    EXPECT_EQ(bridge->reopen_count(), 1U);

    runtime.stop();
    EXPECT_EQ(runtime.state(), InstanceState::stopped);
}

TEST(InstanceRuntime, StartFromBridgeCallbackDuringStopDoesNotBlock) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::not_running, -1, 2)
    );
    auto* bridge = fake.get();
    auto gate = std::make_shared<test::CallbackGate>();
    auto start_returned = std::make_shared<std::atomic_bool>(false);
    auto runtime = std::make_shared<InstanceRuntime>(0, split_scenario(), std::move(fake));
    bridge->on_synchronize = [bridge, gate, start_returned,
                              weak = std::weak_ptr<InstanceRuntime>{runtime}]() {
        gate->enter_and_wait();
        if (auto current = weak.lock()) {
            current->start();
        }
        start_returned->store(true);
        return bridge->snapshot();
    };

    // Keep ownership on this thread and join the blocked worker on every exit,
    // including an assertion that returns before the stopper is created.
    [[maybe_unused]] test::StopOnExit cleanup{runtime, gate};
    runtime->start();
    ASSERT_TRUE(gate->wait_entered(2s));

    auto stop_completed = std::make_shared<std::atomic_bool>(false);
    std::thread stopper{[runtime, stop_completed] {
        runtime->stop();
        stop_completed->store(true);
    }};

    const bool stopping_observed = test::observe_before_gate_release(*gate, [runtime]() {
        return runtime->diagnostics().stopping;
    });
    if (!stopping_observed) {
        cleanup.disarm();
        stopper.detach();
        FAIL() << "stop() did not publish its request while the bridge callback was blocked";
    }
    if (!test::wait_until([&] { return stop_completed->load(); }, 2s)) {
        cleanup.disarm();
        stopper.detach();
        FAIL() << "stop() deadlocked while the bridge callback restarted the runtime";
    }
    stopper.join();

    EXPECT_TRUE(start_returned->load());
    EXPECT_EQ(runtime->state(), InstanceState::stopped);
}

TEST(InstanceRuntime, EarlyExitWhileCallbackBlockedJoinsWorker) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::not_running, -1, 2)
    );
    auto* bridge = fake.get();
    auto gate = std::make_shared<test::CallbackGate>();
    auto start_returned = std::make_shared<std::atomic_bool>(false);
    auto runtime = std::make_shared<InstanceRuntime>(0, split_scenario(), std::move(fake));
    bridge->on_synchronize = [bridge, gate, start_returned,
                              weak = std::weak_ptr<InstanceRuntime>{runtime}]() {
        gate->enter_and_wait();
        if (auto current = weak.lock()) {
            current->start();
        }
        start_returned->store(true);
        return bridge->snapshot();
    };

    bool callback_blocked = false;
    {
        [[maybe_unused]] test::StopOnExit cleanup{runtime, gate};
        runtime->start();
        callback_blocked = gate->wait_entered(2s);
        // Return from the guarded scope before creating a stopper, matching an
        // early assertion failure while the callback still owns a weak_ptr.
    }

    EXPECT_TRUE(callback_blocked);
    EXPECT_TRUE(start_returned->load());
    EXPECT_EQ(runtime->state(), InstanceState::stopped);
}

TEST(InstanceRuntime, StopFromBridgeCallbackStopsWithoutJoiningWorker) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::not_running, -1, 2)
    );
    auto* bridge = fake.get();
    std::atomic_bool stop_called{};
    InstanceRuntime* runtime_ptr{};
    bridge->on_synchronize = [&] {
        if (!stop_called.exchange(true)) {
            runtime_ptr->stop();
        }
        return bridge->snapshot();
    };

    InstanceRuntime runtime{0, split_scenario(), std::move(fake)};
    runtime_ptr = &runtime;
    runtime.start();

    ASSERT_TRUE(test::wait_until([&]() {
        return runtime.state() == InstanceState::stopped;
    }));

    // The callback must leave the join handle in place for an external stop.
    runtime.stop();
    EXPECT_EQ(runtime.state(), InstanceState::stopped);
}

TEST(InstanceRuntime, StopFromBridgeCallbackDuringExternalStopDoesNotBlock) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::not_running, -1, 2)
    );
    auto* bridge = fake.get();
    auto gate = std::make_shared<test::CallbackGate>();
    auto callback_stop_returned = std::make_shared<std::atomic_bool>(false);
    const auto snapshot = test::make_snapshot(TimerPhase::not_running, -1, 2);
    auto runtime = std::make_shared<InstanceRuntime>(0, split_scenario(), std::move(fake));
    bridge->on_synchronize = [gate, callback_stop_returned, snapshot,
                              weak = std::weak_ptr<InstanceRuntime>{runtime}] {
        gate->enter_and_wait();
        if (auto current = weak.lock()) {
            current->stop();
        }
        callback_stop_returned->store(true);
        return snapshot;
    };

    [[maybe_unused]] test::StopOnExit cleanup{runtime, gate};
    runtime->start();
    ASSERT_TRUE(gate->wait_entered(2s));

    auto stop_completed = std::make_shared<std::atomic_bool>(false);
    std::thread stopper{[runtime, stop_completed] {
        runtime->stop();
        stop_completed->store(true);
    }};

    const bool stopping_observed = test::observe_before_gate_release(*gate, [runtime] {
        return runtime->diagnostics().stopping;
    });
    const bool stop_finished = test::wait_until([&] { return stop_completed->load(); }, 2s);
    if (!stop_finished) {
        stopper.detach();
    } else {
        stopper.join();
    }
    if (!stopping_observed || !stop_finished) {
        cleanup.disarm();
    }

    ASSERT_TRUE(stopping_observed);
    ASSERT_TRUE(stop_finished);
    EXPECT_TRUE(callback_stop_returned->load());
    EXPECT_EQ(runtime->state(), InstanceState::stopped);
}

TEST(InstanceRuntime, ExternalStopKeepsStoppingUntilFinalCloseCompletes) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::not_running, -1, 2)
    );
    auto* bridge = fake.get();
    auto gate = std::make_shared<test::CallbackGate>();
    auto runtime = std::make_shared<InstanceRuntime>(0, split_scenario(), std::move(fake));
    runtime->start();
    ASSERT_TRUE(test::wait_until([&] { return runtime->state() == InstanceState::ready; }));

    auto close_calls = std::make_shared<std::atomic_int>(0);
    bridge->on_close = [gate, close_calls] {
        if (close_calls->fetch_add(1) + 1 == 2) {
            gate->enter_and_wait();
        }
    };

    [[maybe_unused]] test::StopOnExit cleanup{runtime, gate};
    auto stop_completed = std::make_shared<std::atomic_bool>(false);
    std::thread stopper{[runtime, stop_completed] {
        runtime->stop();
        stop_completed->store(true);
    }};
    const bool close_entered = gate->wait_entered(2s);
    if (!close_entered) {
        // Release the bridge callback and the stopped worker before a fatal
        // assertion unwinds; a joinable helper thread would terminate here.
        gate->release();
        stopper.detach();
        cleanup.disarm();
    }
    ASSERT_TRUE(close_entered);
    EXPECT_TRUE(runtime->diagnostics().stopping);

    auto start_completed = std::make_shared<std::atomic_bool>(false);
    std::thread starter{[runtime, start_completed] {
        runtime->start();
        start_completed->store(true);
    }};
    const bool start_returned = test::wait_until([&] { return start_completed->load(); }, 2s);

    gate->release();
    const bool stop_finished = test::wait_until([&] { return stop_completed->load(); }, 2s);
    const bool start_finished = test::wait_until([&] { return start_completed->load(); }, 2s);
    if (!stop_finished) {
        stopper.detach();
    } else {
        stopper.join();
    }
    if (!start_finished) {
        starter.detach();
    } else {
        starter.join();
    }
    if (!start_returned || !stop_finished || !start_finished) {
        cleanup.disarm();
    }

    EXPECT_TRUE(start_returned);
    EXPECT_TRUE(stop_finished);
    EXPECT_TRUE(start_finished);
    EXPECT_EQ(bridge->reopen_count(), 0U);
    EXPECT_FALSE(runtime->diagnostics().stopping);
}

TEST(InstanceRuntime, StopFromCloseDuringExternalStopDoesNotDeadlock) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::not_running, -1, 2)
    );
    auto* bridge = fake.get();
    auto close_stop_called = std::make_shared<std::atomic_bool>(false);
    auto runtime = std::make_shared<InstanceRuntime>(0, split_scenario(), std::move(fake));
    bridge->on_close = [close_stop_called, weak = std::weak_ptr<InstanceRuntime>{runtime}] {
        if (!close_stop_called->exchange(true)) {
            if (auto current = weak.lock()) {
                current->stop();
            }
        }
    };

    // A timed-out worker is detached; it owns the shared runtime so neither the
    // call nor the close callback can outlive their fixtures.
    std::thread stopper;
    const bool completed = run_bounded(stopper, [runtime] { runtime->stop(); });
    if (!completed) {
        stopper.detach();
        FAIL() << "stop() deadlocked in a close callback during external stop";
    }
    stopper.join();

    EXPECT_TRUE(close_stop_called->load());
    EXPECT_FALSE(runtime->diagnostics().running);
    EXPECT_FALSE(runtime->diagnostics().stopping);
    EXPECT_FALSE(bridge->is_ready());
}

TEST(InstanceRuntime, StartFromCloseDuringCanceledStartDoesNotDeadlock) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::not_running, -1, 2)
    );
    auto* bridge = fake.get();
    auto runtime = std::make_shared<InstanceRuntime>(0, split_scenario(), std::move(fake));
    runtime->start();
    ASSERT_TRUE(test::wait_until([&]() { return runtime->state() == InstanceState::ready; }));
    runtime->stop();

    auto cancel_on_reopen = std::make_shared<std::atomic_bool>(true);
    auto start_on_close = std::make_shared<std::atomic_bool>(true);
    auto callback_start_returned = std::make_shared<std::atomic_bool>(false);
    auto weak = std::weak_ptr<InstanceRuntime>{runtime};
    bridge->on_reopen = [cancel_on_reopen, weak] {
        if (cancel_on_reopen->exchange(false)) {
            if (auto current = weak.lock()) {
                current->stop();
            }
        }
    };
    bridge->on_close = [start_on_close, callback_start_returned, weak] {
        if (start_on_close->exchange(false)) {
            if (auto current = weak.lock()) {
                current->start();
            }
            callback_start_returned->store(true);
        }
    };

    std::thread starter;
    const bool completed = run_bounded(starter, [runtime] { runtime->start(); });
    if (!completed) {
        starter.detach();
        FAIL() << "start() deadlocked in a close callback during canceled start";
    }
    starter.join();

    EXPECT_TRUE(callback_start_returned->load());
    EXPECT_FALSE(runtime->diagnostics().running);
    EXPECT_FALSE(runtime->diagnostics().stopping);
    EXPECT_FALSE(bridge->is_ready());

    runtime->start();
    ASSERT_TRUE(test::wait_until([&]() { return runtime->state() == InstanceState::ready; }));
    EXPECT_EQ(bridge->reopen_count(), 2U);
    runtime->stop();
}

TEST(InstanceRuntime, StopFromCloseDuringCanceledStartFinalizesFlags) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::not_running, -1, 2)
    );
    auto* bridge = fake.get();
    auto runtime = std::make_shared<InstanceRuntime>(0, split_scenario(), std::move(fake));
    runtime->start();
    ASSERT_TRUE(test::wait_until([&]() { return runtime->state() == InstanceState::ready; }));
    runtime->stop();

    auto cancel_on_reopen = std::make_shared<std::atomic_bool>(true);
    auto stop_on_close = std::make_shared<std::atomic_bool>(true);
    auto callback_stop_returned = std::make_shared<std::atomic_bool>(false);
    auto weak = std::weak_ptr<InstanceRuntime>{runtime};
    bridge->on_reopen = [cancel_on_reopen, weak] {
        if (cancel_on_reopen->exchange(false)) {
            if (auto current = weak.lock()) {
                current->stop();
            }
        }
    };
    bridge->on_close = [stop_on_close, callback_stop_returned, weak] {
        if (stop_on_close->exchange(false)) {
            if (auto current = weak.lock()) {
                current->stop();
            }
            callback_stop_returned->store(true);
        }
    };

    std::thread starter;
    const bool completed = run_bounded(starter, [runtime] { runtime->start(); });
    if (!completed) {
        starter.detach();
        FAIL() << "start() deadlocked in a close callback that calls stop()";
    }
    starter.join();

    EXPECT_TRUE(callback_stop_returned->load());
    EXPECT_FALSE(runtime->diagnostics().running);
    EXPECT_FALSE(runtime->diagnostics().stopping);

    runtime->start();
    ASSERT_TRUE(test::wait_until([&]() { return runtime->state() == InstanceState::ready; }));
    EXPECT_EQ(bridge->reopen_count(), 2U);
    runtime->stop();
}

TEST(InstanceRuntime, StartFromCloseDuringFailedStartDoesNotDeadlock) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::not_running, -1, 2)
    );
    auto* bridge = fake.get();
    ControlledThreadLauncher launcher;
    launcher.fail_on_call = 2;
    InstanceRuntimeOptions options;
    options.thread_launcher = launcher.launcher();

    auto runtime = std::make_shared<InstanceRuntime>(0, split_scenario(), std::move(fake), options);
    runtime->start();
    ASSERT_TRUE(test::wait_until([&]() { return runtime->state() == InstanceState::ready; }));
    runtime->stop();

    auto start_on_close = std::make_shared<std::atomic_bool>(true);
    auto callback_start_returned = std::make_shared<std::atomic_bool>(false);
    auto weak = std::weak_ptr<InstanceRuntime>{runtime};
    bridge->on_close = [start_on_close, callback_start_returned, weak] {
        if (start_on_close->exchange(false)) {
            if (auto current = weak.lock()) {
                current->start();
            }
            callback_start_returned->store(true);
        }
    };

    std::thread starter;
    const bool completed = run_bounded(starter, [runtime] { runtime->start(); });
    if (!completed) {
        starter.detach();
        FAIL() << "start() deadlocked in a close callback during failed start";
    }
    starter.join();

    EXPECT_TRUE(launcher.failed.load());
    EXPECT_TRUE(callback_start_returned->load());
    EXPECT_EQ(runtime->state(), InstanceState::failed);
    EXPECT_FALSE(runtime->diagnostics().running);
    EXPECT_FALSE(runtime->diagnostics().stopping);
    EXPECT_FALSE(bridge->is_ready());

    runtime->start();
    ASSERT_TRUE(test::wait_until([&]() { return runtime->state() == InstanceState::ready; }));
    EXPECT_EQ(bridge->reopen_count(), 2U);
    runtime->stop();
}

TEST(InstanceRuntime, StopFromCloseDuringFailedStartFinalizesFlags) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::not_running, -1, 2)
    );
    auto* bridge = fake.get();
    ControlledThreadLauncher launcher;
    launcher.fail_on_call = 2;
    InstanceRuntimeOptions options;
    options.thread_launcher = launcher.launcher();

    auto runtime = std::make_shared<InstanceRuntime>(0, split_scenario(), std::move(fake), options);
    runtime->start();
    ASSERT_TRUE(test::wait_until([&]() { return runtime->state() == InstanceState::ready; }));
    runtime->stop();

    auto stop_on_close = std::make_shared<std::atomic_bool>(true);
    auto callback_stop_returned = std::make_shared<std::atomic_bool>(false);
    auto weak = std::weak_ptr<InstanceRuntime>{runtime};
    bridge->on_close = [stop_on_close, callback_stop_returned, weak] {
        if (stop_on_close->exchange(false)) {
            if (auto current = weak.lock()) {
                current->stop();
            }
            callback_stop_returned->store(true);
        }
    };

    std::thread starter;
    const bool completed = run_bounded(starter, [runtime] { runtime->start(); });
    if (!completed) {
        starter.detach();
        FAIL() << "start() deadlocked in a close callback that calls stop()";
    }
    starter.join();

    EXPECT_TRUE(launcher.failed.load());
    EXPECT_TRUE(callback_stop_returned->load());
    EXPECT_EQ(runtime->state(), InstanceState::failed);
    EXPECT_FALSE(runtime->diagnostics().running);
    EXPECT_FALSE(runtime->diagnostics().stopping);

    runtime->start();
    ASSERT_TRUE(test::wait_until([&]() { return runtime->state() == InstanceState::ready; }));
    EXPECT_EQ(bridge->reopen_count(), 2U);
    runtime->stop();
}

TEST(InstanceRuntime, StopFromReopenCallbackDoesNotDeadlock) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::not_running, -1, 2)
    );
    auto* bridge = fake.get();
    auto stop_requested = std::make_shared<std::atomic_bool>(false);
    auto runtime = std::make_shared<InstanceRuntime>(0, split_scenario(), std::move(fake));
    auto weak = std::weak_ptr<InstanceRuntime>{runtime};
    bridge->on_reopen = [stop_requested, weak] {
        if (!stop_requested->exchange(true)) {
            if (auto current = weak.lock()) {
                current->stop();
            }
        }
    };

    // A timed-out worker is detached; it owns the shared runtime so the call
    // and reopen callback cannot outlive their fixtures.
    runtime->start();
    ASSERT_TRUE(test::wait_until([&]() {
        return runtime->state() == InstanceState::ready;
    }));
    runtime->stop();
    ASSERT_EQ(runtime->state(), InstanceState::stopped);

    auto returned = std::make_shared<std::promise<void>>();
    auto done = returned->get_future();
    std::thread starter{[runtime, returned] {
        runtime->start();
        returned->set_value();
    }};
    const bool completed = done.wait_for(2s) == std::future_status::ready;
    if (!completed) {
        starter.detach();
        FAIL() << "start() deadlocked in a reopen callback that calls stop()";
    }
    starter.join();

    EXPECT_TRUE(stop_requested->load());
    EXPECT_EQ(bridge->reopen_count(), 1U);
    EXPECT_FALSE(bridge->is_ready());
    EXPECT_FALSE(runtime->diagnostics().running);
    EXPECT_FALSE(runtime->diagnostics().stopping);
    EXPECT_EQ(runtime->state(), InstanceState::stopped);

    // A canceled start must roll back the reopened bridge so a retry can
    // reconnect cleanly instead of reusing an orphaned connection.
    runtime->start();
    ASSERT_TRUE(test::wait_until([&]() {
        return runtime->state() == InstanceState::ready;
    }));
    EXPECT_EQ(bridge->reopen_count(), 2U);
    EXPECT_TRUE(bridge->is_ready());

    runtime->stop();
    EXPECT_EQ(runtime->state(), InstanceState::stopped);
}

TEST(InstanceRuntime, StartLaunchFailureAfterReopenClosesBridgeForRetry) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::not_running, -1, 2)
    );
    auto* bridge = fake.get();
    ControlledThreadLauncher launcher;
    launcher.fail_on_call = 2;

    InstanceRuntimeOptions options;
    options.thread_launcher = launcher.launcher();
    InstanceRuntime runtime{0, split_scenario(), std::move(fake), options};
    runtime.start();
    ASSERT_TRUE(test::wait_until([&]() { return runtime.state() == InstanceState::ready; }));
    runtime.stop();
    ASSERT_EQ(runtime.state(), InstanceState::stopped);

    // reopen() succeeds before the worker launch throws. The bridge must be
    // closed before the exception escapes so no connection is left running.
    EXPECT_THROW(runtime.start(), std::runtime_error);
    EXPECT_TRUE(launcher.failed.load());
    EXPECT_EQ(runtime.state(), InstanceState::failed);
    EXPECT_EQ(runtime.diagnostics().error, "thread launch failure");
    EXPECT_FALSE(bridge->is_ready());
    EXPECT_EQ(bridge->reopen_count(), 1U);

    runtime.start();
    ASSERT_TRUE(test::wait_until([&]() { return runtime.state() == InstanceState::ready; }));
    EXPECT_EQ(bridge->reopen_count(), 2U);
    EXPECT_TRUE(bridge->is_ready());

    runtime.stop();
    EXPECT_EQ(runtime.state(), InstanceState::stopped);
}

TEST(InstanceRuntime, StopWithoutWorkerClosesBridge) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::not_running, -1, 2)
    );
    auto* bridge = fake.get();
    InstanceRuntime runtime{0, split_scenario(), std::move(fake)};
    ASSERT_TRUE(bridge->is_ready());

    // There is no worker to close the bridge, so stop() must release it.
    runtime.stop();
    EXPECT_FALSE(bridge->is_ready());

    // The initially open bridge was closed before any run. The next start must
    // reopen it instead of trusting the stale has_run_ state.
    runtime.start();
    ASSERT_TRUE(test::wait_until([&]() { return runtime.state() == InstanceState::ready; }));
    EXPECT_EQ(bridge->reopen_count(), 1U);
    EXPECT_TRUE(bridge->is_ready());

    runtime.stop();
    EXPECT_EQ(runtime.state(), InstanceState::stopped);
}

TEST(InstanceRuntime, FirstStartKeepsInitiallyConnectingBridge) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::not_running, -1, 2)
    );
    auto* bridge = fake.get();
    bridge->set_ready(false);

    InstanceRuntime runtime{0, split_scenario(), std::move(fake)};
    runtime.start();

    // start() must leave an in-progress asynchronous handshake alone; only a
    // bridge closed by a previous lifecycle needs reopening.
    EXPECT_EQ(bridge->reopen_count(), 0U);

    bridge->set_ready(true);
    ASSERT_TRUE(test::wait_until([&]() { return runtime.state() == InstanceState::ready; }));
    EXPECT_EQ(bridge->reopen_count(), 0U);

    runtime.stop();
    EXPECT_EQ(runtime.state(), InstanceState::stopped);
}

TEST(InstanceRuntime, RestartAfterWorkerStopPublishesStopped) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::not_running, -1, 2)
    );
    auto* bridge = fake.get();
    std::atomic_bool stop_called{};
    InstanceRuntime* runtime_ptr{};
    bridge->on_synchronize = [&] {
        if (!stop_called.exchange(true)) {
            runtime_ptr->stop();
        }
        return bridge->snapshot();
    };

    InstanceRuntime runtime{0, split_scenario(), std::move(fake)};
    runtime_ptr = &runtime;
    runtime.start();
    ASSERT_TRUE(test::wait_until([&]() {
        return runtime.state() == InstanceState::stopped;
    }));

    // The worker-side stop must clear its stopping flag before stopped becomes
    // visible, otherwise an immediate restart is silently discarded.
    EXPECT_FALSE(runtime.diagnostics().stopping);
    runtime.start();
    ASSERT_TRUE(test::wait_until([&]() {
        return runtime.state() == InstanceState::ready;
    }));
    EXPECT_EQ(bridge->reopen_count(), 1U);

    runtime.stop();
    EXPECT_EQ(runtime.state(), InstanceState::stopped);
}

TEST(InstanceRuntime, StopDuringExternalRestartJoinCancelsRestart) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::not_running, -1, 2)
    );
    auto* bridge = fake.get();
    auto synchronize_count = std::make_shared<std::atomic_int>(0);
    bridge->on_synchronize = [bridge, synchronize_count] {
        if (synchronize_count->fetch_add(1) == 0) {
            throw BridgeError{BridgeErrorKind::protocol_error, "fatal bridge failure"};
        }
        return bridge->snapshot();
    };

    auto gate = std::make_shared<test::CallbackGate>();
    auto stop_called = std::make_shared<std::atomic_bool>(false);
    auto runtime = std::make_shared<InstanceRuntime>(0, split_scenario(), std::move(fake));
    bridge->on_close = [gate, stop_called, weak = std::weak_ptr<InstanceRuntime>{runtime}] {
        if (stop_called->exchange(true)) {
            return;
        }
        gate->enter_and_wait();
        // The external start() has reserved a run and is joining this worker.
        if (auto current = weak.lock()) {
            current->stop();
        }
    };

    // Keep ownership on this thread and join the blocked worker on every exit,
    // including an assertion that returns before the starter is created.
    [[maybe_unused]] test::StopOnExit cleanup{runtime, gate};
    runtime->start();
    ASSERT_TRUE(gate->wait_entered(2s));
    ASSERT_FALSE(runtime->diagnostics().running);

    auto start_completed = std::make_shared<std::atomic_bool>(false);
    std::thread starter{[runtime, start_completed] {
        runtime->start();
        start_completed->store(true);
    }};

    const bool reserved = test::observe_before_gate_release(*gate, [runtime] {
        return runtime->diagnostics().running;
    });
    if (!reserved) {
        cleanup.disarm();
        starter.detach();
        FAIL() << "external start() did not reserve the restart before joining the worker";
    }
    if (!test::wait_until([&] { return start_completed->load(); }, 2s)) {
        cleanup.disarm();
        starter.detach();
        FAIL() << "external start() deadlocked while joining the stopped worker";
    }
    starter.join();

    EXPECT_TRUE(stop_called->load());
    EXPECT_EQ(bridge->reopen_count(), 0U);
    EXPECT_FALSE(runtime->diagnostics().running);
    EXPECT_EQ(runtime->state(), InstanceState::failed);
    runtime->stop();
}

TEST(InstanceRuntime, StartFromCloseDuringFatalExitRestartsAfterTerminalState) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::not_running, -1, 2)
    );
    auto* bridge = fake.get();
    std::atomic_int synchronize_count{};
    bridge->on_synchronize = [bridge, &synchronize_count] {
        if (synchronize_count.fetch_add(1) == 0) {
            throw BridgeError{BridgeErrorKind::protocol_error, "fatal bridge failure"};
        }
        return bridge->snapshot();
    };

    std::atomic_bool start_returned{};
    std::atomic_bool failed_state_published_before_reopen{};
    InstanceRuntime* runtime_ptr{};
    bridge->on_close = [&] {
        if (start_returned.load()) {
            return;
        }
        runtime_ptr->start();
        start_returned = true;
    };
    bridge->on_reopen = [&] {
        failed_state_published_before_reopen =
            runtime_ptr->state() == InstanceState::failed;
    };

    InstanceRuntime runtime{0, split_scenario(), std::move(fake)};
    runtime_ptr = &runtime;
    runtime.start();

    ASSERT_TRUE(test::wait_until([&]() { return start_returned.load(); }));
    ASSERT_TRUE(test::wait_until([&]() {
        return runtime.state() == InstanceState::ready && bridge->reopen_count() == 1;
    }));
    EXPECT_TRUE(failed_state_published_before_reopen.load());
    EXPECT_EQ(synchronize_count.load(), 2);

    runtime.stop();
    EXPECT_EQ(runtime.state(), InstanceState::stopped);
}

TEST(InstanceRuntime, RetriesRestartAfterTransientReopenFailure) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::not_running, -1, 2)
    );
    auto* bridge = fake.get();
    InstanceRuntime runtime{0, split_scenario(), std::move(fake)};
    runtime.start();
    ASSERT_TRUE(test::wait_until([&]() { return runtime.state() == InstanceState::ready; }));
    runtime.stop();

    std::atomic_int reopen_attempts{};
    bridge->on_reopen = [&reopen_attempts] {
        if (reopen_attempts.fetch_add(1) == 0) {
            throw BridgeError{BridgeErrorKind::connection_lost, "transient reopen failure"};
        }
    };

    EXPECT_THROW(runtime.start(), BridgeError);
    EXPECT_EQ(reopen_attempts.load(), 1);
    EXPECT_EQ(runtime.state(), InstanceState::failed);
    EXPECT_EQ(runtime.diagnostics().error, "transient reopen failure");

    runtime.start();
    ASSERT_TRUE(test::wait_until([&]() { return runtime.state() == InstanceState::ready; }));
    EXPECT_EQ(reopen_attempts.load(), 2);
    EXPECT_EQ(bridge->reopen_count(), 1U);
    runtime.stop();
}

TEST(InstanceRuntime, ThrowingReplacementReopenDuringExternalStopKeepsShutdownOwnership) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::not_running, -1, 2)
    );
    auto* bridge = fake.get();
    auto synchronize_count = std::make_shared<std::atomic_int>(0);
    bridge->on_synchronize = [bridge, synchronize_count] {
        if (synchronize_count->fetch_add(1) == 0) {
            throw BridgeError{BridgeErrorKind::protocol_error, "fatal bridge failure"};
        }
        return bridge->snapshot();
    };

    auto reopen_gate = std::make_shared<test::CallbackGate>();
    auto close_gate = std::make_shared<test::CallbackGate>();
    auto reopen_attempts = std::make_shared<std::atomic_int>(0);
    auto external_stop_started = std::make_shared<std::atomic_bool>(false);
    auto restart_requested = std::make_shared<std::atomic_bool>(false);
    InstanceRuntime* runtime_ptr{};

    bridge->on_close = [close_gate, external_stop_started, restart_requested, &runtime_ptr] {
        if (external_stop_started->load()) {
            // Hold the external stop in its final close so a concurrent start()
            // is attempted while shutdown still owns the runtime.
            close_gate->enter_and_wait();
            return;
        }
        if (!restart_requested->exchange(true)) {
            // Runs on the failing worker; defer the restart until cleanup has
            // published its terminal state.
            runtime_ptr->start();
        }
    };
    bridge->on_reopen = [reopen_gate, reopen_attempts] {
        if (reopen_attempts->fetch_add(1) == 0) {
            reopen_gate->enter_and_wait();
            throw BridgeError{BridgeErrorKind::connection_lost, "replacement reopen failure"};
        }
    };

    auto runtime = std::make_shared<InstanceRuntime>(0, split_scenario(), std::move(fake));
    runtime_ptr = runtime.get();

    [[maybe_unused]] test::StopOnExit cleanup{runtime, close_gate};
    runtime->start();

    const bool reopen_blocked = reopen_gate->wait_entered(2s);
    if (!reopen_blocked) {
        reopen_gate->release();
        runtime->stop();
        cleanup.disarm();
    }
    ASSERT_TRUE(reopen_blocked);

    auto stop_completed = std::make_shared<std::atomic_bool>(false);
    std::thread stopper{[runtime, stop_completed, external_stop_started] {
        external_stop_started->store(true);
        runtime->stop();
        stop_completed->store(true);
    }};

    const bool shutdown_owned = test::wait_until([&] {
        return runtime->diagnostics().stopping;
    }, 2s);
    reopen_gate->release();
    if (!shutdown_owned) {
        close_gate->release();
        if (!test::wait_until([&] { return stop_completed->load(); }, 2s)) {
            stopper.detach();
            cleanup.disarm();
        } else {
            stopper.join();
        }
    }
    ASSERT_TRUE(shutdown_owned);

    const bool close_blocked = close_gate->wait_entered(2s);
    if (!close_blocked) {
        close_gate->release();
        if (!test::wait_until([&] { return stop_completed->load(); }, 2s)) {
            stopper.detach();
            cleanup.disarm();
        } else {
            stopper.join();
        }
    }
    ASSERT_TRUE(close_blocked);

    auto start_completed = std::make_shared<std::atomic_bool>(false);
    std::thread starter{[runtime, start_completed] {
        runtime->start();
        start_completed->store(true);
    }};
    const bool start_returned_during_close =
        test::wait_until([&] { return start_completed->load(); }, 2s);

    close_gate->release();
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
    if (!start_returned_during_close || !stop_finished || !start_finished) {
        cleanup.disarm();
    } else {
        runtime->stop();
    }

    EXPECT_TRUE(start_returned_during_close);
    EXPECT_TRUE(stop_finished);
    EXPECT_TRUE(start_finished);
    EXPECT_EQ(reopen_attempts->load(), 1);
    EXPECT_EQ(bridge->reopen_count(), 0U);
    EXPECT_FALSE(runtime->diagnostics().running);
    EXPECT_FALSE(runtime->diagnostics().stopping);
    EXPECT_EQ(runtime->state(), InstanceState::failed);
}

TEST(InstanceRuntime, RestartDiscardsFrameQueuedBeforeFatalAttachFailure) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::not_running, -1, 2)
    );
    auto* bridge = fake.get();
    std::atomic_int synchronize_count{};
    bridge->on_synchronize = [bridge, &synchronize_count] {
        if (synchronize_count.fetch_add(1) == 0) {
            throw BridgeError{BridgeErrorKind::protocol_error, "fatal attach failure"};
        }
        return bridge->snapshot();
    };

    Scenario scenario;
    scenario.start_condition = visible();
    InstanceRuntime runtime{0, std::move(scenario), std::move(fake)};
    runtime.publish_frame(white_frame());
    runtime.start();
    ASSERT_TRUE(test::wait_until([&]() { return runtime.state() == InstanceState::failed; }));

    runtime.start();
    ASSERT_TRUE(test::wait_until([&]() { return runtime.state() == InstanceState::ready; }));
    std::this_thread::sleep_for(100ms);
    EXPECT_EQ(runtime.diagnostics().action_count, 0U);
    EXPECT_TRUE(bridge->actions().empty());
    runtime.stop();
}

TEST(InstanceRuntime, FramePublishedDuringFatalCleanupIsDiscardedOnRestart) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::not_running, -1, 2)
    );
    auto* bridge = fake.get();
    std::atomic_int synchronize_count{};
    bridge->on_synchronize = [bridge, &synchronize_count] {
        if (synchronize_count.fetch_add(1) == 0) {
            throw BridgeError{BridgeErrorKind::protocol_error, "fatal attach failure"};
        }
        return bridge->snapshot();
    };

    std::mutex close_mutex;
    std::condition_variable close_changed;
    bool close_entered{};
    bool allow_close{};
    std::atomic_bool block_first_close{true};
    bridge->on_close = [&] {
        if (!block_first_close.exchange(false)) {
            return;
        }
        std::unique_lock lock{close_mutex};
        close_entered = true;
        close_changed.notify_all();
        close_changed.wait(lock, [&] { return allow_close; });
    };

    Scenario scenario;
    scenario.start_condition = visible();
    InstanceRuntime runtime{0, std::move(scenario), std::move(fake)};
    runtime.start();
    {
        std::unique_lock lock{close_mutex};
        ASSERT_TRUE(close_changed.wait_for(lock, 2s, [&] { return close_entered; }));
    }

    // A frame arriving while the failed worker is still cleaning up must not
    // survive into the restarted run.
    runtime.publish_frame(white_frame());
    {
        std::scoped_lock lock{close_mutex};
        allow_close = true;
    }
    close_changed.notify_all();
    ASSERT_TRUE(test::wait_until([&]() { return runtime.state() == InstanceState::failed; }));

    runtime.start();
    ASSERT_TRUE(test::wait_until([&]() { return runtime.state() == InstanceState::ready; }));
    std::this_thread::sleep_for(100ms);
    EXPECT_EQ(runtime.diagnostics().action_count, 0U);
    EXPECT_TRUE(bridge->actions().empty());
    runtime.stop();
}

TEST(InstanceRuntime, ExternalStartDuringFatalCleanupDoesNotQueueFrames) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::not_running, -1, 2)
    );
    auto* bridge = fake.get();
    std::atomic_int synchronize_count{};
    bridge->on_synchronize = [bridge, &synchronize_count] {
        if (synchronize_count.fetch_add(1) == 0) {
            throw BridgeError{BridgeErrorKind::protocol_error, "fatal attach failure"};
        }
        return bridge->snapshot();
    };

    std::mutex close_mutex;
    std::condition_variable close_changed;
    bool close_entered{};
    bool allow_close{};
    std::atomic_bool block_first_close{true};
    bridge->on_close = [&] {
        if (!block_first_close.exchange(false)) {
            return;
        }
        std::unique_lock lock{close_mutex};
        close_entered = true;
        close_changed.notify_all();
        close_changed.wait(lock, [&] { return allow_close; });
    };

    Scenario scenario;
    scenario.start_condition = visible();
    InstanceRuntime runtime{0, std::move(scenario), std::move(fake)};
    runtime.start();
    {
        std::unique_lock lock{close_mutex};
        ASSERT_TRUE(close_changed.wait_for(lock, 2s, [&] { return close_entered; }));
    }

    // An external start() must wait for the failed worker to finish close()
    // before reopening frame intake. Publish throughout that window.
    std::thread starter{[&] { runtime.start(); }};
    for (int attempt = 0; attempt < 100; ++attempt) {
        runtime.publish_frame(white_frame());
        std::this_thread::sleep_for(1ms);
    }
    {
        std::scoped_lock lock{close_mutex};
        allow_close = true;
    }
    close_changed.notify_all();
    starter.join();

    ASSERT_TRUE(test::wait_until([&]() { return runtime.state() == InstanceState::ready; }));
    std::this_thread::sleep_for(100ms);
    EXPECT_EQ(runtime.diagnostics().action_count, 0U);
    EXPECT_TRUE(bridge->actions().empty());

    runtime.publish_frame(white_frame());
    ASSERT_TRUE(test::wait_until([&]() { return !bridge->actions().empty(); }));
    EXPECT_EQ(bridge->actions().front(), ActionOperation::start);
    runtime.stop();
}

TEST(InstanceRuntime, RestartLaunchFailureKeepsWorkerJoinableForRetry) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::not_running, -1, 2)
    );
    auto* bridge = fake.get();
    ControlledThreadLauncher launcher;
    launcher.fail_on_call = 2;

    std::atomic_int synchronize_count{};
    bridge->on_synchronize = [bridge, &synchronize_count] {
        if (synchronize_count.fetch_add(1) == 0) {
            throw BridgeError{BridgeErrorKind::protocol_error, "fatal attach failure"};
        }
        return bridge->snapshot();
    };

    std::atomic_bool restart_requested{};
    InstanceRuntime* runtime_ptr{};
    bridge->on_close = [&] {
        if (restart_requested.exchange(true)) {
            return;
        }
        runtime_ptr->start();
    };

    InstanceRuntimeOptions options;
    options.thread_launcher = launcher.launcher();
    InstanceRuntime runtime{0, split_scenario(), std::move(fake), options};
    runtime_ptr = &runtime;
    runtime.start();

    ASSERT_TRUE(test::wait_until([&]() { return launcher.failed.load(); }));
    ASSERT_TRUE(test::wait_until([&]() {
        return runtime.state() == InstanceState::failed &&
            runtime.diagnostics().error == "thread launch failure";
    }));

    // The failed worker handle must stay joinable so this retry joins it before
    // publishing the new run's state.
    runtime.start();
    ASSERT_TRUE(test::wait_until([&]() { return runtime.state() == InstanceState::ready; }));
    EXPECT_EQ(bridge->reopen_count(), 1U);

    runtime.stop();
    EXPECT_EQ(runtime.state(), InstanceState::stopped);
}

TEST(InstanceRuntime, FramePublishedAfterFatalFailureIsDiscardedOnRestart) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::not_running, -1, 2)
    );
    auto* bridge = fake.get();
    std::atomic_int synchronize_count{};
    bridge->on_synchronize = [bridge, &synchronize_count] {
        if (synchronize_count.fetch_add(1) == 0) {
            throw BridgeError{BridgeErrorKind::protocol_error, "fatal attach failure"};
        }
        return bridge->snapshot();
    };

    Scenario scenario;
    scenario.start_condition = visible();
    InstanceRuntime runtime{0, std::move(scenario), std::move(fake)};
    runtime.start();
    ASSERT_TRUE(test::wait_until([&]() { return runtime.state() == InstanceState::failed; }));

    // The runtime is failed and has no worker consuming frames. This frame must
    // not be queued for the next start.
    runtime.publish_frame(white_frame());

    runtime.start();
    ASSERT_TRUE(test::wait_until([&]() { return runtime.state() == InstanceState::ready; }));
    std::this_thread::sleep_for(100ms);
    EXPECT_EQ(runtime.diagnostics().action_count, 0U);
    EXPECT_TRUE(bridge->actions().empty());
    runtime.stop();
}

TEST(InstanceRuntime, EmptyFatalErrorRetainsFailedState) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::not_running, -1, 2)
    );
    auto* bridge = fake.get();
    bridge->on_synchronize = []() -> BridgeSnapshot {
        throw BridgeError{BridgeErrorKind::protocol_error, ""};
    };

    InstanceRuntime runtime{0, split_scenario(), std::move(fake)};
    runtime.start();
    ASSERT_TRUE(test::wait_until([&]() {
        return runtime.state() == InstanceState::failed;
    }));
    EXPECT_TRUE(runtime.diagnostics().error.empty());

    runtime.stop();
    EXPECT_EQ(runtime.state(), InstanceState::failed);
}

TEST(InstanceRuntime, AutomaticResetIsEvaluatedDuringReactionWait) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::running, 0, 2)
    );
    auto* bridge = fake.get();
    InstanceRuntime runtime{0, split_scenario(true), std::move(fake), {10s}};
    runtime.start();
    runtime.publish_frame(white_frame());
    ASSERT_TRUE(test::wait_until([&]() { return pending(runtime, ActionOperation::split); }));
    runtime.publish_frame(frame_with_gray(0));
    // Reset must arrive well before either the original or a restarted 10s delay.
    ASSERT_TRUE(test::wait_until([&]() { return !bridge->actions().empty(); }, 1s));
    runtime.stop();
    EXPECT_EQ(bridge->actions(), std::vector{ActionOperation::reset});
}

TEST(InstanceRuntime, SuccessfulRpcWaitsForStateInsteadOfQueryingImmediately) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::running, 0, 2)
    );
    auto* bridge = fake.get();
    InstanceRuntime runtime{0, split_scenario(), std::move(fake)};
    runtime.start();
    pump(runtime, [&]() { return runtime.diagnostics().action_count == 1; });
    pump(runtime, []() { return false; }, 200ms);
    EXPECT_EQ(bridge->actions(), std::vector{ActionOperation::split});
    EXPECT_EQ(bridge->sync_count(), 1U);
    EXPECT_TRUE(pending(runtime, ActionOperation::split));

    bridge->push_event(timer_event(TimerPhase::paused, 0));
    ASSERT_TRUE(test::wait_until([&]() {
        return runtime.diagnostics().scenario->snapshot->phase == TimerPhase::paused;
    }));
    EXPECT_TRUE(pending(runtime, ActionOperation::split));
    bridge->push_event(timer_event(TimerPhase::running, 0));
    bridge->push_event(timer_event(TimerPhase::running, 1));
    ASSERT_TRUE(test::wait_until([&]() { return !pending(runtime, ActionOperation::split); }));
    EXPECT_EQ(bridge->sync_count(), 1U);
    runtime.stop();
}

TEST(InstanceRuntime, ConfirmationTimeoutQueriesStateWithoutNewFrames) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::running, 0, 2)
    );
    auto* bridge = fake.get();
    InstanceRuntime runtime{0, split_scenario(), std::move(fake)};
    runtime.start();
    runtime.publish_frame(white_frame());
    ASSERT_TRUE(test::wait_until([&]() { return runtime.diagnostics().action_count == 1; }));
    EXPECT_TRUE(pending(runtime, ActionOperation::split));
    // Simulate a successful Split whose event was lost; no more input frames.
    bridge->set_snapshot(test::make_snapshot(TimerPhase::running, 1, 2));
    ASSERT_TRUE(test::wait_until([&]() { return !pending(runtime, ActionOperation::split); }));
    EXPECT_EQ(runtime.diagnostics().scenario->snapshot->split_index, 1);
    EXPECT_EQ(bridge->sync_count(), 2U);
    pump(runtime, []() { return false; }, 50ms);
    runtime.stop();
    EXPECT_EQ(bridge->actions(), std::vector{ActionOperation::split});
}

TEST(InstanceRuntime, LateSplitDoesNotReleaseManualResetConfirmation) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::running, 0, 2)
    );
    auto* bridge = fake.get();
    InstanceRuntime runtime{0, split_scenario(), std::move(fake)};
    runtime.start();
    pump(runtime, [&]() { return runtime.diagnostics().action_count == 1; });
    runtime.request_manual_reset();
    ASSERT_TRUE(test::wait_until([&]() { return runtime.diagnostics().action_count == 2; }));
    bridge->push_event(timer_event(TimerPhase::running, 1));
    ASSERT_TRUE(test::wait_until([&]() {
        return runtime.diagnostics().scenario->snapshot->split_index == 1;
    }));
    EXPECT_TRUE(pending(runtime, ActionOperation::reset));
    runtime.request_manual_reset();
    pump(runtime, []() { return false; }, 50ms);
    runtime.stop();
    EXPECT_EQ(bridge->actions(), (std::vector{ActionOperation::split, ActionOperation::reset}));
}

TEST(InstanceRuntime, StopCancelsReactionWait) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::running, 0, 2)
    );
    auto* bridge = fake.get();
    InstanceRuntime runtime{0, split_scenario(), std::move(fake), {500ms}};
    runtime.start();
    runtime.publish_frame(white_frame());
    ASSERT_TRUE(test::wait_until([&]() { return pending(runtime, ActionOperation::split); }));
    runtime.stop();
    EXPECT_TRUE(bridge->actions().empty());
    EXPECT_EQ(runtime.state(), InstanceState::stopped);
}

TEST(Adapter, UnchangedQueryDoesNotInventATimerTransition) {
    test::FakeBridgeClient client{test::make_snapshot(TimerPhase::running, 0, 2)};
    LiveSplitBridgeAdapter adapter{client};
    const auto initial = adapter.attach();
    BridgeEvent event;
    event.session_id = 1;
    event.kind = BridgeEventKind::other;
    const auto update = adapter.apply_event(event);
    ASSERT_TRUE(update.has_value());
    EXPECT_EQ(update->snapshot, initial.snapshot);
}

TEST(InstanceRuntime, TimerTransitionCancelsUnsentSplit) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::running, 0, 2)
    );
    auto* bridge = fake.get();
    InstanceRuntime runtime{0, split_scenario(), std::move(fake), {300ms}};
    runtime.start();
    runtime.publish_frame(white_frame());
    ASSERT_TRUE(test::wait_until([&]() { return pending(runtime, ActionOperation::split); }));
    bridge->push_event(timer_event(TimerPhase::paused, 0));
    ASSERT_TRUE(test::wait_until([&]() {
        return runtime.diagnostics().last_action_result == "cancelled (state changed)";
    }));
    EXPECT_FALSE(pending(runtime, ActionOperation::split));
    runtime.stop();
    EXPECT_TRUE(bridge->actions().empty());
}

TEST(InstanceRuntime, RejectedManualResetQueriesAndRearmsTheSameSplit) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::running, 0, 2)
    );
    auto* bridge = fake.get();
    bridge->on_execute = [](ActionOperation operation) {
        return operation == ActionOperation::reset
            ? BridgeControlResult{BridgeControlStatus::error, "reset rejected"}
            : BridgeControlResult{BridgeControlStatus::ok, {}};
    };
    auto scenario = split_scenario();
    scenario.splits[0] = std::vector<ScenarioRulePtr>{std::make_shared<RuleSequence>(
        std::vector<std::shared_ptr<Rule>>{
            std::make_shared<Rule>(std::make_shared<OnceCondition>(visible()), Action{ActionOperation::split}),
            std::make_shared<Rule>(visible(), Action{ActionOperation::pause}),
        }
    )};
    InstanceRuntime runtime{0, std::move(scenario), std::move(fake)};
    runtime.start();
    runtime.publish_frame(white_frame());
    ASSERT_TRUE(test::wait_until([&]() { return runtime.diagnostics().action_count == 1; }));
    runtime.request_manual_reset();
    ASSERT_TRUE(test::wait_until([&]() {
        return bridge->sync_count() == 2 && !pending(runtime, ActionOperation::split) &&
            !pending(runtime, ActionOperation::reset);
    }));
    EXPECT_EQ(bridge->actions(), (std::vector{ActionOperation::split, ActionOperation::reset}));
    EXPECT_EQ(runtime.diagnostics().scenario->snapshot->split_index, 0);
    runtime.publish_frame(white_frame());
    ASSERT_TRUE(test::wait_until([&]() { return runtime.diagnostics().action_count == 3; }));
    runtime.stop();
    EXPECT_EQ(bridge->actions(), (std::vector{ActionOperation::split, ActionOperation::reset, ActionOperation::split}));
}

TEST(InstanceRuntime, RejectedManualResetAdoptsTheQueriedSplitIndex) {
    auto fake = std::make_unique<test::FakeBridgeClient>(test::make_snapshot(TimerPhase::running, 0, 2));
    auto* bridge = fake.get();
    bridge->on_execute = [bridge](ActionOperation operation) {
        if (operation == ActionOperation::reset) {
            bridge->set_snapshot(test::make_snapshot(TimerPhase::running, 1, 2));
            return BridgeControlResult{BridgeControlStatus::error, "reset rejected"};
        }
        return BridgeControlResult{BridgeControlStatus::ok, {}};
    };
    auto scenario = split_scenario();
    scenario.splits[1] = std::vector<ScenarioRulePtr>{std::make_shared<Rule>(
        std::make_shared<OnceCondition>(visible()), Action{ActionOperation::skip})};
    InstanceRuntime runtime{0, std::move(scenario), std::move(fake)};
    runtime.start();
    runtime.publish_frame(white_frame());
    ASSERT_TRUE(test::wait_until([&]() { return runtime.diagnostics().action_count == 1; }));
    runtime.request_manual_reset();
    ASSERT_TRUE(test::wait_until([&]() {
        const auto value = runtime.diagnostics();
        return value.scenario && value.scenario->snapshot->split_index == 1 &&
            !value.scenario->pending_action && !value.scenario->reset_pending;
    }));
    EXPECT_EQ(bridge->sync_count(), 2U);
    EXPECT_EQ(bridge->actions(), (std::vector{ActionOperation::split, ActionOperation::reset}));
    runtime.publish_frame(white_frame());
    ASSERT_TRUE(test::wait_until([&]() { return runtime.diagnostics().action_count == 3; }));
    runtime.stop();
    EXPECT_EQ(bridge->actions(), (std::vector{ActionOperation::split, ActionOperation::reset, ActionOperation::skip}));
}

TEST(InstanceRuntime, RejectedAutomaticResetReconcilesWithoutReusingItsFrame) {
    auto fake = std::make_unique<test::FakeBridgeClient>(test::make_snapshot(TimerPhase::running, 0, 2));
    auto* bridge = fake.get();
    bridge->on_execute = [bridge](ActionOperation operation) {
        if (operation == ActionOperation::reset) {
            bridge->set_snapshot(test::make_snapshot(TimerPhase::not_running, -1, 2));
            return BridgeControlResult{BridgeControlStatus::error, "already reset"};
        }
        return BridgeControlResult{BridgeControlStatus::ok, {}};
    };
    InstanceRuntime runtime{0, split_scenario(true), std::move(fake)};
    runtime.start();
    runtime.publish_frame(frame_with_gray(0));
    ASSERT_TRUE(test::wait_until([&]() {
        const auto value = runtime.diagnostics();
        return value.scenario && value.scenario->snapshot->phase == TimerPhase::not_running &&
            !value.scenario->reset_pending;
    }));
    EXPECT_EQ(bridge->sync_count(), 2U);
    EXPECT_EQ(bridge->actions(), std::vector{ActionOperation::reset});
    runtime.publish_frame(frame_with_gray(0));
    ASSERT_TRUE(test::wait_until([&]() { return runtime.diagnostics().action_count == 2; }));
    runtime.stop();
    EXPECT_EQ(bridge->actions(), (std::vector{ActionOperation::reset, ActionOperation::start}));
}

TEST(InstanceRuntime, FailedRejectedResetQuerySuspendsEvaluationUntilReconnect) {
    auto fake = std::make_unique<test::FakeBridgeClient>(test::make_snapshot(TimerPhase::running, 0, 2));
    auto* bridge = fake.get();
    std::atomic_bool fail_query{};
    bridge->on_synchronize = [bridge, &fail_query] {
        if (fail_query.load()) {
            bridge->set_ready(false);
            throw BridgeError(BridgeErrorKind::connection_lost, "rejected Reset Query failed");
        }
        return bridge->snapshot();
    };
    bridge->on_execute = [&fail_query](ActionOperation) {
        fail_query = true;
        return BridgeControlResult{BridgeControlStatus::error, "reset rejected"};
    };
    InstanceRuntime runtime{0, split_scenario(), std::move(fake)};
    runtime.start();
    ASSERT_TRUE(test::wait_until([&]() { return runtime.state() == InstanceState::ready; }));
    runtime.request_manual_reset();
    ASSERT_TRUE(test::wait_until([&]() { return runtime.state() == InstanceState::connecting; }));
    EXPECT_FALSE(runtime.diagnostics().scenario.has_value());
    pump(runtime, []() { return false; }, 50ms);
    EXPECT_EQ(bridge->actions(), std::vector{ActionOperation::reset});
    bridge->set_snapshot(test::make_snapshot(TimerPhase::running, 1, 2));
    fail_query = false;
    bridge->set_ready(true);
    ASSERT_TRUE(test::wait_until([&]() { return runtime.state() == InstanceState::ready; }));
    EXPECT_EQ(runtime.diagnostics().scenario->snapshot->split_index, 1);
    runtime.stop();
    EXPECT_EQ(bridge->actions(), std::vector{ActionOperation::reset});
}

TEST(InstanceRuntime, UnknownManualResetIsNotResentAfterResync) {
    auto fake = std::make_unique<test::FakeBridgeClient>(
        test::make_snapshot(TimerPhase::running, 0, 2)
    );
    auto* bridge = fake.get();
    bridge->on_execute = [](ActionOperation) {
        return BridgeControlResult{BridgeControlStatus::unknown, "unknown"};
    };
    Scenario scenario;
    scenario.start_condition = visible();
    InstanceRuntime runtime{0, std::move(scenario), std::move(fake)};
    runtime.start();
    ASSERT_TRUE(test::wait_until([&]() { return runtime.state() == InstanceState::ready; }));
    runtime.request_manual_reset();
    ASSERT_TRUE(test::wait_until([&]() { return runtime.diagnostics().generation >= 2; }));
    runtime.request_manual_reset();
    ASSERT_TRUE(test::wait_until([&]() {
        return runtime.diagnostics().last_action_result == "suppressed (unknown control outcome)";
    }));
    runtime.stop();
    EXPECT_EQ(bridge->actions(), std::vector{ActionOperation::reset});
}

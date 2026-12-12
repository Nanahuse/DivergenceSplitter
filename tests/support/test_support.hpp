#pragma once

#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "divergencesplitter/clock.hpp"
#include "divergencesplitter/frame.hpp"
#include "divergencesplitter/livesplit/bridge_client.hpp"

namespace divergencesplitter::test {

class ManualTimeProvider final : public TimeProvider {
public:
    [[nodiscard]] MonotonicTime now() const override { return value_; }
    void set(std::int64_t nanoseconds) { value_.nanoseconds = nanoseconds; }
    void advance(std::chrono::nanoseconds amount) { value_.nanoseconds += amount.count(); }

private:
    MonotonicTime value_{};
};

class FakeBridgeClient final : public BridgeClient {
public:
    explicit FakeBridgeClient(BridgeSnapshot initial) : current_(std::move(initial)) {}

    void wait_until_ready(std::chrono::milliseconds) override {}
    [[nodiscard]] bool is_ready() const override {
        std::scoped_lock lock{mutex_};
        return ready_;
    }
    [[nodiscard]] std::uint32_t session_id() const override {
        std::scoped_lock lock{mutex_};
        return current_.session_id;
    }
    [[nodiscard]] BridgeSnapshot synchronize() override {
        {
            std::scoped_lock lock{mutex_};
            ++sync_count_;
        }
        return on_synchronize ? on_synchronize() : snapshot();
    }
    [[nodiscard]] std::optional<BridgeEvent> next_event(std::chrono::milliseconds) override {
        std::scoped_lock lock{mutex_};
        if (events_.empty()) {
            return std::nullopt;
        }
        const auto event = events_.front();
        events_.pop_front();
        return event;
    }
    [[nodiscard]] std::uint64_t dropped_event_count() const override {
        std::scoped_lock lock{mutex_};
        return dropped_;
    }
    [[nodiscard]] BridgeControlResult execute(ActionOperation operation) override {
        {
            std::scoped_lock lock{mutex_};
            actions_.push_back(operation);
        }
        if (on_execute) {
            return on_execute(operation);
        }
        return BridgeControlResult{BridgeControlStatus::ok, {}};
    }
    void close() noexcept override {
        if (on_close) {
            on_close();
        }
        std::scoped_lock lock{mutex_};
        ready_ = false;
        closed_ = true;
    }
    void reopen() override {
        if (on_reopen) {
            on_reopen();
        }
        std::scoped_lock lock{mutex_};
        ready_ = true;
        closed_ = false;
        ++reopen_count_;
    }

    void set_snapshot(BridgeSnapshot snapshot) {
        std::scoped_lock lock{mutex_};
        current_ = std::move(snapshot);
    }
    [[nodiscard]] BridgeSnapshot snapshot() const {
        std::scoped_lock lock{mutex_};
        return current_;
    }
    [[nodiscard]] std::vector<ActionOperation> actions() const {
        std::scoped_lock lock{mutex_};
        return actions_;
    }
    void push_event(BridgeEvent event) {
        std::scoped_lock lock{mutex_};
        events_.push_back(std::move(event));
    }
    [[nodiscard]] std::uint64_t sync_count() const {
        std::scoped_lock lock{mutex_};
        return sync_count_;
    }
    void set_dropped(std::uint64_t value) {
        std::scoped_lock lock{mutex_};
        dropped_ = value;
    }
    void set_ready(bool value) {
        std::scoped_lock lock{mutex_};
        if (closed_ && value) {
            return;
        }
        ready_ = value;
    }
    [[nodiscard]] std::uint64_t reopen_count() const {
        std::scoped_lock lock{mutex_};
        return reopen_count_;
    }

    std::function<BridgeControlResult(ActionOperation)> on_execute;
    std::function<BridgeSnapshot()> on_synchronize;
    std::function<void()> on_reopen;
    std::function<void()> on_close;

private:
    mutable std::mutex mutex_;
    BridgeSnapshot current_;
    bool ready_{true};
    bool closed_{false};
    std::uint64_t reopen_count_{};
    std::uint64_t sync_count_{};
    std::uint64_t dropped_{};
    std::deque<BridgeEvent> events_;
    std::vector<ActionOperation> actions_;
};

[[nodiscard]] cv::Mat solid(int width, int height, int gray);
[[nodiscard]] BridgeSnapshot make_snapshot(
    TimerPhase phase,
    std::int32_t split_index,
    std::int32_t split_count,
    std::uint64_t revision = 1,
    std::uint32_t session_id = 1
);
[[nodiscard]] FrameContext make_context(
    const cv::Mat& image,
    ManualTimeProvider& time
);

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

// A gate for lifecycle callbacks. The gate owns its synchronization state and
// is shared with the callback, so a fixture can release it even when a
// timed-out helper thread has to be detached and outlives the test body.
class CallbackGate {
public:
    void enter_and_wait() {
        std::unique_lock lock{mutex_};
        entered_ = true;
        changed_.notify_all();
        changed_.wait(lock, [this] { return released_; });
    }

    [[nodiscard]] bool wait_entered(std::chrono::milliseconds timeout) {
        std::unique_lock lock{mutex_};
        return changed_.wait_for(lock, timeout, [this] { return entered_; });
    }

    void release() {
        {
            std::scoped_lock lock{mutex_};
            released_ = true;
        }
        changed_.notify_all();
    }

private:
    std::mutex mutex_;
    std::condition_variable changed_;
    bool entered_{};
    bool released_{};
};

// Keeps a callback target alive while an early test exit releases its blocked
// callback and joins the worker from the owning test thread. This matters for
// targets whose destructors skip a self-join when they run on their worker.
template <typename Target>
class StopOnExit {
public:
    StopOnExit(std::shared_ptr<Target> target, std::shared_ptr<CallbackGate> gate)
        : target_(std::move(target)), gate_(std::move(gate)) {}
    ~StopOnExit() {
        gate_->release();
        if (!disarmed_) {
            target_->stop();
        }
    }

    StopOnExit(const StopOnExit&) = delete;
    StopOnExit& operator=(const StopOnExit&) = delete;

    // A helper thread that owns its own reference to the target has taken over
    // cleanup. Skip the destructor stop() call so a watchdog failure can report
    // and unwind without making another potentially blocking lifecycle call.
    void disarm() noexcept { disarmed_ = true; }

private:
    std::shared_ptr<Target> target_;
    std::shared_ptr<CallbackGate> gate_;
    bool disarmed_{};
};

// Runs a possibly blocking observation on a separate thread. If the target
// holds a state mutex across join(), this watchdog releases the callback gate
// without taking that mutex, allowing cleanup and the observer to finish.
template <typename Predicate>
bool observe_before_gate_release(
    CallbackGate& gate,
    Predicate predicate,
    std::chrono::milliseconds timeout = std::chrono::seconds{2}
) {
    auto completed = std::make_shared<std::atomic_bool>(false);
    auto observed = std::make_shared<std::atomic_bool>(false);
    auto closed = std::make_shared<std::atomic_bool>(false);
    std::thread observer{
        [predicate = std::move(predicate), completed, observed, closed, timeout]() mutable {
            try {
                observed->store(wait_until([&] {
                    if (closed->load()) {
                        return false;
                    }
                    return predicate() && !closed->load();
                }, timeout));
            } catch (...) {
                observed->store(false);
            }
            completed->store(true);
        }
    };

    if (!wait_until([&] { return completed->load(); }, timeout + std::chrono::seconds{1})) {
        closed->store(true);
        gate.release();
        observer.detach();
        return false;
    }
    gate.release();
    observer.join();
    return observed->load();
}

}  // namespace divergencesplitter::test

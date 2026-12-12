#pragma once

#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>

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

// Releases a shared callback gate on every exit path so a worker blocked in a
// callback can never outlive the test body that owns it.
class GateRelease {
public:
    explicit GateRelease(std::shared_ptr<CallbackGate> gate) : gate_(std::move(gate)) {}
    ~GateRelease() { gate_->release(); }

    GateRelease(const GateRelease&) = delete;
    GateRelease& operator=(const GateRelease&) = delete;

private:
    std::shared_ptr<CallbackGate> gate_;
};

}  // namespace divergencesplitter::test

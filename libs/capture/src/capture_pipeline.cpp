#include "divergencesplitter/capture/capture_pipeline.hpp"

#include <chrono>
#include <stdexcept>

namespace divergencesplitter {

CapturePipeline::CapturePipeline(
    std::unique_ptr<FrameSource> source,
    FrameNormalizer normalizer,
    FrameSink frame_sink,
    ErrorSink error_sink,
    std::shared_ptr<TimeProvider> time_provider,
    ThreadLauncher thread_launcher
)
    : source_(std::move(source)),
      normalizer_(std::move(normalizer)),
      frame_sink_(std::move(frame_sink)),
      error_sink_(std::move(error_sink)),
      time_provider_(time_provider ? std::move(time_provider) : std::make_shared<SteadyTimeProvider>()),
      thread_launcher_(std::move(thread_launcher)) {
    if (!source_) {
        throw std::invalid_argument("frame source must not be null");
    }
    if (!frame_sink_) {
        throw std::invalid_argument("frame sink must not be null");
    }
}

CapturePipeline::~CapturePipeline() {
    stop();
}

void CapturePipeline::start() {
    std::uint64_t observed_stop_generation{};
    {
        std::scoped_lock lock{mutex_};
        if (worker_thread_id_ == std::this_thread::get_id()) {
            if (!running_ && !stopping_ && !stop_requested_) {
                // Callbacks run on the worker thread. Record the restart here
                // instead of waiting for lifecycle_mutex_, which a concurrent
                // start() or stop() may hold while it joins this thread.
                restart_requested_ = true;
            }
            return;
        }
        if (running_ || stopping_) {
            return;
        }
        observed_stop_generation = stop_generation_;
    }
    std::scoped_lock lifecycle{lifecycle_mutex_};
    std::thread previous;
    {
        std::scoped_lock lock{mutex_};
        if (running_ || stopping_ || stop_generation_ != observed_stop_generation) {
            return;
        }
        stop_requested_ = false;
        restart_requested_ = false;
        running_ = true;
        previous = std::move(thread_);
    }
    if (previous.joinable()) {
        previous.join();
    }
    {
        // A callback on the previous worker may have requested stop() while
        // this call waited for it to finish. The stop owns the cleanup, so
        // roll back the reservation instead of launching a second worker.
        std::scoped_lock lock{mutex_};
        if (stop_generation_ != observed_stop_generation || stopping_ || stop_requested_) {
            running_ = false;
            stopping_ = false;
            return;
        }
    }
    try {
        std::scoped_lock lock{mutex_};
        thread_ = launch_worker([this] { run(); });
        worker_thread_id_ = thread_.get_id();
    } catch (const std::exception& error) {
        std::scoped_lock lock{mutex_};
        running_ = false;
        worker_thread_id_ = {};
        last_error_ = error.what();
        throw;
    } catch (...) {
        std::scoped_lock lock{mutex_};
        running_ = false;
        worker_thread_id_ = {};
        last_error_ = "failed to start capture";
        throw;
    }
}

void CapturePipeline::stop() {
    bool on_worker = false;
    {
        std::scoped_lock lock{mutex_};
        // A callback may call stop() from the worker thread. Taking
        // lifecycle_mutex_ there can deadlock with an external stop() that
        // holds it while joining this worker, and moving thread_ into a local
        // would self-join (terminating the process during unwinding). Publish
        // the stop request here and leave the handle for an external join.
        on_worker = worker_thread_id_ == std::this_thread::get_id();
        if (on_worker) {
            stopping_ = true;
            ++stop_generation_;
            stop_requested_ = true;
            restart_requested_ = false;
        }
    }
    if (on_worker) {
        cv_.notify_all();
        return;
    }

    std::scoped_lock lifecycle{lifecycle_mutex_};
    std::thread previous;
    {
        std::scoped_lock lock{mutex_};
        stopping_ = true;
        ++stop_generation_;
        stop_requested_ = true;
        restart_requested_ = false;
        previous = std::move(thread_);
    }
    cv_.notify_all();
    if (previous.joinable()) {
        previous.join();
    }
    {
        std::scoped_lock lock{mutex_};
        stopping_ = false;
        running_ = false;
        worker_thread_id_ = {};
    }
}

CaptureStats CapturePipeline::stats() const {
    std::scoped_lock lock{mutex_};
    return CaptureStats{
        frames_captured_,
        frames_published_,
        measured_fps_,
        last_error_,
        running_ && !stop_requested_,
    };
}

std::shared_ptr<const cv::Mat> CapturePipeline::latest_preview() const {
    std::scoped_lock lock{mutex_};
    return latest_preview_;
}

std::string CapturePipeline::source_description() const {
    return source_ ? source_->describe() : std::string{};
}

void CapturePipeline::publish_error(const std::string& message) {
    if (error_sink_) {
        error_sink_(message);
    }
}

void CapturePipeline::run() {
    std::string error;
    bool source_open = false;
    try {
        auto last_fps_at = std::chrono::steady_clock::now();
        std::uint64_t frames_since_sample = 0;
        while (true) {
            {
                std::scoped_lock lock{mutex_};
                if (stop_requested_) {
                    break;
                }
            }
            if (!source_open) {
                try {
                    source_->open();
                    source_open = true;
                } catch (const FrameSourceError& source_error) {
                    {
                        std::scoped_lock lock{mutex_};
                        if (stop_requested_) {
                            break;
                        }
                    }
                    if (source_error.retryable()) {
                        std::unique_lock lock{mutex_};
                        cv_.wait_for(lock, std::chrono::milliseconds{100}, [this] { return stop_requested_; });
                        continue;
                    }
                    throw;
                }
            }
            try {
                MonotonicTime captured_at;
                cv::Mat image = source_->read(captured_at);
                if (image.empty()) {
                    // A bounded read timeout is normal for live network sources.
                    // Keep the receiver and let the SDK reconnect automatically.
                    continue;
                }
                cv::Mat normalized = normalizer_.normalize(image);
                auto now = time_provider_->now();
                auto shared = std::make_shared<SharedFrameEvaluation>(
                    SharedFrameEvaluation{Frame{normalized, captured_at}, now, {}}
                );
                {
                    std::scoped_lock lock{mutex_};
                    if (stop_requested_) {
                        break;
                    }
                    latest_preview_ =
                        std::make_shared<const cv::Mat>(normalized.clone());
                    ++frames_captured_;
                    ++frames_published_;
                    ++frames_since_sample;
                    const auto sample_now = std::chrono::steady_clock::now();
                    const auto elapsed = std::chrono::duration<double>(sample_now - last_fps_at);
                    if (elapsed.count() >= 1.0) {
                        measured_fps_ =
                            static_cast<double>(frames_since_sample) / elapsed.count();
                        frames_since_sample = 0;
                        last_fps_at = sample_now;
                    }
                }
                if (frame_sink_) {
                    frame_sink_(std::move(shared));
                }
            } catch (const FrameSourceError& source_error) {
                source_open = false;
                source_->close();
                {
                    std::scoped_lock lock{mutex_};
                    if (stop_requested_) {
                        break;
                    }
                }
                if (source_error.retryable()) {
                    std::unique_lock lock{mutex_};
                    cv_.wait_for(lock, std::chrono::milliseconds{100}, [this] { return stop_requested_; });
                    continue;
                }
                throw;
            }
        }
    } catch (const std::exception& failure) {
        error = failure.what();
    } catch (...) {
        error = "unknown capture failure";
    }

    source_->close();
    {
        std::scoped_lock lock{mutex_};
        running_ = false;
        if (!error.empty()) {
            last_error_ = error;
        }
    }
    cv_.notify_all();
    if (!error.empty()) {
        publish_error(error);
    }

    std::thread replaced;
    while (true) {
        std::string restart_launch_error;
        bool restart_attempted = false;
        bool launched_restart = false;
        {
            std::scoped_lock lock{mutex_};
            if (restart_requested_ && !stopping_ && !stop_requested_ &&
                thread_.joinable() && thread_.get_id() == std::this_thread::get_id()) {
                restart_requested_ = false;
                replaced = std::move(thread_);
                restart_attempted = true;
                try {
                    // Launch while holding the lock so stop() cannot observe the
                    // transferred handle gap and return before this worker is
                    // either replaced or restored.
                    thread_ = launch_worker([this] { run(); });
                    worker_thread_id_ = thread_.get_id();
                    running_ = true;
                    launched_restart = true;
                } catch (const std::exception& error) {
                    // Restore this worker's handle so stop()/the destructor still
                    // joins it, and restore the stopped capture state.
                    thread_ = std::move(replaced);
                    running_ = false;
                    restart_launch_error = error.what();
                    last_error_ = restart_launch_error;
                } catch (...) {
                    thread_ = std::move(replaced);
                    running_ = false;
                    restart_launch_error = "failed to restart capture";
                    last_error_ = restart_launch_error;
                }
            } else {
                restart_requested_ = false;
                if (worker_thread_id_ == std::this_thread::get_id()) {
                    // An external stop may already have moved this worker's
                    // handle and still be joining it. Keep stopping_ set in
                    // that case so a concurrent start() cannot open the source
                    // before that shutdown completes.
                    const bool owns_worker_handle =
                        thread_.joinable() && thread_.get_id() == std::this_thread::get_id();
                    worker_thread_id_ = {};
                    // A worker-side stop returns without joining; leave the
                    // handle in thread_ for an external join but converge to
                    // the same stopped state an external stop produces.
                    if (owns_worker_handle) {
                        stopping_ = false;
                    }
                }
            }
        }
        if (!restart_attempted) {
            break;
        }

        if (launched_restart) {
            if (replaced.joinable()) {
                replaced.detach();
            }
            break;
        }

        // The error sink runs on this worker. A start() from that callback sets
        // restart_requested_, so publish first and loop to consume the retry.
        publish_error(restart_launch_error);
    }
}

std::thread CapturePipeline::launch_worker(std::function<void()> entry) {
    if (thread_launcher_) {
        return thread_launcher_(std::move(entry));
    }
    return std::thread(std::move(entry));
}

}  // namespace divergencesplitter

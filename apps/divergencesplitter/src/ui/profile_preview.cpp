#include "profile_preview.hpp"

#include <chrono>

namespace divergencesplitter::ui {
namespace {
SourceConfiguration input_identity(SourceConfiguration source) {
    std::visit([](auto& value) { value.transform = {}; }, source);
    return source;
}
}  // namespace

ProfilePreview::ProfilePreview(SourceFactory factory) : factory_(std::move(factory)) {}
ProfilePreview::~ProfilePreview() { stop(); }

void ProfilePreview::configure(const SourceConfiguration& source) {
    std::scoped_lock lock{mutex_};
    if (requested_ == source) return;
    const bool input_changed =
        !requested_.has_value() || input_identity(*requested_) != input_identity(source);
    requested_ = source;
    ++source_revision_;
    if (input_changed) {
        ++input_revision_;
        snapshot_ = {};
        snapshot_.revision = ++publication_revision_;
    }
    stopping_ = false;
    if (!thread_.joinable()) thread_ = std::thread(&ProfilePreview::run, this);
    cv_.notify_all();
}

void ProfilePreview::stop() {
    {
        std::scoped_lock lock{mutex_};
        stopping_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
    std::scoped_lock lock{mutex_};
    requested_.reset();
    snapshot_ = {};
    snapshot_.revision = ++publication_revision_;
}

ProfilePreviewSnapshot ProfilePreview::snapshot() const {
    std::scoped_lock lock{mutex_};
    return snapshot_;
}

std::uint64_t ProfilePreview::snapshot_revision() const {
    std::scoped_lock lock{mutex_};
    return snapshot_.revision;
}

void ProfilePreview::run() {
    using namespace std::chrono;
    constexpr auto kPreviewInterval = milliseconds{100};
    std::unique_ptr<FrameSource> source;
    cv::Mat latest_frame;
    std::optional<SourceConfiguration> identity;
    auto next_preview = steady_clock::now();
    auto sample_started = next_preview;
    std::uint64_t frames{};
    double fps{};
    std::uint64_t last_published_source_revision{};
    while (true) {
        SourceConfiguration requested;
        std::uint64_t source_revision;
        std::uint64_t input_revision;
        {
            std::scoped_lock lock{mutex_};
            if (stopping_) break;
            requested = *requested_;
            source_revision = source_revision_;
            input_revision = input_revision_;
        }
        try {
            const auto next_identity = input_identity(requested);
            if (!source || identity != next_identity) {
                if (source) source->close();
                source.reset();
                latest_frame.release();
                source = factory_(requested);
                if (!source) throw std::runtime_error("preview source is unavailable");
                source->open();
                identity = next_identity;
                frames = 0;
                fps = 0;
                sample_started = steady_clock::now();
            }
            MonotonicTime captured_at;
            const cv::Mat received = source->read(captured_at);
            const auto now = steady_clock::now();
            if (!received.empty()) {
                latest_frame = received;
                ++frames;
            } else if (latest_frame.empty() || last_published_source_revision == source_revision) {
                std::unique_lock lock{mutex_};
                cv_.wait_for(lock, milliseconds{10}, [&] {
                    return stopping_ || source_revision_ != source_revision;
                });
                continue;
            }
            const auto elapsed = duration<double>(now - sample_started).count();
            if (elapsed >= 1.0) {
                fps = static_cast<double>(frames) / elapsed;
                frames = 0;
                sample_started = now;
            }
            if (now < next_preview) {
                // Keep reading while the publication slot is pending. Parking
                // here would suspend acquisition and let paced sources such
                // as video files fall behind their recorded frame rate.
                continue;
            }
            ProfilePreviewSnapshot result;
            result.input = source->opened_format();
            if (result.input.width <= 0) result.input.width = latest_frame.cols;
            if (result.input.height <= 0) result.input.height = latest_frame.rows;
            result.measured_fps = fps;
            try {
                auto normalizer = std::visit([](const auto& value) {
                    return create_frame_normalizer(value.transform);
                }, requested);
                result.image = normalizer.normalize(latest_frame);
            } catch (const std::exception& error) {
                result.error = error.what();
            }
            std::scoped_lock lock{mutex_};
            // A transform edit while the frame is being normalized must not
            // discard the result: the input itself is still current, and the
            // next slot will publish the newer transform.
            if (!stopping_ && input_revision_ == input_revision) {
                result.revision = ++publication_revision_;
                snapshot_ = std::move(result);
                last_published_source_revision = source_revision;
                next_preview = steady_clock::now() + kPreviewInterval;
            }
        } catch (const std::exception& error) {
            if (source) source->close();
            source.reset();
            latest_frame.release();
            identity.reset();
            std::unique_lock lock{mutex_};
            if (!stopping_ && input_revision_ == input_revision) {
                snapshot_ = {};
                snapshot_.revision = ++publication_revision_;
                snapshot_.error = error.what();
            }
            cv_.wait(lock, [&] { return stopping_ || source_revision_ != source_revision; });
        }
    }
    if (source) source->close();
}

}  // namespace divergencesplitter::ui

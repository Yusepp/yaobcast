#include "engine.hpp"

#include <algorithm>
#include <atomic>
#include <exception>
#include <memory>
#include <stdexcept>

#include "devices.hpp"
#include "pipeline.hpp"
#include "platform/full_frame_rate.hpp"
#include "platform/virtual_camera.hpp"
#include "sdl.hpp"

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

namespace {

double ms_since(Clock::time_point t) {
    return std::chrono::duration<double, std::milli>(Clock::now() - t).count();
}

// ---------------------------------------------------------------- sources

class CameraSource {
public:
    CameraSource(SDL_CameraID id, const SDL_CameraSpec& spec) : camera_(SDL_OpenCamera(id, &spec)) {
        if (!camera_) throw_sdl_error("Cannot open the camera: ");
    }

    // Returns false when no new frame is ready.
    bool read(Frame& out) {
        if (int(SDL_GetCameraPermissionState(camera_.get())) < 0)
            throw std::runtime_error("Camera access was denied.");

        // Skip frames that queued up, so delay never grows.
        Picture newest = next();
        if (!newest) return false;
        while (Picture newer = next()) newest = std::move(newer);

        if (newest->format != SDL_PIXELFORMAT_MJPG) {
            convert_surface(*newest, out);
            return true;
        }
        try {
            // For MJPG, SDL stores the size of the data in `pitch`.
            decode_jpeg(static_cast<const uint8_t*>(newest->pixels), size_t(newest->pitch), out);
            return true;
        } catch (const std::runtime_error&) {
            return false;  // One broken frame on the cable is normal.
        }
    }

private:
    struct Release {
        SDL_Camera* camera;
        void operator()(SDL_Surface* s) const { SDL_ReleaseCameraFrame(camera, s); }
    };
    using Picture = std::unique_ptr<SDL_Surface, Release>;

    Picture next() {
        return {SDL_AcquireCameraFrame(camera_.get(), nullptr), Release{camera_.get()}};
    }

    Owned<SDL_Camera, SDL_CloseCamera> camera_;
};

class StillSource {
public:
    StillSource(Frame still, double fps) : still_(std::move(still)), period_(1000.0 / fps) {}

    bool read(Frame& out) {
        if (ms_since(last_) < period_) return false;
        last_ = Clock::now();
        out = still_;
        return true;
    }

private:
    Frame still_;
    double period_;
    Clock::time_point last_{};
};

// Reads a source on its own thread.
class Capture {
public:
    template <class Source>
    explicit Capture(Source& source)
        : thread_([this, &source](std::stop_token stop) {
              const SdlThread cleanup;
              SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_HIGH);
              try {
                  for (Frame frame; !stop.stop_requested();) {
                      if (source.read(frame)) {
                          latest_.put(frame);
                          count_++;
                      } else {
                          SDL_Delay(1);
                      }
                  }
              } catch (...) {
                  error_ = std::current_exception();
                  failed_ = true;
              }
          }) {}

    // Waits a moment for a new frame. Throws what the source threw.
    bool take(Frame& frame, std::stop_token stop) {
        if (failed_) std::rethrow_exception(error_);
        return latest_.take(frame, std::move(stop), 100ms);
    }
    int take_count() { return count_.exchange(0); }  // frames since the last call

private:
    LatestFrame latest_;
    std::atomic<int> count_{0};
    std::atomic<bool> failed_{false};
    std::exception_ptr error_;  // written before `failed_`, read after it
    std::jthread thread_;       // last member: it must stop before the others go away
};

// ---------------------------------------------------------------- output

// The virtual camera. After an error it tries again every few seconds, because the user may be
// installing it at this moment.
class Output {
public:
    void write(const Frame& frame, double fps) {
        if (!camera_ && Clock::now() < next_try_) return;
        try {
            if (!camera_) camera_ = std::make_unique<VirtualCamera>(frame.w, frame.h, fps);
            camera_->write(frame);
            error_.clear();
        } catch (const std::exception& e) {
            camera_.reset();
            error_ = e.what();
            next_try_ = Clock::now() + 3s;
        }
    }
    std::string name() const { return camera_ ? camera_->name() : ""; }
    const std::string& error() const { return error_; }

private:
    std::unique_ptr<VirtualCamera> camera_;
    std::string error_;
    Clock::time_point next_try_{};
};

// Frame rates and time per frame, as averages of about one second.
struct Meter {
    double fps = 0, ms = 0, camera_fps = 0;

    void add(double frame_ms, Capture& capture) {
        count_++;
        busy_ += frame_ms;
        const double window = ms_since(begin_);
        if (window < 1000) return;
        fps = count_ * 1000.0 / window;
        ms = busy_ / count_;
        camera_fps = capture.take_count() * 1000.0 / window;
        count_ = 0;
        busy_ = 0;
        begin_ = Clock::now();
    }

private:
    int count_ = 0;
    double busy_ = 0;
    Clock::time_point begin_ = Clock::now();
};

}  // namespace

// ---------------------------------------------------------------- LatestFrame

void LatestFrame::put(Frame& frame) {
    {
        std::scoped_lock lock(mutex_);
        std::swap(frame_, frame);
        fresh_ = true;
    }
    ready_.notify_one();
}

bool LatestFrame::take(Frame& frame, std::stop_token stop, std::chrono::milliseconds wait) {
    std::unique_lock lock(mutex_);
    if (!ready_.wait_for(lock, stop, wait, [&] { return fresh_; })) return false;
    std::swap(frame_, frame);
    fresh_ = false;
    return true;
}

// ---------------------------------------------------------------- Engine

// Runs `work(stop_token)` on the worker thread and shows its error.
template <class Work>
void Engine::launch(Work work) {
    stop();
    {
        std::scoped_lock lock(mutex_);
        status_ = {};
        status_.message = "Starting the camera...";
    }
    worker_ = std::jthread([this, work = std::move(work)](std::stop_token stop) mutable {
        const SdlThread cleanup;
        try {
            work(stop);
        } catch (const std::exception& e) {
            std::scoped_lock lock(mutex_);
            status_ = {};
            status_.message = e.what();
        }
    });
}

void Engine::start(SDL_CameraID id, const SDL_CameraSpec& spec, std::string name) {
    launch([this, id, spec, name = std::move(name)](std::stop_token stop) {
        CameraSource source(id, spec);
        const double fps = frame_rate(spec);
        run(stop, source, fps > 0 ? std::clamp(fps, 1.0, 240.0) : 30.0, name);
    });
}

void Engine::start(Frame still) {
    launch([this, still = std::move(still)](std::stop_token stop) mutable {
        StillSource source(std::move(still), 30.0);
        run(stop, source, 30.0, "");
    });
}

template <class Source>
void Engine::run(std::stop_token stop, Source& source, double fps, const std::string& camera_name) {
    Pipeline pipeline(rt_);
    Output output;
    std::unique_ptr<FullFrameRate> full_rate;
    Frame frame;
    Capture capture(source);
    Meter meter;
    SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_HIGH);

    auto last_frame = Clock::now();
    while (!stop.stop_requested()) {
        if (!capture.take(frame, stop)) {
            if (ms_since(last_frame) > 5000) {
                std::scoped_lock lock(mutex_);
                status_.message = "The camera sends no pictures. Another program may be using it.";
            }
            continue;
        }
        last_frame = Clock::now();

        // Settings can change at any time, so each frame uses its own copy.
        Settings s;
        {
            std::scoped_lock lock(mutex_);
            s = settings_;
        }
        if (!s.full_rate)
            full_rate.reset();
        else if (!full_rate && !camera_name.empty())
            full_rate = std::make_unique<FullFrameRate>(camera_name);

        const Frame& result = pipeline.process(frame, s, fps);
        output.write(result, fps);
        meter.add(ms_since(last_frame), capture);
        publish(result, {.message = "",
                         .output = output.name(),
                         .output_error = output.error(),
                         .warning = pipeline.warning(),
                         .model = pipeline.model(),
                         .w = result.w,
                         .h = result.h,
                         .fps = meter.fps,
                         .ms = meter.ms,
                         .camera_fps = meter.camera_fps});
    }
}

// The window gets a copy of a frame only after it took the one before.
void Engine::publish(const Frame& result, Status status) {
    {
        std::scoped_lock lock(mutex_);
        status_ = std::move(status);
        if (preview_ready_) return;
        preview_ = result;
        preview_ready_ = true;
    }
    SDL_Event event{};
    event.type = event_;
    SDL_PushEvent(&event);
}

void Engine::set(const Settings& s) {
    std::scoped_lock lock(mutex_);
    settings_ = s;
}

Status Engine::status() const {
    std::scoped_lock lock(mutex_);
    return status_;
}

bool Engine::take_preview(Frame& out) {
    std::scoped_lock lock(mutex_);
    if (!preview_ready_) return false;
    std::swap(out, preview_);
    preview_ready_ = false;
    return true;
}

#pragma once
#include <SDL3/SDL.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

#include "image.hpp"
#include "settings.hpp"
#include "vision.hpp"

struct Status {
    std::string message;       // what is wrong with the camera, if anything
    std::string output;        // name of the virtual camera
    std::string output_error;  // why there is no virtual camera
    std::string warning;       // what is wrong with the background picture
    std::string model;
    int w = 0, h = 0;
    double fps = 0, ms = 0;  // ms per frame, for the effects and the output
    double camera_fps = 0;   // what the camera really sends
};

// Hands the newest frame from one thread to another. Older frames are dropped, so delay never
// grows. Frames are swapped and not copied, so three buffers go around without new memory.
class LatestFrame {
public:
    void put(Frame& frame);
    // Waits up to `wait`. Returns false when there is no new frame.
    bool take(Frame& frame, std::stop_token stop, std::chrono::milliseconds wait);

private:
    std::mutex mutex_;
    std::condition_variable_any ready_;
    Frame frame_;
    bool fresh_ = false;
};

// Camera, effects and virtual camera. One thread captures and decodes. A second thread runs the
// effects and the output. So each of them has nearly one full frame period for a frame.
class Engine {
public:
    // Pushes an SDL event of type `frame_event` for each new preview frame.
    Engine(const Runtime& rt, Uint32 frame_event) : rt_(rt), event_(frame_event) {}

    void start(SDL_CameraID id, const SDL_CameraSpec& spec, std::string name);
    void start(Frame still);  // uses a picture in place of a camera
    void stop() { worker_ = {}; }

    void set(const Settings& s);
    Status status() const;
    // Returns true when a new preview frame was moved into `out`.
    bool take_preview(Frame& out);

private:
    template <class Work>
    void launch(Work work);
    template <class Source>
    void run(std::stop_token stop, Source& source, double fps, const std::string& camera_name);
    void publish(const Frame& result, Status status);

    const Runtime& rt_;
    const Uint32 event_;
    mutable std::mutex mutex_;  // for the next four
    Settings settings_;
    Status status_;
    Frame preview_;
    bool preview_ready_ = false;
    std::jthread worker_;  // last member: it must stop before the others go away
};

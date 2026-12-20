#pragma once
#include <SDL3/SDL.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "vision.hpp"

// All sound is mono, 48 kHz, float.
constexpr int kRate = 48000;

// One writer thread and one reader thread, without locks. The writer never waits, so when nobody
// reads, old sound is overwritten. The reader then continues with the newest sound.
class AudioRing {
public:
    void write(const float* samples, size_t n);
    void read(float* samples, size_t n);  // gives silence when there is not enough sound

private:
    std::array<float, 65536> data_{};
    std::atomic<uint64_t> written_{0};
    // For the reader only. Positions count all samples since the start.
    uint64_t read_ = 0, last_end_ = 0;
    bool playing_ = false;
};

// Removes everything that is not speech.
class Denoiser {
public:
    static constexpr int kHop = 512;  // the output is one more hop late

    explicit Denoiser(const Runtime& rt);
    // Changes kHop samples in place. `strength` 0 keeps the sound, 1 removes all noise.
    void run(float* samples, float strength);

private:
    // The sound (index 0) and the memory of the model.
    struct State {
        std::vector<std::vector<float>> values;
        std::vector<Ort::Value> tensors;  // views of `values`
    };

    Ort::Session session_;
    std::vector<std::string> in_names_, out_names_;
    std::vector<const char*> in_, out_;  // the same names, as ONNX Runtime wants them
    State states_[2];                    // the output of one run is the input of the next
    int now_ = 0;
    std::array<float, kHop> dry_{};  // the hop before, without changes
};

struct MicStatus {
    std::string error;
    bool running = false;
    float in = 0, out = 0;  // peak levels, 0 to 1
};

// Microphone, noise removal and virtual microphone on one worker thread.
class MicEngine {
public:
    explicit MicEngine(const Runtime& rt) : rt_(rt) {}

    void start(SDL_AudioDeviceID id);
    void stop() { worker_ = {}; }
    void set_strength(float s) { strength_ = s; }
    MicStatus status() const;

private:
    void run(std::stop_token stop, SDL_AudioDeviceID id);
    void set_status(MicStatus status);

    const Runtime& rt_;
    std::atomic<float> strength_{1.0f};
    mutable std::mutex mutex_;
    MicStatus status_;
    std::jthread worker_;  // last member: it must stop before the others go away
};

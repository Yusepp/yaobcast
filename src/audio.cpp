#include "audio.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <stdexcept>

#include "platform/virtual_mic.hpp"
#include "sdl.hpp"

// ---------------------------------------------------------------- AudioRing

void AudioRing::write(const float* samples, size_t n) {
    const uint64_t w = written_.load(std::memory_order_relaxed);
    for (size_t i = 0; i < n; i++) data_[(w + i) % data_.size()] = samples[i];
    written_.store(w + n, std::memory_order_release);
}

void AudioRing::read(float* samples, size_t n) {
    const uint64_t w = written_.load(std::memory_order_acquire);
    const uint64_t target = std::max<size_t>(n, 512) + 512;  // how far the reader stays behind

    // Start, or jump to the newest sound when the reader is too late. After a pause, start only
    // when enough new sound is there.
    // ponytail: clock drift is corrected by one jump when 50 ms have piled up, at most every few
    // minutes. Use a resampler that follows the fill level if that click is ever heard.
    if (!playing_ || w - read_ > target + kRate / 20) {
        playing_ = w >= target && w - last_end_ >= (playing_ ? 0 : target);
        if (playing_) read_ = w - target;
    }
    if (!playing_ || w - read_ < n) {
        std::fill_n(samples, n, 0.0f);
        if (playing_) last_end_ = w;
        playing_ = false;
        return;
    }
    for (size_t i = 0; i < n; i++) samples[i] = data_[(read_ + i) % data_.size()];
    read_ += n;
}

// ---------------------------------------------------------------- Denoiser

Denoiser::Denoiser(const Runtime& rt) : session_(rt.load("noise", false, 1)) {
    const Ort::AllocatorWithDefaultOptions alloc;
    const auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    const size_t n = session_.GetInputCount();
    if (n != session_.GetOutputCount()) throw std::runtime_error("unexpected noise model");
    for (size_t i = 0; i < n; i++) {
        in_names_.emplace_back(session_.GetInputNameAllocated(i, alloc).get());
        out_names_.emplace_back(session_.GetOutputNameAllocated(i, alloc).get());
        const auto shape = session_.GetInputTypeInfo(i).GetTensorTypeAndShapeInfo().GetShape();
        size_t size = 1;
        for (const int64_t d : shape) size *= size_t(d);
        for (State& state : states_) {
            auto& values = state.values.emplace_back(size);
            state.tensors.push_back(Ort::Value::CreateTensor<float>(memory, values.data(), size,
                                                                    shape.data(), shape.size()));
        }
    }
    for (size_t i = 0; i < n; i++) {
        in_.push_back(in_names_[i].c_str());
        out_.push_back(out_names_[i].c_str());
    }
    if (n == 0 || states_[0].values[0].size() != size_t(kHop))
        throw std::runtime_error("unexpected noise model");
}

void Denoiser::run(float* samples, float strength) {
    State& before = states_[now_];
    now_ ^= 1;
    State& after = states_[now_];
    std::copy_n(samples, kHop, before.values[0].begin());
    session_.Run(Ort::RunOptions{nullptr}, in_.data(), before.tensors.data(), in_.size(),
                 out_.data(), after.tensors.data(), out_.size());

    float sum = 0;
    for (int i = 0; i < kHop; i++) {
        const float clean = after.values[0][i];
        const float dry = dry_[i];  // the same moment as the model's output
        dry_[i] = samples[i];
        samples[i] = std::clamp(dry + (clean - dry) * strength, -1.0f, 1.0f);
        sum += clean;
    }
    if (std::isfinite(sum)) return;
    // One bad value would stay in the model's memory for ever.
    for (auto& v : after.values) std::fill(v.begin(), v.end(), 0.0f);
    std::fill_n(samples, kHop, 0.0f);
}

// ---------------------------------------------------------------- MicEngine

void MicEngine::start(SDL_AudioDeviceID id) {
    stop();
    set_status({});
    worker_ = std::jthread([this, id](std::stop_token stop) {
        const SdlThread cleanup;
        SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_HIGH);
        while (!stop.stop_requested()) {
            try {
                run(stop, id);
            } catch (const std::exception& e) {
                set_status({.error = e.what()});
            }
            // Try again in three seconds: the sound server may be restarting.
            for (int i = 0; i < 30 && !stop.stop_requested(); i++) SDL_Delay(100);
        }
    });
}

void MicEngine::run(std::stop_token stop, SDL_AudioDeviceID id) {
    using Clock = std::chrono::steady_clock;
    constexpr int kSample = sizeof(float), kHopBytes = Denoiser::kHop * kSample;
    constexpr int kTooLate = kRate / 5 * kSample;

    Denoiser denoiser(rt_);
    VirtualMic output;
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "512");
    const SDL_AudioSpec spec{SDL_AUDIO_F32, 1, kRate};
    const Owned<SDL_AudioStream, SDL_DestroyAudioStream> input{
        SDL_OpenAudioDeviceStream(id, &spec, nullptr, nullptr)};
    if (!input || !SDL_ResumeAudioStreamDevice(input.get()))
        throw_sdl_error("Cannot open the microphone: ");

    std::array<float, Denoiser::kHop> hop;
    float in = 0, out = 0;
    auto peak = [&](float old) {  // the old peak fades away
        old *= 0.85f;
        for (const float v : hop) old = std::max(old, std::abs(v));
        return old;
    };

    auto last = Clock::now();
    while (!stop.stop_requested()) {
        output.check();

        // Wait until there is a full hop.
        const int ready = SDL_GetAudioStreamAvailable(input.get());
        if (ready < 0) throw_sdl_error("Microphone: ");
        if (ready < kHopBytes) {
            if (Clock::now() - last > std::chrono::seconds(3))
                throw std::runtime_error("The microphone sends no sound.");
            SDL_Delay(2);
            continue;
        }
        last = Clock::now();
        if (ready > kTooLate) {  // the computer was asleep or stuck
            SDL_ClearAudioStream(input.get());
            continue;
        }
        if (SDL_GetAudioStreamData(input.get(), hop.data(), kHopBytes) != kHopBytes) continue;

        in = peak(in);
        denoiser.run(hop.data(), strength_);
        out = peak(out);
        output.write(hop.data(), hop.size());
        set_status({.error = "", .running = true, .in = in, .out = out});
    }
}

void MicEngine::set_status(MicStatus status) {
    std::scoped_lock lock(mutex_);
    status_ = std::move(status);
}

MicStatus MicEngine::status() const {
    std::scoped_lock lock(mutex_);
    return status_;
}

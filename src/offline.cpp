// The commands that work on files: snapshot and denoise.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <thread>
#include <vector>

#include "app.hpp"
#include "audio.hpp"
#include "pipeline.hpp"
#include "sdl.hpp"
#ifdef _WIN32
#include <windows.h>
#endif

namespace {

// CPU time of all threads, in seconds. On Windows, std::clock() is the time on the wall.
double cpu_seconds() {
#ifdef _WIN32
    FILETIME created, ended, kernel, user;
    GetProcessTimes(GetCurrentProcess(), &created, &ended, &kernel, &user);
    auto ticks = [](const FILETIME& t) {
        return uint64_t(t.dwHighDateTime) << 32 | t.dwLowDateTime;
    };
    return 1e-7 * double(ticks(kernel) + ticks(user));
#else
    return double(std::clock()) / CLOCKS_PER_SEC;
#endif
}

void save_png(const Frame& f, const std::string& path) {
    const SdlSurface rgb{SDL_CreateSurface(f.w, f.h, SDL_PIXELFORMAT_XRGB8888)};
    if (!rgb ||
        !SDL_ConvertPixelsAndColorspace(f.w, f.h, SDL_PIXELFORMAT_IYUV,
                                        SDL_COLORSPACE_BT601_LIMITED, 0, f.y(), f.w, rgb->format,
                                        SDL_COLORSPACE_SRGB, 0, rgb->pixels, rgb->pitch) ||
        !SDL_SavePNG(rgb.get(), path.c_str()))
        throw_sdl_error();
}

// Reads any WAV file as mono, 48 kHz, float.
std::vector<float> load_wav(const std::string& path) {
    SDL_AudioSpec spec{};
    Uint8 *raw = nullptr, *mono = nullptr;
    Uint32 size = 0;
    int bytes = 0;
    if (!SDL_LoadWAV(path.c_str(), &spec, &raw, &size)) throw_sdl_error();
    const SdlMemory<Uint8> raw_owner{raw};
    const SDL_AudioSpec wanted{SDL_AUDIO_F32LE, 1, kRate};
    if (!SDL_ConvertAudioSamples(&spec, raw, int(size), &wanted, &mono, &bytes)) throw_sdl_error();
    const SdlMemory<Uint8> mono_owner{mono};
    std::vector<float> samples(size_t(bytes) / sizeof(float));
    std::memcpy(samples.data(), mono, samples.size() * sizeof(float));
    return samples;
}

void save_wav(const float* samples, size_t count, const std::string& path) {
    struct Header {
        char riff[4] = {'R', 'I', 'F', 'F'};
        uint32_t file_size;
        char wave[8] = {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '};
        uint32_t format_size = 16;
        uint16_t format = 3, channels = 1;  // 3 means float
        uint32_t rate = kRate, bytes_per_second = kRate * sizeof(float);
        uint16_t bytes_per_frame = sizeof(float), bits = 32;
        char data[4] = {'d', 'a', 't', 'a'};
        uint32_t data_size;
    };
    static_assert(sizeof(Header) == 44);

    const uint32_t size = uint32_t(count * sizeof(float));
    Header header;
    header.file_size = sizeof header - 8 + size;
    header.data_size = size;
    std::vector<char> file(sizeof header + size);
    std::memcpy(file.data(), &header, sizeof header);
    std::memcpy(file.data() + sizeof header, samples, size);
    if (!SDL_SaveFile(path.c_str(), file.data(), file.size())) throw_sdl_error();
}

}  // namespace

int run_snapshot(const std::string& in, const std::string& out, const Settings& s, double fps) {
    using Clock = std::chrono::steady_clock;
    auto ms = [](Clock::duration d) {
        return std::chrono::duration<double, std::milli>(d).count();
    };

    size_t size = 0;
    const SdlMemory<void> file{SDL_LoadFile(in.c_str(), &size)};
    if (!file) throw_sdl_error();
    const auto* bytes = static_cast<const uint8_t*>(file.get());
    const bool jpeg = is_jpeg(bytes, size);
    const Frame source = load_image(in);

    const Runtime runtime(SDL_GetBasePath());
    Pipeline pipeline(runtime);
    Frame frame;
    const Frame* result = nullptr;

    // Runs at the real frame rate. A CPU or GPU that rests between frames is slower than one at
    // full load. Ten seconds, because a GPU lowers its clock only after some seconds. Only the last
    // frames count, because by then the model choice is settled.
    constexpr int kMeasured = 90;
    const int frames = std::max(120, int(fps * 10));
    const auto period = std::chrono::microseconds(int(1e6 / fps));
    std::vector<double> decode, effects;
    double cpu = 0;
    auto next = Clock::now();
    for (int i = 0; i < frames; i++) {
        if (i == frames - kMeasured) {
            cpu = cpu_seconds();
            decode.clear();
            effects.clear();
        }
        next = std::max(next + period, Clock::now());
        std::this_thread::sleep_until(next);
        const auto begin = Clock::now();
        if (jpeg)
            decode_jpeg(bytes, size, frame);  // as a webcam needs it
        else
            frame = source;
        const auto decoded = Clock::now();
        result = &pipeline.process(frame, s, fps);
        decode.push_back(ms(decoded - begin));
        effects.push_back(ms(Clock::now() - decoded));
    }
    cpu = cpu_seconds() - cpu;

    std::sort(decode.begin(), decode.end());
    std::sort(effects.begin(), effects.end());
    std::printf(
        "%dx%d, model %s, decode %.1f ms + effects %.1f ms (99%%: %.1f ms), %.0f%% of one CPU "
        "core\n",
        result->w, result->h, pipeline.model().c_str(), decode[kMeasured / 2],
        effects[kMeasured / 2], effects[kMeasured - 2], 100.0 * cpu / (kMeasured / fps));
    save_png(*result, out);
    return 0;
}

int run_denoise(const std::string& in, const std::string& out) {
    constexpr size_t kHop = Denoiser::kHop;
    std::vector<float> samples = load_wav(in);
    const size_t length = samples.size();
    samples.resize((length / kHop + 2) * kHop);  // whole hops, and one more for the delay

    const Runtime runtime(SDL_GetBasePath());
    Denoiser denoiser(runtime);
    const double cpu = cpu_seconds();
    for (size_t i = 0; i < samples.size(); i += kHop) denoiser.run(&samples[i], 1);
    const double hops = double(samples.size() / kHop);
    std::printf("%.2f ms per block of %.1f ms\n", 1000.0 * (cpu_seconds() - cpu) / hops,
                1000.0 * kHop / kRate);

    save_wav(&samples[kHop], length, out);  // without the delay of the model
    return 0;
}

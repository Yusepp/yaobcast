#include "devices.hpp"

#include <algorithm>
#include <cmath>
#include <tuple>

#include "platform/virtual_mic.hpp"
#include "sdl.hpp"

namespace {
bool contains(const std::string& text, const char* part) {
    return text.find(part) != std::string::npos;
}
}  // namespace

std::vector<Camera> list_cameras() {
    std::vector<Camera> out;
    for (const SDL_CameraID id : sdl_list(SDL_GetCameras)) {
        const char* name = SDL_GetCameraName(id);
        Camera camera{id, name ? name : "Camera", {}};
        if (contains(camera.name, "Yaobcast")) continue;
        std::vector<SDL_CameraSpec> specs;
        for (const SDL_CameraSpec* spec :
             sdl_list([&](int* count) { return SDL_GetCameraSupportedFormats(id, count); }))
            specs.push_back(*spec);
        camera.modes = simple_modes(std::move(specs));
        out.push_back(std::move(camera));
    }
    return out;
}

std::vector<Microphone> list_microphones() {
    std::vector<Microphone> out;
    for (const SDL_AudioDeviceID id : sdl_list(SDL_GetAudioRecordingDevices)) {
        const char* name = SDL_GetAudioDeviceName(id);
        Microphone mic{id, name ? name : "Microphone"};
        if (contains(mic.name, "Yaobcast") || contains(mic.name, VirtualMic::public_name()))
            continue;
        out.push_back(std::move(mic));
    }
    return out;
}

double frame_rate(const SDL_CameraSpec& s) {
    return s.framerate_denominator ? double(s.framerate_numerator) / s.framerate_denominator : 0;
}

std::vector<CameraMode> simple_modes(std::vector<SDL_CameraSpec> all) {
    // SDL cannot convert 10-bit pictures.
    std::erase_if(all, [](const auto& s) { return s.format == SDL_PIXELFORMAT_P010; });

    // Leave out tiny and slow modes, unless the camera has nothing better.
    auto useless = [](const auto& s) { return s.height < 480 || frame_rate(s) < 23.9; };
    if (!std::all_of(all.begin(), all.end(), useless)) std::erase_if(all, useless);

    // Largest first, then fastest. Of equal modes, raw pictures are better and cheaper than JPEG.
    // The pixel format makes no difference for the user, because the output is the same.
    auto order = [](const SDL_CameraSpec& s) {
        return std::tuple(-s.width * s.height, -s.width, -std::lround(frame_rate(s)),
                          s.format == SDL_PIXELFORMAT_MJPG);
    };
    std::stable_sort(all.begin(), all.end(),
                     [&](const auto& a, const auto& b) { return order(a) < order(b); });

    std::vector<CameraMode> out;
    for (const SDL_CameraSpec& s : all) {
        const long fps = std::lround(frame_rate(s));
        if (!out.empty()) {
            const SDL_CameraSpec& last = out.back().spec;
            const bool same_size = last.width == s.width && last.height == s.height;
            if (same_size && (fps != 30 || std::lround(frame_rate(last)) == 30)) continue;
        }
        out.push_back({s, std::to_string(s.width) + " x " + std::to_string(s.height) + ", " +
                              std::to_string(fps) + " fps"});
    }
    return out;
}

int default_mode(const std::vector<CameraMode>& modes) {
    auto order = [](const CameraMode& m) {
        const double fps = frame_rate(m.spec);
        return std::tuple(fps >= 24, m.spec.height <= 1080, m.spec.width * m.spec.height, fps);
    };
    const auto best =
        std::max_element(modes.begin(), modes.end(),
                         [&](const auto& a, const auto& b) { return order(a) < order(b); });
    return int(best - modes.begin());
}

#pragma once
#include <SDL3/SDL.h>

#include <string>
#include <vector>

struct CameraMode {
    SDL_CameraSpec spec;
    std::string label;
};
struct Camera {
    SDL_CameraID id;
    std::string name;
    std::vector<CameraMode> modes;
};
struct Microphone {
    SDL_AudioDeviceID id;
    std::string name;
};

// Both lists leave out Yaobcast's own output. As an input it would be an endless loop.
std::vector<Camera> list_cameras();
std::vector<Microphone> list_microphones();

double frame_rate(const SDL_CameraSpec& spec);  // 0 when the camera does not say

// A camera can have a hundred modes. For each useful size, this keeps the fastest rate, and 30 fps
// if that is slower. The largest size comes first.
std::vector<CameraMode> simple_modes(std::vector<SDL_CameraSpec> all);
// The index of the largest fluid mode up to 1080p. 4K stays available in the list.
int default_mode(const std::vector<CameraMode>& modes);

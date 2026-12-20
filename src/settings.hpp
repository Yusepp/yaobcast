#pragma once
#include <string>

#include "vision.hpp"

enum class Background { Keep, Blur, Color, Picture };

// What the video effects do.
struct Settings {
    Background background = Background::Blur;
    float blur = 0.5f;
    float color[3] = {0.0f, 0.8f, 0.2f};
    std::string picture;
    bool track = false;
    float zoom = 1.4f;
    bool full_rate = true;   // keep the frame rate of the camera in dim light
    bool half_rate = false;  // on a CPU, update the mask on every second frame
    Device device = Device::Auto;
    Quality quality = Quality::Auto;
};

// Everything that the program remembers.
struct SavedSettings {
    Settings video;
    std::string camera, mode, mic;  // names, because the IDs change
    bool mic_on = false;
    float mic_strength = 1.0f;
};

// One "name=value" per line. Reading accepts any text: it limits numbers to their range and uses
// the default for what is missing or broken.
std::string to_text(const SavedSettings& settings);
SavedSettings from_text(const std::string& text);

SavedSettings load_settings();
void save_settings(const SavedSettings& settings);

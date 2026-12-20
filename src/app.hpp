#pragma once
#include <string>

#include "settings.hpp"

// What the command line can start. Each returns the exit code of the program, and throws
// std::exception on errors.

// The window. With `still`, a picture file takes the place of the camera. With `screenshot`, it
// saves a picture of itself after some seconds and closes.
int run_gui(const std::string& still, const std::string& screenshot);

// Runs the real effects on one picture without a window, and prints how long they take.
int run_snapshot(const std::string& in, const std::string& out, const Settings& s, double fps);

// Cleans a WAV file with the same code as the live microphone.
int run_denoise(const std::string& in, const std::string& out);

int run_selftest();

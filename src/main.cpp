#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <stdexcept>
#include <string>

#include "app.hpp"

namespace {

constexpr const char* kHelp =
    R"(yaobcast [--image FILE]           use a picture in place of a camera
yaobcast --image FILE --snapshot OUT.png [--remove | --background FILE] [--track] [--cpu]
         [--half-rate]
         [--quality 0..4]          0 automatic, 1 best, 4 low power
         [--fps N]
yaobcast --denoise IN.wav OUT.wav
yaobcast --selftest
yaobcast --version)";

int run(int argc, char** argv) {
    std::string image, snapshot, screenshot;
    Settings s;
    double fps = 30;
    for (int i = 1; i < argc; i++) {
        const std::string option = argv[i];
        auto value = [&] {
            if (i + 1 >= argc) throw std::runtime_error(option + " needs a value");
            return std::string(argv[++i]);
        };
        if (option == "--selftest") {
            return run_selftest();
        } else if (option == "--version") {
            std::puts("yaobcast " YAOBCAST_VERSION);
            return 0;
        } else if (option == "--denoise") {
            const std::string in = value();
            return run_denoise(in, value());
        } else if (option == "--image") {
            image = value();
        } else if (option == "--snapshot") {
            snapshot = value();
        } else if (option == "--screenshot") {
            screenshot = value();
        } else if (option == "--background") {
            s.picture = value();
            s.background = Background::Picture;
        } else if (option == "--remove") {
            s.background = Background::Color;
        } else if (option == "--track") {
            s.track = true;
        } else if (option == "--cpu") {
            s.device = Device::Cpu;
        } else if (option == "--half-rate") {
            s.half_rate = true;
        } else if (option == "--fps") {
            fps = std::clamp(std::atof(value().c_str()), 1.0, 240.0);
        } else if (option == "--quality") {
            s.quality = Quality(std::clamp(std::atoi(value().c_str()), 0, 4));
        } else {
            std::puts(kHelp);
            return option == "--help" ? 0 : 2;
        }
    }
    if (!snapshot.empty()) return run_snapshot(image, snapshot, s, fps);
    return run_gui(image, screenshot);
}

}  // namespace

int main(int argc, char** argv) {
    try {
        return run(argc, argv);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "yaobcast: %s\n", e.what());
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Yaobcast", e.what(), nullptr);
        return 1;
    }
}

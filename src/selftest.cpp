// Checks everything that needs no camera, microphone or display.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <thread>
#include <vector>

#include "app.hpp"
#include "audio.hpp"
#include "devices.hpp"
#include "engine.hpp"
#include "pipeline.hpp"
#include "sdl.hpp"

#ifdef _WIN32
void test_virtual_camera();  // in virtual_camera_windows.cpp
#endif

namespace {

using namespace std::chrono_literals;

void check(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(std::string("self-test failed: ") + what);
}

bool is_near(double a, double b, double distance) {
    return std::abs(a - b) <= distance;
}

Frame flat(int w, int h, float r, float g, float b) {
    Frame f;
    f.resize(w, h);
    fill(f, r, g, b);
    return f;
}

Mask flat_mask(uint8_t value) {
    return {64, 36, std::vector<uint8_t>(64 * 36, value)};
}

// ---------------------------------------------------------------- pictures

void test_scaling() {
    constexpr int kW = 64, kH = 36, kN = kW * kH;
    const Frame f = flat(640, 360, 0.8f, 0.3f, 0.1f);
    std::vector<float> rgb(3 * kN);
    to_rgb(f, kW, kH, &rgb[0], &rgb[kN], &rgb[2 * kN]);
    check(is_near(rgb[0], 0.8, 0.02) && is_near(rgb[kN], 0.3, 0.02) &&
              is_near(rgb[2 * kN], 0.1, 0.02),
          "colour round trip");

    Frame pattern = f, scaled = flat(640, 360, 0, 0, 0);
    for (int y = 0; y < f.h; y++)
        for (int x = 0; x < f.w; x++)
            pattern.y()[y * f.w + x] = uint8_t(16 + (x * 7 + y * 13) % 200);
    scale(pattern, {0, 0, 640, 360}, scaled);
    check(scaled.data == pattern.data, "scaling to the same size changes nothing");
}

void test_compositing() {
    const Frame person = flat(640, 360, 0.5f, 0.5f, 0.5f), blue = flat(640, 360, 0, 0, 1);
    Frame f = person;
    composite(f, person, blue, flat_mask(255));
    check(f.data == person.data, "full mask keeps the person");
    composite(f, person, blue, flat_mask(0));
    check(f.data == blue.data, "empty mask shows the background");

    // Half covered pixels of a grey person in a dark room, put in front of white.
    const Frame room = flat(640, 360, 0, 0, 0), white = flat(640, 360, 1, 1, 1);
    const Frame wanted = flat(640, 360, 0.75f, 0.75f, 0.75f);
    f = flat(640, 360, 0.25f, 0.25f, 0.25f);
    composite(f, room, white, flat_mask(128));
    check(is_near(f.data[0], wanted.data[0], 2), "old background leaves soft edges");

    blur_background(blue, flat_mask(0), 0.5f, f);
    for (size_t i = 0; i < f.data.size(); i++)
        check(is_near(f.data[i], blue.data[i], 1), "blur keeps a flat picture");
}

// Pure red, green and white as cameras send them, in every layout and colour system, must come out
// the same.
void test_camera_colours() {
    struct Colour {
        Uint32 rgb;
        int y, u, v;
    };
    constexpr Colour kColours[] = {
        {0xFF0000, 81, 90, 240}, {0x00FF00, 145, 54, 34}, {0xFFFFFF, 235, 128, 128}};
    struct Layout {
        SDL_PixelFormat format;
        int row;  // bytes
    };
    constexpr int kSize = 64;
    constexpr Layout kLayouts[] = {{SDL_PIXELFORMAT_NV12, kSize},
                                   {SDL_PIXELFORMAT_IYUV, kSize},
                                   {SDL_PIXELFORMAT_YUY2, 2 * kSize},
                                   {SDL_PIXELFORMAT_UYVY, 2 * kSize},
                                   {SDL_PIXELFORMAT_BGRA32, 4 * kSize}};
    constexpr SDL_Colorspace kSpaces[] = {SDL_COLORSPACE_BT709_LIMITED, SDL_COLORSPACE_BT709_FULL,
                                          SDL_COLORSPACE_BT601_LIMITED, SDL_COLORSPACE_JPEG};

    auto test = [](const Layout& layout, SDL_Colorspace space, const Colour& colour) {
        if (!SDL_ISPIXELFORMAT_FOURCC(layout.format)) space = SDL_COLORSPACE_SRGB;
        const int pitch = layout.row + 64;  // longer than the picture, as on a Mac
        const std::vector<Uint32> plain(kSize * kSize, 0xFF000000u | colour.rgb);
        std::vector<uint8_t> raw(size_t(pitch) * kSize * 2);
        check(SDL_ConvertPixelsAndColorspace(kSize, kSize, SDL_PIXELFORMAT_XRGB8888,
                                             SDL_COLORSPACE_SRGB, 0, plain.data(), 4 * kSize,
                                             layout.format, space, 0, raw.data(), pitch),
              "test picture");
        const SdlSurface surface{
            SDL_CreateSurfaceFrom(kSize, kSize, layout.format, raw.data(), pitch)};
        check(surface && SDL_SetSurfaceColorspace(surface.get(), space), "test surface");

        Frame f;
        convert_surface(*surface, f);
        for (int i = 0; i < kSize * kSize; i++)
            check(is_near(f.y()[i], colour.y, 3) && is_near(f.u()[i / 4], colour.u, 3) &&
                      is_near(f.v()[i / 4], colour.v, 3),
                  "camera colours are right");
    };
    for (const Layout& layout : kLayouts)
        for (const SDL_Colorspace space : kSpaces)
            for (const Colour& colour : kColours) test(layout, space, colour);
}

// ---------------------------------------------------------------- settings and lists

void test_settings() {
    SavedSettings s;
    s.video.background = Background::Picture;
    s.video.picture = "/a folder/x=1.jpg";
    s.video.track = true;
    s.video.quality = Quality::Low;
    s.mic_strength = 0.25f;
    const std::string text = to_text(s);
    check(to_text(from_text(text)) == text, "settings survive saving and loading");

    const Settings bad = from_text("zoom=99\nblur=nan\nquality=-5\nno value\n=\n").video;
    check(bad.zoom == 2.5f && bad.blur == Settings{}.blur && bad.quality == Quality::Auto,
          "broken settings do no harm");
}

void test_camera_modes() {
    constexpr auto kRaw = SDL_PIXELFORMAT_YUY2, kJpeg = SDL_PIXELFORMAT_MJPG;
    auto spec = [](SDL_PixelFormat format, int w, int h, int fps) {
        return SDL_CameraSpec{format, SDL_COLORSPACE_UNKNOWN, w, h, fps, 1};
    };
    const auto modes = simple_modes({spec(kJpeg, 640, 480, 30), spec(kRaw, 640, 480, 30),
                                     spec(kRaw, 1920, 1080, 5), spec(kJpeg, 1920, 1080, 60),
                                     spec(kJpeg, 1920, 1080, 30), spec(kJpeg, 1920, 1080, 24),
                                     spec(kRaw, 160, 120, 30), spec(kRaw, 2304, 1536, 2),
                                     spec(SDL_PIXELFORMAT_P010, 3840, 2160, 30)});
    std::string text;
    for (const CameraMode& m : modes)
        text += m.label + (m.spec.format == kJpeg ? " jpeg; " : " raw; ");
    check(text == "1920 x 1080, 60 fps jpeg; 1920 x 1080, 30 fps jpeg; 640 x 480, 30 fps raw; ",
          "the mode list is short");
    check(default_mode(modes) == 0 && default_mode({}) == 0, "the default mode is the best one");
    check(simple_modes({spec(kRaw, 320, 240, 15)}).size() == 1, "a slow camera keeps its modes");
}

// ---------------------------------------------------------------- threads and motion

void test_latest_frame() {
    constexpr int kFrames = 500;
    LatestFrame latest;
    // Each frame holds its number in the first two bytes, and a value made from it in the others.
    const std::jthread sender([&] {
        Frame f;
        for (int i = 1; i <= kFrames; i++) {
            f.resize(64, 64);
            std::fill(f.data.begin(), f.data.end(), uint8_t(i % 251));
            f.data[0] = uint8_t(i >> 8);
            f.data[1] = uint8_t(i);
            latest.put(f);
        }
    });
    Frame f;
    for (int last = 0; last < kFrames;) {
        check(latest.take(f, {}, 2000ms), "the newest frame always arrives");
        const int now = f.data[0] << 8 | f.data[1];
        check(now > last && f.data[2] == now % 251 && f.data.back() == now % 251,
              "frames stay whole and in order between threads");
        last = now;
    }
    check(!latest.take(f, {}, 1ms), "no frame comes twice");
}

void test_framing() {
    Framer framer;
    Box b;
    for (int i = 0; i < 300; i++) b = framer.update(Box{600, 0, 40, 40}, 640, 360, 2.0f, 1 / 30.0f);
    check(b.x > 310, "framing follows the face");
    check(b.x >= 0 && b.y >= 0 && b.x + b.w <= 640.5f && b.y + b.h <= 360.5f,
          "framing stays inside the picture");
}

// ---------------------------------------------------------------- models

void test_vision(const Runtime& rt) {
    const Frame white = flat(640, 360, 1, 1, 1), red = flat(640, 360, 0.8f, 0.3f, 0.1f);
    Matting matting(rt, Matting::kTiers - 1, false);
    check(matting.run(white).a.size() == size_t(384 * 224), "mask model runs");
    auto skips = [&](const Frame& f) {
        matting.run(f, true);
        return matting.skipped();
    };
    check(skips(white) && !skips(white) && skips(white), "half rate skips every second frame");
    check(!skips(white) && !skips(red), "half rate never skips a frame that changed");
    check(!FaceDetector(rt).run(white), "no face in a flat picture");
}

// ---------------------------------------------------------------- sound

void test_audio_ring() {
    AudioRing ring;
    std::vector<float> in(512), out(1024);
    float next = 1, last = 0;  // the samples are numbers that count up
    int silent = 0;
    for (int i = 0; i < 200; i++) {
        for (float& x : in) x = next++;
        ring.write(in.data(), in.size());
        const bool pause = i > 100 && i < 110;
        if (i % 2 == 0 || pause) continue;
        ring.read(out.data(), out.size());
        if (out[0] == 0) {
            silent++;
            continue;
        }
        for (size_t k = 1; k < out.size(); k++)
            check(out[k] == out[k - 1] + 1, "sound is continuous inside a block");
        check(out[0] > last, "sound never repeats");
        last = out.back();
    }
    check(silent < 3 && next - last < 4096, "sound is neither silent nor late");
    for (int i = 0; i < 3; i++) ring.read(out.data(), out.size());
    check(out.front() == 0 && out.back() == 0, "silence when the microphone stops");
}

void test_denoiser(const Runtime& rt) {
    Denoiser denoiser(rt);
    std::array<float, Denoiser::kHop> hop;
    auto energy = [&] {
        double sum = 0;
        for (const float x : hop) sum += x * x;
        return sum;
    };
    double before = 0, after = 0;
    uint32_t seed = 1;
    for (int i = 0; i < 200; i++) {
        for (float& x : hop) {
            seed = seed * 1664525 + 1013904223;
            x = (float(seed >> 16) / 65535 - 0.5f) * 0.2f;
        }
        const bool settled = i >= 100;
        if (settled) before += energy();
        denoiser.run(hop.data(), 1);
        if (settled) after += energy();
    }
    check(after < before / 100, "white noise drops by 20 dB");
}

}  // namespace

int run_selftest() {
    test_scaling();
    test_compositing();
    test_camera_colours();
    test_settings();
    test_camera_modes();
    test_latest_frame();
    test_framing();
    const Runtime runtime(SDL_GetBasePath());
    test_vision(runtime);
    test_audio_ring();
    test_denoiser(runtime);
#ifdef _WIN32
    test_virtual_camera();
#endif
    std::puts("self-test passed");
    return 0;
}

#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct SDL_Surface;

// I420 picture, BT.601 limited range, even dimensions, planes stored back to back.
struct Frame {
    int w = 0, h = 0;
    std::vector<uint8_t> data;

    void resize(int width, int height);
    uint8_t* y() { return data.data(); }
    uint8_t* u() { return y() + size_t(w) * h; }
    uint8_t* v() { return u() + size_t(w / 2) * (h / 2); }
    const uint8_t* y() const { return data.data(); }
    const uint8_t* u() const { return y() + size_t(w) * h; }
    const uint8_t* v() const { return u() + size_t(w / 2) * (h / 2); }
};

// How much of each pixel is the person: 0 none, 255 all.
struct Mask {
    int w = 0, h = 0;
    std::vector<uint8_t> a;
};

struct Box {
    float x = 0, y = 0, w = 0, h = 0;
};

bool is_jpeg(const uint8_t* data, size_t size);
// Input. All three throw std::runtime_error when they cannot read the picture.
void decode_jpeg(const uint8_t* data, size_t size, Frame& out);
void convert_surface(SDL_Surface& surface, Frame& out);  // any pixel format and colour system
Frame load_image(const std::string& path);               // JPEG, PNG or BMP

// Scales the `crop` area of `src` to the size of `dst`.
void scale(const Frame& src, Box crop, Frame& dst);
// Scales to w x h and writes planar RGB in [0, 1].
void to_rgb(const Frame& src, int w, int h, float* r, float* g, float* b);
// Fills the picture with one colour. The parts are in [0, 1].
void fill(Frame& f, float r, float g, float b);

// Blurs only what is behind the person, so the person does not bleed into it.
void blur_background(const Frame& src, const Mask& mask, float strength, Frame& out);
// Puts the person over `background`. `old` is an estimate of the real background, as
// blur_background makes it. Its colour is taken out of soft edges, so hair has no fringe of the
// old room.
void composite(Frame& frame, const Frame& old, const Frame& background, const Mask& mask);

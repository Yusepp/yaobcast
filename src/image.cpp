#include "image.hpp"

#include <turbojpeg.h>
#ifdef __AVX2__
#include <immintrin.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

#include "sdl.hpp"

// The thread_local buffers keep their memory between frames. Loops reach them through plain
// pointers or references, because MinGW makes a function call for each use of a thread_local.

namespace {

float unit(float x) {
    return x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x;
}

// ---------------------------------------------------------------- scaling

struct Plane {
    const uint8_t* p;
    int w, h;
};

// Where an output pixel reads: between input pixels `i` and `i + 1`, with `f` / 256 of the second.
struct Tap {
    int i, f;
};

Tap tap(float origin, float ratio, int i, int n) {
    const float p = std::clamp(origin + (i + 0.5f) * ratio - 0.5f, 0.0f, float(n - 1));
    const int k = std::min(int(p), std::max(n - 2, 0));
    return {k, int((p - k) * 256.0f + 0.5f)};
}

// Scales one row to `n` pixels of 15 bits, so that they fit the fast signed 16-bit multiplication.
// The first `safe` pixels may read 4 bytes at their position without leaving the row.
void scale_row(const uint8_t* src, const int* at, const int* part, int right, int n,
               [[maybe_unused]] int safe, int16_t* out) {
    int x = 0;
#ifdef __AVX2__
    const __m256i low = _mm256_set1_epi32(0xFF), high = _mm256_set1_epi32(0xFF0000);
    const __m256i one = _mm256_set1_epi32(256);
    for (; x + 8 <= safe; x += 8) {
        const __m256i f = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(part + x));
        const __m256i i = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(at + x));
        // Of the 4 bytes at each position, the first two become a pair of 16-bit values.
        const __m256i four = _mm256_i32gather_epi32(reinterpret_cast<const int*>(src), i, 1);
        const __m256i pair = _mm256_or_si256(_mm256_and_si256(four, low),
                                             _mm256_and_si256(_mm256_slli_epi32(four, 8), high));
        const __m256i weight = _mm256_or_si256(_mm256_sub_epi32(one, f), _mm256_slli_epi32(f, 16));
        const __m256i sum = _mm256_srli_epi32(_mm256_madd_epi16(pair, weight), 1);
        const __m128i packed =
            _mm_packs_epi32(_mm256_castsi256_si128(sum), _mm256_extracti128_si256(sum, 1));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + x), packed);
    }
#endif
    for (; x < n; x++) {
        const uint8_t* s = src + at[x];
        out[x] = int16_t((s[0] * (256 - part[x]) + s[right] * part[x]) >> 1);
    }
}

// Bilinear. Scales the `crop` area of `s` to dw x dh.
void scale_plane(Plane s, Box crop, uint8_t* dst, int dw, int dh) {
    thread_local std::vector<int> at_store, part_store;
    thread_local std::vector<int16_t> row_store[2];
    at_store.resize(dw);
    part_store.resize(dw);
    for (auto& r : row_store) r.resize(dw);
    int *at = at_store.data(), *part = part_store.data();
    int16_t *above = row_store[0].data(), *below = row_store[1].data();

    // All rows read at the same horizontal positions.
    for (int x = 0; x < dw; x++) {
        const Tap t = tap(crop.x, crop.w / dw, x, s.w);
        at[x] = t.i;
        part[x] = t.f;
    }
    const int right = s.w > 1 ? 1 : 0;
    const int safe = int(std::upper_bound(at, at + dw, s.w - 4) - at);
    auto load = [&](int y, int16_t* out) {
        const uint8_t* src = s.p + size_t(std::min(y, s.h - 1)) * s.w;
        scale_row(src, at, part, right, dw, safe, out);
    };

    // Each output row mixes two scaled input rows. The next output row often needs one of them
    // again.
    int have = -2;
    for (int y = 0; y < dh; y++) {
        const Tap t = tap(crop.y, crop.h / dh, y, s.h);
        if (t.i == have + 1) {
            std::swap(above, below);
            load(t.i + 1, below);
        } else if (t.i != have) {
            load(t.i, above);
            load(t.i + 1, below);
        }
        have = t.i;
        const int16_t* __restrict a = above;
        const int16_t* __restrict b = below;
        uint8_t* __restrict d = dst + size_t(y) * dw;
        const int16_t f1 = int16_t(t.f), f0 = int16_t(256 - t.f);
        for (int x = 0; x < dw; x++) d[x] = uint8_t((a[x] * f0 + b[x] * f1 + 16384) >> 15);
    }
}

// Averages 2x2 blocks until the plane is less than twice the target width. Avoids aliasing.
// The result lives in `tmp`.
Plane shrink(Plane s, int target_w, std::vector<uint8_t> (&tmp)[2]) {
    for (int i = 0; s.w >= target_w * 2 && s.h >= 2; i ^= 1) {
        const int w = s.w / 2, h = s.h / 2;
        if (tmp[i].size() < size_t(w) * h) tmp[i].resize(size_t(w) * h);
        for (int y = 0; y < h; y++) {
            const uint8_t* a = s.p + size_t(2 * y) * s.w;
            const uint8_t* b = a + s.w;
            uint8_t* __restrict d = tmp[i].data() + size_t(y) * w;
            for (int x = 0; x < w; x++)
                d[x] = uint8_t((a[2 * x] + a[2 * x + 1] + b[2 * x] + b[2 * x + 1] + 2) >> 2);
        }
        s = {tmp[i].data(), w, h};
    }
    return s;
}

void scale_whole(Plane s, uint8_t* dst, int dw, int dh) {
    scale_plane(s, {0, 0, float(s.w), float(s.h)}, dst, dw, dh);
}

// ---------------------------------------------------------------- colour

// Turns BT.709 or full range colour into the BT.601 limited range colour that Frame holds.
void to_bt601_limited(Frame& f, bool from_bt709, bool from_full_range) {
    if (!from_bt709 && !from_full_range) return;

    // Each colour is grey plus a part that depends on u and v only, so grey stays as it is.
    const float kr = from_bt709 ? 0.2126f : 0.299f, kb = from_bt709 ? 0.0722f : 0.114f;
    const float kg = 1 - kr - kb;
    const float red_v = 2 * (1 - kr), blue_u = 2 * (1 - kb);
    const float green_u = -blue_u * kb / kg, green_v = -red_v * kr / kg;
    const float y_u = 0.587f * green_u + 0.114f * blue_u, y_v = 0.299f * red_v + 0.587f * green_v;

    // The same as a 3x3 matrix, in fixed point with 14 bits. "uv" is the part of the old v in the
    // new u.
    const float luma = from_full_range ? 219.0f / 255 : 1;
    const float chroma = from_full_range ? 224.0f / 255 : 1;
    auto fixed = [](float x) { return int(std::lround(x * 16384)); };
    const int yy = fixed(luma);
    const int yu = fixed(y_u * chroma * 219 / 224), yv = fixed(y_v * chroma * 219 / 224);
    const int uu = fixed((blue_u - y_u) / 1.772f * chroma), uv = fixed(-y_v / 1.772f * chroma);
    const int vu = fixed(-y_u / 1.402f * chroma), vv = fixed((red_v - y_v) / 1.402f * chroma);
    constexpr int kHalf = 8192, kBlack = (16 << 14) + kHalf, kGrey = (128 << 14) + kHalf;

    const int black = from_full_range ? 0 : 16, w = f.w / 2;
    thread_local std::vector<int> store;
    store.resize(size_t(f.w));
    int* __restrict add = store.data();
    for (int j = 0; j < f.h / 2; j++) {
        // One row of u and v, which also gives what to add to two rows of y.
        uint8_t* __restrict u = f.u() + size_t(j) * w;
        uint8_t* __restrict v = f.v() + size_t(j) * w;
        for (int x = 0; x < w; x++) {
            const int a = u[x] - 128, b = v[x] - 128;
            add[2 * x] = add[2 * x + 1] = yu * a + yv * b + kBlack;
            u[x] = uint8_t(std::clamp((uu * a + uv * b + kGrey) >> 14, 0, 255));
            v[x] = uint8_t(std::clamp((vu * a + vv * b + kGrey) >> 14, 0, 255));
        }
        for (int i = 0; i < 2; i++) {
            uint8_t* __restrict y = f.y() + size_t(2 * j + i) * f.w;
            for (int x = 0; x < f.w; x++)
                y[x] = uint8_t(std::clamp((yy * (y[x] - black) + add[x]) >> 14, 0, 255));
        }
    }
}

// ---------------------------------------------------------------- JPEG

// JPEG is full range and video programs expect limited range. The fixed-point factors have 16 bits,
// so the compiler can use vector instructions.
void jpeg_luma(Plane s, uint8_t* out, int w, int h) {
    for (int y = 0; y < h; y++) {
        const uint8_t* __restrict a = s.p + size_t(y) * s.w;
        uint8_t* __restrict d = out + size_t(y) * w;
        for (int x = 0; x < w; x++) d[x] = uint8_t((a[x] * 56284u + 1081344u) >> 16);
    }
}

// Averages the chroma of any JPEG layout down to one sample for 2x2 pixels.
void jpeg_chroma(Plane s, uint8_t* out, int w, int h) {
    const int sx = std::max(1, s.w / w), sy = std::max(1, s.h / h);
    // 4:1:1 and 4:4:0 have fewer samples than needed in one direction. Those repeat.
    const bool narrow = s.w < w, low = s.h < h;

    // 4:2:0 and 4:2:2, which nearly all webcams send.
    if (sx == 1 && sy <= 2 && !narrow && !low) {
        for (int y = 0; y < h; y++) {
            const uint8_t* __restrict a = s.p + size_t(y * sy) * s.w;
            const uint8_t* __restrict b = a + (sy - 1) * s.w;
            uint8_t* __restrict d = out + size_t(y) * w;
            for (int x = 0; x < w; x++) d[x] = uint8_t(((a[x] + b[x]) * 28784u + 1052561u) >> 16);
        }
        return;
    }
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const int x0 = narrow ? x * s.w / w : x * sx, y0 = low ? y * s.h / h : y * sy;
            int sum = 0;
            for (int b = 0; b < sy; b++)
                for (int a = 0; a < sx; a++) sum += s.p[size_t(y0 + b) * s.w + x0 + a];
            const float mean = float(sum) / (sx * sy);
            out[size_t(y) * w + x] = uint8_t(128.5f + (mean - 128.0f) * 224.0f / 255.0f);
        }
}

// ---------------------------------------------------------------- compositing

// A camera pixel is c = a * person + (1 - a) * old. So the person's part is c - (1 - a) * old,
// limited to what a * person can be.
void blend_pixels(uint8_t* __restrict f, const uint8_t* __restrict old,
                  const uint8_t* __restrict background, const uint8_t* __restrict mask, size_t n) {
    for (size_t i = 0; i < n; i++) {
        const int a = mask[i], rest = 255 - a;
        const int person = std::min(std::max(f[i] * 255 - rest * old[i], 0), a * 255);
        const int v = person + rest * background[i] + 128;
        f[i] = uint8_t((v + (v >> 8)) >> 8);
    }
}

// Most of a picture is fully person or fully background, so this handles it in blocks.
void blend(uint8_t* f, const uint8_t* old, const uint8_t* background, const uint8_t* mask,
           size_t n) {
    constexpr size_t kBlock = 64;
    size_t at = 0;
    for (; at + kBlock <= n; at += kBlock) {
        const uint8_t* m = mask + at;
        uint8_t low = 255, high = 0;
        for (size_t i = 0; i < kBlock; i++) {
            low = std::min(low, m[i]);
            high = std::max(high, m[i]);
        }
        if (low == 255) continue;
        if (high == 0)
            std::memcpy(f + at, background + at, kBlock);
        else
            blend_pixels(f + at, old + at, background + at, m, kBlock);
    }
    blend_pixels(f + at, old + at, background + at, mask + at, n - at);
}

// ---------------------------------------------------------------- blur

using Pixel = float __attribute__((vector_size(16)));  // y, u, v, weight

// Averages a square of 2 * r + 1 pixels around each pixel. The time does not depend on `r`.
void box_blur(std::vector<Pixel>& img, int w, int h, int r) {
    thread_local std::vector<Pixel> tmp_store, sum_store;
    auto &tmp = tmp_store, &sum = sum_store;
    tmp.resize(img.size());
    const float k = 1.0f / float(2 * r + 1);

    // Along the rows: a running sum gains one pixel on the right and loses one on the left.
    for (int y = 0; y < h; y++) {
        const Pixel* s = &img[size_t(y) * w];
        Pixel* d = &tmp[size_t(y) * w];
        Pixel row{};
        for (int x = -r; x <= r; x++) row += s[std::clamp(x, 0, w - 1)];
        for (int x = 0; x < w; x++) {
            d[x] = row * k;
            row += s[std::min(x + r + 1, w - 1)] - s[std::max(x - r, 0)];
        }
    }

    // Along the columns: the same for a whole row at once, which is kind to the CPU cache.
    sum.assign(w, Pixel{});
    for (int y = -r; y <= r; y++)
        for (int x = 0; x < w; x++) sum[x] += tmp[size_t(std::clamp(y, 0, h - 1)) * w + x];
    for (int y = 0; y < h; y++) {
        const Pixel* in = &tmp[size_t(std::min(y + r + 1, h - 1)) * w];
        const Pixel* out = &tmp[size_t(std::max(y - r, 0)) * w];
        Pixel* d = &img[size_t(y) * w];
        for (int x = 0; x < w; x++) {
            d[x] = sum[x] * k;
            sum[x] += in[x] - out[x];
        }
    }
}

}  // namespace

void Frame::resize(int width, int height) {
    w = width & ~1;
    h = height & ~1;
    data.resize(size_t(w) * h * 3 / 2);
}

bool is_jpeg(const uint8_t* data, size_t size) {
    return size > 2 && data[0] == 0xFF && data[1] == 0xD8;
}

void decode_jpeg(const uint8_t* data, size_t size, Frame& out) {
    thread_local const Owned<void, tj3Destroy> decoder{tj3Init(TJINIT_DECOMPRESS)};
    void* const tj = decoder.get();
    if (!tj) throw std::runtime_error("cannot start the JPEG decoder");
    auto fail = [&] { throw std::runtime_error(std::string("JPEG: ") + tj3GetErrorStr(tj)); };

    if (tj3DecompressHeader(tj, data, size) != 0) fail();
    const int w = tj3Get(tj, TJPARAM_JPEGWIDTH), h = tj3Get(tj, TJPARAM_JPEGHEIGHT);
    const int layout = tj3Get(tj, TJPARAM_SUBSAMP);
    if (w < 2 || h < 2 || w > 16384 || h > 16384 || layout < 0)
        throw std::runtime_error("JPEG: unsupported picture");

    // Decode to planes of the JPEG's own layout.
    thread_local std::vector<uint8_t> store[3];
    const int planes = layout == TJSAMP_GRAY ? 1 : 3;
    uint8_t* to[3]{};
    int widths[3]{}, heights[3]{};
    for (int i = 0; i < planes; i++) {
        widths[i] = tj3YUVPlaneWidth(i, w, layout);
        heights[i] = tj3YUVPlaneHeight(i, h, layout);
        store[i].resize(tj3YUVPlaneSize(i, w, widths[i], h, layout));
        to[i] = store[i].data();
    }
    // Webcams often send slightly damaged frames. The decoder reports those as warnings.
    if (tj3DecompressToYUVPlanes8(tj, data, size, to, widths) != 0 &&
        tj3GetErrorCode(tj) == TJERR_FATAL)
        fail();

    // Convert to the layout and range of Frame.
    out.resize(w, h);
    jpeg_luma({to[0], widths[0], heights[0]}, out.y(), out.w, out.h);
    if (planes == 1) {
        std::fill(out.data.begin() + (out.u() - out.y()), out.data.end(), uint8_t(128));
    } else {
        jpeg_chroma({to[1], widths[1], heights[1]}, out.u(), out.w / 2, out.h / 2);
        jpeg_chroma({to[2], widths[2], heights[2]}, out.v(), out.w / 2, out.h / 2);
    }
}

void convert_surface(SDL_Surface& s, Frame& out) {
    out.resize(s.w, s.h);
    const SDL_Colorspace from = SDL_GetSurfaceColorspace(&s);
    // SDL changes the layout of YUV pictures, but refuses to change their colour system. Macs use
    // BT.709.
    const bool yuv = SDL_ISPIXELFORMAT_FOURCC(s.format);
    const SDL_Colorspace to = yuv ? from : SDL_COLORSPACE_BT601_LIMITED;
    if (!SDL_ConvertPixelsAndColorspace(out.w, out.h, s.format, from, 0, s.pixels, s.pitch,
                                        SDL_PIXELFORMAT_IYUV, to, 0, out.y(), out.w))
        throw_sdl_error(std::string("Unsupported picture format ") +
                        SDL_GetPixelFormatName(s.format) + ": ");
    if (yuv)
        to_bt601_limited(out, SDL_COLORSPACEMATRIX(from) == SDL_MATRIX_COEFFICIENTS_BT709,
                         SDL_ISCOLORSPACE_FULL_RANGE(from));
}

Frame load_image(const std::string& path) {
    size_t size = 0;
    const SdlMemory<void> file{SDL_LoadFile(path.c_str(), &size)};
    if (!file) throw_sdl_error();
    const auto* bytes = static_cast<const uint8_t*>(file.get());
    Frame out;
    if (is_jpeg(bytes, size)) {
        decode_jpeg(bytes, size, out);
        return out;
    }
    const SdlSurface raw{SDL_LoadSurface(path.c_str())};
    if (!raw) throw_sdl_error();
    // Some pictures have a palette. This gives all of them the same simple format.
    const SdlSurface rgb{SDL_ConvertSurface(raw.get(), SDL_PIXELFORMAT_XRGB8888)};
    if (!rgb || rgb->w < 2 || rgb->h < 2) throw std::runtime_error("unsupported picture: " + path);
    convert_surface(*rgb, out);
    return out;
}

void scale(const Frame& s, Box c, Frame& d) {
    const Box half{c.x / 2, c.y / 2, c.w / 2, c.h / 2};
    scale_plane({s.y(), s.w, s.h}, c, d.y(), d.w, d.h);
    scale_plane({s.u(), s.w / 2, s.h / 2}, half, d.u(), d.w / 2, d.h / 2);
    scale_plane({s.v(), s.w / 2, s.h / 2}, half, d.v(), d.w / 2, d.h / 2);
}

void to_rgb(const Frame& f, int w, int h, float* r, float* g, float* b) {
    thread_local std::vector<uint8_t> tmp[2], small[3];
    const Plane in[3] = {{f.y(), f.w, f.h}, {f.u(), f.w / 2, f.h / 2}, {f.v(), f.w / 2, f.h / 2}};
    for (int i = 0; i < 3; i++) {
        small[i].resize(size_t(w) * h);
        scale_whole(shrink(in[i], w, tmp), small[i].data(), w, h);
    }
    const uint8_t *y = small[0].data(), *u = small[1].data(), *v = small[2].data();
    for (int i = 0, n = w * h; i < n; i++) {
        const float l = (y[i] - 16.0f) / 219.0f;
        const float cb = (u[i] - 128.0f) / 224.0f, cr = (v[i] - 128.0f) / 224.0f;
        r[i] = unit(l + 1.402f * cr);
        g[i] = unit(l - 0.344136f * cb - 0.714136f * cr);
        b[i] = unit(l + 1.772f * cb);
    }
}

void fill(Frame& f, float r, float g, float b) {
    const float l = 0.299f * r + 0.587f * g + 0.114f * b;
    const size_t n = size_t(f.w) * f.h;
    std::fill_n(f.y(), n, uint8_t(16.5f + 219.0f * l));
    std::fill_n(f.u(), n / 4, uint8_t(128.5f + 224.0f * (b - l) / 1.772f));
    std::fill_n(f.v(), n / 4, uint8_t(128.5f + 224.0f * (r - l) / 1.402f));
}

void blur_background(const Frame& f, const Mask& mask, float strength, Frame& out) {
    // A quarter of the width and height is enough, because the result has no fine detail.
    const int w = f.w / 4, h = f.h / 4;
    const size_t n = size_t(w) * h;
    thread_local std::vector<uint8_t> person_store, plane_store[3];
    thread_local std::vector<Pixel> img_store;
    auto &person = person_store, (&plane)[3] = plane_store;
    auto& img = img_store;
    person.resize(n);
    img.resize(n);
    for (auto& p : plane) p.resize(n);

    // Each pixel counts by how much background it shows. The small floor keeps the area fully
    // behind the person defined.
    scale_whole({mask.a.data(), mask.w, mask.h}, person.data(), w, h);
    for (int y = 0; y < h; y++) {
        const uint8_t* l = f.y() + size_t(4 * y) * f.w;
        const uint8_t* below = l + 2 * f.w;
        const uint8_t* u = f.u() + size_t(2 * y) * (f.w / 2);
        const uint8_t* v = f.v() + size_t(2 * y) * (f.w / 2);
        for (int x = 0; x < w; x++) {
            const size_t i = size_t(y) * w + x;
            const float k = 1.0f - person[i] / 255.0f, weight = k * k + 1e-4f;
            const int sum = l[4 * x] + l[4 * x + 2] + below[4 * x] + below[4 * x + 2];
            img[i] = Pixel{sum * 0.25f * weight, u[2 * x] * weight, v[2 * x] * weight, weight};
        }
    }

    // Three box blurs look like one smooth Gaussian blur.
    const int radius = std::max(1, int(strength * h / 12.0f));
    for (int i = 0; i < 3; i++) box_blur(img, w, h, radius);

    // Divide by the weight and go back to full size.
    for (size_t i = 0; i < n; i++) {
        const float k = 1.0f / std::max(img[i][3], 1e-5f);
        for (int c = 0; c < 3; c++)
            plane[c][i] = uint8_t(std::clamp(img[i][c] * k + 0.5f, 0.0f, 255.0f));
    }
    out.resize(f.w, f.h);
    scale_whole({plane[0].data(), w, h}, out.y(), f.w, f.h);
    scale_whole({plane[1].data(), w, h}, out.u(), f.w / 2, f.h / 2);
    scale_whole({plane[2].data(), w, h}, out.v(), f.w / 2, f.h / 2);
}

void composite(Frame& f, const Frame& old, const Frame& background, const Mask& mask) {
    thread_local std::vector<uint8_t> store;
    const size_t n = size_t(f.w) * f.h;
    store.resize(n);
    uint8_t* const m = store.data();
    const Plane small{mask.a.data(), mask.w, mask.h};
    scale_whole(small, m, f.w, f.h);
    blend(f.y(), old.y(), background.y(), m, n);
    scale_whole(small, m, f.w / 2, f.h / 2);
    blend(f.u(), old.u(), background.u(), m, n / 4);
    blend(f.v(), old.v(), background.v(), m, n / 4);
}

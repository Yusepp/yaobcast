#include "pipeline.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <exception>

namespace {
constexpr float kFaceInterval = 0.15f;  // seconds between two searches for the face
constexpr float kOldBlur = 0.15f;       // enough to estimate the old background behind soft edges
constexpr double kTooBusy = 0.85;       // share of the frame period that calls for a smaller model
}  // namespace

// ---------------------------------------------------------------- Framer

Box Framer::update(std::optional<Box> face, int w, int h, float zoom, float seconds) {
    if (face) {
        // Keep the eyes a little above the middle of the picture.
        const float x = (face->x + face->w / 2) / float(w);
        const float y = (face->y + face->h * 0.75f) / float(h);
        const float ignored = 0.05f / zoom;
        if (std::hypot(x - target_x_, y - target_y_) > ignored) {
            target_x_ = x;
            target_y_ = y;
        }
    }

    // Go a part of the way to the target, and never over the edge of the picture.
    const float half = 0.5f / zoom;
    const float k = 1.0f - std::exp(-seconds * 3.0f);
    zoom_ += (zoom - zoom_) * k;
    x_ += (std::clamp(target_x_, half, 1.0f - half) - x_) * k;
    y_ += (std::clamp(target_y_, half, 1.0f - half) - y_) * k;
    const float cw = float(w) / zoom_, ch = float(h) / zoom_;
    return {std::clamp(x_ * w - cw / 2, 0.0f, w - cw), std::clamp(y_ * h - ch / 2, 0.0f, h - ch),
            cw, ch};
}

// ---------------------------------------------------------------- Pipeline

const Frame& Pipeline::process(Frame& frame, const Settings& s, double fps) {
    const double period = 1000.0 / fps;
    const float seconds = float(period / 1000.0);

    // The face comes first, because the effects change the picture.
    if (s.track) find_face(frame, seconds);

    if (s.background != Background::Picture) {
        picture_path_.clear();
        picture_ = {};
        picture_ok_ = false;
        warning_.clear();
    }
    if (s.background == Background::Keep)
        matting_.reset();
    else
        replace_background(frame, s, period);

    if (!s.track) {
        framer_ = {};
        return frame;
    }
    output_.resize(frame.w, frame.h);
    scale(frame, framer_.update(face_, frame.w, frame.h, s.zoom, seconds), output_);
    return output_;
}

void Pipeline::find_face(const Frame& frame, float seconds) {
    if (!faces_) faces_ = std::make_unique<FaceDetector>(rt_);
    since_face_ += seconds;
    if (since_face_ < kFaceInterval) return;
    face_ = faces_->run(frame);
    since_face_ = 0;
}

void Pipeline::replace_background(Frame& frame, const Settings& s, double period) {
    choose_model(frame, s, period);

    using Clock = std::chrono::steady_clock;
    const auto begin = Clock::now();
    const Mask& mask = matting_->run(frame, s.half_rate);
    if (s.background == Background::Blur) {
        blur_background(frame, mask, s.blur, background_);
        composite(frame, background_, background_, mask);
    } else {
        if (s.background == Background::Picture)
            load_picture(s, frame.w, frame.h);
        else
            background_.resize(frame.w, frame.h);
        if (s.background == Background::Color || !picture_ok_)
            fill(background_, s.color[0], s.color[1], s.color[2]);
        blur_background(frame, mask, kOldBlur, old_);
        composite(frame, old_, background_, mask);
    }
    const double ms = std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
    load_ += (ms / period - load_) * 0.03;  // average of about one second
}

void Pipeline::choose_model(const Frame& frame, const Settings& s, double period) {
    const bool changed =
        !matting_ || s.device != device_ || s.quality != quality_ || period != period_;
    // The first choice can be too slow later, for example when a game or a call starts.
    const bool late = !changed && s.quality == Quality::Auto && load_ > kTooBusy &&
                      matting_->tier() < Matting::kTiers - 1;
    if (!changed && !late) return;

    const int first = changed ? 0 : matting_->tier() + 1;
    matting_.reset();  // frees its memory before the next model loads
    matting_ = pick_matting(rt_, s.device, s.quality, period, frame, first);
    device_ = s.device;
    quality_ = s.quality;
    period_ = period;
    load_ = 0;
}

// Puts the chosen picture into `background_`, once for each picture and video size.
void Pipeline::load_picture(const Settings& s, int w, int h) {
    const bool same_picture = picture_path_ == s.picture;
    if (same_picture && background_.w == w && background_.h == h) return;
    background_.resize(w, h);
    picture_ok_ = false;
    if (!same_picture) {
        picture_ = {};
        picture_path_ = s.picture;
        warning_.clear();
    }
    if (s.picture.empty()) return;
    try {
        if (picture_.data.empty()) picture_ = load_image(s.picture);
        // Cover the whole frame and keep the proportions.
        const float k = std::min(float(picture_.w) / w, float(picture_.h) / h);
        const Box crop{(picture_.w - w * k) / 2, (picture_.h - h * k) / 2, w * k, h * k};
        // ponytail: plain bilinear; very large pictures may shimmer. Shrink in steps if that shows.
        scale(picture_, crop, background_);
        picture_ok_ = true;
    } catch (const std::exception& e) {
        warning_ = e.what();
    }
}

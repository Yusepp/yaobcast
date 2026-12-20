#pragma once
#include <memory>
#include <optional>
#include <string>

#include "image.hpp"
#include "settings.hpp"
#include "vision.hpp"

// Moves a crop window after the face: ignores small motion and eases large motion.
class Framer {
public:
    Box update(std::optional<Box> face, int w, int h, float zoom, float seconds);

private:
    // Middle of the window, as a part of the picture: where it should be, and where it is.
    float target_x_ = 0.5f, target_y_ = 0.5f, x_ = 0.5f, y_ = 0.5f;
    float zoom_ = 1.0f;
};

// All effects for one video stream. Not thread-safe.
class Pipeline {
public:
    explicit Pipeline(const Runtime& rt) : rt_(rt) {}

    // Edits `frame` in place, or returns an internal frame when it is cropped.
    const Frame& process(Frame& frame, const Settings& s, double fps);
    std::string model() const { return matting_ ? matting_->name() : "off"; }
    const std::string& warning() const { return warning_; }

private:
    void find_face(const Frame& frame, float seconds);
    void replace_background(Frame& frame, const Settings& s, double period);
    void choose_model(const Frame& frame, const Settings& s, double period);
    void load_picture(const Settings& s, int w, int h);

    const Runtime& rt_;

    // Person mask, the choices it was made for, and its share of the frame period over the last
    // second.
    std::unique_ptr<Matting> matting_;
    Device device_{};
    Quality quality_{};
    double period_ = 0, load_ = 0;

    // Background picture: as loaded, and at the size of the video.
    std::string picture_path_, warning_;
    Frame picture_, background_;
    bool picture_ok_ = false;

    std::unique_ptr<FaceDetector> faces_;
    std::optional<Box> face_;
    float since_face_ = 1.0f;  // seconds
    Framer framer_;

    Frame old_, output_;
};

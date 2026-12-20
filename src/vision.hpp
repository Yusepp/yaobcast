#pragma once
#include <onnxruntime_cxx_api.h>

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "image.hpp"

enum class Device { Auto, Gpu, Cpu };
enum class Quality { Auto, Best, High, Medium, Low };

// Owns ONNX Runtime and knows whether a GPU is available. It must outlive everything below.
class Runtime {
public:
    explicit Runtime(const std::string& dir);  // UTF-8, ends with a slash

    Ort::Session load(const std::string& model, bool gpu, int threads = 2) const;
    bool has_gpu() const { return !gpu_.empty(); }

    // `own` is the memory of the session. It must outlive the tensor.
    Ort::Value gpu_tensor(const std::vector<int64_t>& shape, Ort::Allocator& own) const;
    // Copies one tensor between the CPU and the GPU, in either direction.
    void copy(const Ort::Value& from, Ort::Value& to) const;

private:
    std::filesystem::path dir_;
    Ort::Env env_;
    std::vector<Ort::ConstEpDevice> gpu_;
};

// Finds the person in each frame of a video.
class Matting {
public:
    static constexpr int kTiers = 4;  // tier 0 is the best model, the last tier is the fastest

    Matting(const Runtime& rt, int tier, bool gpu);

    // The mask is valid until the next call. With `half_rate` on a CPU, every second frame gets the
    // mask of the frame before, unless too much of the picture moves.
    const Mask& run(const Frame& frame, bool half_rate = false);
    bool skipped() const { return skipped_; }  // the last frame got the mask of the frame before

    double benchmark(const Frame& sample);  // ms per frame, with the image work
    const std::string& name() const { return name_; }
    int tier() const { return tier_; }

private:
    bool is_still() const;
    void infer();
    void smooth(float still);

    const Runtime& rt_;
    Ort::Session session_;
    std::string name_;
    int tier_;

    std::vector<float> input_, alpha_;               // model input (planar RGB) and output
    std::vector<float> smooth_, guide_;              // mask and green channel, averaged over time
    Ort::Value cpu_in_{nullptr}, cpu_out_{nullptr};  // views of input_ and alpha_
    Ort::Allocator gpu_memory_{nullptr};
    Ort::Value gpu_in_{nullptr}, gpu_out_{nullptr};  // empty on the CPU

    Mask mask_;
    bool fresh_ = true;  // no frame has been seen yet
    bool skipped_ = false;
};

// Picks the best model, from tier `first` down, that keeps up with one frame like `sample` per
// period.
std::unique_ptr<Matting> pick_matting(const Runtime& rt, Device device, Quality quality,
                                      double period_ms, const Frame& sample, int first);

class FaceDetector {
public:
    explicit FaceDetector(const Runtime& rt);
    std::optional<Box> run(const Frame& frame);  // the largest clear face, in frame pixels

private:
    Ort::Session session_;
    std::vector<float> planes_, input_, boxes_, scores_;
};

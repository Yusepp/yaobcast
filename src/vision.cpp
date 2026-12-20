#include "vision.hpp"

#include <SDL3/SDL_stdinc.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <thread>

namespace {

#ifdef _WIN32
constexpr const char* kGpuPlugin = "onnxruntime_providers_webgpu.dll";
#elif defined(__APPLE__)
constexpr const char* kGpuPlugin = "libonnxruntime_providers_webgpu.dylib";
#else
constexpr const char* kGpuPlugin = "libonnxruntime_providers_webgpu.so";
#endif

constexpr const char* kModels[Matting::kTiers] = {"xl", "large", "medium", "small"};

// Automatic quality: the largest share of a frame period that a model may take. A GPU lowers its
// clock after some seconds of light work and then needs about twice the time. A Mac lowers it at
// once, so there the benchmark already shows the final time.
#ifdef __APPLE__
constexpr double kGpuBudget = 0.7;
#else
constexpr double kGpuBudget = 0.35;
#endif
constexpr double kCpuBudget = 0.5;
// On a CPU, the two larger models cost a full core or more. They stay a manual choice.
constexpr int kFirstCpuTier = 2;

// Half rate: a frame needs a new mask if more than this share of the pixels changed by more than
// kMoved.
constexpr float kMoved = 0.06f;
constexpr double kMovedShare = 0.01;

// How far the mask moves to its new value in one frame where the picture is still. After a skipped
// frame, one step has to do the work of two.
constexpr float kStep = 0.35f;
constexpr float kDoubleStep = 1.0f - (1.0f - kStep) * (1.0f - kStep);

float unit(float x) {
    return x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x;
}

// The official builds of ONNX Runtime and its GPU plugin send usage events to Microsoft. This
// switch only works before the library starts. It also stops the creation of a device ID.
Ort::Env private_env() {
    SDL_setenv_unsafe("ORT_DISABLE_TELEMETRY", "1", 1);
    Ort::Env env(ORT_LOGGING_LEVEL_ERROR, "yaobcast");
    env.DisableTelemetryEvents();
    return env;
}

// A tensor that uses the memory of `v`.
template <size_t N>
Ort::Value view(std::vector<float>& v, const std::array<int64_t, N>& shape) {
    static const auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    return Ort::Value::CreateTensor<float>(memory, v.data(), v.size(), shape.data(), N);
}

}  // namespace

// ---------------------------------------------------------------- Runtime

Runtime::Runtime(const std::string& dir)
    : dir_(std::u8string(dir.begin(), dir.end())), env_(private_env()) {
    try {
        env_.RegisterExecutionProviderLibrary("webgpu", (dir_ / kGpuPlugin).native());
        for (const auto& device : env_.GetEpDevices())
            if (gpu_.empty() && std::strcmp(device.EpName(), "WebGpuExecutionProvider") == 0)
                gpu_.push_back(device);
    } catch (const Ort::Exception&) {
        gpu_.clear();  // No usable GPU stack. The CPU path still works.
    }
}

Ort::Session Runtime::load(const std::string& model, bool gpu, int threads) const {
    Ort::SessionOptions options;
    options.SetInterOpNumThreads(1);
    // Two threads keep latency low. More threads mostly burn CPU.
    options.SetIntraOpNumThreads(gpu ? 1 : threads);
    options.AddConfigEntry("session.intra_op.allow_spinning", "0");
    if (gpu) {
        // Records the GPU commands in the first run and replays them later, which saves a third or
        // more of the CPU time. It needs the same GPU buffers in each run: see Matting::infer.
        Ort::KeyValuePairs plugin;
        plugin.Add("enableGraphCapture", "1");
        options.AppendExecutionProvider_V2(const_cast<Ort::Env&>(env_), gpu_, plugin);
    } else {
        // The planned block comes on top of the memory from the first run. Without it, the medium
        // model needs 16 MB less.
        options.DisableMemPattern();
    }
    return Ort::Session(env_, (dir_ / "models" / (model + ".onnx")).c_str(), options);
}

Ort::Value Runtime::gpu_tensor(const std::vector<int64_t>& shape, Ort::Allocator& own) const {
    if (const auto memory = gpu_[0].GetMemoryInfo(OrtDeviceMemoryType_DEFAULT)) {
        auto shared = const_cast<Ort::Env&>(env_).GetSharedAllocator(memory);
        return Ort::Value::CreateTensor<float>(shared, shape.data(), shape.size());
    }
    // On macOS the plugin does not describe its shared memory.
    return Ort::Value::CreateTensor<float>(own, shape.data(), shape.size());
}

void Runtime::copy(const Ort::Value& from, Ort::Value& to) const {
    const OrtValue* source = from;
    OrtValue* target = to;
    Ort::ThrowOnError(Ort::GetApi().CopyTensors(env_, &source, &target, nullptr, 1));
}

// ---------------------------------------------------------------- Matting

Matting::Matting(const Runtime& rt, int tier, bool gpu)
    : rt_(rt),
      session_(rt.load(kModels[tier], gpu)),
      name_(std::string(kModels[tier]) + (gpu ? " (GPU)" : " (CPU)")),
      tier_(tier) {
    const auto shape = session_.GetInputTypeInfo(0).GetTensorTypeAndShapeInfo().GetShape();
    mask_.h = int(shape.at(2));
    mask_.w = int(shape.at(3));
    const size_t n = size_t(mask_.w) * mask_.h;
    input_.resize(3 * n);
    for (auto* v : {&alpha_, &smooth_, &guide_}) v->resize(n);
    mask_.a.resize(n);

    cpu_in_ = view<4>(input_, {1, 3, mask_.h, mask_.w});
    cpu_out_ = view<4>(alpha_, {1, 1, mask_.h, mask_.w});
    if (gpu) {
        gpu_memory_ = Ort::Allocator(session_, session_.GetMemoryInfoForInputs().at(0));
        gpu_in_ = rt.gpu_tensor({1, 3, mask_.h, mask_.w}, gpu_memory_);
        gpu_out_ = rt.gpu_tensor({1, 1, mask_.h, mask_.w}, gpu_memory_);
    }
}

const Mask& Matting::run(const Frame& f, bool half_rate) {
    const size_t n = mask_.a.size();
    float* const rgb = input_.data();
    to_rgb(f, mask_.w, mask_.h, rgb, rgb + n, rgb + 2 * n);

    if (half_rate && !gpu_in_ && !fresh_ && !skipped_ && is_still()) {
        skipped_ = true;
        return mask_;
    }
    infer();
    if (fresh_) {
        smooth_ = alpha_;
        std::copy_n(rgb + n, n, guide_.begin());
        fresh_ = false;
    }
    smooth(skipped_ ? kDoubleStep : kStep);
    skipped_ = false;
    return mask_;
}

bool Matting::is_still() const {
    const size_t n = mask_.a.size();
    const float* __restrict green = input_.data() + n;
    const float* __restrict guide = guide_.data();
    size_t moved = 0;
    for (size_t i = 0; i < n; i++) moved += std::abs(green[i] - guide[i]) > kMoved;
    return double(moved) < kMovedShare * double(n);
}

void Matting::infer() {
    const char* in[] = {"rgb"};
    const char* out[] = {"alpha"};
    const Ort::RunOptions options{nullptr};
    if (!gpu_in_) return session_.Run(options, in, &cpu_in_, 1, out, &cpu_out_, 1);
    rt_.copy(cpu_in_, gpu_in_);
    session_.Run(options, in, &gpu_in_, 1, out, &gpu_out_, 1);
    rt_.copy(gpu_out_, cpu_out_);
}

// Smooths the mask over time only where the picture is still. Moving areas use the new mask, so
// there is less flicker without ghost trails.
void Matting::smooth(float still) {
    const size_t n = mask_.a.size();
    const float* __restrict green = input_.data() + n;
    const float* __restrict alpha = alpha_.data();
    float* __restrict smooth = smooth_.data();
    float* __restrict guide = guide_.data();
    uint8_t* __restrict out = mask_.a.data();
    for (size_t i = 0; i < n; i++) {
        const float moved = unit((std::abs(green[i] - guide[i]) - 0.015f) * 20.0f);
        const float k = still + (1.0f - still) * moved;
        smooth[i] += (alpha[i] - smooth[i]) * k;
        guide[i] += (green[i] - guide[i]) * k;
        // Trim the faintest edge, where the old background colour shows through.
        out[i] = uint8_t(int(unit((smooth[i] - 0.08f) / 0.88f) * 255.0f + 0.5f));
    }
}

double Matting::benchmark(const Frame& sample) {
    using Clock = std::chrono::steady_clock;
    std::array<double, 9> ms;
    for (double& t : ms) {
        // Rest as a camera does. A CPU or GPU that never rests looks faster than it will be.
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        const auto begin = Clock::now();
        run(sample);
        t = std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
    }
    fresh_ = true;
    // The median of the last five. The first runs include shader compilation.
    std::sort(ms.begin() + 4, ms.end());
    return ms[6];
}

std::unique_ptr<Matting> pick_matting(const Runtime& rt, Device device, Quality quality,
                                      double period_ms, const Frame& sample, int first) {
    std::vector<bool> places;  // true for the GPU
    if (device != Device::Cpu && rt.has_gpu()) places.push_back(true);
    if (device != Device::Gpu || !rt.has_gpu()) places.push_back(false);

    std::unique_ptr<Matting> fastest;
    double fastest_ms = 0;
    for (const bool gpu : places) {
        try {
            if (quality != Quality::Auto)
                return std::make_unique<Matting>(rt, int(quality) - 1, gpu);
            const double budget = period_ms * (gpu ? kGpuBudget : kCpuBudget);
            const int start = gpu ? first : std::max(first, kFirstCpuTier);
            for (int tier = start; tier < Matting::kTiers; tier++) {
                auto candidate = std::make_unique<Matting>(rt, tier, gpu);
                const double ms = candidate->benchmark(sample);
                if (ms <= budget) return candidate;
                if (!fastest || ms < fastest_ms) {
                    fastest = std::move(candidate);
                    fastest_ms = ms;
                }
            }
        } catch (const Ort::Exception&) {
            if (!gpu) throw;  // A broken GPU driver must not stop the app.
        }
    }
    if (fastest) return fastest;
    return std::make_unique<Matting>(rt, Matting::kTiers - 1, false);
}

// ---------------------------------------------------------------- FaceDetector

namespace {
constexpr int kFaceSize = 128;  // width and height of the model input
constexpr int kAnchors = 896;
}  // namespace

FaceDetector::FaceDetector(const Runtime& rt)
    : session_(rt.load("face", false)),
      planes_(3 * kFaceSize * kFaceSize),
      input_(3 * kFaceSize * kFaceSize),
      boxes_(kAnchors * 16),
      scores_(kAnchors) {}

std::optional<Box> FaceDetector::run(const Frame& f) {
    // Scale the picture into the square input, with grey bars where it does not fill it.
    constexpr int S = kFaceSize;
    const float k = float(S) / float(std::max(f.w, f.h));
    const int w = std::max(2, int(f.w * k)), h = std::max(2, int(f.h * k));
    const int left = (S - w) / 2, top = (S - h) / 2;
    const size_t n = size_t(w) * h;
    to_rgb(f, w, h, planes_.data(), planes_.data() + n, planes_.data() + 2 * n);
    std::fill(input_.begin(), input_.end(), -1.0f);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            for (int c = 0; c < 3; c++)
                input_[size_t((y + top) * S + x + left) * 3 + c] =
                    planes_[c * n + size_t(y) * w + x] * 2.0f - 1.0f;

    const char* in[] = {"input"};
    const char* out[] = {"regressors", "classificators"};
    const auto input = view<4>(input_, {1, S, S, 3});
    Ort::Value output[] = {view<3>(boxes_, {1, kAnchors, 16}), view<3>(scores_, {1, kAnchors, 1})};
    session_.Run(Ort::RunOptions{nullptr}, in, &input, 1, out, output, 2);

    // The model gives boxes relative to anchors: a 16x16 grid with 2 per cell, then an 8x8 grid
    // with 6 per cell.
    auto box = [&](int i) {
        const bool fine = i < 512;
        const int grid = fine ? 16 : 8, cell = fine ? i / 2 : (i - 512) / 6;
        const float* r = &boxes_[size_t(i) * 16];
        const float cx = r[0] + (cell % grid + 0.5f) * S / grid;
        const float cy = r[1] + (cell / grid + 0.5f) * S / grid;
        return Box{cx - r[2] / 2, cy - r[3] / 2, r[2], r[3]};
    };
    auto score = [&](int i) {
        return 1.0f / (1.0f + std::exp(-std::clamp(scores_[i], -50.0f, 50.0f)));
    };

    // The person in front has the largest face.
    int best = -1;
    float best_size = 0;
    for (int i = 0; i < kAnchors; i++) {
        const float s = score(i), size = s * box(i).w;
        if (s > 0.5f && size > best_size) {
            best_size = size;
            best = i;
        }
    }
    if (best < 0) return std::nullopt;

    // Average the overlapping hits. This is steadier than the single best box.
    const Box b = box(best);
    Box sum;
    float total = 0;
    for (int i = 0; i < kAnchors; i++) {
        const float s = score(i);
        const Box r = box(i);
        const float dx = r.x + r.w / 2 - b.x - b.w / 2, dy = r.y + r.h / 2 - b.y - b.h / 2;
        if (s < 0.5f || std::abs(dx) > b.w / 3 || std::abs(dy) > b.h / 3) continue;
        sum.x += r.x * s;
        sum.y += r.y * s;
        sum.w += r.w * s;
        sum.h += r.h * s;
        total += s;
    }
    const float sx = float(f.w) / w / total, sy = float(f.h) / h / total;
    return Box{(sum.x - left * total) * sx, (sum.y - top * total) * sy, sum.w * sx, sum.h * sy};
}

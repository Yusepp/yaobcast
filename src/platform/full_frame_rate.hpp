#pragma once
#include <memory>
#include <string>

// In dim light many webcams halve their frame rate to expose longer. While this object lives, the
// camera must keep its full rate and use a darker, noisier picture instead. The destructor puts the
// old setting back. Cameras without this control are left alone.
class FullFrameRate {
public:
    explicit FullFrameRate(const std::string& camera_name);
    ~FullFrameRate();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

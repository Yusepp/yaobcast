#pragma once
#include <memory>
#include <string>

#include "image.hpp"

// A camera that other programs can open. One .cpp per operating system.
class VirtualCamera {
public:
    VirtualCamera(int w, int h, double fps);  // throws std::runtime_error
    ~VirtualCamera();

    void write(const Frame& frame);  // throws std::runtime_error
    const std::string& name() const { return name_; }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::string name_;
};

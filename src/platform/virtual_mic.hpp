#pragma once
#include <memory>

#include "audio.hpp"

// A microphone that other programs can select. One .cpp per sound system.
class VirtualMic {
public:
    VirtualMic();  // throws std::runtime_error
    ~VirtualMic();

    // The name to pick in other programs.
    static const char* public_name();

    void write(const float* samples, size_t n);
    void check() const;  // throws std::runtime_error when the connection is lost

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

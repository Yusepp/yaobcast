#include "platform/full_frame_rate.hpp"

// macOS offers no such control.
struct FullFrameRate::Impl {};

FullFrameRate::FullFrameRate(const std::string&) {}
FullFrameRate::~FullFrameRate() = default;

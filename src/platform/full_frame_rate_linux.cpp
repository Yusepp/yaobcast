#include <linux/videodev2.h>
#include <sys/ioctl.h>

#include "platform/full_frame_rate.hpp"
#include "platform/linux.hpp"

namespace {

bool set_priority(const FileDescriptor& device, int value) {
    v4l2_control control{V4L2_CID_EXPOSURE_AUTO_PRIORITY, value};
    return ioctl(device.get(), VIDIOC_S_CTRL, &control) == 0;
}

bool is_camera(const FileDescriptor& device, const std::string& name) {
    v4l2_capability about{};
    if (ioctl(device.get(), VIDIOC_QUERYCAP, &about) != 0) return false;
    // PipeWire can add text to the name of the card.
    const std::string card = reinterpret_cast<const char*>(about.card);
    return !card.empty() && name.find(card) != std::string::npos;
}

// True when the camera may lower its frame rate now.
bool has_priority(const FileDescriptor& device) {
    v4l2_control control{V4L2_CID_EXPOSURE_AUTO_PRIORITY, 0};
    return ioctl(device.get(), VIDIOC_G_CTRL, &control) == 0 && control.value != 0;
}

}  // namespace

struct FullFrameRate::Impl {
    FileDescriptor device;  // open only while the control is changed

    explicit Impl(const std::string& name) {
        for (int i = 0; i < 64 && !device; i++) {
            FileDescriptor found("/dev/video" + std::to_string(i), O_RDWR | O_NONBLOCK);
            if (found && is_camera(found, name) && has_priority(found) && set_priority(found, 0))
                device = std::move(found);
        }
    }
    ~Impl() {
        if (device) set_priority(device, 1);
    }
};

FullFrameRate::FullFrameRate(const std::string& name) : impl_(std::make_unique<Impl>(name)) {}
FullFrameRate::~FullFrameRate() = default;

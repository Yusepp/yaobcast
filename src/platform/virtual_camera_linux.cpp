#include <linux/videodev2.h>
#include <sys/ioctl.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <vector>

#include "platform/linux.hpp"
#include "platform/virtual_camera.hpp"

namespace {

std::vector<std::string> video_devices() {
    std::vector<std::string> paths;
    std::error_code ignored;
    for (const auto& entry : std::filesystem::directory_iterator("/dev", ignored))
        if (entry.path().filename().string().starts_with("video")) paths.push_back(entry.path());
    std::sort(paths.begin(), paths.end());
    return paths;
}

// The driver may change the format, so this compares the answer.
bool set_format(const FileDescriptor& device, unsigned w, unsigned h) {
    v4l2_format format{};
    format.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    auto& picture = format.fmt.pix;
    picture.width = w;
    picture.height = h;
    picture.pixelformat = V4L2_PIX_FMT_YUV420;
    picture.field = V4L2_FIELD_NONE;
    picture.colorspace = V4L2_COLORSPACE_SMPTE170M;
    picture.bytesperline = w;
    picture.sizeimage = w * h * 3 / 2;
    return ioctl(device.get(), VIDIOC_S_FMT, &format) == 0 && picture.width == w &&
           picture.height == h && picture.pixelformat == V4L2_PIX_FMT_YUV420;
}

// Optional, because the frames set the real pace.
void set_frame_rate(const FileDescriptor& device, double fps) {
    v4l2_streamparm rate{};
    rate.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    rate.parm.output.timeperframe = {1000, unsigned(std::lround(fps * 1000))};
    ioctl(device.get(), VIDIOC_S_PARM, &rate);
}

}  // namespace

struct VirtualCamera::Impl {
    FileDescriptor device;
};

VirtualCamera::VirtualCamera(int w, int h, double fps) {
    std::string why =
        "No virtual camera found. Load the v4l2loopback kernel module (see README.md).";
    for (const std::string& path : video_devices()) {
        FileDescriptor device(path, O_WRONLY);
        v4l2_capability about{};
        if (!device || ioctl(device.get(), VIDIOC_QUERYCAP, &about) != 0) continue;
        if (std::strcmp(reinterpret_cast<char*>(about.driver), "v4l2 loopback") != 0) continue;
        if (!set_format(device, unsigned(w), unsigned(h))) {
            why = path + " rejected " + std::to_string(w) + "x" + std::to_string(h) +
                  ". Close the programs that use the virtual camera, then try again.";
            continue;
        }
        set_frame_rate(device, fps);
        name_ = std::string(reinterpret_cast<char*>(about.card)) + " (" + path + ")";
        impl_ = std::make_unique<Impl>(std::move(device));
        return;
    }
    throw std::runtime_error(why);
}

VirtualCamera::~VirtualCamera() = default;

void VirtualCamera::write(const Frame& f) {
    ssize_t n;
    do n = ::write(impl_->device.get(), f.data.data(), f.data.size());
    while (n < 0 && errno == EINTR);
    if (n != ssize_t(f.data.size()))
        throw std::runtime_error(std::string("Virtual camera: ") + std::strerror(errno));
}

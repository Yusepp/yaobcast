#import <CoreMediaIO/CMIOHardware.h>
#import <SystemExtensions/SystemExtensions.h>

#include <cstring>
#include <mutex>
#include <stdexcept>
#include <vector>

#include "platform/camera_mac.hpp"
#include "platform/virtual_camera.hpp"

// ---------------------------------------------------------------- installation

// Asks macOS to install the camera extension that is inside the app, or to replace an older one.
@interface Installer : NSObject <OSSystemExtensionRequestDelegate>
@end

@implementation Installer {
    std::mutex _mutex;
    std::string _state;  // for the user
}

- (instancetype)init {
    if (!(self = [super init])) return nil;
    _state = "Installing the virtual camera...";
    dispatch_queue_t queue =
        dispatch_queue_create("io.github.yusepp.yaobcast.install", DISPATCH_QUEUE_SERIAL);
    OSSystemExtensionRequest* request =
        [OSSystemExtensionRequest activationRequestForExtension:kExtensionId queue:queue];
    request.delegate = self;
    [OSSystemExtensionManager.sharedManager submitRequest:request];
    return self;
}

- (std::string)state {
    std::scoped_lock lock(_mutex);
    return _state;
}

- (void)say:(std::string)text {
    std::scoped_lock lock(_mutex);
    _state = std::move(text);
}

- (OSSystemExtensionReplacementAction)request:(OSSystemExtensionRequest*)request
                  actionForReplacingExtension:(OSSystemExtensionProperties*)old
                                withExtension:(OSSystemExtensionProperties*)next {
    return [old.bundleVersion isEqual:next.bundleVersion]
               ? OSSystemExtensionReplacementActionCancel
               : OSSystemExtensionReplacementActionReplace;
}

- (void)requestNeedsUserApproval:(OSSystemExtensionRequest*)request {
    [self say:"Allow the Yaobcast camera in System Settings, General, Login Items & Extensions, "
              "Camera Extensions."];
}

- (void)request:(OSSystemExtensionRequest*)request
    didFinishWithResult:(OSSystemExtensionRequestResult)result {
    [self say:result == OSSystemExtensionRequestCompleted
                  ? "The virtual camera is starting..."
                  : "Restart the Mac to finish the virtual camera installation."];
}

- (void)request:(OSSystemExtensionRequest*)request didFailWithError:(NSError*)error {
    if (error.code == OSSystemExtensionErrorUnsupportedParentBundleLocation)
        return [self say:"Move Yaobcast to the Applications folder to get the virtual camera."];
    [self say:"macOS did not install the virtual camera: " +
              std::string(error.localizedDescription.UTF8String) + " (" +
              std::to_string(error.code) + ")"];
}
@end

// ---------------------------------------------------------------- finding the camera

namespace {

template <class T>
std::vector<T> read_list(CMIOObjectID object, CMIOObjectPropertySelector selector) {
    const CMIOObjectPropertyAddress address = {selector, kCMIOObjectPropertyScopeGlobal,
                                               kCMIOObjectPropertyElementMain};
    UInt32 size = 0, used = 0;
    if (CMIOObjectGetPropertyDataSize(object, &address, 0, nullptr, &size) != noErr) return {};
    std::vector<T> list(size / sizeof(T));
    if (list.empty() ||
        CMIOObjectGetPropertyData(object, &address, 0, nullptr, size, &used, list.data()) != noErr)
        return {};
    list.resize(used / sizeof(T));
    return list;
}

CMIODeviceID find_device() {
    for (const auto device :
         read_list<CMIODeviceID>(kCMIOObjectSystemObject, kCMIOHardwarePropertyDevices)) {
        const auto uid = read_list<CFStringRef>(device, kCMIODevicePropertyDeviceUID);
        if (uid.empty() || !uid[0]) continue;
        NSString* const text = CFBridgingRelease(uid[0]);
        if ([text caseInsensitiveCompare:kDeviceId] == NSOrderedSame) return device;
    }
    return 0;
}

// The stream that takes pictures. The other one gives them to programs.
CMIOStreamID find_sink(CMIODeviceID device) {
    constexpr UInt32 kToDevice = 0;
    for (const auto stream : read_list<CMIOStreamID>(device, kCMIODevicePropertyStreams)) {
        const auto direction = read_list<UInt32>(stream, kCMIOStreamPropertyDirection);
        if (!direction.empty() && direction[0] == kToDevice) return stream;
    }
    return 0;
}

void check(OSStatus status, const char* what) {
    if (status != noErr)
        throw std::runtime_error(std::string(what) + " (" + std::to_string(status) + ").");
}

void copy_picture(const Frame& f, const PixelLock& to) {
    for (int i = 0; i < f.h; i++)
        std::memcpy(to.plane(0) + size_t(i) * to.step(0), f.y() + size_t(i) * f.w, size_t(f.w));
    const int w = f.w / 2;
    for (int i = 0; i < f.h / 2; i++) {
        const uint8_t* __restrict u = f.u() + size_t(i) * w;
        const uint8_t* __restrict v = f.v() + size_t(i) * w;
        uint8_t* __restrict uv = to.plane(1) + size_t(i) * to.step(1);
        for (int x = 0; x < w; x++) {
            uv[2 * x] = u[x];
            uv[2 * x + 1] = v[x];
        }
    }
}

}  // namespace

// ---------------------------------------------------------------- VirtualCamera

struct VirtualCamera::Impl {
    int w, h;
    double fps;
    int full = 0;  // frames in a row that found no space in the queue
    CMIODeviceID device = 0;
    CMIOStreamID sink = 0;
    Cf<CMSimpleQueueRef> queue;
    Cf<CVPixelBufferPoolRef> pool;
    bool running = false;

    ~Impl() {
        if (running) CMIODeviceStopStream(device, sink);
    }
};

VirtualCamera::VirtualCamera(int w, int h, double fps)
    : impl_(std::make_unique<Impl>(w, h, fps)), name_("Yaobcast") {
    // Without this, macOS slows the program down when its window is covered.
    [[maybe_unused]] static const id awake = [NSProcessInfo.processInfo
        beginActivityWithOptions:NSActivityUserInitiatedAllowingIdleSystemSleep |
                                 NSActivityLatencyCritical
                          reason:@"Camera effects are running"];
    static Installer* const installer = [Installer new];

    Impl& m = *impl_;
    if (!(m.device = find_device())) throw std::runtime_error([installer state]);
    if (!(m.sink = find_sink(m.device)))
        throw std::runtime_error("The virtual camera has no input.");
    if (!(m.pool = make_pool(w, h))) throw std::runtime_error("No memory for the virtual camera.");

    // The function must exist, but this program looks at the queue by itself.
    auto queue_changed = [](CMIOStreamID, void*, void*) {};
    check(CMIOStreamCopyBufferQueue(m.sink, queue_changed, nullptr, m.queue.out()),
          "Cannot open the virtual camera");
    if (!m.queue) throw std::runtime_error("Cannot open the virtual camera.");
    check(CMIODeviceStartStream(m.device, m.sink), "Cannot start the virtual camera");
    m.running = true;
}

VirtualCamera::~VirtualCamera() = default;

void VirtualCamera::write(const Frame& f) {
    Impl& m = *impl_;
    if (f.w != m.w || f.h != m.h) throw std::runtime_error("The picture size changed.");

    // The camera extension empties the queue. If it does not for two seconds, it has stopped.
    if (CMSimpleQueueGetCount(m.queue.get()) >= CMSimpleQueueGetCapacity(m.queue.get())) {
        if (++m.full > 2 * m.fps)
            throw std::runtime_error("The virtual camera stopped. Starting it again...");
        return;
    }
    m.full = 0;

    Cf<CVPixelBufferRef> buffer;
    if (CVPixelBufferPoolCreatePixelBuffer(nullptr, m.pool.get(), buffer.out()) != kCVReturnSuccess)
        throw std::runtime_error("No memory for the virtual camera.");
    if (const PixelLock lock(buffer.get()); lock) copy_picture(f, lock);
    mark_bt601(buffer.get());

    // The queue does not keep a reference, so the reader releases the sample.
    auto sample = make_sample(buffer.get(), CMClockGetTime(CMClockGetHostTimeClock()));
    if (sample && CMSimpleQueueEnqueue(m.queue.get(), sample.get()) == noErr)
        (void)sample.release();
}

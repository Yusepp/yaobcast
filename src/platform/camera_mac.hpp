#pragma once
// Shared by the app and the camera extension.
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>

#include <cstdint>
#include <utility>

static NSString* const kExtensionId = @"io.github.yusepp.yaobcast.camera";
static NSString* const kDeviceId = @"3DB4963E-D35C-4BB6-94FF-836CF3F0EFE5";
static NSString* const kSourceId = @"E755FEBF-A34A-4898-A1FC-B3BD2C75D707";
static NSString* const kSinkId = @"B777B71D-1954-421C-8FC5-44DA902F9743";

inline constexpr OSType kPixelFormat = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;  // NV12

// Owns one reference to a Core Foundation object. ARC does this for Objective-C objects only.
template <class Ref>
class Cf {
public:
    Cf() = default;
    explicit Cf(Ref owned) : ref_(owned) {}
    Cf(const Cf& other) : ref_(other.ref_) {
        if (ref_) CFRetain(ref_);
    }
    Cf(Cf&& other) noexcept : ref_(std::exchange(other.ref_, nullptr)) {}
    Cf& operator=(Cf other) noexcept {
        std::swap(ref_, other.ref_);
        return *this;
    }
    ~Cf() {
        if (ref_) CFRelease(ref_);
    }

    // Adds a reference to an object that somebody else owns.
    static Cf share(Ref ref) {
        if (ref) CFRetain(ref);
        return Cf(ref);
    }

    explicit operator bool() const { return ref_ != nullptr; }
    Ref get() const { return ref_; }
    Ref release() { return std::exchange(ref_, nullptr); }
    // For functions that return a new object through a pointer.
    Ref* out() {
        *this = Cf();
        return &ref_;
    }

private:
    Ref ref_ = nullptr;
};

// Makes the memory of a pixel buffer usable for the CPU while this object lives.
class PixelLock {
public:
    explicit PixelLock(CVPixelBufferRef buffer)
        : buffer_(buffer), locked_(CVPixelBufferLockBaseAddress(buffer, 0) == kCVReturnSuccess) {}
    PixelLock(const PixelLock&) = delete;
    PixelLock& operator=(const PixelLock&) = delete;
    ~PixelLock() {
        if (locked_) CVPixelBufferUnlockBaseAddress(buffer_, 0);
    }

    explicit operator bool() const { return locked_; }
    uint8_t* plane(size_t i) const {
        return static_cast<uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(buffer_, i));
    }
    size_t step(size_t i) const { return CVPixelBufferGetBytesPerRowOfPlane(buffer_, i); }

private:
    CVPixelBufferRef buffer_;
    bool locked_;
};

// A pool of NV12 buffers that can go from one program to another.
inline Cf<CVPixelBufferPoolRef> make_pool(int w, int h) {
    NSDictionary* wanted = @{
        (id)kCVPixelBufferPixelFormatTypeKey : @(kPixelFormat),
        (id)kCVPixelBufferWidthKey : @(w),
        (id)kCVPixelBufferHeightKey : @(h),
        (id)kCVPixelBufferIOSurfacePropertiesKey : @{}
    };
    Cf<CVPixelBufferPoolRef> pool;
    CVPixelBufferPoolCreate(nullptr, nullptr, (__bridge CFDictionaryRef)wanted, pool.out());
    return pool;
}

inline void mark_bt601(CVPixelBufferRef buffer) {
    CVBufferSetAttachment(buffer, kCVImageBufferYCbCrMatrixKey,
                          kCVImageBufferYCbCrMatrix_ITU_R_601_4, kCVAttachmentMode_ShouldPropagate);
}

// A video frame for other programs. Empty when macOS refuses.
inline Cf<CMSampleBufferRef> make_sample(CVPixelBufferRef buffer, CMTime time) {
    Cf<CMFormatDescriptionRef> description;
    Cf<CMSampleBufferRef> sample;
    const CMSampleTimingInfo timing = {kCMTimeInvalid, time, kCMTimeInvalid};
    if (CMVideoFormatDescriptionCreateForImageBuffer(nullptr, buffer, description.out()) == noErr)
        CMSampleBufferCreateReadyWithImageBuffer(nullptr, buffer, description.get(), &timing,
                                                 sample.out());
    return sample;
}

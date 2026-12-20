#include "platform/windows.hpp"
// These need the types of windows.h.
#include <ks.h>
#include <ksmedia.h>
#include <ksproxy.h>
#include <mfidl.h>
#include <wrl/client.h>

#include <string_view>

#include "platform/full_frame_rate.hpp"

using Microsoft::WRL::ComPtr;

namespace {

// The interface IKsControl.
constexpr GUID kControlInterface{
    0x28F54685, 0x06FD, 0x11D2, {0xB2, 0x7A, 0x00, 0xA0, 0xC9, 0x22, 0x31, 0x96}};
constexpr GUID kCameraControls{
    0xC6E13370, 0x30AC, 0x11D0, {0xA1, 0x8C, 0x00, 0xA0, 0xC9, 0x11, 0x89, 0x56}};
constexpr ULONG kExposurePriority = 19;  // KSPROPERTY_CAMERACONTROL_AUTO_EXPOSURE_PRIORITY

std::wstring widen(const std::string& s) {
    const int size = int(s.size());
    std::wstring w(size_t(MultiByteToWideChar(CP_UTF8, 0, s.data(), size, nullptr, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), size, w.data(), int(w.size()));
    return w;
}

ComPtr<IMFMediaSource> open_camera(const std::wstring& wanted) {
    ComPtr<IMFMediaSource> camera;
    ComPtr<IMFAttributes> filter;
    if (FAILED(MFCreateAttributes(&filter, 1))) return camera;
    filter->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
                    MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    IMFActivate** found = nullptr;
    UINT32 count = 0;
    if (FAILED(MFEnumDeviceSources(filter.Get(), &found, &count))) return camera;

    const ComMemory<IMFActivate*[]> list{found};
    for (UINT32 i = 0; i < count; i++) {
        ComPtr<IMFActivate> device;
        device.Attach(list[i]);  // each entry must be released, also after the match
        WCHAR* text = nullptr;
        UINT32 length = 0;
        if (camera || FAILED(device->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &text,
                                                        &length)))
            continue;
        const ComMemory<WCHAR> name{text};
        if (wanted == std::wstring_view(text, length))
            device->ActivateObject(IID_PPV_ARGS(&camera));
    }
    return camera;
}

}  // namespace

// The control works next to the running video stream, because the Windows camera service shares the
// camera.
struct FullFrameRate::Impl {
    MediaFoundation media;  // first member: it must outlive the camera
    ComPtr<IMFMediaSource> source;
    ComPtr<IKsControl> control;
    bool changed = false;

    explicit Impl(const std::string& name) : source(open_camera(widen(name))) {
        if (!source) return;
        void** const out = reinterpret_cast<void**>(control.GetAddressOf());
        if (FAILED(source->QueryInterface(kControlInterface, out))) return;
        KSPROPERTY_CAMERACONTROL_S now{};
        changed = transfer(now, KSPROPERTY_TYPE_GET) && now.Value != 0 && set(0);
    }
    ~Impl() {
        if (changed) set(1);
        if (source) source->Shutdown();
    }

    bool set(LONG value) {
        KSPROPERTY_CAMERACONTROL_S p{};
        p.Value = value;
        p.Flags = KSPROPERTY_CAMERACONTROL_FLAGS_MANUAL;
        return transfer(p, KSPROPERTY_TYPE_SET);
    }
    bool transfer(KSPROPERTY_CAMERACONTROL_S& p, ULONG direction) {
        p.Property.Set = kCameraControls;
        p.Property.Id = kExposurePriority;
        p.Property.Flags = direction;
        ULONG size = 0;
        return SUCCEEDED(control->KsProperty(&p.Property, sizeof p, &p, sizeof p, &size));
    }
};

FullFrameRate::FullFrameRate(const std::string& name) : impl_(std::make_unique<Impl>(name)) {}
FullFrameRate::~FullFrameRate() = default;

#include <initguid.h>
// Defines the GUIDs of the headers below.
#include "platform/shared_frames_windows.hpp"

#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <thread>

#include "platform/virtual_camera.hpp"

using Microsoft::WRL::ComPtr;

// From mfvirtualcamera.h, which MinGW does not have.
MIDL_INTERFACE("1c08a864-ef6c-4c75-af59-5f2d68da9563")
IMFVirtualCamera : public IMFAttributes {
    virtual HRESULT STDMETHODCALLTYPE AddDeviceSourceInfo(LPCWSTR) = 0;
    virtual HRESULT STDMETHODCALLTYPE AddProperty(const void*, ULONG, const BYTE*, ULONG) = 0;
    virtual HRESULT STDMETHODCALLTYPE AddRegistryEntry(LPCWSTR, LPCWSTR, DWORD, const BYTE*,
                                                       ULONG) = 0;
    virtual HRESULT STDMETHODCALLTYPE Start(IMFAsyncCallback*) = 0;
    virtual HRESULT STDMETHODCALLTYPE Stop() = 0;
    virtual HRESULT STDMETHODCALLTYPE Remove() = 0;
};

namespace {

void check(HRESULT hr, const char* what) {
    if (SUCCEEDED(hr)) return;
    char text[160];
    std::snprintf(text, sizeof text, "%s (error 0x%08lX).", what, static_cast<unsigned long>(hr));
    throw std::runtime_error(text);
}

template <class Function>
Function find_function(const Library& library, const char* name) {
    if (!library) return nullptr;
    return reinterpret_cast<Function>(reinterpret_cast<void*>(GetProcAddress(library.get(), name)));
}

bool is_installed() {
    const auto key = std::wstring(L"CLSID\\") + kCameraClassText + L"\\InprocServer32";
    return RegGetValueW(HKEY_CLASSES_ROOT, key.c_str(), nullptr, RRF_RT_ANY, nullptr, nullptr,
                        nullptr) == ERROR_SUCCESS;
}

// Tells the camera DLL which format to offer.
void write_format(int w, int h, double fps) {
    CreateDirectoryW(kSharedFolder, nullptr);
    const File file{_wfopen(kSharedFormat, L"w")};
    if (!file) throw std::runtime_error("Cannot write C:\\ProgramData\\Yaobcast\\format.txt");
    std::fprintf(file.get(), "%d %d %ld\n", w, h, std::lround(fps * 1000));
}

ComPtr<IMFVirtualCamera> create_camera() {
    using Create = HRESULT(WINAPI*)(int type, int lifetime, int access, LPCWSTR name, LPCWSTR id,
                                    const GUID* categories, ULONG count, IMFVirtualCamera**);
    // Windows 10 does not have this library. It stays loaded, because Windows may still use it
    // after the camera is gone.
    static const Library library{
        LoadLibraryExW(L"mfsensorgroup.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)};
    const auto create = find_function<Create>(library, "MFCreateVirtualCamera");
    if (!create) throw std::runtime_error("The virtual camera needs Windows 11.");

    // Software camera, for as long as this program runs, for this user only.
    ComPtr<IMFVirtualCamera> camera;
    const HRESULT hr = create(0, 0, 0, L"Yaobcast", kCameraClassText, nullptr, 0, &camera);
    if (hr == E_ACCESSDENIED)
        throw std::runtime_error(
            "Windows blocks camera access. Allow it in Settings, Privacy & security, Camera.");
    check(hr, "Cannot create the virtual camera");
    return camera;
}

// Puts a picture into the next slot as NV12 and wakes the camera DLL.
void publish(SharedFramesView& view, const Frame& f) {
    const uint32_t next = view->count.load(std::memory_order_relaxed) + 1;
    uint8_t* out = view->nv12[next % 3];
    const size_t luma = size_t(f.w) * f.h;
    std::copy_n(f.y(), luma, out);
    uint8_t* __restrict uv = out + luma;
    const uint8_t* __restrict u = f.u();
    const uint8_t* __restrict v = f.v();
    for (size_t i = 0; i < luma / 4; i++) {
        uv[2 * i] = u[i];
        uv[2 * i + 1] = v[i];
    }
    view->size[next % 3] = {uint32_t(f.w), uint32_t(f.h)};
    view->count.store(next, std::memory_order_release);
    SetEvent(view.event());
}

}  // namespace

struct VirtualCamera::Impl {
    MediaFoundation media;  // first member: it must outlive the camera
    ComPtr<IMFVirtualCamera> camera;
    SharedFramesView shared;
    int w, h;
    int wait = 0;  // frames until the next look for the shared memory

    Impl(int width, int height, double fps) : w(width), h(height) {
        if (w > SharedFrames::kMaxW || h > SharedFrames::kMaxH)
            throw std::runtime_error("This camera mode is too large for the virtual camera.");
        if (!is_installed())
            throw std::runtime_error(
                "The virtual camera is not installed. Run install-camera.cmd once from the "
                "Yaobcast folder.");
        write_format(w, h, fps);
        camera = create_camera();
    }
    ~Impl() {
        if (camera) camera->Remove();
    }
};

VirtualCamera::VirtualCamera(int w, int h, double fps)
    : impl_(std::make_unique<Impl>(w, h, fps)), name_("Yaobcast Windows Virtual Camera") {
    check(impl_->camera->Start(nullptr), "Cannot start the virtual camera");
}

VirtualCamera::~VirtualCamera() = default;

void VirtualCamera::write(const Frame& f) {
    auto& [media, camera, shared, w, h, wait] = *impl_;
    if (f.w != w || f.h != h) throw std::runtime_error("The picture size changed.");
    // The memory exists from the moment a program first opens the camera.
    if (wait > 0) {
        wait--;
    } else if (shared.open()) {
        publish(shared, f);
    } else {
        wait = 10;
    }
}

// Loads the camera DLL into this program and reads pictures from it, as the Windows service would.
void test_virtual_camera() {
    const Library library{LoadLibraryW(L"yaobcast_camera.dll")};  // unloads after everything below
    const MediaFoundation media;
    Frame f;
    f.resize(1280, 720);
    write_format(f.w, f.h, 30);

    using GetClassObject = HRESULT(WINAPI*)(REFCLSID, REFIID, void**);
    const auto get = find_function<GetClassObject>(library, "DllGetClassObject");
    if (!get) throw std::runtime_error("yaobcast_camera.dll does not load");
    ComPtr<IClassFactory> factory;
    ComPtr<IMFActivate> activate;
    ComPtr<IMFMediaSource> source;
    ComPtr<IMFSourceReader> reader;
    check(get(kCameraClass, IID_PPV_ARGS(&factory)), "camera factory");
    check(factory->CreateInstance(nullptr, IID_PPV_ARGS(&activate)), "camera object");
    check(activate->ActivateObject(IID_PPV_ARGS(&source)), "camera source");
    check(MFCreateSourceReaderFromMediaSource(source.Get(), nullptr, &reader), "camera reader");

    // Writes pictures that get brighter with each frame.
    SharedFramesView view;
    if (!view.open()) throw std::runtime_error("no shared memory");
    const size_t luma = size_t(f.w) * f.h;
    const std::jthread writer([&](std::stop_token stop) {
        for (int i = 0; !stop.stop_requested(); i++) {
            std::fill_n(f.y(), luma, uint8_t(16 + i % 200));
            std::fill_n(f.u(), luma / 4, uint8_t(90));
            std::fill_n(f.v(), luma / 4, uint8_t(200));
            publish(view, f);
            Sleep(33);
        }
    });

    constexpr int kPictures = 40;
    int good = 0, last = 0;
    const ULONGLONG begin = GetTickCount64();
    for (int i = 0; i < kPictures; i++) {
        DWORD stream = 0, flags = 0, size = 0;
        LONGLONG time = 0;
        BYTE* p = nullptr;
        ComPtr<IMFSample> sample;
        ComPtr<IMFMediaBuffer> buffer;
        check(reader->ReadSample(DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0, &stream, &flags,
                                 &time, &sample),
              "read from the camera");
        if (!sample) continue;
        check(sample->ConvertToContiguousBuffer(&buffer), "camera picture");
        check(buffer->Lock(&p, nullptr, &size), "camera picture");
        if (size == luma * 3 / 2) {
            const bool flat = p[0] == p[luma - 1] && p[luma] == 90 && p[luma + 1] == 200;
            if (flat && p[0] > last) good++;
            last = p[0];
        }
        buffer->Unlock();
    }
    const double ms = double(std::max<ULONGLONG>(1, GetTickCount64() - begin));
    const double fps = kPictures * 1000.0 / ms;
    source->Shutdown();
    std::printf("virtual camera: %d of %d pictures are new and correct, %.1f fps\n", good,
                kPictures, fps);
    if (good < kPictures * 9 / 10 || fps < 20)
        throw std::runtime_error("the virtual camera lost pictures");
}

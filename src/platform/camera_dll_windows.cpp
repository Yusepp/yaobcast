// The camera as Windows sees it: a Media Foundation source in a COM DLL. Windows loads it into the
// camera service (Frame Server) when a program opens "Yaobcast". It only hands out pictures that
// the app put into shared memory.
#include <initguid.h>
// Defines the GUIDs of the headers below.
#include "platform/shared_frames_windows.hpp"

#include <devicetopology.h>
#include <ks.h>
#include <mferror.h>
#include <mfidl.h>
#include <sddl.h>
#include <wrl/client.h>

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <numeric>
#include <string>
#include <thread>
#include <vector>

using Microsoft::WRL::ComPtr;

// MF_DEVICESTREAM_STREAM_CATEGORY, _STREAM_ID, _FRAMESERVER_SHARED and
// _ATTRIBUTE_FRAMESOURCE_TYPES, and PINNAME_VIDEO_CAPTURE, which MinGW does not have.
DEFINE_GUID(kStreamCategory, 0x2939e7b8, 0xa62e, 0x4579, 0xb6, 0x74, 0xd4, 0x07, 0x3d, 0xfa, 0xbb,
            0xba);
DEFINE_GUID(kStreamId, 0x11bd5120, 0xd124, 0x446b, 0x88, 0xe6, 0x17, 0x06, 0x02, 0x57, 0xff, 0xf9);
DEFINE_GUID(kStreamShared, 0x1cb378e9, 0xb279, 0x41d4, 0xaf, 0x97, 0x34, 0xa2, 0x43, 0xe6, 0x83,
            0x20);
DEFINE_GUID(kStreamSourceTypes, 0x17145fd1, 0x1b2b, 0x423c, 0x80, 0x01, 0x2b, 0x68, 0x33, 0xed,
            0x35, 0x88);
DEFINE_GUID(kPinVideoCapture, 0xfb6c4281, 0x0353, 0x11d1, 0x90, 0x5f, 0x00, 0x00, 0xc0, 0xcc, 0x16,
            0xba);

// Returns the error of a COM call to the caller.
#define TRY(x)                       \
    do {                             \
        const HRESULT hr_ = (x);     \
        if (FAILED(hr_)) return hr_; \
    } while (0)

namespace {

HMODULE g_module;                // this DLL
std::atomic<long> g_objects{0};  // Windows may unload the DLL when there are none

// ---------------------------------------------------------------- video format

struct Format {
    int w = 1280, h = 720, fps1000 = 30000;

    bool is_valid() const {
        const bool w_ok = w >= 2 && w <= SharedFrames::kMaxW && w % 2 == 0;
        const bool h_ok = h >= 2 && h <= SharedFrames::kMaxH && h % 2 == 0;
        return w_ok && h_ok && fps1000 >= 1000 && fps1000 <= 240000;
    }
};

// Every user can write this file, so it is checked like any other input.
Format read_format() {
    const File file{_wfopen(kSharedFormat, L"r")};
    Format f;
    const bool complete = file && std::fscanf(file.get(), "%d %d %d", &f.w, &f.h, &f.fps1000) == 3;
    return complete && f.is_valid() ? f : Format{};
}

// Describes the format to Media Foundation.
HRESULT make_media_type(const Format& f, ComPtr<IMFMediaType>& type) {
    TRY(MFCreateMediaType(&type));
    const UINT32 w = UINT32(f.w), h = UINT32(f.h);
    const UINT32 divisor = UINT32(std::gcd(f.fps1000, 1000));
    const double bits = 12.0 * f.w * f.h * f.fps1000 / 1000;
    TRY(type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video));
    TRY(type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12));
    TRY(type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive));
    TRY(type->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE));
    TRY(type->SetUINT32(MF_MT_DEFAULT_STRIDE, w));
    TRY(type->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT601));
    TRY(type->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235));
    TRY(type->SetUINT32(MF_MT_AVG_BITRATE, UINT32(std::min(bits, 4e9))));
    TRY(MFSetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, w, h));
    TRY(MFSetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, UINT32(f.fps1000) / divisor,
                            1000 / divisor));
    return MFSetAttributeRatio(type.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
}

// ---------------------------------------------------------------- COM base

// Counts references. A new object belongs to its creator, so put it into a ComPtr with make().
template <class... Interfaces>
class Object : public Interfaces... {
public:
    Object() { g_objects++; }
    virtual ~Object() { g_objects--; }
    STDMETHODIMP_(ULONG) AddRef() override { return ULONG(++refs_); }
    STDMETHODIMP_(ULONG) Release() override {
        const long n = --refs_;
        if (n == 0) delete this;
        return ULONG(n);
    }

private:
    std::atomic<long> refs_{1};
};

template <class T>
ComPtr<T> make() {
    ComPtr<T> object;
    object.Attach(new T);
    return object;
}

// Answers "not supported" to every camera control.
#define NO_CAMERA_CONTROLS                                                       \
    STDMETHODIMP KsProperty(PKSPROPERTY, ULONG, void*, ULONG, ULONG*) override { \
        return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);                          \
    }                                                                            \
    STDMETHODIMP KsMethod(PKSMETHOD, ULONG, void*, ULONG, ULONG*) override {     \
        return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);                          \
    }                                                                            \
    STDMETHODIMP KsEvent(PKSEVENT, ULONG, void*, ULONG, ULONG*) override {       \
        return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);                          \
    }

// The queue locks itself and reports MF_E_SHUTDOWN after Shutdown().
#define EVENTS_FROM(queue)                                                                \
    STDMETHODIMP BeginGetEvent(IMFAsyncCallback* c, IUnknown* s) override {               \
        return queue->BeginGetEvent(c, s);                                                \
    }                                                                                     \
    STDMETHODIMP EndGetEvent(IMFAsyncResult* r, IMFMediaEvent** e) override {             \
        return queue->EndGetEvent(r, e);                                                  \
    }                                                                                     \
    STDMETHODIMP GetEvent(DWORD f, IMFMediaEvent** e) override {                          \
        return queue->GetEvent(f, e);                                                     \
    }                                                                                     \
    STDMETHODIMP QueueEvent(MediaEventType t, REFGUID g, HRESULT h, const PROPVARIANT* v) \
        override {                                                                        \
        return queue->QueueEventParamVar(t, g, h, v);                                     \
    }

// ---------------------------------------------------------------- Stream

// The video stream. Programs ask for one picture at a time, and a worker thread answers.
class Stream final : public Object<IMFMediaStream, IKsControl> {
public:
    HRESULT init(IMFMediaSource* parent) {
        parent_ = parent;
        format_ = read_format();
        TRY(create_shared_memory());
        TRY(MFCreateEventQueue(&events_));
        TRY(MFCreateAttributes(&attributes_, 4));

        // One stream with one format.
        ComPtr<IMFMediaType> type;
        TRY(make_media_type(format_, type));
        IMFMediaType* types[] = {type.Get()};
        TRY(MFCreateStreamDescriptor(0, 1, types, &descriptor_));
        ComPtr<IMFMediaTypeHandler> handler;
        TRY(descriptor_->GetMediaTypeHandler(&handler));
        TRY(handler->SetCurrentMediaType(type.Get()));

        // The camera service wants these on the stream and on its descriptor.
        for (IMFAttributes* a :
             {attributes_.Get(), static_cast<IMFAttributes*>(descriptor_.Get())}) {
            TRY(a->SetGUID(kStreamCategory, kPinVideoCapture));
            TRY(a->SetUINT32(kStreamId, 0));
            TRY(a->SetUINT32(kStreamShared, 1));
            TRY(a->SetUINT32(kStreamSourceTypes, 1));  // colour
        }
        return S_OK;
    }
    ~Stream() override { halt(); }

    IMFStreamDescriptor* descriptor() const { return descriptor_.Get(); }
    IMFAttributes* attributes() const { return attributes_.Get(); }

    HRESULT start() {
        halt();
        worker_ = std::jthread([this](std::stop_token stop) { work(stop); });
        running_ = true;
        return events_->QueueEventParamVar(MEStreamStarted, GUID_NULL, S_OK, nullptr);
    }
    HRESULT stop() {
        if (!running_) return S_OK;
        halt();
        return events_->QueueEventParamVar(MEStreamStopped, GUID_NULL, S_OK, nullptr);
    }
    void shutdown() {
        halt();
        {
            std::scoped_lock lock(mutex_);
            parent_ = nullptr;
        }
        if (events_) events_->Shutdown();
    }

    STDMETHODIMP QueryInterface(REFIID id, void** out) override {
        if (!out) return E_POINTER;
        if (id == IID_IUnknown || id == IID_IMFMediaEventGenerator || id == IID_IMFMediaStream)
            *out = static_cast<IMFMediaStream*>(this);
        else if (id == __uuidof(IKsControl))
            *out = static_cast<IKsControl*>(this);
        else
            return *out = nullptr, E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    EVENTS_FROM(events_)
    NO_CAMERA_CONTROLS
    STDMETHODIMP GetMediaSource(IMFMediaSource** out) override {
        std::scoped_lock lock(mutex_);
        if (!parent_) return MF_E_SHUTDOWN;
        (*out = parent_)->AddRef();
        return S_OK;
    }
    STDMETHODIMP GetStreamDescriptor(IMFStreamDescriptor** out) override {
        return descriptor_.CopyTo(out);
    }
    STDMETHODIMP RequestSample(IUnknown* token) override {
        if (!running_) return MF_E_INVALIDREQUEST;
        std::scoped_lock lock(mutex_);
        requests_.emplace_back(token);
        wake_.notify_one();
        return S_OK;
    }

private:
    // Everyone on this computer may connect: the service, the app, and tests.
    HRESULT create_shared_memory() {
        static constexpr wchar_t kRights[] =
            L"D:(A;;GA;;;SY)(A;;GA;;;LS)(A;;GA;;;BA)(A;;GRGWGX;;;IU)(A;;GA;;;OW)";
        void* rights = nullptr;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(kRights, SDDL_REVISION_1, &rights,
                                                                  nullptr))
            return E_FAIL;
        const Owned<void, LocalFree> owner{rights};
        SECURITY_ATTRIBUTES security{sizeof security, rights, FALSE};
        return shared_.create(security) ? S_OK : E_FAIL;
    }

    void halt() {
        running_ = false;
        worker_ = {};  // asks the thread to stop and waits for it
        std::scoped_lock lock(mutex_);
        requests_.clear();
    }

    uint32_t newest() const { return shared_->count.load(std::memory_order_acquire); }

    // Waits for the next request. Returns false when the stream stops.
    bool next_request(std::stop_token stop, ComPtr<IUnknown>& token) {
        std::unique_lock lock(mutex_);
        if (!wake_.wait(lock, stop, [&] { return !requests_.empty(); })) return false;
        token = std::move(requests_.front());
        requests_.pop_front();
        return true;
    }

    void work(std::stop_token stop) {
        // Black until the app sends something.
        const size_t luma = size_t(format_.w) * format_.h;
        std::vector<uint8_t> picture(luma * 3 / 2, 128);
        std::fill_n(picture.begin(), luma, uint8_t(16));

        uint32_t seen = newest() - 1;
        while (true) {
            ComPtr<IUnknown> token;
            if (!next_request(stop, token)) return;
            // Answer with the next new picture. Repeat the last one if the app is quiet.
            for (int i = 0; i < 12 && !stop.stop_requested() && newest() == seen; i++)
                WaitForSingleObject(shared_.event(), 16);
            if (stop.stop_requested()) return;
            if (const uint32_t now = newest(); now != seen) {
                seen = now;
                const auto size = shared_->size[now % 3];
                if (size.w == uint32_t(format_.w) && size.h == uint32_t(format_.h))
                    std::memcpy(picture.data(), shared_->nv12[now % 3], picture.size());
            }
            if (const HRESULT hr = send(picture, token.Get()); FAILED(hr))
                events_->QueueEventParamVar(MEError, GUID_NULL, hr, nullptr);
        }
    }

    HRESULT send(const std::vector<uint8_t>& picture, IUnknown* token) {
        ComPtr<IMFMediaBuffer> buffer;
        ComPtr<IMF2DBuffer> flat;
        ComPtr<IMFSample> sample;
        TRY(MFCreate2DMediaBuffer(DWORD(format_.w), DWORD(format_.h), MFVideoFormat_NV12.Data1,
                                  FALSE, &buffer));
        TRY(buffer.As(&flat));
        TRY(flat->ContiguousCopyFrom(picture.data(), DWORD(picture.size())));
        TRY(buffer->SetCurrentLength(DWORD(picture.size())));
        TRY(MFCreateSample(&sample));
        TRY(sample->AddBuffer(buffer.Get()));
        TRY(sample->SetSampleTime(MFGetSystemTime()));
        TRY(sample->SetSampleDuration(10'000'000'000LL / format_.fps1000));
        if (token) TRY(sample->SetUnknown(MFSampleExtension_Token, token));
        return events_->QueueEventParamUnk(MEMediaSample, GUID_NULL, S_OK, sample.Get());
    }

    Format format_;
    SharedFramesView shared_;
    ComPtr<IMFMediaEventQueue> events_;
    ComPtr<IMFAttributes> attributes_;
    ComPtr<IMFStreamDescriptor> descriptor_;
    std::mutex mutex_;
    IMFMediaSource* parent_ = nullptr;  // not counted: the parent owns this object
    std::condition_variable_any wake_;
    std::deque<ComPtr<IUnknown>> requests_;
    std::atomic<bool> running_{false};
    std::jthread worker_;
};

// ---------------------------------------------------------------- Source

// The camera itself. It has one stream.
class Source final : public Object<IMFMediaSourceEx, IMFGetService, IKsControl> {
public:
    HRESULT init(IMFAttributes* from) {
        TRY(MFCreateEventQueue(&events_));
        TRY(MFCreateAttributes(&attributes_, 8));
        if (from) TRY(from->CopyAllItems(attributes_.Get()));
        stream_ = make<Stream>();
        TRY(stream_->init(this));
        IMFStreamDescriptor* streams[] = {stream_->descriptor()};
        TRY(MFCreatePresentationDescriptor(1, streams, &presentation_));
        return presentation_->SelectStream(0);
    }
    ~Source() override { Shutdown(); }

    STDMETHODIMP QueryInterface(REFIID id, void** out) override {
        if (!out) return E_POINTER;
        if (id == IID_IUnknown || id == IID_IMFMediaEventGenerator || id == IID_IMFMediaSource ||
            id == IID_IMFMediaSourceEx)
            *out = static_cast<IMFMediaSourceEx*>(this);
        else if (id == IID_IMFGetService)
            *out = static_cast<IMFGetService*>(this);
        else if (id == __uuidof(IKsControl))
            *out = static_cast<IKsControl*>(this);
        else
            return *out = nullptr, E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    EVENTS_FROM(events_)
    NO_CAMERA_CONTROLS
    STDMETHODIMP GetService(REFGUID, REFIID, void** out) override {
        if (out) *out = nullptr;
        return MF_E_UNSUPPORTED_SERVICE;
    }
    STDMETHODIMP GetCharacteristics(DWORD* out) override {
        return *out = MFMEDIASOURCE_IS_LIVE, S_OK;
    }
    STDMETHODIMP CreatePresentationDescriptor(IMFPresentationDescriptor** out) override {
        std::scoped_lock lock(mutex_);
        return closed_ ? MF_E_SHUTDOWN : presentation_->Clone(out);
    }
    STDMETHODIMP Start(IMFPresentationDescriptor* wanted, const GUID* time_format,
                       const PROPVARIANT*) override {
        if (!wanted) return E_POINTER;
        if (time_format && *time_format != GUID_NULL) return MF_E_UNSUPPORTED_TIME_FORMAT;
        std::scoped_lock lock(mutex_);
        if (closed_) return MF_E_SHUTDOWN;
        BOOL selected = FALSE;
        ComPtr<IMFStreamDescriptor> d;
        TRY(wanted->GetStreamDescriptorByIndex(0, &selected, &d));
        if (selected) {
            TRY(events_->QueueEventParamUnk(announced_ ? MEUpdatedStream : MENewStream, GUID_NULL,
                                            S_OK, static_cast<IMFMediaStream*>(stream_.Get())));
            announced_ = true;
            TRY(stream_->start());
        } else {
            TRY(stream_->stop());
        }
        PROPVARIANT now{};
        now.vt = VT_I8;
        now.hVal.QuadPart = MFGetSystemTime();
        return events_->QueueEventParamVar(MESourceStarted, GUID_NULL, S_OK, &now);
    }
    STDMETHODIMP Stop() override {
        std::scoped_lock lock(mutex_);
        if (closed_) return MF_E_SHUTDOWN;
        TRY(stream_->stop());
        return events_->QueueEventParamVar(MESourceStopped, GUID_NULL, S_OK, nullptr);
    }
    STDMETHODIMP Pause() override { return MF_E_INVALID_STATE_TRANSITION; }
    STDMETHODIMP Shutdown() override {
        std::scoped_lock lock(mutex_);
        if (closed_) return MF_E_SHUTDOWN;
        closed_ = true;
        if (stream_) stream_->shutdown();
        if (events_) events_->Shutdown();
        return S_OK;
    }
    STDMETHODIMP GetSourceAttributes(IMFAttributes** out) override {
        return attributes_.CopyTo(out);
    }
    STDMETHODIMP GetStreamAttributes(DWORD id, IMFAttributes** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (id != 0) return MF_E_INVALIDSTREAMNUMBER;
        (*out = stream_->attributes())->AddRef();
        return S_OK;
    }
    // Nothing to do, because the pictures are in normal memory.
    STDMETHODIMP SetD3DManager(IUnknown*) override { return S_OK; }

private:
    std::mutex mutex_;
    bool closed_ = false, announced_ = false;
    ComPtr<IMFMediaEventQueue> events_;
    ComPtr<IMFAttributes> attributes_;
    ComPtr<IMFPresentationDescriptor> presentation_;
    ComPtr<Stream> stream_;
};

// ---------------------------------------------------------------- Activate and Factory

// Windows gives its settings to this object, then asks it for the source.
class Activate final : public Object<IMFActivate> {
public:
    HRESULT init() { return MFCreateAttributes(&a_, 8); }
    STDMETHODIMP QueryInterface(REFIID id, void** out) override {
        if (!out) return E_POINTER;
        if (id != IID_IUnknown && id != IID_IMFAttributes && id != IID_IMFActivate)
            return *out = nullptr, E_NOINTERFACE;
        *out = static_cast<IMFActivate*>(this);
        AddRef();
        return S_OK;
    }
    STDMETHODIMP ActivateObject(REFIID id, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (!source_) {
            auto source = make<Source>();
            TRY(source->init(a_.Get()));
            source_ = std::move(source);
        }
        return source_->QueryInterface(id, out);
    }
    STDMETHODIMP ShutdownObject() override {
        if (source_) source_->Shutdown();
        source_.Reset();
        return S_OK;
    }
    STDMETHODIMP DetachObject() override { return source_.Reset(), S_OK; }

    // IMFAttributes: everything goes to `a_`.
    STDMETHODIMP GetItem(REFGUID k, PROPVARIANT* v) override { return a_->GetItem(k, v); }
    STDMETHODIMP GetItemType(REFGUID k, MF_ATTRIBUTE_TYPE* v) override {
        return a_->GetItemType(k, v);
    }
    STDMETHODIMP CompareItem(REFGUID k, REFPROPVARIANT v, WINBOOL* r) override {
        return a_->CompareItem(k, v, r);
    }
    STDMETHODIMP Compare(IMFAttributes* o, MF_ATTRIBUTES_MATCH_TYPE t, WINBOOL* r) override {
        return a_->Compare(o, t, r);
    }
    STDMETHODIMP GetUINT32(REFGUID k, UINT32* v) override { return a_->GetUINT32(k, v); }
    STDMETHODIMP GetUINT64(REFGUID k, UINT64* v) override { return a_->GetUINT64(k, v); }
    STDMETHODIMP GetDouble(REFGUID k, double* v) override { return a_->GetDouble(k, v); }
    STDMETHODIMP GetGUID(REFGUID k, GUID* v) override { return a_->GetGUID(k, v); }
    STDMETHODIMP GetStringLength(REFGUID k, UINT32* n) override {
        return a_->GetStringLength(k, n);
    }
    STDMETHODIMP GetString(REFGUID k, WCHAR* v, UINT32 n, UINT32* l) override {
        return a_->GetString(k, v, n, l);
    }
    STDMETHODIMP GetAllocatedString(REFGUID k, WCHAR** v, UINT32* l) override {
        return a_->GetAllocatedString(k, v, l);
    }
    STDMETHODIMP GetBlobSize(REFGUID k, UINT32* n) override { return a_->GetBlobSize(k, n); }
    STDMETHODIMP GetBlob(REFGUID k, UINT8* v, UINT32 n, UINT32* l) override {
        return a_->GetBlob(k, v, n, l);
    }
    STDMETHODIMP GetAllocatedBlob(REFGUID k, UINT8** v, UINT32* l) override {
        return a_->GetAllocatedBlob(k, v, l);
    }
    STDMETHODIMP GetUnknown(REFGUID k, REFIID i, void** v) override {
        return a_->GetUnknown(k, i, v);
    }
    STDMETHODIMP SetItem(REFGUID k, REFPROPVARIANT v) override { return a_->SetItem(k, v); }
    STDMETHODIMP DeleteItem(REFGUID k) override { return a_->DeleteItem(k); }
    STDMETHODIMP DeleteAllItems() override { return a_->DeleteAllItems(); }
    STDMETHODIMP SetUINT32(REFGUID k, UINT32 v) override { return a_->SetUINT32(k, v); }
    STDMETHODIMP SetUINT64(REFGUID k, UINT64 v) override { return a_->SetUINT64(k, v); }
    STDMETHODIMP SetDouble(REFGUID k, double v) override { return a_->SetDouble(k, v); }
    STDMETHODIMP SetGUID(REFGUID k, REFGUID v) override { return a_->SetGUID(k, v); }
    STDMETHODIMP SetString(REFGUID k, const WCHAR* v) override { return a_->SetString(k, v); }
    STDMETHODIMP SetBlob(REFGUID k, const UINT8* v, UINT32 n) override {
        return a_->SetBlob(k, v, n);
    }
    STDMETHODIMP SetUnknown(REFGUID k, IUnknown* v) override { return a_->SetUnknown(k, v); }
    STDMETHODIMP LockStore() override { return a_->LockStore(); }
    STDMETHODIMP UnlockStore() override { return a_->UnlockStore(); }
    STDMETHODIMP GetCount(UINT32* n) override { return a_->GetCount(n); }
    STDMETHODIMP GetItemByIndex(UINT32 i, GUID* k, PROPVARIANT* v) override {
        return a_->GetItemByIndex(i, k, v);
    }
    STDMETHODIMP CopyAllItems(IMFAttributes* to) override { return a_->CopyAllItems(to); }

private:
    ComPtr<IMFAttributes> a_;
    ComPtr<Source> source_;
};

// Windows gets this from the DLL and makes Activate objects with it.
class Factory final : public Object<IClassFactory> {
public:
    STDMETHODIMP QueryInterface(REFIID id, void** out) override {
        if (!out) return E_POINTER;
        if (id != IID_IUnknown && id != IID_IClassFactory) return *out = nullptr, E_NOINTERFACE;
        *out = static_cast<IClassFactory*>(this);
        AddRef();
        return S_OK;
    }
    STDMETHODIMP CreateInstance(IUnknown* outer, REFIID id, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        const auto activate = make<Activate>();
        TRY(activate->init());
        return activate->QueryInterface(id, out);
    }
    STDMETHODIMP LockServer(WINBOOL lock) override { return g_objects += lock ? 1 : -1, S_OK; }
};

// ---------------------------------------------------------------- registration

// The camera service runs as another user, so the entry must be in HKEY_LOCAL_MACHINE.
const std::wstring kKey = std::wstring(L"Software\\Classes\\CLSID\\") + kCameraClassText;

HRESULT set_value(const std::wstring& key, const wchar_t* name, const std::wstring& value) {
    const DWORD bytes = DWORD((value.size() + 1) * sizeof(wchar_t));
    return HRESULT_FROM_WIN32(
        RegSetKeyValueW(HKEY_LOCAL_MACHINE, key.c_str(), name, REG_SZ, value.c_str(), bytes));
}

}  // namespace

extern "C" {

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, void*) {
    if (reason == DLL_PROCESS_ATTACH) g_module = module;
    return TRUE;
}

__declspec(dllexport) HRESULT WINAPI DllGetClassObject(REFCLSID c, REFIID id, void** out) {
    if (c != kCameraClass) return CLASS_E_CLASSNOTAVAILABLE;
    return make<Factory>()->QueryInterface(id, out);
}

__declspec(dllexport) HRESULT WINAPI DllCanUnloadNow() {
    return g_objects == 0 ? S_OK : S_FALSE;
}

__declspec(dllexport) HRESULT WINAPI DllRegisterServer() {
    wchar_t path[MAX_PATH];
    const DWORD n = GetModuleFileNameW(g_module, path, MAX_PATH);
    if (n == 0 || n == MAX_PATH) return E_FAIL;
    TRY(set_value(kKey, nullptr, L"Yaobcast virtual camera"));
    TRY(set_value(kKey + L"\\InprocServer32", nullptr, path));
    return set_value(kKey + L"\\InprocServer32", L"ThreadingModel", L"Both");
}

__declspec(dllexport) HRESULT WINAPI DllUnregisterServer() {
    return HRESULT_FROM_WIN32(RegDeleteTreeW(HKEY_LOCAL_MACHINE, kKey.c_str()));
}
}

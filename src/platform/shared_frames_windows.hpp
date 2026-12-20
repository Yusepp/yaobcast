#pragma once
// The app writes pictures into shared memory. The camera DLL, which Windows loads into its camera
// service, reads them.
#include <atomic>
#include <cstdint>
#include <string>

#include "platform/windows.hpp"

// {0E128F3A-CD7D-4DAE-9489-7EFB1666DB32}
inline constexpr GUID kCameraClass{
    0x0e128f3a, 0xcd7d, 0x4dae, {0x94, 0x89, 0x7e, 0xfb, 0x16, 0x66, 0xdb, 0x32}};
inline constexpr wchar_t kCameraClassText[] = L"{0E128F3A-CD7D-4DAE-9489-7EFB1666DB32}";
inline constexpr wchar_t kSharedFolder[] = L"C:\\ProgramData\\Yaobcast";
// Holds "width height fps*1000".
inline constexpr wchar_t kSharedFormat[] = L"C:\\ProgramData\\Yaobcast\\format.txt";

// The newest picture is in slot `count % 3`, so a reader has two frame times to copy it.
struct SharedFrames {
    static constexpr int kMaxW = 4096, kMaxH = 2304;
    static constexpr size_t kSlot = size_t(kMaxW) * kMaxH * 3 / 2;
    struct Size {
        uint32_t w, h;
    };

    std::atomic<uint32_t> count;
    Size size[3];
    alignas(4096) uint8_t nv12[3][kSlot];  // unused pages cost no memory
};

// Maps the memory and the "new picture" event. Only a service may create global names, so the DLL
// creates them and the app opens them. Local names let both run in one session for tests.
class SharedFramesView {
public:
    bool create(SECURITY_ATTRIBUTES& security) {
        const unsigned long long size = sizeof(SharedFrames);
        return connect([&](const wchar_t* memory, const wchar_t* event) {
            memory_.reset(CreateFileMappingW(INVALID_HANDLE_VALUE, &security, PAGE_READWRITE,
                                             DWORD(size >> 32), DWORD(size), memory));
            event_.reset(CreateEventW(&security, FALSE, FALSE, event));
        });
    }
    bool open() {
        return connect([&](const wchar_t* memory, const wchar_t* event) {
            memory_.reset(OpenFileMappingW(kAccess, FALSE, memory));
            event_.reset(OpenEventW(EVENT_MODIFY_STATE | SYNCHRONIZE, FALSE, event));
        });
    }

    SharedFrames* operator->() const { return frames_.get(); }
    HANDLE event() const { return event_.get(); }

private:
    static constexpr DWORD kAccess = FILE_MAP_READ | FILE_MAP_WRITE;

    template <class Connect>
    bool connect(Connect get_handles) {
        if (frames_) return true;
        for (const std::wstring scope : {L"Global\\", L"Local\\"}) {
            get_handles((scope + L"YaobcastFrames").c_str(), (scope + L"YaobcastEvent").c_str());
            if (!memory_ || !event_) continue;
            frames_.reset(static_cast<SharedFrames*>(
                MapViewOfFile(memory_.get(), kAccess, 0, 0, sizeof(SharedFrames))));
            if (frames_) return true;
        }
        return false;
    }

    Handle memory_, event_;
    Owned<SharedFrames, UnmapViewOfFile> frames_;  // last member: it needs the memory
};

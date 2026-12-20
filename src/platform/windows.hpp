#pragma once
#include <windows.h>
// Needs the types of windows.h.
#include <mfapi.h>
#include <objbase.h>

#include <cstdio>
#include <type_traits>

#include "raii.hpp"

using Handle = Owned<void, CloseHandle>;
using Library = Owned<std::remove_pointer_t<HMODULE>, FreeLibrary>;
using File = Owned<std::FILE, std::fclose>;
template <class T>
using ComMemory = Owned<T, CoTaskMemFree>;

// COM and Media Foundation for the current thread. It must outlive all COM objects of its owner.
class MediaFoundation {
public:
    MediaFoundation() = default;
    MediaFoundation(const MediaFoundation&) = delete;
    MediaFoundation& operator=(const MediaFoundation&) = delete;
    ~MediaFoundation() {
        if (media_) MFShutdown();
        if (com_) CoUninitialize();
    }

private:
    const bool com_ = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    const bool media_ = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE));
};

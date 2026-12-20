#pragma once
#include <SDL3/SDL.h>

#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

#include "raii.hpp"

template <class T>
using SdlMemory = Owned<T, SDL_free>;
using SdlSurface = Owned<SDL_Surface, SDL_DestroySurface>;

[[noreturn]] inline void throw_sdl_error(const std::string& what = "") {
    throw std::runtime_error(what + SDL_GetError());
}

// Copies a list that SDL allocates. `query` gets a pointer to the length, as SDL_GetCameras does.
template <class Query>
auto sdl_list(Query query) {
    using Item = std::remove_pointer_t<std::invoke_result_t<Query, int*>>;
    int count = 0;
    const SdlMemory<Item[]> items{query(&count)};
    return items ? std::vector<Item>(items.get(), items.get() + count) : std::vector<Item>();
}

// Put one at the top of each std::thread that calls SDL. SDL keeps its last error per thread, and
// frees it by itself only in threads that SDL started.
struct SdlThread {
    SdlThread() = default;
    SdlThread(const SdlThread&) = delete;
    SdlThread& operator=(const SdlThread&) = delete;
    ~SdlThread() { SDL_CleanupTLS(); }
};

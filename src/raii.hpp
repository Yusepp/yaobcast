#pragma once
#include <memory>

// A std::unique_ptr for a C handle and the function that frees it:
//   Owned<SDL_Window, SDL_DestroyWindow> window{SDL_CreateWindow(...)};
template <auto Free>
struct FreeWith {
    void operator()(auto* handle) const { Free(handle); }
};
template <class T, auto Free>
using Owned = std::unique_ptr<T, FreeWith<Free>>;

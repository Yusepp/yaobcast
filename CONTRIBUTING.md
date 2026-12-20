# Contributing

Bug reports and pull requests are welcome.

1. Build the program and run its self-test, as the [README](README.md#build) shows. The self-test needs no camera, microphone or display.
2. Keep the change small, and give every resource an owner that frees it. `src/raii.hpp` helps with C handles.
3. Add a check to `src/selftest.cpp` when you add logic.
4. Format the code: `clang-format -i src/*.?pp src/platform/*`.

Every pull request is built and tested on Linux, Windows and macOS.

To look for memory errors and leaks, make a second build with the sanitizers and run its self-test:

```sh
cmake -S . -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=None -DCMAKE_CXX_FLAGS="-O1 -g -fsanitize=address,undefined"
cmake --build build-asan
build-asan/bin/yaobcast --selftest
```

A new model or library needs a licence that fits GPL-3.0, a pinned SHA-256 in `cmake/dependencies.cmake`, and its licence text in `licenses/`.

## Release

Set the version in `CMakeLists.txt`, commit, then push a tag such as `v0.0.2`. GitHub Actions builds, tests and publishes it.

# Builds the program on any computer with Docker:
#   docker build --output dist .                  Windows
#   docker build --target linux --output dist .   Linux, for systems with glibc 2.36 or later

# ---- Linux
FROM debian:12 AS build-linux
RUN apt-get update && apt-get install -y --no-install-recommends \
  ca-certificates cmake g++ ninja-build nasm pkg-config \
  libpipewire-0.3-dev libpulse-dev libasound2-dev libudev-dev libdbus-1-dev \
  libwayland-dev libxkbcommon-dev libdecor-0-dev libegl-dev libgl-dev libgles-dev libdrm-dev libgbm-dev \
  libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxfixes-dev libxi-dev libxss-dev libxtst-dev
COPY . /src
# The cache keeps the big downloads between builds.
RUN --mount=type=cache,id=yaobcast-linux,target=/build \
  cmake -S /src -B /build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUNDLED=ON \
  && cmake --build /build && strip /build/bin/yaobcast && /build/bin/yaobcast --selftest && cp -r /build/bin /out

FROM scratch AS linux
COPY --from=build-linux /out /

# ---- Windows
FROM alpine:3.23 AS tools
RUN apk add --no-cache mingw-w64-gcc cmake ninja nasm pkgconf make
WORKDIR /deps
ADD --checksum=sha256:ae41d22d9ce52214e9d691415caaa1205d9e3eedd0a903a87b0202dba73975c0 \
  https://github.com/libsdl-org/SDL/releases/download/release-3.4.22/SDL3-devel-3.4.22-mingw.tar.gz sdl.tgz
ADD --checksum=sha256:6d47c2b56790451c118a7a5d6a905c7a0f0ca51ba7adeaf5321f576d95ed385a \
  https://github.com/libjpeg-turbo/libjpeg-turbo/releases/download/3.2.2/libjpeg-turbo-3.2.2.tar.gz jpeg.tgz
RUN printf '%s\n' \
  'set(CMAKE_SYSTEM_NAME Windows)' \
  'set(CMAKE_SYSTEM_PROCESSOR x86_64)' \
  'set(CMAKE_C_COMPILER x86_64-w64-mingw32-gcc)' \
  'set(CMAKE_CXX_COMPILER x86_64-w64-mingw32-g++)' \
  'set(CMAKE_RC_COMPILER x86_64-w64-mingw32-windres)' \
  'set(CMAKE_PREFIX_PATH /win)' > /mingw.cmake
RUN mkdir -p /win && tar xzf sdl.tgz && cp -r SDL3-*/x86_64-w64-mingw32/* /win/ \
  && tar xzf jpeg.tgz && cmake -S libjpeg-turbo-* -B jpeg -G Ninja -DCMAKE_TOOLCHAIN_FILE=/mingw.cmake \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/win -DENABLE_SHARED=OFF -DWITH_TOOLS=OFF -DWITH_TESTS=OFF \
  && cmake --build jpeg && cmake --install jpeg && rm -rf /deps/*

FROM tools AS build
ENV PKG_CONFIG_LIBDIR=/win/lib/pkgconfig
COPY . /src
# The cache keeps the big downloads between builds.
RUN --mount=type=cache,id=yaobcast-windows,target=/build \
  cmake -S /src -B /build -G Ninja -DCMAKE_TOOLCHAIN_FILE=/mingw.cmake -DCMAKE_BUILD_TYPE=Release \
  && cmake --build /build && x86_64-w64-mingw32-strip /build/bin/yaobcast.exe /build/bin/yaobcast_camera.dll \
  && cp -r /build/bin /out

FROM scratch AS windows
COPY --from=build /out /

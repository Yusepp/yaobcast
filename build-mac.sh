#!/bin/sh
# Builds build/Yaobcast.app. Needs Xcode, and CMake with Ninja. If those two are missing and `uv` is
# there, they go into build/tools, so nothing is installed on the Mac.
set -e
cd "$(dirname "$0")"
export UV_CACHE_DIR="$PWD/build/uv" UV_PYTHON_INSTALL_DIR="$PWD/build/python"
if ! command -v cmake >/dev/null || ! command -v ninja >/dev/null; then
  [ -x build/tools/bin/cmake ] || { uv venv -q build/tools && uv pip install -q --python build/tools/bin/python cmake ninja; }
  export PATH="$PWD/build/tools/bin:$PATH"
fi
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
app=build/Yaobcast.app
codesign --force --sign "${SIGN:--}" $app/Contents/Resources/*.dylib
codesign --force --sign "${SIGN:--}" --entitlements packaging/extension.entitlements $app/Contents/Library/SystemExtensions/*.systemextension
# macOS refuses to start an app that asks for the right to install a camera without an Apple Developer
# profile, unless SIP is off. CAMERA=no leaves the right out, for a build that starts on every Mac.
if [ "${CAMERA:-yes}" = yes ] && csrutil status | grep -q disabled; then
  codesign --force --sign "${SIGN:--}" --entitlements packaging/app.entitlements $app
else
  codesign --force --sign "${SIGN:--}" $app
  echo "This build cannot install the virtual camera (see README.md)."
fi
echo "Done: build/Yaobcast.app"

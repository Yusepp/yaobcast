# Libraries and models. Each download is pinned by SHA-256.
#
# Makes the targets SDL3::SDL3, turbojpeg, imgui, onnxruntime and, on Linux, PkgConfig::PIPEWIRE.
# Puts the GPU plugin, the ONNX Runtime library and the models into ${OUT}.
include(FetchContent)

# ---- SDL and libjpeg-turbo
if(NOT APPLE)
  find_package(PkgConfig REQUIRED)
endif()
option(BUNDLED "Build SDL and libjpeg-turbo here as static libraries, so nobody has to install them" ${APPLE})
if(BUNDLED)
  set(SDL_SHARED OFF)
  set(SDL_STATIC ON)
  set(SDL_TEST_LIBRARY OFF)
  FetchContent_Declare(sdl SYSTEM
    URL https://github.com/libsdl-org/SDL/releases/download/release-3.4.22/SDL3-3.4.22.tar.gz
    URL_HASH SHA256=60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427)
  FetchContent_MakeAvailable(sdl)
  include(ExternalProject)
  set(JPEG ${CMAKE_BINARY_DIR}/jpeg)
  ExternalProject_Add(jpeg
    URL https://github.com/libjpeg-turbo/libjpeg-turbo/releases/download/3.2.2/libjpeg-turbo-3.2.2.tar.gz
    URL_HASH SHA256=6d47c2b56790451c118a7a5d6a905c7a0f0ca51ba7adeaf5321f576d95ed385a
    CMAKE_ARGS -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=${JPEG} -DENABLE_SHARED=OFF -DWITH_TOOLS=OFF -DWITH_TESTS=OFF
      -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_OSX_DEPLOYMENT_TARGET=${CMAKE_OSX_DEPLOYMENT_TARGET}
    BUILD_BYPRODUCTS ${JPEG}/lib/libturbojpeg.a)
  file(MAKE_DIRECTORY ${JPEG}/include)
  add_library(turbojpeg STATIC IMPORTED)
  set_target_properties(turbojpeg PROPERTIES IMPORTED_LOCATION ${JPEG}/lib/libturbojpeg.a
    INTERFACE_INCLUDE_DIRECTORIES ${JPEG}/include)
  add_dependencies(turbojpeg jpeg)
else()
  find_package(SDL3 3.4 REQUIRED CONFIG)
  pkg_check_modules(TURBOJPEG REQUIRED IMPORTED_TARGET libturbojpeg>=3)
  add_library(turbojpeg INTERFACE)
  target_link_libraries(turbojpeg INTERFACE PkgConfig::TURBOJPEG)
endif()
if(NOT WIN32 AND NOT APPLE)
  pkg_check_modules(PIPEWIRE REQUIRED IMPORTED_TARGET libpipewire-0.3)
endif()
find_package(Threads REQUIRED)

# ---- Dear ImGui, ONNX Runtime and its GPU plugin
FetchContent_Declare(imgui
  URL https://github.com/ocornut/imgui/archive/refs/tags/v1.93.0.tar.gz
  URL_HASH SHA256=f7bf6bc76e5d79d40d751096663e6c5d18daf08129dd52e7f7b09e4251c8eeee)
if(WIN32)
  set(ORT_URL https://github.com/microsoft/onnxruntime/releases/download/v1.32.0/onnxruntime-win-x64-1.32.0.zip)
  set(ORT_HASH aaa1d04fcf86bd31e84b90bc0cbde80e632bd0720dcc5d8ba05c4fe45c09d127)
  set(WEBGPU_URL https://files.pythonhosted.org/packages/0e/12/25312b2220bdf969a6cdc937e0faad9d6456cadbd602e88bced36f1011af/onnxruntime_ep_webgpu-0.6.0-py3-none-win_amd64.whl)
  set(WEBGPU_HASH 00853e242f74f4b9072e1620bce9222547c2f988265eb674b5749680c8d62fb9)
elseif(APPLE)
  set(ORT_URL https://github.com/microsoft/onnxruntime/releases/download/v1.32.0/onnxruntime-osx-arm64-1.32.0.tgz)
  set(ORT_HASH 8ddca23f532b9d4fbb279ba9b08dab6c0ac94fdc9aec2eb44a1db7049216c043)
  set(WEBGPU_URL https://files.pythonhosted.org/packages/b7/36/87398c782af00f7f49efbff0b2e17f650b22788939e9b440a3e576ff73db/onnxruntime_ep_webgpu-0.6.0-py3-none-macosx_14_0_universal2.whl)
  set(WEBGPU_HASH a4cb7f57f74dcebf6b420413dbc6c7624fa8153ff546dbff2a21109935274cc5)
else()
  set(ORT_URL https://github.com/microsoft/onnxruntime/releases/download/v1.32.0/onnxruntime-linux-x64-1.32.0.tgz)
  set(ORT_HASH bb169b7e374731730d2ae406fb39de7be4b315f413a9132efe896261c31bb503)
  set(WEBGPU_URL https://files.pythonhosted.org/packages/98/57/656e7b4071d754674fc9f749bcd9dc0229efc685b084ca71932a34d7cad4/onnxruntime_ep_webgpu-0.6.0-py3-none-manylinux_2_28_x86_64.whl)
  set(WEBGPU_HASH 791d991f2779ae23cdd273d4689413e798080cfa4b736012ec53da8cd14a7c79)
endif()
FetchContent_Declare(ort URL ${ORT_URL} URL_HASH SHA256=${ORT_HASH})
FetchContent_Declare(ort_webgpu URL ${WEBGPU_URL} URL_HASH SHA256=${WEBGPU_HASH} DOWNLOAD_NAME ort_webgpu.zip)
FetchContent_MakeAvailable(imgui ort ort_webgpu)

file(GLOB WEBGPU_LIBS ${ort_webgpu_SOURCE_DIR}/onnxruntime_ep_webgpu/*.dll
  ${ort_webgpu_SOURCE_DIR}/onnxruntime_ep_webgpu/*.so
  ${ort_webgpu_SOURCE_DIR}/onnxruntime_ep_webgpu/*.dylib)
file(COPY ${WEBGPU_LIBS} DESTINATION ${OUT})
configure_file(${ort_SOURCE_DIR}/LICENSE ${OUT}/licenses/onnxruntime.txt COPYONLY)
configure_file(${ort_SOURCE_DIR}/ThirdPartyNotices.txt ${OUT}/licenses/onnxruntime-third-party.txt COPYONLY)
file(GLOB WEBGPU_NOTICES ${ort_webgpu_SOURCE_DIR}/*.dist-info/licenses/ThirdPartyNotices.txt)
configure_file(${WEBGPU_NOTICES} ${OUT}/licenses/onnxruntime-webgpu-third-party.txt COPYONLY)

add_library(onnxruntime INTERFACE)
target_include_directories(onnxruntime SYSTEM INTERFACE ${ort_SOURCE_DIR}/include)
if(WIN32)
  target_link_libraries(onnxruntime INTERFACE ${ort_SOURCE_DIR}/lib/onnxruntime.dll)
  file(COPY ${ort_SOURCE_DIR}/lib/onnxruntime.dll DESTINATION ${OUT})
elseif(APPLE)
  target_link_libraries(onnxruntime INTERFACE ${ort_SOURCE_DIR}/lib/libonnxruntime.dylib)
  file(GLOB ORT_LIB ${ort_SOURCE_DIR}/lib/libonnxruntime*.dylib)
  file(COPY ${ORT_LIB} DESTINATION ${OUT})
else()
  target_link_libraries(onnxruntime INTERFACE ${ort_SOURCE_DIR}/lib/libonnxruntime.so)
  configure_file(${ort_SOURCE_DIR}/lib/libonnxruntime.so.1.32.0 ${OUT}/libonnxruntime.so.1 COPYONLY)
endif()

add_library(imgui STATIC
  ${imgui_SOURCE_DIR}/imgui.cpp ${imgui_SOURCE_DIR}/imgui_draw.cpp
  ${imgui_SOURCE_DIR}/imgui_tables.cpp ${imgui_SOURCE_DIR}/imgui_widgets.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_sdlrenderer3.cpp)
target_include_directories(imgui SYSTEM PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
target_link_libraries(imgui PUBLIC SDL3::SDL3)

# ---- models
function(fetch_model name url hash)
  file(DOWNLOAD ${url} ${OUT}/models/${name} EXPECTED_HASH SHA256=${hash} TLS_VERIFY ON)
endfunction()
set(LONGPIPE https://huggingface.co/Longpipe/longpipe/resolve/521aefefe13e238aeb8bab0916e6dfe2456bbdd1/onnx)
fetch_model(xl.onnx ${LONGPIPE}/xl/matting_landscape.onnx 9ee02f5a73df90d5b62af667eaf57ca85a4065e7fe676e845d4a28d410f56daa)
fetch_model(large.onnx ${LONGPIPE}/large/matting_landscape.onnx 2dab0b195cd712477a1549d38465e28dcca4ad05efe407c9406f08caa6c6e4da)
fetch_model(medium.onnx ${LONGPIPE}/medium/matting_landscape.onnx a0b385d6690b2d08c1e393ff2258b6f3b3065d8bee0f1ff0f0ce2d68a0ce0cf7)
fetch_model(small.onnx ${LONGPIPE}/small/matting_landscape.onnx e6aca89d9df1cfe26670693eaf138d615b3b74979fe613f8f0195e9f5da14a90)
fetch_model(face.onnx https://huggingface.co/fernandotonon/QtMeshEditor-blazeface-onnx/resolve/50f2c66ffbdf84beae8c267df2b49e5c5a5162e9/face_detector.onnx
  02a04d5d37c3558dc4d5274f7f8f0f0f01ac94e46c5ffb2cee82395d47e23181)
fetch_model(noise.onnx https://github.com/aask1357/fastenhancer/releases/download/onnx-48khz-convstft-v0.1.0/b.onnx
  635d4a34cb40a86db8417d3190dde1302fac8025e4d14b2fc14f48a2147d9ef7)

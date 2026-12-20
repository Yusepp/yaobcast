cmake_minimum_required(VERSION 3.24)
set(CMAKE_OSX_DEPLOYMENT_TARGET 14.0 CACHE STRING "")
project(yaobcast VERSION 0.0.1 LANGUAGES C CXX)

if(APPLE AND CMAKE_SYSTEM_PROCESSOR STREQUAL "arm64")
  enable_language(OBJCXX)
elseif(NOT CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64" OR NOT (CMAKE_SYSTEM_NAME STREQUAL "Linux" OR MINGW))
  message(FATAL_ERROR "Supported: Linux x86_64, macOS arm64, and Windows x86_64 built with MinGW (see Dockerfile).")
endif()
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_FLAGS_RELEASE "-O3")

# The folder with everything that the program needs at run time.
set(OUT ${CMAKE_BINARY_DIR}/bin)
if(APPLE)
  set(OUT ${CMAKE_BINARY_DIR}/Yaobcast.app/Contents/Resources)
endif()
include(cmake/dependencies.cmake)
file(COPY LICENSE licenses DESTINATION ${OUT})

# ---- the program
add_executable(yaobcast
  src/main.cpp src/gui.cpp src/offline.cpp src/selftest.cpp
  src/engine.cpp src/pipeline.cpp src/vision.cpp src/image.cpp src/audio.cpp
  src/devices.cpp src/settings.cpp)
target_include_directories(yaobcast PRIVATE src)
target_compile_definitions(yaobcast PRIVATE YAOBCAST_VERSION="${PROJECT_VERSION}")
target_compile_options(yaobcast PRIVATE -Wall -Wextra -fno-math-errno -fno-trapping-math)
target_link_libraries(yaobcast PRIVATE imgui onnxruntime turbojpeg SDL3::SDL3 Threads::Threads)
set_target_properties(yaobcast PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${OUT})
if(NOT APPLE)
  target_compile_options(yaobcast PRIVATE -march=x86-64-v3)
endif()

# ---- what differs between the systems
if(WIN32)
  target_sources(yaobcast PRIVATE
    src/platform/virtual_camera_windows.cpp src/platform/virtual_mic_cable.cpp src/platform/full_frame_rate_windows.cpp)
  enable_language(RC)
  target_sources(yaobcast PRIVATE packaging/yaobcast.rc)
  # GCC does not align the stack for AVX on Windows (GCC bug 54412), so use unaligned moves.
  target_compile_options(yaobcast PRIVATE -Wa,-muse-unaligned-vector-move)
  target_link_options(yaobcast PRIVATE -static -mwindows)
  target_link_libraries(yaobcast PRIVATE mf mfplat mfreadwrite mfuuid ole32 advapi32)
  add_custom_command(TARGET yaobcast POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:SDL3::SDL3> ${OUT})
  file(COPY packaging/install-camera.cmd packaging/uninstall-camera.cmd DESTINATION ${OUT})

  # The virtual camera, which the camera service of Windows loads.
  add_library(yaobcast_camera SHARED src/platform/camera_dll_windows.cpp)
  target_include_directories(yaobcast_camera PRIVATE src)
  target_compile_options(yaobcast_camera PRIVATE -Wall -Wextra)
  target_link_options(yaobcast_camera PRIVATE -static -Wl,--kill-at)
  target_link_libraries(yaobcast_camera PRIVATE mfplat mfuuid ole32 advapi32)
  set_target_properties(yaobcast_camera PROPERTIES PREFIX "" RUNTIME_OUTPUT_DIRECTORY ${OUT})
  add_dependencies(yaobcast yaobcast_camera)
elseif(APPLE)
  target_sources(yaobcast PRIVATE
    src/platform/virtual_camera_mac.mm src/platform/virtual_mic_cable.cpp src/platform/full_frame_rate_mac.cpp)
  set_source_files_properties(src/platform/virtual_camera_mac.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
  target_link_libraries(yaobcast PRIVATE "-framework Foundation" "-framework CoreMediaIO" "-framework CoreMedia"
    "-framework CoreVideo" "-framework SystemExtensions")
  set_target_properties(yaobcast PROPERTIES MACOSX_BUNDLE ON OUTPUT_NAME Yaobcast RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
    MACOSX_BUNDLE_ICON_FILE yaobcast.icns MACOSX_BUNDLE_INFO_PLIST ${CMAKE_SOURCE_DIR}/packaging/Info.plist.in
    BUILD_RPATH "@executable_path/../Resources" BUILD_WITH_INSTALL_RPATH OFF)
  file(COPY packaging/app.entitlements packaging/yaobcast.icns DESTINATION ${OUT})

  # The virtual camera. macOS wants its folder and program to have the name of the bundle ID.
  set(EXTENSION ${CMAKE_BINARY_DIR}/Yaobcast.app/Contents/Library/SystemExtensions/io.github.yusepp.yaobcast.camera.systemextension/Contents)
  add_executable(camera_extension src/platform/camera_extension_mac.mm)
  target_include_directories(camera_extension PRIVATE src)
  target_compile_options(camera_extension PRIVATE -Wall -Wextra -Wno-unused-parameter -fobjc-arc)
  target_link_libraries(camera_extension PRIVATE "-framework Foundation" "-framework CoreMediaIO" "-framework CoreMedia"
    "-framework CoreVideo" "-framework VideoToolbox")
  set_target_properties(camera_extension PROPERTIES OUTPUT_NAME io.github.yusepp.yaobcast.camera RUNTIME_OUTPUT_DIRECTORY ${EXTENSION}/MacOS)
  configure_file(packaging/Extension.plist.in ${EXTENSION}/Info.plist @ONLY)
else()
  target_sources(yaobcast PRIVATE
    src/platform/virtual_camera_linux.cpp src/platform/virtual_mic_linux.cpp src/platform/full_frame_rate_linux.cpp)
  target_link_libraries(yaobcast PRIVATE PkgConfig::PIPEWIRE)
  set_target_properties(yaobcast PROPERTIES BUILD_RPATH "$ORIGIN" BUILD_RPATH_USE_ORIGIN ON)
endif()

enable_testing()
add_test(NAME selftest COMMAND yaobcast --selftest)

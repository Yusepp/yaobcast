<div align="center">
<img src="docs/logo.png" width="128" alt="">

# Yaobcast

**Yet Another Open Broadcast.** A free, open-source alternative to NVIDIA Broadcast, for any GPU or CPU.

[![build](https://github.com/Yusepp/yaobcast/actions/workflows/build.yml/badge.svg)](https://github.com/Yusepp/yaobcast/actions/workflows/build.yml)
[![release](https://img.shields.io/github/v/release/Yusepp/yaobcast?sort=semver)](https://github.com/Yusepp/yaobcast/releases/latest)
[![licence](https://img.shields.io/badge/licence-GPL--3.0--or--later-blue)](LICENSE)

[Download](#download) · [Windows](#windows-11) · [Linux](#linux) · [macOS](#macos) · [Performance](#performance) · [Build](#build)

<img src="docs/window.png" width="860" alt="The Yaobcast window: settings on the left, and a person in front of a blurred background on the right">
</div>

Yaobcast sits between your camera and microphone and your call program.

- **Background**: blur it, remove it or replace it with a picture.
- **Follow my face**: crops and moves the picture so that you stay in the centre.
- **Noise removal**: removes keyboard, fan and street noise from your microphone.
- **Native camera modes**: the virtual camera has the size and frame rate of your real one.
- **Any hardware**: AMD, Intel, NVIDIA and Apple GPUs through WebGPU, or only the CPU.
- **Light**: a native C++ program. No Electron, no Python.
- **Private**: everything runs on your computer. There is no account and no cloud. ONNX Runtime, the library that runs the models, sends usage events to Microsoft in its official builds. Yaobcast switches that off before the library starts.

## Download

Get the newest version from the [releases page](https://github.com/Yusepp/yaobcast/releases/latest).

| System | File | Virtual camera | Virtual microphone |
| --- | --- | --- | --- |
| Windows 11, x86_64 | `yaobcast-windows-x86_64.zip` | Yes | With [VB-CABLE](https://vb-audio.com/Cable/) |
| Linux, x86_64, glibc 2.36 or later | `yaobcast-linux-x86_64.tar.gz` | With [v4l2loopback](https://github.com/v4l2loopback/v4l2loopback) | Yes, with PipeWire |
| macOS 14 or later, Apple silicon | `yaobcast-macos-arm64.zip` | [Only for developers](#macos) | With [VB-CABLE](https://vb-audio.com/Cable/) |

The x86_64 versions need a processor with AVX2 (most since 2013). This is an early version: please [report](https://github.com/Yusepp/yaobcast/issues) what does not work.

The files are not signed, because certificates cost money each year, so Windows and macOS show a warning. To check a download, compare it with `SHA256SUMS` on the releases page.

## Windows 11

1. Unpack the zip file. The folder can be anywhere.
2. Run `install-camera.cmd` once and accept the administrator question. It copies one DLL to `C:\Program Files\Yaobcast` and registers it, because the Windows camera service only loads registered cameras.
3. Start `yaobcast.exe`.
4. In your call program, choose "Yaobcast Windows Virtual Camera". It exists only while Yaobcast runs.
5. For the microphone, install the free [VB-CABLE](https://vb-audio.com/Cable/) driver. Tick **Remove noise** in Yaobcast and choose "CABLE Output" in your call program. Windows does not let a normal program create a microphone.

To remove everything, run `uninstall-camera.cmd`, then delete the folder and `%APPDATA%\yaobcast`.

## Linux

Unpack the file and start `yaobcast/yaobcast`. It needs PipeWire, which most desktops have. For the GPU, it needs a Vulkan driver. On NixOS, [build it](#build) instead.

**Virtual camera.** Yaobcast writes to a [v4l2loopback](https://github.com/v4l2loopback/v4l2loopback) device. Install the `v4l2loopback` package of your distribution, then:

```sh
sudo modprobe v4l2loopback devices=1 exclusive_caps=1 card_label=Yaobcast
```

Keep the word `Yaobcast` in the label: the app uses it to hide its own output from the camera list. Start Yaobcast first, then choose "Yaobcast" as the camera in your call program. To change the resolution, close the call program first.

<details>
<summary>NixOS, in <code>configuration.nix</code></summary>

```nix
boot.extraModulePackages = [ config.boot.kernelPackages.v4l2loopback ];
boot.kernelModules = [ "v4l2loopback" ];
boot.extraModprobeConfig = ''
  options v4l2loopback devices=1 exclusive_caps=1 card_label="Yaobcast"
'';
```
</details>

**Virtual microphone.** Tick **Remove noise**, pick your real microphone, then choose "Yaobcast Microphone" in your call program. It exists only while Yaobcast runs with that box ticked.

To remove everything, delete the folder and `~/.local/share/yaobcast`.

## macOS

Unpack the zip file and move `Yaobcast.app` to `/Applications`. macOS blocks the first start, because the app has no Apple certificate. Allow it in System Settings, Privacy & Security, **Open Anyway**.

**Microphone.** Install the free [VB-CABLE](https://vb-audio.com/Cable/) driver, tick **Remove noise**, and choose "VB-Cable" in your call program.

**Virtual camera.** macOS only accepts a camera from an app with an Apple Developer profile, which costs money each year. Without one, the camera works only on a Mac where System Integrity Protection (SIP) is already off. SIP protects the system from harmful programs, so do not switch it off only for this app. On such a Mac:

1. Give the app the right to install a camera:
   ```sh
   cd /Applications
   codesign --force --sign - --entitlements Yaobcast.app/Contents/Resources/app.entitlements Yaobcast.app
   ```
2. Start it, then allow the camera in System Settings, General, Login Items & Extensions, Camera Extensions.
3. In your call program, choose "Yaobcast".

The macOS camera is new and has not been tested in a call program yet.

To remove everything, delete the app, which also removes the camera, and then `~/Library/Application Support/yaobcast`.

## Use

- **Camera**: pick a camera and one of its own sizes. The list leaves out modes below 480 lines or 24 fps, unless the camera has nothing better. Yaobcast picks the pixel format.
- **Background**: keep, blur, remove (solid colour) or picture. You can drop a picture on the window.
- **Remove noise**: the strength slider mixes some of the original sound back in. The two bars show the level before and after. Switch off the noise removal of the call program, because two in a row can damage speech.
- **Quality, automatic**: measures the models on your computer and takes the best one that keeps the frame rate. It moves to a smaller model if the computer gets busy. On a CPU it stops at medium, because the larger models cost a full core or more.
- **Run on**: GPU (Vulkan, Direct3D 12 or Metal) or CPU. Automatic uses the GPU if there is one.
- **Save CPU: fewer mask updates** (off by default, CPU only): computes the mask on every second frame while you move little. When more than 1% of the picture changes, each frame gets a new mask.

Some commands work without a camera or display:

```sh
yaobcast --image photo.jpg --snapshot out.png --background room.jpg --track
yaobcast --denoise noisy.wav clean.wav
yaobcast --help
```

## Performance

Background blur on 1920 x 1080 video at 30 fps. CPU is the share of one core, so 100% is one full core. GPU is the share of time that the GPU works for Yaobcast.

| Run on, quality | macOS memory | CPU | GPU | Windows memory | CPU | GPU | Linux memory | CPU | GPU |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| GPU, best | 327 MB | 40% | 47% | 203 MB | 47% | 37% | 183 MB | 72% | 35% |
| GPU, high | 167 MB | 47% | 27% | 146 MB | 19% | 21% | 149 MB | 60% | 32% |
| GPU, medium | 115 MB | 46% | 25% | 142 MB | 23% | 15% | 144 MB | 61% | 33% |
| GPU, low power | 87 MB | 47% | 18% | 123 MB | 28% | 8% | 154 MB | 40% | 23% |
| CPU, high | 78 MB | 128% | 0% | 84 MB | 104% | 0% | 119 MB | 124% | 0% |
| CPU, medium | 61 MB | 97% | 0% | 68 MB | 76% | 0% | 94 MB | 82% | 0% |
| CPU, medium, fewer mask updates | 61 MB | 62% | 0% | 68 MB | 46% | 0% | 94 MB | 56% | 0% |
| CPU, low power | 47 MB | 64% | 0% | 50 MB | 64% | 0% | 72 MB | 59% | 0% |
| CPU, low power, fewer mask updates | 47 MB | 54% | 0% | 51 MB | 38% | 0% | 72 MB | 43% | 0% |
| Noise removal alone | 35 MB | 10% | 0% | 35 MB | 6% | 0% | 44 MB | 4% | 0% |

Version 0.0.1. Each number is the median of three runs. All runs, with the time per frame, are in [docs/performance.csv](docs/performance.csv).

| System | Computer |
| --- | --- |
| macOS 27.2 | MacBook Pro with M2 Max, on battery, Low Power Mode off |
| Windows 11 | Ryzen 7 5800X3D, GeForce RTX 4090 |
| Linux (Bazzite 45) | Ryzen 5 8400F, GeForce RTX 3090 |

- The computers differ, so compare the rows of one system, not the systems with each other. A GPU also lowers its clock under light work, which raises its share: the RTX 4090 ran below 1 GHz here.
- The numbers include the decoding of the camera's JPEG pictures, but not the window or the virtual camera.
- Memory is the private memory of the program. On the two GeForce cards, the GPU modes also use 70 MB (low power) to 290 MB (best) of video memory.
- Automatic quality chose best on the RTX 4090, and high on the RTX 3090 and the M2 Max. On the Mac it used about 260 MB, because it tries the best model first.
- Best quality on the CPU is too slow for 30 fps on all three: 52 to 71 ms per frame.
- Removing the background and following the face cost about the same as blur.
- The test picture does not move, so fewer mask updates save the most here. They save less while you move.

To measure another computer, run this with a 1920 x 1080 JPEG file. It prints the CPU use after ten seconds. Read the memory and GPU use in the system monitor while it runs. Add `--cpu` and `--half-rate` for the other rows; `--quality` goes from 1 (best) to 4 (low power).

```sh
yaobcast --image photo.jpg --snapshot out.png --quality 2
```

## Build

CMake downloads ONNX Runtime, its WebGPU plugin, Dear ImGui and the models. Each download is pinned by SHA-256.

**Windows or Linux, with Docker.** Nothing else is installed on the computer:

```sh
docker build --output dist .                  # Windows
docker build --target linux --output dist .   # Linux
```

On Windows, `build.cmd` does the first one.

**Linux, without Docker:**

```sh
nix-shell                 # or install: CMake, Ninja, pkg-config, SDL3 >= 3.4, libjpeg-turbo >= 3, PipeWire headers
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build
build/bin/yaobcast
```

Add `-DBUNDLED=ON` if your distribution has no SDL 3.4 yet. CMake then builds SDL and libjpeg-turbo too.

**macOS**, with Xcode 26 or later, or its command line tools:

```sh
./build-mac.sh            # makes build/Yaobcast.app
```

The script uses CMake and Ninja from your computer. If they are missing and `uv` is there, it puts them into `build/tools`. After a change to `src/platform/camera_extension_mac.mm`, increase the version in `CMakeLists.txt`. Otherwise macOS keeps the old camera.

## Code

C++20. Every resource has an owner that frees it (RAII), and every thread stops and joins in a destructor.

```text
camera -> capture thread -> effects thread -> virtual camera
                                           -> preview in the window
microphone -> sound thread -> virtual microphone
```

| File in `src` | Job |
| --- | --- |
| `main.cpp` | Command line |
| `gui.cpp` | Window |
| `offline.cpp` | The commands that work on files |
| `selftest.cpp` | Tests without a camera, microphone or display |
| `engine.cpp` | Threads, camera input, virtual camera output |
| `pipeline.cpp` | Order of the effects, model choice, face framing |
| `vision.cpp` | Person mask and face detection with ONNX Runtime |
| `image.cpp` | JPEG decoding, colours, scaling, blur, compositing |
| `audio.cpp` | Microphone input and noise removal |
| `devices.cpp` | Lists of cameras, modes and microphones |
| `settings.cpp` | Loads and saves the settings |
| `raii.hpp`, `sdl.hpp` | Owners for C handles |
| `platform/virtual_camera_*` | Output to the virtual camera of each system |
| `platform/camera_dll_windows.cpp` | The camera DLL that the Windows camera service loads |
| `platform/camera_extension_mac.mm` | The camera extension that macOS runs as its own small program |
| `platform/virtual_mic_*` | Output to PipeWire, or to VB-CABLE on Windows and macOS |
| `platform/full_frame_rate_*` | Stops the camera from slowing down in dim light |

`cmake/dependencies.cmake` pins every library and model.

See [CONTRIBUTING.md](CONTRIBUTING.md) to take part.

## Licence

GPL-3.0-or-later, see [LICENSE](LICENSE). Third-party parts keep their own licences, see [licenses](licenses): SDL3, Dear ImGui, ONNX Runtime, libjpeg-turbo, PipeWire, the [Longpipe](https://longpipe.dev) matting models, BlazeFace and [FastEnhancer](https://github.com/aask1357/fastenhancer). FastEnhancer's authors list some training datasets that may not be exported from South Korea.

The person in the screenshot is Eileen Collins, in a NASA portrait in the public domain. NASA does not endorse this project.

Yaobcast is not affiliated with or endorsed by NVIDIA. NVIDIA and NVIDIA Broadcast are trademarks of NVIDIA Corporation.

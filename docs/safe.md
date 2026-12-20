# Safe selection

Research from before the first version. The program as built is in [decision.md](decision.md).

Mature, permissively licensed components with a low risk of surprises. Use this as the baseline and the fallback. See [optimal.md](optimal.md) for newer models.

## Components

| Job | Pick | License | Notes |
|---|---|---|---|
| Window, camera, mic capture | SDL3 | Zlib | Lists native formats and frame rates on all three OSes |
| GUI | Dear ImGui | MIT | Redraw only on events or preview frames |
| Inference | ONNX Runtime, CPU | MIT | Linux x64 package is 13 MB |
| Background mask | MediaPipe Selfie, landscape 256x144 | Apache-2.0 | 0.46 MB |
| Face tracking | YuNet, run at about 5 Hz | Check the model's own license file | 0.23 MB |
| Noise removal | RNNoise | BSD-3-Clause | Plain C, about 10 ms latency; not benchmarked here |
| MJPEG decode | libjpeg-turbo | BSD-style | Needed by most USB webcams at 1080p30 |
| GPU (later) | ONNX Runtime WebGPU provider | MIT | D3D12, Vulkan or Metal |

## Virtual devices

| OS | Camera | Microphone |
|---|---|---|
| Linux | `v4l2loopback` (GPL-2.0 kernel module, installed separately) | PipeWire `Audio/Source` node |
| Windows 11 | `MFCreateVirtualCamera` plus a COM media source DLL | VB-CABLE, under its donationware terms |
| macOS 13+ | CoreMediaIO camera extension; needs a restricted Apple entitlement | BlackHole, installed by the user (GPL-3.0 source) |

Windows 10 is out of scope: the camera API needs build 22000.

## Architecture

```text
camera -> decode to NV12 -+-> composite -> crop/scale -> virtual camera
                          +-> matting (newest frame only) -> mask
                          +-> face, 5 Hz -> smoothed crop box
mic -> noise removal -> virtual mic                  (separate thread)
```

- Output keeps the camera's native resolution and frame rate. Only the mask is low resolution.
- If matting is late, the compositor reuses the last mask.
- Use one inference thread. Extra threads cost much more CPU for little speed.
- Wrap C handles in `std::unique_ptr` with custom deleters. Use `std::jthread` for workers.
- Use one `VirtualCamera` class with one `.cpp` per OS, chosen by CMake.

## Build order

1. Linux video: capture, matting, blur/replace/remove, `v4l2loopback`, GUI.
2. Linux face tracking and noise-cancelled mic.
3. Windows 11 camera DLL, installer and VB-CABLE.
4. GPU toggle.
5. macOS.

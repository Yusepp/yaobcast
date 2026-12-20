# Final stack

What Yaobcast uses and why. Research from before the first version: [safe.md](safe.md), [optimal.md](optimal.md).

| Job | Choice |
|---|---|
| App license | GPL-3.0-or-later |
| Language, build | C++20, CMake |
| Window, camera, mic | SDL3 |
| GUI | Dear ImGui |
| Inference | ONNX Runtime: CPU provider, plus WebGPU provider when a GPU is present |
| Mask, GPU | Longpipe large by default, xl as "best" |
| Mask, CPU | Longpipe medium by default, Longpipe small as "low power" |
| Face tracking | BlazeFace short range at about 5 Hz, with a smoothed crop |
| Noise removal | FastEnhancer Base, 48 kHz |
| MJPEG decode | libjpeg-turbo |
| Linux output | `v4l2loopback` camera, PipeWire microphone |
| Windows 11 output | `MFCreateVirtualCamera`, VB-CABLE |
| macOS output | CoreMediaIO extension, VB-CABLE |

GPL-3.0 fits a free project and allows reuse of GPL code such as obs-backgroundremoval.

## Why not SAM 3.1

SAM 3.1 is an 848M-parameter model family built to find and track any described object. We need one class, "person", with soft hair edges, on ordinary computers.

Measured on this machine: i5-12500H and RTX PRO 6000 Blackwell. Budget is 33 ms per frame at 30 fps and 16.7 ms at 60 fps.

| Model | Size | CUDA | WebGPU | CPU |
|---|---|---|---|---|
| SAM 3 image encoder only | 935 MB fp16, 527 MB int8 | 40.8 ms | not run | 8.9 s (int8, 8 threads) |
| EdgeTAM image encoder only | 20 MB | 5.2 ms | not run | 222 ms (8 threads) |
| Longpipe medium, full mask | 13 MB | 0.8 ms | 2.3 ms | 14.6 ms (1 thread) |
| Longpipe large, full mask | 14 MB | 1.0 ms | 3.0 ms | 23.3 ms (1 thread) |
| Longpipe xl, full mask | 29 MB | 2.4 ms | 6.6 ms | not run on 1 thread |

- The SAM row is the SAM 3 tracker's encoder from a public ONNX export. SAM 3.1 itself is gated, so it was not run. Its checkpoint is about the same size (3.50 GB against 3.45 GB).
- The SAM and EdgeTAM rows are lower bounds: detection, memory and mask decoding come on top.
- SAM 3.1's main speedup comes from tracking many objects together. Meta reports 32 fps on one H100 for a medium number of objects. One person gains little from that.
- SAM predicts object masks, not alpha mattes, so hair and motion blur would still need a matting step.
- Its weights use Meta's own SAM License with gated download. That is awkward to ship in a GPL app.

Where SAM 3.1 could help later: offline, as a teacher to label webcam video and fine-tune a small model, or for a "keep this object" feature. EdgeTAM (Apache-2.0) is the lighter choice for the latter on a GPU.

## SAM at low resolution, mask upscaled

The public ONNX exports accept only one input size, so their size-dependent constants were patched. No model was retrained. Each SAM and EdgeTAM run received a hand-drawn box around the person, and its mask was upscaled to the full image.

| Model and input | CUDA, image to mask | CPU, 8 threads, encoder only | Result on the test image |
|---|---|---|---|
| SAM 3, 1008 px | 45.2 ms | 8.9 s | Clean outline, uncertain on collar and badges |
| SAM 3, 672 px | 19.8 ms | not run | Close to 1008 px, more uncertain areas |
| SAM 3, 336 px | 8.1 ms | 703 ms | Blurred edges, large see-through areas |
| EdgeTAM, 1024 px | 10.1 ms | 222 ms | Good, faint background leaks |
| EdgeTAM, 512 px | 4.0 ms | 35 ms | Usable, blocky leaks near the edges |
| EdgeTAM, 256 px | 2.8 ms | 11 ms | Broken |
| Longpipe large, 640x400 | 1.3 ms | 12 ms at 4 threads, full mask | Sharp edges, keeps the helmet |
| Longpipe xl, 1280x768 | 4.1 ms | 29 ms, all cores, full mask | Sharp edges, keeps the helmet |

![SAM, EdgeTAM and Longpipe masks](sam-low-resolution.png)

Picture: NASA portrait of Eileen Collins, public domain.

SAM masks are drawn as soft confidence, so doubtful areas look see-through. A hard threshold would hide much of that, but would also give hard hair edges.

Low resolution does make SAM much cheaper, but quality falls before the cost reaches Longpipe's. The decision stands. EdgeTAM at 512 px is the one worth keeping in mind, for a future "keep this object" feature on a GPU.

This is one still image, and a SAM model fine-tuned for small inputs could do better.

## Mask check, large against xl

![Large and xl masks](matting-xl.png)

On this one still image, xl leaves less of the flag but adds a small speck at the top. The difference is small, so large is the default.

## Not proven yet

- Mask flicker on real webcam video.
- Noise removal quality by ear.
- WebGPU speed on ordinary GPUs. The GPU tested is far above a typical user's.
- WebGPU ran with ONNX Runtime 1.27 and CUDA with 1.32.

## What the first version changed

See the [README](../README.md). Building it changed four points:

- The mask is computed for the same frame it is applied to, and not on a separate thread. The mask never lags behind motion.
- MediaPipe Selfie, the first "low power" choice, is left out. Longpipe small replaces it, so there is one model family and one code path.
- The old background colour is removed from soft edges. This removed the light fringe around hair in the test picture.
- The GPU choice is more careful than the earlier benchmarks suggest. The test GPU drops to its lowest clock after about five seconds, because a webcam is light work. Large then takes about 11 ms and not 3 ms.

Measured on the whole pipeline at 1080p with blur, at a real frame rate, on one still picture (i5-12500H, RTX PRO 6000). JPEG decoding and the preview window are not included.

| Setting | Model chosen | Time per frame | CPU, share of one core |
| --- | --- | --- | --- |
| GPU, 30 fps | large | 19.1 ms | 67% |
| GPU, 60 fps | small | 10.6 ms | 58% |
| CPU, 30 fps | medium | 16.2 ms | 74% |
| CPU, 60 fps | small | 11.4 ms | 96% |
| CPU, 30 fps, low power | small | 12.9 ms | 55% |

Scaling, blur and compositing still run on the CPU, so the GPU mode saves little CPU. Moving them to the GPU is the next large saving.

## Noise removal, as built

FastEnhancer Base runs on one CPU thread and takes 0.48 ms per 10.7 ms block, about 5% of one core. The model adds 21 ms of delay (one block to collect, one block of look-ahead); buffers for the sound server come on top. On one 48 kHz speech sample with noise it raised SI-SDR from 6.0 to 20.1 dB. Tiny gave 19.4, Small 20.3, Medium 12.4 and Large 19.5 dB, so Base stays.

A test against a private PipeWire server, with a simulated microphone and `pw-record` as the call program, showed no dropouts. The virtual microphone came back after a server restart.

DPDFNet2 as a "best" choice is left out until a listening test shows that Base is not good enough. It needs its own STFT code and about three times the CPU time.

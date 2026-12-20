# Optimal selection

The final choice is in [decision.md](decision.md), with GPU timings and the SAM 3.1 comparison.

Newer models found on Hugging Face and GitHub on 2026-12-19. Everything not listed here stays as in [safe.md](safe.md).

## Changes from safe.md

| Job | Safe | Optimal | Reason |
|---|---|---|---|
| Background mask, CPU | MediaPipe Selfie | Longpipe medium; small on weak CPUs | Cleaner edges in our one-image check |
| Background mask, GPU | MediaPipe Selfie | Longpipe large, xl as "best" | Best masks in our check |
| Face tracking | YuNet | BlazeFace short range | 0.9 ms instead of about 11 ms per run, though YuNet used a larger input and paced timing |
| Noise removal, default | RNNoise | FastEnhancer Base, 48 kHz | 101K parameters, 0.39 ms per 10.7 ms hop |
| Noise removal, quality | none | DPDFNet2 48 kHz HR | Stronger model, 1.2 ms per 10 ms hop |

## Measurements

i5-12500H, ONNX Runtime 1.32, one CPU thread, `powersave` governor, synthetic input.

"Full clock" means runs back to back. "Paced" means one run per real-time period, so the CPU lowers its clock between runs. Paced time is what a task manager will resemble; full clock shows the real amount of work. Do not compare a paced number with a full-clock number.

### Matting, per frame (paced runs slept 20 ms between frames)

| Model | File | Full clock | Paced | Share of one core at 30 fps, full clock |
|---|---|---|---|---|
| MediaPipe Selfie | 0.46 MB | 1.5 ms | 6.8 ms | 4% |
| Longpipe small | 3.6 MB | 8.2 ms | 11.3 ms | 25% |
| Longpipe medium | 13.0 MB | 14.6 ms | 16.1 ms | 44% |
| Longpipe large | 14.2 MB | 23.3 ms | 24.2 ms | 70% |
| ModCluster matting fp32, 512x288 | 13.4 MB | not run | 66.7 ms | rejected |

Running matting at 15 Hz and reusing masks halves these shares, but edges lag more during motion.

### Noise removal, per hop

| Model | Hop | Full clock | Paced | Share of one core, full clock |
|---|---|---|---|---|
| FastEnhancer Tiny | 10.7 ms | 0.22 ms | 1.50 ms | 2% |
| **FastEnhancer Base** | 10.7 ms | 0.39 ms | 2.29 ms | 4% |
| FastEnhancer Small | 10.7 ms | 0.62 ms | 2.97 ms | 6% |
| FastEnhancer Medium | 6.7 ms | 1.31 ms | 2.33 ms | 20% |
| GigaEdge quality48 | 16 ms | 0.53 ms | 3.32 ms | 3% |
| **DPDFNet2 48 kHz HR** | 10 ms | 1.20 ms | 3.46 ms | 12% |
| DPDFNet8 48 kHz HR | 10 ms | 3.35 ms | 3.73 ms | 34% |

The DPDFNet and GigaEdge times exclude the STFT, which the app must provide. The FastEnhancer files take and return waveforms.

### Mask quality

![Mask comparison](matting-comparison.png)

Picture: NASA portrait of Eileen Collins, public domain.

One NASA portrait, not a webcam clip:

- **MediaPipe:** leaks background around the flag and shoulder, and makes the helmet see-through.
- **Longpipe small:** clean person edge, but keeps parts of the background shuttle and drops the helmet.
- **Longpipe medium:** clean person, drops most of the helmet.
- **Longpipe large:** best result; keeps the person and the helmet.

Expect smaller tiers to drop held objects. Longpipe's author also reports that every tier beats MediaPipe on P3M-10K; that claim is not independent.

## Candidates considered

| Model | License | Decision |
|---|---|---|
| GigaEdge quality48 | MIT | Strong alternative: very fast. Its published scores cover other checkpoints, so listen before choosing it. |
| GigaEdge hybrid48 | MIT | Skip. It regenerates speech, and its own card scores it below DPDFNet2. |
| faster-enhancer.c | MIT | Watch. Dependency-free int8 C runtime for FastEnhancer Medium. Could remove ONNX Runtime from audio. No x86 timings published. |
| FastEnhancer Students | MIT | Try `small` or `tiny` if room echo matters. Labelled as research models. |
| DeepFilterNet3 | See repository | Superseded here by DPDFNet2, which builds on DeepFilterNet2. |
| ModCluster matting | Apache-2.0 | Reject. Too slow on one thread, and the int8 file failed on our image with ImageNet normalization. |
| BiRefNet lite, BEN2 | MIT, Apache-2.0 | Reject for live video. Files are 89 MB and 212 MB. |
| MatAnyone 2 | Community ONNX is marked non-commercial | Reject. GPU-oriented. |
| SAM 3.1 | SAM License, gated | Reject for live video. See [decision.md](decision.md). |
| Sapiens2 matting 1B | Custom | Reject. One billion parameters. |
| YOLO face models | AGPL-3.0 | Reject on license. |

## Risks

- Longpipe is young: one main author and few stars. Pin the file hashes and keep MediaPipe as a fallback.
- Longpipe masks one frame at a time, so edges may flicker. Start with simple mask smoothing. Its separate optical-flow model is the upgrade, at extra cost.
- FastEnhancer's weights are MIT, but its authors list some training datasets whose export from South Korea is prohibited. Note this in the credits.
- The BlazeFace ONNX file tested is a community conversion. Google's originals are TFLite.

## Still to test

1. Flicker and edges on real webcam video.
2. A blind listening test on your own microphone: RNNoise, FastEnhancer Base, GigaEdge quality48 and DPDFNet2.
3. Longpipe large through WebGPU on ordinary GPUs.

## Sources

- [Longpipe](https://huggingface.co/Longpipe/longpipe) and its [training data notes](https://longpipe.dev/docs/licensing)
- [FastEnhancer](https://github.com/aask1357/fastenhancer), [faster-enhancer.c](https://github.com/kdrkdrkdr/faster-enhancer.c), [FastEnhancer Students](https://huggingface.co/melser/fastenhancer-students-onnx)
- [DPDFNet](https://huggingface.co/Ceva-IP/DPDFNet), [GigaEdge Enhance](https://huggingface.co/ai-sage/GigaEdge-Enhance)
- [BlazeFace original](https://huggingface.co/litert-community/MediaPipe-FaceDetector-BlazeFace-Short-Range), [ONNX conversion tested](https://huggingface.co/fernandotonon/QtMeshEditor-blazeface-onnx)
- [ModCluster](https://huggingface.co/davolu/modcluster-video-suite), [MatAnyone 2 ONNX](https://huggingface.co/kurzemnieks/matanyone2-onnx), [BEN2 ONNX](https://huggingface.co/diarizeapp/ben2-matting-onnx)

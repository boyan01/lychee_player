# Roadmap

Open work, unverified hardware paths, and known defects in `lychee_player`.
Finished items belong in git history or changelogs rather than here.

## Unverified on physical / restricted hardware

1. **Linux hardware VAAPI & EGL dmabuf rendering**: needs an active Linux desktop
   with Intel/AMD VAAPI display output (`lychee_glfw`, Flutter `integration_test`,
   and PQ/HLG HDR tone-map pixel checks via `tool/frame_check.py`).
2. **Linux multi-display VAAPI/EGL context switching & software fallback edge cases**:
   verify clean fallback when VAAPI initialization fails mid-stream or lacks
   modifier support.
3. **Android TV 4K60 hardware overlay & display-mode matching**: verify `SurfaceView`
   keeps `DEVICE` HWC composition (via `tool/android_compositor_check.py`), frame
   pacing across 24/50/60 Hz modes, and decoder surface rebuilds after resolution
   or codec switches.
4. **Physical mobile HDR & live AirPlay consumer integration**: verify HDR
   rendering on OLED phone displays (`SurfaceProducer` / Metal `EDR`), AirPlay
   mirroring + background audio lifecycle on iOS devices, and downstream Flutter
   player consumers under long-running seeks/reopens.
5. **Android older API levels (API 26–29) and vendor codecs**: verify devices where
   hardware VP8/VP9/AV1 decoders are absent or return vendor-specific stride
   padding.

## Known defects

- **Android MediaCodec vendor/preview anomalies**: some Android preview/emulator
  images hang `AMediaCodec` audio unit tests in CCodec Binder IPC while full
  APK playback works; keep verifying against stable API images and real SoCs.
- **Android hardware YUV padding readback**: `PixelCopy` on padded `SurfaceView`
  buffers can disagree with actual display scanout on some TV SoCs; use
  `tool/android_compositor_check.py` for SDR TV validation.
- **VideoToolbox HDR synthetic bar PSNR difference**: Apple hardware tone-mapping
  of bright synthetic PQ bars can score ~27.9 dB against FFmpeg's `swscale`
  reference due to gamut-mapping differences while rendering correctly on screen.
- **Software fallback on unsupported hardware formats**: when a hardware decoder
  rejects an exotic pixel format or profile mid-open, ensure clean automatic
  fallback without leaking frames or stalling audio.

## Performance

- **Software 4K decode throughput**: profile SIMD/multi-threaded decode and CPU
  color conversion when hardware decode is unavailable or disabled.
- **Texture upload & staging copies**: reduce redundant staging/upload copies in
  software fallback paths across Windows D3D11, Linux EGL, and Android.
- **Seek latency on high-bitrate network streams**: tighten keyframe index lookup
  and range-request buffering (`SegmentedDemuxer`, `HLS`, HTTP byte-range reader).
- **Cold open time**: overlap initial probe, metadata parsing, and hardware
  decoder warmup where safe.

## Features & consumer gaps

- **HDR output beyond Apple**: expand true 10-bit HDR passthrough/compositing on
  Windows (swapchain/Flutter texture HDR), Android (`SurfaceView` dataspace +
  HDR metadata), and Linux Wayland/Vulkan when Flutter embeds support it.
- **Downstream TV & AirPlay consumer polish**: maintain feature parity for gapless
  playlist queues, live stream edge latency control, audio delay/channel maps,
  and media-session metadata required by desktop/TV player apps.
- **Player stats & telemetry callbacks**: expose richer decode/drop/buffer health
  fields cleanly via `lychee.h` without breaking ABI compatibility.

## Native format & subtitle gaps

- **Container & stream edge cases**: expand `SegmentedDemuxer` (DASH/CMAF multi-period
  and adaptation-set switching), HLS alternate audio/subtitle renditions, and
  trick-play/B-frame edge cases in legacy containers (`MPEG-PS`, `AVI`, `FLV`).
- **Bitmap & ASS subtitles**: keep subtitle support lightweight (text + SRT/VTT/basic
  ASS + PGS/IMSC PNG bitmaps); evaluate incremental fixes for overlapping timed
  cues and RTL/fallback font shaping without pulling in heavy layout engines.
- **Chapter & embedded artwork metadata**: surface chapter lists and attached
  cover art uniformly across demuxers and bindings.

## Distribution & infrastructure

- **Prebuilt native artifacts & `flutter pub`**: verify Flutter consumers cleanly
  consume HTTPS-hosted release tarballs/XCFrameworks/AARs across clean machines,
  and evaluate pinning `file_selector` or decoupling example dependencies cleanly.
- **Rust publishing**: prepare `lychee` and `lychee-sys` crates for `crates.io`
  publishing once C ABI header stability and prebuilt binary fetching are finalized.
- **Fuzzing, benchmarks, & coverage**: grow `core/fuzz/regressions/` corpus for
  all demuxers (`MP4`, `MKV`, `TS`, `HLS`, `SegmentedDemuxer`, `PGS`, `IMSC`,
  audio containers), add automated microbenchmarks for decode/scale loops, and track
  line coverage in CI (`COVERAGE=1 tool/regression.sh`).
- **Linux FFmpeg packaging guidance**: keep LGPL-only minimal configure presets
  documented (`tool/build_ffmpeg.sh`) for downstream Linux distributors.

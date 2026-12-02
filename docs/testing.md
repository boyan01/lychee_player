# Testing

How `lychee_player` is tested across layers, from fast unit tests to rendered
pixels and audio dumps. See [AGENTS.md](../AGENTS.md#verifying-a-change) for
which areas require which checks and the five-minute verification budget;
see [development.md](development.md) for building the core and native artifacts.

## Test layers

Verify at the lowest layer that reproduces a behavior, then work upward only
for surface changes:

1. **Core unit tests & C ABI smoke (`ctest`)** — parsers, clocks, queues,
   demuxer fuzz regressions under `core/fuzz/regressions/`, and
   `c_header_test.c`. Fastest loop (< 1 min).
2. **CLI regression (`lychee_cli`)** — decodes real and synthetic media without
   opening a window, checks audio output, frame hashes/PPMs, and pipeline logs.
   Pass `--seconds N` so tests finish promptly and check the trailing `summary:`
   line. Run `tool/regression.sh` across generated media (`TSAN=1`, `ASAN=1`,
   `COVERAGE=1`).
3. **Desktop GLFW harness (`lychee_glfw`)** — exercises swapchains, resize,
   scaling, HDR mapping, and GPU frame upload through the real OS compositor.
4. **Native SDK harnesses** — `swift test` and `examples/swift` on Apple; Gradle
   unit tests, `tool/android_check.sh`, and `examples/android` (`url`, `hw`,
   `snapshot` extras) on Android.
5. **Flutter plugin & integration tests** — `flutter test` for Dart/FFI bindings
   plus `cd flutter/example && flutter test integration_test -d <device>` for
   real texture registration and teardown (`flutter run` when testing GPU
   compositing visually).

## Sanitizers, fuzzing, and linting

- **TSan / ASan / UBSan / Coverage**: `TSAN=1 tool/regression.sh`,
  `ASAN=1 tool/regression.sh`, `COVERAGE=1 tool/regression.sh`.
  On newer Linux kernels where TSan hits ASLR mapping conflicts, run under
  `setarch x86_64 -R` with Clang.
- **LibFuzzer (`tool/fuzz.sh`)**: fuzzes internal parsers (MP4, Matroska,
  MPEG-TS, HLS, SegmentedDemuxer/DASH, subtitle files, PGS, MP3, FLAC, WAV,
  ADTS, Ogg, FLV, AVI, MPEG-PS) under ASan + UBSan (`FUZZ_TARGET`,
  `FUZZ_SECONDS`, `JOBS`). Requires Homebrew LLVM on macOS (`brew install llvm`)
  or Clang on Linux. Save crashing inputs under `core/fuzz/regressions/<target>`
  so unit tests replay them automatically.
- **Formatting & static analysis**: `tool/format.sh` runs `clang-format` on
  changed lines; `tool/tidy.sh` runs `clang-tidy` on core changes;
  `dart analyze`, `swift test`, and `cargo check` check binding layers.

## Checking frames by pixels

`tool/frame_check.py` (Python stdlib + `ffmpeg` / `ffprobe`) decodes the frame
at a snapshot's PTS with FFmpeg, handles rotation, scales it to the video rect,
and compares pixels. On failure it writes `FILE.diff.ppm` (4x amplified diff).

Pass thresholds: **PSNR >= 28 dB**, **MAE <= 4**, **worst 32x32 tile <= 40**,
and pure black outside the letterboxed/pillarboxed video rectangle.
*(VideoToolbox hardware tone-mapping on Apple can sit around 27.9 dB against
FFmpeg's software tone-map on synthetic HDR stripes while holding MAE and tiles
well below the cap.)*

```sh
lychee_cli --virtual-time --seconds 1.2 --frame-ppm 1:/tmp/f.ppm video.mp4 |
  python3 -I tool/frame_check.py video.mp4 --log -
lychee_glfw --seconds 2 --size 800x600 --snapshot 1.5:/tmp/w.ppm video.mp4 |
  python3 -I tool/frame_check.py video.mp4 --log -
python3 -I tool/frame_check.py video.mp4 /tmp/w.ppm --pts 1033333 \
  --video 0,150,1600,900 --self-test
```

### Native example snapshots

- **macOS & iOS (`examples/swift`)**: accepts `--seconds`, `--snapshot`, and on
  macOS `--size WxH` (in points). macOS captures via ScreenCaptureKit (the
  launching terminal app must hold Screen Recording permission); iOS captures
  from the view hierarchy:

  ```sh
  Example.app/Contents/MacOS/Example --seconds 3 --size 405x720 \
    --snapshot 1.5:/tmp/s.ppm video.mp4 | python3 -I tool/frame_check.py video.mp4 --log -
  xcrun simctl launch --console-pty booted tech.soit.lychee.example --seconds 5 \
    --snapshot 3:/tmp/s.ppm video.mp4 | python3 -I tool/frame_check.py video.mp4 --log -
  ```

- **Android (`examples/android`)**: accepts `--es snapshot SEC:NAME,...` (seconds
  after first frame), pauses, copies the `SurfaceView` via `PixelCopy`
  (`LycheePlayerView.snapshot`), writes PPMs to external files (or an absolute
  app-private path readable with `adb exec-out run-as`), and logs `snapshot ...`:

  ```sh
  adb shell am start -n tech.soit.lychee.example/.MainActivity \
    --es url http://127.0.0.1:8765/rotated.mp4 --ez hw false \
    --es snapshot 2:a.ppm,3.5:b.ppm
  adb pull /sdcard/Android/data/tech.soit.lychee.example/files/. /tmp/snaps
  adb logcat -d -s lychee-example:I | grep -o 'snapshot .*' |
    sed 's|/[^ ]*/files/|/tmp/snaps/|' |
    python3 -I tool/frame_check.py rotated.mp4 --log - --bilinear --matrix bt601
  ```

  - Add `--matrix bt601` when checking standard Android emulators whose
    compositor converts YUV with BT.601 regardless of dataspace; omit it on
    physical devices to verify BT.709 colorimetry.
  - Add `--bilinear` to match `PixelCopy`'s 4-tap texture sampling at large
    downscale ratios instead of `swscale`'s low-pass filter.
  - On Android TV/padded YUV buffers where `PixelCopy` has separate crop/readback
    behavior, use `tool/android_compositor_check.py` (which drives `snapshot_pause`,
    reads the SurfaceFlinger layer buffer/crop/dataspace, and calls
    `tool/frame_check.py --android-compositor METADATA.json` for unrotated SDR
    YUV420):

    ```sh
    python3 -I tool/android_compositor_check.py --device emulator-5554 \
      --url http://127.0.0.1:8765/mpeg2_mp3.mpg \
      --media /tmp/lychee-media/mpeg2_mp3.mpg --seek 4.4,5.48 \
      --out /tmp/lychee-compositor
    ```

`python3 -I tool/frame_check_test.py` checks the HDR reference against
independently generated in-gamut light.

## Checking audio for clicks

`lychee_cli --audio-dump FILE` (with `--virtual-time` or `--null-audio`, and
`--volume 1`) records the silent audio device output (48 kHz float WAV, mixed
with silence where nothing played). `tool/audio_check.py` detects clicks
(waveform steps) and optional gaps/level bounds (`--max-gap MS` for seamless
loops, `--expect-gap MS`, `--min-peak X`, `--max-peak X`, `--threshold`, and
`--samples LOG` paired with `--audio-samples SEC:FRAMES`).

```sh
lychee_cli --virtual-time --volume 1 --seconds 4 --seek 5.2 --seek-after 1 \
  --audio-dump /tmp/a.wav video.mp4
python3 -I tool/audio_check.py /tmp/a.wav
```

## Per-area verification

After identifying touched areas with `tool/changes.sh`, run the matching checks:

- **Audio**: unit tests + `lychee_cli --seconds N --audio-dump` +
  `tool/audio_check.py` across seeks and audio track switches (using virtual
  time for speed, and real-time audio output on host when timing matters).
- **Core pipeline / demuxers / clocks / text subtitles**: unit tests +
  `TSAN=1` & `ASAN=1` `tool/regression.sh` (`NO_HW=1` on CPU-only environments).
  Check HDR (`HDR10`/`HLG`) changes with `--hdr-mode passthrough|tonemap|auto`.
- **Linux (`FFmpeg` / `VAAPI` / `EGL`)**: `ctest` + `lychee_glfw` OpenGL/VAAPI
  frame checks on hardware with an active VAAPI display, plus `TSAN=1`/`ASAN=1`
  regression.
- **Windows (`MediaFoundation` / `D3D11` / `WASAPI`)**: `ctest` +
  `lychee_cli`/`lychee_glfw` (zero-copy GPU frame path) + `flutter test` and
  `integration_test -d windows`.
- **Apple (`AVFoundation` / `VideoToolbox` / `Metal` / `Swift`)**: `ctest` +
  `swift test` (zero warnings) + macOS/iOS simulator builds (`examples/swift`) +
  pixel checks via `frame_check.py` + `flutter test` and `integration_test -d macos`
  / iOS simulator.
- **Android (`MediaCodec` / `AAudio` / `SurfaceView` / `FlutterTexture`)**:
  `ctest` + native Kotlin unit tests (`gradlew :lychee:testDebugUnitTest`) +
  `tool/android_check.sh` on emulator/device + Flutter APK build &
  `integration_test` (with and without hardware decode).
- **Rust (`rust/`)**: `cargo test` and `cargo clippy -- -D warnings`.
- **Flutter (`flutter/`)**: `dart analyze`, `flutter test`, and example
  `integration_test` on target platforms.
- **CI (`.github/workflows/ci.yml`)**: build and test workflow covering macOS,
  iOS, Linux (prebuilt FFmpeg + software tests), Windows, Android, and Rust.
  CI cannot cover live VAAPI hardware decode, physical mobile/TV SurfaceView
  compositors, or OS compositor capture.

## Platform & environment gotchas

- **Prebuilt native artifacts**:
  - **Apple** (`flutter/darwin/lychee_player.podspec` and
    `flutter/darwin/lychee_player/Package.swift`): uses the local
    `flutter/darwin/Frameworks/lychee.xcframework` whenever it exists without a
    `.prebuilt` marker; otherwise downloads the XCFramework pinned in
    `flutter/prebuilt.json` into `~/.cache/lychee_player` and unpacks it under
    `flutter/darwin/Frameworks/prebuilt/`. After changing C/C++/Swift code,
    rebuild via `tool/release.sh build apple` (or `tool/build_apple.sh`) so
    Flutter does not test a stale framework.
  - **Android** (`flutter/android/build.gradle.kts`): uses the local Maven
    repository `sdk/android/build/repo` when it contains both the AAR and POM
    for the exact version in `flutter/pubspec.yaml`; otherwise downloads the
    AAR pinned in `flutter/prebuilt.json` into `~/.cache/lychee_player/<tag>/maven`.
    After changing C/C++/Kotlin code, republish locally via
    `sdk/android/gradlew -p sdk/android :lychee:publish` (or
    `tool/release.sh build android`).
  - **Windows / Linux**: compile `core/` directly from source (Linux downloads
    the FFmpeg archive pinned in `flutter/prebuilt.json` unless
    `LYCHEE_FFMPEG_ROOT` is set).
- **`LYCHEE_PREBUILT_URL`**: must be HTTPS and reachable from the user or CI
  machine; HTTP URLs are rejected by `curl`/`Gradle`.
- **SwiftPM & CocoaPods**: `flutter/darwin/lychee_player/Package.swift` resolves paths via `#filePath`,
  so edits require regenerating or clean-building when testing as a package. If
  `flutter/example/macos/Runner.xcodeproj` opens in Xcode, verify the
  `lychee_player` package reference stays wired up cleanly. Run CocoaPods/Xcode
  commands under `LANG=en_US.UTF-8` if Unicode environment issues arise.
- **macOS / iOS minimums & simulator limits**: Apple SDK targets require
  `macOS 11` / `iOS 16` minimum (`examples/swift` macOS targets newer Xcode SDKs).
  On the iOS simulator, `CVPixelBuffer`s are not `IOSurface`-backed, so Metal
  uploads fall back cleanly to texture pixel upload paths rather than zero-copy
  `IOSurface` binding. `VTVideoDecoder` delivers NV12 or 10-bit P010 directly for
  native HDR callers.
- **Android JNI & performance**: load native code through `System.loadLibrary("lychee")`
  so `JNI_OnLoad` caches the `JavaVM*` required by MediaCodec/NDK paths. Debug/unoptimized
  software audio or frame conversion can cause underruns — ensure `-O2` (already
  configured for C core targets in Android CMake) when profiling audio/video.
- **Android emulator networking & `SurfaceView` quirks**: if an Android emulator's
  `10.0.2.2` bridge drops TCP streams under load, serve test media on the host
  and tunnel with `adb reverse tcp:8765 tcp:8765` against `http://127.0.0.1:8765/...`.
  When rotating or resizing a `SurfaceView` holder (`setFixedSize`), or
  switching decoder output surfaces on hardware TV compositors where
  `setOutputSurface` leaves GPU composition artifacts, rebuilding the decoder
  surface path keeps hardware overlay planes (`DEVICE` composition) intact. Run
  the frame-dispatch / Choreographer thread at display priority on Android.
- **Android emulator `MediaCodecAudioDecoder` (preview APIs)**: some Android
  preview system images have CCodec Binder IPC stalls in standalone NDK
  `AMediaCodec` unit tests even when full APK playback succeeds — re-verify on
  a stable API image (e.g., API 33/34) before suspecting a decoder bug.
- **Windows Ninja + MSVC (`VSINSTALLDIR`)**: when driving Ninja from MSYS/Git
  Bash or SSH with Visual Studio tools, ensure `VSINSTALLDIR` ends with `\` so
  CMake/clang/cl resource discovery works cleanly.
- **Flutter `integration_test` headless/offscreen**: `flutter test -d macos` runs
  without rendering a visible window unless run with `flutter run` — use
  `flutter run` when visually verifying frames or OS compositing, and
  `integration_test` for API/teardown/lifecycle checks.
- **Subtitle scope**: subtitle rendering intentionally stays lightweight
  (plain text, WebVTT/SRT/ASS basic cues, and PGS bitmap overlays — see
  [roadmap.md](roadmap.md)).

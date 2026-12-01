# Development

How to build, run and check lychee_player from this repository. Using the
packages is in the [README](../README.md), the Flutter plugin's
[README](../flutter/README.md) and [native SDKs](native-sdks.md); running tests
and pixel/audio checks is in [testing.md](testing.md); verification scope and
rules are in [AGENTS.md](../AGENTS.md); releasing is in
[releasing.md](releasing.md).

## Layout

```
core/                 C++ core, no UI toolkit dependency
  include/lychee/     lychee.h, the only public header (C ABI)
  src/
    media/            backend-neutral interfaces and value types (Demuxer,
                      VideoDecoder, AudioDecoder, AudioSink, FrameConverter),
                      and util/ shared parsers, resampler and scaler
    pipeline/         Player state machine (player/), MediaClock, PacketQueue,
                      SubtitleRenderer, Thumbnailer, and audio/, video/, live/
    assembly/         factory.cc, data_source_factory.cc, probing_demuxer
    backends/
      builtin/        CPU frame converter, PCM/text/PGS decoders, null sink,
                      merging demuxer, and subtitle file parser
      demuxers/       built-in format demuxers: audio/ (MP3/FLAC/WAV/ADTS/Ogg),
                      avi/, flv/, mpegps/, legacy/ (shared indexed base),
                      matroska/, mp4/, mp2t/, hls/, dash/ (MPD XML parser),
                      and segmented/ (shared adaptive demuxer for HLS & DASH)
      platform/
        apple/        VideoToolbox/AudioToolbox decoders, CoreAudio output,
                      CVPixelBuffer conversion, NSURLSession HTTP(S)
        android/      MediaCodec decoders, AAudio output, HttpURLConnection
                      HTTP(S), content://
        windows/      D3D11 video processor, WASAPI output, WinHTTP HTTP(S),
                      and media_foundation/ (ASF reader and system MFT decoders)
        linux/        PulseAudio (and PipeWire's pulse server) output, libpng
                      subtitle image decoding
        ffmpeg/       FFmpeg demuxer and decoders (Linux only)
        iconv/        subtitle character encoding conversion (macOS, iOS, Linux)
    api/              C API implementation (c_api.cc) and testing hooks (testing.cc)
  fuzz/               libFuzzer targets over the parsers (tool/fuzz.sh)
examples/cli/         headless player for regression testing
examples/glfw/        windowed player without Flutter (GLFW + Metal on macOS,
                      Direct3D 11 on Windows, OpenGL ES on Linux)
flutter/              Flutter plugin (lib/; darwin/ for iOS and macOS, android/,
                      windows/, linux/) and its example app
sdk/apple/            Swift package for macOS and iOS apps, and its example app
sdk/android/          Android library (AAR) for Android apps, and its example app
rust/                 lychee-sys (raw bindings, builds the core) and lychee (safe API)
```

## Building the core

Requires CMake and Ninja (and `pkg-config`, `libpulse-dev`, `libpng-dev`
and FFmpeg 8+ development libraries on Linux; on macOS, Windows and
Android, FFmpeg on `PATH` such as `brew install ffmpeg` is only used to
generate test media for `tool/regression.sh` and compare pixels in
`tool/frame_check.py`). macOS, iOS, Android and Windows build
unconditionally without FFmpeg (`core/CMakeLists.txt` enables FFmpeg on
Linux only): MP4 (fragmented too), Matroska/WebM, MPEG-TS, HLS (TS and
fMP4 segments, AES-128, audio renditions, WebVTT and fMP4 WebVTT/IMSC
subtitle renditions, variants as video tracks) and DASH (VOD) play from
files and http(s) URLs. Apple uses H.264/HEVC (and VP9, plus AV1 on
hardware-capable chips such as M3 or A17 Pro) via VideoToolbox, and AAC,
ALAC, MP3, MP2, Opus, FLAC and AC-3 via AudioToolbox, plus tx3g, PGS and
IMSC subtitles.
Standalone MP3, FLAC, PCM/float WAV, ADTS AAC and Ogg Opus/FLAC also
play and seek through the internal demuxers. Android and Linux
additionally decode Ogg Vorbis; Apple and Windows have no system Vorbis
decoder. MP3 uses Xing/VBRI seek
information (a byte-rate estimate when absent), FLAC its SEEKTABLE and
frame timestamps, WAV sample offsets, ADTS a sparse frame index, and
Ogg page granules. WAV accepts PCM and IEEE float, including compatible
WAVE_FORMAT_EXTENSIBLE layouts.
FLV (H.264, HEVC, AV1 with AAC, and HTTP-FLV live streams) and AVI
(H.264, MPEG-4 Part 2, MPEG-2 with MP3/PCM) play through internal readers
on all platforms. MPEG-4 Part 2 AVI uses Windows or Android system
decoders where available (and FFmpeg on Linux); the tested Mac's
VideoToolbox rejects it.
MPEG-PS reads MPEG-2 video and MP2, MP3 or DVD AC-3 audio. Apple and
Windows decode these when the system codecs are installed (and Linux
through FFmpeg). Android phone
images can omit MPEG-2 entirely; the Android TV image tested exposes
MPEG-2 and MP3, but no MP2 or AC-3 decoder. Unsupported tracks are disabled.
PS currently selects the first audio stream and needs a finite input.
FLV, AVI and PS scan headers/packets at open to build an index capped at
one million packets; payloads stay in the source. Long or HTTP inputs
can therefore take longer to open.
`tool/regression.sh` tests the core. Set `NATIVE_MPEG2=1` on Windows
with a system MPEG-2 decoder to include its optional cases. Android's
`ANDROID_SERIAL=... LYCHEE_AUDIO_ONLY=1 tool/android_check.sh` runs the
CLI audio/legacy-container matrix without an APK; set `NATIVE_MPEG2=1`
on a TV/device that exposes that decoder. On Windows it plays the same
containers with H.264, HEVC, VP9 and AV1 (Media Foundation, on the GPU or
the CPU/WARP), AAC,
MP3, MP2, FLAC, ALAC, Opus and AC-3, and text/PGS/IMSC subtitles; `flutter build windows`
builds the core from source without FFmpeg.
Windows ASF (WMV/WMA) uses Media Foundation's content info, splitter,
indexer and system decoders (`MFAsfDemuxer`).
Indexless input seeks by replaying from
the beginning through the system splitter.
HEVC, VP9 and AV1 require the corresponding Microsoft Store Video
Extensions. Missing extensions leave that video track unavailable.
Android plays the same containers with H.264, HEVC, VP8, VP9 and AV1,
and AAC, MP3, MP2, Opus, FLAC, Vorbis, ALAC and AC-3
through MediaCodec. AC-3 requires an installed system decoder; when one
is missing, the audio track is disabled and video continues. Both read http(s) through the system (WinHTTP,
`HttpURLConnection`). IMSC text keeps paragraph/span timing and line breaks;
styles are dropped. IMSC image subtitles use timed PNG pictures in their
explicit regions, through the existing bitmap-subtitle API. Region extents
use pixels and match the PNG dimensions; origins use pixels, or percentages
when the root canvas has a pixel extent, as defined in
[IMSC 1.2 section 10](https://www.w3.org/TR/ttml-imsc1.2/#image-profile-constraints).
Both ISO 14496-30
`subs` auxiliary resources and relative/absolute file or HTTP(S) image
URIs are read; PNG dimensions, input and decoded pixels are bounded.
PNG decoding uses ImageIO, Windows Imaging Component, Android's system
decoders, and the system libpng on Linux. Android apps on API 26–29 need
the Java VM retained by `System.loadLibrary("lychee")`; API 30 and later
also have a native PNG decoder for programs without a VM.
This is basic image placement,
with no text styling or layout engine. HLS measures active network transfers on all three system
HTTP clients and adapts between compatible TS or fMP4 variants.


```sh
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure
./build/examples/cli/lychee_cli --seconds 5 path/to/video.mp4
```

`lychee_cli` runs the pipeline without a window, reports state/position/drops,
and serves as the automation harness (`./build/examples/cli/lychee_cli --help`
for all flags: virtual-time simulation, live-input fault injection, frame PPM
dumps, audio WAV dumps, and `lychee_thumbnailer` checks). See
[testing.md](testing.md) for regression suites, sanitizers, fuzzing, pixel
checks (`tool/frame_check.py`), and audio click checks (`tool/audio_check.py`).

With GLFW installed (`brew install glfw` on macOS, `libglfw3-dev`/`libegl-dev`/
`libgles-dev` on Linux, or CMake auto-fetching GLFW 3.5.1 on Windows unless
`-DLYCHEE_FETCH_GLFW=OFF`), the build also produces `build/examples/glfw/lychee_glfw`,
which renders through the real GPU/window compositor (Metal on macOS, D3D11 with
multi-adapter tracking on Windows, OpenGL ES 3 / VAAPI dmabuf on Linux). On
Linux, the GLFW and Flutter EGL shaders map PQ and HLG dmabufs to SDR BT.709
using PQ-encoded IPT (203 nits SDR white, 1000-nit HLG reference), while the
core keeps original P010 planes and color metadata for native HDR callers.

`tool/changes.sh` maps touched files to check areas; see
[testing.md](testing.md) for verification commands and [roadmap.md](roadmap.md)
for open work.

## Apple frameworks

The Flutter plugin's iOS/macOS pod and the Swift package both link the
prebuilt xcframework from `flutter/darwin/Frameworks`: `lychee.xcframework`
(the core, built without FFmpeg using VideoToolbox, AudioToolbox and
internal demuxers; a dynamic framework per slice carrying only
`lychee/lychee.h`). Build it once (requires CMake and Ninja), and
rebuild after changing `core/` (`tool/release.sh build apple` runs the
same script):

```sh
tool/build_apple.sh            # flutter/darwin/Frameworks/lychee.xcframework
```

The xcframework has a universal macOS slice (`arm64` + `x86_64`), an iOS
device slice (`arm64`) and an iOS simulator slice (`arm64` + `x86_64`).

## Example apps

### Swift

The example app (`sdk/apple/Example/Example.xcodeproj`, one target for macOS
and iOS) plays `LYCHEE_URL`, default `/tmp/lychee-media/h264_aac.mp4`:

```sh
xcodebuild -project sdk/apple/Example/Example.xcodeproj -scheme Example \
  -destination 'platform=macOS' -derivedDataPath build/sdk-apple build
build/sdk-apple/Build/Products/Debug/Example.app/Contents/MacOS/Example
```

The Swift example accepts the same `--soak SEC URL` and `--seconds N`
arguments as the GLFW harness. Both its macOS app and iOS simulator app
repeat seeks and file switches through their display-link frame driver.

For the iOS simulator use `-destination 'generic/platform=iOS Simulator'`,
`xcrun simctl install booted .../Debug-iphonesimulator/Example.app` and
`SIMCTL_CHILD_LYCHEE_URL=... xcrun simctl launch booted tech.soit.lychee.example`;
the simulator reads `/tmp` of the Mac.

### Android

The example app (`sdk/android/example`, `:example:assembleDebug`) builds
against `:lychee` (or a published repo with `-Plychee.example.repo=...`
and `-Plychee.example.version=...`). `tool/android_check.sh` runs the
unit tests, audio timing checks and example snapshots on an emulator or
device.

The example plays the
`url` intent extra, by default `h264_aac.mp4` from `tool/serve_media.py`
through `adb reverse tcp:8765 tcp:8765`; `--ez hw false` decodes in
software. `--es soak 3 --es soak_url OTHER_URL` repeats seeks and file
switches every three seconds, and `--es seconds 600` closes the activity
after ten minutes with a `summary:` line in logcat:

```sh
adb shell am start -n tech.soit.lychee.example/.MainActivity --es url http://127.0.0.1:8765/rotated.mp4
```

### Flutter

The example app (`flutter/example`) turns off the macOS App Sandbox so it can
open arbitrary paths. It plays `--dart-define=LYCHEE_URL=...` on start.
On iOS and Android, which pass no arguments, `--dart-define=LYCHEE_SECONDS=5`
does what `--seconds 5` does on the desktop.

## How the Flutter plugin is built

The plugin lives in `flutter/`. On iOS and macOS it builds with CocoaPods
(`darwin/lychee_player.podspec`) or, with Flutter's Swift Package Manager
integration on, as a Swift package (`darwin/lychee_player/Package.swift`);
both take `lychee.xcframework` above. The Swift package pulls frames
through `sdk/apple`'s `LycheeFrameDriver` (`tool/release.sh` copies its
sources into the published package), and `darwin/embed_frameworks.sh`
embeds `lychee.framework` when invoked from the app's final embed phase
(as `flutter/example/tool/lychee_apple.sh` does). The pod cannot depend
on a Swift package and keeps a port of `LycheeFrameDriver`.

Outside this repository (from pub.dev, or a git dependency without local
builds), the plugin takes the Apple xcframework and the Android AAR from the
GitHub release that `flutter/prebuilt.json` pins, downloaded into
`~/.cache/lychee_player` (SwiftPM's own cache for resolved binary targets;
the app's derived build directory for `embed_frameworks.sh`) and checked
against their SHA-256s; `LYCHEE_PREBUILT_URL` names
a mirror of the release URL (an https one for SwiftPM). Inside it, local
builds win: `lychee.xcframework` in `flutter/darwin/Frameworks` (without
a `.prebuilt` stamp) and the AAR in
`sdk/android/build/repo`. Windows and Linux compile the repository's
`core/`, or in the published package the copy `tool/release.sh` puts into
`flutter/core` while pub packs it.

### Per platform

- **macOS and iOS**: `lychee.xcframework` above (FFmpeg-free, MIT/BSD);
  macOS 11 and iOS 16 or newer.
  The current SDK's libc++ supports nothing older on macOS, and the core
  converts frames with `VTPixelTransferSession` (iOS 16).
- **Android**: the `io.github.boyan01.lychee:lychee` AAR from the Android
  library above, published into
  `sdk/android/build/repo`, where the plugin looks for it first; rerun
  `sdk/android/gradlew -p sdk/android :lychee:publish` after changing
  `core/`. The AAR is FFmpeg-free (MIT/BSD), has all three supported
  ABIs (`armeabi-v7a`, `arm64-v8a`, `x86_64`), and needs minSdk 26 (AAudio).
- **Windows**: `flutter build windows`. Compiles the core from source
  without FFmpeg (Media Foundation, WinHTTP, WASAPI, internal demuxers
  and `MFAsfDemuxer`) and ships `lychee_player.dll` next to the app.
- **Linux**: `flutter build linux`. The plugin downloads the FFmpeg that
  `flutter/prebuilt.json` pins (`ffmpeg-linux-x86_64.tar.xz` or
  `ffmpeg-linux-arm64.tar.xz`, the release's decode-only LGPL 2.1 build,
  8 MB of libraries) into
  `~/.cache/lychee_player` on first configure and bundles it next to
  `liblychee_player.so`; `LYCHEE_PREBUILT_URL` mirrors it and
  `LYCHEE_FFMPEG_ROOT` (CMake or environment) names a local one instead,
  e.g. from `tool/build_ffmpeg.sh linux-x86_64 SRC` or `linux-arm64`,
  on that architecture (needs `pkg-config`, `libva-dev`, `libdrm-dev`,
  `libgnutls28-dev`, `zlib1g-dev` and on x86_64 `nasm`; the release
  builds both on Ubuntu 22.04, the oldest distribution it supports, for
  its glibc, on GitHub's x86_64 and arm64 runners). Its libraries load the
  system's libva, libva-drm, libdrm, GnuTLS and zlib (`libva2`,
  `libva-drm2`, `libdrm2`, `libgnutls30`, `zlib1g`). Apps need
  `libgtk-3`, `libpulse0` and `libpng16-16` at runtime. The core alone needs FFmpeg 8 or newer, which Ubuntu 22.04
  does not ship: point pkg-config at a prebuilt one
  (`PKG_CONFIG_PATH=<ffmpeg>/lib/pkgconfig`, `LD_LIBRARY_PATH=<ffmpeg>/lib`
  to run the CLI, or `-DLYCHEE_FFMPEG_ROOT=...`) and install `libpulse-dev` and `libpng-dev`.

## FFmpeg builds (Linux only)

Only Linux builds and links FFmpeg. On Linux, the core's own CMake build
(the CLI, the GLFW example, `tool/regression.sh`) links the FFmpeg found
by `pkg-config` or passed via `-DLYCHEE_FFMPEG_ROOT=...` (`FFMPEG_ROOT=...`
for scripts).
The Linux builds from `tool/build_ffmpeg.sh linux-x86_64 SRC` and
`tool/build_ffmpeg.sh linux-arm64 SRC` are LGPL 2.1+ (the script checks
`configure`'s license line), using the system's GnuTLS (LGPL 2.1+),
`libva`, `libva-drm`, `libdrm` and `zlib`. Setting `DAV1D_SOURCE_DIR` in
the environment (as `tool/release.sh build linux` does) links `dav1d`
(BSD-2-Clause) statically into `libavcodec` for software AV1 decoding.

`tool/build_ffmpeg.sh` enables only what the Linux backend plays:
`mov`, `matroska`, `mpegts`, `hls`, `flv`, `ogg`, `mp3`, `aac`, `ac3`,
`eac3`, `flac`, `wav`, `srt`, `webvtt` and `ass` demuxers;
H.264, HEVC, VP8, VP9, AV1 (VAAPI hardware + `libdav1d` software),
MPEG-2 and MPEG-4 video decoders;
AAC, `aac_latm`, MP3, MP2, Opus, Vorbis, FLAC, ALAC, AC-3, E-AC-3 and
PCM audio decoders;
SubRip/SRT, WebVTT, `movtext`, ASS/SSA, `text`, PGS, DVB and VobSub
subtitle decoders;
and `file`, `data`, `http`, `https`, `httpproxy`, `tcp`, `tls` and `crypto`
protocols. Other formats need an entry in its lists.

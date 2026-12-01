# Development

How to build, run and check lychee_player from this repository. Using the
packages is in the [README](../README.md), the Flutter plugin's
[README](../flutter/README.md) and [native SDKs](native-sdks.md); what
to check for a change is in [AGENTS.md](../AGENTS.md); releasing is in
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
./build/examples/cli/lychee_cli --seconds 5 path/to/video.mp4
```

`lychee_cli` pulls frames at a simulated 60 Hz and reports state, position,
dropped frames and clock drift. Options: `--seek SEC [--seek-after SEC]`,
`--no-hw`, `--cpu` (CPU BGRA frames), `--rgba` (CPU RGBA frames),
`--native` (the decoder's own `CVPixelBuffer`s, 10-bit for HDR),
`--d3d11` (Windows: shared D3D11 textures, as the Flutter plugin takes them),
`--d3d11-hdr` (Windows: PQ / BT.2020 R10G10B10A2 textures for HDR,
BGRA for SDR and CPU fallback),
`--refresh HZ`, `--vsync-jitter US`, `--volume 0..1` (muted by default),
`--rate R [--rate-after SEC]`, `--loop`, `--open-after SEC URL` (reopen on
the same player), `--select TYPE:INDEX[@SEC] [--select-after SEC]` (TYPE
is `video`, `audio` or `subtitle`, INDEX a track index as the CLI lists
them; -1 turns the type off; `@SEC` makes that one SEC seconds in instead
of `--select-after`'s), `--variant INDEX@SEC` (HLS: pin a variant as
the CLI lists them, -1 adapts again; repeatable), `--max-bitrate
BPS[@SEC]` (cap automatic variant selection), `--seek-edge SEC` (live
HLS: seek to the live edge), `--virtual-time` (play on a simulated clock, as fast
as the media decodes, with audio to a null sink). `--live` pushes the
file's packets into a live input when a sender would send them, with
`--latency MS`, `--live-jitter MS`, `--live-stall SEC FOR`,
`--live-flush SEC`, `--live-gap SEC FOR`, `--live-audio-gap SEC FOR` and
`--live-audio-jump SEC` (audio timestamps 16 hours ahead from SEC on) to
simulate the network and the sender.
`--add-subtitle URL` (repeatable) adds a subtitle file right after the
open, in the encoding `--subtitle-encoding NAME` names (default: guessed),
selected once loaded unless `--subtitle-keep-selection` is given;
`--subtitle-delay SEC` shows subtitles SEC later (negative: earlier).
`--header 'NAME: VALUE'` (repeatable) adds an HTTP request header to every
request of the media and of the added subtitle files.
`--audio URL` (repeatable) plays a separate audio file with the media
(`lychee_open_options.audio_urls`), also after `--switch-after`;
`--next-audio URL` does so for `--next`'s.
`--subtitle-ppm FILE` writes each subtitle with pictures (bitmap
subtitles) onto a grey canvas of the video's size. `--verbose` logs at
the debug level: state changes, and the playback stats every 5 s.
`--frame-ppm SEC:FILE` (repeatable) writes the frame on screen SEC seconds
into the run, upright, as a binary PPM (CPU frames as they are,
`CVPixelBuffer`s through VideoToolbox to SDR BT.709, D3D11 textures through
a staging copy) and prints `snapshot FILE pts=US size=WxH`.
With `--d3d11-hdr`, the dump retains PQ samples normalized to bytes;
it is a data check, not an SDR preview. The CLI also prints the texture
format and the center pixel's raw 10-bit RGB values.
`--thumbnail SEC:FILE` (repeatable) plays nothing and instead writes the
thumbnail at each position (`lychee_thumbnailer`), fitted to
`--thumbnail-size WxH`, the frame showing there with `--thumbnail-exact`,
and prints a `snapshot` line for `tool/frame_check.py` with the picture
as the video rectangle. `--thumbnail-cancel-after SEC` and
`--thumbnail-destroy-after SEC` cancel or destroy the thumbnailer from
another thread while a request runs.


With GLFW installed (`brew install glfw`) the build also produces
`build/examples/glfw/lychee_glfw path/to/video.mp4`: a window that draws the
frames with Metal. Space pauses, left/right seek 5 s, escape quits.
`--seconds N` quits after N seconds and `--key SEC:NAME` (`space`, `left`,
`right`, `escape`) presses a key at SEC seconds, for unattended runs; it
then prints a summary (decoder, frames rendered and dropped, position).
`--soak SEC URL` loops and, every SEC seconds, seeks twice to random
positions and then switches to the other file. `MINUTES=10 tool/soak.sh
-- build/examples/glfw/lychee_glfw --soak 3 OTHER_FILE FILE` checks the
harness's memory and thread counts while it does so.
`--size WxH` sets the window's client size (in points on macOS, where the
drawable is that times the display's scale), and `--snapshot SEC:FILE`
(repeatable; after any `--key` due at the same time) reads back what the
window drew once a frame is on screen and writes it as a binary PPM,
printing `snapshot FILE pts=US size=WxH video=X,Y,W,H` (the rectangle the
frame was fitted into). On
Windows the same program (`main_win.cc`) draws with Direct3D 11 the frames
the Flutter plugin takes: shared D3D11 textures on the adapter it draws
with, CPU BGRA frames otherwise (`--cpu` forces them, `--no-hw` decodes in
software); its summary also counts the frames of each kind and the
device losses (it makes a new device after a GPU reset), and `--adapter
SEC:N` moves it to the Nth DXGI adapter at SEC seconds, as a window moved
to a display on another GPU. Without `--adapter` it draws on the adapter
of the display the window is on, and follows the window to another one. CMake
downloads GLFW 3.5.1 there (hash-pinned; `-DLYCHEE_FETCH_GLFW=OFF` skips the
example). On Linux (`main_linux.cc`; needs `libglfw3-dev`, `libegl-dev` and
`libgles-dev`) it draws with OpenGL ES 3 on EGL, as the Flutter plugin
does: CPU RGBA frames uploaded into a texture, and VAAPI dmabufs imported
as EGLImages and converted from YUV by a shader. There `--size WxH` sets
the window's client size, and `--snapshot SEC:FILE` (repeatable) reads
back what the window drew for the first frame at or after SEC seconds,
writes it as a binary PPM (P6, top row first) and prints `snapshot FILE
pts=US size=WxH video=X,Y,W,H` (the frame's pts on the file's timeline,
and where the picture is in the PPM).

The Linux GLFW and Flutter shaders use dmabuf color metadata to map PQ
and HLG to SDR BT.709 using PQ-encoded IPT, the color model used by
swscale. A small hue table locates BT.709's most saturated color, then
colors outside that gamut converge towards it. SDR white is 203 nits; HLG
uses a 1000-nit reference display. The core
keeps the original P010 planes and color metadata for native HDR callers.

`tool/regression.sh` generates a synthetic media set and runs the CLI over it
(`TSAN=1` for a ThreadSanitizer build, `ASAN=1` for AddressSanitizer and
UndefinedBehaviorSanitizer, `COVERAGE=1` for a line coverage report).
`tool/format.sh` runs clang-format on the lines a branch changed. `tool/fuzz.sh` fuzzes the
internal parsers (MP4, Matroska, MPEG-TS, HLS, DASH, subtitle files, PGS, MP3, FLAC, WAV, ADTS,
Ogg, FLV, AVI and MPEG-PS) with libFuzzer under
ASan and UBSan (`FUZZ_TARGET`, `FUZZ_SECONDS`, `JOBS`); on macOS it
needs Homebrew's LLVM (`brew install llvm`, a development tool only),
since Apple's clang has no libFuzzer runtime, and clang on Linux. Inputs
they once crashed on live in `core/fuzz/regressions/TARGET`, which the
unit tests replay. `tool/changes.sh` names the areas a branch touches, which
decide the checks it needs and the CI jobs that run. Contributors and
agents: see
[AGENTS.md](../AGENTS.md) and [roadmap.md](roadmap.md).


### Checking frames by pixels

`tool/frame_check.py` (Python's standard library and the `ffmpeg` and
`ffprobe` tools) checks a snapshot against the media: it decodes the frame
at the snapshot's pts with FFmpeg, upright, scales it to the video
rectangle, and compares. It prints PASS or FAIL with the numbers and on
FAIL writes `FILE.diff.ppm` next to the snapshot (the difference, four
times brighter).

```sh
lychee_cli --virtual-time --seconds 1.2 --frame-ppm 1:/tmp/f.ppm video.mp4 |
  python3 -I tool/frame_check.py video.mp4 --log -
lychee_glfw --seconds 2 --size 800x600 --snapshot 1.5:/tmp/w.ppm video.mp4 |
  python3 -I tool/frame_check.py video.mp4 --log -
python3 -I tool/frame_check.py video.mp4 /tmp/w.ppm --pts 1033333 \
  --video 0,150,1600,900 --self-test
```

The Swift package's example takes the same `--seconds` and `--snapshot`
(and on macOS `--size WxH` for the video view, in points). It snapshots
what the window server composited: on macOS through ScreenCaptureKit,
which needs the Screen Recording permission of the app that launches it
(a terminal), and on iOS from the view hierarchy. Pausing for the
capture keeps the frame on screen while it runs. In the iOS simulator
pass the arguments to `simctl launch --console-pty`:

```sh
Example.app/Contents/MacOS/Example --seconds 3 --size 405x720 \
  --snapshot 1.5:/tmp/s.ppm video.mp4 | python3 -I tool/frame_check.py video.mp4 --log -
xcrun simctl launch --console-pty booted tech.soit.lychee.example --seconds 5 \
  --snapshot 3:/tmp/s.ppm video.mp4 | python3 -I tool/frame_check.py video.mp4 --log -
```

The Android SDK's example takes snapshots with its `snapshot` intent
extra (`SEC:NAME,...`, seconds after the first displayed frame): it pauses,
copies the `SurfaceView` with
`PixelCopy` (`LycheePlayerView.snapshot`), writes the PPM into its
external files directory and logs the line, then plays on.
An absolute `NAME` writes to that path instead. This permits app-private
files, readable with `adb exec-out run-as PACKAGE cat PATH`, when scoped
storage blocks adb from its external files.

```sh
adb shell am start -n tech.soit.lychee.example/.MainActivity \
  --es url http://127.0.0.1:8765/rotated.mp4 --ez hw false \
  --es snapshot 2:a.ppm,3.5:b.ppm
adb pull /sdcard/Android/data/tech.soit.lychee.example/files/. /tmp/snaps
adb logcat -d -s lychee-example:I | grep -o 'snapshot .*' |
  sed 's|/[^ ]*/files/|/tmp/snaps/|' |
  python3 -I tool/frame_check.py rotated.mp4 --log - --bilinear --matrix bt601
```

The API 34 phone emulator used for these checks converts YUV with BT.601
whatever their dataspace, for both hardware and system software decoding.
HD fails there by its matrix alone; `--matrix bt601` checks the rest
(frame, pts, rotation, scale). Omit it on a phone, which shows whether
that path keeps BT.709.
`--bilinear` converts to RGB at native size, then samples the four source
pixels around each destination pixel center, as `PixelCopy` does when
resizing the surface into the bitmap. Without it, the reference keeps
swscale's downscaling low-pass filter. These differ on fine patterns at
large reductions: the API 34 emulator's 320x180 H.264 snapshots give
27.2-27.5 dB against the low-pass reference and over 35 dB against the
texture sampler (2026-10-29). Both modes keep the same thresholds and
reject the wrong PTS, matrix, rotation and scale.

For padded YUV buffers on Android TV, `PixelCopy` of the producer Surface
has a separate crop/readback behavior and is not a reliable measurement of
what the screen drew. Use the real compositor capture for SDR video:

```sh
# Build/install the native example first; serve the same generated media.
python3 -I tool/android_compositor_check.py --device emulator-5556 \
  --url http://127.0.0.1:8765/mpeg2_mp3.mpg \
  --media /tmp/lychee-media/mpeg2_mp3.mpg --seek 4.4,5.48 \
  --out /tmp/lychee-compositor
```

The example's optional `snapshot_pause` intent holds each frame and logs
its PTS and screen bounds. The script reads the same SurfaceFlinger layer's
allocated buffer, source crop and dataspace, verifies sRGB in the screenshot
PNG, and saves the original capture and metadata. The checker's explicit
`--android-compositor METADATA.json` mode follows Android's defined YUV crop
and BT.709/SMPTE 170M-to-sRGB transfer. It accepts unrotated SDR YUV420 only;
ambiguous layers and unsupported metadata fail rather than trying alternate
references. The default checker and all pixel thresholds are unchanged.
`LycheePlayerView.snapshot()` still uses PixelCopy; this compositor harness
does not change or repair Android's Surface readback implementation.

The reference follows the library's conventions: a stream without a color
matrix is BT.709 above 576 lines and BT.601 below, and HDR is tone-mapped
to SDR BT.709 by swscale. HDR conversion stays at 16 bits until its final
SDR result is quantized: the core uses planar GBR(A), retaining alpha, and
the pixel reference converts at native size to RGB48 without
`full_chroma_int`, then resizes the SDR RGB. Direct RGB8
output and that flag can change flat HDR colors in FFmpeg 9.0.2. The
reference's SDR flags and all pixel thresholds stay the same.
`python3 -I tool/frame_check_test.py` checks the HDR reference against
independently generated in-gamut light. Unspecified source primaries and transfer use
BT.709 too. The Apple VideoToolbox H.264/HEVC decoder gives container tags
priority over the parameter-set format's source tags; absent fields use those
defaults, rather than VideoToolbox's guessed SD profile.
A snapshot passes with PSNR at least 28 dB, a
mean absolute error at most 4 (of 255), the worst 32x32 tile's at most 40,
and, in a window, black outside the video rectangle. On the regression
media (2026-10-26) the right frame gives 30.4 dB or more, an error of 0.6
to 1.8 and a worst tile of 5 to 15, through every frame path on macOS
and Windows, at 1:1 and fitted into windows down to a quarter of its
size; the 640x360 rendition through swscale gives 29.8 dB (2026-10-27).
`--self-test` makes wrong frames from the snapshot and checks that each
fails; there they gave:

| wrong frame | PSNR | error | worst tile |
| --- | --- | --- | --- |
| the frame before or after | 19-21 dB | 3.4-12.3 | 68-217 |
| turned 180 degrees | 0.5-0.8 dB | 228-238 | 245-250 |
| turned 90 degrees, or a window rectangle of another shape | size or aspect differs | | |
| 2% too large | 17-18 dB | 6.7-15.3 | 54-214 |
| 4 pixels to the left (window) | 17.6-20.2 dB | 4.5-7.8 | 47-92 |
| black | 3.4 dB | 127 | 183 |
| BT.601 read as BT.709 | 23.4-23.9 dB | 9.2-9.8 | 16-20 |

The frame before or after differs only where the test pattern moves, which
the worst tile catches. Not covered: VideoToolbox maps bright HDR colors
differently from swscale (`hdr_pq_bars.mp4` gives 27.9 dB), and fitting a
frame into a window far smaller than it costs PSNR unless `--bilinear`
matches its texture sampling without mipmaps. The reference is decoded
from the start of the file, so late snapshots of long files take longer.


### Checking audio for clicks

`lychee_cli --audio-dump FILE` (with `--virtual-time` or `--null-audio`,
and `--volume 1`) records what the silent audio device output, mixed on
the clock's timeline with silence where it played nothing, as a 48 kHz
float WAV, until after the player is destroyed (a stop fades out too).
`tool/audio_check.py` finds clicks in it: steps in the
waveform, which a sine (the test media's audio) never has. A seek, a
pause (`--pause SEC FOR`) and a rate change fade the audio out and in
over 10 ms, so they make none; `--max-gap MS` also fails on silence
inside the recording, for a loop, whose passes must join without a gap.

```sh
lychee_cli --virtual-time --volume 1 --seconds 4 --seek 5.2 --seek-after 1 \
  --audio-dump /tmp/a.wav video.mp4
python3 -I tool/audio_check.py /tmp/a.wav
```

Volume and gain: `--gain DB[:PEAK]` sets a gain before the open,
`--fade SEC:VOLUME:MS` fades at SEC seconds of playback, and
`--expect-gap MS`, `--min-peak X` and `--max-peak X` check that a fade
reached silence and a boost stayed within full scale (scale
`--threshold` with the gain). `--audio-samples SEC:FRAMES` prints what
`lychee_player_get_audio_samples()` returned at SEC (the first call only
starts recording); `--samples LOG` compares those lines with the WAV.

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

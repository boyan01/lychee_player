# Lychee Player

[![CI](https://github.com/boyan01/lychee-player/actions/workflows/ci.yml/badge.svg)](https://github.com/boyan01/lychee-player/actions/workflows/ci.yml) [![Release](https://img.shields.io/github/v/release/boyan01/lychee-player?include_prereleases)](https://github.com/boyan01/lychee-player/releases) [![License: MIT](https://img.shields.io/github/license/boyan01/lychee-player)](https://github.com/boyan01/lychee-player/blob/main/LICENSE)

A cross-platform media player library with native GPU decoding and native
textures — one C/C++ core underneath a Flutter plugin, a Swift package, an
Android library, Rust crates and a stable C ABI.

macOS, iOS, Android and Windows builds are **FFmpeg-free** — project code is
MIT / BSD-3-Clause (the Android AAR also bundles Android NDK's
`libc++_shared.so` under Apache-2.0 with LLVM Exceptions) and uses internal
demuxers with each platform's own decoders. Linux links LGPL FFmpeg
dynamically for additional containers and software/VAAPI decoding.

## Packages

| Target | Package | Version | Guide |
| --- | --- | --- | --- |
| Flutter | [`lychee_player`](https://pub.dev/packages/lychee_player) on pub.dev | [![pub](https://img.shields.io/pub/v/lychee_player?include_prereleases)](https://pub.dev/packages/lychee_player) | [flutter/README.md](flutter/README.md) |
| Swift (macOS, iOS) | `LycheePlayer` (Swift Package) | [![release](https://img.shields.io/github/v/release/boyan01/lychee-player?include_prereleases)](https://github.com/boyan01/lychee-player/releases) | [Swift](docs/native-sdks.md#swift) |
| Android | `io.github.boyan01.lychee:lychee` on Maven Central | [![Maven Central](https://img.shields.io/maven-metadata/v?metadataUrl=https%3A%2F%2Frepo1.maven.org%2Fmaven2%2Fio%2Fgithub%2Fboyan01%2Flychee%2Flychee%2Fmaven-metadata.xml&label=maven%20central)](https://central.sonatype.com/artifact/io.github.boyan01.lychee/lychee) | [Android](docs/native-sdks.md#android) |
| Rust | `lychee` and `lychee-sys` in [`rust/`](rust) | not on crates.io yet | [Rust](docs/native-sdks.md#rust) |
| C, C++ | [`lychee.h`](core/include/lychee/lychee.h) | with every release | [C ABI](docs/native-sdks.md#c-abi) |

### Quick start (Flutter)

```dart
final player = await LycheePlayer.create();
player.open('https://example.com/video.mp4');
player.play();
LycheeVideo(player); // in the widget tree
```

For Swift, Android (Kotlin), Rust and C examples, see [docs/native-sdks.md](docs/native-sdks.md).

## Platforms

| Platform | Minimum | Hardware decoding | FFmpeg |
| --- | --- | --- | --- |
| macOS | 11 | VideoToolbox | No (FFmpeg-free, MIT) |
| iOS | 16 | VideoToolbox | No (FFmpeg-free, MIT) |
| Android | API 26 (`arm64-v8a`, `armeabi-v7a`, `x86_64`) | MediaCodec | No (FFmpeg-free, MIT) |
| Windows | 10 | Media Foundation | No (FFmpeg-free, MIT) |
| Linux | Ubuntu 22.04 (`x86_64`, `arm64`) | VAAPI | Required (LGPL) |

On macOS, iOS, Android and Windows, the core uses built-in demuxers with each
platform's own decoders (availability depends on OS and device support): H.264
and HEVC everywhere; VP8 on Android; VP9 where the system provides a decoder
(macOS 11+, iOS 26.2+, Android, Windows with the Microsoft Store VP9 extension);
AV1 where the system provides one (Apple devices with hardware AV1 such as M3
or A17 Pro, Android system hardware/software AV1 decoders, Windows with the
Microsoft Store AV1 extension); plus AAC, MP3, Opus, FLAC, ALAC and AC-3 (AC-3
requires a system decoder and may be absent on some Android devices/emulators;
Vorbis on Android and Linux; WMA on Windows). Linux dynamically links LGPL
FFmpeg (with dav1d for software AV1) for decoding and additional containers.

## Features

- **Hardware decoding**: VideoToolbox (macOS, iOS), MediaCodec (Android),
  Media Foundation (Windows) and VAAPI (Linux); falls back to a system
  software decoder when one is available (on iOS, VideoToolbox selects the
  implementation; on Linux, falls back to FFmpeg software decoding).
- **Containers**: MP4, Matroska/WebM, MPEG-TS, FLV (H.264/HEVC/AV1 + AAC,
  including HTTP-FLV live streams), AVI, MPEG-PS, MP3, FLAC, WAV, ADTS and Ogg
  (Opus and FLAC everywhere; Vorbis on Android and Linux), plus ASF (WMV/WMA)
  via the system on Windows. AVI and MPEG-PS rely on installed system codecs on
  FFmpeg-free platforms.
- **HLS & DASH**:
  - **HLS**: adaptive variants, fragmented MP4 segments, AES-128 encryption,
    alternate audio and subtitle renditions.
  - **DASH (VOD)**: segment templates, timelines, lists and indexes;
    Representations as adaptive variants, AdaptationSets as audio/subtitle
    tracks, and separate video-only + audio-only URLs opened as one input.
- **Playback**: accurate seeking, 0.25x–4x speed with pitch preservation,
  gapless looping and queued next-item playback, plus audio, video and
  subtitle track selection.
- **Subtitles**: text subtitles (SRT, WebVTT, tx3g, IMSC) with customizable
  styling, bitmap subtitles (PGS and IMSC; DVB and VobSub on Linux), external
  subtitle files/URLs (SRT, WebVTT, ASS) in UTF-8, UTF-16 or legacy encodings
  (e.g. GBK, Big5), and adjustable subtitle delay.
- **HDR**: tone-mapped to SDR, or presented natively in HDR on Apple displays
  and Windows HDR textures.
- **Live input**: push raw H.264/HEVC and AAC packets (e.g. screen mirroring)
  with built-in jitter pacing.

## Documentation

- [Flutter plugin](flutter/README.md): installation, platform setup and API.
- [Native SDKs](docs/native-sdks.md): Swift, Android, Rust and the C ABI.
- [Development](docs/development.md): repository layout, building the core,
  FFmpeg on Linux and native artifacts.
- [Testing](docs/testing.md): test layers, pixel/audio checks, CI scope and
  platform notes.
- [Releasing](docs/releasing.md): release workflow and Maven Central.
- [Roadmap](docs/roadmap.md): known limitations and planned work.
- [AGENTS.md](AGENTS.md): design rules and verification workflow for
  contributors and coding agents.

## License

MIT — see [LICENSE](LICENSE).

macOS, iOS, Android and Windows builds contain no FFmpeg or LGPL code (project
code is MIT with BSD-3-Clause code ported from Chromium; the Android AAR also
bundles Android NDK's `libc++_shared.so` under Apache-2.0 with LLVM
Exceptions). Only Linux builds link FFmpeg dynamically under the LGPL (v2.1 or
later, with BSD-2-Clause dav1d). Apps shipping Lychee Player must include the
applicable notices in [THIRD_PARTY_NOTICES](THIRD_PARTY_NOTICES), which the
prebuilt core already bundles (`lychee.framework` and
`META-INF/lychee/THIRD_PARTY_NOTICES` in Android APKs).

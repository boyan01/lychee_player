# lychee_player

[![CI](https://github.com/boyan01/lychee_player/actions/workflows/ci.yml/badge.svg)](https://github.com/boyan01/lychee_player/actions/workflows/ci.yml) [![License: MIT](https://img.shields.io/github/license/boyan01/lychee_player)](https://github.com/boyan01/lychee_player/blob/main/LICENSE)

A video and audio player for apps on macOS, iOS, Android, Windows and
Linux. It decodes on the GPU through each platform's own decoders, hands
frames to the app as native textures, and is one C library underneath a
Flutter plugin, a Swift package, an Android library and Rust crates.

> Status: beta. [docs/roadmap.md](docs/roadmap.md) lists what is missing.

## Features

- **Hardware decoding** through VideoToolbox (macOS, iOS), MediaCodec
  (Android), Media Foundation (Windows) and VAAPI (Linux),
  falling back to software when the hardware gives up.
- **Formats**: MP4, Matroska/WebM, MPEG-TS, HLS, DASH, MP3, FLAC, WAV, ADTS
  and Ogg (Opus and FLAC everywhere; Vorbis on Android and Linux); Windows also
  reads ASF (WMV/WMA) through the system. FLV (H.264, HEVC or AV1 with
  AAC, and HTTP-FLV live streams), AVI and MPEG-PS also have internal
  readers; AVI and MPEG-PS need a system decoder for the file's codecs on
  macOS, iOS, Android and Windows. Linux uses LGPL FFmpeg for additional
  containers and software/VAAPI decoding.
- **HLS**: adaptive variants, fragmented MP4 segments, AES-128, alternate
  audio and subtitle renditions.
- **DASH** (VOD): segment templates, timelines, lists and
  indexes; Representations as adaptive variants, AdaptationSets as audio
  and subtitle tracks. Separate audio files (a video-only and an
  audio-only URL) open as one input.
- **Playback**: accurate seeking, rate from 0.25x to 4x with pitch kept,
  gapless looping and a next item queued to follow without a gap, audio,
  video and subtitle track selection.
- **Subtitles**: text (SRT, WebVTT, tx3g, IMSC), drawn by the views in a
  style the app sets or left to it, and bitmap subtitles (PGS and IMSC
  images; DVB and VobSub on Linux) as pictures; subtitle files and URLs (SRT, WebVTT,
  ASS) beside the media, in UTF-8, UTF-16 or a legacy encoding such as
  GBK or Big5; a subtitle delay.
- **HDR** video tone-mapped to SDR, or kept as HDR on Apple displays and
  Windows HDR textures.
- **Live input**: push H.264/HEVC and AAC packets, e.g. from screen
  mirroring, and the player paces them against network jitter.

## Packages

| For | Package | Version | Get started |
| --- | --- | --- | --- |
| Flutter | [`lychee_player`](https://pub.dev/packages/lychee_player) on pub.dev | [![pub](https://img.shields.io/pub/v/lychee_player?include_prereleases)](https://pub.dev/packages/lychee_player) | [flutter/README.md](flutter/README.md) |
| Swift (macOS, iOS) | `LycheePlayer`, this repository as a Swift package | [![release](https://img.shields.io/github/v/release/boyan01/lychee_player?include_prereleases)](https://github.com/boyan01/lychee_player/releases) | [Swift](docs/native-sdks.md#swift) |
| Android | `io.github.boyan01.lychee:lychee` on Maven Central | [![Maven Central](https://img.shields.io/maven-metadata/v?metadataUrl=https%3A%2F%2Frepo1.maven.org%2Fmaven2%2Fio%2Fgithub%2Fboyan01%2Flychee%2Flychee%2Fmaven-metadata.xml&label=maven%20central)](https://central.sonatype.com/artifact/io.github.boyan01.lychee/lychee) | [Android](docs/native-sdks.md#android) |
| Rust | `lychee` and `lychee-sys` in [`rust/`](rust) | not on crates.io yet | [Rust](docs/native-sdks.md#rust) |
| C, C++ | [`lychee.h`](core/include/lychee/lychee.h) | with every release | [C ABI](docs/native-sdks.md#c-abi) |

```dart
final player = await LycheePlayer.create();
player.open('https://example.com/video.mp4');
player.play();
LycheeVideo(player); // in the widget tree
```

## Platforms

| Platform | Minimum | Hardware decoding | FFmpeg |
| --- | --- | --- | --- |
| macOS | 11 | VideoToolbox | No (FFmpeg-free, MIT) |
| iOS | 16 | VideoToolbox | No (FFmpeg-free, MIT) |
| Android | API 26 (arm64-v8a, armeabi-v7a, x86_64) | MediaCodec | No (FFmpeg-free, MIT) |
| Windows | 10 | Media Foundation | No (FFmpeg-free, MIT) |
| Linux | Ubuntu 22.04 (x86_64, arm64) | VAAPI | Required (LGPL) |

macOS, iOS, Android and Windows are completely FFmpeg-free (pure MIT/BSD)
and use internal demuxers with each platform's own decoders: H.264 and
HEVC everywhere, VP8 (Android), VP9 and AV1 where the system has them
(Windows needs the Store's video extensions for HEVC, VP9 and AV1; Apple
requires hardware AV1 support such as M3 or A17 Pro), plus AAC, MP3,
Opus, FLAC, ALAC and AC-3 (with Vorbis on Android and WMA on Windows).
Linux requires LGPL FFmpeg (with dav1d for software AV1) linked
dynamically for decoding and containers beyond the internal demuxers.

## Documentation

- [Flutter plugin](flutter/README.md): install, platform setup, API.
- [Native SDKs](docs/native-sdks.md): Swift, Android, Rust and the C ABI.
- [Development](docs/development.md): repository layout, building the core,
  FFmpeg on Linux, and native artifacts.
- [Testing](docs/testing.md): test layers, pixel and audio checks, CI scope,
  and platform gotchas.
- [Releasing](docs/releasing.md): the release workflow and Maven Central.
- [Roadmap](docs/roadmap.md): what is unfinished and known defects.
- [AGENTS.md](AGENTS.md): design rules and verification workflow for
  contributors and coding agents.

## License

MIT, see [LICENSE](LICENSE).

macOS, iOS, Android and Windows builds contain no FFmpeg or LGPL code
(the core is MIT with BSD-3-Clause code ported from Chromium). Only Linux
builds link FFmpeg dynamically under the LGPL (v2.1 or later, with
BSD-2-Clause dav1d). An app must ship the applicable notices in
[THIRD_PARTY_NOTICES](THIRD_PARTY_NOTICES), which the prebuilt core
already carries (`lychee.framework`, and
`META-INF/lychee/THIRD_PARTY_NOTICES` in Android APKs).

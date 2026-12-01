# AGENTS.md

`lychee_player` is a cross-platform media player with a C++ core (`core/`) and
Swift, Android, Rust, and Flutter bindings.

Context pointers — read only the document matching the task:
- Build layout, toolchains, and FFmpeg (Linux): [docs/development.md](docs/development.md)
- Test layers, per-area verification commands, frame/audio checks, and platform gotchas: [docs/testing.md](docs/testing.md)
- Releases, Maven Central, and prebuilt binaries: [docs/releasing.md](docs/releasing.md)
- Open gaps, unverified hardware paths, and known defects: [docs/roadmap.md](docs/roadmap.md)

## Autonomy

Decide implementation, refactoring, and testing details autonomously. Only stop
and ask the user for:
- `git push`, `gh release`, publishing tokens, signing certificates, or secrets.
- Hands-on checks that require the user's physical hardware, displays, or
  external OS environments unavailable on the active host. Record unverified
  device/hardware items in [docs/roadmap.md](docs/roadmap.md) rather than
  blocking code progress on unreachable machines.

## Design rules

- **C ABI stability (`core/include/lychee/lychee.h`)**: keep public symbols and
  enums backwards-compatible. Grow option structs via `struct_size` and append-only
  fields. Update Swift, Android, Rust (`tool/rust_bindings.sh`), and Flutter
  bindings together whenever an API surface expands.
- **No FFmpeg outside Linux**: core links only OS frameworks and `dav1d`.
  FFmpeg backends live strictly under `core/src/backends/platform/ffmpeg/` for
  Linux; macOS/iOS use VideoToolbox/AVFoundation, Windows uses MediaFoundation/D3D11/WASAPI,
  and Android uses MediaCodec/AAudio. Never add an FFmpeg dependency on Apple,
  Windows, or Android.
- **Zero-copy native frames**: preserve GPU frame handles (`CVPixelBuffer`,
  `ID3D11Texture2D`, VAAPI dmabuf, `Surface`/HardwareBuffer) through the pipeline
  into renderers without mandatory CPU readback.
- **License hygiene**: keep runtime dependencies strictly MIT/BSD/Apache/Zlib/LGPL.
  Never link GPL builds into shippable binaries. Document origin/license when
  adapting non-trivial algorithms from permissive upstream projects (such as
  Chromium).
- **Platform minimum targets**: keep `macOS 11` / `iOS 16` minimum Apple
  deployment targets and avoid heavier full-featured subtitle layout engines.

## Concurrency

- **Threads**: demux/network reader thread, video decode thread, audio decode
  thread, OS audio render callback thread, subtitle decode thread, and caller/UI
  threads.
- **Lock ordering**: always acquire locks in the order `player -> renderer -> clock`
  or `audio renderer -> clock`. Never hold the player mutex while calling
  `AudioRenderer::UpdateSink` or dispatching external observer callbacks.
- **Invalidation & shutdown**: increment generation counters across seeks,
  opens, and track switches so stale packets/frames drop cleanly. Call
  `PacketQueue::Abort` before joining worker threads.
- **Seamless track switches**: use `ChangeTracks` with `PacketHistory` so
  audio/subtitle switches recover smoothly without re-seeking.
- **Audio stalls**: handle underruns safely via `PullForStalledDevice` without
  blocking the audio thread on slow demuxing/decoding.
- **Looping & gapless transitions**: coordinated through `LoopTimeline`,
  `NextItemLoader`, and `JoinedItem` (`Player::CrossLocked` / `Player::UnjoinLocked`).
- **Live streams**: handled via `LiveDemuxer` and `LiveTimeline`.
- **Flutter teardown order**: tear down in strict order
  `disposeTexture -> lychee_player_destroy -> NativeCallable.close()`.

## Verifying a change

Always verify at the lowest layer that catches the change, aiming for an ~5 min
local verification budget (`tool/changes.sh` maps modified files to required
check areas):

1. Core parsers/clocks/C ABI -> `ctest` (including `c_header_test.c` and
   `core/fuzz/regressions/`), `tool/format.sh`, `tool/tidy.sh`.
2. Playback pipeline / decoders / audio -> `lychee_cli --seconds N` (check the
   trailing `summary:` line) plus `tool/regression.sh` (`TSAN=1` / `ASAN=1`).
3. Swapchain / color / GPU upload -> `lychee_glfw` and `tool/frame_check.py`.
4. Native / Flutter bindings -> `swift test`, Gradle unit tests +
   `tool/android_check.sh`, `cargo test` + `cargo clippy -- -D warnings`,
   `dart analyze`, `flutter test`, and `integration_test` on target platforms.

CI (`.github/workflows/ci.yml`) covers build/unit/CLI checks across desktop and
mobile targets; see [docs/testing.md](docs/testing.md) for full per-area
commands, frame/audio verification scripts, and platform gotchas.

## Changelog

Record app-developer-facing changes in `flutter/CHANGELOG.md` under
`## Unreleased`. Skip changelog edits for purely internal refactors, test-only
changes, or documentation updates.

## Commits

- Format subject as `area: what it does`.
- Keep one logical change together across core and all affected bindings.
- End every commit message with a `Tested:` footer stating what checks ran and
  any platform/hardware scope left unverified.
- Never run `git push` unless the user explicitly asks.

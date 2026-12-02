# Native SDKs

lychee_player without Flutter: a Swift package for macOS and iOS, an
Android library, Rust crates, and the C ABI under all of them.

## Swift

`sdk/apple` is a Swift package (`LycheePlayer`, macOS 11 / iOS 16) for apps
without Flutter. Add it by URL; it takes the prebuilt core from the
GitHub release:

```swift
.package(url: "https://github.com/boyan01/lychee-player", from: "2.0.0")
```

In this repository, `sdk/apple` is the same package as a local one, built
against the FFmpeg-free `lychee.xcframework` in `flutter/darwin/Frameworks`
([development.md](development.md#apple-frameworks)), and `swift test` in
`sdk/apple` tests it. It carries no FFmpeg or LGPL code.

```swift
import LycheePlayer

let player = LycheePlayer()
player.onEvent = { event in print(event) }   // on the main queue
player.open("/path/to/video.mp4")
player.play()
let view = LycheePlayerView(frame: bounds)   // NSView / UIView
view.player = player
// player.state, position, duration, tracks, subtitle, stats, ...
```

`LycheePlayerView` pulls frames per vsync while it is in a window and shows
them aspect-fit and rotated, HDR in EDR (macOS 14, iOS 17 and later). To
draw frames yourself (Metal, a Flutter texture), use `LycheeFrameDriver`: it
calls back on the main queue when the next vsync shows a new frame, and
`copyFrame()` returns that `CVPixelBuffer`, in the decoder's format (YCbCr,
10-bit for HDR, with color attachments).

## Android

`sdk/android` builds one FFmpeg-free AAR (`io.github.boyan01.lychee:lychee`,
minSdk 26, pure MIT/BSD) with `armeabi-v7a`, `arm64-v8a` and `x86_64`:

- `liblychee.so` (the core) and Kotlin's `LycheePlayer`,
  `LycheeFrameDriver`, `LycheePlayerView` and `LycheeThumbnailer`.
  MP4, Matroska/WebM, MPEG-TS, HLS, DASH, FLV, AVI, MPEG-PS and
  standalone audio use the internal demuxers, and Android's MediaCodec
  supplies hardware and software audio/video decoders. The core is also
  a Prefab module (`lychee`, header `lychee/lychee.h`) for C ABI callers.

It is published on Maven Central. To try a local build instead, publish
it into `sdk/android/build/repo` and add that directory as a Maven
repository in the app's `settings.gradle.kts`:

```sh
sdk/android/gradlew -p sdk/android :lychee:publish
```

```kotlin
dependencyResolutionManagement {
    repositories {
        google()
        mavenCentral()
        maven { url = uri("/path/to/lychee_player/sdk/android/build/repo") }
    }
}
```

```kotlin
dependencies {
    implementation("io.github.boyan01.lychee:lychee:$lycheeVersion")
}
```

HTTPS and HTTP go through Java's `HttpURLConnection`, and AES-128 HLS
through `javax.crypto`, so the app's network security config applies: an
app that plays plain `http://` needs `android:usesCleartextTraffic` (or
a network security config that allows those hosts). Apps need Java to
load `liblychee` (`System.loadLibrary("lychee")`, which `LycheePlayer`
does) so `JNI_OnLoad` keeps the Java VM for HTTP and AES. The native
CLI run from `adb shell` has no Java VM and cannot open HTTP(S) URLs.

```kotlin
val player = LycheePlayer()
player.addListener { event -> Log.d("lychee", "$event") }   // main thread
player.open("https://example.com/video.mp4")
player.play()
val view = LycheePlayerView(context)   // a SurfaceView, aspect-fit
view.player = player
// player.state, positionMs, durationMs, tracks, subtitle, stats, ...
view.player = null
player.close()
```

MediaCodec renders the video upright into the `SurfaceView`
(`lychee_config.rotate_surface_frames`). To show frames in a Surface of
your own, use `LycheeFrameDriver`: it pulls frames per vsync and asks for a
new Surface when frames switch between MediaCodec and software decoding.

## Rust

The crates are not on crates.io yet; depend on them by git or path.

`rust/` is a Cargo workspace: `lychee-sys` holds the raw bindings
(generated from `lychee.h` by `tool/rust_bindings.sh` and checked in, so
no libclang is needed) and links `liblychee` as a shared library, and
`lychee` is the safe API over it. `lychee-sys` builds the core with CMake
(the tools from [development.md](development.md#building-the-core)).
macOS, iOS, Android and Windows build without FFmpeg; on Linux, FFmpeg
comes from `pkg-config`, or from an LGPL build with
`LYCHEE_FFMPEG_ROOT=third_party/ffmpeg/linux-x86_64` (or `linux-arm64`).
`LYCHEE_LIB_DIR` links a prebuilt `liblychee` instead. Dependents find the
library's directory in `DEP_LYCHEE_LIB_DIR`, to ship it next to their
binary. On macOS `liblychee` has an `@rpath` install name: copy
`liblychee.dylib` next to the binary and link it with
`-C link-arg=-Wl,-rpath,@executable_path` (`@executable_path/../Frameworks`
in an app bundle). On Windows build in a Visual Studio x64 developer
prompt (no FFmpeg is used); `LYCHEE_LIB_DIR` there needs `lychee.lib`
beside `lychee.dll`. Windows finds DLLs next to the binary or on `PATH`:
put a `LYCHEE_LIB_DIR` outside `target/` on `PATH` for `cargo test`, and
ship `lychee.dll` next to the binary. On Linux `LYCHEE_LIB_DIR` takes the
core's own CMake build (`-DBUILD_SHARED_LIBS=ON`, `build/core/liblychee.so`),
which finds FFmpeg through its runpath; the loader finds `liblychee.so`
itself only inside `target/`, so set `LD_LIBRARY_PATH` to a
`LYCHEE_LIB_DIR` elsewhere for `cargo test` (and ship `liblychee.so` plus
FFmpeg's `lib*.so.*` when distributing). The test reads the media from
`MEDIA_DIR` if set.

For iOS, point `LYCHEE_LIB_DIR` at a slice of `lychee.xcframework` from
`tool/build_apple.sh` or a release, and build for `aarch64-apple-ios` or
`aarch64-apple-ios-sim`; `lychee-sys` links the slice's `lychee.framework`.
An app embeds `lychee.framework` under `Frameworks/`. The tests run on a
booted simulator without an app:

```sh
F=$PWD/flutter/darwin/Frameworks S=ios-arm64_x86_64-simulator
LYCHEE_LIB_DIR=$F/lychee.xcframework/$S \
  RUSTFLAGS="-C link-arg=-Wl,-rpath,$F/lychee.xcframework/$S" \
  cargo build --manifest-path rust/Cargo.toml --target aarch64-apple-ios-sim --tests
xcrun simctl spawn booted rust/target/aarch64-apple-ios-sim/debug/deps/play-HASH
```

For Android, link the AAR's libraries (`jni/ABI` in
`sdk/android/build/repo/.../lychee-VERSION.aar`) with the NDK's clang as
the linker; an app loads `liblychee.so` with them (`System.loadLibrary`,
which also gives the core the Java VM its HTTP client needs; a standalone
program run from `adb shell` has no Java VM and plays local files only):

```sh
rustup target add x86_64-linux-android
CARGO_TARGET_X86_64_LINUX_ANDROID_LINKER=$NDK/toolchains/llvm/prebuilt/darwin-x86_64/bin/x86_64-linux-android26-clang \
  LYCHEE_LIB_DIR=/tmp/aar/jni/x86_64 cargo test --target x86_64-linux-android --no-run
```

The tests read their media from `MEDIA_DIR` (default
`/tmp/lychee-media`): push the test binary, the libraries and the media
to `/data/local/tmp`, and run it there with `LD_LIBRARY_PATH` set.

```rust
let player = lychee::Player::new(&lychee::Config::default())?;  // CPU BGRA frames
player.on_event(move |event| { let _ = sender.send(event); });  // control thread
player.open("/path/to/video.mp4")?;
player.play();
// once per vsync:
let display_time = lychee::now_us() + vsync_interval_us;
if player.has_new_frame(display_time) {
    if let Some(frame) = player.acquire_frame(display_time) {
        let (pixels, stride) = frame.data().unwrap();  // released on drop
    }
}
```

`Player` is `Send + Sync`; a `Frame` is `Send` and may outlive the player.
The `play` example displays CPU frames on macOS, Windows and Linux
(X11). Resize the window to fit the video. Space pauses or resumes, left and
right seek by five seconds, up and down change volume by 10%, M toggles mute,
and Escape closes the window. Right-click at a horizontal position in the
window to seek to that percentage of the media. Seeking requires seekable
input; percentage seeking also requires a known duration. It uses
nearest-neighbor scaling rather than a GPU renderer. `--seconds N` closes it
after N seconds for unattended runs:

```sh
cd rust && cargo run --example play -- /tmp/lychee-media/h264_aac.mp4
```

Pass a second argument to save a frame at two seconds as PPM:

```sh
cd rust && cargo run --example play -- /tmp/lychee-media/h264_aac.mp4 /tmp/frame.ppm
```

For unattended checks, repeat `--key SEC:NAME` before the URL. Names are
`UP`, `DOWN`, `LEFT`, `RIGHT`, `SPACE`, `M`, and `CLICK=PERCENT` (right-click
at a percentage of the window width). Times are seconds after opening.

## C ABI

`core/include/lychee/lychee.h` is the only public header, and every
binding above is a thin layer over it.

Video frames leave the library as native handles (`CVPixelBufferRef` on Apple
platforms) or as CPU RGBA rows elsewhere. The caller pulls them per vsync with
`lychee_player_has_new_frame()` / `lychee_player_acquire_frame()`, and the
library picks the frame that should be on screen at that time.

Besides files and URLs, the library plays a live input
(`lychee_player_open_live()`): the caller declares H.264/HEVC and AAC/ALAC
tracks and pushes the packets a sender (e.g. screen mirroring) sends,
with the sender's timestamps; the library presents them a fixed latency
after they arrive and adapts to jitter and the audio device's latency.

Native Windows callers can accept `LYCHEE_FRAME_D3D11_TEXTURE_HDR` to
keep HDR in a shared `DXGI_FORMAT_R10G10B10A2_UNORM` texture. It carries
full-range BT.2020 RGB with the PQ transfer function (ST 2084, 1.0 =
10000 nits); HLG is converted for a 1000-nit reference display. Present
it using `DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020`. Also accept the
existing `LYCHEE_FRAME_D3D11_TEXTURE` for SDR and a CPU frame type for
decoder fallback. Consumers that accept only the old BGRA type continue
to get HDR tone-mapped to SDR.

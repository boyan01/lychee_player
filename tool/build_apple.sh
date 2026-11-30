#!/usr/bin/env bash
# Builds the core as a single FFmpeg-free lychee.xcframework: one dynamic
# framework per slice, carrying only lychee/lychee.h (MP4, Matroska/WebM,
# MPEG-TS and HLS through the core's own demuxers, VideoToolbox and
# AudioToolbox; ASS as plain text; no LGPL code).
#
#   tool/build_apple.sh
#
# Builds macOS (arm64 + x86_64), iOS (arm64) and the iOS simulator
# (arm64 + x86_64).
#
# Output: flutter/darwin/Frameworks/lychee.xcframework.
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
. "$root/tool/apple_framework.sh"
frameworks="$root/flutter/darwin/Frameworks"
work="$root/build-apple"
version="$(sed -nE 's/^version: ([0-9]+\.[0-9]+\.[0-9]+).*/\1/p' "$root/flutter/pubspec.yaml")"

rm -rf "$work"
mkdir -p "$work"
# So Swift (sdk/apple) can import lychee.
cat >"$work/module.modulemap" <<EOF
framework module lychee {
  umbrella header "lychee.h"
  export *
}
EOF
args=()
for slice in macos ios ios-simulator; do
  case "$slice" in
    macos)
      cmake_args=(-DCMAKE_OSX_ARCHITECTURES="arm64;x86_64" -DCMAKE_OSX_DEPLOYMENT_TARGET=$apple_min_macos) ;;
    ios)
      cmake_args=(-DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT=iphoneos
        -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=$apple_min_ios) ;;
    ios-simulator)
      cmake_args=(-DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT=iphonesimulator
        -DCMAKE_OSX_ARCHITECTURES="arm64;x86_64" -DCMAKE_OSX_DEPLOYMENT_TARGET=$apple_min_ios) ;;
  esac
  build="$work/$slice/build"
  cmake -S "$root" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_SHARED_LIBS=ON -DLYCHEE_BUILD_EXAMPLES=OFF -DLYCHEE_BUILD_TESTS=OFF \
    -DLYCHEE_WITH_FFMPEG=OFF -DCMAKE_SKIP_BUILD_RPATH=ON \
    "${cmake_args[@]}" >"$work/$slice.log"
  cmake --build "$build" >>"$work/$slice.log" || { tail -30 "$work/$slice.log"; exit 1; }

  binary="$work/$slice/lychee"
  cp "$build/core/liblychee.dylib" "$binary"
  install_name_tool -id @rpath/lychee.framework/lychee "$binary" 2>/dev/null
  mkdir -p "$work/$slice/headers"
  cp "$root/core/include/lychee/lychee.h" "$work/$slice/headers/"
  make_framework "$slice" "$work/$slice/lychee.framework" "$binary" \
    "$work/$slice/headers" tech.soit.lychee "$version" "$work/module.modulemap"
  # The notices go wherever the core goes: into every app that embeds it.
  resources="$work/$slice/lychee.framework"
  [ "$slice" != macos ] || resources+=/Versions/A/Resources
  cp "$root/THIRD_PARTY_NOTICES" "$resources/"
  codesign --force --sign - "$work/$slice/lychee.framework" 2>/dev/null
  args+=(-framework "$work/$slice/lychee.framework")
done

rm -rf "$frameworks/lychee.xcframework"
# Built here: the pod no longer replaces Frameworks/ with a release.
rm -f "$frameworks/.prebuilt"
mkdir -p "$frameworks"
xcodebuild -create-xcframework "${args[@]}" -output "$frameworks/lychee.xcframework" >/dev/null
echo "wrote ${frameworks#$root/}/lychee.xcframework"

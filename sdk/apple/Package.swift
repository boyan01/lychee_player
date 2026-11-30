// swift-tools-version:6.1
//
// LycheePlayer for macOS and iOS: a Swift player over the C ABI
// (lychee/lychee.h), a display-link frame driver and a view.
//
// The core comes prebuilt as the xcframework the Flutter plugin vendors
// from flutter/darwin/Frameworks: lychee.xcframework (tool/build_apple.sh),
// using MP4, Matroska and WebM, MPEG-TS and HLS through the core's own
// demuxers, VideoToolbox and AudioToolbox, and nothing under the LGPL.
// Both text and ASS subtitles render as plain text.

import PackageDescription

let package = Package(
  name: "LycheePlayer",
  // The same as in tool/apple_framework.sh.
  platforms: [.macOS(.v11), .iOS(.v16)],
  products: [
    .library(name: "LycheePlayer", targets: ["LycheePlayer"]),
  ],
  targets: [
    .target(
      name: "LycheePlayer",
      dependencies: [.target(name: "lychee")]
    ),
    .testTarget(name: "LycheePlayerTests", dependencies: ["LycheePlayer"]),
    .binaryTarget(name: "lychee", path: "../../flutter/darwin/Frameworks/lychee.xcframework"),
  ],
  swiftLanguageModes: [.v5]
)

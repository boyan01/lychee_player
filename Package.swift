// swift-tools-version:6.1
//
// LycheePlayer (sdk/apple) for apps that add this repository by URL:
//
//   .package(url: "https://github.com/boyan01/lychee_player", from: "2.0.0")
//
// The same package as sdk/apple/Package.swift, which builds against the
// xcframework in flutter/darwin/Frameworks; this one takes it from the
// release below. tool/release.sh writes `release` when it tags a version;
// until the first release, the local framework.

import PackageDescription

let release = (
  url: "https://github.com/boyan01/lychee_player/releases/download/v1.0.5",
  checksums: [
    // v1.0.5 shipped the FFmpeg-free core as lychee_noffmpeg.xcframework.zip;
    // newer releases ship only lychee.xcframework.zip.
    "lychee_noffmpeg": "70dc4196e03239713188e8194597f1e6be86efdd1f9dcfb9592c04ab59ad6e8d",
  ]
)

let framework = !release.url.isEmpty && release.checksums["lychee_noffmpeg"] != nil
  ? "lychee_noffmpeg"
  : "lychee"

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
      dependencies: [.target(name: framework)],
      path: "sdk/apple/Sources/LycheePlayer"
    ),
    release.url.isEmpty
      ? .binaryTarget(name: "lychee", path: "flutter/darwin/Frameworks/lychee.xcframework")
      : .binaryTarget(
        name: framework,
        url: "\(release.url)/\(framework).xcframework.zip",
        checksum: release.checksums[framework]!),
  ],
  swiftLanguageModes: [.v5]
)

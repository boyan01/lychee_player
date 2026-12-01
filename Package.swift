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
  url: "",
  checksum: ""
)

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
      dependencies: [.target(name: "lychee")],
      path: "sdk/apple/Sources/LycheePlayer"
    ),
    release.url.isEmpty
      ? .binaryTarget(name: "lychee", path: "flutter/darwin/Frameworks/lychee.xcframework")
      : .binaryTarget(
        name: "lychee",
        url: "\(release.url)/lychee.xcframework.zip",
        checksum: release.checksum),
  ],
  swiftLanguageModes: [.v5]
)

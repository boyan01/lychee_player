// swift-tools-version:6.1
//
// The plugin for Flutter's Swift Package Manager integration
// (`flutter config --enable-swift-package-manager`); lychee_player.podspec
// builds the same sources with CocoaPods.
//
// The core comes as the xcframework the pod vendors, in one of three ways:
//
// - A checkout with lychee.xcframework built in flutter/darwin/Frameworks
//   (no `.prebuilt` stamp, the pod's mark of a download): sdk/apple, by its
//   absolute path, brings it, and the plugin's texture uses its
//   LycheeFrameDriver. Flutter links this package through a symlink in the
//   app, and SwiftPM resolves relative paths against the symlink and
//   refuses targets and binaries outside the package, hence the absolute
//   path from the symlink's target.
// - The pub package: tool/release.sh copies sdk/apple's sources into
//   Sources/LycheePlayer while pub packs, and the framework is the
//   release's that ../../prebuilt.json pins, or the same unzipped into
//   Frameworks/ here (tool/release.sh check: SwiftPM downloads only over
//   https, so not from its local server). Not a dependency on the root
//   Package.swift by URL: that clones the whole repository, and resolves
//   only once the release exists.
// - A checkout without local builds: the pinned framework, which may be
//   older than sdk/apple's sources, so the texture keeps its own copy of
//   the driver, as with CocoaPods.
//
// LYCHEE_PREBUILT_URL replaces the release URL with a mirror's, as for the
// pod, if it is https and the environment reaches the manifest (`flutter
// build` and xcodebuild from a shell; not Xcode started from the Dock).

import Foundation
import PackageDescription

let here = URL(fileURLWithPath: #filePath).deletingLastPathComponent().resolvingSymlinksInPath()
func exists(_ path: String) -> Bool {
  FileManager.default.fileExists(atPath: here.appendingPathComponent(path).path)
}

let sdk = here.appendingPathComponent("../../../sdk/apple").standardized.path
let localBuild = FileManager.default.fileExists(atPath: "\(sdk)/Package.swift")
  && !exists("../Frameworks/.prebuilt")
  && exists("../Frameworks/lychee.xcframework")
let bundledSDK = exists("Sources/LycheePlayer")

// The release's xcframework, as ../../prebuilt.json pins it: unzipped in
// Frameworks/ if present, else downloaded.
// v1.0.5 shipped the FFmpeg-free core as lychee_noffmpeg.xcframework.zip
// (containing lychee_noffmpeg.xcframework); newer releases ship only
// lychee.xcframework.zip.
func pinnedFramework() -> Target {
  struct Manifest: Decodable {
    let url: String
    let tag: String
    let files: [String: String]
  }
  let data = try! Data(contentsOf: here.appendingPathComponent("../../prebuilt.json"))
  let manifest = try! JSONDecoder().decode(Manifest.self, from: data)
  let mirror = ProcessInfo.processInfo.environment["LYCHEE_PREBUILT_URL"] ?? ""
  let url = mirror.isEmpty ? manifest.url : mirror
  let artifact = manifest.files["lychee_noffmpeg.xcframework.zip"] != nil ? "lychee_noffmpeg" : "lychee"
  let xcframework = "\(artifact).xcframework"
  let zip = "\(xcframework).zip"
  guard let checksum = manifest.files[zip] else {
    preconditionFailure("The pinned release has no \(zip)")
  }
  if exists("Frameworks/\(xcframework)") {
    return .binaryTarget(name: artifact, path: "Frameworks/\(xcframework)")
  }
  return .binaryTarget(
    name: artifact,
    url: "\(url)/\(manifest.tag)/\(zip)",
    checksum: checksum)
}

var dependencies: [Package.Dependency] = [
  .package(name: "FlutterFramework", path: "../FlutterFramework"),
]
var pluginDependencies: [Target.Dependency] = [
  .product(name: "FlutterFramework", package: "FlutterFramework"),
]
var targets: [Target] = []
var cSettings: [CSetting] = []

if localBuild {
  dependencies.append(.package(path: sdk))
  pluginDependencies.append(.product(name: "LycheePlayer", package: "apple"))
  cSettings.append(.define("LYCHEE_SDK_DRIVER", to: "1"))
} else {
  let binary = pinnedFramework()
  targets.append(binary)
  if bundledSDK {
    targets.append(.target(
      name: "LycheePlayer",
      dependencies: [.target(name: binary.name)],
      path: "Sources/LycheePlayer"))
    pluginDependencies.append(.target(name: "LycheePlayer"))
    cSettings.append(.define("LYCHEE_SDK_DRIVER", to: "1"))
  } else {
    pluginDependencies.append(.target(name: binary.name))
  }
}

let package = Package(
  name: "lychee_player",
  // The same as in tool/apple_framework.sh.
  platforms: [.macOS("11.0"), .iOS("16.0")],
  products: [
    .library(name: "lychee-player", targets: ["lychee_player"]),
  ],
  dependencies: dependencies,
  targets: targets + [
    .target(
      name: "lychee_player",
      dependencies: pluginDependencies,
      cSettings: cSettings,
      linkerSettings: [
        .linkedFramework("CoreVideo"),
        .linkedFramework("QuartzCore"),
        .linkedFramework("AVFAudio", .when(platforms: [.iOS])),
      ]
    ),
  ],
  swiftLanguageModes: [.v5]
)

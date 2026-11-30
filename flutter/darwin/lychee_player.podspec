# One pod for iOS and macOS (sharedDarwinSource in pubspec.yaml).
#
# The core comes prebuilt as lychee.xcframework in Frameworks/
# (tool/build_apple.sh). The plugin uses only the C ABI in lychee/lychee.h;
# a pod cannot depend on the Swift package in sdk/apple, so it keeps its
# own copy of its frame driver (lychee_player/Package.swift uses the SDK's).
#
# A framework built locally wins when it is there. Otherwise it comes from
# the release that ../prebuilt.json pins (tool/release.sh), downloaded once
# into ~/.cache/lychee_player and checked against its SHA-256;
# LYCHEE_PREBUILT_URL replaces the release URL with a mirror's.

require 'digest'
require 'fileutils'
require 'json'

root = File.join(__dir__, 'Frameworks')
local = !File.exist?(File.join(root, '.prebuilt')) &&
        Dir.exist?(File.join(root, 'lychee.xcframework'))

if local
  framework_dir = root
else
  manifest = JSON.parse(File.read(File.join(__dir__, '..', 'prebuilt.json')))
  tag = manifest.fetch('tag')
  files = manifest.fetch('files')
  # v1.0.5 shipped the FFmpeg-free core as lychee_noffmpeg.xcframework.zip;
  # newer releases ship only lychee.xcframework.zip.
  zip_name = files.key?('lychee_noffmpeg.xcframework.zip') ? 'lychee_noffmpeg.xcframework.zip' : 'lychee.xcframework.zip'
  sha = files.fetch(zip_name)
  identity = Digest::SHA256.hexdigest("#{zip_name}\n#{sha}")[0, 16]
  # Apps share pub's package directory. Different versions coexist;
  # selecting one must never delete frameworks another app is building with.
  framework_dir = File.join(root, 'prebuilt', "#{tag}-#{identity}")
  url = ENV['LYCHEE_PREBUILT_URL'].to_s.empty? ? manifest.fetch('url') : ENV['LYCHEE_PREBUILT_URL']
  cache_home = ENV['XDG_CACHE_HOME'].to_s.empty? ? File.join(Dir.home, '.cache') : ENV['XDG_CACHE_HOME']
  cache = File.join(cache_home, 'lychee_player', tag)
  FileUtils.mkdir_p(cache)
  File.open(File.join(cache, "#{identity}.lock"), 'w') do |lock|
    lock.flock(File::LOCK_EX)
    unless File.exist?(File.join(framework_dir, '.complete'))
      FileUtils.mkdir_p(framework_dir)
      zip = File.join(cache, "#{sha}-#{zip_name}")
      unless File.exist?(zip) && Digest::SHA256.file(zip).hexdigest == sha
        from = "#{url}/#{tag}/#{zip_name}"
        Pod::UI.puts "lychee_player: downloading #{from}"
        system('curl', '-fsSL', '--retry', '3', '-o', "#{zip}.part", from) or
          raise "lychee_player: cannot download #{from}; LYCHEE_PREBUILT_URL can name a mirror"
        raise "lychee_player: SHA-256 mismatch for #{zip_name}" unless Digest::SHA256.file("#{zip}.part").hexdigest == sha
        File.rename("#{zip}.part", zip)
      end
      system('unzip', '-oq', zip, '-d', framework_dir) or raise "lychee_player: cannot unzip #{zip_name}"
      noffmpeg = File.join(framework_dir, 'lychee_noffmpeg.xcframework')
      target = File.join(framework_dir, 'lychee.xcframework')
      if Dir.exist?(noffmpeg)
        FileUtils.rm_rf(target) if Dir.exist?(target)
        File.rename(noffmpeg, target)
      end
      File.write(File.join(framework_dir, '.complete'), '')
    end
  end
end
framework_path = framework_dir.delete_prefix("#{__dir__}/")

Pod::Spec.new do |s|
  s.name             = 'lychee_player'
  s.version          = '1.0.0'
  s.summary          = 'A cross-platform media player for Flutter.'
  s.homepage         = 'https://github.com/boyan01/lychee_player'
  s.license          = { :file => '../LICENSE' }
  s.author           = { 'boyan01' => 'https://github.com/boyan01' }
  s.source           = { :path => '.' }
  # The layout Flutter's Swift Package Manager integration wants
  # (lychee_player/Package.swift builds the same sources).
  s.source_files     = 'lychee_player/Sources/lychee_player/**/*.{h,m}'
  s.public_header_files = 'lychee_player/Sources/lychee_player/include/**/*.h'
  s.ios.dependency 'Flutter'
  s.osx.dependency 'FlutterMacOS'
  # The same as in tool/apple_framework.sh.
  s.ios.deployment_target = '16.0'
  s.osx.deployment_target = '11.0'
  s.frameworks = 'CoreVideo', 'QuartzCore'
  s.ios.frameworks = 'AVFAudio'

  s.vendored_frameworks = ["#{framework_path}/lychee.xcframework"]

  # CocoaPods copies the xcframework slices too late for this pod's own
  # compile and link, so point at the slices directly.
  slice_paths = lambda do |slice|
    "$(inherited) \"${PODS_TARGET_SRCROOT}/#{framework_path}/lychee.xcframework/#{slice}\""
  end
  common = {
    'DEFINES_MODULE' => 'YES',
    'OTHER_LDFLAGS' => '$(inherited) -framework lychee',
  }
  s.ios.pod_target_xcconfig = common.merge(
    'FRAMEWORK_SEARCH_PATHS[sdk=iphonesimulator*]' => slice_paths.call('ios-arm64_x86_64-simulator'),
    'FRAMEWORK_SEARCH_PATHS[sdk=iphoneos*]' => slice_paths.call('ios-arm64'),
  )
  s.osx.pod_target_xcconfig = common.merge(
    'FRAMEWORK_SEARCH_PATHS' => slice_paths.call('macos-arm64_x86_64'),
  )
end

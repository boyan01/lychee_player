#!/bin/bash
# Called by the app's final Flutter embed build phase, before app signing.
# Embeds lychee.framework for the active Apple platform and architectures.
set -euo pipefail

die() { echo "error: lychee_player: $*" >&2; exit 1; }
value() { /usr/bin/plutil -extract "$1" raw -o - "$2"; }

case "${PLATFORM_NAME:?}" in
  macosx) platform=macos; variant= ;;
  iphoneos) platform=ios; variant= ;;
  iphonesimulator) platform=ios; variant=simulator ;;
  *) die "unsupported Apple platform: $PLATFORM_NAME" ;;
esac
case "${FRAMEWORKS_FOLDER_PATH:?}" in
  "${WRAPPER_NAME:?}"/*) ;;
  *) die "framework output must be inside this app bundle" ;;
esac
root="$(cd "$(dirname "$0")/.." && pwd)"
manifest="$root/prebuilt.json"

frameworks="$root/darwin/Frameworks"
if [ ! -f "$frameworks/.prebuilt" ] && [ -d "$frameworks/lychee.xcframework" ]; then
  xcframework="$frameworks/lychee.xcframework"
else
  tag="$(value tag "$manifest")"
  base_url="${LYCHEE_PREBUILT_URL:-$(value url "$manifest")}"
  frameworks="${DERIVED_FILE_DIR:?}/lychee_player/$tag"
  mkdir -p "$frameworks"
  # v1.0.5 shipped the FFmpeg-free core as lychee_noffmpeg.xcframework.zip;
  # newer releases ship only lychee.xcframework.zip.
  if sha="$(value 'files.lychee_noffmpeg\.xcframework\.zip' "$manifest" 2>/dev/null)"; then
    artifact=lychee_noffmpeg
  else
    artifact=lychee
    sha="$(value 'files.lychee\.xcframework\.zip' "$manifest")"
  fi
  archive="$frameworks/$sha.zip"
  if [ ! -f "$archive" ] || [ "$(/usr/bin/shasum -a 256 "$archive" | /usr/bin/cut -d' ' -f1)" != "$sha" ]; then
    /usr/bin/curl -fsSL --retry 3 --connect-timeout 15 \
      -o "$archive.part" "$base_url/$tag/$artifact.xcframework.zip"
    [ "$(/usr/bin/shasum -a 256 "$archive.part" | /usr/bin/cut -d' ' -f1)" = "$sha" ] || die "checksum mismatch for $artifact"
    /bin/mv "$archive.part" "$archive"
  fi
  # Archives are immutable and app/target-local, never the shared pub cache.
  if [ ! -f "$frameworks/$sha.complete" ]; then
    /usr/bin/unzip -oq "$archive" -d "$frameworks"
    /usr/bin/touch "$frameworks/$sha.complete"
  fi
  xcframework="$frameworks/$artifact.xcframework"
fi

output="${TARGET_BUILD_DIR:?}/$FRAMEWORKS_FOLDER_PATH"
mkdir -p "$output"
info="$xcframework/Info.plist"
index=0
source=
library=
while id="$(value "AvailableLibraries.$index.LibraryIdentifier" "$info" 2>/dev/null)"; do
  slice_platform="$(value "AvailableLibraries.$index.SupportedPlatform" "$info")"
  slice_variant="$(value "AvailableLibraries.$index.SupportedPlatformVariant" "$info" 2>/dev/null || true)"
  if [ "$slice_platform" = "$platform" ] && [ "$slice_variant" = "$variant" ]; then
    architectures="$(/usr/bin/plutil -extract "AvailableLibraries.$index.SupportedArchitectures" json -o - "$info")"
    supported=1
    for arch in ${ARCHS:?}; do
      /usr/bin/grep -Fq "\"$arch\"" <<<"$architectures" || supported=0
    done
    if [ "$supported" = 1 ]; then
      library="$(value "AvailableLibraries.$index.LibraryPath" "$info")"
      source="$xcframework/$id/$library"
      break
    fi
  fi
  index=$((index + 1))
done
[ -n "$source" ] || die "no $PLATFORM_NAME slice for lychee ($ARCHS)"
[ "$library" = lychee.framework ] || die "unexpected framework name: $library"

api_version() { /usr/bin/awk '/^#define LYCHEE_API_VERSION / {print $3}' "$1"; }
compiled_api="$(api_version "${BUILT_PRODUCTS_DIR:?}/lychee.framework/Headers/lychee.h")"
[ -n "$compiled_api" ] && [ "$(api_version "$source/Headers/lychee.h")" = "$compiled_api" ] ||
  die "selected core does not match the SwiftPM API version; build matching local frameworks"

destination="$output/$library"
# Only replace this SDK's known framework inside the validated app path.
/bin/rm -rf "$destination"
/usr/bin/ditto "$source" "$destination"
binary="$destination/${library%.framework}"
[ ! -d "$destination/Versions/A" ] || binary="$destination/Versions/A/${library%.framework}"
for arch in $(/usr/bin/xcrun lipo -archs "$binary"); do
  case " $ARCHS " in
    *" $arch "*) ;;
    *) /usr/bin/xcrun lipo "$binary" -remove "$arch" -output "$binary" ;;
  esac
done
identity="${EXPANDED_CODE_SIGN_IDENTITY:--}"
[ "${CODE_SIGNING_ALLOWED:-YES}" != NO ] || identity=-
/usr/bin/codesign --force --sign "$identity" --preserve-metadata=identifier,entitlements "$destination"
# Xcode's debugger searches BUILT_PRODUCTS_DIR before the app bundle.
# Keep that app-owned copy in sync without touching the shared SwiftPM
# artifact cache. Preserve the core's headers to keep its PCM valid.
products="$(cd "${BUILT_PRODUCTS_DIR:?}" && pwd -P)"
product="$products/$library"
product_binary="$product/${library%.framework}"
[ ! -d "$product/Versions/A" ] || product_binary="$product/Versions/A/${library%.framework}"
parent="$(cd "$(dirname "$product_binary")" 2>/dev/null && pwd -P || true)"
case "$parent" in
  "$product"|"$product"/*)
    /bin/rm -f "$product_binary"
    /usr/bin/ditto "$binary" "$product_binary"
    /usr/bin/codesign --force --sign "$identity" --preserve-metadata=identifier,entitlements "$product"
    ;;
  *)
    /bin/rm -rf "$product"
    /usr/bin/ditto "$destination" "$product"
    ;;
esac

# Declare this app resource as a build-phase output so Xcode invalidates the
# outer app signature when this phase replaces an embedded binary.
printf 'SwiftPM\n' >"${TARGET_BUILD_DIR:?}/${UNLOCALIZED_RESOURCES_FOLDER_PATH:?}/lychee_player_backend"
echo "lychee_player: embedded lychee.framework for $PLATFORM_NAME ($ARCHS)"

#!/usr/bin/env bash
# Builds an LGPL-only FFmpeg as shared libraries for Linux.
#
#   tool/build_ffmpeg.sh PLATFORM FFMPEG_SOURCE_DIR
#
# PLATFORM: linux-x86_64, linux-arm64 (each built on that architecture).
# Output: third_party/ffmpeg/PLATFORM/{include,lib}.
#
# DAV1D_SOURCE_DIR (a dav1d release; BSD-2, built with meson and ninja),
# in the environment, adds dav1d, linked statically into libavcodec: it
# decodes AV1 in software where hardware VAAPI is absent or disabled.
# Releases have it (tool/release.sh); without it, AV1 decodes only in
# hardware.
#
# License: no --enable-gpl, no --enable-nonfree, and nothing that would need
# them (x264, x265, fdk-aac, ...). configure's own license summary is
# checked below.
set -euo pipefail

platform="$1"
src="$(cd "$2" && pwd)"
root="$(cd "$(dirname "$0")/.." && pwd)"
out="$root/third_party/ffmpeg/$platform"
work="$root/build-ffmpeg/$platform"
jobs="${JOBS:-$(nproc 2>/dev/null || sysctl -n hw.ncpu)}"
license="LGPL version 2.1 or later"

# Demux, decode and resample only what core/src/backends/platform/ffmpeg plays: the
# containers, codecs and protocols below, nothing else. To play a new
# format, add it here and a file for it to tool/regression.sh, and check it
# with FFMPEG_ROOT=third_party/ffmpeg/linux-x86_64 tool/regression.sh.
common=(
  --prefix="$out"
  --enable-shared --disable-static --enable-pic
  --disable-programs --disable-doc --disable-debug
  --disable-avdevice --disable-avfilter
  --disable-everything
  --enable-demuxer=mov,matroska,mpegts,hls,flv,ogg,mp3,aac,ac3,eac3,flac,wav,srt,webvtt,ass
  --enable-protocol=file,data,http,https,httpproxy,tcp,tls,crypto
  # Hardware decoders come first; these are the fallback.
  # MPEG-2 and MPEG-4 Part 2 come from the native AVI and MPEG-PS readers.
  --enable-decoder=h264,hevc,vp8,vp9,av1,mpeg2video,mpeg4
  --enable-decoder=aac,aac_latm,mp3float,mp2float,opus,vorbis,flac,alac,ac3,eac3,'pcm_*'
  --enable-decoder=subrip,srt,webvtt,movtext,ass,ssa,text,pgssub,dvbsub,dvdsub
  --enable-parser=h264,hevc,vp8,vp9,av1,aac,aac_latm,mpegaudio,opus,vorbis,flac,ac3
  --enable-bsf=h264_mp4toannexb,hevc_mp4toannexb
  --enable-cross-compile
)

case "$platform" in
  linux-x86_64 | linux-arm64)
    # Built natively on the oldest distribution it should run on (Ubuntu
    # 22.04; GitHub's ubuntu-22.04 and ubuntu-22.04-arm runners):
    # the libraries need its glibc or newer. Nothing is autodetected, so a
    # machine with more -dev packages (a CI runner) builds the same thing.
    # GnuTLS for https: LGPL 2.1, so the build stays LGPL 2.1 (OpenSSL 3
    # is Apache-2.0, which would make it LGPL 3). Links the system's
    # libva, libva-drm and libdrm (VAAPI on a DRM render node, no X11),
    # GnuTLS and zlib dynamically, whose sonames have not changed since
    # Ubuntu 20.04 and Debian 11: apps depend on those packages (Debian
    # and Ubuntu: libva2, libva-drm2, libdrm2, libgnutls30, zlib1g).
    # Needs pkg-config, libva-dev, libdrm-dev, libgnutls28-dev, zlib1g-dev
    # and, on x86_64, nasm.
    arch=x86_64
    if [ "$platform" = linux-arm64 ]; then
      arch=aarch64
    else
      command -v nasm >/dev/null || { echo "nasm not found" >&2; exit 1; }
    fi
    [ "$(uname -m)" = "$arch" ] || { echo "$platform builds on $arch only" >&2; exit 1; }
    dav1d_cc="${CC:-cc}"
    dav1d_ar="${AR:-ar}"
    dav1d_cpu=$arch
    flags=(
      --target-os=linux --arch="$arch"
      --disable-autodetect
      --enable-pthreads --enable-zlib --enable-gnutls
      --enable-vaapi --enable-libdrm
      --enable-hwaccel=h264_vaapi,hevc_vaapi,vp8_vaapi,vp9_vaapi,av1_vaapi
    )
    ;;
  *)
    echo "unknown platform $platform" >&2
    exit 1
    ;;
esac

rm -rf "$work" "$out"
mkdir -p "$work"
cd "$work"
# FFmpeg 9.0.2's libavformat/hls.c loses a subtitle playlist's unused
# 32 KB read buffer and overwrites the AVIO probe/previous segment buffer.
# Compile a patched out-of-tree copy; never change the caller's source
# tree.
mkdir -p libavformat
cp "$src/libavformat/hls.c" libavformat/hls.c
patch -f -s -p1 <"$root/tool/patches/ffmpeg-hls-subtitle-buffers.patch"
flags+=(--extra-cflags="-iquote$src/libavformat")
if [ -z "${DAV1D_SOURCE_DIR:-}" ]; then
  echo "no DAV1D_SOURCE_DIR: AV1 only in hardware" >&2
else
  dav1d_src="$(cd "$DAV1D_SOURCE_DIR" && pwd)"
  dav1d="$work/dav1d"
  cat >dav1d-cross.txt <<CROSS
[binaries]
c = '$dav1d_cc'
ar = '$dav1d_ar'

[built-in options]
c_args = []
c_link_args = []

[host_machine]
system = 'linux'
cpu_family = '$dav1d_cpu'
cpu = '$dav1d_cpu'
endian = 'little'
CROSS
  meson setup "$work/dav1d-build" "$dav1d_src" --cross-file=dav1d-cross.txt \
    --prefix="$dav1d" --libdir=lib --buildtype=release --default-library=static \
    -Denable_tools=false -Denable_tests=false -Denable_asm=true \
    >dav1d.log 2>&1 &&
    ninja -C "$work/dav1d-build" install >>dav1d.log 2>&1 ||
    { tail -20 dav1d.log; exit 1; }
  # Native builds still need the system's GnuTLS, libva and libdrm.
  export PKG_CONFIG_PATH="$dav1d/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
  # dav1d is static already. --static here would also ask pkg-config
  # for GnuTLS's private dependencies, though GnuTLS stays shared.
  flags+=(--pkg-config=pkg-config
    --enable-libdav1d --enable-decoder=libdav1d)
fi
"$src/configure" "${common[@]}" "${flags[@]}" >configure.log 2>&1 || {
  tail -20 configure.log
  exit 1
}
grep -E '^License: ' configure.log
grep -qE "^License: $license" configure.log || {
  echo "not an $license build" >&2
  exit 1
}
make -j"$jobs" >make.log 2>&1 || { tail -30 make.log; exit 1; }
make install >/dev/null
# Only the system libraries named above, and glibc's dynamic loader,
# which aarch64 builds link for symbols glibc keeps there; OpenSSL
# would make it LGPL 3.
foreign="$(for lib in "$out"/lib/*.so.*[0-9]; do readelf -d "$lib"; done |
  sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p' | sort -u |
  grep -vE '^(ld-linux-aarch64|libc|libm|libz|libva|libva-drm|libdrm|libgnutls|libav(util|codec|format)|libsw(resample|scale))\.so\.[0-9]+$' || true)"
[ -z "$foreign" ] || { printf 'unexpected dependencies:\n%s\n' "$foreign" >&2; exit 1; }
echo "installed to $out"

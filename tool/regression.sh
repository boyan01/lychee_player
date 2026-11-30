#!/usr/bin/env bash
# Builds the core, runs its unit tests, and plays a fixed media matrix
# through lychee_cli.
# Prints one PASS/FAIL line per case; exits non-zero if any case fails.
#
#   tool/regression.sh            # Debug build in build/
#   TSAN=1 tool/regression.sh     # ThreadSanitizer build in build-tsan/
#   ASAN=1 tool/regression.sh     # AddressSanitizer and UndefinedBehavior-
#                                 # Sanitizer build in build-asan/
#   COVERAGE=1 tool/regression.sh # Line coverage of core/src by the unit
#                                 # tests and cases, in build-coverage/
#                                 # (clang; LLVM_COV, LLVM_PROFDATA)
#   MEDIA_DIR=... tool/regression.sh
#   NO_HW=1 tool/regression.sh    # Software decoding only (CI runners)
#   NULL_AUDIO=1 tool/regression.sh # Realtime cases use a threaded silent
#                                 # device (no sound card, e.g. Windows CI)
#   REALTIME_ADVISORY=1 tool/regression.sh  # The realtime cases' drift,
#                                 # glitches and drops only warn (CI's VMs)
#   ONLY='seek-* rate-2x' tool/regression.sh   # Only cases matching a glob
#   JOBS=1 tool/regression.sh     # Cases one at a time (default: half the
#                                 # cores, a quarter under TSan)
#   FFMPEG_ROOT=third_party/ffmpeg/macos-arm64 tool/regression.sh
#                                 # The shipped FFmpeg (tool/build_ffmpeg.sh)
#                                 # instead of the system's, in build-lgpl/
#   NO_FFMPEG=1 tool/regression.sh  # macOS without FFmpeg, in build-noffmpeg/:
#                                 # only the cases with MP4, Matroska,
#                                 # WebM, MPEG-TS and HLS media, text/bitmap subtitles
#   MEDIA_ONLY=1 tool/regression.sh # Only generate the media (for the Swift
#                                 # and Rust tests), no build
#
# Windows: Git Bash (or MSYS2) started from a Visual Studio x64 developer
# environment, so CMake's Ninja build finds MSVC, with FFMPEG_ROOT set
# (there is no system FFmpeg) and a GPL ffmpeg.exe on PATH for the media:
#   cmd /c "vcvars64.bat && bash tool/regression.sh"
set -u

# Windows' programs get paths as C:/..., which they and MSYS both read, so
# MSYS must not rewrite arguments: it would turn the media server's URL
# paths (/hls/index.m3u8) into file paths.
windows=0
case "$(uname -s)" in
  MINGW* | MSYS* | CYGWIN*)
    windows=1
    export MSYS_NO_PATHCONV=1 MSYS2_ARG_CONV_EXCL='*'
    # MSVC, as Flutter's Windows builds use, even with MinGW's gcc on PATH.
    export CC="${CC:-cl}" CXX="${CXX:-cl}"
    ;;
esac
# abspath DIR: DIR as an absolute path that native programs read too.
abspath() {
  if [ "$windows" = 1 ]; then (cd "$1" && pwd -W); else (cd "$1" && pwd); fi
}
# The Microsoft Store's python3.exe only opens the Store.
if [ "$windows" = 1 ] && ! python3 -c '' 2>/dev/null; then
  python3() { python "$@"; }
fi
root="$(abspath "$(dirname "$0")/..")"
media="${MEDIA_DIR:-/tmp/lychee-media}"
mkdir -p "$media"
media="$(abspath "$media")"
if [ "${TSAN:-0}" = 1 ]; then
  build="$root/build-tsan"
  flags=(-DCMAKE_CXX_FLAGS=-fsanitize=thread -DCMAKE_EXE_LINKER_FLAGS=-fsanitize=thread)
elif [ "${ASAN:-0}" = 1 ]; then
  # Every language of the project's own code, so the Objective-C++
  # backends are checked too. FFmpeg is not instrumented.
  build="$root/build-asan"
  asan="-fsanitize=address,undefined -fno-omit-frame-pointer"
  flags=()
  langs=(C CXX)
  # Only Apple's build has Objective-C++; elsewhere CMake warns of the
  # unused variable.
  [ "$(uname)" = Darwin ] && langs+=(OBJCXX)
  for lang in "${langs[@]}"; do
    flags+=("-DCMAKE_${lang}_FLAGS=$asan")
  done
  flags+=("-DCMAKE_EXE_LINKER_FLAGS=$asan" "-DCMAKE_SHARED_LINKER_FLAGS=$asan")
elif [ "${COVERAGE:-0}" = 1 ]; then
  build="$root/build-coverage"
  coverage="-fprofile-instr-generate -fcoverage-mapping"
  flags=()
  for lang in C CXX OBJCXX; do
    flags+=("-DCMAKE_${lang}_FLAGS=$coverage")
  done
  flags+=("-DCMAKE_EXE_LINKER_FLAGS=$coverage" "-DCMAKE_SHARED_LINKER_FLAGS=$coverage")
else
  build="$root/build"
  flags=()
fi
if [ -n "${FFMPEG_ROOT:-}" ]; then
  build="$build-lgpl"
  flags+=(-DLYCHEE_FFMPEG_ROOT="$(abspath "$FFMPEG_ROOT")")
  # Windows finds DLLs on PATH.
  [ "$windows" = 1 ] && PATH="$(cd "$FFMPEG_ROOT" && pwd)/bin:$PATH"
elif [ "$windows" = 1 ] && [ "${NO_FFMPEG:-0}" != 1 ] && [ "${MEDIA_ONLY:-0}" != 1 ]; then
  echo "Windows has no system FFmpeg: set FFMPEG_ROOT (tool/build_ffmpeg.sh windows-x86_64)" >&2
  exit 1
fi
if [ "${NO_FFMPEG:-0}" = 1 ]; then
  build="$build-noffmpeg"
  flags+=(-DLYCHEE_WITH_FFMPEG=OFF)
fi
# MPEG-TS and HLS go to the core's own demuxers on Apple and Windows in
# both builds, and on Linux (assembly/factory.cc); elsewhere FFmpeg's
# demuxer reads them.
own_ts=0
case "$(uname)" in Darwin | Linux) own_ts=1 ;; esac
[ "$windows" = 1 ] && own_ts=1
# FFmpeg reads files and http(s) through DataSource on Apple and Windows
# (ffmpeg_demuxer.h); on Linux through its own protocols.
data_source=0
{ [ "$(uname)" = Darwin ] || [ "$windows" = 1 ]; } && data_source=1

# Test media, generated once. Synthetic so the expected output is known.
gen() {
  local out="$media/$1"; shift
  # A failed run must not leave a partial file for the next run to reuse.
  [ -f "$out" ] || ffmpeg -hide_banner -loglevel error -y "$@" "$out" || { rm -f "$out"; exit 1; }
}
src="testsrc2=size=1920x1080:rate=30"
gen h264_aac.mp4 -f lavfi -i "$src" -f lavfi -i sine=frequency=440:sample_rate=44100 -t 12 \
  -c:v libx264 -preset veryfast -bf 3 -pix_fmt yuv420p -c:a aac -b:a 128k
gen hevc10.mp4 -f lavfi -i testsrc2=size=1920x1080:rate=24 -f lavfi -i sine=frequency=660:sample_rate=48000 -t 10 \
  -c:v libx265 -preset ultrafast -pix_fmt yuv420p10le -tag:v hvc1 -x265-params log-level=error -c:a aac
# 23.976 fps with B-frames, for the frame rate the stats report: Matroska
# says it, MPEG-TS does not.
gen ntsc_film.ts -f lavfi -i testsrc2=size=640x360:rate=24000/1001 -t 3 \
  -c:v libx264 -preset veryfast -bf 2 -pix_fmt yuv420p
gen ntsc_film.mkv -i "$media/ntsc_film.ts" -c copy
# Native color metadata: untagged SD HEVC, and only one specified VUI field.
gen sd_hevc.mp4 -i "$media/h264_aac.mp4" -map 0:v -t 8 -vf scale=640:360 \
  -c:v libx265 -preset ultrafast -pix_fmt yuv420p -tag:v hvc1 -x265-params log-level=error
gen sd_hevc_primaries.mp4 -i "$media/sd_hevc.mp4" -map 0:v -c copy \
  -bsf:v hevc_metadata=colour_primaries=6:transfer_characteristics=2:matrix_coefficients=2
gen sd_hevc_pq.mp4 -i "$media/sd_hevc.mp4" -map 0:v -c copy \
  -bsf:v hevc_metadata=colour_primaries=2:transfer_characteristics=16:matrix_coefficients=2
# HDR10: mid gray in PQ, about 92 nits. Tone-mapped to SDR it is light
# gray (~182), not the 50% gray its code values would give as SDR.
gen hdr_pq.mp4 -f lavfi -i color=c=gray:size=1280x720:rate=30 -t 3 -c:v libx265 -preset ultrafast \
  -pix_fmt yuv420p10le -tag:v hvc1 -color_primaries bt2020 -color_trc smpte2084 -colorspace bt2020nc \
  -x265-params log-level=error:colorprim=bt2020:transfer=smpte2084:colormatrix=bt2020nc:hdr10=1:max-cll=1000,400
# HLG: a 0.5 gray, ~51 nits on a 1000-nit display; swscale tone-maps it
# to 142.
gen hdr_hlg.mp4 -f lavfi -i color=c=gray:size=1280x720:rate=30 -t 3 -c:v libx265 -preset ultrafast \
  -pix_fmt yuv420p10le -tag:v hvc1 -color_primaries bt2020 -color_trc arib-std-b67 -colorspace bt2020nc \
  -x265-params log-level=error:colorprim=bt2020:transfer=arib-std-b67:colormatrix=bt2020nc
# PQ bars of 100, 203 (SDR white), 400, 1000 and 4000 nits, for looking at
# EDR on a display; no case reads it.
gen hdr_pq_bars.mp4 -f lavfi \
  -i "nullsrc=s=1280x720:r=30,format=yuv420p10le,geq=lum='if(lt(X,256),509,if(lt(X,512),573,if(lt(X,768),636,if(lt(X,1024),723,855))))':cb=512:cr=512" \
  -t 3 -c:v libx265 -preset ultrafast -pix_fmt yuv420p10le -tag:v hvc1 -color_primaries bt2020 -color_trc smpte2084 \
  -colorspace bt2020nc -x265-params log-level=error:colorprim=bt2020:transfer=smpte2084:colormatrix=bt2020nc:hdr10=1:max-cll=4000,400
# Saturated BT.2020 colors expose chromatic tone/gamut mapping errors that
# gray PQ/HLG cannot. Keep the RGB source at 16 bits until HEVC encoding.
gen hdr_pq_colors.mp4 -f lavfi \
  -i "nullsrc=s=640x360:r=30,format=gbrp16le,geq=r='if(bitand(floor(X/80),1),23397,0)':g='if(bitand(floor(X/80),2),23397,0)':b='if(bitand(floor(X/80),4),23397,0)'" \
  -vf scale=out_color_matrix=bt2020 -t 3 -c:v libx265 -preset ultrafast -pix_fmt yuv420p10le -tag:v hvc1 \
  -color_primaries bt2020 -color_trc smpte2084 -colorspace bt2020nc \
  -x265-params log-level=error:lossless=1:pools=2:frame-threads=1:colorprim=bt2020:transfer=smpte2084:colormatrix=bt2020nc
gen hdr_pq_highlights.mp4 -f lavfi \
  -i "nullsrc=s=640x360:r=30,format=gbrp16le,geq=r='if(bitand(floor(X/80),1),if(lt(Y,90),38055,if(lt(Y,180),42767,if(lt(Y,270),49271,59150))),0)':g='if(bitand(floor(X/80),2),if(lt(Y,90),38055,if(lt(Y,180),42767,if(lt(Y,270),49271,59150))),0)':b='if(bitand(floor(X/80),4),if(lt(Y,90),38055,if(lt(Y,180),42767,if(lt(Y,270),49271,59150))),0)'" \
  -vf scale=out_color_matrix=bt2020 -t 3 -c:v libx265 -preset ultrafast -pix_fmt yuv420p10le -tag:v hvc1 \
  -color_primaries bt2020 -color_trc smpte2084 -colorspace bt2020nc \
  -x265-params log-level=error:lossless=1:pools=2:frame-threads=1:colorprim=bt2020:transfer=smpte2084:colormatrix=bt2020nc
gen hdr_hlg_colors.mp4 -f lavfi \
  -i "nullsrc=s=640x360:r=30,format=gbrp16le,geq=r='if(bitand(floor(X/80),1),32768,0)':g='if(bitand(floor(X/80),2),32768,0)':b='if(bitand(floor(X/80),4),32768,0)'" \
  -vf scale=out_color_matrix=bt2020 -t 3 -c:v libx265 -preset ultrafast -pix_fmt yuv420p10le -tag:v hvc1 \
  -color_primaries bt2020 -color_trc arib-std-b67 -colorspace bt2020nc \
  -x265-params log-level=error:lossless=1:pools=2:frame-threads=1:colorprim=bt2020:transfer=arib-std-b67:colormatrix=bt2020nc
gen vp9_opus.webm -f lavfi -i testsrc2=size=1280x720:rate=30 -f lavfi -i sine=frequency=550:sample_rate=48000 -t 10 \
  -c:v libvpx-vp9 -deadline realtime -cpu-used 8 -b:v 2M -c:a libopus
gen av1.mkv -f lavfi -i testsrc2=size=1280x720:rate=30 -f lavfi -i sine=frequency=330:sample_rate=48000 -t 10 \
  -c:v libsvtav1 -preset 12 -svtav1-params log-level=0 -c:a aac
gen vp9.mp4 -i "$media/vp9_opus.webm" -c copy
gen av1.mp4 -i "$media/av1.mkv" -c copy
gen rotated.mp4 -display_rotation 90 -i "$media/h264_aac.mp4" -c copy
# HD with a BT.601 matrix (in the stream and the container): the tag wins
# over the convention for untagged HD (BT.709).
gen h264_bt601.mp4 -i "$media/h264_aac.mp4" -t 3 -c copy -colorspace smpte170m \
  -bsf:v h264_metadata=matrix_coefficients=6
gen audio_only.mp3 -f lavfi -i sine=frequency=880:sample_rate=44100 -t 8 -c:a libmp3lame
# Standalone audio containers exercise the same system decoders as MP4/TS.
gen audio_vbr.mp3 -f lavfi -i sine=frequency=880:sample_rate=44100 -t 8 -c:a libmp3lame -q:a 3
gen audio_only.flac -f lavfi -i sine=frequency=880:sample_rate=44100 -t 8 -c:a flac
gen audio_pcm.wav -f lavfi -i sine=frequency=880:sample_rate=44100 -t 8 -ac 2 -c:a pcm_s16le
if [ "${NO_FFMPEG:-0}" != 1 ] && [ -z "${FFMPEG_ROOT:-}" ]; then
  # AU and G.711 are available in a full FFmpeg build.
  for law in alaw mulaw; do
    gen "$law.au" -f lavfi -i sine=frequency=440:sample_rate=8000 -t 2 -c:a "pcm_$law"
  done
fi
gen audio_float.wav -f lavfi -i sine=frequency=880:sample_rate=48000 -t 8 -ac 2 -c:a pcm_f32le
gen audio_only.aac -f lavfi -i sine=frequency=880:sample_rate=44100 -t 8 -c:a aac -f adts
# MP4 records each Opus track's average bit rate in its sample entry.
for rate in 48k 96k; do
  gen "vbr_opus_$rate.mp4" -f lavfi -i sine=frequency=660:sample_rate=48000 -t 2 -c:a libopus -b:a "$rate"
done
gen audio_opus.ogg -f lavfi -i sine=frequency=880:sample_rate=48000 -t 8 -c:a libopus
gen audio_vorbis.ogg -f lavfi -i sine=frequency=880:sample_rate=44100 -t 8 -ac 2 -c:a vorbis -strict -2
gen audio_flac.ogg -i "$media/audio_only.flac" -c copy -f ogg
# Windows always uses the system ASF reader and WMV/WMA decoders, including
# builds whose optional FFmpeg has none of these formats.
gen wmv2_wma2.wmv -f lavfi -i testsrc2=size=320x240:rate=25 \
  -f lavfi -i sine=frequency=440:sample_rate=44100 -t 8 -c:v wmv2 -g 25 -c:a wmav2
gen mpeg2_mp3.mpg -f lavfi -i testsrc2=size=320x240:rate=25 \
  -f lavfi -i sine=frequency=440:sample_rate=48000 -t 8 -c:v mpeg2video -g 25 -bf 2 -c:a libmp3lame -f mpeg
gen mpeg2_mp2.mpg -f lavfi -i testsrc2=size=320x240:rate=25 \
  -f lavfi -i sine=frequency=440:sample_rate=48000 -t 8 -c:v mpeg2video -g 25 -bf 2 -c:a mp2 -f mpeg
gen mpeg2_ac3.vob -f lavfi -i testsrc2=size=320x240:rate=25 \
  -f lavfi -i sine=frequency=440:sample_rate=48000 -t 8 -c:v mpeg2video -g 25 -bf 2 -af volume=4 -c:a ac3 -f vob
gen h264_mp3.avi -i "$media/h264_aac.mp4" -t 8 -c:v libx264 -preset veryfast -g 30 -bf 0 -c:a libmp3lame -f avi
gen mpeg4_pcm.avi -f lavfi -i testsrc2=size=320x240:rate=25 \
  -f lavfi -i sine=frequency=440:sample_rate=44100 -t 8 -c:v mpeg4 -g 25 -bf 0 -c:a pcm_s16le -f avi
gen h264_aac.flv -i "$media/h264_aac.mp4" -t 8 -c:v libx264 -preset veryfast -g 30 -bf 2 -c:a copy -f flv
# As a live server sends it: no duration in onMetaData.
gen h264_aac_live.flv -i "$media/h264_aac.mp4" -t 8 -c:v libx264 -preset veryfast -g 30 -bf 2 -c:a copy \
  -flvflags no_duration_filesize -f flv
# Enhanced RTMP's FourCC headers (hvc1, av01).
gen hevc_aac.flv -i "$media/h264_aac.mp4" -t 8 -c:v libx265 -preset ultrafast -g 30 -pix_fmt yuv420p \
  -x265-params log-level=error -c:a copy -f flv
gen av1_aac.flv -i "$media/av1.mkv" -c copy -f flv
gen video_only.mp4 -f lavfi -i testsrc2=size=1280x720:rate=60 -t 8 -c:v libx264 -preset veryfast -pix_fmt yuv420p
# Separate audio (lychee_open_options.audio_urls), as DASH sites serve it:
# fragmented video-only MP4, and an audio-only file per language (a tone
# of its own each, 8 s), fragmented and not.
gen separate_video.mp4 -f lavfi -i testsrc2=size=1280x720:rate=30 -t 8 -c:v libx264 -preset veryfast -bf 0 \
  -g 30 -pix_fmt yuv420p -movflags frag_keyframe+empty_moov+default_base_moof
gen separate_audio_eng.m4a -f lavfi -i sine=frequency=440:sample_rate=48000 -t 8 -c:a aac \
  -metadata:s:a language=eng -movflags frag_keyframe+empty_moov+default_base_moof -frag_duration 1000000
gen separate_audio_fre.m4a -f lavfi -i sine=frequency=880:sample_rate=44100 -t 8 -c:a aac -metadata:s:a language=fre
# MP4 with the second audio track enabled in tkhd, in both layouts.
default_audio=(-i "$media/separate_audio_eng.m4a" -i "$media/separate_audio_fre.m4a"
  -map 0:a -map 1:a -c copy -disposition:a:0 0 -disposition:a:1 default)
gen mp4_default_audio.mp4 "${default_audio[@]}"
gen fmp4_default_audio.mp4 "${default_audio[@]}" \
  -movflags empty_moov+default_base_moof -frag_duration 2000000
# The native MP4 reader has no E-AC-3 sample entry mapping.
gen mp4_unsupported_default_audio.mp4 -i "$media/separate_audio_eng.m4a" \
  -f lavfi -i sine=frequency=880:sample_rate=48000 -t 8 -map 0:a -map 1:a \
  -c:a:0 copy -c:a:1 eac3 -disposition:a:0 0 -disposition:a:1 default
# Fewer pictures than VideoToolbox's asynchronous batch: end-of-stream
# must complete and deliver the partial batch, including a reordered B-frame.
gen short_video.mp4 -f lavfi -i testsrc2=size=320x180:rate=30 -frames:v 3 \
  -c:v libx264 -preset veryfast -bf 1 -pix_fmt yuv420p
gen offset.ts -i "$media/h264_aac.mp4" -c copy -output_ts_offset 10 -f mpegts
# A keyframe a second, as broadcasts have (h264_aac.mp4 has one).
gen keyframes.ts -i "$media/h264_aac.mp4" -c:v libx264 -preset veryfast -g 30 -c:a copy -f mpegts
gen hevc10.ts -i "$media/hevc10.mp4" -c copy -f mpegts
# An MP4 whose sync sample table leaves out its first three keyframes
# (seen in the wild): decoding must still start at the first sample.
gen keyframes.mp4 -i "$media/h264_aac.mp4" -t 4 -c:v libx264 -preset veryfast -g 30 \
  -sc_threshold 0 -c:a copy
# A single GOP longer than 1200 video packets, with reordered frames at EOF.
# Grayscale keeps the pixel comparison independent of SD color matrices.
gen thumbnail_exact_long_gop.mp4 -f lavfi -i testsrc2=size=96x64:rate=60 -t 28 \
  -vf hue=s=0 -c:v libx264 -preset veryfast -g 1800 -sc_threshold 0 -bf 3 -pix_fmt yuv420p
[ -f "$media/stss_late.mp4" ] ||
  python3 -I "$root/tool/mp4_stss_case.py" "$media/keyframes.mp4" "$media/stss_late.mp4" 3 ||
  { rm -f "$media/stss_late.mp4"; exit 1; }
# An MP4 with B-frames and no composition offsets (ctts), also seen in the
# wild: the player has to work out display times from the pictures.
[ -f "$media/no_ctts.mp4" ] ||
  python3 -I "$root/tool/mp4_ctts_case.py" "$media/keyframes.mp4" "$media/no_ctts.mp4" ||
  { rm -f "$media/no_ctts.mp4"; exit 1; }
# AC-3 (the own demuxer) and LATM AAC (FFmpeg's demuxer) in TS.
gen ac3.ts -i "$media/h264_aac.mp4" -t 4 -c:v copy -c:a ac3 -f mpegts
# Louder than the Dolby decoder's dialog-normalized downmix, so the
# silent sink's first-sound check observes PCM rather than only video.
gen ac3_audio.mp4 -f lavfi -i sine=frequency=440:sample_rate=44100 -t 4 \
  -af volume=4 -c:a ac3
gen ac3_audio.mkv -i "$media/ac3_audio.mp4" -c copy
gen latm.ts -i "$media/h264_aac.mp4" -t 4 -c:v copy -c:a aac -mpegts_flags latm -f mpegts
# The index at the front, so a cut file still opens; then cut in half.
gen faststart.mp4 -i "$media/h264_aac.mp4" -c copy -movflags +faststart
[ -f "$media/truncated.mp4" ] || { head -c 4358118 "$media/faststart.mp4" >"$media/truncated.tmp" &&
  mv "$media/truncated.tmp" "$media/truncated.mp4"; } || exit 1
# Two renditions back to back, like an adaptive stream switching.
for size in 1280x720 640x360; do
  gen "rendition_$size.ts" -f lavfi -i "testsrc2=size=$size:rate=30" -f lavfi -i sine=frequency=440:sample_rate=48000 \
    -t 3 -c:v libx264 -preset veryfast -pix_fmt yuv420p -c:a aac -f mpegts
done
gen resolution_change.ts -i "concat:$media/rendition_1280x720.ts|$media/rendition_640x360.ts" -c copy
# Concatenate bytes, not remuxed packets: the second program starts its
# timestamps over, as a recorder does after its source restarts.
[ -f "$media/ts_timestamp_reset.ts" ] || { cat "$media/rendition_1280x720.ts" \
  "$media/rendition_640x360.ts" >"$media/ts_timestamp_reset.tmp" &&
  mv "$media/ts_timestamp_reset.tmp" "$media/ts_timestamp_reset.ts"; } || exit 1
# Joined the same way, with timestamps jumping 57 s ahead instead.
gen rendition_640x360_60.ts -i "$media/rendition_640x360.ts" -c copy -output_ts_offset 60 -f mpegts
[ -f "$media/ts_jump_ahead.ts" ] || { cat "$media/rendition_1280x720.ts" \
  "$media/rendition_640x360_60.ts" >"$media/ts_jump_ahead.tmp" &&
  mv "$media/ts_jump_ahead.tmp" "$media/ts_jump_ahead.ts"; } || exit 1
# Joined the same way, with audio muxed ahead of its video (0.3 s), and
# a run of 1 s between two of 20 s, which falls between the open's
# samples; reading the audio first waits for the video to place a run.
for d in 20 1; do
  gen "audio_first_$d.ts" -itsoffset 0.3 -f lavfi -i "testsrc2=size=640x360:rate=30:d=$d" \
    -f lavfi -i "sine=frequency=440:sample_rate=48000:d=$d.3" -c:v libx264 -preset veryfast -g 30 -pix_fmt yuv420p \
    -c:a aac -pes_payload_size 0 -f mpegts
done
[ -f "$media/ts_reset_audio_first.ts" ] || { cat "$media/audio_first_20.ts" "$media/audio_first_1.ts" \
  "$media/audio_first_20.ts" >"$media/ts_reset_audio_first.tmp" &&
  mv "$media/ts_reset_audio_first.tmp" "$media/ts_reset_audio_first.ts"; } || exit 1
# Live input, as a screen mirroring sender encodes it: no B-frames, audio
# muxed next to its video.
gen live_h264.mp4 -f lavfi -i "$src" -f lavfi -i sine=frequency=440:sample_rate=44100 -t 12 \
  -c:v libx264 -preset veryfast -bf 0 -g 30 -pix_fmt yuv420p -c:a aac -b:a 128k
gen live_hevc.mp4 -f lavfi -i "$src" -f lavfi -i sine=frequency=660:sample_rate=48000 -t 10 \
  -c:v libx265 -preset ultrafast -x265-params bframes=0:keyint=30:log-level=error -tag:v hvc1 -c:a aac
for size in 1280x720 640x360; do
  gen "live_$size.ts" -f lavfi -i "testsrc2=size=$size:rate=30" -f lavfi -i sine=frequency=440:sample_rate=48000 \
    -t 3 -c:v libx264 -preset veryfast -bf 0 -g 30 -pix_fmt yuv420p -c:a aac -muxdelay 0 -muxpreload 0 -f mpegts
done
gen live_alac.mp4 -f lavfi -i "testsrc2=size=1280x720:rate=30" -f lavfi -i sine=frequency=440:sample_rate=44100 -t 5 \
  -c:v libx264 -preset veryfast -bf 0 -g 30 -pix_fmt yuv420p -c:a alac
# Apple's encoder produces the AAC-ELD AirPlay sends: 44.1 kHz stereo,
# 512 samples per packet, AudioSpecificConfig f8 e8 40 00. The live source
# strips the container and pushes that ASC plus raw access units.
if command -v afconvert >/dev/null && [ ! -f "$media/aac_eld.m4a" ]; then
  gen aac_eld.wav -f lavfi -i sine=frequency=997:sample_rate=44100 -t 2 -ac 2
  afconvert -f m4af -d aace "$media/aac_eld.wav" "$media/aac_eld.tmp.m4a" &&
    ffprobe -v error -select_streams a:0 -show_entries stream=extradata -show_data \
      "$media/aac_eld.tmp.m4a" | grep -q 'f8e8 4000' &&
    mv "$media/aac_eld.tmp.m4a" "$media/aac_eld.m4a" || exit 1
fi
printf "file 'live_1280x720.ts'\nfile 'live_640x360.ts'\n" >"$media/live_list.txt"
gen live_resolution.ts -f concat -i "$media/live_list.txt" -c copy -muxdelay 0 -muxpreload 0
# Valid headers, then noise where the media data should be.
[ -f "$media/corrupt.mp4" ] || python3 -I -c '
import random, sys
data = bytearray(open(sys.argv[1], "rb").read())
rng = random.Random(1)
data[600000:] = bytes(rng.randrange(256) for _ in range(len(data) - 600000))
open(sys.argv[2], "wb").write(data)' "$media/faststart.mp4" "$media/corrupt.mp4" || exit 1

# Short, for looping and slow playback.
# 5 s of video, 2 s of audio.
gen uneven.mp4 -f lavfi -t 5 -i testsrc2=size=640x360:rate=30 -f lavfi -t 2 -i sine=frequency=440:sample_rate=48000 \
  -c:v libx264 -preset veryfast -pix_fmt yuv420p -c:a aac
gen loop.mp4 -f lavfi -i testsrc2=size=640x360:rate=30 -f lavfi -i sine=frequency=440:sample_rate=48000 -t 3 \
  -c:v libx264 -preset veryfast -pix_fmt yuv420p -c:a aac
# The video's sample size table says 4 billion samples of one byte.
[ -f "$media/huge_stsz.mp4" ] || python3 -I -c '
import sys
data = bytearray(open(sys.argv[1], "rb").read())
at = data.index(b"stsz")
data[at + 8:at + 16] = (1).to_bytes(4, "big") + (0xffffffff).to_bytes(4, "big")
open(sys.argv[2], "wb").write(data)' "$media/loop.mp4" "$media/huge_stsz.mp4" || exit 1
# One video sample of 1 GiB, far past the end of the file.
[ -f "$media/huge_sample.mp4" ] || python3 -I -c '
import sys
data = bytearray(open(sys.argv[1], "rb").read())
at = data.index(b"stsz") + 16 + 4 * 10
data[at:at + 4] = (1 << 30).to_bytes(4, "big")
open(sys.argv[2], "wb").write(data)' "$media/loop.mp4" "$media/huge_sample.mp4" || exit 1
# Fragmented MP4, a fragment per 1 s keyframe, indexed by mfra; the same
# with the first fragment's samples in the moov; indexed by a sidx only;
# Smooth Streaming's layout (no tfdt, negative composition offsets); and
# without an index, half-second fragments (most without a keyframe) in a
# moof per track.
gen frag.mp4 -f lavfi -i testsrc2=size=1280x720:rate=30 -f lavfi -i sine=frequency=440:sample_rate=48000 -t 10 \
  -c:v libx264 -preset veryfast -g 30 -pix_fmt yuv420p -c:a aac -movflags frag_keyframe+empty_moov+default_base_moof
gen frag_moov.mp4 -i "$media/frag.mp4" -c copy -movflags frag_keyframe
gen frag_ismv.mp4 -i "$media/frag.mp4" -c copy -f ismv
gen frag_scan.mp4 -i "$media/frag.mp4" -c copy -frag_duration 500000 \
  -movflags empty_moov+default_base_moof+separate_moof+skip_trailer
# global_sidx needs the trailer, which ends with mfra: cut it off.
gen frag_sidx.tmp.mp4 -i "$media/frag.mp4" -c copy -movflags frag_keyframe+empty_moov+default_base_moof+global_sidx
[ -f "$media/frag_sidx.mp4" ] || python3 -I -c '
import sys
data = open(sys.argv[1], "rb").read()
at = data.rindex(b"mfra") - 4
open(sys.argv[2], "wb").write(data[:at])' "$media/frag_sidx.tmp.mp4" "$media/frag_sidx.mp4" || exit 1
[ -f "$media/frag_truncated.mp4" ] || { head -c 1700000 "$media/frag.mp4" >"$media/frag_truncated.tmp" &&
  mv "$media/frag_truncated.tmp" "$media/frag_truncated.mp4"; } || exit 1
gen meta.mp4 -i "$media/h264_aac.mp4" -t 4 -c copy -metadata title="Lychee Test" \
  -metadata artist="Lychee Artist" -metadata album="Lychee Album"
# Cover art: an ID3 picture (JPEG) and MP4 cover art (PNG).
gen cover.png -f lavfi -i color=c=orange:s=320x320 -frames:v 1
gen artwork.mp3 -i "$media/audio_only.mp3" -i "$media/cover.png" -map 0 -map 1 -c:a copy -c:v mjpeg \
  -disposition:v attached_pic -metadata:s:v comment="Cover (front)" -metadata title="Lychee Cover"
gen artwork.m4a -i "$media/audio_only.mp3" -i "$media/cover.png" -map 0 -map 1 -c:a aac -c:v copy \
  -disposition:v attached_pic
# Subtitles, with markup that must not reach the text: SRT <i>, ASS
# override blocks and \N, WebVTT <b>.
[ -f "$media/subs.srt" ] || cat >"$media/subs.srt" <<'SRT'
1
00:00:01,000 --> 00:00:02,500
Hello <i>world</i>

2
00:00:03,000 --> 00:00:04,500
Second line
with break

3
00:00:05,000 --> 00:00:06,000
Third
SRT
[ -f "$media/subs_fre.srt" ] || cat >"$media/subs_fre.srt" <<'SRT'
1
00:00:01,000 --> 00:00:02,500
Bonjour le monde

2
00:00:03,000 --> 00:00:04,500
Deuxieme
SRT
# GBK, with no byte order mark: 你好，世界.
[ -f "$media/subs_gbk.srt" ] ||
  printf '1\n00:00:01,000 --> 00:00:02,500\n\304\343\272\303\243\254\312\300\275\347\n' \
    >"$media/subs_gbk.srt"
[ -f "$media/subs.ass" ] || cat >"$media/subs.ass" <<'ASS'
[Script Info]
ScriptType: v4.00+
PlayResX: 640
PlayResY: 360

[V4+ Styles]
Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding
Style: Default,Arial,20,&H00FFFFFF,&H000000FF,&H00000000,&H00000000,0,0,0,0,100,100,0,0,1,1,0,2,10,10,10,1

[Events]
Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text
Dialogue: 0,0:00:01.00,0:00:02.50,Default,,0,0,0,,{\b1}Bold{\b0} and, plain\Nnext line
ASS
[ -f "$media/subs.vtt" ] || cat >"$media/subs.vtt" <<'VTT'
WEBVTT

00:00:01.000 --> 00:00:02.500
Hello <b>vtt</b>
VTT
subbed() {
  local out="$1" sub="$2" codec="$3"
  gen "$out" -i "$media/h264_aac.mp4" -i "$media/$sub" -map 0 -map 1 -t 7 -c:v copy -c:a copy \
    -c:s "$codec" -disposition:s:0 default
}
subbed sub_srt.mkv subs.srt srt
subbed sub_ass.mkv subs.ass ass
subbed sub_vtt.mkv subs.vtt webvtt
subbed sub_mov_text.mp4 subs.srt mov_text
# One cue from before the keyframe at 8.33 s to the end, in a track that
# is off until switched on.
[ -f "$media/subs_long.srt" ] || printf '1\n00:00:00,500 --> 00:00:11,500\nLong cue\n' >"$media/subs_long.srt"
gen sub_long.mkv -i "$media/h264_aac.mp4" -i "$media/subs_long.srt" -map 0 -map 1 -c:v copy -c:a copy -c:s srt \
  -disposition:s:0 0
# Bitmap subtitles: two boxes, white with a black border (tool/make_pgs.py),
# as PGS and turned into DVB and VobSub.
[ -f "$media/subs.sup" ] || python3 "$root/tool/make_pgs.py" "$media/subs.sup" || exit 1
for codec in pgs:copy dvb:dvbsub vobsub:dvdsub; do
  gen "sub_${codec%%:*}.mkv" -fix_sub_duration -i "$media/subs.sup" -i "$media/h264_aac.mp4" -map 1 -map 0 -t 7 \
    -c:v copy -c:a copy -c:s "${codec#*:}" -disposition:s:0 default
done
# Blu-ray's M2TS: PGS as stream type 0x90, a segment per PES packet. (In
# M2TS FFmpeg writes AAC as stream type 6 without a descriptor, which
# Blu-ray never carries; so no audio.)
gen sub_pgs.m2ts -i "$media/sub_pgs.mkv" -map 0:v -map 0:s -c copy -f mpegts -mpegts_m2ts_mode 1
# Tracks 0 video, 1-2 audio (eng, fre), 3-4 subtitles (eng, fre).
gen tracks.mkv -i "$media/h264_aac.mp4" -f lavfi -i sine=frequency=880:sample_rate=48000 \
  -i "$media/subs.srt" -i "$media/subs_fre.srt" -map 0:v -map 0:a -map 1:a -map 2 -map 3 -t 8 \
  -c:v copy -c:a:0 copy -c:a:1 aac -c:s srt -metadata:s:a:0 language=eng -metadata:s:a:1 language=fre \
  -metadata:s:a:1 title=French -metadata:s:s:0 language=eng -metadata:s:s:1 language=fre \
  -disposition:s:0 default -disposition:s:1 0
# Track details: audio 1 the default (with mkvmerge's BPS tag), 2 a
# commentary, 3 an audio description; subtitle 4 forced, 5 for the
# hearing impaired. MP4 says so in 'kind' boxes, TS in audio_type.
gen roles.mkv -i "$media/h264_aac.mp4" -f lavfi -i sine=frequency=880:sample_rate=48000 \
  -i "$media/subs.srt" -i "$media/subs_fre.srt" -map 0:v -map 0:a -map 1:a -map 1:a -map 2 -map 3 -t 4 \
  -c:v copy -c:a:0 copy -c:a:1 aac -c:a:2 aac -c:s srt -metadata:s:a language=eng -metadata:s:a:0 BPS=128000 \
  -disposition:a:0 default -disposition:a:1 comment -disposition:a:2 visual_impaired \
  -disposition:s:0 forced -disposition:s:1 hearing_impaired
gen roles.mp4 -i "$media/roles.mkv" -map 0 -c copy -c:s mov_text -disposition:a:2 visual_impaired+descriptions \
  -disposition:s:1 captions
gen roles.ts -i "$media/roles.mkv" -map 0:v -map 0:a -c copy -disposition:a:1 hearing_impaired
# Tracks 0-1 video (1920x1080, one keyframe; 640x360, one a second), 2 audio.
gen video_tracks.mkv -i "$media/h264_aac.mp4" -map 0:v -map 0:v -map 0:a -t 8 \
  -c:v:0 copy -c:v:1 libx264 -preset veryfast -g 30 -pix_fmt yuv420p -filter:v:1 scale=640:360 -c:a copy

# HLS, 2 s segments, for the http cases.
if [ ! -f "$media/hls/index.m3u8" ]; then
  mkdir -p "$media/hls"
  ffmpeg -hide_banner -loglevel error -y -i "$media/h264_aac.mp4" -c:v libx264 -preset veryfast -g 60 \
    -sc_threshold 0 -c:a copy -f hls -hls_time 2 -hls_playlist_type vod \
    -hls_segment_filename "$media/hls/seg%d.ts" "$media/hls/index.m3u8.tmp" &&
    mv "$media/hls/index.m3u8.tmp" "$media/hls/index.m3u8" || exit 1
fi
# The same as fragmented MP4 segments (EXT-X-MAP), from 0 s.
if [ ! -f "$media/hls_fmp4/index.m3u8" ]; then
  mkdir -p "$media/hls_fmp4"
  ffmpeg -hide_banner -loglevel error -y -i "$media/h264_aac.mp4" -c:v libx264 -preset veryfast -g 60 \
    -sc_threshold 0 -c:a copy -f hls -hls_time 2 -hls_playlist_type vod -hls_segment_type fmp4 \
    -hls_fmp4_init_filename init.mp4 -hls_segment_filename "$media/hls_fmp4/seg%d.m4s" \
    "$media/hls_fmp4/index.m3u8.tmp" &&
    mv "$media/hls_fmp4/index.m3u8.tmp" "$media/hls_fmp4/index.m3u8" || exit 1
fi
# And at 640x360, with a master playlist over both.
if [ ! -f "$media/hls_fmp4_low/index.m3u8" ]; then
  mkdir -p "$media/hls_fmp4_low"
  ffmpeg -hide_banner -loglevel error -y -i "$media/h264_aac.mp4" -vf scale=640:360 -c:v libx264 \
    -preset veryfast -g 60 -sc_threshold 0 -c:a copy -f hls -hls_time 2 -hls_playlist_type vod \
    -hls_segment_type fmp4 -hls_fmp4_init_filename init.mp4 \
    -hls_segment_filename "$media/hls_fmp4_low/seg%d.m4s" "$media/hls_fmp4_low/index.m3u8.tmp" &&
    mv "$media/hls_fmp4_low/index.m3u8.tmp" "$media/hls_fmp4_low/index.m3u8" || exit 1
fi
[ -f "$media/hls_fmp4/master.m3u8" ] || printf '%s\n' '#EXTM3U' \
  '#EXT-X-STREAM-INF:BANDWIDTH=800000,RESOLUTION=640x360,CODECS="avc1.64001e,mp4a.40.2"' ../hls_fmp4_low/index.m3u8 \
  '#EXT-X-STREAM-INF:BANDWIDTH=5000000,RESOLUTION=1920x1080,CODECS="avc1.640028,mp4a.40.2"' index.m3u8 \
  >"$media/hls_fmp4/master.m3u8"
# ISO BMFF WebVTT and IMSC text subtitle renditions (FFmpeg's muxer
# cannot generate these sample entries).
[ -f "$media/hls_fmp4_subtitles/stpp_master.m3u8" ] &&
[ -f "$media/hls_fmp4_images/images/later-caption.png" ] ||
  python3 -I "$root/tool/mp4_subtitle_cases.py" "$media" || exit 1
# AES-128 (FFmpeg encrypts no fMP4): the TS segments with the media
# sequence number as the IV, the fMP4 ones with an IV attribute and the
# map in the clear.
if [ ! -f "$media/hls_aes/fmp4.m3u8" ]; then
  mkdir -p "$media/hls_aes"
  key=000102030405060708090a0b0c0d0e0f iv=0123456789abcdef0123456789abcdef
  printf "$(printf '%s' "$key" | sed 's/../\\x&/g')" >"$media/hls_aes/key.bin"
  for i in 0 1 2 3 4 5; do
    openssl aes-128-cbc -K "$key" -iv "$(printf '%032x' "$i")" -in "$media/hls/seg$i.ts" \
      -out "$media/hls_aes/seg$i.ts" &&
      openssl aes-128-cbc -K "$key" -iv "$iv" -in "$media/hls_fmp4/seg$i.m4s" \
        -out "$media/hls_aes/seg$i.m4s" || exit 1
  done
  sed -e '/^#EXT-X-KEY/d' -e 's|^#EXT-X-PLAYLIST-TYPE.*|&\n#EXT-X-KEY:METHOD=AES-128,URI="key.bin"|' \
    -e 's|^seg|../hls_aes/seg|' "$media/hls/index.m3u8" >"$media/hls_aes/ts.m3u8"
  sed -e 's|^#EXT-X-MAP.*|#EXT-X-MAP:URI="../hls_fmp4/init.mp4"\n#EXT-X-KEY:METHOD=AES-128,URI="key.bin",IV=0x'"$iv"'|' \
    "$media/hls_fmp4/index.m3u8" >"$media/hls_aes/fmp4.m3u8"
fi
# The same forced through FFmpeg's HLS (the own one finds no variant it
# decodes), which opens each segment as crypto+http://.
for v in ts fmp4; do
  [ -f "$media/hls_aes/${v}_fallback.m3u8" ] || printf '%s\n' '#EXTM3U' \
    '#EXT-X-STREAM-INF:BANDWIDTH=5000000,RESOLUTION=1920x1080,CODECS="vp09.00.40.08,mp4a.40.2"' \
    "$v.m3u8" >"$media/hls_aes/${v}_fallback.m3u8"
done
# Audio in renditions of their own (EXT-X-MEDIA), the variant without:
# French (the default, TS) is silent until a tone at 1 s, English the
# MP4's audio as fMP4 segments.
if [ ! -f "$media/hls_alt/master.m3u8" ]; then
  mkdir -p "$media/hls_alt/video" "$media/hls_alt/fre" "$media/hls_alt/eng"
  hls_vod="-f hls -hls_time 2 -hls_playlist_type vod"
  ffmpeg -hide_banner -loglevel error -y -i "$media/h264_aac.mp4" -an -c:v libx264 -preset veryfast -g 60 \
    -sc_threshold 0 $hls_vod -hls_segment_filename "$media/hls_alt/video/seg%d.ts" \
    "$media/hls_alt/video/index.m3u8" &&
    ffmpeg -hide_banner -loglevel error -y -f lavfi \
      -i 'aevalsrc=if(gte(t\,1)\,0.5*sin(2*PI*440*t)\,0):s=48000:d=12' -c:a aac $hls_vod \
      -hls_segment_filename "$media/hls_alt/fre/seg%d.ts" "$media/hls_alt/fre/index.m3u8" &&
    ffmpeg -hide_banner -loglevel error -y -i "$media/h264_aac.mp4" -vn -c:a copy $hls_vod \
      -hls_segment_type fmp4 -hls_segment_filename "$media/hls_alt/eng/seg%d.m4s" \
      "$media/hls_alt/eng/index.m3u8" || exit 1
  printf '%s\n' '#EXTM3U' \
    '#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="aud",NAME="English",LANGUAGE="en",URI="eng/index.m3u8"' \
    '#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="aud",NAME="French",LANGUAGE="fr",DEFAULT=YES,URI="fre/index.m3u8"' \
    '#EXT-X-STREAM-INF:BANDWIDTH=5000000,RESOLUTION=1920x1080,CODECS="avc1.640028,mp4a.40.2",AUDIO="aud"' \
    video/index.m3u8 >"$media/hls_alt/master.m3u8"
fi
[ -f "$media/hls_alt/live.m3u8" ] || sed 's|/index\.m3u8|/live.m3u8|' "$media/hls_alt/master.m3u8" \
  >"$media/hls_alt/live.m3u8"
# The same with an audio description in English (CHARACTERISTICS).
[ -f "$media/hls_alt/roles.m3u8" ] || sed 's|NAME="English",|&CHARACTERISTICS="public.accessibility.describes-video",|' \
  "$media/hls_alt/master.m3u8" >"$media/hls_alt/roles.m3u8"
# Two video-only variants with the same choices at different channel counts.
if [ ! -f "$media/hls_groups/master.m3u8" ]; then
  mkdir -p "$media/hls_groups"
  group_hls=(-f hls -hls_time 2 -hls_playlist_type vod -hls_segment_type fmp4)
  for group in hi lo; do
    size=192x108 channels=2
    [ "$group" != lo ] || { size=160x90; channels=1; }
    dir="$media/hls_groups/$group"
    mkdir -p "$dir"
    ffmpeg -hide_banner -loglevel error -y -f lavfi -i "testsrc2=size=$size:rate=24" \
      -t 10 -c:v libx264 -preset veryfast -g 48 -sc_threshold 0 -bf 0 "${group_hls[@]}" \
      -hls_fmp4_init_filename video-init.mp4 "$dir/video.m3u8" || exit 1
    for lang in en fr; do
      tone=440
      [ "$lang" != fr ] || tone=880
      [ "$group" != lo ] || tone=$((tone * 3 / 4))
      ffmpeg -hide_banner -loglevel error -y -f lavfi -i "sine=frequency=$tone:sample_rate=48000" \
        -t 10 -ac "$channels" -c:a aac "${group_hls[@]}" \
        -hls_fmp4_init_filename "$lang-init.mp4" "$dir/$lang.m3u8" || exit 1
    done
  done
  printf '%s\n' '#EXTM3U' \
    '#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="hi",NAME="English",LANGUAGE="en",DEFAULT=YES,AUTOSELECT=YES,CHANNELS="2",URI="hi/en.m3u8"' \
    '#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="hi",NAME="French",LANGUAGE="fr",AUTOSELECT=YES,CHANNELS="2",URI="hi/fr.m3u8"' \
    '#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="lo",NAME="English",LANGUAGE="en",DEFAULT=YES,AUTOSELECT=YES,CHANNELS="1",URI="lo/en.m3u8"' \
    '#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="lo",NAME="French",LANGUAGE="fr",AUTOSELECT=YES,CHANNELS="1",URI="lo/fr.m3u8"' \
    '#EXT-X-STREAM-INF:BANDWIDTH=500000,RESOLUTION=192x108,CODECS="avc1.64000a,mp4a.40.2",AUDIO="hi"' hi/video.m3u8 \
    '#EXT-X-STREAM-INF:BANDWIDTH=250000,RESOLUTION=160x90,CODECS="avc1.64000a,mp4a.40.2",AUDIO="lo"' lo/video.m3u8 \
    >"$media/hls_groups/master.m3u8"
fi
[ -f "$media/hls_groups/shared-video.m3u8" ] ||
  sed -e 's/160x90/192x108/' -e 's|^lo/video.m3u8$|hi/video.m3u8|' \
    "$media/hls_groups/master.m3u8" >"$media/hls_groups/shared-video.m3u8"
if [ ! -f "$media/hls_groups/muxed.m3u8" ]; then
  dir="$media/hls_groups/lo"
  ffmpeg -hide_banner -loglevel error -y -i "$dir/video.m3u8" -i "$dir/en.m3u8" \
    -map 0:v -map 1:a -c copy -f hls -hls_time 2 -hls_playlist_type vod \
    -hls_segment_type fmp4 -hls_fmp4_init_filename muxed-init.mp4 "$dir/muxed.m3u8" || exit 1
  sed -e 's|,URI="lo/en.m3u8"||' -e 's|^lo/video.m3u8$|lo/muxed.m3u8|' \
    "$media/hls_groups/master.m3u8" >"$media/hls_groups/muxed.m3u8"
fi
[ -f "$media/hls_groups/video-only.m3u8" ] ||
  sed -e '/^#EXT-X-MEDIA:.*GROUP-ID="lo"/d' \
    -e '/^#EXT-X-STREAM-INF:.*AUDIO="lo"/s/,mp4a\.40\.2",AUDIO="lo"/"/' \
    "$media/hls_groups/master.m3u8" >"$media/hls_groups/video-only.m3u8"
# Matroska: the MP4 remuxed, with and without Cues, with clusters of
# unknown size, damaged (tool/mkv_cases.py); FLAC in it, and MP3 in MP4.
gen h264_aac.mkv -i "$media/h264_aac.mp4" -c copy
mkv_case() {
  local out="$media/$1"
  [ -f "$out" ] || python3 -I "$root/tool/mkv_cases.py" "$2" "$media/h264_aac.mkv" "$out" ||
    { rm -f "$out"; exit 1; }
}
for mode in no-cues unknown-sizes huge-tracks huge-block corrupt truncated unknown-codecs; do
  mkv_case "mkv_${mode//-/_}.mkv" "$mode"
done
gen flac.mkv -i "$media/h264_aac.mp4" -f lavfi -i sine=frequency=440:sample_rate=44100 -map 0:v -map 1:a -t 5 \
  -c:v copy -c:a flac
gen flac.mp4 -i "$media/flac.mkv" -c copy -strict -2
gen flac24.mp4 -i "$media/flac.mkv" -c:v copy -c:a flac -sample_fmt s32 \
  -bits_per_raw_sample 24 -strict -2
# Silence, then a tone from 1 s exactly: where the sound starts shows
# whether the decoder trims the encoder's priming as the container says.
onset='aevalsrc=if(gte(t\,1)\,0.5*sin(2*PI*440*t)\,0):s=48000:d=3'
gen onset_opus.webm -f lavfi -i "$onset" -c:a libopus
gen onset_opus.mp4 -i "$media/onset_opus.webm" -c copy
gen onset_mp3.mp4 -f lavfi -i "$onset" -c:a libmp3lame
gen onset_aac.m4a -f lavfi -i "$onset" -c:a aac
gen onset_mp3.ts -f lavfi -i "$onset" -c:a libmp3lame -f mpegts
gen mp3.mp4 -i "$media/h264_aac.mp4" -f lavfi -i sine=frequency=440:sample_rate=44100 -map 0:v -map 1:a -t 5 \
  -c:v copy -c:a libmp3lame
# A second rendition at 640x360, and a master playlist over both plus a
# VP9 variant (the same media, but no FFmpeg-free decoder) with the
# highest bandwidth.
if [ ! -f "$media/hls_low/index.m3u8" ]; then
  mkdir -p "$media/hls_low"
  ffmpeg -hide_banner -loglevel error -y -i "$media/h264_aac.mp4" -vf scale=640:360 -c:v libx264 -preset veryfast \
    -g 60 -sc_threshold 0 -c:a copy -f hls -hls_time 2 -hls_playlist_type vod \
    -hls_segment_filename "$media/hls_low/seg%d.ts" "$media/hls_low/index.m3u8.tmp" &&
    mv "$media/hls_low/index.m3u8.tmp" "$media/hls_low/index.m3u8" || exit 1
fi
[ -f "$media/hls/master.m3u8" ] || printf '%s\n' '#EXTM3U' \
  '#EXT-X-STREAM-INF:BANDWIDTH=800000,RESOLUTION=640x360,CODECS="avc1.64001e,mp4a.40.2"' ../hls_low/index.m3u8 \
  '#EXT-X-STREAM-INF:BANDWIDTH=5000000,RESOLUTION=1920x1080,CODECS="avc1.640028,mp4a.40.2"' index.m3u8 \
  '#EXT-X-STREAM-INF:BANDWIDTH=9000000,RESOLUTION=1920x1080,CODECS="vp09.00.40.08,mp4a.40.2"' index.m3u8 \
  >"$media/hls/master.m3u8"
# 30 s of 2 s segments, for live windows to seek in.
if [ ! -f "$media/hls_long/index.m3u8" ]; then
  mkdir -p "$media/hls_long"
  ffmpeg -hide_banner -loglevel error -y -f lavfi -i testsrc2=s=640x360:r=30:d=30 \
    -f lavfi -i sine=frequency=440:sample_rate=48000:d=30 -c:v libx264 -preset veryfast -pix_fmt yuv420p \
    -g 60 -sc_threshold 0 -c:a aac -f hls -hls_time 2 -hls_playlist_type vod \
    -hls_segment_filename "$media/hls_long/seg%d.ts" "$media/hls_long/index.m3u8.tmp" &&
    mv "$media/hls_long/index.m3u8.tmp" "$media/hls_long/index.m3u8" || exit 1
fi
# Variants all said to be VP9 (the segments are H.264): FFmpeg's HLS plays
# them, each its own video track.
[ -f "$media/hls/vp9_variants.m3u8" ] || printf '%s\n' '#EXTM3U' \
  '#EXT-X-STREAM-INF:BANDWIDTH=800000,RESOLUTION=640x360,CODECS="vp09.00.40.08,mp4a.40.2"' ../hls_low/index.m3u8 \
  '#EXT-X-STREAM-INF:BANDWIDTH=9000000,RESOLUTION=1920x1080,CODECS="vp09.00.40.08,mp4a.40.2"' index.m3u8 \
  >"$media/hls/vp9_variants.m3u8"
# Only a variant the own HLS demuxer does not take (said to be VP9, the
# segments are H.264): FFmpeg's plays it.
[ -f "$media/hls/vp9_master.m3u8" ] || printf '%s\n' '#EXTM3U' \
  '#EXT-X-STREAM-INF:BANDWIDTH=9000000,RESOLUTION=1920x1080,CODECS="vp09.00.40.08,mp4a.40.2"' index.m3u8 \
  >"$media/hls/vp9_master.m3u8"
# MPEG-DASH (DashDemuxer, in every build): 12 s, two video bitrates and
# two audio languages, segments listed by a SegmentTemplate with a
# SegmentTimeline, by one with $Number$ and a duration, and by a
# SegmentList (a file per Representation).
mkdir -p "$media/dash"
dash_streams=(-f lavfi -i testsrc2=size=1280x720:rate=30 -f lavfi -i sine=frequency=440:sample_rate=48000
  -f lavfi -i sine=frequency=880:sample_rate=48000 -t 12 -map 0:v -map 0:v -map 1:a -map 2:a
  -c:v libx264 -preset veryfast -bf 0 -g 30 -pix_fmt yuv420p -b:v:0 1500k -s:v:1 640x360 -b:v:1 400k
  -c:a aac -b:a 96k -metadata:s:a:0 language=eng -metadata:s:a:1 language=fre
  -adaptation_sets "id=0,streams=v id=1,streams=2 id=2,streams=3" -seg_duration 2 -f dash)
gen dash/timeline.mpd "${dash_streams[@]}" -use_template 1 -use_timeline 1 \
  -init_seg_name 't-init-$RepresentationID$.m4s' -media_seg_name 't-$RepresentationID$-$Number%05d$.m4s'
gen dash/number.mpd "${dash_streams[@]}" -use_template 1 -use_timeline 0 \
  -init_seg_name 'n-init-$RepresentationID$.m4s' -media_seg_name 'n-$RepresentationID$-$Number$.m4s'
gen dash/list.mpd "${dash_streams[@]}" -single_file 1 -single_file_name 'l-$RepresentationID$.mp4'
# Play segments 2 through 4 of the video timeline. Their media times
# start 2 s into the source; the Period still starts at playback time 0.
for repeat in 2 -1; do
  cat >"$media/dash/offset-$repeat.mpd" <<MPD || exit 1
<MPD xmlns="urn:mpeg:dash:schema:mpd:2011" type="static">
  <Period duration="PT6S">
    <AdaptationSet contentType="video" mimeType="video/mp4">
      <SegmentTemplate timescale="15360" presentationTimeOffset="30720"
                       initialization="t-init-0.m4s" media="t-0-\$Number%05d\$.m4s" startNumber="2">
        <SegmentTimeline><S t="30720" d="30720" r="$repeat"/></SegmentTimeline>
      </SegmentTemplate>
      <Representation id="0" codecs="avc1.64001f" bandwidth="1500000" width="1280" height="720"/>
    </AdaptationSet>
  </Period>
</MPD>
MPD
done
# SegmentBase: B站-style files with a 'sidx' after the 'moov', the
# languages' AdaptationSets with Roles (French the main one, English
# commentary), and a WebVTT sidecar.
gen dash/base_video.mp4 -f lavfi -i testsrc2=size=1280x720:rate=30 -t 12 -c:v libx264 -preset veryfast \
  -bf 0 -g 60 -pix_fmt yuv420p -movflags frag_keyframe+empty_moov+default_base_moof+global_sidx
for lang in eng:440 fre:880; do
  gen "dash/base_${lang%%:*}.m4a" -f lavfi -i "sine=frequency=${lang#*:}:sample_rate=48000" -t 12 -c:a aac \
    -frag_duration 2000000 -movflags empty_moov+default_base_moof+global_sidx
done
[ -f "$media/dash/base.mpd" ] || python3 -I - "$media/dash" <<'PY' || exit 1
import os, struct, sys
d = sys.argv[1]
def ranges(name):
    data = open(os.path.join(d, name), "rb").read()
    at = 0
    while at + 8 <= len(data):
        size, kind = struct.unpack(">I4s", data[at:at + 8])
        if kind == b"sidx":
            return at, at + size - 1
        at += size
    raise SystemExit(name + ": no sidx")
def rep(rid, name, mime, codecs, extra):
    first, last = ranges(name)
    return (f'      <Representation id="{rid}" mimeType="{mime}" codecs="{codecs}" {extra}>\n'
            f'        <BaseURL>{name}</BaseURL>\n'
            f'        <SegmentBase indexRange="{first}-{last}"><Initialization range="0-{first - 1}"/></SegmentBase>\n'
            f'      </Representation>\n')
role = '<Role schemeIdUri="urn:mpeg:dash:role:2011" value="{}"/>'
mpd = ('<?xml version="1.0" encoding="utf-8"?>\n'
       '<MPD xmlns="urn:mpeg:dash:schema:mpd:2011" type="static" mediaPresentationDuration="PT12S"\n'
       '  profiles="urn:mpeg:dash:profile:isoff-on-demand:2011">\n  <Period>\n'
       '    <AdaptationSet contentType="video">\n'
       + rep("v", "base_video.mp4", "video/mp4", "avc1.64001f", 'bandwidth="1500000" width="1280" height="720"')
       + '    </AdaptationSet>\n'
       '    <AdaptationSet contentType="audio" lang="en">' + role.format("commentary") + '<Label>Director</Label>\n'
       + rep("en", "base_eng.m4a", "audio/mp4", "mp4a.40.2", 'bandwidth="96000"')
       + '    </AdaptationSet>\n'
       '    <AdaptationSet contentType="audio" lang="fr">' + role.format("main") + '\n'
       + rep("fr", "base_fre.m4a", "audio/mp4", "mp4a.40.2", 'bandwidth="96000"')
       + '    </AdaptationSet>\n'
       '    <AdaptationSet contentType="text" mimeType="text/vtt" lang="en">\n'
       '      <Representation id="sub" bandwidth="100"><BaseURL>../subs.vtt</BaseURL></Representation>\n'
       '    </AdaptationSet>\n  </Period>\n</MPD>\n')
open(os.path.join(d, "base.mpd"), "w").write(mpd)
PY
# A WebVTT subtitle rendition.
if [ ! -f "$media/hls/subs_master.m3u8" ]; then
  printf '%s\n' WEBVTT '' '00:00:01.000 --> 00:00:03.000' 'Hello' >"$media/hls/subs.vtt"
  printf '%s\n' '#EXTM3U' '#EXT-X-TARGETDURATION:12' '#EXT-X-PLAYLIST-TYPE:VOD' '#EXTINF:12.0,' subs.vtt \
    '#EXT-X-ENDLIST' >"$media/hls/subs.m3u8"
  printf '%s\n' '#EXTM3U' \
    '#EXT-X-MEDIA:TYPE=SUBTITLES,GROUP-ID="subs",NAME="English",LANGUAGE="en",DEFAULT=YES,URI="subs.m3u8"' \
    '#EXT-X-STREAM-INF:BANDWIDTH=5000000,RESOLUTION=1920x1080,CODECS="avc1.640028,mp4a.40.2",SUBTITLES="subs"' \
    index.m3u8 >"$media/hls/subs_master.m3u8"
fi
# Force FFmpeg's HLS fallback while keeping the same H.264 segments.
# Its subtitle probe and each new segment must release their AVIO buffers.
[ -f "$media/hls/subs_fallback.m3u8" ] || sed 's/avc1.640028/vp09.00.40.08/' \
  "$media/hls/subs_master.m3u8" >"$media/hls/subs_fallback.m3u8"
# Byte-range HLS forced through FFmpeg: a large prefix makes ignoring
# offset fail before MPEG-TS probing can find any sync bytes. Later ranges
# omit @offset, exercising the playlist's implicit offsets and AVIO reuse.
if [ ! -f "$media/hls_range/fallback.m3u8" ]; then
  python3 -I - "$media" <<'PYRANGE'
import pathlib, sys
root = pathlib.Path(sys.argv[1])
out = root / "hls_range"
out.mkdir(exist_ok=True)
parts = [bytes(4 << 20)]
offset = len(parts[0])
lines = ["#EXTM3U", "#EXT-X-VERSION:4", "#EXT-X-TARGETDURATION:2", "#EXT-X-PLAYLIST-TYPE:VOD"]
for i in range(6):
    data = (root / f"hls/seg{i}.ts").read_bytes()
    lines += ["#EXTINF:2.0,", f"#EXT-X-BYTERANGE:{len(data)}" + (f"@{offset}" if i == 0 else ""), "all.ts"]
    parts.append(data)
    offset += len(data)
(out / "all.ts").write_bytes(b"".join(parts))
(out / "index.m3u8").write_text("\n".join(lines + ["#EXT-X-ENDLIST"]) + "\n")
master = (root / "hls/subs_fallback.m3u8").read_text().replace('URI="subs.m3u8"', 'URI="../hls/subs.m3u8"')
(out / "fallback.m3u8").write_text(master)
PYRANGE
fi
# And one in two segments, the first without cues, the second placed by
# X-TIMESTAMP-MAP: its cue at 10 s on the MPEG-TS timestamps.
if [ ! -f "$media/hls/vtt_map_master.m3u8" ]; then
  printf '%s\n' WEBVTT >"$media/hls/vtt_map0.vtt"
  printf '%s\n' WEBVTT 'X-TIMESTAMP-MAP=MPEGTS:900000,LOCAL:00:00:00.000' '' 'cue-1' \
    '00:00:00.000 --> 00:00:01.000 align:start' 'Later <i>on</i>' >"$media/hls/vtt_map1.vtt"
  printf '%s\n' '#EXTM3U' '#EXT-X-TARGETDURATION:6' '#EXT-X-PLAYLIST-TYPE:VOD' '#EXTINF:6.0,' vtt_map0.vtt \
    '#EXTINF:6.0,' vtt_map1.vtt '#EXT-X-ENDLIST' >"$media/hls/vtt_map.m3u8"
  sed 's|URI="subs.m3u8"|URI="vtt_map.m3u8"|' "$media/hls/subs_master.m3u8" >"$media/hls/vtt_map_master.m3u8"
fi
[ -f "$media/hls/live_master.m3u8" ] || sed -e 's|^index\.m3u8|live.m3u8|' \
  -e 's|hls_low/index\.m3u8|hls_low/live.m3u8|' -e '/vp09/,+1d' "$media/hls/master.m3u8" \
  >"$media/hls/live_master.m3u8"
# The two renditions after each other, each with timestamps from ~1.4 s.
[ -f "$media/hls/discontinuity.m3u8" ] || printf '%s\n' '#EXTM3U' '#EXT-X-TARGETDURATION:3' \
  '#EXT-X-PLAYLIST-TYPE:VOD' '#EXTINF:3.0,' ../rendition_1280x720.ts '#EXT-X-DISCONTINUITY' '#EXTINF:3.0,' \
  ../rendition_640x360.ts '#EXT-X-ENDLIST' >"$media/hls/discontinuity.m3u8"
# The same discontinuity after the 12 s of index.m3u8, beyond the read-ahead
# of a seek soon after the open.
[ -f "$media/hls/discontinuity_late.m3u8" ] || printf '%s\n' '#EXTM3U' '#EXT-X-TARGETDURATION:3' \
  '#EXT-X-PLAYLIST-TYPE:VOD' '#EXTINF:2.0,' seg0.ts '#EXTINF:2.0,' seg1.ts '#EXTINF:2.0,' seg2.ts \
  '#EXTINF:2.0,' seg3.ts '#EXTINF:2.0,' seg4.ts '#EXTINF:2.0,' seg5.ts '#EXT-X-DISCONTINUITY' \
  '#EXTINF:3.0,' ../rendition_640x360.ts '#EXT-X-ENDLIST' >"$media/hls/discontinuity_late.m3u8"
# MPEG-TS that lost one packet in a thousand (continuity errors), and one
# that turns into noise after 600 KB.
for lost in offset:ts_lost_packets keyframes:ts_lost_packets_keyframes; do
  [ -f "$media/${lost#*:}.ts" ] || python3 -I -c '
import sys
data = open(sys.argv[1], "rb").read()
out = bytearray()
for i in range(0, len(data) - 187, 188):
    if i // 188 % 1000 != 999:
        out += data[i:i + 188]
open(sys.argv[2], "wb").write(out)' "$media/${lost%%:*}.ts" "$media/${lost#*:}.ts" || exit 1
done
[ -f "$media/corrupt.ts" ] || python3 -I -c '
import random, sys
data = bytearray(open(sys.argv[1], "rb").read())
rng = random.Random(1)
data[600000:] = bytes(rng.randrange(256) for _ in range(len(data) - 600000))
open(sys.argv[2], "wb").write(data)' "$media/offset.ts" "$media/corrupt.ts" || exit 1
# What a captive portal answers instead of media. The bindings' tests
# open it too, so it is generated here, before MEDIA_ONLY exits.
[ -f "$media/not_media.dat" ] ||
  printf '<!DOCTYPE html>\n<html><body><p>Please log in to continue.</p></body></html>\n' \
    >"$media/not_media.dat"

[ "${MEDIA_ONLY:-0}" = 1 ] && exit 0

cmake -S "$root" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Debug ${flags[@]+"${flags[@]}"} >/dev/null || exit 1
build_out="$(cmake --build "$build" 2>&1)"
build_status=$?
# MSVC's warnings read "warning C4244:", its linker's "warning LNK4098:".
warning="warning( [A-Z]+[0-9]+)?:"
if [ "$build_status" -ne 0 ] || grep -Eq "$warning" <<<"$build_out"; then
  echo "FAIL build (exit $build_status) has errors or warnings"
  grep -E "error|$warning|FAILED|Undefined" <<<"$build_out" | head -40
  exit 1
fi
cli="$build/examples/cli/lychee_cli"

# Sanitizers report and carry on where they can, so a case lists every
# report rather than the first; the patterns below fail it.
export TSAN_OPTIONS=halt_on_error=0
export UBSAN_OPTIONS=print_stacktrace=1
sanitizer_reports="WARNING: ThreadSanitizer|ERROR: (AddressSanitizer|LeakSanitizer)|runtime error:"
# The start of the first report in $1, if any.
print_reports() {
  grep -Eq "$sanitizer_reports" <<<"$1" || return 0
  grep -E -A20 "$sanitizer_reports" <<<"$1" | head -30 | sed 's/^/     /'
}

# Each process writes its own profile; merged at the end.
if [ "${COVERAGE:-0}" = 1 ]; then
  profiles="$build/profiles"
  rm -rf "$profiles"
  mkdir -p "$profiles"
  export LLVM_PROFILE_FILE="$profiles/%p.profraw"
fi

failures=0

# A broken fixture must be caught before playback can hide it as a timeout.
python3 -I "$root/tool/media_server_test.py" || exit 1

# The HDR reference is checked against independently generated light,
# before comparing the player's colored HDR frames with that reference.
if [ "${NO_FFMPEG:-0}" != 1 ]; then
  python3 -I "$root/tool/frame_check_test.py" || exit 1
  python3 -I "$root/tool/android_compositor_check_test.py" || exit 1
fi

# Unit tests first: they pinpoint a failure the playback cases only show.
unit_out="$("$build/core/test/lychee_unittests" 2>&1)"
unit_status=$?
# Windows' programs end lines with CRLF.
unit_out="${unit_out//$'\r'/}"
if [ $unit_status -eq 0 ] && ! grep -Eq "$sanitizer_reports" <<<"$unit_out"; then
  echo "PASS unittests ($(tail -1 <<<"$unit_out"))"
else
  echo "FAIL unittests"
  grep -v '^PASS' <<<"$unit_out" | sed 's/^/  /'
  failures=$((failures + 1))
fi

# Exercise the soak checker without a timed playback run, also on CI.
soak_out="$(python3 -I "$root/tool/soak_test.py" 2>&1)"
if [ $? -eq 0 ]; then
  echo "PASS soak checker"
else
  echo "FAIL soak checker"
  echo "$soak_out"
  failures=$((failures + 1))
fi

# Cases run on the library's virtual clock (lychee_cli --virtual-time): as
# fast as decoding allows, and unaffected by load, so timing checks are
# exact. realtime=1 before a case plays it on the real clock and audio
# device instead. Every case also checks the CLI's exit code: 0, or the
# one exits=N before the case names (1: the player ended in an error).
#
# On a loaded machine (CI's hosted VMs) a realtime case's drift, glitches
# and drops measure the machine, not the player: REALTIME_ADVISORY=1 makes
# those checks warn instead of fail there, and keeps the rest.

# timing PROBLEM: a timing check that failed.
timing() {
  if [ "${realtime:-0}" = 1 ] && [ "${REALTIME_ADVISORY:-0}" = 1 ]; then
    advisory+="$1"
  else
    problems+="$1"
  fi
}
# pass NAME: the PASS line, and what timing did not hold under
# REALTIME_ADVISORY=1 (also as a GitHub annotation).
pass() {
  echo "PASS $1 ($((SECONDS - start))s)${advisory:+, timing advisory:$advisory}"
  [ -n "$advisory" ] || return 0
  grep -E '^summary' <<<"$out" | sed 's/^/     /'
  if [ "${GITHUB_ACTIONS:-}" = true ]; then
    echo "::warning title=$1::realtime timing:$advisory"
  fi
}
#
# check NAME EXPECT_HW EXPECT_SEEK_PTS -- CLI_ARGS...
# EXPECT_HW: 1, 0, or - (no video). EXPECT_SEEK_PTS: seconds, or - for none.
check() {
  local name="$1" hw="$2" seek_pts="$3"; shift 4
  if [ "${NO_HW:-0}" = 1 ] && [ "$hw" = 1 ]; then
    hw=0
    set -- --no-hw "$@"
  fi
  if [ "${realtime:-0}" = 1 ]; then
    [ "${NULL_AUDIO:-0}" = 1 ] && set -- --null-audio "$@"
  else
    set -- --virtual-time "$@"
  fi
  local out status summary problems="" advisory="" start=$SECONDS
  out="$("$cli" "$@" 2>&1)"
  status=$?
  out="${out//$'\r'/}"
  [ "$status" = "${exits:-0}" ] || problems+=" exit=$status"
  summary="$(grep '^summary:' <<<"$out")"
  grep -Eq "$sanitizer_reports" <<<"$out" && problems+=" sanitizer-report"
  grep -q "state=ended" <<<"$summary" || problems+=" not-ended"
  grep -q "backward_jumps=0" <<<"$summary" || problems+=" backward-jumps"
  grep -q "stalls=0" <<<"$summary" || problems+=" stalls"
  if [ "$hw" != - ]; then
    grep -q " hw=$hw " <<<"$summary" || problems+=" hw!=$hw"
    local dropped
    dropped="$(sed -E 's/.*dropped=([0-9]+).*/\1/' <<<"$summary")"
    [ "${dropped:-99}" -le 3 ] || timing " dropped=$dropped"
    # Frames held for the wrong number of vsyncs (see the CLI).
    local glitches
    glitches="$(sed -E 's/.*glitches=([0-9]+).*/\1/' <<<"$summary")"
    [ "${glitches:-99}" -le 3 ] || timing " glitches=$glitches"
    # Frames shown in sync with the clock: within a frame of it.
    local offset
    offset="$(grep -oE ' video_offset=-?[0-9.]+ms' <<<"$summary" | grep -oE -- '-?[0-9.]+')"
    awk -v o="${offset:-999}" 'BEGIN { exit !(o + 0 > -42 && o + 0 < 42) }' ||
      problems+=" video_offset=${offset:-missing}ms"
  fi
  if [ "$seek_pts" != - ]; then
    grep -q "first_pts_after_seek=$seek_pts" <<<"$summary" || problems+=" seek-landed-elsewhere"
    grep -q " seeks=1 " <<<"$summary" || problems+=" seek-not-counted"
  fi
  if [ -z "$problems" ]; then
    pass "$name"
  else
    echo "FAIL $name ($((SECONDS - start))s):$problems"
    grep -E '^(summary|error)' <<<"$out" | sed 's/^/     /'
    print_reports "$out"
  fi
}

# expect NAME PATTERN... -- CLI_ARGS: passes if the CLI output matches every
# extended regex PATTERN. "<=N PATTERN" instead allows at most N matching lines.
# "~PATTERN" is a timing check (see timing).
expect() {
  local name="$1"; shift
  local patterns=() out status problems="" advisory="" start=$SECONDS
  while [ "$1" != -- ]; do patterns+=("$1"); shift; done
  shift
  [ "${NO_HW:-0}" = 1 ] && set -- --no-hw "$@"
  if [ "${realtime:-0}" = 1 ]; then
    [ "${NULL_AUDIO:-0}" = 1 ] && set -- --null-audio "$@"
  else
    set -- --virtual-time "$@"
  fi
  out="$("$cli" "$@" 2>&1)"
  status=$?
  out="${out//$'\r'/}"
  [ "$status" = "${exits:-0}" ] || problems+=" exit=$status"
  grep -Eq "$sanitizer_reports" <<<"$out" && problems+=" sanitizer-report"
  for pattern in "${patterns[@]}"; do
    if [[ "$pattern" =~ ^\<=([0-9]+)\ (.*)$ ]]; then
      local count
      count="$(grep -Ec "${BASH_REMATCH[2]}" <<<"$out")"
      [ "$count" -le "${BASH_REMATCH[1]}" ] || problems+=" ${count}x:'${BASH_REMATCH[2]}'"
    elif [ "${pattern:0:1}" = "~" ]; then
      grep -Eq "${pattern:1}" <<<"$out" || timing " missing:'${pattern:1}'"
    else
      grep -Eq "$pattern" <<<"$out" || problems+=" missing:'$pattern'"
    fi
  done
  if [ "${image_transition:-0}" = 1 ] &&
      ! awk '/^subtitle images: 2 / { seen = 1 }
             /^subtitle images: 1 / && seen { changed = 1 }
             END { exit !changed }' <<<"$out"; then
    problems+=" no-2-to-1-image-transition"
  fi
  if [ -z "$problems" ]; then
    pass "$name"
  else
    echo "FAIL $name ($((SECONDS - start))s):$problems"
    # Warnings too (a reconnect, a timeout), at most a few.
    grep -E '^(summary|error|seek took)' <<<"$out" | sed 's/^/     /'
    grep -E '^\[[WE]/' <<<"$out" | head -8 | sed 's/^/     /'
    print_reports "$out"
  fi
}

# frames NAME MEDIA SEC... -- CLI_ARGS: plays MEDIA, writes the frame on
# screen at each SEC (--frame-ppm, into $build/frames/NAME) and passes if
# tool/frame_check.py finds each to be MEDIA's frame at its pts, by
# pixels (ref=FILE: FILE's frame instead). self_test=1 also checks that
# wrong frames fail.
frames() {
  local name="$1" file="$2"; shift 2
  local dir="$build/frames/$name" snapshots=() out status checked problems="" start=$SECONDS
  mkdir -p "$dir"
  while [ "$1" != -- ]; do snapshots+=(--frame-ppm "$1:$dir/$1.ppm"); shift; done
  shift
  [ "${NO_HW:-0}" = 1 ] && set -- --no-hw "$@"
  if [ "${realtime:-0}" = 1 ]; then
    [ "${NULL_AUDIO:-0}" = 1 ] && set -- --null-audio "$@"
  else
    set -- --virtual-time "$@"
  fi
  out="$("$cli" "$@" "${snapshots[@]}" "$file" 2>&1)"
  status=$?
  out="${out//$'\r'/}"
  [ "$status" = 0 ] || problems+=" exit=$status"
  grep -Eq "$sanitizer_reports" <<<"$out" && problems+=" sanitizer-report"
  checked="$(grep '^snapshot ' <<<"$out" |
    python3 -I "$root/tool/frame_check.py" "${ref:-$file}" --log - ${self_test:+--self-test} 2>&1)" ||
    problems+=" pixels"
  if [ -z "$problems" ]; then
    echo "PASS $name ($((SECONDS - start))s)"
  else
    echo "FAIL $name ($((SECONDS - start))s):$problems"
    grep -E '^(summary|error)' <<<"$out" | sed 's/^/     /'
    sed 's/^/     /' <<<"$checked"
    print_reports "$out"
  fi
}

# thumbs NAME MEDIA SEC... -- CLI_ARGS: thumbnails of MEDIA at each SEC
# (--thumbnail, into $build/thumbs/NAME, fitted to 320x320 unless CLI_ARGS
# say otherwise), which pass if tool/frame_check.py finds each to be
# MEDIA's frame at its pts and that pts is the keyframe (or, with
# --thumbnail-exact, the frame) at or before SEC (ref=FILE: FILE's frames).
thumbs() {
  local name="$1" file="$2"; shift 2
  local dir="$build/thumbs/$name" secs=() thumbnails=() out status checked problems="" start=$SECONDS
  mkdir -p "$dir"
  while [ "$1" != -- ]; do secs+=("$1"); thumbnails+=(--thumbnail "$1:$dir/$1.ppm"); shift; done
  shift
  out="$("$cli" --thumbnail-size 320x320 "$@" "${thumbnails[@]}" "$file" 2>&1)"
  status=$?
  out="${out//$'\r'/}"
  [ "$status" = 0 ] || problems+=" exit=$status"
  grep -Eq "$sanitizer_reports" <<<"$out" && problems+=" sanitizer-report"
  local sec
  for sec in "${secs[@]}"; do
    grep -q "^snapshot $dir/$sec.ppm pts=" <<<"$out" || problems+=" missing:$sec"
  done
  checked="$(grep '^snapshot ' <<<"$out" |
    python3 -I "$root/tool/frame_check.py" "${ref:-$file}" --log - 2>&1)" ||
    problems+=" pixels"
  if [[ " $* " == *" --thumbnail-exact "* ]]; then
    # Compare with the frame whose presentation interval contains each request.
    checked+=$'\n'"$(grep '^snapshot ' <<<"$out" | python3 -I -c '
import json, subprocess, sys
file, directory, *seconds = sys.argv[1:]
probe = json.loads(subprocess.run(
    ["ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries",
     "frame=best_effort_timestamp_time:format=start_time", "-of", "json", file],
    capture_output=True, check=True).stdout)
start = round(float(probe["format"].get("start_time", 0)) * 1e6)
frames = [round(float(f["best_effort_timestamp_time"]) * 1e6)
          for f in probe["frames"] if "best_effort_timestamp_time" in f]
snapshots = dict(line.removeprefix("snapshot ").rsplit(" pts=", 1) for line in sys.stdin)
ok = True
for sec in seconds:
    snapshot = snapshots.get(f"{directory}/{sec}.ppm")
    if snapshot is None:
        ok = False
        continue
    pts = int(snapshot.split()[0])
    target = start + int(float(sec) * 1e6)
    want = max((frame for frame in frames if frame <= target), default=None)
    if want is None or abs(pts - want) > 1:
        print(f"thumbnail at {sec}s: pts {pts} us, expected {want} us")
        ok = False
sys.exit(0 if ok else 1)' "${ref:-$file}" "$dir" "${secs[@]}" 2>&1)" || problems+=" exact-frame"
  else
    # Each pts against ffprobe's keyframes, positions from the start time.
    checked+=$'\n'"$(grep '^thumbnail at .*: pts=' <<<"$out" | python3 -I -c '
import json, re, subprocess, sys
probe = json.loads(subprocess.run(
    ["ffprobe", "-v", "error", "-select_streams", "v:0", "-skip_frame", "nokey",
     "-show_entries", "frame=pts_time:format=start_time", "-of", "json", sys.argv[1]],
    capture_output=True, check=True).stdout)
start = float(probe["format"].get("start_time", 0))
keys = sorted(float(f["pts_time"]) for f in probe["frames"] if "pts_time" in f)
ok = True
for line in sys.stdin:
    at, pts = map(float, re.match(r"thumbnail at ([0-9.]+)s: pts=([0-9.]+)s", line).groups())
    want = max([k for k in keys if k <= start + at + 1e-6] or keys[:1])
    if abs(pts - want) > 0.002:
        print(f"thumbnail at {at:.3f}s: pts {pts:.3f}s, the keyframe is {want:.3f}s")
        ok = False
sys.exit(0 if ok else 1)' "${ref:-$file}" 2>&1)" || problems+=" keyframe"
  fi
  if [ -z "$problems" ]; then
    echo "PASS $name ($((SECONDS - start))s)"
  else
    echo "FAIL $name ($((SECONDS - start))s):$problems"
    grep -E '^(thumbnail|error)' <<<"$out" | sed 's/^/     /'
    sed 's/^/     /' <<<"$checked"
    print_reports "$out"
  fi
}

# audio NAME MEDIA [CHECK_ARGS]... -- CLI_ARGS: plays MEDIA with the volume
# up, records what the silent device output (--audio-dump, into
# $build/audio/NAME.wav) and passes if tool/audio_check.py finds no click
# in it (CHECK_ARGS: e.g. --max-gap MS where no silence belongs). The
# samples the CLI pulled (--audio-samples) are compared with the recording.
audio() {
  local name="$1" file="$2"; shift 2
  local wav="$build/audio/$name.wav" check=() out status checked problems="" start=$SECONDS
  mkdir -p "$build/audio"
  while [ "$1" != -- ]; do check+=("$1"); shift; done
  shift
  [ "${NO_HW:-0}" = 1 ] && set -- --no-hw "$@"
  out="$("$cli" --virtual-time --volume 1 --audio-dump "$wav" "$@" "$file" 2>&1)"
  status=$?
  out="${out//$'\r'/}"
  [ "$status" = 0 ] || problems+=" exit=$status"
  grep -Eq "$sanitizer_reports" <<<"$out" && problems+=" sanitizer-report"
  grep -q '^samples at_us=' <<<"$out" && check+=(--samples -)
  checked="$(python3 -I "$root/tool/audio_check.py" "$wav" ${check[@]+"${check[@]}"} <<<"$out" 2>&1)" ||
    problems+=" clicks"
  if [ -z "$problems" ]; then
    echo "PASS $name ($((SECONDS - start))s)"
  else
    echo "FAIL $name ($((SECONDS - start))s):$problems"
    grep -E '^(summary|error)' <<<"$out" | sed 's/^/     /'
    sed 's/^/     /' <<<"$checked"
    print_reports "$out"
  fi
}

# Most cases spend their time waiting for media to play in real time, using a
# few percent of a core, so they run JOBS at a time. Results print in order.
# `par` cases may overlap; `seq` cases wait for the running ones and run
# alone (shared network server, or timing that other load would disturb).
cores="$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)"
if [ "${TSAN:-0}" = 1 ]; then
  max_jobs="${JOBS:-$((cores / 4))}"
else
  max_jobs="${JOBS:-$((cores / 2))}"
fi
[ "$max_jobs" -ge 1 ] || max_jobs=1
results="$(mktemp -d)"
case_count=0
next_print=1
pids=()
print_done() {
  local file
  while :; do
    file="$results/$(printf %03d "$next_print")"
    [ -f "$file" ] || break
    cat "$file"
    next_print=$((next_print + 1))
  done
}
running_cases() {
  local pid alive=()
  for pid in ${pids[@]+"${pids[@]}"}; do
    kill -0 "$pid" 2>/dev/null && alive+=("$pid")
  done
  pids=(${alive[@]+"${alive[@]}"})
  echo "${#pids[@]}"
}
wait_cases() {
  [ "${#pids[@]}" -gt 0 ] && wait "${pids[@]}"
  pids=()
  print_done
}
selected() {
  [ -z "${ONLY:-}" ] && return 0
  local pattern patterns
  # Split on spaces without expanding the globs against the working
  # directory.
  read -ra patterns <<<"$ONLY"
  for pattern in "${patterns[@]}"; do
    # shellcheck disable=SC2053
    [[ "$1" == $pattern ]] && return 0
  done
  return 1
}
# Without FFmpeg: MP4, Matroska, WebM, MPEG-TS and HLS, with text/PNG subtitles.
plays_without_ffmpeg() {
  case "$1" in
    # DVB and VobSub need FFmpeg; IMSC PNG uses the shared reader.
    subtitle-dvb | subtitle-vobsub | artwork-id3) return 1 ;;
    audio-container-vorbis | seek-audio-container-vorbis) return 1 ;;
    avi-mpeg4 | seek-avi-mpeg4) [ "$windows" = 1 ] || return 1 ;;
    # Windows uses the Store AV1 extension; Apple needs newer hardware.
    av1-software | av1-mp4-software | av1-flv-software) [ "$windows" = 1 ] || return 1 ;;
    # Not media, in either build.
    error-format) return 0 ;;
  esac
  local arg
  for arg in "$@"; do
    [[ "$arg" == "$media"/* ]] || continue
    case "$arg" in
      *.mp4 | *.m4a | *.mkv | *.webm | *.ts | *.m2ts | *.m3u8 | *.mpd | \
      *.mp3 | *.flac | *.wav | *.aac | *.ogg | *.opus | *.flv | *.avi | *.mpg | *.vob) ;;
      *.wmv | *.asf) [ "$windows" = 1 ] || return 1 ;;
      *) return 1 ;;
    esac
    # VideoToolbox decodes VP9 only in hardware.
    [ "$windows" != 1 ] && [ "${NO_HW:-0}" = 1 ] && [[ "$arg" == *vp9* ]] && return 1
  done
  return 0
}
# par|seq check|expect NAME ...
run_case() {
  local mode="$1"; shift
  selected "$2" || return 0
  if [ "${NO_FFMPEG:-0}" = 1 ] && ! plays_without_ffmpeg "${@:2}"; then
    return 0
  fi
  case_count=$((case_count + 1))
  local file
  file="$results/$(printf %03d "$case_count")"
  if [ "$mode" = par ] && [ "$max_jobs" -gt 1 ]; then
    while [ "$(running_cases)" -ge "$max_jobs" ]; do
      print_done
      sleep 0.1
    done
    ("$@" >"$file.tmp" 2>&1; mv "$file.tmp" "$file") &
    pids+=($!)
  else
    wait_cases
    "$@" >"$file.tmp" 2>&1
    mv "$file.tmp" "$file"
  fi
  print_done
}
par() { run_case par "$@"; }
seq_() { run_case seq "$@"; }

par check h264          1 - -- "$media/h264_aac.mp4"
# Every frame from the start, not only from the first keyframe stss lists.
par expect stss-late "summary: state=ended .* decoded=120 " -- "$media/stss_late.mp4"
par check hevc10        1 - -- "$media/hevc10.mp4"
# VideoToolbox's VP9 hangs on the Intel Mac these run on: the player
# gives up on it after 4 s and decodes in software.
vp9_hw=1
[ "$(uname -sm)" = "Darwin x86_64" ] && vp9_hw=0
par check vp9           $vp9_hw - -- "$media/vp9_opus.webm"
par check vp9-mp4       $vp9_hw - -- "$media/vp9.mp4"
# The shipped FFmpeg decodes AV1 in software only with dav1d
# (tool/build_ffmpeg.sh).
if [ "${NO_FFMPEG:-0}:$windows" = 1:1 ] || [ -z "${FFMPEG_ROOT:-}" ] ||
  grep -q dav1d "$FFMPEG_ROOT/lib/pkgconfig/libavcodec.pc" 2>/dev/null; then
  par check av1-software  0 - -- --no-hw "$media/av1.mkv"
  par check av1-mp4-software 0 - -- --no-hw "$media/av1.mp4"
  par check av1-flv-software 0 - -- --no-hw "$media/av1_aac.flv"
fi
# Without FFmpeg on Apple, AV1 needs a hardware decoder (M3, A17 Pro):
# elsewhere the video track is off and the audio plays to the end.
[ "${NO_FFMPEG:-0}" = 1 ] && [ "$windows" != 1 ] &&
  par expect av1-videotoolbox "track 0: video av1 " "summary: state=ended position=10\.0" -- "$media/av1.mkv"
[ "${NO_FFMPEG:-0}" = 1 ] && [ "$windows" != 1 ] &&
  par expect av1-mp4-videotoolbox "track 0: video av1 " "summary: state=ended position=10\.0" -- "$media/av1.mp4"
if [ "${NO_FFMPEG:-0}" = 1 ] && [ "$windows" = 1 ]; then
  # Windows' Store extensions decode on the GPU or CPU, without FFmpeg.
  par check vp9-software 0 - -- --no-hw "$media/vp9_opus.webm"
  par check av1-mediafoundation 1 - -- "$media/av1.mkv"
  par check av1-mp4 1 - -- "$media/av1.mp4"
fi
par expect flac-mkv "track 1: audio flac .*selected=1" \
  "summary: state=ended .*audio_onset=" -- --volume 1 "$media/flac.mkv"
par expect flac-mp4 "track 1: audio flac .*selected=1" \
  "summary: state=ended .*audio_onset=" -- --volume 1 "$media/flac.mp4"
par expect flac24-mp4 "track 1: audio flac .*selected=1" \
  "summary: state=ended .*audio_onset=" -- --volume 1 "$media/flac24.mp4"
par expect ac3-mp4 "track 0: audio ac3 44100 Hz 1 ch " \
  "summary: state=ended .*audio_onset=-?0\.0[0-9]+s" -- --volume 1 "$media/ac3_audio.mp4"
par expect ac3-mkv "track 0: audio ac3 44100 Hz 1 ch " \
  "summary: state=ended .*audio_onset=-?0\.0[0-9]+s" -- --volume 1 "$media/ac3_audio.mkv"
# A/V sync: the tone plays at 1 s on the clock (audio_onset, from the
# silent device with the volume up), so priming is trimmed, in both builds
# (AudioToolbox decodes these without FFmpeg).
for onset in opus.webm mp3.mp4 aac.m4a; do
  par expect "av-sync-${onset%%.*}" "summary: state=ended .*audio_onset=(0\.99[89]|1\.00[0-2])" -- \
    --volume 1 "$media/onset_$onset"
done
# A seek reads from before the target what the decoder needs to output
# it after a flush: MP3's bit reservoir (silence for 40 to 70 ms without
# it), Opus's seek preroll (Android drops 80 ms). The audio before the
# target is cut, so the tone still starts at 1 s.
for onset in opus.mp4 mp3.mp4; do
  par expect "av-sync-seek-${onset%%.*}" "summary: state=ended .*audio_onset=(0\.99[89]|1\.00[0-2])" -- \
    --volume 1 --seek 0.98 --seek-after 0.1 "$media/onset_$onset"
done
# MP3 in MPEG-TS, which has nowhere to say the encoder's delay (MP3 files
# say it in their LAME header, MP4 in an edit list): 1105 samples late.
par expect mp3-ts "summary: state=ended .*audio_onset=1\.02[2-4]" -- --volume 1 "$media/onset_mp3.ts"
par check mp3-mp4       1 - -- "$media/mp3.mp4"
par check rotated       1 - -- "$media/rotated.mp4"
# -display_rotation is counter-clockwise; the library reports clockwise.
par expect rotation "track 0: video h264 1920x1080 rotation=270 " -- --seconds 1 "$media/rotated.mp4"
par check audio-only    - - -- "$media/audio_only.mp3"
for audio in mp3:audio_only.mp3 mp3-vbr:audio_vbr.mp3 flac:audio_only.flac \
  pcm:audio_pcm.wav float:audio_float.wav adts:audio_only.aac \
  opus:audio_opus.ogg vorbis:audio_vorbis.ogg ogg-flac:audio_flac.ogg; do
  kind="${audio%%:*}" file="$media/${audio#*:}"
  par expect "audio-container-$kind" "track 0: audio .*selected=1" \
    "summary: state=ended .*audio_onset=" -- --volume 1 "$file"
  par expect "seek-audio-container-$kind" "event: seek completed at 3\.000s" \
    "summary: state=ended .*audio_onset=.*seeks=1 " -- \
    --volume 1 --seek 3 --seek-after 1 "$file"
done
# Only Windows' own decoders play WMV, and the hosted Windows Server opens
# it but decodes nothing (NATIVE_WMV=0 there).
if [ "$windows" = 1 ] && [ "${NATIVE_WMV:-1}" = 1 ]; then
  par expect asf-wmv2 "track [0-9]+: video wmv2 .*selected=1" \
    "track [0-9]+: audio wmav2 .*selected=1" \
    "summary: state=ended .*rendered=[1-9][0-9]* .*audio_onset=" -- \
    --volume 1 "$media/wmv2_wma2.wmv"
  par expect seek-asf-wmv2 "event: seek completed at 3\.000s" "summary: state=ended .*seeks=1 " -- \
    --volume 1 --seek 3 --seek-after 1 "$media/wmv2_wma2.wmv"
fi
# Native MPEG-2 availability varies. A missing system decoder is an
# explicit skip; parse and FFmpeg playback remain covered on every host.
if [ "${NO_FFMPEG:-0}" != 1 ] || [ "$(uname)" = Darwin ] || [ "${NATIVE_MPEG2:-0}" = 1 ]; then
  for ps in mp3:mpeg2_mp3.mpg mp2:mpeg2_mp2.mpg ac3:mpeg2_ac3.vob; do
    name="${ps%%:*}" file="$media/${ps#*:}"
    par expect "mpegps-$name" "summary: state=ended .*rendered=[1-9][0-9]* .*audio_onset=" -- \
      --volume 1 "$file"
    par expect "seek-mpegps-$name" "event: seek completed at 3\.000s" \
      "summary: state=ended .*rendered=[1-9][0-9]* .*seeks=1 " -- \
      --volume 1 --seek 3 --seek-after 1 "$file"
  done
fi
for legacy in h264:h264_mp3.avi mpeg4:mpeg4_pcm.avi; do
  name="${legacy%%:*}" file="$media/${legacy#*:}"
  par expect "avi-$name" "summary: state=ended .*rendered=[1-9][0-9]* .*audio_onset=" -- \
    --volume 1 "$file"
  par expect "seek-avi-$name" "event: seek completed at 3\.000s" \
    "summary: state=ended .*rendered=[1-9][0-9]* .*seeks=1 " -- \
    --volume 1 --seek 3 --seek-after 1 "$file"
done
par expect flv-h264 "summary: state=ended .*rendered=[1-9][0-9]* .*audio_onset=" -- \
  --volume 1 "$media/h264_aac.flv"
par expect seek-flv-h264 "event: seek completed at 3\.000s" \
  "summary: state=ended .*rendered=[1-9][0-9]* .*seeks=1 " -- \
  --volume 1 --seek 3 --seek-after 1 "$media/h264_aac.flv"
par check flv-hevc      1 - -- "$media/hevc_aac.flv"
par check video-only    1 - -- "$media/video_only.mp4"
par expect video-short "summary: state=ended position=0\.100s .*rendered=3 dropped=0 .*backward_jumps=0 .* decoded=3 " -- \
  "$media/short_video.mp4"
par check ts-offset     1 - -- "$media/offset.ts"
par check ts-hevc10     1 - -- "$media/hevc10.ts"
par check no-hw-cpu     0 - -- --no-hw --cpu "$media/h264_aac.mp4"
# The video's frame rate and transfer function, for display mode
# matching: the container's (MP4's sample durations, Matroska's
# DefaultDuration), else measured from the frames (MPEG-TS).
par expect frame-rate-mp4 "summary: .* fps=30\.000 transfer=2$" -- --seconds 1 "$media/h264_aac.mp4"
par expect frame-rate-mkv "summary: .* fps=23\.976 transfer=2$" -- --seconds 1 "$media/ntsc_film.mkv"
par expect frame-rate-ts "summary: .* fps=23\.976 transfer=2$" -- --seconds 2 "$media/ntsc_film.ts"
# Without FFmpeg the transfer of HDR10 that only its VUI tags comes from
# the decoder: MediaCodec says it, VideoToolbox does not.
[ "${NO_FFMPEG:-0}" = 1 ] ||
  par expect frame-rate-hdr "summary: .* fps=30\.000 transfer=16$" -- --seconds 1 "$media/hdr_pq.mp4"
# 8-bit frames from HDR are tone-mapped, by VideoToolbox and by swscale.
par expect hdr-tonemap "center pixel: 1(7[5-9]|8[0-9]),1(7[5-9]|8[0-9]),1(7[5-9]|8[0-9])$" -- --cpu --seconds 1 \
  "$media/hdr_pq.mp4"
par expect hdr-tonemap-sw "hw=0 " "center pixel: 1(7[5-9]|8[0-9]),1(7[5-9]|8[0-9]),1(7[5-9]|8[0-9])$" -- --cpu \
  --no-hw --seconds 1 "$media/hdr_pq.mp4"
# Apple: VideoToolbox keeps HDR10 in 10-bit PQ buffers, even in software.
# With FFmpeg and hardware disabled, CPU frames are tone-mapped into BGRA.
if [ "$(uname)" = Darwin ]; then
  native_hdr="native frame: x420 transfer=SMPTE_ST_2084_PQ$"
  if [ "${NO_HW:-0}" = 1 ] && [ "${NO_FFMPEG:-0}" != 1 ]; then
    native_hdr="native frame: BGRA transfer=none$"
  fi
  par expect native-hdr "$native_hdr" "frame_type=64 " -- --native --seconds 1 "$media/hdr_pq.mp4"
fi
# Windows native HDR has a fixed, independently readable encoding even on
# an SDR monitor. MF can upload software output; FFmpeg's software path
# falls back to the accepted CPU type and tone maps it as before.
if [ "$windows" = 1 ]; then
  if [ "${NO_HW:-0}" != 1 ] || [ "${NO_FFMPEG:-0}" = 1 ]; then
    par expect d3d11-hdr-pq "frame_type=128 " \
      "native frame: R10G10B10A2 transfer=16 primaries=9 rgb10=" \
      "center pixel: 12[6-9],12[6-9],12[6-9]$" -- --d3d11-hdr --seconds 1.1 "$media/hdr_pq.mp4"
    par expect d3d11-hdr-hlg "frame_type=128 " \
      "native frame: R10G10B10A2 transfer=16 primaries=9 rgb10=" \
      "center pixel: 11[0-5],11[0-5],11[0-5]$" -- --d3d11-hdr --seconds 1.1 "$media/hdr_hlg.mp4"
  fi
  sw_hdr_type=1
  sw_hdr_gray="1(7[5-9]|8[0-9])"
  sdr_type=16
  if [ "${NO_FFMPEG:-0}" = 1 ]; then
    sw_hdr_type=128
    sw_hdr_gray="12[6-9]"
  elif [ "${NO_HW:-0}" = 1 ]; then
    sdr_type=1
  fi
  par expect d3d11-hdr-sw "frame_type=$sw_hdr_type " "hw=0 " \
    "center pixel: $sw_hdr_gray,$sw_hdr_gray,$sw_hdr_gray$" -- \
    --no-hw --d3d11-hdr --seconds 1.1 "$media/hdr_pq.mp4"
  par expect d3d11-hdr-sdr "frame_type=$sdr_type " -- \
    --d3d11-hdr --seconds 1.1 "$media/h264_aac.mp4"
  par frames frame-d3d11-hdr-sdr "$media/h264_aac.mp4" 1 -- \
    --d3d11-hdr --seconds 1.1
  par expect d3d11-sdr-compat "frame_type=$sdr_type " \
    "center pixel: 1(7[5-9]|8[0-9]),1(7[5-9]|8[0-9]),1(7[5-9]|8[0-9])$" -- \
    --d3d11 --seconds 1.1 "$media/hdr_pq.mp4"
fi
# Frames by pixels, against FFmpeg's decode of the same pts: each frame
# path (CVPixelBuffer BGRA on Apple, RGBA elsewhere; --cpu; software
# decoding; Apple's --native buffers converted by VideoToolbox), 10-bit,
# rotation and HDR tone mapping (a flat PQ gray: VideoToolbox maps bright
# colors differently from swscale, which the reference uses). The test
# media has no color tags, so these also check the library's convention:
# BT.709 above 576 lines, BT.601 at or below.
par frames frame-flv "$media/h264_aac.flv" 1.5 3.5 -- --seconds 3.6
par frames frame-avi "$media/h264_mp3.avi" 1.5 3.5 -- --seconds 3.6
# Both native and FFmpeg software conversion preserve MPEG-2 chroma.
if [ "${NO_FFMPEG:-0}" != 1 ] || [ "$(uname)" = Darwin ] || [ "${NATIVE_MPEG2:-0}" = 1 ]; then
  par frames frame-mpegps "$media/mpeg2_mp2.mpg" 1.5 3.5 -- --seconds 3.6
fi
par frames frame-h264 "$media/h264_aac.mp4" 0.5 1.5 -- --seconds 1.6
par frames frame-h264-cpu "$media/h264_aac.mp4" 1 -- --cpu --seconds 1.1
par frames frame-h264-sw "$media/h264_aac.mp4" 1 -- --no-hw --cpu --seconds 1.1
par frames frame-hevc10 "$media/hevc10.mp4" 1 -- --seconds 1.1
par frames frame-rotated "$media/rotated.mp4" 1 -- --seconds 1.1
par frames frame-hdr "$media/hdr_pq.mp4" 1 -- --seconds 1.1
# Software HDR conversion must agree on colored pixels, too. These fail
# when swscale converts directly into an 8-bit destination before mapping.
if [ "${NO_FFMPEG:-0}" != 1 ]; then
  par frames frame-hdr-colors-sw "$media/hdr_pq_colors.mp4" 1 -- --no-hw --cpu --seconds 1.1
  par frames frame-hdr-highlights-sw "$media/hdr_pq_highlights.mp4" 1 -- --no-hw --cpu --seconds 1.1
  par frames frame-hlg-colors-sw "$media/hdr_hlg_colors.mp4" 1 -- --no-hw --cpu --seconds 1.1
fi
# VideoToolbox maps HLG darker than swscale (roadmap): elsewhere it
# matches.
[ "$(uname)" = Darwin ] || par frames frame-hlg "$media/hdr_hlg.mp4" 1 -- --seconds 1.1
par frames frame-sd "$media/rendition_640x360.ts" 1 -- --seconds 1.1
par frames frame-sd-sw "$media/rendition_640x360.ts" 1 -- --no-hw --cpu --seconds 1.1
par frames frame-bt601 "$media/h264_bt601.mp4" 1 -- --seconds 1.1
par frames frame-bt601-sw "$media/h264_bt601.mp4" 1 -- --no-hw --cpu --seconds 1.1
# Display times from the pictures, also after a seek.
# Thumbnails (lychee_thumbnailer): the keyframe at or before a position,
# or (exact) the frame showing there, upright and scaled, with the same
# demuxer kept open across requests.
par thumbs thumbnail-mp4 "$media/keyframes.mp4" 0.2 2.5 3.9 1.5 --
par thumbs thumbnail-exact "$media/keyframes.mp4" 1.5 2.5 0.5 -- --thumbnail-exact
par thumbs thumbnail-exact-long-gop "$media/thumbnail_exact_long_gop.mp4" 25.009 27.990 0.009 -- --thumbnail-exact
par expect thumbnail-exact-past-end "thumbnail at 28\.001s: none" "<=0 ^snapshot" -- \
  --thumbnail-exact --thumbnail "28.001:$build/thumbnail-past-end.ppm" "$media/thumbnail_exact_long_gop.mp4"
par thumbs thumbnail-rotated "$media/rotated.mp4" 1 9 --
par thumbs thumbnail-mkv "$media/h264_aac.mkv" 1 9 --
ref="$media/keyframes.mp4" par frames frame-no-ctts "$media/no_ctts.mp4" 1 2.5 -- --seconds 2.6
ref="$media/keyframes.mp4" par frames frame-no-ctts-sw "$media/no_ctts.mp4" 1 -- --no-hw --cpu --seconds 1.1
ref="$media/keyframes.mp4" par frames frame-no-ctts-seek "$media/no_ctts.mp4" 0.5 -- --seek 2.2 --seconds 0.6
if [ "$(uname)" = Darwin ]; then
  par frames frame-h264-native "$media/h264_aac.mp4" 1 -- --native --seconds 1.1
  par frames frame-hevc10-native "$media/hevc10.mp4" 1 -- --native --seconds 1.1
  par frames frame-hdr-native "$media/hdr_pq.mp4" 1 -- --native --seconds 1.1
fi
# The thresholds still tell the frame from the one before and after, a
# wrong turn or size, black, and BT.601 read as BT.709.
self_test=1 par frames frame-check-self-test "$media/rotated.mp4" 1 -- --seconds 1.1
# Reading hardware frames back into CPU memory costs ~50 ms a frame on macOS
# (far more under TSan); a second of video covers the conversion.
par expect rgba "frame_type=4 " "rendered=2[0-9] dropped=0 " -- --rgba --seconds 1 "$media/hevc10.mp4"
par expect no-hw-rgba "frame_type=4 " "state=ended" -- --no-hw --rgba "$media/h264_aac.mp4"
# Cadence: 30, 24 and 60 fps at 60 Hz with jittered vsync timestamps (callers
# that only know when they woke up), and refresh rates other than 60 Hz.
par check cadence-30fps 1 - -- --vsync-jitter 4000 "$media/h264_aac.mp4"
par check cadence-24fps 1 - -- --vsync-jitter 4000 "$media/hevc10.mp4"
par check cadence-60fps 1 - -- --vsync-jitter 4000 "$media/video_only.mp4"
par check cadence-50hz  1 - -- --refresh 50 --vsync-jitter 1000 "$media/hevc10.mp4"
par check cadence-144hz 1 - -- --refresh 144 --vsync-jitter 1000 "$media/video_only.mp4"
par check seek-forward  1 7.500 -- --seek 7.5 --seek-after 2 "$media/h264_aac.mp4"
par check seek-backward 1 1.000 -- --seek 1 --seek-after 5 "$media/hevc10.mp4"
par check seek-near-end 1 11.900 -- --seek 11.9 --seek-after 1 "$media/h264_aac.mp4"
par check seek-past-end 1 - -- --seek 30 --seek-after 1 "$media/offset.ts"
par check seek-vp9      $vp9_hw 7.500 -- --seek 7.5 --seek-after 2 "$media/vp9_opus.webm"
# Matroska seeks through the Cues, by bisecting on clusters without them,
# and in clusters of unknown size.
par check seek-mkv      1 7.500 -- --seek 7.5 --seek-after 2 "$media/h264_aac.mkv"
par check seek-mkv-no-cues 1 1.000 -- --seek 1 --seek-after 5 "$media/mkv_no_cues.mkv"
par check seek-mkv-no-cues-ahead 1 7.500 -- --seek 7.5 --seek-after 1 "$media/mkv_no_cues.mkv"
par check seek-mkv-unknown-sizes 1 7.500 -- --seek 7.5 --seek-after 2 "$media/mkv_unknown_sizes.mkv"
# MPEG-TS seeks to the keyframe before the target (8.33 s apart here) and
# lands on the target frame (10 s offset + start 1.377 s + 7.5 s): by
# bisection in the own demuxer, by reading on from before it with
# FFmpeg's, whose own seek lands on a packet, not a keyframe.
par check seek-ts           1 18.867 -- --seek 7.5 --seek-after 2 "$media/offset.ts"
par check seek-ts-backward  1 12.367 -- --seek 1 --seek-after 5 "$media/offset.ts"
par check seek-ts-hevc10    1 7.442 -- --seek 6 --seek-after 2 "$media/hevc10.ts"
# Into the second rendition.
par check seek-ts-rendition 1 5.433 -- --seek 4 --seek-after 1 "$media/resolution_change.ts"
# Timestamps that start over midway: the second run follows the first
# (TsTimeline), and seeks land on either side. FFmpeg's demuxer, which
# reads TS on Windows and Android, does not join them (roadmap).
if [ "$own_ts" = 1 ]; then
  par expect ts-timestamp-reset "summary: state=ended position=6\.029s .*rendered=180 dropped=0 glitches=0 " -- \
    "$media/ts_timestamp_reset.ts"
  par check seek-ts-reset 1 6.233 -- --seek 4.8 --seek-after 1 "$media/ts_timestamp_reset.ts"
  par check seek-ts-reset-backward 1 2.933 -- --seek 1.5 --seek-after 5 "$media/ts_timestamp_reset.ts"
  par expect ts-reset-audio-first "duration 41330667 us" \
    "summary: state=ended position=41\.331s .*dropped=0 .*max_drift=([0-9]|1[0-9])\.[0-9]ms " -- \
    "$media/ts_reset_audio_first.ts"
  # Into the short run and the one after it.
  par check seek-ts-reset-short 1 21.988 -- --seek 20.6 --seek-after 1 "$media/ts_reset_audio_first.ts"
  par check seek-ts-reset-third 1 31.388 -- --seek 30 --seek-after 1 "$media/ts_reset_audio_first.ts"
  par expect ts-jump-ahead "duration 6029333 us" \
    "summary: state=ended position=6\.029s .*rendered=180 dropped=0 glitches=0 " -- "$media/ts_jump_ahead.ts"
  par check seek-ts-jump 1 6.233 -- --seek 4.8 --seek-after 1 "$media/ts_jump_ahead.ts"
  par check seek-ts-jump-backward 1 2.933 -- --seek 1.5 --seek-after 5 "$media/ts_jump_ahead.ts"
fi
# The own demuxer supplies AC-3 to FFmpeg or the system decoder. LATM
# still needs FFmpeg's demuxer and decoder.
if [ "$own_ts" = 1 ]; then
  par expect ts-ac3 "<=0 the fallback opens it" "track 1: audio ac3 44100 Hz 1 ch " \
    "summary: state=ended position=4\.1[0-9]{2}s .*rendered=122 " -- "$media/ac3.ts"
fi
if [ "${NO_FFMPEG:-0}" != 1 ] && [ "$own_ts" = 1 ]; then
  par expect ts-fallback "mpegts: stream type 0x11 not supported; the fallback opens it" \
    "track 1: audio aac_latm " "summary: state=ended position=4\.(09[0-9]|1[0-9]{2})s .*rendered=122 .*glitches=0 " -- \
    "$media/latm.ts"
fi
par expect loop-ts "video size 640x360" "loops=1" "summary:.*backward_jumps=0 " "<=0 event: state (ended|buffering)" -- \
  --loop --seconds 9 "$media/resolution_change.ts"
par check seek-audio    - - -- --seek 3 --seek-after 1 "$media/audio_only.mp3"
par expect audio-drain "audio tail: ended [0-9]{1,5} us after playout" \
  "summary: state=ended position=8\.000s" -- "$media/audio_float.wav"
# Pause just before the buffered tail plays. The CLI exits on ENDED, so
# the resume must still happen at the paused position, with no rewind.
# Virtual time ticks in exact 2 ms steps (--refresh 500) so the pause lands
# inside the tail deterministically even on loaded CI runners.
par expect audio-pause-drain "^pause at 7\.9[0-9]{2}s$" \
  "^play at 7\.9[0-9]{2}s$" "event: playing 0" "event: state ended" \
  "<=0 seek to 0 us" "summary: state=ended position=8\.000s .*seeks=1 " -- \
  --refresh 500 --start 7 --pause 0.984 0.35 --seconds 2.5 \
  "$media/audio_float.wav"

# Playback rate. Drift (position vs. wall clock times the rate) stays small
# only if both the clock and the WSOLA output follow the rate.
small_drift="max_drift=([0-9]|[1-9][0-9]|1[0-4][0-9])\.[0-9]ms"
# Under 20 ms: no stall on top of what the clock already does.
no_drift="max_drift=([0-9]|1[0-9])\.[0-9]ms"
few_glitches="summary:.*glitches=[0-3] "
if [ "${TSAN:-0}" = 1 ]; then
  # An unoptimized ThreadSanitizer build cannot run WSOLA in real time:
  # audio falls behind, so only races and the end state are checked.
  small_drift="max_drift="
  no_drift="max_drift="
  few_glitches="glitches="
fi
par expect rate-2x "summary: state=ended" "summary:.*dropped=[0-3] " "$few_glitches" "$small_drift" -- \
  --rate 2 "$media/h264_aac.mp4"
par expect rate-half "summary: state=ended" "summary:.*dropped=[0-3] " "$few_glitches" "$small_drift" -- \
  --rate 0.5 "$media/loop.mp4"
par expect rate-change "rate -> 1.50" "summary: state=ended" "summary:.*glitches=[0-5] " "$small_drift" -- \
  --rate 1.5 --rate-after 2 "$media/h264_aac.mp4"
par expect rate-audio-only "summary: state=ended" "$small_drift" -- --rate 2 "$media/audio_only.mp3"
for rates in '0.5 4' '4 0.5'; do
  read -r from to <<<"$rates"
  par expect "rate-change-${from}x-to-${to}x" "rate -> $to" \
    "summary: state=ended" "$small_drift" "rate_step_error=[0-3]\.[0-9]ms" -- \
    --initial-rate "$from" --rate "$to" --rate-after 1.5 "$media/audio_float.wav"
done
par expect rate-video-only "summary: state=ended" "$few_glitches" "$small_drift" -- \
  --rate 2 "$media/video_only.mp4"
# What the device outputs around a seek, a pause, a rate change, a track
# switch, a stop and a loop: a waveform cut or started mid-cycle clicks
# (tool/audio_check.py). All but the loop fade out and in; a loop joins
# the passes without a gap. Every case ends with a stop: the CLI records
# until after the player is destroyed.
par audio audio-seek "$media/h264_aac.mp4" -- --seconds 4 --seek 5.237 --seek-after 1
par audio audio-pause "$media/h264_aac.mp4" -- --seconds 3 --pause 1 0.5
par audio audio-loop "$media/loop.mp4" --max-gap 1 -- --loop --seconds 8
# Containers without an edit list, where AAC's priming starts every pass
# (MPEG-TS, Matroska); Opus whose Duration counts its padding and whose
# block times are rounded to milliseconds (WebM); 44.1 kHz resampled to
# 48 kHz, which must give the resampler's tail back at the end (MP3,
# FLAC).
par audio audio-loop-mkv "$media/h264_aac.mkv" --max-gap 1 -- --loop --seconds 14
par audio audio-loop-ts "$media/keyframes.ts" --max-gap 1 -- --loop --seconds 14
par audio audio-loop-webm "$media/vp9_opus.webm" --max-gap 1 -- --loop --seconds 12
par audio audio-loop-mp3 "$media/audio_only.mp3" --max-gap 1 -- --loop --seconds 10
par audio audio-loop-flac "$media/flac.mkv" --max-gap 1 -- --loop --seconds 7
par audio audio-rate "$media/h264_aac.mp4" -- --seconds 4 --rate 1.5 --rate-after 1
par audio audio-seek-mkv "$media/h264_aac.mkv" -- --seconds 4 --seek 5.237 --seek-after 1
par audio audio-seek-ts "$media/keyframes.ts" -- --seconds 4 --seek 5.237 --seek-after 1
par audio audio-seek-fmp4 "$media/frag.mp4" -- --seconds 4 --seek 5.237 --seek-after 1
par audio audio-track "$media/tracks.mkv" -- --seconds 3 --select audio:2 --select-after 1
par audio audio-stop "$media/h264_aac.mp4" -- --seconds 1.5
# The mono AAC decodes to a peak of 0.19 (the sine's 1/8 plus the
# codec's overshoot), which FFmpeg's backend upmixes to 0.13 per channel
# and the others to 0.19 (roadmap, Known defects): +24 dB would clip
# either, so the limit holds it at full scale (known from the decoded
# audio), and a given peak of 0.25 at 4 times that, 0.53 or 0.76. Steps
# grow with the gain. The pulls (the first starts recording) match what
# was played.
par audio audio-gain "$media/h264_aac.mp4" --threshold 0.04 --min-peak 0.95 --max-peak 1 -- \
  --seconds 3 --gain 24 --audio-samples 1:256 --audio-samples 1.5:2048 --audio-samples 2.5:4096
par audio audio-gain-peak "$media/h264_aac.mp4" --threshold 0.02 --min-peak 0.45 --max-peak 0.85 -- \
  --seconds 2 --gain 24:0.25
# Down to silence and back without a click; pulled during the fade.
par audio audio-fade "$media/h264_aac.mp4" --expect-gap 300 -- --seconds 3.5 \
  --fade 1:0:500 --fade 2.2:1:300 --audio-samples 0.5:256 --audio-samples 1.3:1024
par audio audio-switch "$media/h264_aac.mp4" -- --seconds 4 --switch-after 1 "$media/h264_aac.mkv"
# The next item joined without a gap: the sine runs on through the join.
par audio audio-next "$media/loop.mp4" --max-gap 1 -- --next "$media/loop.mp4"
# Looping: back to the start without ENDED or BUFFERING, and without
# stopping: a frame held too long at the jump is a glitch.
par expect loop "summary: state=ready" "loops=2" "summary:.*backward_jumps=0 " "summary:.*glitches=0 " \
  "<=0 event: state (ended|buffering)" -- --loop --seconds 8 "$media/loop.mp4"
# Looping off after the read has wrapped: ends with the pass playing, with
# none of the next one shown (90 frames).
par expect loop-off "summary: state=ended position=3\.000s .*pulled=90 " "summary:.*backward_jumps=0 " \
  "summary:.*loops=0 " -- --loop --loop-off-after 2 --seconds 8 "$media/loop.mp4"
# A second open on the same player, while playing and while still loading.
par expect reopen "open -> " "<=0 event: state error" "video size 1280x720" "summary: state=ended position=8.000s" -- \
  --open-after 2 "$media/video_only.mp4" "$media/h264_aac.mp4"
par expect reopen-loading "open -> " "<=0 event: state error" "summary: state=ended position=8.000s" -- \
  --open-after 0 "$media/video_only.mp4" "$media/hevc10.mp4"
# A start position: a seek while loading. Nothing before it is shown or
# heard; past the end it ends at once.
par expect start "first frame: pts=5\.500s position=5\.5" "seek completed at 5\.500s" \
  "summary: state=ended .*backward_jumps=0 .*audio_onset=5\.5[0-9]*s" -- --volume 1 --start 5.5 "$media/h264_aac.mp4"
par expect start-past-end "seek completed at 12\.000s" "summary: state=ended position=12\.000s .*pulled=0 " -- \
  --start 50 "$media/h264_aac.mp4"
# A source switch to the same content in another container: buffering
# rather than idle or loading, the position never going back, and no
# frame from before the one on screen.
par expect switch "switch at 2\.[0-9]+s -> .*result=0 state=buffering" \
  "switch from 2\.[0-9]+s: ready at .* early_frames=0 position_dips=0" "<=1 event: state loading" \
  "<=0 event: state (idle|error)" "summary: state=ended position=12\.023s .*backward_jumps=0 " -- \
  --switch-after 2 "$media/h264_aac.mkv" "$media/h264_aac.mp4"
# Closing: idle at once, with no frame handed out, then the same player
# opens again.
par expect close "close at 2\.[0-9]+s: result=0 state=idle position=0\.000s frame=0" \
  "event: state idle" "open -> " "<=0 event: state error" "summary: state=ended position=12\.000s" -- \
  --close-after 2 "$media/h264_aac.mp4"
# The next item (lychee_player_set_next()). Where its tracks continue the
# ones playing, it joins without a gap: no BUFFERING, one ENDED (its own),
# and the drift stays within a vsync across the join. Otherwise the
# player switches to it at the end. A seek before it starts plays on in
# the item playing, and it joins again; unset before it starts, the item
# playing ends. It joins where the tracks end (as a loop's pass does),
# which the FFmpeg-free MP4 reader's rounding puts a microsecond before
# the container's 3 s.
par expect next "the next item .* joins at (2999|3000) ms" "event: item changed, gapless 1" \
  "<=0 event: state buffering" "<=1 event: state ended" \
  "summary: state=ended position=3\.000s .*rendered=180 dropped=0 glitches=0 backward_jumps=0 .*max_drift=1?[0-9]\.[0-9]ms " -- \
  --next "$media/loop.mp4" "$media/loop.mp4"
par expect next-switch "the next item .* switches at the end: another video format" \
  "event: item changed, gapless 0" "<=1 event: state ended" "<=0 event: state error" \
  "summary: state=ended position=10\.000s .*glitches=0 backward_jumps=0 " -- \
  --next "$media/hevc10.mp4" "$media/h264_aac.mp4"
if [ "${NO_FFMPEG:-0}" != 1 ] && [ -z "${FFMPEG_ROOT:-}" ]; then
  par expect next-audio-codec "event: item changed, gapless 0" \
    "decoder opened for pcm_mulaw" "summary: state=ended position=2\.000s" -- \
    --next "$media/mulaw.au" "$media/alaw.au"
fi
par expect next-vbr-opus "event: item changed, gapless 1" "summary: state=ended" -- \
  --next "$media/vbr_opus_96k.mp4" "$media/vbr_opus_48k.mp4"
if [ "$own_ts" = 1 ]; then
  par expect next-switch-variants "event: item changed, gapless 0" \
    "variant 1: 5000000 bit/s" "select variant 0 at 2\..*: accepted" \
    "summary: state=ended .* variant=800kbit/s" -- \
    --next "$media/hls/master.m3u8" --variant 0@5 "$media/loop.mp4"
  # The same video in a media playlist and a master joins without a gap.
  # Only the item on screen exposes the master and its pre-read variant.
  par expect next-gapless-variants "event: item changed, gapless 1" \
    "select variant 0 at 11\..*: rejected" "variant 1: 5000000 bit/s" \
    "variant playing: 1 \(5000000 bit/s\) at 0\." "select variant 0 at 2\..*: accepted" \
    "summary: state=ended .* variant=800kbit/s" -- \
    --next "$media/hls/master.m3u8" --variant 0@11 --variant 0@14 "$media/hls/index.m3u8"
  par expect next-leave-variants "event: item changed, gapless 1" \
    "select variant 1 at 11\..*: accepted" "select variant 0 at 2\..*: rejected" \
    "summary: state=ended .* variant=0kbit/s" -- \
    --next "$media/hls/index.m3u8" --variant 1@11 --variant 0@14 "$media/hls/master.m3u8"
  # A pin still belongs to the old master while the next one reads ahead.
  # The bitrate cap belongs to the player and applies to later segments.
  par expect next-variant-policy "select variant 1 at 11\..*: accepted" \
    "max bitrate 1000000 at 11\." "event: item changed, gapless 1" \
    "variant playing: 0 \(800000 bit/s\)" "summary: state=ended .* variant=800kbit/s" -- \
    --next "$media/hls/master.m3u8" --variant 1@11 --max-bitrate 1000000@11.5 "$media/hls/master.m3u8"
fi
par expect next-seek "taking back the next item" "joins at the end again" "event: seek completed at 0\.500s" \
  "event: item changed, gapless 1" "summary: state=ended position=3\.000s .*backward_jumps=0 " -- \
  --next "$media/loop.mp4" --seek 0.5 --seek-after 1.5 "$media/loop.mp4"
par expect next-clear "next cleared at 1\.[0-9]+s: result=0" "<=0 joins at the end again" \
  "<=0 event: item changed" "summary: state=ended position=3\.000s .*backward_jumps=0 " -- \
  --next "$media/loop.mp4" --clear-next-after 1 "$media/loop.mp4"
# Track selection keeps the position.
par expect track-audio "select audio 2 at [0-9.]+s: accepted" "track 2: audio .* lang=fre title=French selected=1" \
  "track switch: resumed [+-]0\.[0-2][0-9]{2}s" "summary: state=ended.* backward_jumps=0 " -- --select audio:2 "$media/tracks.mkv"
# Switching back before the first switch ran cancels it, and playback
# goes on.
par expect track-cancel "select audio 1 at [0-9.]+s: accepted" "track 1: audio .* selected=1" \
  "summary: state=ended position=8\.[0-9]{3}s" -- --select audio:2 --select audio:1 "$media/tracks.mkv"
for kind in mp4 fmp4; do
  par expect "$kind-default-audio" "track 1: audio .* lang=fre title= selected=1 default" \
    "select audio 0 at [0-9.]+s: accepted" "track 0: audio .* lang=eng title= selected=1" \
    "summary: state=ended position=8\.[0-9]{3}s .*audio_onset=" -- \
    --volume 1 --select audio:0@2 "$media/${kind}_default_audio.mp4"
done
if [ "${NO_FFMPEG:-0}" = 1 ]; then
  par expect mp4-unsupported-default-audio "track 0: audio .* lang=eng title= selected=1" \
    "track 1: audio ec-3 .* selected=0 default" "summary: state=ended .*audio_onset=" -- \
    --volume 1 "$media/mp4_unsupported_default_audio.mp4"
fi
# Separate audio inputs (lychee_open_options.audio_urls) are audio
# tracks after the video file's own: the first plays by default, a track
# switch moves to the other file, and seeks reach every file.
separate=(--volume 1 --audio "$media/separate_audio_eng.m4a" --audio "$media/separate_audio_fre.m4a")
par expect separate-audio "track 1: audio aac 48000 Hz 1 ch lang=eng title= selected=1 default" \
  "track 2: audio aac 44100 Hz 1 ch lang=fre title= selected=0 bitrate" \
  "summary: state=ended position=8\.000s .*glitches=0 backward_jumps=0 .*audio_onset=" -- \
  "${separate[@]}" "$media/separate_video.mp4"
par expect separate-audio-switch "select audio 2 at [0-9.]+s: accepted" \
  "track 2: audio .* lang=fre title= selected=1" "track switch: resumed [+-]0\.[0-2][0-9]{2}s" \
  "summary: state=ended position=8\.000s .*backward_jumps=0 " -- \
  "${separate[@]}" --select audio:2 --select-after 2 "$media/separate_video.mp4"
par expect separate-audio-seek "event: seek completed at 5\.000s" \
  "summary: state=ended position=8\.000s .*backward_jumps=0 .*first_pts_after_seek=5\.0[0-9]{2}s .*seeks=1 " -- \
  "${separate[@]}" --select audio:2 --seek 5 --seek-after 1 "$media/separate_video.mp4"
# A next item with the same separate audio joins without a gap.
par expect separate-audio-next "event: item changed, gapless 1" "<=0 event: state error" \
  "summary: state=ended position=8\.000s .*backward_jumps=0 " -- \
  --audio "$media/separate_audio_eng.m4a" --next "$media/separate_video.mp4" \
  --next-audio "$media/separate_audio_eng.m4a" "$media/separate_video.mp4"
exits=1 par expect separate-audio-missing "state=error" "no/such\.m4a" -- \
  --audio "$media/no/such.m4a" "$media/separate_video.mp4"
# MPEG-DASH through the own reader, in every build that has the own
# demuxers: video Representations are variants, audio AdaptationSets
# audio tracks (lang, Label, Role), a WebVTT sidecar a subtitle track.
if [ "$own_ts" = 1 ]; then
  par expect dash-timeline "variant 0: 1500000 bit/s 1280x720 fps=30\.000 codecs=avc1\.64001f track=0" \
    "variant 1: 400000 bit/s 640x360 .* track=0" "track 1: audio aac 48000 Hz 1 ch lang=eng .*selected=1" \
    "track 2: audio aac 48000 Hz 1 ch lang=fre .*selected=0" \
    "summary: state=ended position=12\.000s .*pulled=360 .*glitches=0 backward_jumps=0 .*audio_onset=" -- \
    --volume 1 "$media/dash/timeline.mpd"
  par expect dash-audio-switch "select audio 2 at [0-9.]+s: accepted" "track 2: audio .* lang=fre .*selected=1" \
    "track switch: resumed [+-]0\.[0-2][0-9]{2}s" "summary: state=ended position=12\.000s .*backward_jumps=0 " -- \
    --volume 1 --select audio:2@3 "$media/dash/timeline.mpd"
  for kind in timeline number list base; do
    par expect "dash-seek-$kind" "event: seek completed at 7\.000s" \
      "summary: state=ended position=12\.000s .*backward_jumps=0 .*first_pts_after_seek=7\.000s .*seeks=1 " -- \
      --volume 1 --seek 7 --seek-after 3 "$media/dash/$kind.mpd"
  done
  for repeat in 2 -1; do
    par expect "dash-offset-repeat-$repeat" "event: media info, duration 6\.000s" \
      "summary: state=ended position=6\.000s .*rendered=180 .*backward_jumps=0 " -- \
      "$media/dash/offset-$repeat.mpd"
    # The frame PTS is on the source timeline, 2 s ahead of the position.
    par expect "dash-offset-seek-$repeat" "event: seek completed at 5\.000s" \
      "summary: state=ended position=6\.000s .*first_pts_after_seek=7\.000s .*seeks=1 " -- \
      --seek 5 --seek-after 1 "$media/dash/offset-$repeat.mpd"
  done
  # A variant pinned plays from a later segment on; on the virtual clock
  # the read is ahead by up to a few segments.
  par expect dash-variant "select variant 1 at 1\.[0-9]{3}s: accepted" \
    "variant playing: 1 \(400000 bit/s\) at [2-9]\." "video size 640x360" \
    "summary: state=ended position=12\.000s .*backward_jumps=0 .* variant=400kbit/s" -- \
    --variant 1@1 "$media/dash/timeline.mpd"
  par expect dash-max-bitrate "variant playing: 1 \(400000 bit/s\) at 0\." "<=0 variant playing: 0" \
    "summary: state=ended position=12\.000s .*backward_jumps=0 .* variant=400kbit/s" -- \
    --max-bitrate 1000000 "$media/dash/number.mpd"
  par expect dash-segment-base "track 1: audio aac 48000 Hz 1 ch lang=en title=Director selected=0 role=commentary" \
    "track 2: audio aac 48000 Hz 1 ch lang=fr title= selected=1 default" "track 3: subtitle webvtt lang=en" \
    "subtitle at 1\.[0-9]{3}s: Hello vtt" "subtitle at 2\.[5-6][0-9]{2}s: \(none\)" \
    "summary: state=ended position=12\.000s .*backward_jumps=0 " -- --select subtitle:3@0.5 "$media/dash/base.mpd"
fi
par expect track-no-video "select video -1 at [0-9.]+s: accepted" "video size 0x0" "track switch: resumed [+-]0\.[0-2]" \
  "summary: state=ended position=8\.[0-9]{3}s decoder=none" -- --select video:-1 "$media/tracks.mkv"
par expect track-subtitle "select subtitle 4 .*: accepted" "select video 1 .*: rejected" \
  "subtitle at [0-9.]+s: Bonjour le monde" "<=0 subtitle at [0-9.]+s: Hello world" -- \
  --select subtitle:4 --select video:1 --select-after 0.5 "$media/tracks.mkv"
# What the container says about each track (lychee_track_info's
# is_default, forced, role, bitrate), from the own demuxers and FFmpeg's.
par expect track-roles-mkv "track 1: audio .* selected=1 default bitrate=128000$" \
  "track 2: audio .* selected=0 role=commentary$" "track 3: audio .* selected=0 role=description$" \
  "track 4: subtitle subrip .*selected=1 forced$" "track 5: subtitle subrip .*selected=0 role=hearing-impaired$" \
  -- --seconds 0.5 "$media/roles.mkv"
par expect track-roles-mp4 "track 0: video .* default bitrate=5[0-9]{6}$" "track 1: audio .* default bitrate=12[0-9]{4}$" \
  "track 2: audio .* role=commentary bitrate=[0-9]+$" "track 3: audio .* role=description bitrate=[0-9]+$" \
  "track 4: subtitle mov_text .* forced bitrate=[0-9]+$" "track 5: subtitle mov_text .* role=hearing-impaired bitrate=" \
  -- --seconds 0.5 "$media/roles.mp4"
par expect track-roles-ts "track 2: audio .* selected=0 role=hearing-impaired$" "<=0 role=commentary" \
  -- --seconds 0.5 "$media/roles.ts"
# Audio only (video_frame_types 0): the video track is listed but never
# decoded or selectable.
# Without the longer track the file ends with the shorter one, and is not
# cut short.
par expect audio-only-shorter "<=0 error" "summary: state=ended" -- \
  --audio-only "$media/uneven.mp4"
par expect track-off-longer "<=0 error" "summary: state=ended" -- \
  --select video:-1 --select-after 0.5 "$media/uneven.mp4"
par expect audio-only-config "track 0: video .* selected=0" "select video 0 .*: rejected" \
  "summary: state=ended position=12\.000s decoder=none .*pulled=0 .*frame_type=0 " -- \
  --audio-only --select video:0 --select-after 1 "$media/h264_aac.mp4"
# A hardware decoder failing midway (a GPU reset) is rebuilt at the
# position: in hardware the first time, in software after that.
if [ "${NO_HW:-0}" != 1 ]; then
  hw_fail=2
  hw_fail_no_sw=2
  if [ "${NO_FFMPEG:-0}" != 1 ]; then
    [ "$(uname)" = Darwin ] && hw_fail=3
    if [ "$(uname)" = Darwin ] || [ "$windows" = 1 ]; then
      hw_fail_no_sw=3
    fi
  fi
  par expect decoder-first-frame-retry "failed before its first frame" \
    "<=0 event: state error" "summary: state=ended .* hw=1 .*backward_jumps=0 " -- \
    --fail-initial-hardware-video 1 "$media/h264_aac.mp4"
  par expect decoder-first-frame-fallback "failed before its first frame" \
    "<=$hw_fail failed before its first frame" "<=0 event: state error" \
    "summary: state=ended .* hw=0 .*backward_jumps=0 " -- \
    --fail-initial-hardware-video "$hw_fail" "$media/h264_aac.mp4"
  exits=1 par expect decoder-first-frame-no-fallback "event: error kind=decode" \
    "summary: state=error" -- --refuse-software-video \
    --fail-initial-hardware-video "$hw_fail_no_sw" "$media/h264_aac.mp4"
  par expect decoder-first-frame-surface-recovery "video rebuilt" \
    "<=0 event: state error" "summary: state=ended .* hw=1 .*backward_jumps=0 " -- \
    --fail-initial-hardware-video "$hw_fail" --rebuild-decoder-after 2 "$media/h264_aac.mp4"
  par expect decoder-first-frame-bounded-recovery "^video rebuilt: resumed" "<=1 ^video rebuilt: resumed" \
    "<=0 event: state error" "summary: state=ended .* hw=0 .*backward_jumps=0 " -- \
    --fail-initial-hardware-video "$((hw_fail * 2))" --rebuild-decoder-after 2 --rebuild-decoder-after 5 "$media/h264_aac.mp4"
  par expect decoder-first-frame-replacement-hung "video decoder hung" \
    "<=0 event: state error" "summary: state=ended .* hw=1 .*backward_jumps=0 " -- \
    --fail-initial-hardware-video 1 --hang-initial-hardware-replacement "$media/h264_aac.mp4"
fi
hw_first=1
[ "${NO_HW:-0}" = 1 ] && hw_first=0
par expect decoder-lost "video rebuilt: resumed [+-]0\.[0-2][0-9]{2}s" "<=0 event: state error" \
  "summary: state=ended .* hw=$hw_first .*dropped=[0-3] glitches=[0-3] backward_jumps=0 " -- \
  --lose-decoder-after 2 "$media/h264_aac.mp4"
par expect decoder-lost-twice "<=0 event: state error" \
  "summary: state=ended .*decoder=(ffmpeg|videotoolbox-sw|mediafoundation) hw=0 .*backward_jumps=0 " -- \
  --lose-decoder-after 2 --lose-decoder-after 5 "$media/h264_aac.mp4"
# Foreground recovery uses the public API, before any packet fails. Each
# transition gets a fresh hardware attempt rather than forcing software.
# Software by choice has nothing to recover, so no rebuild (and no resync).
rebuilt="video rebuilt: resumed [+-]0\.[0-2][0-9]{2}s"
[ "${NO_HW:-0}" = 1 ] && rebuilt="<=0 video rebuilt"
# The frame counts go on across the rebuilds: 12 s at 30 fps.
par expect decoder-rebuild "$rebuilt" "<=0 event: state error" \
  "summary: state=ended .* hw=$hw_first .*rendered=3[56][0-9] .*backward_jumps=0 " -- \
  --rebuild-decoder-after 2 --rebuild-decoder-after 5 "$media/h264_aac.mp4"
# iOS in the background: rebuilds fail too, into software. The
# foreground's rebuild then goes back to hardware, playing and paused.
par expect decoder-foreground "video rebuilt: resumed [+-]0\.[0-2][0-9]{2}s" "<=0 event: state error" \
  "summary: state=ended .* hw=$hw_first .*backward_jumps=0 " -- \
  --lose-decoder-after 2 --lose-decoder-after 4 --rebuild-decoder-after 6 "$media/h264_aac.mp4"
par expect decoder-foreground-paused "<=0 event: state error" "play at" \
  "summary: state=ended .* hw=$hw_first .*backward_jumps=0 " -- \
  --pause 3 5 --lose-decoder-after 2 --lose-decoder-after 4 --rebuild-decoder-after 6 \
  "$media/h264_aac.mp4"
# A hardware decoder that never returns (a driver hang) is given up after
# 4 s without frames and rebuilt at the position, like a lost one: in
# hardware the first time, in software after that. Destroying the player
# meanwhile waits for it no longer than that.
par expect decoder-hung "hang video decoder at" "video rebuilt: resumed [+-]0\.[0-2][0-9]{2}s" \
  "<=0 event: state error" "summary: state=ended .* hw=$hw_first .*backward_jumps=0 .*stalls=0" -- \
  --hang-decoder-after 2 "$media/h264_aac.mp4"
par expect decoder-hung-twice "<=0 event: state error" \
  "summary: state=ended .*decoder=(ffmpeg|videotoolbox-sw|mediafoundation) hw=0 .*backward_jumps=0 " -- \
  --hang-decoder-after 1 --hang-decoder-after 6 "$media/h264_aac.mp4"
# With no software decoder for the stream either (Android's refuse 4K
# HEVC Main 10), the player fails rather than play on with sound alone.
if [ "${NO_HW:-0}" != 1 ]; then
  exits=1 par expect decoder-none-left "event: error kind=decode" \
    "video decoding failed, no decoder left" "summary: state=error" -- \
    --refuse-software-video --lose-decoder-after 2 --lose-decoder-after 4 "$media/h264_aac.mp4"
fi
realtime=1 par expect decoder-hung-destroy "hang video decoder at" "destroyed in [0-4]\." -- \
  --hang-decoder-after 1 --seconds 2 "$media/h264_aac.mp4"
# An audio device that never pulls (it failed to start, as on a closed
# laptop lid) is pulled for in real time after 2 s, and playback goes on
# silently to the end; one that stops midway too, and it takes over again
# when it pulls. --seconds: a stall fails the case rather than hangs it.
par expect audio-device-dead "audio device pulled nothing for 20[0-9]{2} ms" \
  "summary: state=ended position=12\.000s .*backward_jumps=0 .*stalls=0" -- \
  --stall-audio-after 0 --seconds 20 "$media/h264_aac.mp4"
# A device that fails to start (iOS refuses audio in the background) is
# started again every second while the stalled device's audio is pulled
# for; the fourth start takes over.
par expect audio-device-start-retry "audio device pulled nothing for 20[0-9]{2} ms" \
  "audio device started on retry" "audio device pulls again" \
  "summary: state=ended position=12\.000s .*backward_jumps=0 .*stalls=0" -- \
  --fail-audio-start 3 --seconds 20 "$media/h264_aac.mp4"
# Video holds one frame for the 2 s, including under TSan.
stalled_glitches='[0-3]'
par expect audio-device-stalled "stall audio device at 2\." "audio device pulled nothing for 20[0-9]{2} ms" \
  "audio device pulls again" "summary: state=ended position=12\.000s .*glitches=$stalled_glitches backward_jumps=0 .*stalls=0" -- \
  --stall-audio-after 2 --stall-audio-for 4 --seconds 20 "$media/h264_aac.mp4"
# The same with the platform's audio device pulling on its own thread.
# A Windows hosted runner has no audio output device. Opt in to a silent
# device on a real audio thread, keeping the stall and recovery checks strict.
null_audio=()
[ "${NULL_AUDIO:-0}" = 1 ] && null_audio=(--null-audio)
# The control thread notices after the timeout, later on a loaded host.
realtime=1 par expect audio-device-stalled-realtime "audio device pulled nothing for 2[0-9]{3} ms" \
  "audio device pulls again" "summary: state=ready position=[34]\.[0-9]{3}s .*backward_jumps=0 " -- \
  ${null_audio[@]+"${null_audio[@]}"} --stall-audio-after 1 --stall-audio-for 3 --seconds 6 "$media/h264_aac.mp4"
# Nobody pulls frames for 3 s, as in the background: frames that went by
# meanwhile are not counted as dropped, and playback resumes at the clock.
par expect background "show at " "summary: state=ended .*dropped=0 glitches=[0-3] backward_jumps=0 " -- \
  --hide-after 2 --hide-for 3 "$media/h264_aac.mp4"
# A track whose tables cannot be real is skipped, not allocated
# (FFmpeg-free MP4 parser).
[ "${NO_FFMPEG:-0}" = 1 ] &&
  par expect huge-sample-table "track 0: .* skipped" "summary: state=ended .*decoder=none " -- "$media/huge_stsz.mp4"
# A sample larger than any real one is an error, not an allocation.
[ "${NO_FFMPEG:-0}" = 1 ] &&
  exits=1 par expect huge-sample "state=error" "error: sample at 0\.300 s .* too large" -- "$media/huge_sample.mp4"
# Damaged Matroska (FFmpeg-free demuxer): sizes no file has are errors,
# not allocations; noise past the last cluster and a cut file are errors.
if [ "${NO_FFMPEG:-0}" = 1 ]; then
  exits=1 par expect mkv-huge-tracks "state=error" "error: element 1654AE6B too large" -- "$media/mkv_huge_tracks.mkv"
  exits=1 par expect mkv-huge-block "state=error" "error: block at 5\.[0-9]{3} s .* too large" -- \
    "$media/mkv_huge_block.mkv"
  exits=1 par expect mkv-corrupt "state=error" "error: corrupt data at 6\." -- "$media/mkv_corrupt.mkv"
  exits=1 par expect mkv-truncated "state=error" "error: input ended at 7\." \
    "error kind: ended-early status=0" -- "$media/mkv_truncated.mkv"
fi
# Fragmented MP4: seeks through mfra, into the moov's own samples,
# through a sidx, by reading the moofs (to a keyframe in an earlier
# fragment), and without tfdt; loops, and (FFmpeg-free: FFmpeg ends it
# quietly, not knowing the duration) a file cut in a fragment.
par check frag             1 - -- "$media/frag.mp4"
par check frag-seek        1 7.500 -- --seek 7.5 --seek-after 2 "$media/frag.mp4"
par check frag-moov-seek   1 0.500 -- --seek 0.5 --seek-after 3 "$media/frag_moov.mp4"
par check frag-sidx-seek   1 6.200 -- --seek 6.2 --seek-after 1 "$media/frag_sidx.mp4"
par check frag-scan        1 - -- "$media/frag_scan.mp4"
par check frag-scan-seek   1 8.700 -- --seek 8.7 --seek-after 1 "$media/frag_scan.mp4"
par check frag-scan-back   1 1.500 -- --seek 1.5 --seek-after 6 "$media/frag_scan.mp4"
par check frag-ismv-seek   1 4.400 -- --seek 4.4 --seek-after 1 "$media/frag_ismv.mp4"
par expect frag-loop "summary: state=ready" "loops=2" "summary:.*backward_jumps=0 " "summary:.*glitches=[0-3] " \
  "<=0 event: state (ended|buffering)" -- --loop --seconds 25 "$media/frag.mp4"
[ "${NO_FFMPEG:-0}" = 1 ] &&
  exits=1 par expect frag-truncated "state=error" "error: input ended" -- "$media/frag_truncated.mp4"
# Hidden until the end: the stream still ends, with or without audio.
par expect background-end "<=0 show at" "summary: state=ended position=3\.[0-9]{3}s" -- \
  --hide-after 0 --hide-for 30 "$media/loop.mp4"
par expect background-end-video "<=0 show at" "summary: state=ended position=8\.[0-9]{3}s" -- \
  --hide-after 0 --hide-for 30 "$media/video_only.mp4"
# Live input (lychee_player_open_live): the CLI pushes a file's packets
# when a sender would send them. A live input never ends or buffers.
# live_vbuf is how far ahead decoded video reaches once the last packet is
# in: the latency, 80 ms unless set, less up to one frame.
live_ok="<=0 event: state (buffering|ended|error)"
live_latency="live_vbuf=0\.(0[4-9]|1[0-2])[0-9]s"
# Live input plays on the real clock, which an unoptimized ThreadSanitizer
# build does not keep up with: there, glitches are not counted.
tsan_glitches=
if [ "${TSAN:-0}" = 1 ]; then
  tsan_glitches="glitches=[0-9]+ "
fi
par expect live-h264 "$live_ok" "^seekable=0$" "summary: state=ready .*rendered=360 dropped=0 ${tsan_glitches:-glitches=[0-3] }backward_jumps=0 .*stalls=0 $live_latency" -- \
  --live "$media/live_h264.mp4"
par expect live-hevc "$live_ok" "summary: state=ready .*rendered=300 dropped=0 ${tsan_glitches:-glitches=[0-3] }backward_jumps=0 .*stalls=0 $live_latency" -- \
  --live "$media/live_hevc.mp4"
# Windows' software HEVC decoder must finish the last complete picture
# without a destructive drain, including after input pauses mid-GOP.
if [ "$windows" = 1 ] && [ "${NO_FFMPEG:-0}" = 1 ]; then
  par expect live-hevc-software "$live_ok" \
    "summary: state=ready .*hw=0 .*rendered=300 dropped=0 glitches=[0-3] backward_jumps=0 .*stalls=0" -- \
    --no-hw --live "$media/live_hevc.mp4"
  par expect live-hevc-software-stall "$live_ok" \
    "summary: state=ready .*hw=0 .*rendered=(28[7-9]|29[0-9]|300) dropped=([0-9]|1[0-3]) .*backward_jumps=0 .*stalls=0" -- \
    --no-hw --live --live-stall 4 0.5 "$media/live_hevc.mp4"
fi
# This one checks the latency set; live-h264 holds drops at zero. Hosted
# runners drop a few frames under software decoding, so keep the buffer
# check strict and run it out of the parallel pool.
seq_ expect live-latency "$live_ok" "summary: .*dropped=([0-9]|1[0-5]) .*live_vbuf=0\.(2[5-9]|30)[0-9]s" -- \
  --live --latency 300 "$media/live_h264.mp4"
# The new decoder starts at the next keyframe: the packets before it count
# as dropped. A software decoder has nothing to recover and is not rebuilt.
rebuild_dropped="[1-9][0-9]*"
[ "${NO_HW:-0}" = 1 ] && rebuild_dropped=0
par expect live-decoder-rebuild "rebuild video decoder at" "<=0 event: state error" \
  "summary: state=ready .*rendered=[23][0-9]{2} .*backward_jumps=0 .*live_packets_dropped=$rebuild_dropped " -- \
  --live --rebuild-decoder-after 2 "$media/live_h264.mp4"
par expect live-audio-only "$live_ok" "summary: state=ready position=1[23]\.[0-9]{3}s decoder=none .*live_abuf=0\.0[4-9][0-9]s .*audio_decoder=(ffmpeg|audiotoolbox|mediacodec|mediafoundation) " -- \
  --live --audio-only "$media/live_h264.mp4"
# ALAC, as AirPlay sends: the track's config is its magic cookie.
par expect live-alac "$live_ok" "track 1: audio alac 44100 Hz" "summary: .*dropped=0 .*live_abuf=0\.(0[1-9]|1[0-9])[0-9]s" -- \
  --live "$media/live_alac.mp4"
# This needs Apple's encoder when generating media, but the saved fixture
# can also be replayed on Android or another host.
if [ -f "$media/aac_eld.m4a" ]; then
  par expect live-aac-eld "$live_ok" "track 0: audio aac 44100 Hz" \
    "summary: state=ready .*audio_onset=0\\.[01][0-9]+s" -- \
    --live --volume 1 "$media/aac_eld.m4a"
fi
# Arrival jitter within the latency costs nothing.
par expect live-jitter "$live_ok" "summary: .*rendered=360 dropped=0 ${tsan_glitches:-glitches=[0-3] }backward_jumps=0 " -- \
  --live --live-jitter 30 "$media/live_h264.mp4"
# Half a second without packets, then all at once: what arrived too late is
# dropped, and the latency comes back. The stall plays as silence, on top
# of the second after the last packet (live_silence).
par expect live-stall "$live_ok" "summary: .*dropped=([0-9]|1[0-9]) .*backward_jumps=0 .*$live_latency .*live_silence=(1\.[3-9]|2\.)[0-9]{2}s" -- \
  --live --live-stall 4 0.5 "$media/live_h264.mp4"
# A flush (the sender restarted) starts over at the next keyframe.
par expect live-flush "$live_ok" "live flush at" "summary: .*rendered=3[3-5][0-9] dropped=0 ${tsan_glitches:-glitches=[0-5] }backward_jumps=0 .*$live_latency" -- \
  --live --live-flush 5 "$media/live_h264.mp4"
# No video for 3 s (a still screen), audio on: video resumes at a keyframe.
par expect live-gap "$live_ok" "live video resumes" "summary: .*rendered=2[6-7][0-9] dropped=0 ${tsan_glitches:-glitches=[0-3] }backward_jumps=0 .*$live_latency" -- \
  --live --live-gap 4 3 "$media/live_h264.mp4"
# No audio for a second, as a sender sends none in silence: the decoded
# audio follows the timestamps over the gap, and none of it plays late.
par expect live-audio-gap "$live_ok" "summary: .*dropped=0 .*live_late=0\.0[0-4][0-9]s" -- \
  --live --live-audio-gap 4 1 "$media/live_h264.mp4"
# Audio timestamps that jump 16 hours ahead (a sender's clock gone
# wrong): the audio waits in silence, the video plays on, and the player
# closes.
par expect live-audio-jump "$live_ok" "summary: .*backward_jumps=0 .*live_silence=[1-9][0-9]*\.[0-9]{3}s" -- \
  --live --live-audio-jump 3 "$media/live_h264.mp4"
# New parameter sets in the stream, as when the sender rotates. The
# decoder restarts, which can hold a frame a vsync longer.
par expect live-resolution "$live_ok" "video size 1280x720" "video size 640x360" \
  "summary: .*rendered=180 dropped=0 ${tsan_glitches:-glitches=[0-5] }backward_jumps=0 " -- --live "$media/live_resolution.ts"
# Text subtitles: cues as plain text at their times.
par expect subtitle-srt "subtitle at [01]\.[0-9]{3}s: Hello world$" "subtitle at 2\.[0-9]{3}s: \(none\)" \
  "subtitle at [34]\.[0-9]{3}s: Second line \| with break$" "summary: state=ended" -- "$media/sub_srt.mkv"
par expect subtitle-ass "subtitle at [01]\.[0-9]{3}s: Bold and, plain \| next line$" -- "$media/sub_ass.mkv"
par expect subtitle-webvtt "subtitle at [01]\.[0-9]{3}s: Hello vtt$" -- "$media/sub_vtt.mkv"
par expect subtitle-mov-text "subtitle at [01]\.[0-9]{3}s: Hello world$" -- "$media/sub_mov_text.mp4"
# Switched on in the middle of a cue that started before the last
# keyframe: shown at once, and without a seek.
par expect subtitle-mid-cue "select subtitle 2 at 9\.[0-9]{3}s: accepted" "subtitle at 9\.[0-9]{3}s: Long cue" \
  "<=0 seek to" "summary: state=ended .*glitches=[0-3] " -- --select subtitle:2 --select-after 9 "$media/sub_long.mkv"
# The position can read a few ms before the seek target: the audio frame
# that contains it starts earlier.
# Bitmap subtitles: pictures where they are on the 1920x1080 canvas, in
# their colours (83% of each box is white), and gone when they end.
for kind in pgs dvb vobsub; do
  par expect "subtitle-$kind" "subtitle images: 1 \| 600x80 at 660,900 opaque=100% rgb=21[0-4],21[0-4],21[0-4]$" \
    "subtitle at 2\.[5-6][0-9]{2}s: \(none\)" "subtitle images: 1 \| 200x60 at 860,100 opaque=100% rgb=19[0-3]," \
    "summary: state=ended" -- "$media/sub_$kind.mkv"
done
# The same pictures from M2TS (TS has no default track), and the second
# at once after a seek into it.
par expect subtitle-pgs-m2ts "track 1: subtitle hdmv_pgs_subtitle " \
  "subtitle images: 1 \| 600x80 at 660,900 opaque=100% rgb=21[0-4],21[0-4],21[0-4]$" \
  "subtitle at 2\.[5-6][0-9]{2}s: \(none\)" "summary: state=ended" -- --select subtitle:1@0.1 "$media/sub_pgs.m2ts"
# A bitmap track turned off takes its picture off at once, and turned
# on again shows the picture of the time.
par expect subtitle-pgs-off "select subtitle -1 at 3\.3[0-9]{2}s: accepted" "subtitle at 3\.3[0-9]{2}s: \(none\)" \
  "track 2: subtitle hdmv_pgs_subtitle .*selected=0" "select subtitle 2 at 3\.8[0-9]{2}s: accepted" \
  "subtitle at 4\.5[0-9]{2}s: \(none\)" "summary: state=ended" -- \
  --select subtitle:-1@3.3 --select subtitle:2@3.8 "$media/sub_pgs.mkv"
par expect subtitle-pgs-m2ts-seek "seek -> 3\.500s" \
  "subtitle images: 1 \| 200x60 at 860,100 opaque=100% rgb=19[0-3]," "subtitle at 4\.[5-6][0-9]{2}s: \(none\)" \
  "summary: state=ended" -- --select subtitle:1@0.1 --seek 3.5 --seek-after 2.7 "$media/sub_pgs.m2ts"
par expect subtitle-seek "subtitle at 3\.[4-9][0-9]{2}s: Second line" -- --seek 3.5 --seek-after 0.5 "$media/sub_srt.mkv"
par expect subtitle-mov-text-seek "subtitle at 3\.[4-9][0-9]{2}s: Second line \| with break$" "<=0 Hello world" -- \
  --seek 3.5 --seek-after 0.5 "$media/sub_mov_text.mp4"
# Subtitle files beside the media (lychee_player_add_subtitle()): a
# track after the container's, selected once loaded, its cues from the
# start of the media, also where its timestamps start later (this TS at
# 1.44 s) and after a seek.
par expect subtitle-file-srt "event: subtitle [0-9]+ added" "track 2: subtitle subrip .*selected=1 external$" \
  "subtitle at [01]\.[0-9]{3}s: Hello world$" "subtitle at [34]\.[0-9]{3}s: Second line \| with break$" \
  "summary: state=ended" -- --add-subtitle "$media/subs.srt" "$media/h264_aac.mp4"
par expect subtitle-file-ass "subtitle at [01]\.[0-9]{3}s: Bold and, plain \| next line$" -- \
  --seconds 3 --add-subtitle "$media/subs.ass" "$media/h264_aac.mp4"
par expect subtitle-file-ts "track 2: subtitle webvtt .*external$" "subtitle at 1\.0[0-9]{2}s: Hello vtt$" \
  "subtitle at 2\.5[0-9]{2}s: \(none\)" -- --seconds 3 --add-subtitle "$media/subs.vtt" "$media/keyframes.ts"
par expect subtitle-file-seek "subtitle at 3\.[4-9][0-9]{2}s: Second line" "<=0 Hello world" -- \
  --seconds 5 --seek 3.5 --seek-after 0.5 --add-subtitle "$media/subs.srt" "$media/h264_aac.mp4"
# Added without selecting them (lychee_subtitle_options.keep_selection):
# both tracks there, none showing.
par expect subtitle-file-keep-selection "track 2: subtitle subrip .*selected=0 external$" \
  "track 3: subtitle webvtt .*selected=0 external$" "<=0 subtitle at .*Hello" "summary: state=ended" -- \
  --subtitle-keep-selection --add-subtitle "$media/subs.srt" --add-subtitle "$media/subs.vtt" \
  "$media/h264_aac.mp4"
# A legacy encoding, guessed and named.
par expect subtitle-file-gbk "subtitle at [01]\.[0-9]{3}s: 你好，世界$" -- \
  --seconds 2 --add-subtitle "$media/subs_gbk.srt" "$media/h264_aac.mp4"
par expect subtitle-file-encoding "subtitle at [01]\.[0-9]{3}s: 你好，世界$" -- \
  --seconds 2 --subtitle-encoding gbk --add-subtitle "$media/subs_gbk.srt" "$media/h264_aac.mp4"
# The delay moves a file's cues and a container's, also earlier.
par expect subtitle-delay-file "subtitle at 2\.[0-9]{3}s: Hello world$" "<=0 subtitle at 1\.[0-9]{3}s: Hello" \
  "subtitle at 4\.[0-9]{3}s: Second line" -- \
  --seconds 5 --subtitle-delay 1 --add-subtitle "$media/subs.srt" "$media/h264_aac.mp4"
par expect subtitle-delay-early "subtitle at 0\.[5-9][0-9]{2}s: Hello world$" -- \
  --seconds 2 --subtitle-delay -0.5 "$media/sub_srt.mkv"
# A file that is not there, or not subtitles, adds nothing.
par expect subtitle-file-missing "event: subtitle [0-9]+ failed" "event: subtitle [0-9]+ failed" "<=0 external" \
  "summary: state=ready" -- --seconds 1 --add-subtitle "$media/missing.srt" --add-subtitle "$media/cover.png" \
  "$media/h264_aac.mp4"
par expect metadata "metadata: title=Lychee Test artist=Lychee Artist album=Lychee Album" "summary: state=ended" -- \
  "$media/meta.mp4"
par expect artwork-id3-native "artwork: [0-9]+ bytes jpeg" "summary: state=ended" -- "$media/artwork.mp3"
par expect artwork-id3 "metadata: title=Lychee Cover" "artwork: [0-9]+ bytes jpeg" "<=0 track 1" \
  "summary: state=ended" -- "$media/artwork.mp3"
par expect artwork-mp4 "artwork: [0-9]+ bytes png" "summary: state=ended" -- "$media/artwork.m4a"
par expect no-artwork "<=0 artwork:" -- --seconds 1 "$media/meta.mp4"
par expect stats "vbuf=[1-9]\.[0-9]{2}s abuf=[1-9]\.[0-9]{2}s vdec=([1-9][0-9]*\.[0-9]{2}|0\.[0-9][1-9]|0\.[1-9][0-9])ms" -- \
  --seconds 3 "$media/h264_aac.mp4"

# On the real clock and audio device: the path apps take. Alone, since
# load on the machine shows up as drift and glitches (advisory on CI:
# REALTIME_ADVISORY, above).
realtime=1 seq_ check realtime-h264 1 - -- "$media/meta.mp4"
realtime=1 seq_ check realtime-seek 1 3.000 -- --seek 3 --seek-after 1 "$media/meta.mp4"
realtime=1 seq_ expect realtime-rate "summary: state=ended" "~$few_glitches" "~$small_drift" -- \
  --rate 2 "$media/meta.mp4"
# Drift is measured afresh from each jump back: a loop that stops the audio
# device and prerolls again shows up as ~60 ms behind.
realtime=1 seq_ expect realtime-loop "loops=2" "~$no_drift" "<=0 event: state (ended|buffering)" -- \
  --loop --seconds 8 "$media/loop.mp4"

# Network cases against a local server that injects faults. Each starts its
# own server so a fault fires once. Faults at a byte offset work on virtual
# time; a slow or stalled server needs the real clock.
server=""
stop_server() {
  [ -n "$server" ] || return 0
  # On Windows $server is the subshell that runs python3() (above); a
  # signal stops it but not the Python it started.
  if [ "$windows" = 1 ] && [ -r "/proc/$server/winpid" ]; then
    taskkill /F /T /PID "$(cat "/proc/$server/winpid")" >/dev/null 2>&1
  fi
  kill "$server" 2>/dev/null
  wait "$server" 2>/dev/null
  server=""
}
serve() {
  stop_server
  local log="$build/media_server.log"
  python3 -I "$root/tool/media_server.py" "$media" "$@" >"$log" 2>&1 &
  server=$!
  port=""
  for _ in $(seq 50); do
    port="$(awk '/^port/ {sub(/\r$/, ""); print $2}' "$log")"
    [ -n "$port" ] && break
    sleep 0.1
  done
  if [ -z "$port" ]; then
    local status=exited
    kill -0 "$server" 2>/dev/null && status="still starting"
    echo "media server reported no port in 5 s ($status):"
    sed 's/^/     /' "$log"
  fi
  url="http://127.0.0.1:$port/faststart.mp4"
}
trap 'stop_server; rm -rf "$results"' EXIT

exits=1 par expect truncated-file "state=error" "error: input ended at" "error kind: ended-early status=0" \
  -- "$media/truncated.mp4"
# Error kinds (lychee_player_get_error_code()), here for local input and
# below for http: a file that is not there, one that is not media
# (not_media.dat, generated with the media), and media whose codecs no
# decoder knows.
exits=1 par expect error-file "event: error kind=file status=0" "error kind: file status=0" -- \
  "$media/missing.mp4"
exits=1 par expect error-format "event: error kind=format status=0" "error kind: format status=0" -- \
  "$media/not_media.dat"
exits=1 par expect error-codec "event: error kind=codec status=0" "error kind: codec status=0" \
  "error: no playable audio or video stream" -- "$media/mkv_unknown_codecs.mkv"
par expect resolution-change "video size 1280x720" "video size 640x360" "state=ended" -- \
  "$media/resolution_change.ts"
# Damaged MPEG-TS: continuity errors pass the damaged data on (audio
# resyncs on its ADTS headers), and noise ends the input where it starts
# (600 KB in: ~0.9 s, a frame or two either way with another x264 build).
par expect ts-lost-packets "summary: state=ended position=12\.0" -- --audio-only "$media/ts_lost_packets.ts"
# Video too, with a keyframe a second: where the decoder cannot conceal
# the damage (VideoToolbox in hardware), it decodes on from the next
# keyframe rather than failing.
par expect ts-lost-packets-video "summary: state=ended position=12\.0.* rendered=([3-9][0-9]|[1-9][0-9]{2,}) " -- \
  "$media/ts_lost_packets_keyframes.ts"
par expect ts-corrupt "summary: state=ended position=0\.[89]" -- "$media/corrupt.ts"
exits=1 par expect corrupt-file "state=error" "error: (audio|video) decoding failed" \
  "error kind: decode status=0" -- "$media/corrupt.mp4"
# A next item that opens after the read reached the end (all of a short
# file at once) but before the end plays still joins: the read waits for
# it. One still opening when the input ends: buffering, then a switch to
# it.
serve --latency 1
seq_ expect next-late-open "the next item .* joins at (2999|3000) ms" "event: item changed, gapless 1" \
  "<=0 event: state (buffering|error)" "summary: state=ended position=3\.000s .*backward_jumps=0 " -- \
  --next "http://127.0.0.1:$port/loop.mp4" "$media/loop.mp4"
serve --latency 4
realtime=1 seq_ expect next-wait "waiting for the next item to open" "event: item changed, gapless 0" \
  "<=0 event: state error" "summary: state=ended position=3\.000s .*backward_jumps=0 " -- \
  --next "http://127.0.0.1:$port/loop.mp4" "$media/loop.mp4"
serve
seq_ check http          1 - -- "$url"
seq_ thumbs thumbnail-http "$url" 9 1 --
# HLS: the variant of the least bandwidth.
ref="http://127.0.0.1:$port/hls_low/index.m3u8" seq_ thumbs thumbnail-hls \
  "http://127.0.0.1:$port/hls/master.m3u8" 3 7 --
# lychee_player_is_seekable(), known with the media info.
seq_ expect http-seekable "^seekable=1$" -- --seconds 1 "$url"
seq_ expect http-subtitle-file "event: subtitle [0-9]+ added" "subtitle at [01]\.[0-9]{3}s: Hello world$" -- \
  --seconds 2 --add-subtitle "http://127.0.0.1:$port/subs.srt" "$url"
# Each server drops one connection. At 20 MB/s, the first request's
# read-ahead (Apple's source reads far ahead of the reader) is abandoned
# before it gets there; unlimited, it spent the drop and nothing
# reconnected.
serve --drop-at 3000000 --rate 20000
seq_ check http-reconnect 1 - -- "$url"
# A reconnect, and a seek right after a decoder rebuild, read on from the
# byte asked for: no decoder gets a bad packet. (FFmpeg logs "Packet
# corrupt" and "Invalid NAL unit size" when a seek interrupts a read in
# flight, as an iPhone showed; the demuxer drops that packet.) The drop,
# mid-packet, is past the seek's target (about 1.4 MB in), so the read
# after the seek reaches it whichever request it falls in. Slow enough
# that the seek comes first: a response dropped before it and left behind
# by the seek needs no reconnect (seen on Windows at 20 MB/s).
bad_packets="<=0 (malformed sample|decode failed|avcodec_(send_packet|receive_frame)|ProcessInput|decoding failed)"
serve --drop-at 5000037 --rate 4000
seq_ expect http-reconnect-seek "[Rr]econnect(ing)? at" "$bad_packets" \
  "summary: state=ended .*backward_jumps=0 .*first_pts_after_seek=2\.000s" -- \
  --seek 2 --seek-after 0.5 "http://127.0.0.1:$port/faststart.mp4"
serve
seq_ expect http-rebuild-seek "video rebuilt" "$bad_packets" \
  "summary: state=ended .*backward_jumps=0 .*first_pts_after_seek=7\.000s" -- \
  --rebuild-decoder-after 2 --seek 7 --seek-after 2.05 "$url"
# HTTP-FLV live: chunked, no length or ranges, each tag sent once its time
# has come, on a timeline a minute in. It plays to its end, without
# repeating a frame, also across a reconnect: to the same timeline (what
# the server sends again is dropped) and to times started over (they go
# on after what was read). A reconnect loses the frames the reset cut
# off and those it took to reconnect (a few on loaded CI machines).
live_flv=(--live-flv /live.flv h264_aac_live.flv --live-flv-uptime 60000)
live_flv_ok=("<=0 event: state error" "summary: state=ended .*backward_jumps=0 .* decoded=(2[23][0-9]|240) ")
serve "${live_flv[@]}"
realtime=1 seq_ expect http-flv-live "flv: reading as it arrives, as a live stream" \
  "<=0 flv: .*reconnect [0-9]" "summary: .* decoded=240 " "${live_flv_ok[@]}" -- \
  "http://127.0.0.1:$port/live.flv"
# What a server holds goes out at once: the player plays faster until it
# has 1.5 s left of it.
serve "${live_flv[@]}" --live-flv-burst 5
realtime=1 seq_ expect http-flv-live-catch-up "live catch-up on" \
  "live catch-up off with 1[0-5][0-9]{2} ms" "${live_flv_ok[@]}" -- "http://127.0.0.1:$port/live.flv"
serve "${live_flv[@]}" --live-flv-drop-after 3
realtime=1 seq_ expect http-flv-live-reconnect "flv: .*; reconnecting" "flv: reconnected" \
  "<=0 timestamps jump" "${live_flv_ok[@]}" -- "http://127.0.0.1:$port/live.flv"
serve "${live_flv[@]}" --live-flv-drop-after 3 --live-flv-restart
realtime=1 seq_ expect http-flv-live-restart "flv: reconnected" \
  "flv: timestamps jump from 6[0-9]{4} to 0 ms" "${live_flv_ok[@]}" -- "http://127.0.0.1:$port/live.flv"
# Switch to a non-seekable WAV and keep reading it past the packet history.
if [ "${NO_FFMPEG:-0}" = 1 ] && [ "$data_source" = 1 ]; then
  serve --no-ranges
  seq_ expect http-no-ranges-separate-wav "^seekable=0$" \
    "track 2: audio pcm_s16le .* selected=1" \
    "summary: state=ended position=8\.000s .*rendered=2(3[5-9]|40) .*read_audio=([5-9][0-9]{2}|[1-9][0-9]{3,})kB" -- \
    --select audio:2@0.6 --volume 1 \
    --audio "$media/separate_audio_eng.m4a" --audio "http://127.0.0.1:$port/audio_pcm.wav" \
    "$media/separate_video.mp4"
fi
# A server without range requests: FFmpeg cannot seek, so the seek is
# ignored, not reported, and playback goes on from where it was to the end.
# (The FFmpeg-free source reads from the start and discards up to the
# offset: a real seek.)
if [ "${NO_FFMPEG:-0}" != 1 ]; then
  serve --no-ranges
  seq_ expect http-no-ranges "^seekable=0$" "seek ignored" "<=0 seek completed" "<=0 seek took" \
    "summary: state=ended .*backward_jumps=0 .*stalls=0" -- --seek 8 --seek-after 1 "$url"
  # A track switch or a decoder rebuild on it cannot seek: the renderers
  # start over from the packets kept since the keyframe before the
  # position, so playback resumes there and no frame is skipped (8 s at
  # 30 fps: 242 frames), then the read goes on from where it was. Also
  # after the input was read to its end.
  seq_ expect http-no-ranges-track "select audio 2 at [0-9.]+s: accepted" "track 2: audio .* selected=1" \
    "track switch: resumed [+-]0\.0[0-9]{2}s" "<=0 seek failed" "<=0 input failed" \
    "summary: state=ended position=8\.[0-9]{3}s .*pulled=24[0-2] .*backward_jumps=0 " -- \
    --select audio:2 "http://127.0.0.1:$port/tracks.mkv"
  seq_ expect http-no-ranges-track-end "track switch: resumed [+-]0\.0[0-9]{2}s" "<=0 input failed" \
    "summary: state=ended position=8\.[0-9]{3}s .*pulled=24[0-2] .*backward_jumps=0 " -- \
    --select audio:2 --select-after 5 "http://127.0.0.1:$port/tracks.mkv"
  # Every video stream is read too, so another video track, or video
  # turned off and on again (track 0 has one keyframe, at 0), starts at the
  # position as from the local file: 240 frames, and 183 with video off from
  # 1 s to 3 s. Read from the read position, they were 92 and 32.
  seq_ expect http-no-ranges-track-video "select video 1 at [0-9.]+s: accepted" "track 1: video .* selected=1" \
    "track switch: resumed [+-]0\.0[0-9]{2}s" "<=0 input failed" \
    "summary: state=ended position=8\.[0-9]{3}s .*pulled=2(3[5-9]|4[0-2]) .*backward_jumps=0 " -- \
    --select video:1 "http://127.0.0.1:$port/video_tracks.mkv"
  seq_ expect http-no-ranges-video-off-on "select video -1 at [0-9.]+s: accepted" \
    "select video 0 at [0-9.]+s: accepted" "track 0: video .* selected=1" "<=0 input failed" \
    "summary: state=ended position=8\.[0-9]{3}s .*pulled=1(7[5-9]|8[0-9]) .*backward_jumps=0 " -- \
    --select video:-1@1 --select video:0@3 "http://127.0.0.1:$port/video_tracks.mkv"
  # A rebuild may skip a frame, as decoder-lost allows (the new renderer
  # goes on after the frame on screen), not the read-ahead's ~120. The
  # CLI's "resumed" line needs it to see the buffering in between, which
  # it missed twice on CI's loaded VMs; the frame count says the same.
  seq_ expect http-no-ranges-decoder-lost "video rebuilt" "<=0 event: state error" \
    "summary: state=ended position=12\.000s .*pulled=3(5[5-9]|6[0-9]) .*backward_jumps=0 " -- \
    --lose-decoder-after 2 "$url"
  rebuilt="video rebuilt"
  [ "${NO_HW:-0}" = 1 ] && rebuilt="<=0 video rebuilt"
  seq_ expect http-no-ranges-decoder-rebuild "$rebuilt" "<=0 event: state error" \
    "summary: state=ended position=12\.000s .*pulled=3(5[5-9]|6[0-9]) .*backward_jumps=0 " -- \
    --rebuild-decoder-after 2 "$url"
fi
serve --drop-at 3000000 --rate 20000
seq_ check http-mkv-reconnect 1 - -- "http://127.0.0.1:$port/h264_aac.mkv"
# Fragmented over http: the moofs read one by one (frag_scan has no
# index, so opening reads them all), and a seek through mfra, which is
# read from the end.
serve
seq_ check http-frag 1 - -- "http://127.0.0.1:$port/frag_scan.mp4"
seq_ check http-frag-seek 1 6.200 -- --seek 6.2 --seek-after 1 "http://127.0.0.1:$port/frag.mp4"
# The TS probe opens three ranges in both builds (the start, the end for
# the duration, then back). Later requests fail, like an expired URL: a
# failed seek cannot safely resume the demuxer's old read position. (A
# seek to near the start may read what the last range still holds.)
# WinHTTP downloads behind the probe's samples across the file, which
# then take another one to three ranges: there jumps fail from 2 s on,
# on the real clock, after the open and before the seek, while the
# bounded ranges that read on from where one ended still pass.
refuse=(--refuse-after-requests 3)
refuse_realtime=0
if [ "$(uname)" = Darwin ]; then
  # Apple's client asks for 2 MB after a jump, then 4 and 8 MB as the
  # read goes on: the way back from the end takes three requests to the
  # end of this 9 MB file.
  refuse=(--refuse-after-requests 5)
elif [ "$windows" = 1 ]; then
  refuse=(--refuse-after-seconds 2)
  refuse_realtime=1
fi
# The demuxer's cause is the seek's error kind (checked here on macOS).
seek_kind="error kind: "
[ "$(uname)" = Darwin ] && seek_kind="error kind: http status=403"
serve "${refuse[@]}"
realtime=$refuse_realtime exits=1 seq_ expect http-seek-failed "403 [Ff]orbidden" "error: seek failed" \
  "$seek_kind" "summary: state=error" "<=0 seek completed" "<=0 event: state ended" -- \
  --seek 6 --seek-after 5 "http://127.0.0.1:$port/offset.ts"
# A failed read-ahead loop is an input error after the buffered pass,
# not an EOF that silently schedules another seek on the control thread.
serve "${refuse[@]}"
realtime=$refuse_realtime exits=1 seq_ expect http-loop-seek-failed "403 [Ff]orbidden" "error: loop seek failed" \
  "$seek_kind" "summary: state=error" "<=0 loop to" "<=0 seek completed" \
  "<=0 event: state ended" -- --loop "http://127.0.0.1:$port/offset.ts"
serve
seq_ check http-ts 1 - -- "http://127.0.0.1:$port/offset.ts"
# HLS reads its playlist and segments through the same http client
# (FFmpeg's HLS through io_open). Behind a redirect, relative segment URLs
# resolve against where the playlist came from.
serve --redirect /moved.m3u8 /hls/index.m3u8
seq_ check http-hls 1 - -- "http://127.0.0.1:$port/hls/index.m3u8"
seq_ check http-hls-redirect 1 - -- "http://127.0.0.1:$port/moved.m3u8"
# Into the fourth segment (6-8 s): its first frame is 1.443 s + 7 s.
seq_ check http-hls-seek 1 8.433 -- --seek 7 --seek-after 2 "http://127.0.0.1:$port/hls/index.m3u8"
# Fragmented MP4 segments start at 0 s: the fourth's first frame is at
# 7.033 s. AES-128 with the sequence number as the IV (TS) and with an
# IV attribute (fMP4).
seq_ check http-hls-fmp4 1 7.033 -- --seek 7 --seek-after 2 "http://127.0.0.1:$port/hls_fmp4/index.m3u8"
seq_ check http-hls-aes 1 8.433 -- --seek 7 --seek-after 2 "http://127.0.0.1:$port/hls_aes/ts.m3u8"
seq_ check http-hls-aes-fmp4 1 7.033 -- --seek 7 --seek-after 2 "http://127.0.0.1:$port/hls_aes/fmp4.m3u8"
# Each segment's request is made while the last quarter of the one before
# is read (whole ones, decrypted, once read), so that it overlaps that
# rather than waiting at the boundary. Behind a server with 300 ms of
# latency per request, the reads then wait for fewer of them. Linux's own
# HLS has no AES-128: FFmpeg's plays that there, and requests nothing
# ahead.
if [ "$own_ts" = 1 ]; then
  serve --latency 0.3 --rate 4000
  prefetched=(hls/index hls_fmp4/index)
  [ "$(uname)" = Linux ] || prefetched+=(hls_aes/ts)
  for v in "${prefetched[@]}"; do
    seq_ expect "http-hls-prefetch-${v%%/*}" "segment 5 requested ahead" \
      "summary: state=ended position=12\.000s .*backward_jumps=0 " -- --verbose \
      "http://127.0.0.1:$port/$v.m3u8"
  done
  serve
fi
# Audio renditions (EXT-X-MEDIA) are audio tracks, the DEFAULT=YES one
# selected; read alongside the variant, the French one's tone sounds where
# its timestamps put it (its first packet 1.400 s, AAC priming 21.3 ms,
# the tone at 1 s; the video from 1.467 s). Switching keeps the position.
# FFmpeg's HLS, which plays HLS on Windows and Android, puts the fMP4
# rendition 1 s off (roadmap).
if [ "$own_ts" = 1 ]; then
  seq_ expect http-hls-renditions "track 1: audio .* lang=en title=English selected=0$" \
    "track 2: audio .* lang=fr title=French selected=1 default$" "track 0: video .* bitrate=5000000$" \
    "summary: state=ended position=12\.000s .*backward_jumps=0 .*audio_onset=0\.95[4-6]" -- \
    --volume 1 "http://127.0.0.1:$port/hls_alt/master.m3u8"
  seq_ expect http-hls-renditions-switch "select audio 1 at [0-9.]+s: accepted" "track 1: audio .* selected=1" \
    "track switch: resumed [+-]0\.0[0-9]{2}s" "summary: state=ended position=12\.000s .*backward_jumps=0 " -- \
    --select audio:1@3 "http://127.0.0.1:$port/hls_alt/master.m3u8"
  seq_ expect http-hls-roles "track 1: audio .* title=English selected=0 role=description$" -- \
    --seconds 0.5 "http://127.0.0.1:$port/hls_alt/roles.m3u8"
  # 8.433 or 8.467, one frame apart, by the B-frame order x264 picked:
  # Homebrew's FFmpeg and BtbN's (Linux) encode the segments differently.
  seq_ check http-hls-renditions-seek 1 '8\.4[36][37]' -- --seek 7 --seek-after 2 \
    "http://127.0.0.1:$port/hls_alt/master.m3u8"
fi
# Request headers (lychee_player_open_with_options()): a server that
# refuses requests without them, so every request of an input must carry
# them: the redirect and the file, HLS's playlists, renditions, EXT-X-MAP,
# keys and segments, through the own HLS and FFmpeg's, and a subtitle file.
need_header=(--require-header Referer "https://example.com/" --require-header X-Token "a b;c")
with_header=(--header "Referer: https://example.com/" --header "X-Token:a b;c")
serve "${need_header[@]}" --redirect /moved.mp4 /faststart.mp4
exits=1 seq_ expect http-headers-refused "403" "<=0 summary: state=ended" \
  "event: error kind=http status=403" "error kind: http status=403" -- "$url"
seq_ expect http-headers "event: subtitle [0-9]+ added" "subtitle at [01]\.[0-9]{3}s: Hello world$" \
  "summary: state=ended position=12\.000s" -- "${with_header[@]}" \
  --add-subtitle "http://127.0.0.1:$port/subs.srt" "http://127.0.0.1:$port/moved.mp4"
seq_ check http-headers-hls-aes 1 7.033 -- "${with_header[@]}" --seek 7 --seek-after 2 \
  "http://127.0.0.1:$port/hls_aes/fmp4.m3u8"
# A source switch and a next item carry the headers too.
seq_ expect http-headers-switch "switch at 1\.[0-9]+s -> .*result=0 state=buffering" \
  "<=0 event: state error" "summary: state=ended position=12\.000s" -- "${with_header[@]}" \
  --switch-after 1 "http://127.0.0.1:$port/faststart.mp4" "http://127.0.0.1:$port/moved.mp4"
seq_ expect http-headers-next "event: item changed, gapless 1" "<=0 event: state error" \
  "summary: state=ended position=3\.000s" -- "${with_header[@]}" \
  --next "http://127.0.0.1:$port/loop.mp4" "http://127.0.0.1:$port/loop.mp4"
if [ "$own_ts" = 1 ]; then
  seq_ expect http-headers-dash "event: seek completed at 4\.000s" "track 2: audio .* selected=1" \
    "summary: state=ended position=12\.000s .*backward_jumps=0 " -- "${with_header[@]}" --select audio:2@2 \
    --seek 4 --seek-after 3 "http://127.0.0.1:$port/dash/base.mpd"
fi
seq_ expect http-headers-separate-audio "track 2: audio .* selected=1" "event: seek completed at 6\.000s" \
  "summary: state=ended position=8\.000s .*backward_jumps=0 " -- "${with_header[@]}" \
  --audio "http://127.0.0.1:$port/separate_audio_eng.m4a" \
  --audio "http://127.0.0.1:$port/separate_audio_fre.m4a" --select audio:2@2 --seek 6 --seek-after 3 \
  "http://127.0.0.1:$port/separate_video.mp4"
if [ "$own_ts" = 1 ]; then
  seq_ expect http-headers-hls-renditions "select audio 1 at [0-9.]+s: accepted" \
    "track 1: audio .* selected=1" "summary: state=ended position=12\.000s" -- \
    "${with_header[@]}" --select audio:1@3 "http://127.0.0.1:$port/hls_alt/master.m3u8"
fi
if [ "${NO_FFMPEG:-0}" != 1 ] && [ "$own_ts" = 1 ]; then
  seq_ expect http-headers-hls-fallback "hls: no HLS variant .*; the fallback opens it" \
    "summary: state=ended position=12\.000s" -- "${with_header[@]}" \
    "http://127.0.0.1:$port/hls_aes/ts_fallback.m3u8"
fi
serve
# A master playlist plays one variant: FFmpeg's HLS the first, the own
# one the highest bandwidth it can decode (not the VP9 one).
hls_variant="video size (640x360|1920x1080)"
[ "$own_ts" = 1 ] && hls_variant="variant 1 of 3: .* 1920x1080"
seq_ expect http-hls-master "$hls_variant" "summary: state=ended position=12\.000s" -- \
  "http://127.0.0.1:$port/hls/master.m3u8"
# Byte ranges one after another in one resource are read on in the
# source of the first, which reads ahead across them: not a request each.
# The first starts 4 MB in, a jump from the request at the open, so the
# source asks for 2, 4 and 8 MB from there: with the playlist, five
# requests, against seven for one per segment.
if [ "$own_ts" = 1 ]; then
  serve --refuse-after-requests 5
  seq_ check http-hls-range 1 - -- "http://127.0.0.1:$port/hls_range/index.m3u8"
  serve
fi
# A playlist the own demuxer refuses goes to FFmpeg's.
if [ "${NO_FFMPEG:-0}" != 1 ] && [ "$own_ts" = 1 ]; then
  seq_ expect http-hls-fallback "hls: no HLS variant .*; the fallback opens it" "video size 1920x1080" \
    "summary: state=ended position=12\.000s" -- "http://127.0.0.1:$port/hls/vp9_master.m3u8"
  seq_ expect http-hls-subtitles-fallback "hls: no HLS variant .*; the fallback opens it" \
    "track 0: subtitle webvtt lang=en .*selected=1" \
    "subtitle at 0\.0[0-9]{2}s: Hello$" "subtitle at 1\.5[0-9]{2}s: \(none\)" \
    "summary: state=ended position=12\.000s" -- "http://127.0.0.1:$port/hls/subs_fallback.m3u8"
  seq_ expect http-hls-subtitles-fallback-seek "subtitle at 0\.0[0-9]{2}s: Hello$" \
    "subtitle at 1\.0[0-9]{2}s: Hello$" "subtitle at 1\.5[0-9]{2}s: \(none\)" \
    "summary: state=ready .*backward_jumps=0 " -- --seek 1 --seek-after 4 --seconds 6 \
    "http://127.0.0.1:$port/hls/subs_fallback.m3u8"
  seq_ frames http-hls-range-fallback "http://127.0.0.1:$port/hls_range/fallback.m3u8" \
    1 3 -- --seconds 4 --seek 7 --seek-after 2
  seq_ expect http-hls-subtitles-fallback-close "hls: no HLS variant .*; the fallback opens it" \
    "subtitle at 0\.0[0-9]{2}s: Hello$" "summary: state=ready" -- --seconds 1 "http://127.0.0.1:$port/hls/subs_fallback.m3u8"
  # Its variants are video tracks of their own: automatic plays the
  # highest, a selected one is a track switch.
  seq_ expect http-hls-variant-fallback "variant 0: 800000 bit/s 640x360 .*codecs=h264 track=[0-9]" \
    "variant playing: 1 \(9000000 bit/s\) at 0\." "select variant 0 at 2\.[0-9]{3}s: accepted" \
    "variant playing: 0 \(800000 bit/s\) at [2-4]\." "video size 640x360" \
    "summary: state=ended position=12\.000s .*backward_jumps=0 .* variant=800kbit/s" -- \
    --variant 0@2 "http://127.0.0.1:$port/hls/vp9_variants.m3u8"
  # Where FFmpeg reads through DataSource, its AES-128 segments do too and
  # are decrypted there, not by FFmpeg's crypto protocol.
  decrypted=()
  [ "$data_source" = 1 ] && decrypted=("decrypted an AES-128 segment")
  for v in ts fmp4; do
    seq_ expect "http-hls-aes-fallback-$v" "hls: no HLS variant .*; the fallback opens it" \
      ${decrypted[@]+"${decrypted[@]}"} "summary: state=ended position=12\.000s" -- \
      "http://127.0.0.1:$port/hls_aes/${v}_fallback.m3u8"
  done
  seq_ frames http-hls-aes-fallback-frames "http://127.0.0.1:$port/hls_aes/ts_fallback.m3u8" \
    1 3 -- --seconds 4 --seek 7 --seek-after 2
fi
# WebVTT renditions are subtitle tracks, their cues on the media's
# timeline (the video starts at 1.417 s).
if [ "$own_ts" = 1 ]; then
  seq_ expect http-hls-subtitles "track 2: subtitle webvtt lang=en title=English selected=1" \
    "subtitle at 0\.0[0-9]{2}s: Hello$" "subtitle at 1\.5[0-9]{2}s: \(none\)" "summary: state=ended position=12\.000s" -- \
    "http://127.0.0.1:$port/hls/subs_master.m3u8"
  seq_ expect http-hls-subtitles-map "subtitle at 8\.5[0-9]{2}s: Later on$" "subtitle at 9\.5[0-9]{2}s: \(none\)" \
    "summary: state=ended position=12\.000s" -- "http://127.0.0.1:$port/hls/vtt_map_master.m3u8"
  seq_ expect http-hls-subtitles-seek "subtitle at 9\.[0-9]{3}s: Later on$" -- --seek 9 --seek-after 1 --seconds 3 \
    "http://127.0.0.1:$port/hls/vtt_map_master.m3u8"
  # AAC priming places the variant origin at 0 or 23 ms across FFmpeg
  # muxer versions; allow that and up to two display intervals for the control-thread event.
  for codec in stpp wvtt; do
    label=IMSC
    [ "$codec" != wvtt ] || label=WebVTT
    codec_name=webvtt
    [ "$codec" != stpp ] || codec_name=ttml
    seq_ expect "http-hls-subtitles-$codec" "track 2: subtitle $codec_name lang=en title=English selected=1" \
      "subtitle at (0\.9[6-9][0-9]|1\.0[01][0-9])s: Hello & $label" "subtitle at (2\.9[6-9][0-9]|3\.0[01][0-9])s: \(none\)" \
      "subtitle at 8\.(4[6-9][0-9]|5[01][0-9])s: Later <$label>" "subtitle at 9\.(4[6-9][0-9]|5[01][0-9])s: \(none\)" \
      "summary: state=ended position=12\.000s" -- \
      "http://127.0.0.1:$port/hls_fmp4_subtitles/${codec}_master.m3u8"
    seq_ expect "http-hls-subtitles-$codec-seek" "subtitle at 9\.[0-9]{3}s: Later <$label>" \
      "summary: state=ended position=12\.000s" -- --seek 9 --seek-after 0.2 \
      "http://127.0.0.1:$port/hls_fmp4_subtitles/${codec}_master.m3u8"
  done
  for mode in aux external aux-short external-short; do
    first="subtitle images: 1 \| 480x270 at 480,540 opaque=50% rgb=127,0,127$"
    both="subtitle images: 2 \| 480x270 at 480,540 opaque=50% rgb=127,0,127 \| 480x270 at 1200,135 opaque=100% rgb=127,127,127$"
    ending="<=0 subtitle images: 1"
    seek_images="$both"
    case "$mode" in *-short) ending="$first"; seek_images="$first" ;; esac
    image_transition=0
    case "$mode" in *-short) image_transition=1 ;; esac
    image_transition="$image_transition" seq_ expect "http-hls-subtitles-image-$mode" \
      "track 2: subtitle ttml lang=en title=Images selected=1" \
      "$both" "$ending" "summary: state=ended position=12\.000s" -- \
      "http://127.0.0.1:$port/hls_fmp4_images/${mode}_master.m3u8"
    image_transition=0
    seq_ expect "http-hls-subtitles-image-$mode-seek" "$seek_images" \
      "summary: state=ready" -- --seek 9 --seek-after 0.5 --seconds 2 \
      "http://127.0.0.1:$port/hls_fmp4_images/${mode}_master.m3u8"
    seq_ expect "http-hls-subtitles-image-$mode-close" "$both" \
      "summary: state=ready" -- --seconds 1.2 \
      "http://127.0.0.1:$port/hls_fmp4_images/${mode}_master.m3u8"
  done
  # Stall the first PNG of the second IMSC sample, after playback is
  # ready. Only a fresh read after the seek should fetch that sample's
  # second image.
  hls_image_cancel() {
    local name="$1" requests="$2"; shift 2
    local result fetched
    result="$(expect "$name" "$@")"
    fetched="$(sed -nE 's@.*GET /hls_fmp4_images/images/later-([a-z]+)\.png .*@\1@p' \
      "$build/media_server.log" | paste -sd ' ' -)"
    if [ "$fetched" != "$requests" ]; then
      echo "FAIL $name: later PNG requests '$fetched', expected '$requests'"
      [[ "$result" = FAIL* ]] && printf '     %s\n' "$result"
    else
      printf '%s\n' "$result"
    fi
  }
  for action in close seek; do
    name="http-hls-subtitles-image-cancel-$action"
    selected "$name" || continue
    serve --verbose --stall-at 0 --stall-for 4 \
      --stall-path /hls_fmp4_images/images/later-caption.png
    image_url="http://127.0.0.1:$port/hls_fmp4_images/external_master.m3u8"
    if [ "$action" = close ]; then
      realtime=1 seq_ hls_image_cancel "$name" "caption" \
        "close at .* result=0 state=idle" "summary: .* wall=[0-2]\." -- \
        --close-after 0.8 --seconds 1.6 "$image_url"
    else
      realtime=1 seq_ hls_image_cancel "$name" "caption caption second" \
        "event: seek completed at 9\.000s" "seek took [0-9]{1,3}\." -- \
        --seek 9 --seek-after 0.8 --seconds 3 "$image_url"
    fi
  done
  serve
elif [ "${NO_FFMPEG:-0}" != 1 ]; then
  seq_ expect http-hls-subtitles "track 0: subtitle webvtt lang=en " "summary: state=ended position=12\.000s" -- \
    "http://127.0.0.1:$port/hls/subs_master.m3u8"
fi
# The other variants are video tracks, read once selected (TS, and fMP4
# made Annex B: described by the master playlist, they have no avcC);
# their audio is the first's, and video off reads only that.
if [ "$own_ts" = 1 ]; then
  seq_ expect http-hls-variants "track 2: video h264 640x360 .*title=640x360, 800 kbit/s selected=0" \
    "select video 2 at [0-9.]+s: accepted" "video size 640x360" "track switch: resumed [+-]0\.0[0-9]{2}s" \
    "summary: state=ended position=12\.000s .*pulled=360 .*backward_jumps=0 " -- \
    --select video:2@3 "http://127.0.0.1:$port/hls/master.m3u8"
  seq_ expect http-hls-variants-fmp4 "video size 640x360" "video size 1920x1080" "track switch: resumed [+-]0\.0[0-9]{2}s from [56]\." \
    "summary: state=ended position=12\.000s .*pulled=360 .*backward_jumps=0 " -- \
    --select video:2@3 --select video:0@6 "http://127.0.0.1:$port/hls_fmp4/master.m3u8"
  seq_ expect http-hls-variants-off "track switch: resumed" \
    "summary: state=ended position=12\.000s decoder=none .*backward_jumps=0 " -- \
    --select video:-1@2 "http://127.0.0.1:$port/hls_fmp4/master.m3u8"
fi
# A variant selected plays from the segment after the read position on,
# on the same track, and automatic selection goes back to the highest; a
# cap keeps automatic selection below it, from the start, or from the
# next segment. How far the read is ahead on the virtual clock depends on
# how fast it runs (about a second under TSan, 3 s and more otherwise),
# so each switch may land on any 2 s segment boundary after its
# selection.
if [ "$own_ts" = 1 ]; then
  groups_url="http://127.0.0.1:$port/hls_groups/master.m3u8"
  seq_ expect http-hls-variant-audio-groups \
    "variant playing: 1 \(250000 bit/s\) at 1\." "variant playing: 0 \(500000 bit/s\) at 4\." \
    "variant playing: 1 \(250000 bit/s\) at 7\." \
    "track 3: audio unknown 0 Hz 0 ch lang=en title=English selected=0" \
    "track 3: audio aac 48000 Hz 1 ch lang=en title=English selected=1" \
    "summary: state=ended position=10\.000s .*audio_output=48000Hz/2ch .*variant=250kbit/s" -- \
    --variant 1@1 --variant 0@4 --variant 1@7 "$groups_url"
  seq_ expect http-hls-variant-audio-preference \
    "audio aac 48000 Hz 2 ch lang=fr title=French selected=1" \
    "audio aac 48000 Hz 1 ch lang=fr title=French selected=1" \
    "audio aac 48000 Hz 1 ch lang=en title=English selected=1" \
    'select audio 3 at [0-9.]+s: accepted' \
    "audio track -> stream 1$" \
    "summary: state=ended position=10\.000s .*audio_output=48000Hz/2ch .*variant=500kbit/s" -- \
    --select audio:2@0.5 --variant 1@2 --select audio:3@4 --variant 0@6 "$groups_url"
  seq_ expect http-hls-variant-audio-shared-video \
    "variant playing: 1 \(250000 bit/s\) at 1\." \
    "audio aac 48000 Hz 1 ch lang=en title=English selected=1" \
    "summary: state=ended position=10\.000s .*variant=250kbit/s" -- \
    --variant 1@1 "http://127.0.0.1:$port/hls_groups/shared-video.m3u8"
  seq_ expect http-hls-variant-audio-concurrent \
    "audio aac 48000 Hz 1 ch lang=fr title=French selected=1" \
    "summary: state=ended position=10\.000s .*variant=250kbit/s" -- \
    --variant 1@1 --select audio:2@1 "$groups_url"
  seq_ expect http-hls-variant-audio-muxed \
    "audio aac 48000 Hz 1 ch lang=en title=English selected=1" \
    "summary: state=ended position=10\.000s decoder=none .*audio_output=[1-9][0-9]*Hz/[1-9][0-9]*ch" -- \
    --variant 1@1 --select video:-1@4 "http://127.0.0.1:$port/hls_groups/muxed.m3u8"
  seq_ expect http-hls-variant-audio-muxed-preference \
    "variant playing: 1 \(250000 bit/s\) at 2\." "variant playing: 0 \(500000 bit/s\) at 4\." \
    "variant playing: 1 \(250000 bit/s\) at 6\." "variant playing: 0 \(500000 bit/s\) at 8\." \
    "video size 160x90" "track 3: audio aac 48000 Hz 1 ch lang=fr title=French selected=1" \
    "track 5: audio aac 48000 Hz 1 ch lang=en title=English selected=1" \
    "audio track -> stream 1$" "summary: state=ended position=10\.000s" -- \
    --select audio:2@0.5 --variant 1@2 --variant 0@4 --variant 1@6 \
    --select audio:1@7 --variant 0@8.5 "http://127.0.0.1:$port/hls_groups/muxed.m3u8"
  seq_ expect http-hls-variant-audio-muxed-off \
    "video size 160x90" "track 5: audio aac 48000 Hz 1 ch lang=en title=English selected=0" \
    "summary: state=ended position=10\.000s .*audio_output=0Hz/0ch .*variant=250kbit/s" -- \
    --select audio:-1@0 --variant 1@1 "http://127.0.0.1:$port/hls_groups/muxed.m3u8"
  seq_ expect http-hls-variant-audio-muxed-video-only \
    "video size 160x90" "variant playing: 1 \(250000 bit/s\)" \
    "summary: state=ended position=10\.000s .*audio_output=0Hz/0ch .*variant=250kbit/s" -- \
    --variant 1@1 "http://127.0.0.1:$port/hls_groups/video-only.m3u8"
  seq_ expect http-hls-variant-audio-muxed-merged \
    "track 5: audio .*selected=1" \
    "track 6: audio aac 48000 Hz 1 ch lang=en title=English selected=1" \
    "summary: state=ended position=10\.000s" -- \
    --audio "$media/separate_audio_eng.m4a" --select audio:5@0.5 \
    --variant 1@2 --select audio:1@5 --variant 0@7 \
    "http://127.0.0.1:$port/hls_groups/muxed.m3u8"
  seq_ expect http-hls-variant-audio-off \
    "variant playing: 1 \(250000 bit/s\)" "<=1 ^track [0-9]+: audio .*selected=1" \
    "summary: state=ended position=10\.000s .*audio_output=0Hz/0ch .*variant=250kbit/s" -- \
    --select audio:-1@0 --variant 1@2 "$groups_url"
  hls_audio_deferred() {
    local result
    result="$(expect "$@")"
    if grep -q 'GET /hls_groups/lo/' "$build/media_server.log"; then
      echo "FAIL $1: fetched the unselected audio group"
      grep 'GET /hls_groups/lo/' "$build/media_server.log" | sed 's/^/     /'
    else
      printf '%s\n' "$result"
    fi
  }
  for wait_time in slow hung; do
    name="http-hls-variant-audio-deferred-$wait_time"
    selected "$name" || continue
    delay=3
    [ "$wait_time" != hung ] || delay=120
    serve --verbose --stall-at 0 --stall-for "$delay" \
      --stall-path /hls_groups/lo/fr.m3u8
    realtime=1 seq_ hls_audio_deferred "$name" \
      "track 3: audio unknown 0 Hz 0 ch lang=en title=English selected=0" \
      "track 4: audio unknown 0 Hz 0 ch lang=fr title=French selected=0" \
      "variant playing: 0 \(500000 bit/s\)" "summary: state=ready position=[1-3]\." -- \
      --seconds 2.5 "http://127.0.0.1:$port/hls_groups/master.m3u8"
    serve
  done
  if selected http-hls-variant-audio-muxed-retry; then
    serve --stall-at 0 --stall-for 120 --stall-path /hls_groups/lo/muxed.m3u8
    realtime=1 seq_ expect http-hls-variant-audio-muxed-retry \
      "select variant 0 at [0-9.]+s: accepted" \
      "<=1 variant playing: 1" "variant playing: 1 \(250000 bit/s\)" \
      "track 5: audio aac 48000 Hz 1 ch lang=en title=English selected=1" \
      "summary: state=ready .*variant=250kbit/s" -- \
      --variant 1@0.3 --variant 0@0.8 --variant 1@1.7 --seconds 3.5 \
      "http://127.0.0.1:$port/hls_groups/muxed.m3u8"
    serve
  fi
  for wait_time in slow hung; do
    name="http-hls-variant-audio-muxed-$wait_time"
    selected "$name" || continue
    delay=3
    [ "$wait_time" != hung ] || delay=120
    serve --verbose --stall-at 0 --stall-for "$delay" \
      --stall-path /hls_groups/lo/muxed.m3u8
    realtime=1 seq_ hls_audio_deferred "$name" \
      "variant 1: 250000 bit/s 160x90 .* track=4" \
      "variant playing: 0 \(500000 bit/s\)" "summary: state=ready position=[1-3]\." -- \
      --seconds 2.5 "http://127.0.0.1:$port/hls_groups/muxed.m3u8"
    serve
  done
  if selected http-hls-variant-audio-deferred-retry; then
    serve --stall-at 0 --stall-for 120 --stall-path /hls_groups/lo/en.m3u8
    realtime=1 seq_ expect http-hls-variant-audio-deferred-retry \
      "select variant 0 at [0-9.]+s: accepted" \
      "<=1 variant playing: 1" "variant playing: 1 \(250000 bit/s\)" \
      "track 3: audio aac 48000 Hz 1 ch lang=en title=English selected=1" \
      "summary: state=ready .*variant=250kbit/s" -- \
      --variant 1@0.3 --variant 0@0.8 --variant 1@1.7 --seconds 3.5 \
      "http://127.0.0.1:$port/hls_groups/master.m3u8"
    serve
  fi
  if selected http-hls-variant-audio-fallback; then
    serve --status /hls_groups/lo/fr.m3u8 404
    seq_ expect http-hls-variant-audio-fallback \
      "audio aac 48000 Hz 1 ch lang=en title=English selected=1" \
      "variant playing: 0 \(500000 bit/s\) at 6\." \
      "summary: state=ended position=10\.000s .*audio_output=48000Hz/2ch .*variant=500kbit/s" -- \
      --select audio:2@0.5 --variant 1@2 --variant 0@6 \
      "http://127.0.0.1:$port/hls_groups/master.m3u8"
    serve
  fi
  seq_ expect http-hls-variant-select "variant 0: 800000 bit/s 640x360 fps=0\.000 codecs=avc1\.64001e,mp4a\.40\.2 track=0" \
    "variant 1: 5000000 bit/s 1920x1080 .* track=0" "<=0 variant 2:" "variant playing: 1 \(5000000 bit/s\) at 0\." \
    "select variant 0 at 1\.[0-9]{3}s: accepted" "variant playing: 0 \(800000 bit/s\) at [2-7]\." "video size 640x360" \
    "select variant -1 at 4\.[0-9]{3}s: accepted" "variant playing: 1 \(5000000 bit/s\) at ([6-9]|1[01])\." \
    "<=0 event: tracks changed" "summary: state=ended position=12\.000s .*pulled=360 .*backward_jumps=0 .* variant=5000kbit/s" -- \
    --variant 0@1 --variant -1@4 "http://127.0.0.1:$port/hls/master.m3u8"
  seq_ expect http-hls-max-bitrate "variant 0 of 3: 800000 bit/s 640x360" "<=0 variant playing: 1" \
    "summary: state=ended position=12\.000s .*backward_jumps=0 .* variant=800kbit/s" -- \
    --max-bitrate 1000000 "http://127.0.0.1:$port/hls/master.m3u8"
  seq_ expect http-hls-max-bitrate-later "max bitrate 1000000 at 2\." "variant playing: 0 \(800000 bit/s\) at [4-8]\." \
    "summary: state=ended position=12\.000s .*pulled=360 .*backward_jumps=0 .* variant=800kbit/s" -- \
    --max-bitrate 1000000@2 "http://127.0.0.1:$port/hls_fmp4/master.m3u8"
fi
# Timestamps that start over at a discontinuity go on from where the
# previous segment ended, also after a seek into the later segment (which
# FFmpeg's HLS reads on to from before the discontinuity).
seq_ expect http-hls-discontinuity "video size 1280x720" "video size 640x360" \
  "summary: state=ended position=6\.000s .*backward_jumps=0 " -- "http://127.0.0.1:$port/hls/discontinuity.m3u8"
seq_ check http-hls-discontinuity-seek 1 5.433 -- --seek 4 --seek-after 1 \
  "http://127.0.0.1:$port/hls/discontinuity.m3u8"
# A seek past a discontinuity not read yet: FFmpeg's HLS seek finds nothing
# there, and FFmpegDemuxer reads on from the start. The own demuxer places
# the segment by the playlist's times, FFmpegDemuxer where the video
# before it ended, 2 ms later.
late_seek='14\.433'
[ "$own_ts" = 1 ] && late_seek='14\.431'
seq_ check http-hls-discontinuity-late-seek 1 "$late_seek" -- --seek 13 --seek-after 0.2 \
  "http://127.0.0.1:$port/hls/discontinuity_late.m3u8"
# Live: segments appear in real time; the playlist reloads until
# EXT-X-ENDLIST. With no duration the position at the end is where the
# clock was when the end was seen, a timing check: CI's ASan VM once saw
# it at 12.106 s.
serve --live /hls/live.m3u8 /hls/index.m3u8
realtime=1 seq_ expect http-hls-live "^seekable=0$" "<=0 event: state (error|buffering)" \
  "summary: state=ended .*backward_jumps=0 " "~summary: state=ended position=12\.0[0-9]{2}s " \
  "~summary:.*dropped=0 " -- \
  "http://127.0.0.1:$port/hls/live.m3u8"
# The same with audio renditions, each playlist live on one clock, and
# a switch to another variant: it starts at the first one's segment
# (by media sequence) from a little before the read position, and the
# audio they share goes on without repeating what was read.
if [ "$own_ts" = 1 ]; then
  serve --live /hls/live.m3u8 /hls/index.m3u8 --live /hls_low/live.m3u8 /hls_low/index.m3u8
  # Where it ends is timing (a loaded machine ends late, as CI's did at
  # 12.123 s with every frame pulled); a timeline that skips, repeats or
  # goes back fails the frame count or the order.
  realtime=1 seq_ expect http-hls-live-variants "select video 2 at [0-9.]+s: accepted" "video size 640x360" \
    "<=0 event: state error" "summary: state=ended .*pulled=3(5[5-9]|60) .*backward_jumps=0 " \
    "~summary: state=ended position=12\.0[0-9]{2}s " -- \
    --select video:2@4 "http://127.0.0.1:$port/hls/live_master.m3u8"
  serve --live /hls_alt/video/live.m3u8 /hls_alt/video/index.m3u8 \
    --live /hls_alt/fre/live.m3u8 /hls_alt/fre/index.m3u8 --live /hls_alt/eng/live.m3u8 /hls_alt/eng/index.m3u8
  realtime=1 seq_ expect http-hls-live-renditions "^seekable=0$" "track 2: audio .* lang=fr .*selected=1" \
    "select audio 1 at [0-9.]+s: accepted" "track 1: audio .* lang=en .*selected=1" \
    "track switch: resumed" "<=0 event: state error" \
    "summary: state=ended .*backward_jumps=0 " -- ${null_audio[@]+"${null_audio[@]}"} \
    --select audio:1@4 "http://127.0.0.1:$port/hls_alt/live.m3u8"
fi
# A live playlist that keeps a window seeks within it: an EVENT playlist
# from its first segment, a sliding one of eight segments (16 s, eight
# target durations) within what it lists. The position counts from the
# first segment listed at the open, and playback starts at the live edge,
# three target durations (6 s) before the end: 10 s with eight segments
# out. A seek to the edge plays live again. (FFmpeg's HLS seeks no live
# playlist.)
if [ "$own_ts" = 1 ]; then
  serve --live /hls_long/live.m3u8 /hls_long/index.m3u8 --live-start 8 --live-window 0
  realtime=1 seq_ expect http-hls-live-event "^seekable=1$" "seekable 0\.000-16\.[0-9]{3}s edge 10\.[0-9]{3}s at" \
    "seek -> 1\.000s" "event: seek completed at 1\.000s" \
    "seek -> edge 1[2-7]\.[0-9]{3}s \(seekable 0\.000-[0-9.]+s edge [0-9.]+s at [1-4]\.[0-9]{3}s\)" \
    "event: seek completed at 1[2-7]\." "<=0 event: state error" \
    "summary: state=ready position=1[4-9]\.[0-9]{3}s .*backward_jumps=0 " -- \
    --seek 1 --seek-after 2 --seek-edge 5 --seconds 8 "http://127.0.0.1:$port/hls_long/live.m3u8"
  serve --live /hls_long/live.m3u8 /hls_long/index.m3u8 --live-start 8 --live-window 8
  realtime=1 seq_ expect http-hls-live-window "^seekable=1$" "seekable 0\.[0-9]{3}-16\.[0-9]{3}s edge 10\.[0-9]{3}s at" \
    "seek -> 5\.000s" "event: seek completed at 5\.000s" \
    "seek -> edge 1[2-7]\.[0-9]{3}s \(seekable [2-6]\.[0-9]{3}-[0-9.]+s edge [0-9.]+s at [5-8]\.[0-9]{3}s\)" \
    "event: seek completed at 1[2-7]\." "<=0 event: state error" \
    "summary: state=ready position=1[4-9]\.[0-9]{3}s .*backward_jumps=0 " -- \
    --seek 5 --seek-after 3 --seek-edge 6 --seconds 9 "http://127.0.0.1:$port/hls_long/live.m3u8"
fi
# Slower than the 1080p variant (5 Mbit/s against 2.5): after its first
# segment the own HLS goes on with the 800 kbit/s one. The system http
# sources measure transfer_rate (Android is checked through its SDK app).
if [ "$own_ts" = 1 ] && { [ "$(uname)" = Darwin ] || [ "$windows" = 1 ]; }; then
  serve --rate 300
  # The stats follow the variant on screen, not the one read ahead.
  seq_ expect http-hls-adaptive "variant .*/hls_low/index\.m3u8 \(800000 bit/s\)" "video size 640x360" \
    "variant of 5000000 bit/s plays from 0 ms" "variant of 800000 bit/s plays from [1-9][0-9]{3} ms" \
    "summary: state=ended position=12\.000s .*backward_jumps=0 .* variant=800kbit/s" -- \
    "http://127.0.0.1:$port/hls/master.m3u8"
  seq_ expect http-hls-adaptive-fmp4 "variant .*/hls_fmp4_low/index\.m3u8 \(800000 bit/s\)" "video size 640x360" \
    "summary: state=ended position=12\.000s .*backward_jumps=0 " -- "http://127.0.0.1:$port/hls_fmp4/master.m3u8"
fi
# At 2 MB/s, three times the file's bitrate, the drop comes 1.5 s in,
# after the open: the Apple http source reads ahead as fast as the server
# sends, and twice on CI the open itself got the 503 (taken to be a
# request it made after the drop; not reproduced here).
serve --drop-at 3000000 --refuse-after-drop --rate 2000
# The reconnection's 503 is the error's kind. FFmpeg's http (Linux) tells
# no 5xx apart, and may report the end of the file instead.
lost_kind="http status=503"
[ "$(uname)" = Linux ] && lost_kind="(http status=0|ended-early status=0)"
exits=1 seq_ expect http-lost "state=error" "error: input ended at" "error kind: $lost_kind" -- "$url"
# Error kinds of http input: a refused connection; a status for the input
# and for an HLS segment, with the status (FFmpeg's http on Linux tells
# only 400, 401, 403 and 404 apart).
other_status() { if [ "$(uname)" = Linux ]; then echo 0; else echo "$1"; fi; }
exits=1 seq_ expect error-network "event: error kind=network status=0" "error kind: network status=0" -- \
  "http://127.0.0.1:1/faststart.mp4"
serve --status /gone.mp4 410 --status /broken.mp4 500 --status /hls/seg2.ts 410
exits=1 seq_ expect error-http-404 "event: error kind=http status=404" "error kind: http status=404" -- \
  "http://127.0.0.1:$port/missing.mp4"
exits=1 seq_ expect error-http-410 "error kind: http status=$(other_status 410)" -- \
  "http://127.0.0.1:$port/gone.mp4"
exits=1 seq_ expect error-http-500 "error kind: http status=$(other_status 500)" -- \
  "http://127.0.0.1:$port/broken.mp4"
# FFmpeg's HLS (Windows, Android) skips a segment it cannot fetch.
[ "$own_ts" = 1 ] &&
  exits=1 seq_ expect error-hls-segment "error kind: http status=$(other_status 410)" -- "http://127.0.0.1:$port/hls/index.m3u8"
# Slower than the bitrate: rebuffer in long stretches, not every few frames.
serve --rate 550
# The http clients measure what arrives: 550 kB/s.
slow_rate="download=(3[5-9]|4[0-9])[0-9]{2}kbit/s"
realtime=1 seq_ expect http-slow "state=ended" "<=2 event: state buffering" \
  "summary:.* rebuffers=[12] rebuffer=[0-9]+\.[0-9]{3}s .*$slow_rate" "rebuffered for [0-9]+ ms" -- "$url"
# The read stalls before playback starts; the seek must not wait for it.
# Interrupting that read must not turn the end of the file into an error.
serve --stall-at 3000000 --stall-for 10
realtime=1 seq_ expect http-stall-seek "seek took [0-9]{1,3}\." "first_pts_after_seek=0.500s" \
  "summary: state=ended" -- --seek 0.5 --seek-after 1 "$url"
# Destroying a thumbnailer interrupts the read that stalls in the first
# keyframe (the open has read the moov before it). Where FFmpeg reads
# through its own protocols (Linux), the look at the head took the first
# response, and FFmpeg's own is the second.
thumb_stall=(--stall-at 30000 --stall-for 10 --stall-skip "$((1 - data_source))")
serve "${thumb_stall[@]}"
realtime=1 seq_ expect thumbnail-destroy-stalled "decoder [a-z]" "thumbnail at 1\.000s: none" \
  "thumbnail at 1\.000s took 1[0-9]{3} ms" "thumbnailer destroyed in [0-9]{1,3} ms" "<=0 ^snapshot" -- \
  --thumbnail "1:$build/thumbnail-stalled.ppm" --thumbnail-destroy-after 1 "$url"
# Cancelling does the same, and the next request opens the input again
# (only the first response stalls).
serve "${thumb_stall[@]}"
realtime=1 seq_ expect thumbnail-cancel-stalled "thumbnail at 1\.000s: none" \
  "thumbnail at 1\.000s took 1[0-9]{3} ms" "thumbnailer cancelled in [0-9]{1,3} ms" \
  "thumbnail at 2\.000s: pts=2\.000s size=1920x1080" -- --thumbnail-exact \
  --thumbnail "1:$build/thumbnail-cancelled.ppm" --thumbnail "2:$build/thumbnail-after-cancel.ppm" \
  --thumbnail-cancel-after 1 "$url"
wait_cases
stop_server

failures=$((failures + $(cat "$results"/[0-9][0-9][0-9] 2>/dev/null | grep -c '^FAIL ')))
echo "$failures failure(s)"

if [ "${COVERAGE:-0}" = 1 ]; then
  # Xcode's LLVM tools on macOS, matching its clang.
  llvm() {
    if command -v xcrun >/dev/null 2>&1; then xcrun "$@"; else "$@"; fi
  }
  llvm "${LLVM_PROFDATA:-llvm-profdata}" merge -sparse "$profiles"/*.profraw \
    -o "$build/coverage.profdata" || exit 1
  cov_args=("$cli" -object "$build/core/test/lychee_unittests"
            -instr-profile="$build/coverage.profdata" "$root/core/src")
  # Its warnings about functions whose data differ between the two
  # programs (inline functions built twice) do not matter here.
  llvm "${LLVM_COV:-llvm-cov}" report "${cov_args[@]}" >"$build/coverage.txt" 2>/dev/null
  llvm "${LLVM_COV:-llvm-cov}" show "${cov_args[@]}" -format=html \
    -output-dir="$build/coverage" >/dev/null 2>&1
  echo "coverage: $(grep '^TOTAL' "$build/coverage.txt" |
    awk '{print "lines " $(NF-3) ", functions " $(NF-6) ", branches " $NF}')"
  echo "  per file: $build/coverage.txt, $build/coverage/index.html"
fi
[ "$failures" = 0 ]

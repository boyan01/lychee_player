cmake_minimum_required(VERSION 3.20)

# FFmpeg is only enabled and supported on Linux (non-Android); macOS, iOS,
# Android, and Windows unconditionally use native decoders and internal demuxers.
if(UNIX AND NOT APPLE AND NOT ANDROID)
  set(LYCHEE_WITH_FFMPEG ON)
else()
  set(LYCHEE_WITH_FFMPEG OFF)
endif()
if(NOT CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
  set(LYCHEE_WITH_FFMPEG "${LYCHEE_WITH_FFMPEG}" PARENT_SCOPE)
endif()

# On in the builds of the core that ship (the Flutter plugins' and the
# Android SDK's), as Flutter's plugin template does for plugin code.
option(LYCHEE_WARNINGS_AS_ERRORS "Fail the core's build on a warning" OFF)

# The warnings the project holds its own code to. As in Chromium,
# aggregates may leave fields to their defaults, which C structs that
# start with struct_size rely on.
if(MSVC)
  # The C runtime's advice to use its _s functions is not portable.
  set(_lychee_warnings /W4 /D_CRT_SECURE_NO_WARNINGS)
else()
  set(_lychee_warnings -Wall -Wextra -Wimplicit-fallthrough
    -Wno-missing-field-initializers)
endif()
# One generator expression per flag: the list goes through unquoted
# expansions, which would split a genex at its ';'.
set(LYCHEE_WARNING_OPTIONS)
foreach(_flag ${_lychee_warnings})
  list(APPEND LYCHEE_WARNING_OPTIONS
    "$<$<COMPILE_LANGUAGE:C,CXX,OBJC,OBJCXX>:${_flag}>")
endforeach()
if(NOT MSVC)
  list(APPEND LYCHEE_WARNING_OPTIONS
    "$<$<COMPILE_LANGUAGE:CXX,OBJCXX>:-Wnon-virtual-dtor>")
endif()
if(NOT CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
  set(LYCHEE_WARNING_OPTIONS "${LYCHEE_WARNING_OPTIONS}" PARENT_SCOPE)
endif()

set(LYCHEE_SOURCES
  src/api/c_api.cc
  src/api/testing.cc
  src/base/log.cc
  src/base/time.cc
  src/base/url.cc
  src/assembly/factory.cc
  src/media/util/annexb.cc
  src/media/util/buffer_pool.cc
  src/media/stream_info.cc
  src/pipeline/video/decode_order_timestamps.cc
  src/backends/builtin/cpu_frame_converter.cc
  src/backends/builtin/merging_demuxer.cc
  src/media/util/frame_scaler.cc
  src/backends/builtin/null_audio_sink.cc
  src/backends/builtin/pcm_audio_decoder.cc
  src/backends/builtin/pgs_subtitle_decoder.cc
  src/media/util/resampler.cc
  src/media/util/sidx.cc
  src/media/subtitle_decoder.cc
  src/backends/builtin/subtitle_file.cc
  src/backends/builtin/text_subtitle_decoder.cc
  src/pipeline/audio/audio_gain.cc
  src/pipeline/audio/audio_renderer.cc
  src/pipeline/audio/audio_renderer_algorithm.cc
  src/pipeline/audio/audio_tap.cc
  src/pipeline/player/event_dispatcher.cc
  src/pipeline/player/external_subtitles.cc
  src/pipeline/live/live_demuxer.cc
  src/pipeline/live/live_timeline.cc
  src/pipeline/player/loop_timeline.cc
  src/pipeline/media_clock.cc
  src/pipeline/player/next_item.cc
  src/pipeline/live/packet_history.cc
  src/pipeline/packet_queue.cc
  src/pipeline/player/player.cc
  src/pipeline/player/player_stats.cc
  src/pipeline/subtitle_renderer.cc
  src/pipeline/player/track_selector.cc
  src/pipeline/video/frame_rate_estimator.cc
  src/pipeline/thumbnailer.cc
  src/pipeline/video/video_cadence_estimator.cc
  src/pipeline/video/video_renderer.cc
  src/pipeline/video/video_renderer_algorithm.cc
  src/pipeline/video/vsync_estimator.cc
)

if(NOT ANDROID)
  list(APPEND LYCHEE_SOURCES src/base/crypto.cc)
endif()

if(ANDROID)
  list(APPEND LYCHEE_SOURCES
    src/backends/platform/android/aes.cc
    src/backends/platform/android/subtitle_image.cc
    src/backends/platform/android/text_encoding.cc
    src/backends/platform/android/aaudio_sink.cc
    src/backends/platform/android/content_data_source.cc
    src/backends/platform/android/http_data_source.cc
    src/backends/platform/android/jvm.cc
    src/backends/platform/android/media_codec_audio_decoder.cc
    src/backends/platform/android/media_codec_video_decoder.cc
    src/backends/platform/android/surface_frame_reader.cc
    # Its SPS parser finds size changes for MediaCodec.
    src/assembly/data_source_factory.cc
    src/media/util/elementary_stream.cc
    src/media/data_source.cc
    # DASH, HLS, MPEG-TS, Matroska and MP4 from files, content:// and http(s).
    src/backends/demuxers/dash/dash_demuxer.cc
    src/backends/demuxers/dash/mpd.cc
    src/backends/demuxers/dash/xml.cc
    src/backends/demuxers/hls/hls_demuxer.cc
    src/backends/demuxers/hls/hls_playlist.cc
    src/backends/demuxers/segmented/segment_reader.cc
    src/backends/demuxers/segmented/segmented_demuxer.cc
    src/backends/demuxers/segmented/segmented_playlist.cc
    src/backends/demuxers/matroska/ebml.cc
    src/backends/demuxers/matroska/matroska_demuxer.cc
    src/backends/demuxers/mp2t/ts_demuxer.cc
    src/backends/demuxers/mp2t/ts_parser.cc
    src/backends/demuxers/mp2t/ts_reader.cc
    src/backends/demuxers/mp4/mp4_demuxer.cc
    src/backends/demuxers/mp4/mp4_fragments.cc
    src/backends/demuxers/mp4/mp4_moov.cc
    src/backends/demuxers/mp4/mp4_subtitle.cc
    src/backends/demuxers/mp4/mp4_types.cc
    src/assembly/probing_demuxer.cc
  )
endif()

if(WIN32)
  list(APPEND LYCHEE_SOURCES
    src/backends/platform/windows/media_foundation/mf_common.cc
    src/backends/platform/windows/media_foundation/mf_video_decoder.cc
    src/backends/platform/windows/media_foundation/mf_audio_decoder.cc
    src/backends/platform/windows/media_foundation/mf_asf_demuxer.cc
    src/backends/platform/windows/subtitle_image.cc
    src/backends/platform/windows/text_encoding.cc
    src/backends/platform/windows/d3d11_video_processor.cc
    src/backends/platform/windows/http_data_source.cc
    src/backends/platform/windows/wasapi_sink.cc
    # Files and http(s) (WinHTTP).
    src/assembly/data_source_factory.cc
    src/media/data_source.cc
    # DASH, HLS, MPEG-TS, Matroska/WebM and MP4 from files and http(s).
    src/backends/demuxers/dash/dash_demuxer.cc
    src/backends/demuxers/dash/mpd.cc
    src/backends/demuxers/dash/xml.cc
    src/backends/demuxers/hls/hls_demuxer.cc
    src/backends/demuxers/hls/hls_playlist.cc
    src/backends/demuxers/segmented/segment_reader.cc
    src/backends/demuxers/segmented/segmented_demuxer.cc
    src/backends/demuxers/segmented/segmented_playlist.cc
    src/backends/demuxers/matroska/ebml.cc
    src/backends/demuxers/matroska/matroska_demuxer.cc
    src/media/util/elementary_stream.cc
    src/backends/demuxers/mp2t/ts_demuxer.cc
    src/backends/demuxers/mp2t/ts_parser.cc
    src/backends/demuxers/mp2t/ts_reader.cc
    src/backends/demuxers/mp4/mp4_demuxer.cc
    src/backends/demuxers/mp4/mp4_fragments.cc
    src/backends/demuxers/mp4/mp4_moov.cc
    src/backends/demuxers/mp4/mp4_subtitle.cc
    src/backends/demuxers/mp4/mp4_types.cc
    src/assembly/probing_demuxer.cc
  )
endif()

if(UNIX AND NOT APPLE AND NOT ANDROID)
  # MPEG-TS and HLS through the own demuxers (assembly/factory.cc), which
  # read http(s) through FFmpeg's protocols; FFmpeg the rest (MP4 and
  # Matroska are only linked: ProbingDemuxer names them).
  list(APPEND LYCHEE_SOURCES
    src/assembly/data_source_factory.cc
    src/assembly/probing_demuxer.cc
    src/backends/demuxers/dash/dash_demuxer.cc
    src/backends/demuxers/dash/mpd.cc
    src/backends/demuxers/dash/xml.cc
    src/backends/platform/ffmpeg/ffmpeg_audio_decoder.cc
    src/backends/platform/ffmpeg/ffmpeg_common.cc
    src/backends/platform/ffmpeg/ffmpeg_data_source.cc
    src/backends/platform/ffmpeg/ffmpeg_demuxer.cc
    src/backends/platform/ffmpeg/ffmpeg_subtitle_decoder.cc
    src/backends/platform/ffmpeg/ffmpeg_video_decoder.cc
    src/backends/demuxers/hls/hls_demuxer.cc
    src/backends/demuxers/hls/hls_playlist.cc
    src/backends/demuxers/segmented/segment_reader.cc
    src/backends/demuxers/segmented/segmented_demuxer.cc
    src/backends/demuxers/segmented/segmented_playlist.cc
    src/backends/platform/iconv/text_encoding.cc
    src/backends/platform/linux/pulse_audio_sink.cc
    src/backends/platform/linux/subtitle_image.cc
    src/backends/demuxers/matroska/ebml.cc
    src/backends/demuxers/matroska/matroska_demuxer.cc
    src/backends/demuxers/mp2t/ts_demuxer.cc
    src/backends/demuxers/mp2t/ts_parser.cc
    src/backends/demuxers/mp2t/ts_reader.cc
    src/backends/demuxers/mp4/mp4_demuxer.cc
    src/backends/demuxers/mp4/mp4_fragments.cc
    src/backends/demuxers/mp4/mp4_moov.cc
    src/backends/demuxers/mp4/mp4_subtitle.cc
    src/backends/demuxers/mp4/mp4_types.cc
    src/media/data_source.cc
    src/media/util/elementary_stream.cc
  )
endif()

if(APPLE)
  list(APPEND LYCHEE_SOURCES
    src/backends/platform/apple/at_audio_decoder.cc
    src/backends/platform/apple/subtitle_image.cc
    src/backends/platform/iconv/text_encoding.cc
    src/backends/platform/apple/apple_frame_converter.cc
    src/backends/platform/apple/core_audio_sink.cc
    src/backends/platform/apple/http_data_source.mm
    src/backends/platform/apple/pixel_buffer.cc
    src/backends/platform/apple/vt_video_decoder.cc
    # Files and http(s).
    src/assembly/data_source_factory.cc
    src/media/data_source.cc
    # DASH, HLS, MPEG-TS, Matroska/WebM and MP4 (also fragmented) from
    # files and http(s).
    src/backends/demuxers/dash/dash_demuxer.cc
    src/backends/demuxers/dash/mpd.cc
    src/backends/demuxers/dash/xml.cc
    src/backends/demuxers/hls/hls_demuxer.cc
    src/backends/demuxers/hls/hls_playlist.cc
    src/backends/demuxers/segmented/segment_reader.cc
    src/backends/demuxers/segmented/segmented_demuxer.cc
    src/backends/demuxers/segmented/segmented_playlist.cc
    src/backends/demuxers/matroska/ebml.cc
    src/backends/demuxers/matroska/matroska_demuxer.cc
    src/media/util/elementary_stream.cc
    src/backends/demuxers/mp2t/ts_demuxer.cc
    src/backends/demuxers/mp2t/ts_parser.cc
    src/backends/demuxers/mp2t/ts_reader.cc
    src/backends/demuxers/mp4/mp4_demuxer.cc
    src/backends/demuxers/mp4/mp4_fragments.cc
    src/backends/demuxers/mp4/mp4_moov.cc
    src/backends/demuxers/mp4/mp4_subtitle.cc
    src/backends/demuxers/mp4/mp4_types.cc
    src/assembly/probing_demuxer.cc
  )
  if(IOS)
    list(APPEND LYCHEE_SOURCES src/backends/platform/apple/audio_session.mm)
  endif()
endif()

# Audio container parsing is independent of platform decoding and remains
# available to parser tests in Linux FFmpeg builds too.
if(APPLE OR WIN32 OR ANDROID OR (UNIX AND NOT APPLE AND NOT ANDROID))
  list(APPEND LYCHEE_SOURCES
    src/backends/demuxers/audio/mp3_demuxer.cc
    src/backends/demuxers/audio/flac_demuxer.cc
    src/backends/demuxers/audio/wav_demuxer.cc
    src/backends/demuxers/audio/adts_demuxer.cc
    src/backends/demuxers/audio/ogg_demuxer.cc
    src/backends/demuxers/flv/flv_demuxer.cc
    src/backends/demuxers/avi/avi_demuxer.cc
    src/backends/demuxers/mpegps/ps_demuxer.cc
  )
endif()

add_library(lychee ${LYCHEE_SOURCES})
target_compile_features(lychee PUBLIC cxx_std_20)
target_include_directories(lychee
  PUBLIC include
  PRIVATE src
)
set_target_properties(lychee PROPERTIES
  CXX_VISIBILITY_PRESET hidden
  OBJCXX_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN ON
)
target_compile_definitions(lychee PRIVATE LYCHEE_IMPLEMENTATION=1)
target_compile_options(lychee PRIVATE ${LYCHEE_WARNING_OPTIONS})
if(LYCHEE_WARNINGS_AS_ERRORS)
  # Not COMPILE_WARNING_AS_ERROR: Android's and Ubuntu 22.04's CMake
  # predate it.
  if(MSVC)
    target_compile_options(lychee PRIVATE /WX)
  else()
    target_compile_options(lychee PRIVATE -Werror)
  endif()
endif()
if(BUILD_SHARED_LIBS)
  target_compile_definitions(lychee PUBLIC LYCHEE_SHARED=1)
endif()

if(APPLE)
  target_link_libraries(lychee PRIVATE
    "-framework ImageIO"
    "-framework CoreGraphics"
    "-framework Accelerate"
    "-framework AudioToolbox"
    "-framework CoreAudio"
    "-framework CoreFoundation"
    "-framework CoreMedia"
    "-framework CoreVideo"
    "-framework IOSurface"
    "-framework VideoToolbox"
    # Subtitle files in legacy encodings (backends/iconv).
    iconv
  )
  if(IOS)
    set_source_files_properties(src/backends/platform/apple/audio_session.mm
      PROPERTIES COMPILE_OPTIONS -fobjc-arc)
    target_link_libraries(lychee PRIVATE "-framework AVFAudio")
  endif()
  set_source_files_properties(src/backends/platform/apple/http_data_source.mm
    PROPERTIES COMPILE_OPTIONS -fobjc-arc)
  target_link_libraries(lychee PRIVATE "-framework Foundation")
endif()

if(ANDROID)
  target_link_libraries(lychee PRIVATE aaudio mediandk nativewindow log jnigraphics dl)
endif()

if(WIN32)
  target_link_libraries(lychee PRIVATE
    windowscodecs bcrypt ole32 avrt d3d11 d3dcompiler mf mfplat mfuuid winhttp wmcodecdspuuid)
  # base/thread_name.h includes <windows.h>, whose min/max macros break
  # std::min and numeric_limits::max in the files that include it.
  target_compile_definitions(lychee PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  if(MSVC)
    # Sources are UTF-8, not the system code page.
    target_compile_options(lychee PRIVATE /utf-8)
  endif()
endif()

if(UNIX AND NOT APPLE AND NOT ANDROID)
  find_package(PkgConfig REQUIRED)
  find_package(PNG REQUIRED)
  target_link_libraries(lychee PRIVATE PNG::PNG)
  pkg_check_modules(PULSE REQUIRED IMPORTED_TARGET libpulse)
  target_link_libraries(lychee PRIVATE PkgConfig::PULSE)

  # A prebuilt FFmpeg (tool/build_ffmpeg.sh output: include/ and lib/), or
  # the system's through pkg-config.
  set(LYCHEE_FFMPEG_ROOT "" CACHE PATH "Prebuilt FFmpeg to use instead of pkg-config")
  if(LYCHEE_FFMPEG_ROOT)
    add_library(lychee_ffmpeg INTERFACE)
    # SYSTEM: FFmpeg's headers are not held to the project's warnings.
    target_include_directories(lychee_ffmpeg SYSTEM INTERFACE
      "${LYCHEE_FFMPEG_ROOT}/include")
    # find_library() keeps what it found in the cache: after a change of
    # root it would link the old root's libraries with the new headers.
    if(NOT LYCHEE_FFMPEG_ROOT STREQUAL "${LYCHEE_FFMPEG_FOUND_ROOT}")
      foreach(lib avformat avcodec swresample swscale avutil)
        unset(LYCHEE_FFMPEG_${lib} CACHE)
      endforeach()
      set(LYCHEE_FFMPEG_FOUND_ROOT "${LYCHEE_FFMPEG_ROOT}" CACHE INTERNAL "")
    endif()
    foreach(lib avformat avcodec swresample swscale avutil)
      find_library(LYCHEE_FFMPEG_${lib} ${lib} PATHS "${LYCHEE_FFMPEG_ROOT}/lib"
        NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH REQUIRED)
      add_library(lychee_ffmpeg_${lib} SHARED IMPORTED)
      set_target_properties(lychee_ffmpeg_${lib} PROPERTIES
        IMPORTED_LOCATION "${LYCHEE_FFMPEG_${lib}}")
      target_link_libraries(lychee_ffmpeg INTERFACE lychee_ffmpeg_${lib})
    endforeach()
    target_link_libraries(lychee PRIVATE lychee_ffmpeg)
  else()
    pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET
      libavformat libavcodec libavutil libswresample libswscale)
    target_link_libraries(lychee PRIVATE PkgConfig::FFMPEG)
  endif()
  target_compile_definitions(lychee PRIVATE LYCHEE_WITH_FFMPEG=1)
endif()

find_package(Threads REQUIRED)
target_link_libraries(lychee PRIVATE Threads::Threads)

add_executable(lychee_unittests
  main.cc
  annexb_test.cc
  apple_frame_converter_test.cc
  buffer_pool_test.cc
  c_api_test.cc
  crypto_test.cc
  audio_gain_test.cc
  audio_renderer_algorithm_test.cc
  audio_timestamp_follower_test.cc
  cpu_frame_converter_test.cc
  data_source_test.cc
  error_test.cc
  external_subtitles_test.cc
  decode_order_timestamps_test.cc
  frame_rate_estimator_test.cc
  frame_scaler_test.cc
  live_demuxer_test.cc
  live_timeline_test.cc
  loop_timeline_test.cc
  media_clock_test.cc
  packet_history_test.cc
  packet_queue_test.cc
  pgs_subtitle_decoder_test.cc
  player_stats_test.cc
  player_test.cc
  resampler_test.cc
  subtitle_file_test.cc
  subtitle_renderer_test.cc
  text_subtitle_decoder_test.cc
  video_renderer_algorithm_test.cc
  vsync_estimator_test.cc
)
# The FFmpeg-free Matroska demuxer and text subtitle decoder are built into
# the library only without FFmpeg; the tests compile them where it lacks
# them, so the FFmpeg builds (CI) run their tests too.
get_target_property(_lychee_sources lychee SOURCES)
set(_lychee_test_sources)
foreach(_source src/backends/matroska/matroska_demuxer.cc
                src/media/text_subtitle_decoder.cc)
  if(NOT _source IN_LIST _lychee_sources)
    list(APPEND _lychee_test_sources ../${_source})
  endif()
endforeach()
# The demuxer needs OpenDataSource(), which uses fseeko (not on Windows)
# and on Apple the NSURLSession client.
if(NOT WIN32)
  target_sources(lychee_unittests PRIVATE matroska_demuxer_test.cc)
  if(NOT src/media/data_source.cc IN_LIST _lychee_sources)
    list(APPEND _lychee_test_sources
      ../src/assembly/data_source_factory.cc
      ../src/media/data_source.cc)
    if(APPLE)
      list(APPEND _lychee_test_sources ../src/backends/apple/http_data_source.mm)
      set_source_files_properties(../src/backends/apple/http_data_source.mm
        PROPERTIES COMPILE_OPTIONS -fobjc-arc)
      target_link_libraries(lychee_unittests PRIVATE "-framework Foundation")
    endif()
  endif()
else()
  list(REMOVE_ITEM _lychee_test_sources ../src/backends/matroska/matroska_demuxer.cc)
endif()
target_sources(lychee_unittests PRIVATE ${_lychee_test_sources})
if(WIN32)
  target_sources(lychee_unittests PRIVATE d3d11_video_processor_test.cc)
endif()

if(ANDROID AND NOT LYCHEE_WITH_FFMPEG)
  target_sources(lychee_unittests PRIVATE media_codec_audio_decoder_test.cc)
endif()
if(ANDROID)
  target_sources(lychee_unittests PRIVATE ffmpeg_extension_test.cc)
  add_library(lychee_ffmpeg_mismatch SHARED ffmpeg_extension_mismatch.cc)
  target_include_directories(lychee_ffmpeg_mismatch PRIVATE ../src)
  target_compile_features(lychee_ffmpeg_mismatch PRIVATE cxx_std_20)
  add_dependencies(lychee_unittests lychee_ffmpeg_mismatch)

  # Inject unavailable input buffers without changing the shipped decoder.
  add_executable(lychee_android_thumbnail_test android_thumbnail_test.cc)
  target_link_libraries(lychee_android_thumbnail_test PRIVATE lychee)
  target_compile_features(lychee_android_thumbnail_test PRIVATE cxx_std_20)
  target_link_options(lychee_android_thumbnail_test PRIVATE
    -Wl,--wrap=AMediaCodec_dequeueInputBuffer)
endif()
# The tests reach into the library's internals.
target_include_directories(lychee_unittests PRIVATE ../src)
target_link_libraries(lychee_unittests PRIVATE lychee)
target_compile_features(lychee_unittests PRIVATE cxx_std_20)
if(MSVC)
  # As for the library: the tests' text literals are UTF-8, not the system
  # code page (936 on a Chinese Windows warns and misreads them).
  target_compile_options(lychee_unittests PRIVATE /utf-8)
endif()
add_test(NAME lychee_unittests COMMAND lychee_unittests)

# The standalone audio parsers use only DataSource and portable configs.
if(APPLE OR WIN32 OR ANDROID OR LYCHEE_WITH_FFMPEG)
  target_sources(lychee_unittests PRIVATE audio_demuxer_test.cc legacy_demuxer_test.cc)
endif()

# The own DASH, HLS and MP4 demuxers: in every build but Linux without
# FFmpeg (core/CMakeLists.txt).
if(APPLE OR WIN32 OR ANDROID OR LYCHEE_WITH_FFMPEG)
  target_sources(lychee_unittests PRIVATE dash_test.cc hls_playlist_test.cc mp4_demuxer_test.cc mp4_subtitle_test.cc)
endif()
if(APPLE)
  target_sources(lychee_unittests PRIVATE
    fuzz_regressions_test.cc mp2t_test.cc)
  # Only macOS can force software VideoToolbox decoding.
  if(NOT IOS)
    target_sources(lychee_unittests PRIVATE vt_video_decoder_test.cc)
  endif()
  # Inputs the fuzzers crashed on, replayed by a test.
  target_compile_definitions(lychee_unittests PRIVATE
    LYCHEE_FUZZ_REGRESSIONS="${CMAKE_CURRENT_SOURCE_DIR}/../fuzz/regressions")
endif()

# lychee.h stays plain C99 (c_header_test.c). MSVC has no C99 mode.
if(NOT MSVC)
  add_library(lychee_c_header OBJECT c_header_test.c)
  target_link_libraries(lychee_c_header PRIVATE lychee)
  set_target_properties(lychee_c_header PROPERTIES
    C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
  target_compile_options(lychee_c_header PRIVATE -Wpedantic)
endif()

# Linux's shared HLS reader also uses the TTML/PNG normalization path.
if(UNIX AND NOT APPLE AND NOT ANDROID AND LYCHEE_WITH_FFMPEG)
  target_sources(lychee_unittests PRIVATE mp4_subtitle_test.cc)
endif()

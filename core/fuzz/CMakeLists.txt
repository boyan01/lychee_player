# The FFmpeg-free parsers' fuzz targets (tool/fuzz.sh): a project of its
# own, which compiles the parsers and what they use, not the library, so
# it builds on any Unix without the library's dependencies (FFmpeg,
# PulseAudio; PNG uses ImageIO on Apple or libpng on Linux):
#
#   cmake -S core/fuzz -B build-fuzz -DLYCHEE_FUZZ_LIBFUZZER=ON
#
# With LYCHEE_FUZZ_LIBFUZZER each target links libFuzzer (clang with its
# runtime: Homebrew's LLVM, not Apple's; apt's clang); otherwise it is a
# driver that runs the inputs it is given once each.
cmake_minimum_required(VERSION 3.20)
project(lychee_fuzz LANGUAGES C CXX)

option(LYCHEE_FUZZ_LIBFUZZER "Link the fuzzers with libFuzzer" OFF)

# The top-level project's warnings, which tool/fuzz.sh also fails on.
add_compile_options(
  "$<$<COMPILE_LANGUAGE:C,CXX,OBJC,OBJCXX>:-Wall;-Wextra;-Wimplicit-fallthrough;-Wno-missing-field-initializers>"
  "$<$<COMPILE_LANGUAGE:CXX,OBJCXX>:-Wnon-virtual-dtor>"
)

set(_src "${CMAKE_CURRENT_SOURCE_DIR}/../src")
add_library(lychee_parsers STATIC
  ${_src}/backends/audio/mp3_demuxer.cc
  ${_src}/backends/audio/flac_demuxer.cc
  ${_src}/backends/audio/wav_demuxer.cc
  ${_src}/backends/audio/adts_demuxer.cc
  ${_src}/backends/audio/ogg_demuxer.cc
  ${_src}/backends/mpegps/ps_demuxer.cc
  ${_src}/backends/avi/avi_demuxer.cc
  ${_src}/backends/flv/flv_demuxer.cc
  ${_src}/backends/dash/dash_demuxer.cc
  ${_src}/backends/dash/mpd.cc
  ${_src}/backends/dash/xml.cc
  ${_src}/backends/hls/hls_demuxer.cc
  ${_src}/backends/hls/hls_playlist.cc
  ${_src}/backends/segmented/segment_reader.cc
  ${_src}/backends/segmented/segmented_demuxer.cc
  ${_src}/backends/segmented/segmented_playlist.cc
  ${_src}/backends/matroska/ebml.cc
  ${_src}/backends/matroska/matroska_demuxer.cc
  ${_src}/backends/mp2t/ts_demuxer.cc
  ${_src}/backends/mp2t/ts_parser.cc
  ${_src}/backends/mp2t/ts_reader.cc
  ${_src}/backends/mp4/mp4_demuxer.cc
  ${_src}/backends/mp4/mp4_fragments.cc
  ${_src}/backends/mp4/mp4_moov.cc
  ${_src}/backends/mp4/mp4_subtitle.cc
  ${_src}/backends/mp4/mp4_types.cc
  ${_src}/base/crypto.cc
  ${_src}/base/log.cc
  ${_src}/base/time.cc
  ${_src}/base/url.cc
  ${_src}/assembly/data_source_factory.cc
  ${_src}/media/annexb.cc
  ${_src}/media/codec.cc
  ${_src}/media/data_source.cc
  ${_src}/media/elementary_stream.cc
  ${_src}/media/pgs_subtitle_decoder.cc
  ${_src}/media/sidx.cc
  ${_src}/media/subtitle_decoder.cc
  ${_src}/media/subtitle_file.cc
  ${_src}/media/text_subtitle_decoder.cc
)
target_include_directories(lychee_parsers PUBLIC ${_src} ../include)
target_compile_features(lychee_parsers PUBLIC cxx_std_20)
target_compile_definitions(lychee_parsers PRIVATE LYCHEE_IMPLEMENTATION=1)
find_package(Threads REQUIRED)
target_link_libraries(lychee_parsers PUBLIC Threads::Threads)
# Subtitle files in legacy encodings.
target_sources(lychee_parsers PRIVATE ${_src}/backends/iconv/text_encoding.cc)
if(APPLE)
  # OpenDataSource() reaches the NSURLSession client for http(s).
  enable_language(OBJCXX)
  target_sources(lychee_parsers PRIVATE ${_src}/backends/apple/http_data_source.mm)
  set_source_files_properties(${_src}/backends/apple/http_data_source.mm
    PROPERTIES COMPILE_OPTIONS -fobjc-arc)
  target_sources(lychee_parsers PRIVATE ${_src}/backends/apple/subtitle_image.cc)
  target_link_libraries(lychee_parsers PUBLIC "-framework Foundation" "-framework ImageIO" "-framework CoreGraphics" "-framework Accelerate" iconv)
else()
  find_package(PNG REQUIRED)
  target_sources(lychee_parsers PRIVATE ${_src}/backends/linux/subtitle_image.cc)
  target_link_libraries(lychee_parsers PUBLIC PNG::PNG)
endif()

# lychee_TARGET_fuzzer: the directory regressions/TARGET holds its inputs.
foreach(_target mp4:FuzzMp4Demuxer matroska:FuzzMatroskaDemuxer mpegts:FuzzTsDemuxer
                hls_playlist:FuzzHlsPlaylist hls:FuzzHlsDemuxer
                dash_mpd:FuzzDashMpd dash:FuzzDashDemuxer
                subtitle_file:FuzzSubtitleFile pgs:FuzzPgsSubtitle
                mp3:FuzzMp3Demuxer flac:FuzzFlacDemuxer wav:FuzzWavDemuxer
                adts:FuzzAdtsDemuxer ogg:FuzzOggDemuxer flv:FuzzFlvDemuxer avi:FuzzAviDemuxer mpegps:FuzzPsDemuxer)
  string(REPLACE ":" ";" _target "${_target}")
  list(GET _target 0 _name)
  list(GET _target 1 _function)
  set(_exe lychee_${_name}_fuzzer)
  add_executable(${_exe} fuzzer.cc)
  target_link_libraries(${_exe} PRIVATE lychee_parsers)
  target_compile_definitions(${_exe} PRIVATE LYCHEE_FUZZ_FUNCTION=${_function})
  if(LYCHEE_FUZZ_LIBFUZZER)
    target_compile_options(${_exe} PRIVATE -fsanitize=fuzzer)
    target_link_options(${_exe} PRIVATE -fsanitize=fuzzer)
  else()
    target_compile_definitions(${_exe} PRIVATE LYCHEE_FUZZ_STANDALONE=1)
  endif()
endforeach()

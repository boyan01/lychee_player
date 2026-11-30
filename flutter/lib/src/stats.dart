import 'package:flutter/foundation.dart';

/// Playback statistics, read on demand with [LycheePlayer.getStats].
///
/// Counts are since the open, across track changes.
@immutable
class LycheePlayerStats {
  const LycheePlayerStats({
    this.hardwareDecoding = false,
    this.framesRendered = 0,
    this.framesDropped = 0,
    this.videoDecoder = '',
    this.videoBuffered = Duration.zero,
    this.audioBuffered = Duration.zero,
    this.videoDecodeTime = Duration.zero,
    this.audioDecoder = '',
    this.framesDecoded = 0,
    this.videoBytesRead = 0,
    this.audioBytesRead = 0,
    this.downloadRate,
    this.startupTime = Duration.zero,
    this.rebufferCount = 0,
    this.rebufferTime = Duration.zero,
    this.seekCount = 0,
    this.lastSeekTime = Duration.zero,
    this.videoOffset = Duration.zero,
    this.audioOutputSampleRate = 0,
    this.audioOutputChannels = 0,
    this.audioOutputLatency = Duration.zero,
    this.variantBandwidth,
    this.videoFrameRate,
    this.videoColorTransfer = 0,
  });

  final bool hardwareDecoding;

  /// Frames handed to the display.
  final int framesRendered;

  /// Decoded frames skipped because a later one was due.
  final int framesDropped;
  final String videoDecoder;

  /// Media read ahead of the playback position.
  final Duration videoBuffered;
  final Duration audioBuffered;

  /// Average time decoding one video packet takes.
  final Duration videoDecodeTime;

  /// `none` without audio.
  final String audioDecoder;

  /// Frames the video decoder output, including those skipped to reach a
  /// seek target.
  final int framesDecoded;

  /// Bytes read for the selected video and audio tracks.
  final int videoBytesRead;
  final int audioBytesRead;

  /// Bits per second the input last arrived at over the network, null if
  /// unknown.
  final int? downloadRate;

  /// From the open to the first [LycheePlayerState.ready]; zero before.
  final Duration startupTime;

  /// Times playback ran out of data while playing, and the time spent so.
  final int rebufferCount;
  final Duration rebufferTime;

  /// Seeks completed, and how long the last took.
  final int seekCount;
  final Duration lastSeekTime;

  /// Average of how far ahead of the clock (the audio heard) frames are
  /// when shown; negative: behind.
  final Duration videoOffset;

  /// What the audio device plays, 0 without audio, and how far ahead of
  /// now it plays what it takes.
  final int audioOutputSampleRate;
  final int audioOutputChannels;
  final Duration audioOutputLatency;

  /// The bandwidth (bit/s) of the HLS variant on screen, null for other
  /// input.
  final int? variantBandwidth;

  /// The video's frames per second, the container's or measured from its
  /// frames; null if unknown, without video, or for variable frame rate.
  final double? videoFrameRate;

  /// The video's ITU-T H.273 transfer characteristics: 16 (PQ) and 18
  /// (HLG) are HDR; 2 if unspecified, 0 without video.
  final int videoColorTransfer;
}

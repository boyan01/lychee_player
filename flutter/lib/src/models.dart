import 'dart:ui' as ui show Image;
import 'dart:ui' show Rect, Size;

import 'package:flutter/foundation.dart';

import 'bindings.dart' as native;

/// Matches lychee_state.
enum LycheePlayerState { idle, loading, ready, buffering, ended, error }

/// Matches lychee_track_type.
enum LycheeTrackType {
  video(native.kTrackVideo),
  audio(native.kTrackAudio),
  subtitle(native.kTrackSubtitle);

  const LycheeTrackType(this.value);
  final int value;
}

/// What a [LycheePlayerValue.error] is about, for deciding what to do
/// next. Matches lychee_error_kind.
enum LycheeErrorKind {
  /// No error.
  none(native.kErrorNone),

  /// None of the others: a URL scheme without a client, cleartext http the
  /// platform refuses, ...; also any kind a newer core adds.
  other(native.kErrorOther),

  /// No answer from the server: the connection was refused, reset, timed
  /// out or closed early, the host name did not resolve, TLS failed. A
  /// retry may succeed.
  network(native.kErrorNetwork),

  /// The server answered with an HTTP status of 400 or more
  /// ([LycheePlayerValue.httpStatus]), for the URL or what it references
  /// (an HLS playlist, segment or key). 403 or 410 usually mean the URL
  /// expired: fetch a fresh one.
  http(native.kErrorHttp),

  /// A local file cannot be opened or read.
  file(native.kErrorFile),

  /// Not media this build plays, or corrupt.
  format(native.kErrorFormat),

  /// The media's audio and video use codecs no decoder on this device
  /// takes: try another quality or format.
  codec(native.kErrorCodec),

  /// A decoder failed while playing.
  decode(native.kErrorDecode),

  /// The input ended before its duration with no other cause known: a
  /// truncated file, or a connection closed too early.
  endedEarly(native.kErrorEndedEarly);

  const LycheeErrorKind(this.value);
  final int value;

  static LycheeErrorKind fromValue(int value) =>
      values.firstWhere((kind) => kind.value == value,
          orElse: () => LycheeErrorKind.other);
}

/// What a track is for, as the container says. Matches lychee_track_role.
enum LycheeTrackRole {
  main(native.kTrackRoleMain),

  /// Spoken commentary (a director's, ...).
  commentary(native.kTrackRoleCommentary),

  /// For viewers who cannot see the picture: audio description, or text
  /// describing the video.
  description(native.kTrackRoleDescription),

  /// For viewers who cannot hear the sound: captions (SDH), or audio with
  /// clearer dialog.
  hearingImpaired(native.kTrackRoleHearingImpaired);

  const LycheeTrackRole(this.value);
  final int value;
}

/// An audio, video or subtitle stream of the open media.
@immutable
class LycheeTrack {
  const LycheeTrack({
    required this.index,
    required this.type,
    required this.id,
    required this.selected,
    this.codec = '',
    this.language = '',
    this.title = '',
    this.width = 0,
    this.height = 0,
    this.sampleRate = 0,
    this.channels = 0,
    this.external = false,
    this.isDefault = false,
    this.isForced = false,
    this.role = LycheeTrackRole.main,
    this.bitrate = 0,
  });

  /// Pass to [LycheePlayer.selectTrack].
  final int index;
  final LycheeTrackType type;

  /// The container's stream index; for a subtitle file, the id
  /// [LycheePlayer.addSubtitle] gave it.
  final int id;
  final bool selected;
  final String codec;
  final String language;
  final String title;

  /// Video only: display size.
  final int width;
  final int height;

  /// Audio only.
  final int sampleRate;
  final int channels;

  /// A subtitle file [LycheePlayer.addSubtitle] added.
  final bool external;

  /// The container marks it as a track to play by default (Matroska's
  /// FlagDefault, which is set unless a file says otherwise; MP4's enabled
  /// flag; HLS `DEFAULT=YES`).
  final bool isDefault;

  /// Subtitles to show even when subtitles are off, e.g. for dialog in
  /// another language.
  final bool isForced;

  final LycheeTrackRole role;

  /// Bits per second the container declares or its sample sizes imply
  /// (HLS: the variant's `BANDWIDTH`, on its video track); 0 if unknown.
  final int bitrate;
}

/// A variant of an HLS master playlist that this build can play.
@immutable
class LycheeVariant {
  const LycheeVariant({
    required this.index,
    required this.bandwidth,
    this.width = 0,
    this.height = 0,
    this.frameRate = 0,
    this.codecs = '',
    required this.track,
    this.playing = false,
    this.selected = false,
  });

  /// Pass to [LycheePlayer.selectVariant].
  final int index;

  /// Declared bit/s.
  final int bandwidth;

  /// Picture size and frame rate; 0 if the playlist does not say.
  final int width;
  final int height;
  final double frameRate;

  /// The CODECS attribute, or empty.
  final String codecs;

  /// The [LycheeTrack.index] of the video track that plays it.
  final int track;

  /// On screen.
  final bool playing;

  /// [LycheePlayer.selectVariant] keeps to it.
  final bool selected;
}

/// The positions [LycheePlayer.seek] reaches.
@immutable
class LycheeSeekableRange {
  const LycheeSeekableRange(this.start, this.end);

  final Duration start;

  /// Null if unknown.
  final Duration? end;

  @override
  bool operator ==(Object other) =>
      other is LycheeSeekableRange && start == other.start && end == other.end;

  @override
  int get hashCode => Object.hash(start, end);
}

@immutable
class LycheePlayerValue {
  const LycheePlayerValue({
    this.state = LycheePlayerState.idle,
    this.playing = false,
    this.position = Duration.zero,
    this.duration,
    this.buffered = Duration.zero,
    this.videoSize,
    this.rotation = 0,
    this.error,
    this.errorKind = LycheeErrorKind.none,
    this.httpStatus,
    this.rate = 1.0,
    this.looping = false,
    this.seekable = false,
    this.tracks = const [],
    this.subtitle,
    this.subtitlePictures,
    this.artwork,
    this.variants = const [],
    this.seekableRange,
    this.liveEdge,
  });

  final LycheePlayerState state;

  /// Whether playback is requested; it actually advances only when [state]
  /// is [LycheePlayerState.ready]. Stays true once ended, where [play]
  /// starts from the beginning.
  final bool playing;
  final Duration position;

  /// Null for live streams or before the media is loaded.
  final Duration? duration;
  final Duration buffered;

  /// Display size before rotation; null if there is no video.
  final Size? videoSize;

  /// Clockwise rotation in degrees.
  final int rotation;

  /// Why the state is [LycheePlayerState.error], for people to read.
  final String? error;

  /// What [error] is about; [LycheeErrorKind.other] for an error from a
  /// core older than API 27.
  final LycheeErrorKind errorKind;

  /// The HTTP status for [LycheeErrorKind.http]; null if the platform's
  /// client does not say which (FFmpeg's http on Linux tells only 400,
  /// 401, 403 and 404 apart) and for other kinds.
  final int? httpStatus;

  /// Playback speed; audio keeps its pitch.
  final double rate;
  final bool looping;

  /// Whether [LycheePlayer.seek] can move playback; false until the media
  /// is loaded, for live input and on error. An http server without range
  /// requests cannot seek: seeks there are ignored.
  final bool seekable;
  final List<LycheeTrack> tracks;

  /// Subtitle text on screen, lines separated by '\n'; null if none.
  /// [LycheeVideo] draws it, unless [subtitlePictures] is set (they hold the
  /// text too).
  final String? subtitle;

  /// Bitmap subtitles (PGS, DVB, VobSub): they hold all of the subtitle,
  /// text included. [LycheeVideo]
  /// draws them. Null if none.
  final List<LycheeSubtitlePicture>? subtitlePictures;

  /// The cover picture as the media stores it, usually JPEG or PNG (for
  /// [Image.memory]); null if it has none.
  final Uint8List? artwork;

  /// The variants of an HLS master playlist; empty for other media.
  final List<LycheeVariant> variants;

  /// The positions [LycheePlayer.seek] reaches; null where [seekable] is
  /// false. Live HLS whose playlist keeps a window (an EVENT playlist, or
  /// a sliding one at least six target durations long) can seek within
  /// it: its positions count from the start of the playlist's first
  /// segment when it was opened, so playback starts above zero, at
  /// [liveEdge], and the range moves on in real time.
  final LycheeSeekableRange? seekableRange;

  /// Live HLS that can seek: the position that plays live, as it moves on;
  /// seek there to return to live. Null for other input.
  final Duration? liveEdge;

  // By value, so the player notifies its listeners only when something
  // changed. Lists compare element by element; tracks and pictures are
  // then the same objects unless the player read them again.
  @override
  bool operator ==(Object other) =>
      other is LycheePlayerValue &&
      state == other.state &&
      playing == other.playing &&
      position == other.position &&
      duration == other.duration &&
      buffered == other.buffered &&
      videoSize == other.videoSize &&
      rotation == other.rotation &&
      error == other.error &&
      errorKind == other.errorKind &&
      httpStatus == other.httpStatus &&
      rate == other.rate &&
      looping == other.looping &&
      seekable == other.seekable &&
      listEquals(tracks, other.tracks) &&
      subtitle == other.subtitle &&
      listEquals(subtitlePictures, other.subtitlePictures) &&
      listEquals(artwork, other.artwork) &&
      listEquals(variants, other.variants) &&
      seekableRange == other.seekableRange &&
      liveEdge == other.liveEdge;

  @override
  int get hashCode => Object.hash(
      state,
      playing,
      position,
      duration,
      buffered,
      videoSize,
      rotation,
      error,
      errorKind,
      httpStatus,
      rate,
      looping,
      seekable,
      Object.hashAll(tracks),
      subtitle,
      subtitlePictures == null ? null : Object.hashAll(subtitlePictures!),
      // Not the bytes: they can be megabytes.
      artwork?.length,
      Object.hashAll(variants),
      seekableRange,
      liveEdge);
}

/// A subtitle picture and where it goes on the video, in pixels of its
/// display size after rotation.
@immutable
class LycheeSubtitlePicture {
  const LycheeSubtitlePicture(this.image, this.rect);

  final ui.Image image;
  final Rect rect;
}

use std::ffi::{CString, c_char};
use std::ptr;
use std::time::Duration;

use lychee_sys as sys;

use crate::error::{Error, Result};
use crate::frame::FrameType;

#[cfg(doc)]
use crate::Player;

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Config {
    /// The frame types the caller can show, in any order; the library picks
    /// per frame. Empty plays audio only.
    pub frame_types: Vec<FrameType>,
    /// Try hardware decoding first.
    pub hardware_decoding: bool,
    /// Android: have MediaCodec render [`FrameType::AndroidSurface`] frames
    /// upright, for windows that cannot rotate what they show.
    pub rotate_surface_frames: bool,
}

impl Default for Config {
    fn default() -> Config {
        Config {
            frame_types: vec![FrameType::CpuBgra],
            hardware_decoding: true,
            rotate_surface_frames: false,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum State {
    Idle,
    /// Opening the input and filling buffers before the first frame.
    Loading,
    Ready,
    /// Waiting for data after a seek or a stall.
    Buffering,
    /// Played to the end.
    Ended,
    /// Final; [`Player::error`] says why.
    Error,
}

impl State {
    pub(crate) fn from_raw(raw: i32) -> State {
        match raw as u32 {
            sys::LYCHEE_STATE_LOADING => State::Loading,
            sys::LYCHEE_STATE_READY => State::Ready,
            sys::LYCHEE_STATE_BUFFERING => State::Buffering,
            sys::LYCHEE_STATE_ENDED => State::Ended,
            sys::LYCHEE_STATE_ERROR => State::Error,
            _ => State::Idle,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum TrackType {
    Video,
    Audio,
    /// Text subtitles (SRT, WebVTT, mov_text, ASS/SSA) and bitmap
    /// subtitles (PGS, DVB, VobSub).
    Subtitle,
}

impl TrackType {
    pub(crate) fn raw(self) -> i32 {
        (match self {
            TrackType::Video => sys::LYCHEE_TRACK_VIDEO,
            TrackType::Audio => sys::LYCHEE_TRACK_AUDIO,
            TrackType::Subtitle => sys::LYCHEE_TRACK_SUBTITLE,
        }) as i32
    }

    pub(crate) fn from_raw(raw: i32) -> Option<TrackType> {
        match raw as u32 {
            sys::LYCHEE_TRACK_VIDEO => Some(TrackType::Video),
            sys::LYCHEE_TRACK_AUDIO => Some(TrackType::Audio),
            sys::LYCHEE_TRACK_SUBTITLE => Some(TrackType::Subtitle),
            _ => None,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Event {
    StateChanged(State),
    /// Whether playback is requested ([`Player::play`] since the last pause).
    PlayingChanged(bool),
    /// Duration, tracks and video size are available.
    MediaInfo {
        duration: Option<Duration>,
    },
    /// Display size, before rotation.
    VideoSizeChanged {
        width: u32,
        height: u32,
    },
    /// The position the seek landed on.
    SeekCompleted(Duration),
    /// [`Player::error`] and [`Player::error_kind`] have the details.
    Error,
    /// A [`Player::select_track`] request was carried out.
    TracksChanged,
    /// The subtitle on screen changed: read its text with
    /// [`Player::subtitle`]. With `pictures`, it is drawn by
    /// [`Player::acquire_subtitle`] instead, text included.
    SubtitleChanged {
        pictures: bool,
    },
    /// A [`Player::add_subtitle`] request finished: `added`, the file is a
    /// subtitle track with the id it returned and is selected
    /// ([`Event::TracksChanged`] follows); otherwise it could not be read
    /// or is not a subtitle file.
    SubtitleAdded {
        id: i32,
        added: bool,
    },
    /// Another variant of an adaptive stream is on screen: its
    /// [`Variant::index`].
    VariantChanged(usize),
    /// The item [`Player::set_next`] set is now the one open: `gapless`, it
    /// went on from the one before without a gap; otherwise the player
    /// switched to it (or it failed to open, and [`Event::Error`] follows).
    /// [`Event::MediaInfo`] follows.
    ItemChanged {
        gapless: bool,
    },
}

impl Event {
    pub(crate) fn from_raw(kind: i32, arg0: i64, arg1: i64) -> Option<Event> {
        Some(match kind as u32 {
            sys::LYCHEE_EVENT_STATE_CHANGED => Event::StateChanged(State::from_raw(arg0 as i32)),
            sys::LYCHEE_EVENT_PLAYING_CHANGED => Event::PlayingChanged(arg0 != 0),
            sys::LYCHEE_EVENT_MEDIA_INFO => Event::MediaInfo {
                duration: duration(arg0),
            },
            sys::LYCHEE_EVENT_VIDEO_SIZE_CHANGED => Event::VideoSizeChanged {
                width: arg0 as u32,
                height: arg1 as u32,
            },
            sys::LYCHEE_EVENT_SEEK_COMPLETED => Event::SeekCompleted(micros(arg0)),
            sys::LYCHEE_EVENT_ERROR => Event::Error,
            sys::LYCHEE_EVENT_TRACKS_CHANGED => Event::TracksChanged,
            sys::LYCHEE_EVENT_SUBTITLE_CHANGED => Event::SubtitleChanged {
                pictures: arg1 != 0,
            },
            sys::LYCHEE_EVENT_SUBTITLE_ADDED => Event::SubtitleAdded {
                id: arg0 as i32,
                added: arg1 != 0,
            },
            sys::LYCHEE_EVENT_VARIANT_CHANGED => Event::VariantChanged(arg0 as usize),
            sys::LYCHEE_EVENT_ITEM_CHANGED => Event::ItemChanged { gapless: arg0 != 0 },
            _ => return None,
        })
    }
}

pub(crate) fn micros(us: i64) -> Duration {
    Duration::from_micros(us.max(0) as u64)
}

pub(crate) fn duration(us: i64) -> Option<Duration> {
    (us >= 0).then(|| micros(us))
}

/// What a track is for, as the container says.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default)]
pub enum TrackRole {
    #[default]
    Main,
    /// Spoken commentary (a director's, ...).
    Commentary,
    /// For viewers who cannot see the picture: audio description, or
    /// text describing the video.
    Description,
    /// For viewers who cannot hear the sound: captions (SDH), or audio
    /// with clearer dialog.
    HearingImpaired,
}

impl TrackRole {
    pub(crate) fn from_raw(raw: i32) -> TrackRole {
        match raw as u32 {
            sys::LYCHEE_TRACK_ROLE_COMMENTARY => TrackRole::Commentary,
            sys::LYCHEE_TRACK_ROLE_DESCRIPTION => TrackRole::Description,
            sys::LYCHEE_TRACK_ROLE_HEARING_IMPAIRED => TrackRole::HearingImpaired,
            _ => TrackRole::Main,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Track {
    /// The index for [`Player::select_track`].
    pub index: usize,
    pub kind: TrackType,
    /// The container's stream index; for a subtitle file, the id
    /// [`Player::add_subtitle`] returned.
    pub id: i32,
    pub selected: bool,
    pub codec: String,
    /// ISO 639 code from the container, or empty.
    pub language: String,
    pub title: String,
    /// Video: display size. Otherwise 0.
    pub width: u32,
    pub height: u32,
    /// Audio. Otherwise 0.
    pub sample_rate: u32,
    pub channels: u32,
    /// A subtitle file [`Player::add_subtitle`] added.
    pub external: bool,
    /// The container marks it as a track to play by default (Matroska's
    /// FlagDefault, which is set unless a file says otherwise; MP4's
    /// enabled flag; HLS `DEFAULT=YES`).
    pub is_default: bool,
    /// Subtitles to show even when subtitles are off, e.g. for dialog in
    /// another language.
    pub forced: bool,
    pub role: TrackRole,
    /// Bits per second the container declares or its sample sizes imply
    /// (HLS: the variant's `BANDWIDTH`, on its video track); 0 if unknown.
    pub bitrate: u64,
}

/// A variant of an HLS master playlist that this build can play.
#[derive(Debug, Clone, PartialEq)]
pub struct Variant {
    /// The index for [`Player::select_variant`].
    pub index: usize,
    /// BANDWIDTH, in bit/s.
    pub bandwidth: u64,
    /// RESOLUTION and FRAME-RATE; 0 if the playlist does not say.
    pub width: u32,
    pub height: u32,
    pub frame_rate: f64,
    /// CODECS, or empty.
    pub codecs: String,
    /// The video track ([`Track::index`]) that plays it.
    pub track: Option<usize>,
    /// On screen.
    pub playing: bool,
    /// The one [`Player::select_variant`] keeps to.
    pub selected: bool,
}

#[derive(Debug, Clone, PartialEq)]
pub struct Stats {
    pub hardware_decoding: bool,
    /// Frames handed out by [`Player::acquire_frame`], and frames skipped
    /// there because a later one was due; since the open.
    pub frames_rendered: u64,
    pub frames_dropped: u64,
    pub video_decoder: String,
    /// Media read ahead of the playback position.
    pub video_buffered: Duration,
    pub audio_buffered: Duration,
    /// Moving average of the time decoding one video packet takes.
    pub video_decode_time: Duration,
    /// `"none"` without audio.
    pub audio_decoder: String,
    /// Frames the video decoder output, including those skipped to reach a
    /// seek target.
    pub frames_decoded: u64,
    /// Bytes read for the selected video and audio tracks.
    pub video_bytes_read: u64,
    pub audio_bytes_read: u64,
    /// Bits per second the input last arrived at over the network.
    pub download_rate_bps: Option<u64>,
    /// From the open to the first [`State::Ready`]; zero before.
    pub startup_time: Duration,
    /// Times playback ran out of data while playing, and the time spent so.
    pub rebuffer_count: u64,
    pub rebuffer_time: Duration,
    /// Seeks completed, and how long the last took.
    pub seek_count: u64,
    pub last_seek_time: Duration,
    /// Moving average of how far the frame on screen is ahead of the clock
    /// (positive) or behind it, in microseconds.
    pub video_offset_us: i64,
    /// What the audio device plays: 0 without audio.
    pub audio_output_sample_rate: u32,
    pub audio_output_channels: u32,
    /// How far ahead of now the device plays the audio it takes.
    pub audio_output_latency: Duration,
    /// The HLS variant playing; `None` for other input.
    pub variant_bandwidth_bps: Option<u64>,
    /// The video's frames per second, the container's or measured from its
    /// frames; `None` if unknown, without video, or for variable frame rate.
    pub video_frame_rate: Option<f64>,
    /// The video's ITU-T H.273 transfer characteristics: 16 (PQ) and 18
    /// (HLG) are HDR; 2 if unspecified, 0 without video.
    pub video_color_transfer: i32,
}

/// Codecs of live tracks; see `lychee_codec` in `lychee.h` for the packet
/// and `config` formats.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum Codec {
    /// Annex B access units, parameter sets in band.
    H264,
    Hevc,
    /// Raw access units; `config` is the AudioSpecificConfig.
    Aac,
    /// `config` is the ALAC magic cookie.
    Alac,
}

/// A live track for [`Player::set_live_track`].
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct LiveTrack<'a> {
    /// [`TrackType::Video`] or [`TrackType::Audio`].
    pub kind: TrackType,
    /// `None` removes the track.
    pub codec: Option<Codec>,
    /// Video: the coded size if known, else 0.
    pub width: u32,
    pub height: u32,
    /// Audio.
    pub sample_rate: u32,
    pub channels: u32,
    /// Codec configuration; copied.
    pub config: &'a [u8],
}

/// What [`Player::add_subtitle_with`] takes besides the URL.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct SubtitleOptions<'a> {
    pub language: Option<&'a str>,
    pub title: Option<&'a str>,
    /// As in [`Player::add_subtitle`].
    pub encoding: Option<&'a str>,
    /// HTTP request headers for the file, as in
    /// [`Player::open_with_headers`]; the media's are not used.
    pub headers: &'a [(&'a str, &'a str)],
    /// Whether the track is selected once loaded (the default). `false`
    /// keeps the subtitle track selected before, or none.
    pub select: bool,
}

impl Default for SubtitleOptions<'_> {
    fn default() -> Self {
        SubtitleOptions {
            language: None,
            title: None,
            encoding: None,
            headers: &[],
            select: true,
        }
    }
}

/// What [`Player::open_with_options`], [`Player::switch_source`] and
/// [`Player::set_next`] take besides the URL.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct OpenOptions<'a> {
    /// HTTP request headers, as in [`Player::open_with_headers`]; they
    /// apply to the audio URLs too.
    pub headers: &'a [(&'a str, &'a str)],
    /// Audio-only inputs played with the URL as one input (DASH-style
    /// separate audio: a video-only file, an audio-only file per quality or
    /// language). Their audio tracks follow the URL's own, the first is
    /// the default unless the URL has audio, and seeks reach every file;
    /// the duration is the URL's. The open fails if one cannot be played.
    pub audio_urls: &'a [&'a str],
}

/// [`OpenOptions`] as C strings, for [`NativeOpenOptions::raw`].
pub(crate) struct NativeOpenOptions {
    headers: CString,
    _audio_urls: Vec<CString>,
    audio_pointers: Vec<*const c_char>,
}

impl NativeOpenOptions {
    pub(crate) fn new(options: &OpenOptions) -> Result<NativeOpenOptions> {
        let headers = header_lines(options.headers)?;
        let audio_urls = options
            .audio_urls
            .iter()
            .map(|url| CString::new(*url).map_err(|_| Error::new("URL contains NUL")))
            .collect::<Result<Vec<_>>>()?;
        let audio_pointers = audio_urls.iter().map(|url| url.as_ptr()).collect();
        Ok(NativeOpenOptions {
            headers,
            _audio_urls: audio_urls,
            audio_pointers,
        })
    }

    /// lychee_open_options pointing into `self`, which must outlive it.
    pub(crate) fn raw(&self) -> sys::lychee_open_options {
        sys::lychee_open_options {
            struct_size: std::mem::size_of::<sys::lychee_open_options>() as u32,
            headers: self.headers.as_ptr(),
            audio_url_count: self.audio_pointers.len() as i32,
            audio_urls: if self.audio_pointers.is_empty() {
                ptr::null()
            } else {
                self.audio_pointers.as_ptr()
            },
        }
    }
}

/// `headers` as the "Name: value" lines the C API takes; a line break in
/// a name or value, which would start another header, is an error.
pub(crate) fn header_lines(headers: &[(&str, &str)]) -> Result<CString> {
    let mut lines = String::new();
    for (name, value) in headers {
        if name.is_empty() || name.contains(['\r', '\n', ':']) || value.contains(['\r', '\n']) {
            return Err(Error::new("malformed HTTP header"));
        }
        lines.push_str(name);
        lines.push_str(": ");
        lines.push_str(value);
        lines.push_str("\r\n");
    }
    CString::new(lines).map_err(|_| Error::new("HTTP header contains NUL"))
}

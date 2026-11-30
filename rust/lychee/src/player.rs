use std::cell::Cell;
use std::ffi::{CString, c_char, c_void};
use std::mem::ManuallyDrop;
use std::ptr::{self, NonNull};
use std::sync::{Arc, Mutex};
use std::time::Duration;

use lychee_sys as sys;

use crate::error::{Error, ErrorKind, Result, check};
use crate::frame::Frame;
use crate::subtitle::Subtitle;
use crate::types::{
    Codec, Config, Event, LiveTrack, NativeOpenOptions, OpenOptions, State, Stats, SubtitleOptions,
    Track, TrackRole, TrackType, Variant, duration, header_lines, micros,
};

#[cfg(doc)]
use crate::{FrameType, now_us};

type EventCallback = dyn Fn(Event) + Send + Sync;

// What the C side's user_data points at, for the player's whole life:
// replacing the callback swaps the Arc under the lock, and the trampoline
// calls a clone outside it.
struct EventSlot(Mutex<Option<Arc<EventCallback>>>);

thread_local! {
    // Inside an event callback, on a player's control thread.
    static IN_EVENT_CALLBACK: Cell<bool> = const { Cell::new(false) };
}

unsafe extern "C" fn event_trampoline(user_data: *mut c_void, kind: i32, arg0: i64, arg1: i64) {
    let was_in_callback = IN_EVENT_CALLBACK.replace(true);
    {
        let slot = unsafe { &*(user_data as *const EventSlot) };
        let callback = slot.0.lock().unwrap().clone();
        if let (Some(callback), Some(event)) = (callback, Event::from_raw(kind, arg0, arg1)) {
            callback(event);
        }
        // Releasing the callback can drop its captured player, even when
        // the event is unknown. Keep the flag set through that release.
    }
    IN_EVENT_CALLBACK.set(was_in_callback);
}

/// A player. Every method can be called from any thread.
pub struct Player {
    raw: NonNull<sys::lychee_player>,
    // Freed after lychee_player_destroy(), which joins the thread that
    // calls the trampoline.
    events: ManuallyDrop<Box<EventSlot>>,
}

// The C ABI is thread-safe.
unsafe impl Send for Player {}
unsafe impl Sync for Player {}

impl Player {
    pub fn new(config: &Config) -> Result<Player> {
        let mut raw_config = unsafe {
            let mut c = std::mem::MaybeUninit::<sys::lychee_config>::uninit();
            sys::lychee_config_init(
                c.as_mut_ptr(),
                std::mem::size_of::<sys::lychee_config>() as u32,
            );
            c.assume_init()
        };
        raw_config.video_frame_types = config.frame_types.iter().fold(0, |m, t| m | t.bit());
        raw_config.hardware_decoding = config.hardware_decoding as i32;
        raw_config.rotate_surface_frames = config.rotate_surface_frames as i32;
        let raw = NonNull::new(unsafe { sys::lychee_player_create(&raw_config) })
            .ok_or(Error::new("cannot create a player"))?;
        let events = Box::new(EventSlot(Mutex::new(None)));
        unsafe {
            sys::lychee_player_set_event_callback(
                raw.as_ptr(),
                Some(event_trampoline),
                &*events as *const EventSlot as *mut c_void,
            );
        }
        Ok(Player {
            raw,
            events: ManuallyDrop::new(events),
        })
    }

    fn raw(&self) -> *mut sys::lychee_player {
        self.raw.as_ptr()
    }

    /// Calls `callback` with every event, on the player's control thread,
    /// replacing the previous callback. Keep it short: hand events to your
    /// own thread (a channel). If the last reference to the player goes
    /// inside the callback, the player is destroyed on another thread once
    /// the callback returns.
    pub fn on_event(&self, callback: impl Fn(Event) + Send + Sync + 'static) {
        *self.events.0.lock().unwrap() = Some(Arc::new(callback));
    }

    /// Opens a path or URL asynchronously; progress arrives as
    /// [`Event::StateChanged`]. Opening again replaces what is open and
    /// keeps volume, rate, looping and play/pause.
    pub fn open(&self, url: &str) -> Result<()> {
        let url = CString::new(url).map_err(|_| Error::new("URL contains NUL"))?;
        check(
            unsafe { sys::lychee_player_open(self.raw(), url.as_ptr()) },
            "open rejected",
        )
    }

    /// [`Player::open`], with HTTP request headers (`("User-Agent", ...)`,
    /// `("Referer", ...)`, `("Cookie", ...)`, any other) that every
    /// http(s) request of the input carries: the URL, its redirects, and
    /// for HLS every playlist, segment, key, `EXT-X-MAP` and rendition.
    pub fn open_with_headers(&self, url: &str, headers: &[(&str, &str)]) -> Result<()> {
        self.open_with_options(
            url,
            &OpenOptions {
                headers,
                ..Default::default()
            },
        )
    }

    /// [`Player::open`] with [`OpenOptions`]: request headers, separate
    /// audio inputs.
    pub fn open_with_options(&self, url: &str, options: &OpenOptions) -> Result<()> {
        let url = CString::new(url).map_err(|_| Error::new("URL contains NUL"))?;
        let options = NativeOpenOptions::new(options)?;
        check(
            unsafe {
                sys::lychee_player_open_with_options(self.raw(), url.as_ptr(), &options.raw())
            },
            "open rejected",
        )
    }

    /// Replaces what is open with `url`, the same content from elsewhere
    /// (another quality, a mirror, a fresh URL), where playback is if
    /// `keep_position`, else from the start. Until the new input is ready
    /// the state is [`State::Buffering`], and the position, duration, video
    /// size and the caller's last frame stay; play/pause, volume, rate,
    /// looping and added subtitle files are kept. Input that cannot seek
    /// plays from its start. `options` are the new input's, as for
    /// [`Player::open_with_options`]: a fresh URL usually needs the same
    /// headers. Fails inside the event callback.
    pub fn switch_source(
        &self,
        url: &str,
        keep_position: bool,
        options: &OpenOptions,
    ) -> Result<()> {
        let url = CString::new(url).map_err(|_| Error::new("URL contains NUL"))?;
        let options = NativeOpenOptions::new(options)?;
        check(
            unsafe {
                sys::lychee_player_switch_source(
                    self.raw(),
                    url.as_ptr(),
                    keep_position as i32,
                    &options.raw(),
                )
            },
            "switch rejected",
        )
    }

    /// Opens `url` in the background as the item to play when what is open
    /// ends, so that it starts without the wait of an open; `None` unsets
    /// it. When the current input ends, [`Event::ItemChanged`] says `url` is
    /// the one open, and the state does not become [`State::Ended`]. Where
    /// its default tracks continue the ones playing (the same codecs and
    /// configuration, video of the same size, audio of the same rate and
    /// channels) and both inputs can seek, it plays on without a gap;
    /// otherwise the player switches to it at the end, buffering briefly.
    /// Looping replays the current item instead, and a seek before `url`
    /// starts plays on in the current one. [`Player::open`] and
    /// [`Player::close`] unset it; [`Player::switch_source`] keeps it.
    /// `options` are `url`'s, as for [`Player::open_with_options`]. May be
    /// called from the event callback.
    pub fn set_next(&self, url: Option<&str>, options: &OpenOptions) -> Result<()> {
        let url = url
            .map(CString::new)
            .transpose()
            .map_err(|_| Error::new("URL contains NUL"))?;
        let options = NativeOpenOptions::new(options)?;
        check(
            unsafe {
                sys::lychee_player_set_next(
                    self.raw(),
                    url.as_ref().map_or(std::ptr::null(), |url| url.as_ptr()),
                    &options.raw(),
                )
            },
            "no demuxer in this build",
        )
    }

    /// Stops what is open and goes back to [`State::Idle`], releasing the
    /// decoders, the audio output and the input. The player, its event
    /// callback, volume, rate, looping and play/pause stay for the next
    /// [`Player::open`]. [`Event::StateChanged`] arrives on this thread
    /// before it returns. Fails inside the event callback.
    pub fn close(&self) -> Result<()> {
        check(
            unsafe { sys::lychee_player_close(self.raw()) },
            "close rejected (inside the event callback)",
        )
    }

    /// [`Player::open`], starting at `start`: nothing before it is shown or
    /// heard, and [`Player::position`] reports it at once. Input that
    /// cannot seek plays from its start.
    pub fn open_at(&self, url: &str, start: Duration) -> Result<()> {
        self.open(url)?;
        // While loading, a seek sets where playback starts.
        self.seek(start);
        Ok(())
    }

    /// Plays from the start again if the state is [`State::Ended`].
    pub fn play(&self) {
        unsafe { sys::lychee_player_play(self.raw()) }
    }

    pub fn pause(&self) {
        unsafe { sys::lychee_player_pause(self.raw()) }
    }

    /// Ignored where [`Player::is_seekable`] is false.
    pub fn seek(&self, position: Duration) {
        unsafe { sys::lychee_player_seek(self.raw(), position.as_micros() as i64) }
    }

    /// 0.0 - 1.0. Kept across [`Player::open`]. Moves there over 10 ms,
    /// so the change does not click, and stops a [`Player::fade`] under
    /// way.
    pub fn set_volume(&self, volume: f32) {
        unsafe { sys::lychee_player_set_volume(self.raw(), volume) }
    }

    /// Moves the volume to `volume` (0.0 - 1.0) over `duration` of audio
    /// played, e.g. to fade a track out before the next one. Goes on from
    /// where a fade under way has got to, and holds while paused; an open
    /// meanwhile starts at `volume`.
    pub fn fade(&self, volume: f32, duration: Duration) {
        unsafe { sys::lychee_player_fade(self.raw(), volume, duration.as_micros() as i64) }
    }

    /// A gain in dB (-60 to +24, 0 by default) on top of the volume, such
    /// as a ReplayGain track or album gain. Kept across opens. A boost is
    /// lowered so the loudest sample stays within full scale: `peak`, the
    /// input's largest sample (1.0 at full scale), if known; otherwise the
    /// boost comes down when the decoder first meets a louder sample,
    /// ahead of it playing.
    pub fn set_gain(&self, gain_db: f32, peak: Option<f32>) {
        unsafe { sys::lychee_player_set_gain(self.raw(), gain_db, peak.unwrap_or(0.0)) }
    }

    /// Fills `samples` with what the audio output played up to
    /// `display_time_us` ([`now_us`] timebase), mixed down to mono, after
    /// volume and gain, at [`Stats::audio_output_sample_rate`]: for
    /// visualizers. The first call starts recording what plays, so it
    /// and any time the output played nothing read as silence; recording
    /// stops a second after the last call. False without an audio track.
    pub fn audio_samples(&self, display_time_us: i64, samples: &mut [f32]) -> bool {
        let frames = i32::try_from(samples.len()).unwrap_or(i32::MAX);
        unsafe {
            sys::lychee_player_get_audio_samples(
                self.raw(),
                display_time_us,
                samples.as_mut_ptr(),
                frames,
            ) > 0
        }
    }

    /// Clamped to 0.25 - 4.0. Audio keeps its pitch.
    pub fn set_rate(&self, rate: f64) {
        unsafe { sys::lychee_player_set_rate(self.raw(), rate) }
    }

    pub fn rate(&self) -> f64 {
        unsafe { sys::lychee_player_get_rate(self.raw()) }
    }

    /// At the end, play again from the start instead of ending.
    pub fn set_looping(&self, looping: bool) {
        unsafe { sys::lychee_player_set_looping(self.raw(), looping as i32) }
    }

    pub fn is_looping(&self) -> bool {
        unsafe { sys::lychee_player_is_looping(self.raw()) != 0 }
    }

    /// Whether [`Player::seek`] can move playback: false until
    /// [`Event::MediaInfo`], for live input and at [`State::Error`]. An
    /// http server without range requests cannot seek.
    pub fn is_seekable(&self) -> bool {
        unsafe { sys::lychee_player_is_seekable(self.raw()) != 0 }
    }

    /// The positions [`Player::seek`] reaches: from 0 to the duration
    /// (`None` if unknown), or the window of live HLS, which moves on in
    /// real time. Live HLS positions count from the playlist's first
    /// segment when it was opened. `None` if the input cannot seek.
    pub fn seekable_range(&self) -> Option<(Duration, Option<Duration>)> {
        let (mut start, mut end) = (0, 0);
        let status =
            unsafe { sys::lychee_player_get_seekable_range(self.raw(), &mut start, &mut end) };
        (status == 0).then(|| (micros(start), duration(end)))
    }

    /// Live HLS that can seek: the live edge, where playback started, as
    /// it moves on; seeking there plays live again.
    pub fn live_edge(&self) -> Option<Duration> {
        duration(unsafe { sys::lychee_player_get_live_edge(self.raw()) })
    }

    pub fn state(&self) -> State {
        State::from_raw(unsafe { sys::lychee_player_get_state(self.raw()) })
    }

    /// Whether playback is requested; stays true at [`State::Ended`].
    pub fn is_playing(&self) -> bool {
        unsafe { sys::lychee_player_is_playing(self.raw()) != 0 }
    }

    pub fn position(&self) -> Duration {
        micros(unsafe { sys::lychee_player_get_position(self.raw()) })
    }

    /// `None` if unknown (live streams).
    pub fn duration(&self) -> Option<Duration> {
        duration(unsafe { sys::lychee_player_get_duration(self.raw()) })
    }

    pub fn buffered_position(&self) -> Duration {
        micros(unsafe { sys::lychee_player_get_buffered_position(self.raw()) })
    }

    /// Display size, before rotation; `None` without video.
    pub fn video_size(&self) -> Option<(u32, u32)> {
        let (mut width, mut height) = (0, 0);
        unsafe { sys::lychee_player_get_video_size(self.raw(), &mut width, &mut height) };
        (width > 0 && height > 0).then_some((width as u32, height as u32))
    }

    /// Clockwise rotation to apply when showing frames: 0, 90, 180 or 270.
    pub fn rotation(&self) -> u32 {
        unsafe { sys::lychee_player_get_video_rotation(self.raw()) as u32 }
    }

    pub fn error(&self) -> Option<String> {
        read_string(|buffer, size| unsafe {
            sys::lychee_player_get_error(self.raw(), buffer, size)
        })
    }

    /// What [`Player::error`] is about; `None` without an error.
    pub fn error_kind(&self) -> Option<ErrorKind> {
        let mut status = 0;
        let kind = unsafe { sys::lychee_player_get_error_code(self.raw(), &mut status) };
        ErrorKind::from_raw(kind, status)
    }

    /// Available from [`Event::MediaInfo`] on.
    pub fn tracks(&self) -> Vec<Track> {
        let count = unsafe { sys::lychee_player_get_track_count(self.raw()) };
        (0..count).filter_map(|index| self.track(index)).collect()
    }

    fn track(&self, index: i32) -> Option<Track> {
        let mut info: sys::lychee_track_info = unsafe { std::mem::zeroed() };
        info.struct_size = size_of::<sys::lychee_track_info>() as u32;
        if unsafe { sys::lychee_player_get_track_info(self.raw(), index, &mut info) } != 0 {
            return None;
        }
        Some(Track {
            index: index as usize,
            kind: TrackType::from_raw(info.type_)?,
            id: info.id,
            selected: info.selected != 0,
            codec: c_array(&info.codec),
            language: c_array(&info.language),
            title: c_array(&info.title),
            width: info.width as u32,
            height: info.height as u32,
            sample_rate: info.sample_rate as u32,
            channels: info.channels as u32,
            external: info.external != 0,
            is_default: info.is_default != 0,
            forced: info.forced != 0,
            role: TrackRole::from_raw(info.role),
            bitrate: info.bitrate.max(0) as u64,
        })
    }

    /// Switches the `kind` track to track `index` (a [`Track::index`]), or
    /// turns `kind` off with `None`. [`Event::TracksChanged`] follows.
    pub fn select_track(&self, kind: TrackType, index: Option<usize>) -> Result<()> {
        let index = index.map_or(-1, |i| i as i32);
        check(
            unsafe { sys::lychee_player_select_track(self.raw(), kind.raw(), index) },
            "track selection rejected",
        )
    }

    /// The variants of an HLS master playlist that this build can play, in
    /// the playlist's order; available from [`Event::MediaInfo`] on.
    pub fn variants(&self) -> Vec<Variant> {
        let count = unsafe { sys::lychee_player_get_variant_count(self.raw()) };
        (0..count).filter_map(|index| self.variant(index)).collect()
    }

    fn variant(&self, index: i32) -> Option<Variant> {
        let mut info: sys::lychee_variant_info = unsafe { std::mem::zeroed() };
        info.struct_size = size_of::<sys::lychee_variant_info>() as u32;
        if unsafe { sys::lychee_player_get_variant_info(self.raw(), index, &mut info) } != 0 {
            return None;
        }
        Some(Variant {
            index: index as usize,
            bandwidth: info.bandwidth.max(0) as u64,
            width: info.width as u32,
            height: info.height as u32,
            frame_rate: info.frame_rate,
            codecs: c_array(&info.codecs),
            track: (info.track >= 0).then_some(info.track as usize),
            playing: info.playing != 0,
            selected: info.selected != 0,
        })
    }

    /// Plays variant `index` (a [`Variant::index`]) only, or adapts again
    /// with `None`: one on the adaptive track from the next segment read,
    /// another by a video track switch. [`Event::VariantChanged`] follows
    /// once it is on screen.
    pub fn select_variant(&self, index: Option<usize>) -> Result<()> {
        let index = index.map_or(-1, |i| i as i32);
        check(
            unsafe { sys::lychee_player_select_variant(self.raw(), index) },
            "variant selection rejected",
        )
    }

    /// The highest BANDWIDTH (bit/s) automatic variant selection plays;
    /// `None` for no limit. Kept across [`Player::open`].
    pub fn set_max_bitrate(&self, bitrate: Option<u64>) {
        let bitrate = bitrate.map_or(0, |b| b.min(i64::MAX as u64) as i64);
        unsafe { sys::lychee_player_set_max_bitrate(self.raw(), bitrate) }
    }

    /// Loads the subtitle file `url` (a path, file:// or http(s)://
    /// URL; SubRip, WebVTT or ASS/SSA) in the background and adds it as a
    /// subtitle track of the media opened last, after the container's,
    /// its cue times counting from the start of the media. Once loaded it
    /// is selected; [`Event::SubtitleAdded`] with the returned id says how
    /// it went. Opening other media drops it.
    ///
    /// Without a byte order mark, the text is in `encoding`, an IANA name
    /// such as `"GB18030"`, `"Big5"`, `"Shift_JIS"` or `"windows-1251"`;
    /// `None` reads UTF-8, or guesses between GB18030 (GBK), Big5 and
    /// windows-1252 when the file is not UTF-8.
    pub fn add_subtitle(
        &self,
        url: &str,
        language: Option<&str>,
        title: Option<&str>,
        encoding: Option<&str>,
    ) -> Result<i32> {
        self.add_subtitle_with(
            url,
            &SubtitleOptions {
                language,
                title,
                encoding,
                ..SubtitleOptions::default()
            },
        )
    }

    /// [`Player::add_subtitle`] with HTTP request headers for `url`, and
    /// with [`SubtitleOptions::select`] `false` adding the track without
    /// selecting it.
    pub fn add_subtitle_with(&self, url: &str, options: &SubtitleOptions) -> Result<i32> {
        let url = CString::new(url).map_err(|_| Error::new("URL contains NUL"))?;
        let text = |s: Option<&str>| {
            s.map(CString::new)
                .transpose()
                .map_err(|_| Error::new("text contains NUL"))
        };
        let language = text(options.language)?;
        let title = text(options.title)?;
        let encoding = text(options.encoding)?;
        let headers = header_lines(options.headers)?;
        let pointer = |s: &Option<CString>| s.as_ref().map_or(std::ptr::null(), |s| s.as_ptr());
        let raw = sys::lychee_subtitle_options {
            struct_size: std::mem::size_of::<sys::lychee_subtitle_options>() as u32,
            language: pointer(&language),
            title: pointer(&title),
            encoding: pointer(&encoding),
            headers: headers.as_ptr(),
            keep_selection: (!options.select).into(),
        };
        let id =
            unsafe { sys::lychee_player_add_subtitle_with_options(self.raw(), url.as_ptr(), &raw) };
        if id < 0 {
            return Err(Error::new("nothing open to add a subtitle to"));
        }
        Ok(id)
    }

    /// Shows the subtitles of every track `delay_us` microseconds later;
    /// negative shows them earlier (a container's only as far as the read
    /// is ahead, usually a few seconds). Kept across [`Player::open`].
    pub fn set_subtitle_delay(&self, delay_us: i64) {
        unsafe { sys::lychee_player_set_subtitle_delay(self.raw(), delay_us) }
    }

    /// The subtitle text showing at `display_time_us` ([`now_us`]
    /// timebase; 0 for now), lines separated by `'\n'`.
    pub fn subtitle(&self, display_time_us: i64) -> Option<String> {
        read_string(|buffer, size| unsafe {
            sys::lychee_player_get_subtitle(self.raw(), display_time_us, buffer, size)
        })
    }

    /// The subtitle pictures showing at `display_time_us` ([`now_us`]
    /// timebase; 0 for now), laid out on a `width` x `height` canvas the
    /// video fills (0 x 0: the video's size), or `None` if there are none.
    /// Call it every frame while [`Event::SubtitleChanged`] said
    /// `pictures`, and redraw when [`Subtitle::id`] changes.
    pub fn acquire_subtitle(
        &self,
        display_time_us: i64,
        width: u32,
        height: u32,
    ) -> Option<Subtitle> {
        let raw = unsafe {
            sys::lychee_player_acquire_subtitle(
                self.raw(),
                display_time_us,
                width as i32,
                height as i32,
            )
        };
        NonNull::new(raw).map(Subtitle::from_raw)
    }

    /// The container tag `key` ("title", "artist", "album", ...).
    pub fn metadata(&self, key: &str) -> Option<String> {
        let key = CString::new(key).ok()?;
        read_string(|buffer, size| unsafe {
            sys::lychee_player_get_metadata(self.raw(), key.as_ptr(), buffer, size)
        })
    }

    /// The cover picture as the container stores it, usually JPEG or PNG.
    pub fn artwork(&self) -> Option<Vec<u8>> {
        let size = unsafe { sys::lychee_player_get_artwork(self.raw(), std::ptr::null_mut(), 0) };
        if size < 0 {
            return None;
        }
        let mut artwork = vec![0u8; size as usize];
        let copied =
            unsafe { sys::lychee_player_get_artwork(self.raw(), artwork.as_mut_ptr(), size) };
        // A reopen in between can change the picture.
        artwork.truncate(copied.clamp(0, size) as usize);
        Some(artwork)
    }

    pub fn stats(&self) -> Stats {
        let mut stats: sys::lychee_stats = unsafe { std::mem::zeroed() };
        stats.struct_size = size_of::<sys::lychee_stats>() as u32;
        unsafe { sys::lychee_player_get_stats(self.raw(), &mut stats) };
        Stats {
            hardware_decoding: stats.hardware_decoding != 0,
            frames_rendered: stats.frames_rendered as u64,
            frames_dropped: stats.frames_dropped as u64,
            video_decoder: c_array(&stats.video_decoder),
            video_buffered: micros(stats.video_buffered_us),
            audio_buffered: micros(stats.audio_buffered_us),
            video_decode_time: micros(stats.video_decode_time_us),
            audio_decoder: c_array(&stats.audio_decoder),
            frames_decoded: stats.frames_decoded as u64,
            video_bytes_read: stats.video_bytes_read as u64,
            audio_bytes_read: stats.audio_bytes_read as u64,
            download_rate_bps: u64::try_from(stats.download_rate_bps).ok(),
            startup_time: micros(stats.startup_time_us),
            rebuffer_count: stats.rebuffer_count as u64,
            rebuffer_time: micros(stats.rebuffer_time_us),
            seek_count: stats.seek_count as u64,
            last_seek_time: micros(stats.last_seek_time_us),
            video_offset_us: stats.video_offset_us,
            audio_output_sample_rate: stats.audio_output_sample_rate as u32,
            audio_output_channels: stats.audio_output_channels as u32,
            audio_output_latency: micros(stats.audio_output_latency_us),
            variant_bandwidth_bps: u64::try_from(stats.variant_bandwidth_bps)
                .ok()
                .filter(|&bps| bps > 0),
            video_frame_rate: Some(stats.video_frame_rate).filter(|&fps| fps > 0.0),
            video_color_transfer: stats.video_color_transfer,
        }
    }

    /// Whether the frame for `display_time_us` ([`now_us`] timebase)
    /// differs from the last one acquired. Call it once per vsync with that
    /// vsync's display time, even when you do not redraw: the library
    /// estimates the vsync interval from these calls.
    pub fn has_new_frame(&self, display_time_us: i64) -> bool {
        unsafe { sys::lychee_player_has_new_frame(self.raw(), display_time_us) != 0 }
    }

    /// The frame to show at `display_time_us`, or `None` if there is none
    /// yet. It may outlive the player.
    pub fn acquire_frame(&self, display_time_us: i64) -> Option<Frame> {
        let raw = unsafe { sys::lychee_player_acquire_frame(self.raw(), display_time_us) };
        NonNull::new(raw).map(Frame::from_raw)
    }

    /// Stops what is open and plays packets pushed with
    /// [`Player::push_live_packet`] as they arrive, at least `latency`
    /// after they do (zero for 80 ms).
    pub fn open_live(&self, latency: Duration) -> Result<()> {
        let config = sys::lychee_live_config {
            struct_size: size_of::<sys::lychee_live_config>() as u32,
            latency_us: latency.as_micros() as i64,
        };
        check(
            unsafe { sys::lychee_player_open_live(self.raw(), &config) },
            "live open rejected",
        )
    }

    /// Declares, changes or removes a live track. Packets pushed afterwards
    /// belong to the new codec.
    pub fn set_live_track(&self, track: &LiveTrack<'_>) -> Result<()> {
        let codec = match track.codec {
            None => sys::LYCHEE_CODEC_NONE,
            Some(Codec::H264) => sys::LYCHEE_CODEC_H264,
            Some(Codec::Hevc) => sys::LYCHEE_CODEC_HEVC,
            Some(Codec::Aac) => sys::LYCHEE_CODEC_AAC,
            Some(Codec::Alac) => sys::LYCHEE_CODEC_ALAC,
        };
        let raw = sys::lychee_live_track {
            struct_size: size_of::<sys::lychee_live_track>() as u32,
            type_: track.kind.raw(),
            codec: codec as i32,
            width: track.width as i32,
            height: track.height as i32,
            sample_rate: track.sample_rate as i32,
            channels: track.channels as i32,
            config: track.config.as_ptr(),
            config_size: track.config.len() as i32,
        };
        check(
            unsafe { sys::lychee_player_set_live_track(self.raw(), &raw) },
            "live track rejected",
        )
    }

    /// Queues one packet of a declared live track. `pts_us` is on the
    /// sender's clock, the same for audio and video; `data` is copied.
    pub fn push_live_packet(&self, kind: TrackType, pts_us: i64, data: &[u8]) -> Result<()> {
        let packet = sys::lychee_live_packet {
            struct_size: size_of::<sys::lychee_live_packet>() as u32,
            type_: kind.raw(),
            pts_us,
            data: data.as_ptr(),
            size: data.len() as i32,
        };
        check(
            unsafe { sys::lychee_player_push_live_packet(self.raw(), &packet) },
            "live packet rejected",
        )
    }

    /// Drops what was pushed of `kind` (`None` for both) and not played yet.
    pub fn flush_live(&self, kind: Option<TrackType>) -> Result<()> {
        let kind = kind.map_or(0, TrackType::raw);
        check(
            unsafe { sys::lychee_player_flush_live(self.raw(), kind) },
            "live flush rejected",
        )
    }

    /// Recreates video decoding after platform invalidation, keeping playback state.
    pub fn rebuild_video_decoder(&self) {
        unsafe { sys::lychee_player_rebuild_video_decoder(self.raw()) }
    }

    /// Changes the video device frames are decoded on, or none.
    ///
    /// # Safety
    ///
    /// `device` must be a valid `lychee_video_device` (`struct_size` set)
    /// whose handle is valid for the device's type.
    pub unsafe fn set_video_device(&self, device: Option<&sys::lychee_video_device>) -> Result<()> {
        let device = device.map_or(ptr::null(), |d| d as *const _);
        check(
            unsafe { sys::lychee_player_set_video_device(self.raw(), device) },
            "video device not supported",
        )
    }

    /// Android: the `ANativeWindow*` that [`FrameType::AndroidSurface`]
    /// frames are rendered into, or null to detach it.
    ///
    /// # Safety
    ///
    /// `surface` must be null or a valid `ANativeWindow*`; the library takes
    /// its own reference.
    pub unsafe fn set_video_surface(&self, surface: *mut c_void) {
        unsafe { sys::lychee_player_set_video_surface(self.raw(), surface) }
    }
}

impl Drop for Player {
    fn drop(&mut self) {
        // Moves what the destroy needs to another thread.
        struct Owned(NonNull<sys::lychee_player>, ManuallyDrop<Box<EventSlot>>);
        unsafe impl Send for Owned {}
        impl Owned {
            fn destroy(mut self) {
                // Joins the player's threads: no event is delivered after
                // this, so the slot can go.
                unsafe {
                    sys::lychee_player_destroy(self.0.as_ptr());
                    ManuallyDrop::drop(&mut self.1);
                }
            }
        }
        let events = unsafe { ManuallyDrop::take(&mut self.events) };
        let owned = Owned(self.raw, ManuallyDrop::new(events));
        if !IN_EVENT_CALLBACK.get() {
            owned.destroy();
            return;
        }
        // The last reference went inside an event callback (a `Weak`
        // upgraded there): destroying here would join the thread the
        // callback runs on. Destroy once the callback has returned. If no
        // thread can start, leak the player rather than abort: dropping
        // `owned` unrun frees nothing.
        let _ = std::thread::Builder::new()
            .name("lychee-destroy".into())
            .spawn(move || owned.destroy());
    }
}

// Reads a string from a C function that copies it into a buffer and returns
// its full length (negative or 0: none), growing the buffer once if needed.
fn read_string(read: impl Fn(*mut c_char, i32) -> i32) -> Option<String> {
    let mut buffer = vec![0u8; 256];
    let mut len = read(buffer.as_mut_ptr().cast(), buffer.len() as i32);
    // -1: no such value.
    if len <= 0 {
        return None;
    }
    if len as usize >= buffer.len() {
        buffer.resize(len as usize + 1, 0);
        len = read(buffer.as_mut_ptr().cast(), buffer.len() as i32);
        if len <= 0 {
            return None;
        }
    }
    buffer.truncate((len as usize).min(buffer.len() - 1));
    Some(String::from_utf8_lossy(&buffer).into_owned())
}

fn c_array(chars: &[c_char]) -> String {
    let bytes: Vec<u8> = chars
        .iter()
        .take_while(|&&c| c != 0)
        .map(|&c| c as u8)
        .collect();
    String::from_utf8_lossy(&bytes).into_owned()
}

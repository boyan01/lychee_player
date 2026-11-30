//! Safe bindings to lychee_player's C ABI.
//!
//! The library plays files, network streams and pushed live input, and
//! never renders: once per vsync, ask [`Player::has_new_frame`] whether the
//! frame for that vsync's display time (the [`now_us`] timebase) changed,
//! and take it with [`Player::acquire_frame`]. A [`Frame`] is a CPU image
//! or a native handle (`CVPixelBufferRef`, `ID3D11Texture2D*`, a dmabuf),
//! released when dropped.

mod error;
mod frame;
mod log;
mod player;
mod subtitle;
mod thumbnailer;
mod types;

pub use lychee_sys as sys;

pub use crate::error::{Error, ErrorKind, Result};
pub use crate::frame::{Frame, FrameType};
pub use crate::log::{LogLevel, set_log_callback, set_log_level};
pub use crate::player::Player;
pub use crate::subtitle::{Subtitle, SubtitleImage};
pub use crate::thumbnailer::Thumbnailer;
pub use crate::types::{
    Codec, Config, Event, LiveTrack, OpenOptions, State, Stats, SubtitleOptions, Track, TrackRole,
    TrackType, Variant,
};

/// Version of the C ABI the library implements (`LYCHEE_API_VERSION`).
pub fn api_version() -> i32 {
    unsafe { sys::lychee_api_version() }
}

/// The monotonic clock display times are in, in microseconds. On Apple
/// platforms this is `mach_absolute_time()`.
pub fn now_us() -> i64 {
    unsafe { sys::lychee_now_us() }
}

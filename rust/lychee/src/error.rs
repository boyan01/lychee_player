use std::fmt;

use lychee_sys as sys;

#[cfg(doc)]
use crate::Player;

/// A request the library rejected, or arguments it cannot take (a string
/// with a NUL in it).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Error(&'static str);

impl Error {
    pub(crate) const fn new(message: &'static str) -> Self {
        Error(message)
    }
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "lychee: {}", self.0)
    }
}

impl std::error::Error for Error {}

pub type Result<T> = std::result::Result<T, Error>;

pub(crate) fn check(status: i32, what: &'static str) -> Result<()> {
    if status == 0 {
        Ok(())
    } else {
        Err(Error::new(what))
    }
}

/// What a [`Player::error`] is about, for deciding what to do next.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum ErrorKind {
    /// None of the others (a URL scheme without a client, cleartext http
    /// the platform refuses, ...), and kinds a newer core adds.
    Other,
    /// No answer from the server: the connection was refused, reset,
    /// timed out or closed early, the host name did not resolve, TLS
    /// failed. A retry may succeed.
    Network,
    /// The server answered with an HTTP status of 400 or more, for the
    /// URL or what it references (an HLS playlist, segment or key); `None`
    /// if the client does not say which (FFmpeg's http on Linux tells
    /// only 400, 401, 403 and 404 apart). 403 or 410 usually mean the URL
    /// expired.
    Http { status: Option<u16> },
    /// A local file cannot be opened or read.
    File,
    /// Not media this build plays, or corrupt.
    Format,
    /// The media's audio and video use codecs no decoder on this device
    /// takes: try another quality or format.
    Codec,
    /// A decoder failed while playing.
    Decode,
    /// The input ended before its duration with no other cause known: a
    /// truncated file, or a connection closed too early.
    EndedEarly,
}

impl ErrorKind {
    pub(crate) fn from_raw(raw: i32, status: i32) -> Option<ErrorKind> {
        Some(match raw as u32 {
            sys::LYCHEE_ERROR_NONE => return None,
            sys::LYCHEE_ERROR_NETWORK => ErrorKind::Network,
            sys::LYCHEE_ERROR_HTTP => ErrorKind::Http {
                status: u16::try_from(status).ok().filter(|&status| status > 0),
            },
            sys::LYCHEE_ERROR_FILE => ErrorKind::File,
            sys::LYCHEE_ERROR_FORMAT => ErrorKind::Format,
            sys::LYCHEE_ERROR_CODEC => ErrorKind::Codec,
            sys::LYCHEE_ERROR_DECODE => ErrorKind::Decode,
            sys::LYCHEE_ERROR_ENDED_EARLY => ErrorKind::EndedEarly,
            _ => ErrorKind::Other,
        })
    }
}

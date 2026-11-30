use std::ffi::{CStr, c_char, c_void};
use std::ptr;
use std::sync::{Arc, RwLock};

use lychee_sys as sys;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum LogLevel {
    Error,
    Warning,
    Info,
    Debug,
    Verbose,
}

impl LogLevel {
    fn from_raw(level: i32) -> LogLevel {
        match level as u32 {
            sys::LYCHEE_LOG_ERROR => LogLevel::Error,
            sys::LYCHEE_LOG_WARNING => LogLevel::Warning,
            sys::LYCHEE_LOG_INFO => LogLevel::Info,
            sys::LYCHEE_LOG_DEBUG => LogLevel::Debug,
            _ => LogLevel::Verbose,
        }
    }
}

pub fn set_log_level(level: LogLevel) {
    let raw = match level {
        LogLevel::Error => sys::LYCHEE_LOG_ERROR,
        LogLevel::Warning => sys::LYCHEE_LOG_WARNING,
        LogLevel::Info => sys::LYCHEE_LOG_INFO,
        LogLevel::Debug => sys::LYCHEE_LOG_DEBUG,
        LogLevel::Verbose => sys::LYCHEE_LOG_VERBOSE,
    };
    unsafe { sys::lychee_set_log_level(raw as i32) }
}

type LogCallback = dyn Fn(LogLevel, &str) + Send + Sync;

// The library's log sink is global and may be called from any thread while
// it is replaced, so the C side always points at one trampoline, which
// takes the current callback out of this lock.
static LOG_CALLBACK: RwLock<Option<Arc<LogCallback>>> = RwLock::new(None);

/// Sends the library's log lines to `callback` (any thread) instead of
/// stderr; `None` restores stderr.
pub fn set_log_callback(callback: Option<Box<LogCallback>>) {
    let installed = callback.is_some();
    *LOG_CALLBACK.write().unwrap() = callback.map(Arc::from);
    let trampoline: sys::lychee_log_callback = if installed {
        Some(log_trampoline)
    } else {
        None
    };
    unsafe { sys::lychee_set_log_callback(trampoline, ptr::null_mut()) }
}

unsafe extern "C" fn log_trampoline(_: *mut c_void, level: i32, message: *const c_char) {
    let callback = LOG_CALLBACK.read().unwrap().clone();
    if let (Some(callback), false) = (callback, message.is_null()) {
        let message = unsafe { CStr::from_ptr(message) }.to_string_lossy();
        callback(LogLevel::from_raw(level), &message);
    }
}

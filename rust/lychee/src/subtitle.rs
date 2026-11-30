use std::fmt;
use std::ptr::NonNull;

use lychee_sys as sys;

#[cfg(doc)]
use crate::Player;

/// A decoded frame, released when dropped.
/// Subtitle pictures from [`Player::acquire_subtitle`]. They may outlive
/// the player.
pub struct Subtitle {
    raw: NonNull<sys::lychee_subtitle>,
}

// Immutable; owns a reference to its pictures.
unsafe impl Send for Subtitle {}
unsafe impl Sync for Subtitle {}

/// One picture of a [`Subtitle`].
#[derive(Debug, Clone, Copy)]
pub struct SubtitleImage<'a> {
    /// Where to draw it on the canvas.
    pub x: i32,
    pub y: i32,
    pub width: u32,
    pub height: u32,
    /// Premultiplied RGBA, `stride` bytes a row, scaled to `width` x
    /// `height` when drawn.
    pub bitmap_width: u32,
    pub bitmap_height: u32,
    pub stride: usize,
    pub data: &'a [u8],
}

impl Subtitle {
    pub(crate) fn from_raw(raw: NonNull<sys::lychee_subtitle>) -> Subtitle {
        Subtitle { raw }
    }

    /// The same for the same pictures, different otherwise.
    pub fn id(&self) -> i64 {
        unsafe { sys::lychee_subtitle_get_id(self.raw.as_ptr()) }
    }

    pub fn images(&self) -> Vec<SubtitleImage<'_>> {
        let count = unsafe { sys::lychee_subtitle_get_image_count(self.raw.as_ptr()) };
        (0..count)
            .filter_map(|i| {
                let mut image: sys::lychee_subtitle_image = unsafe { std::mem::zeroed() };
                image.struct_size = size_of::<sys::lychee_subtitle_image>() as u32;
                if unsafe { sys::lychee_subtitle_get_image(self.raw.as_ptr(), i, &mut image) } != 0
                {
                    return None;
                }
                let len = image.stride as usize * image.bitmap_height as usize;
                Some(SubtitleImage {
                    x: image.x,
                    y: image.y,
                    width: image.width as u32,
                    height: image.height as u32,
                    bitmap_width: image.bitmap_width as u32,
                    bitmap_height: image.bitmap_height as u32,
                    stride: image.stride as usize,
                    data: unsafe { std::slice::from_raw_parts(image.data, len) },
                })
            })
            .collect()
    }
}

impl Drop for Subtitle {
    fn drop(&mut self) {
        unsafe { sys::lychee_subtitle_release(self.raw.as_ptr()) }
    }
}

impl fmt::Debug for Subtitle {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.debug_struct("Subtitle").field("id", &self.id()).finish()
    }
}

use std::ffi::c_void;
use std::fmt;
use std::ptr::NonNull;

use lychee_sys as sys;

#[cfg(doc)]
use crate::{Player, now_us};

/// What a frame holds; see the variants for what [`Frame::native_handle`]
/// points at.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum FrameType {
    /// 8-bit BGRA in memory: [`Frame::data`].
    CpuBgra,
    /// 8-bit RGBA in memory: [`Frame::data`].
    CpuRgba,
    /// A `CVPixelBufferRef` (Apple), BGRA.
    CvPixelBuffer,
    /// Already rendered into the window given to
    /// [`Player::set_video_surface`] (Android); the frame only times it.
    AndroidSurface,
    /// An `ID3D11Texture2D*` on the device given to
    /// [`Player::set_video_device`] (Windows).
    D3d11Texture,
    /// A `*const lychee_sys::lychee_dmabuf` (Linux, VAAPI).
    Dmabuf,
    /// A `CVPixelBufferRef` (Apple) in the decoder's format: bi-planar
    /// YCbCr, 8- or 10-bit, with color attachments (HDR included); BGRA
    /// from software decoding.
    CvPixelBufferNative,
    /// A shared R10G10B10A2 texture (Windows), full-range PQ / BT.2020.
    /// Accept [`FrameType::D3d11Texture`] too for SDR, and a CPU fallback.
    D3d11TextureHdr,
}

impl FrameType {
    const ALL: [FrameType; 8] = [
        FrameType::CpuBgra,
        FrameType::CpuRgba,
        FrameType::CvPixelBuffer,
        FrameType::AndroidSurface,
        FrameType::D3d11Texture,
        FrameType::Dmabuf,
        FrameType::CvPixelBufferNative,
        FrameType::D3d11TextureHdr,
    ];

    pub(crate) fn bit(self) -> u32 {
        match self {
            FrameType::CpuBgra => sys::LYCHEE_FRAME_CPU_BGRA,
            FrameType::CpuRgba => sys::LYCHEE_FRAME_CPU_RGBA,
            FrameType::CvPixelBuffer => sys::LYCHEE_FRAME_CVPIXELBUFFER,
            FrameType::AndroidSurface => sys::LYCHEE_FRAME_ANDROID_SURFACE,
            FrameType::D3d11Texture => sys::LYCHEE_FRAME_D3D11_TEXTURE,
            FrameType::Dmabuf => sys::LYCHEE_FRAME_DMABUF,
            FrameType::CvPixelBufferNative => sys::LYCHEE_FRAME_CVPIXELBUFFER_NATIVE,
            FrameType::D3d11TextureHdr => sys::LYCHEE_FRAME_D3D11_TEXTURE_HDR,
        }
    }

    pub(crate) fn from_raw(raw: i32) -> Option<FrameType> {
        Self::ALL.into_iter().find(|t| t.bit() == raw as u32)
    }
}

pub struct Frame {
    raw: NonNull<sys::lychee_frame>,
}

// A frame is immutable and owns a reference to its picture.
unsafe impl Send for Frame {}
unsafe impl Sync for Frame {}

impl Frame {
    pub(crate) fn from_raw(raw: NonNull<sys::lychee_frame>) -> Frame {
        Frame { raw }
    }

    fn raw(&self) -> *const sys::lychee_frame {
        self.raw.as_ptr()
    }

    /// `None` for types newer than this crate.
    pub fn kind(&self) -> Option<FrameType> {
        FrameType::from_raw(unsafe { sys::lychee_frame_get_type(self.raw()) })
    }

    pub fn width(&self) -> u32 {
        unsafe { sys::lychee_frame_get_width(self.raw()) as u32 }
    }

    pub fn height(&self) -> u32 {
        unsafe { sys::lychee_frame_get_height(self.raw()) as u32 }
    }

    /// Presentation time: the media position, or for live input the time
    /// in the [`now_us`] timebase.
    pub fn pts_us(&self) -> i64 {
        unsafe { sys::lychee_frame_get_pts(self.raw()) }
    }

    /// CPU frames: the pixels, `height` rows of `stride` bytes.
    pub fn data(&self) -> Option<(&[u8], usize)> {
        let mut stride = 0;
        let data = unsafe { sys::lychee_frame_get_data(self.raw(), &mut stride) };
        if data.is_null() || stride <= 0 {
            return None;
        }
        let len = stride as usize * self.height() as usize;
        Some((
            unsafe { std::slice::from_raw_parts(data, len) },
            stride as usize,
        ))
    }

    /// The native handle ([`FrameType`] says which); not retained, so
    /// retain it yourself if it must outlive the frame.
    pub fn native_handle(&self) -> *mut c_void {
        unsafe { sys::lychee_frame_get_native_handle(self.raw()) }
    }

    /// Linux: the borrowed DMA-BUF descriptor, including H.273 primaries
    /// and transfer characteristics. File descriptors stay valid while
    /// this frame is alive. Returns `None` for other frame types and for
    /// libraries whose descriptor predates API 13.
    pub fn dmabuf(&self) -> Option<&sys::lychee_dmabuf> {
        if self.kind() != Some(FrameType::Dmabuf) {
            return None;
        }
        let descriptor = self.native_handle().cast::<sys::lychee_dmabuf>();
        if descriptor.is_null()
            || unsafe { descriptor.cast::<u32>().read() } < size_of::<sys::lychee_dmabuf>() as u32
        {
            return None;
        }
        Some(unsafe { &*descriptor })
    }
}

impl Drop for Frame {
    fn drop(&mut self) {
        unsafe { sys::lychee_frame_release(self.raw.as_ptr()) }
    }
}

impl fmt::Debug for Frame {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.debug_struct("Frame")
            .field("kind", &self.kind())
            .field("width", &self.width())
            .field("height", &self.height())
            .field("pts_us", &self.pts_us())
            .finish()
    }
}

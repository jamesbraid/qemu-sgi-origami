// SPDX-License-Identifier: BSD-3-Clause
//! The four video DMA channels of `sgilivid.sys`: two outputs at
//! `0xf8000000` and `0xf9000000`, two inputs at `0xfa000000` and
//! `0xfb000000`. Each is a file of 32-bit registers at `8 * n` plus a
//! time stamp and counter pair in the Lithium audio page.
//!
//! No field is ever transferred and no interrupt is raised, so the registers
//! only keep what software writes (approximation).

use crate::store_lanes;

pub const WINDOWS: usize = 4;
/// Bytes decoded in each window: registers 0 to `0x11`, which the driver
/// maps for the global sync word. The real decode extent is unknown.
pub const WINDOW_BYTES: u32 = 0x90;
const WINDOW_WORDS: usize = WINDOW_BYTES as usize / 4;
/// Register 1, the channel status, at `8 * 1`.
const STATUS_WORD: usize = 2;
/// Bytes of the four pairs, at `0xff001340` in the audio page.
pub const PAIR_BYTES: u32 = 0x20;
const PAIR_WORDS: usize = PAIR_BYTES as usize / 4;

/// The register state. The C shell mirrors this layout for migration.
#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct VideoIo {
    pub win: [[u32; WINDOW_WORDS]; WINDOWS],
    /// Time stamp and media stream counter of each channel, in turn.
    pub pair: [u32; PAIR_WORDS],
}

impl Default for VideoIo {
    fn default() -> Self {
        VideoIo { win: [[0; WINDOW_WORDS]; WINDOWS], pair: [0; PAIR_WORDS] }
    }
}

impl VideoIo {
    pub fn reset(&mut self) {
        *self = Self::default();
    }

    /// The word at byte offset `off` of window `win`. Status reads zero: no
    /// condition is ever raised.
    pub fn window_read(&self, win: usize, off: u32) -> u32 {
        let word = off as usize / 4;
        if word == STATUS_WORD {
            return 0;
        }
        self.win.get(win).and_then(|w| w.get(word)).copied().unwrap_or(0)
    }

    pub fn window_write(&mut self, win: usize, off: u32, val: u32, lanes: u32) {
        let word = off as usize / 4;
        if word == STATUS_WORD {
            return;
        }
        if let Some(w) = self.win.get_mut(win).and_then(|w| w.get_mut(word)) {
            store_lanes(w, val, lanes);
        }
    }

    pub fn pair_read(&self, off: u32) -> u32 {
        self.pair.get(off as usize / 4).copied().unwrap_or(0)
    }

    pub fn pair_write(&mut self, off: u32, val: u32, lanes: u32) {
        if let Some(w) = self.pair.get_mut(off as usize / 4) {
            store_lanes(w, val, lanes);
        }
    }
}

#[no_mangle]
pub extern "C" fn sgi_video_io_size() -> usize {
    std::mem::size_of::<VideoIo>()
}

/// # Safety
/// `s` points to a `VideoIo`.
#[no_mangle]
pub unsafe extern "C" fn sgi_video_io_reset(s: *mut VideoIo) {
    // SAFETY: the caller owns the state.
    unsafe { &mut *s }.reset();
}

/// # Safety
/// `s` points to a `VideoIo`.
#[no_mangle]
pub unsafe extern "C" fn sgi_video_io_window_read(s: *const VideoIo, win: u32, off: u32) -> u32 {
    // SAFETY: as above.
    unsafe { &*s }.window_read(win as usize, off)
}

/// # Safety
/// `s` points to a `VideoIo`.
#[no_mangle]
pub unsafe extern "C" fn sgi_video_io_window_write(
    s: *mut VideoIo,
    win: u32,
    off: u32,
    val: u32,
    lanes: u32,
) {
    // SAFETY: as above.
    unsafe { &mut *s }.window_write(win as usize, off, val, lanes);
}

/// # Safety
/// `s` points to a `VideoIo`.
#[no_mangle]
pub unsafe extern "C" fn sgi_video_io_pair_read(s: *const VideoIo, off: u32) -> u32 {
    // SAFETY: as above.
    unsafe { &*s }.pair_read(off)
}

/// # Safety
/// `s` points to a `VideoIo`.
#[no_mangle]
pub unsafe extern "C" fn sgi_video_io_pair_write(s: *mut VideoIo, off: u32, val: u32, lanes: u32) {
    // SAFETY: as above.
    unsafe { &mut *s }.pair_write(off, val, lanes);
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn registers_keep_what_is_written_per_window() {
        let mut v = VideoIo::default();
        v.window_write(0, 0x18, 0x1234_5676, 0xf);
        v.window_write(2, 0x18, 0xabcd_ef01, 0xf);
        assert_eq!(v.window_read(0, 0x18), 0x1234_5676);
        assert_eq!(v.window_read(2, 0x18), 0xabcd_ef01);
        assert_eq!(v.window_read(1, 0x18), 0);
    }

    #[test]
    fn global_sync_word_is_reachable_in_the_first_window() {
        let mut v = VideoIo::default();
        v.window_write(0, 0x88, 0xe79, 0xf);
        assert_eq!(v.window_read(0, 0x88), 0xe79);
    }

    #[test]
    fn status_reads_zero_and_drops_writes() {
        let mut v = VideoIo::default();
        v.window_write(3, 0x08, 0xffff_ffff, 0xf);
        assert_eq!(v.window_read(3, 0x08), 0);
    }

    #[test]
    fn byte_lanes_store_only_the_bytes_they_select() {
        let mut v = VideoIo::default();
        v.window_write(0, 0x00, 0x1122_3344, 0xf);
        v.window_write(0, 0x00, 0xaa00_00bb, 0x9);
        assert_eq!(v.window_read(0, 0x00), 0xaa22_33bb);
    }

    #[test]
    fn pairs_are_writable_and_reset_clears_everything() {
        let mut v = VideoIo::default();
        v.pair_write(0x08, 0x55, 0xf);
        v.window_write(1, 0x10, 3, 0xf);
        assert_eq!(v.pair_read(0x08), 0x55);
        assert_eq!(v.pair_read(0x20), 0);
        v.reset();
        assert_eq!(v, VideoIo::default());
    }
}

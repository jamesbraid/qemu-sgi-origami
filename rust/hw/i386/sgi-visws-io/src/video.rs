// SPDX-License-Identifier: BSD-3-Clause
//! The four video DMA channels of `sgilivid.sys`: two outputs at
//! `0xf8000000` and `0xf9000000`, two inputs at `0xfa000000` and
//! `0xfb000000`. Each is a file of 32-bit registers at `8 * n` plus a
//! time stamp and counter pair in the Lithium audio page.
//!
//! There is no video source or sink. A started channel counts fields at the
//! NTSC rate, latches its time stamp pair and raises its interrupt each field
//! so the driver's calls complete, and moves no pixels (approximation).

use crate::store_lanes;

pub const WINDOWS: usize = 4;
/// Bytes decoded in each window: registers 0 to `0x11`, which the driver
/// maps for the global sync word. The real decode extent is unknown.
pub const WINDOW_BYTES: u32 = 0x90;
const WINDOW_WORDS: usize = WINDOW_BYTES as usize / 4;
/// Register 1, the channel status, at `8 * 1`.
const STATUS_WORD: usize = 2;
/// Register 0, control: the driver starts a channel with bit 1 set.
const CONTROL_WORD: usize = 0;
const CONTROL_RUN: u32 = 2;
/// Register 3, the next descriptor: bit 2 is cleared when the engine takes
/// the pointer, bit 0 picks the second field.
const NDA_WORD: usize = 6;
const NDA_VALID: u32 = 4;
const NDA_SECOND: u32 = 1;
/// Status bit 1 says a field boundary passed. The field parity is bit 12 of
/// an output and bit 17 of an input.
const ST_FIELD: u32 = 2;
const ST_PARITY: [u32; WINDOWS] = [1 << 12, 1 << 12, 1 << 17, 1 << 17];
/// The pair index of each window, from the driver's own table.
const PAIR_OF: [usize; WINDOWS] = [2, 3, 0, 1];
/// One NTSC field, 1001 / 60000 s.
pub const FIELD_NS: i64 = 16_683_333;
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
    /// Status of each channel, cleared when read.
    pub status: [u32; WINDOWS],
    /// Whether the next unnamed field is the second one.
    pub next_second: [u32; WINDOWS],
    /// Set by a status read that returned bits, until a read returns none or
    /// the next field passes: the interrupt handler is running.
    pub in_service: [u32; WINDOWS],
    pub line: [u32; WINDOWS],
}

impl Default for VideoIo {
    fn default() -> Self {
        VideoIo {
            win: [[0; WINDOW_WORDS]; WINDOWS],
            pair: [0; PAIR_WORDS],
            status: [0; WINDOWS],
            next_second: [0; WINDOWS],
            in_service: [0; WINDOWS],
            line: [0; WINDOWS],
        }
    }
}

impl VideoIo {
    pub fn reset(&mut self) {
        *self = Self::default();
    }

    /// The word at byte offset `off` of window `win`, with no side effect:
    /// what a debugger sees.
    pub fn window_peek(&self, win: usize, off: u32) -> u32 {
        let word = off as usize / 4;
        if word == STATUS_WORD {
            return self.status.get(win).copied().unwrap_or(0);
        }
        self.win.get(win).and_then(|w| w.get(word)).copied().unwrap_or(0)
    }

    /// A guest read. Status clears when read (inferred: the driver never
    /// writes it).
    pub fn window_read(&mut self, win: usize, off: u32) -> u32 {
        let val = self.window_peek(win, off);
        if off as usize / 4 == STATUS_WORD && win < WINDOWS {
            self.status[win] = 0;
            self.in_service[win] = (val != 0) as u32;
            self.line[win] = 0;
        }
        val
    }

    pub fn window_write(&mut self, win: usize, off: u32, val: u32, lanes: u32) {
        let word = off as usize / 4;
        if word == STATUS_WORD {
            return;
        }
        let was_running = self.running(win);
        if let Some(w) = self.win.get_mut(win).and_then(|w| w.get_mut(word)) {
            store_lanes(w, val, lanes);
        }
        if word == CONTROL_WORD && !self.running(win) {
            self.status[win] = 0;
            self.in_service[win] = 0;
            self.line[win] = 0;
        } else if word == CONTROL_WORD && !was_running {
            self.next_second[win] = 0;
        }
    }

    /// Whether the channel's control word has the field engine started.
    pub fn running(&self, win: usize) -> bool {
        self.win.get(win).is_some_and(|w| w[CONTROL_WORD] & CONTROL_RUN != 0)
    }

    /// The channel's interrupt line: level, held until status is read.
    pub fn irq(&self, win: usize) -> bool {
        self.line.get(win).is_some_and(|&l| l != 0) && self.running(win)
    }

    /// One field boundary of a started channel at `now_us` microseconds since
    /// reset. The engine takes a pending descriptor pointer, whose bit 0 names
    /// the field; with none pending the parity alternates.
    pub fn field_tick(&mut self, win: usize, now_us: u32) {
        if !self.running(win) {
            return;
        }
        let nda = &mut self.win[win][NDA_WORD];
        let second = if *nda & NDA_VALID != 0 {
            *nda &= !NDA_VALID;
            *nda & NDA_SECOND != 0
        } else {
            self.next_second[win] != 0
        };
        self.next_second[win] = !second as u32;
        self.status[win] |= ST_FIELD | if second { ST_PARITY[win] } else { 0 };
        // No new interrupt while the handler's status loop runs: it collects
        // this field. Lasts one field, as one handler path never loops.
        self.line[win] = (self.in_service[win] == 0) as u32;
        self.in_service[win] = 0;
        let p = 2 * PAIR_OF[win];
        self.pair[p] = now_us;
        self.pair[p + 1] = (self.pair[p + 1] & !1).wrapping_add(2) | second as u32;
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
pub unsafe extern "C" fn sgi_video_io_window_read(s: *mut VideoIo, win: u32, off: u32) -> u32 {
    // SAFETY: as above.
    unsafe { &mut *s }.window_read(win as usize, off)
}

/// # Safety
/// `s` points to a `VideoIo`.
#[no_mangle]
pub unsafe extern "C" fn sgi_video_io_window_peek(s: *const VideoIo, win: u32, off: u32) -> u32 {
    // SAFETY: as above.
    unsafe { &*s }.window_peek(win as usize, off)
}

/// # Safety
/// `s` points to a `VideoIo`.
#[no_mangle]
pub unsafe extern "C" fn sgi_video_io_running(s: *const VideoIo, win: u32) -> bool {
    // SAFETY: as above.
    unsafe { &*s }.running(win as usize)
}

/// # Safety
/// `s` points to a `VideoIo`.
#[no_mangle]
pub unsafe extern "C" fn sgi_video_io_irq(s: *const VideoIo, win: u32) -> bool {
    // SAFETY: as above.
    unsafe { &*s }.irq(win as usize)
}

/// # Safety
/// `s` points to a `VideoIo`.
#[no_mangle]
pub unsafe extern "C" fn sgi_video_io_field_tick(s: *mut VideoIo, win: u32, now_us: u32) {
    // SAFETY: as above.
    unsafe { &mut *s }.field_tick(win as usize, now_us);
}

#[no_mangle]
pub extern "C" fn sgi_video_io_field_ns() -> i64 {
    FIELD_NS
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
    fn status_drops_writes() {
        let mut v = VideoIo::default();
        v.window_write(3, 0x08, 0xffff_ffff, 0xf);
        assert_eq!(v.window_read(3, 0x08), 0);
    }

    #[test]
    fn a_stopped_channel_raises_nothing() {
        let mut v = VideoIo::default();
        v.field_tick(0, 100);
        assert!(!v.irq(0));
        assert_eq!(v.window_read(0, 0x08), 0);
    }

    #[test]
    fn a_field_raises_the_line_until_status_is_read() {
        let mut v = VideoIo::default();
        v.window_write(2, 0x00, 0x1003, 0xf);
        v.field_tick(2, 1234);
        assert!(v.irq(2) && !v.irq(0));
        assert_eq!(v.pair_read(0x00), 1234);
        assert_eq!(v.pair_read(0x04), 2);
        assert_eq!(v.window_read(2, 0x08), ST_FIELD);
        assert!(!v.irq(2));
        assert_eq!(v.window_read(2, 0x08), 0);
        // The counter's bit 0 is the field just passed.
        v.field_tick(2, 1300);
        assert_eq!(v.pair_read(0x04), 4 | 1);
    }

    #[test]
    fn the_pending_pointer_names_the_field_and_is_taken() {
        let mut v = VideoIo::default();
        v.window_write(0, 0x00, 3, 0xf);
        v.window_write(0, 0x18, 0x1000 | NDA_VALID | 2 | NDA_SECOND, 0xf);
        v.field_tick(0, 1);
        assert_eq!(v.window_read(0, 0x08), ST_FIELD | 1 << 12);
        assert_eq!(v.window_read(0, 0x18) & NDA_VALID, 0);
        // With nothing pending the parity alternates.
        v.field_tick(0, 2);
        assert_eq!(v.window_read(0, 0x08), ST_FIELD);
        v.field_tick(0, 3);
        assert_eq!(v.window_read(0, 0x08), ST_FIELD | 1 << 12);
    }

    /// Input 2 started, one field passed and its status read: the handler is
    /// running.
    fn in_handler() -> VideoIo {
        let mut v = VideoIo::default();
        v.window_write(2, 0x00, 0x1003, 0xf);
        v.field_tick(2, 1);
        assert!(v.irq(2));
        assert_ne!(v.window_read(2, 0x08), 0);
        v
    }

    #[test]
    fn a_field_during_the_handler_is_collected_without_a_second_interrupt() {
        let mut v = in_handler();
        v.field_tick(2, 2);
        assert!(!v.irq(2));
        assert_ne!(v.window_read(2, 0x08), 0);
        assert_eq!(v.window_read(2, 0x08), 0);
        assert!(!v.irq(2));
        // Out of the handler, the next field interrupts again.
        v.field_tick(2, 3);
        assert!(v.irq(2));
    }

    #[test]
    fn the_latch_lasts_one_field() {
        let mut v = in_handler();
        v.field_tick(2, 2);
        assert!(!v.irq(2));
        v.field_tick(2, 3);
        assert!(v.irq(2));
    }

    #[test]
    fn a_debug_read_changes_nothing() {
        let mut v = VideoIo::default();
        v.window_write(2, 0x00, 0x1003, 0xf);
        v.field_tick(2, 1);
        assert_eq!(v.window_peek(2, 0x08), ST_FIELD);
        assert_eq!(v.window_peek(2, 0x08), ST_FIELD);
        assert!(v.irq(2));
        v.field_tick(2, 2);
        assert!(v.irq(2));
        assert_eq!(v.in_service[2], 0);
    }

    #[test]
    fn starting_a_channel_begins_on_the_first_field() {
        let mut v = VideoIo::default();
        v.window_write(2, 0x00, 0x1003, 0xf);
        v.field_tick(2, 1);
        assert_eq!(v.window_read(2, 0x08), ST_FIELD);
        v.window_write(2, 0x00, 0, 0xf);
        v.window_write(2, 0x00, 0x1003, 0xf);
        v.field_tick(2, 2);
        assert_eq!(v.window_read(2, 0x08), ST_FIELD);
    }

    #[test]
    fn stopping_a_channel_drops_its_line() {
        let mut v = VideoIo::default();
        v.window_write(1, 0x00, 3, 0xf);
        v.field_tick(1, 1);
        v.window_write(1, 0x00, 0, 0xf);
        assert!(!v.irq(1));
        assert_eq!(v.window_read(1, 0x08), 0);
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

// SPDX-License-Identifier: BSD-3-Clause
//! The interrupt cause and enable in one word, so the line is always computed from one value.
//! A type of its own so the loom models in `rust/sgi-pipeline-loom` run the code the pipeline runs.

#[cfg(loom)]
use loom::sync::atomic::{AtomicU64, Ordering::*};
#[cfg(not(loom))]
use std::sync::atomic::{AtomicU64, Ordering::*};

const SHIFT: u32 = 32;
const CAUSE_HALF: u64 = u32::MAX as u64;

/// The line after an update that moved it, or `None` if the update left it alone.
pub type Moved = Option<bool>;

/// Cause in the low half, enable in the high half. Each update is one read-modify-write, and its
/// old and new words name the line move it made.
pub struct IrqWord {
    word: AtomicU64,
    /// The cause bits that reach the interrupt line.
    mask: u64,
}

impl IrqWord {
    pub fn new(mask: u32) -> Self {
        IrqWord {
            word: AtomicU64::new(0),
            mask: u64::from(mask),
        }
    }

    fn line_of(&self, w: u64) -> bool {
        w & (w >> SHIFT) & self.mask != 0
    }

    fn moved(&self, old: u64, new: u64) -> Moved {
        (self.line_of(old) != self.line_of(new)).then(|| self.line_of(new))
    }

    pub fn cause(&self) -> u32 {
        self.word.load(Acquire) as u32
    }

    pub fn enable(&self) -> u32 {
        (self.word.load(Acquire) >> SHIFT) as u32
    }

    pub fn line(&self) -> bool {
        self.line_of(self.word.load(Acquire))
    }

    /// A write to the cause register: the bits not in `keep` clear.
    pub fn clear(&self, keep: u32) -> Moved {
        let keep = u64::from(keep) | !CAUSE_HALF;
        let old = self.word.fetch_and(keep, AcqRel);
        self.moved(old, old & keep)
    }

    /// The processor raises cause bits.
    pub fn raise(&self, bits: u32) -> Moved {
        let old = self.word.fetch_or(u64::from(bits), AcqRel);
        self.moved(old, old | u64::from(bits))
    }

    /// A write to the enable register.
    pub fn set_enable(&self, enable: u32) -> Moved {
        let mut old = self.word.load(Acquire);
        loop {
            let new = old & CAUSE_HALF | u64::from(enable) << SHIFT;
            match self.word.compare_exchange_weak(old, new, AcqRel, Acquire) {
                Ok(_) => return self.moved(old, new),
                Err(now) => old = now,
            }
        }
    }

    /// Reset and import: both halves at once.
    pub fn store(&self, cause: u32, enable: u32) -> Moved {
        let new = u64::from(cause) | u64::from(enable) << SHIFT;
        self.moved(self.word.swap(new, AcqRel), new)
    }
}

#[cfg(all(test, not(loom)))]
mod tests {
    use super::*;

    const A: u32 = 1 << 30;
    const B: u32 = 1 << 29;
    const OTHER: u32 = 1;

    fn word(cause: u32, enable: u32) -> IrqWord {
        let w = IrqWord::new(A | B);
        w.store(cause, enable);
        w
    }

    #[test]
    fn each_update_keeps_the_other_half_and_reports_only_a_moved_line() {
        let w = word(0, 0);
        assert_eq!(w.raise(A), None, "a cause bit that is not enabled");
        assert_eq!(w.set_enable(A | OTHER), Some(true));
        assert_eq!((w.cause(), w.enable()), (A, A | OTHER));
        assert_eq!(w.raise(B), None, "B is not enabled");
        assert_eq!(w.clear(!A), Some(false));
        assert_eq!((w.cause(), w.enable()), (B, A | OTHER));
        assert_eq!(w.raise(OTHER), None, "outside the mask");
        assert_eq!(w.set_enable(B), Some(true));
        assert_eq!(w.clear(u32::MAX), None, "keeping every bit changes nothing");
        assert!(w.line());
    }

    #[test]
    fn a_store_replaces_both_halves() {
        let w = word(A, A);
        assert!(w.line());
        assert_eq!(w.store(0, 0), Some(false));
        assert_eq!(w.store(B, B | A), Some(true));
        assert_eq!(w.store(B, B), None);
    }

    #[test]
    fn a_clear_keeps_the_bits_written_as_one() {
        let w = word(A | B | OTHER, A | B);
        assert_eq!(w.clear(A), None, "A keeps the line high");
        assert_eq!(w.cause(), A);
        assert_eq!(w.enable(), A | B);
    }
}

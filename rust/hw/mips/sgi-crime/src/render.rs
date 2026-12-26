// SPDX-License-Identifier: BSD-3-Clause

//! CRIME render commands: owners are tried in a fixed order, each declining
//! what is not its own before any host call so the C path can take it.

use std::ffi::{c_char, c_uint, CStr};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering::Relaxed};

use crate::color::{DRAWMODE, WORDS};
use crate::gl_native;
use crate::gl_transfer::{self, Tlbs};
use crate::mte::{CHost, CrimeOutcome, Host, Note, NoteSink, Outcome, RamPort};
use crate::two_d;

pub(crate) const BUFMODE_SRC: usize = 0;
pub(crate) const BUFMODE_DST: usize = 0x08 / 4;
pub(crate) const CLIPMODE: usize = 0x10 / 4;
pub(crate) const SCRMASK: usize = 0x20 / 4;
pub(crate) const SCISSOR: usize = 0x48 / 4;
pub(crate) const WINOFFSET_SRC: usize = 0x50 / 4;
pub(crate) const WINOFFSET_DST: usize = 0x58 / 4;
pub(crate) const PRIMITIVE: usize = 0x60 / 4;
pub(crate) const VERTEX_X: usize = 0x70 / 4;
pub(crate) const XFER_SRC_ADDR: usize = 0xa0 / 4;
pub(crate) const XFER_SRC_XSTEP: usize = 0xa8 / 4;
pub(crate) const XFER_SRC_YSTEP: usize = 0xac / 4;
pub(crate) const XFER_DST_ADDR: usize = 0xb0 / 4;
pub(crate) const XFER_DST_STRIDE: usize = 0xb4 / 4;
pub(crate) const STIPPLE_MODE: usize = 0xc0 / 4;
pub(crate) const STIPPLE_PATTERN: usize = 0xc4 / 4;
pub(crate) const FG_COLOR: usize = 0xd0 / 4;
pub(crate) const BG_COLOR: usize = 0xd8 / 4;
pub(crate) const ALPHATEST: usize = 0x198 / 4;
pub(crate) const LOGICOP: usize = 0x1b0 / 4;
pub(crate) const COLORMASK: usize = 0x1b8 / 4;
/// START writes of these words refuse every command but a GL line.
pub(crate) const AA_START: [usize; 2] = [0x190 / 4, 0x194 / 4];

pub(crate) const DRAW_LOGIC_OP: u32 = 1 << 9;
pub(crate) const DRAW_BIT_MASK: u32 = 1 << 7;
pub(crate) const DRAW_ALPHA_TEST: u32 = 1 << 11;
pub(crate) const DRAW_SCISSOR: u32 = 1 << 20;
pub(crate) const DRAW_PIXEL_XFER: u32 = 1 << 21;
pub(crate) const DRAW_GL: u32 = 1 << 22;

const CLIP_PLANE_ENABLE: u32 = 1 << 11;
const CLIP_PLANE_MAP1: u32 = 1 << 10;

/// `ClipMode` less the plane bits, which `ClipPlane` applies.
pub(crate) fn clip_word(p: &[u64; WORDS]) -> u32 {
    let clip = p[CLIPMODE] as u32;

    if clip & CLIP_PLANE_ENABLE != 0 {
        clip & !(CLIP_PLANE_ENABLE | CLIP_PLANE_MAP1)
    } else {
        clip
    }
}

/// The clip-ID plane of a command with `ClipMode` bit 11: a bit a screen pixel, in 64 KiB
/// tiles of 512 byte columns by 128 rows, map 1 from column 256.
pub(crate) struct ClipPlane {
    tiles: [u64; 4],
    column: u64,
    /// The last 4 KiB page found to be RAM.
    ram_page: AtomicU64,
    unmapped: AtomicBool,
}

impl ClipPlane {
    pub(crate) fn new(p: &[u64; WORDS], tiles: &[u64; 4]) -> Option<Self> {
        let clip = p[CLIPMODE] as u32;

        (clip & CLIP_PLANE_ENABLE != 0).then(|| Self {
            tiles: *tiles,
            column: if clip & CLIP_PLANE_MAP1 != 0 { 256 } else { 0 },
            ram_page: AtomicU64::new(u64::MAX),
            unmapped: AtomicBool::new(false),
        })
    }

    /// Whether screen pixel `(x, y)`'s bit, read with `byte`, is set. A row
    /// no tile holds clips; what the chip does there is unknown.
    pub(crate) fn admits(&self, x: i32, y: i32, byte: impl FnOnce(u64) -> Option<u8>) -> bool {
        if !(0..2048).contains(&x) || !(0..2048).contains(&y) {
            return false;
        }
        let row = y as u32;
        let index = row / 128;
        let entry = (self.tiles[(index / 4) as usize] >> (48 - 16 * (index % 4))) & 0x7fff;
        let at = (entry << 16) + u64::from(row % 128) * 512 + self.column + u64::from(x as u32 / 8);
        let Some(bits) = (entry != 0).then(|| byte(at)).flatten() else {
            self.unmapped.store(true, Relaxed);
            return false;
        };

        bits & (0x80 >> (x & 7)) != 0
    }

    /// `admits` reading through `port`.
    pub(crate) fn admits_from<P: RamPort>(&self, port: &mut P, x: i32, y: i32) -> bool {
        self.admits(x, y, |at| self.ram_byte(port, at))
    }

    /// The byte at `bus` if it is RAM: a read elsewhere can pop a device or raise an error.
    pub(crate) fn ram_byte<P: RamPort>(&self, port: &mut P, bus: u64) -> Option<u8> {
        let (page, mut data) = (bus >> 12, [0]);

        // A resolve can walk the memory map, which holds still within a command.
        if self.ram_page.load(Relaxed) != page {
            port.resolve(page << 12, 0x1000)?;
            self.ram_page.store(page, Relaxed);
        }
        port.read(bus, &mut data).then_some(data[0])
    }

    /// Note a command that met a row without a tile.
    pub(crate) fn report(&self, port: &mut impl NoteSink) {
        if self.unmapped.load(Relaxed) {
            port.note(Note::ClipPlaneUnmapped, [0; 3]);
        }
    }
}

/// Why a command did not draw. Every refusal chooses one.
#[derive(Debug, PartialEq, Eq)]
pub(crate) enum Refused {
    /// Guest state the model does not draw, including guest addresses that do
    /// not map: skipped, and the machine runs on.
    Skip(&'static CStr),
    /// Our own memory access, allocation or workers failed: the machine stops.
    Fail(&'static CStr),
    /// Left to the next command family.
    Declined,
}

impl From<Refused> for Outcome {
    fn from(refused: Refused) -> Self {
        match refused {
            Refused::Skip(why) => Self::Skip(why),
            Refused::Fail(why) => Self::Fail(why),
            Refused::Declined => Self::Declined,
        }
    }
}

/// What the primitive and draw words ask for.
pub(crate) struct Kind {
    pub(crate) draw: u32,
    pub(crate) copy: bool,
    /// One of the GL kinds: a GL point, line, triangle or rectangle.
    pub(crate) native: bool,
}

impl Kind {
    pub(crate) fn of(p: &[u64; WORDS]) -> Self {
        let draw = p[DRAWMODE] as u32;
        let opcode = p[PRIMITIVE] >> 24;
        let gl = draw & DRAW_GL != 0;

        Self {
            draw,
            copy: draw & DRAW_PIXEL_XFER != 0,
            native: opcode <= 3 && gl,
        }
    }
}

/// Window or screen rectangle, bounds as the register holds them.
#[derive(Clone, Copy, Default)]
pub(crate) struct Clip {
    pub(crate) xmin: u32,
    pub(crate) ymin: u32,
    pub(crate) xmax: u32,
    pub(crate) ymax: u32,
}

impl Clip {
    pub(crate) fn new(value: u64) -> Self {
        Self {
            xmin: (value >> 48) as u32,
            ymin: ((value >> 32) & 0xffff) as u32,
            xmax: ((value >> 16) & 0xffff) as u32,
            ymax: (value & 0xffff) as u32,
        }
    }

    pub(crate) fn empty(&self) -> bool {
        self.xmin > self.xmax || self.ymin > self.ymax
    }

    /// A negative coordinate compares as a huge unsigned one, as in the C.
    pub(crate) fn contains(&self, x: i32, y: i32) -> bool {
        let (x, y) = (x as u32, y as u32);
        x >= self.xmin && x < self.xmax && y >= self.ymin && y < self.ymax
    }
}

/// A buffer mode word the 2D engine draws: which buffer, and the bytes a
/// pixel and a stored pixel take.
#[derive(Clone, Copy)]
pub(crate) struct Mode {
    pub(crate) bank: u32,
    pub(crate) bytes: u32,
    pub(crate) stride: u32,
    /// Where in a stored pixel the drawn pixel's first byte lies.
    pub(crate) offset: u32,
    /// A colour index, not a colour: a copy keeps the two apart.
    pub(crate) index: bool,
}

impl Mode {
    pub(crate) fn new(raw: u32) -> Option<Self> {
        let storage_depth = (raw >> 8) & 3;
        let pixel_type = (raw >> 4) & 15;
        let pixel_depth = (raw >> 2) & 3;
        let bank = (raw >> 10) & 7;
        let split = raw & 2 != 0;
        let index = pixel_type == 0;
        // A 16-bit index in a 32-bit word: select counts only with double.
        let wide = index && pixel_depth == 1 && storage_depth == 2;

        if (bank >= 3 && bank != 4 && bank != 5) || (raw & 1 != 0 && !split && !wide) {
            return None;
        }
        let ok = if bank >= 4 {
            index && pixel_depth == 0 && storage_depth == 0 && !split
        } else if split {
            // An 8-bit index in a 16-bit word, or a 16-bit one in a 32-bit word.
            wide || (index && pixel_depth == 0 && storage_depth == 1)
        } else {
            (index && pixel_depth == 0 && storage_depth <= 2)
                || (index && pixel_depth == 1 && storage_depth == 1)
                || wide
                || (pixel_type == 2
                    && storage_depth == pixel_depth
                    && (pixel_depth == 1 || pixel_depth == 2))
        };
        // The low half is the word's last bytes; select one picks the other.
        ok.then(|| {
            let (bytes, stride) = (1 << pixel_depth, 1 << storage_depth);
            let offset = stride - bytes * (1 + u32::from(split && raw & 1 != 0));

            Self {
                bank,
                bytes,
                stride,
                offset,
                index,
            }
        })
    }
}

/// Whether a fragment of `color` passes the alpha test word `test`. The
/// function field is at most 7: commands with a larger one are refused first.
pub(crate) fn alpha_pass(color: u32, test: u32) -> bool {
    let (alpha, reference) = (color as u8, test as u8);

    match (test >> 8) & 15 {
        0 => false,
        1 => alpha < reference,
        2 => alpha == reference,
        3 => alpha <= reference,
        4 => alpha > reference,
        5 => alpha != reference,
        6 => alpha >= reference,
        7 => true,
        _ => unreachable!("alpha functions above 7 are refused first"),
    }
}

/// Run a render command if an owner takes it; `Declined` otherwise, nothing changed.
/// `p` holds the prospective words, `start` the one a START wrote; publish `p` after `Ok`.
pub fn commit<P: RamPort + NoteSink>(
    port: &mut P,
    tlbs: &Tlbs,
    legacy: bool,
    p: &[u64; WORDS],
    start: Option<usize>,
) -> Outcome {
    let mut outcome = gl_transfer::commit(port, tlbs, legacy, p, start);

    if outcome == Outcome::Declined {
        outcome = two_d::commit(port, tlbs, p, start);
    }
    if outcome == Outcome::Declined {
        outcome = gl_native::commit(port, tlbs, p, start);
    }
    outcome
}

/// Run a render command. On `Skip` and `Stop`, `*reason` is a static
/// string; the C caller logs it and, for `Stop`, stops the VM.
///
/// # Safety
/// `render_tlb` points to 192 words, `linear_tlb` to 32, `texture_tlb` to
/// 28, `clip_tlb` to 4, `p` to 128, `host` to a valid `CrimeEngineHost` and `reason` to
/// writable storage. The host
/// callbacks must not touch the words.
#[no_mangle]
pub unsafe extern "C" fn sgi_crime_render_commit(
    render_tlb: *const u64,
    linear_tlb: *const u64,
    texture_tlb: *const u64,
    clip_tlb: *const u64,
    legacy: bool,
    p: *const u64,
    index: c_uint,
    words: c_uint,
    host: *const Host,
    reason: *mut *const c_char,
) -> CrimeOutcome {
    // SAFETY: guaranteed by the caller.
    let (tlbs, p, host) = unsafe {
        (
            Tlbs {
                render: &*render_tlb.cast(),
                linear: &*linear_tlb.cast(),
                texture: &*texture_tlb.cast(),
                clip: &*clip_tlb.cast(),
            },
            &*p.cast::<[u64; WORDS]>(),
            &*host,
        )
    };
    let start = (words != 0).then_some(index as usize);
    let (outcome, why) = match commit(&mut CHost(host), &tlbs, legacy, p, start) {
        Outcome::Ok => return CrimeOutcome::Ok,
        Outcome::Declined => return CrimeOutcome::Declined,
        Outcome::Fail(why) => (CrimeOutcome::Stop, why),
        Outcome::Skip(why) => (CrimeOutcome::Skip, why),
    };
    // SAFETY: as above.
    unsafe {
        *reason = why.as_ptr();
    }
    outcome
}

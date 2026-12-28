// SPDX-License-Identifier: BSD-3-Clause
//! The bounded acceptance bench: driver-style command streams run through the
//! engine on any back end, returning the whole outcome so back ends compare word
//! for word (`gpu-parity/tests/acceptance.rs` does). Scene names say what each covers.

use std::sync::{Arc, Mutex};

use sgi_engine::{BoardEngine, Event, HostMem, Idle, Lent, MemFault, Swap};

use crate::backend::Backend;
use crate::engine::{DrawStats, R300Engine};
use crate::packet::op;
use crate::regs::*;
use crate::scanout::Head;
use crate::state::Chip;

pub const RING: u32 = 0x1_0000;
pub const RING_DWORDS: u32 = 256;
pub const RPTR_WB: u32 = 0x800;
pub const SCRATCH_WB: u32 = 0x900;
pub const IB1: u32 = 0x2_0000;
pub const IB2: u32 = 0x3_0000;
pub const VERTS: u32 = 0x4_0000;
pub const W: u32 = 64;
pub const H: u32 = 32;
pub const VRAM_BYTES: usize = 1 << 20;
const COLOR_AT: u32 = 0;
const DEPTH_AT: u32 = 0x4_0000;

/// Guest writes in order: address and bytes.
pub type Writes = Vec<(u64, Vec<u8>)>;

/// 1 MB of host memory at bus address 0; anything else is a fault, except an aperture a test maps
/// (`map_aperture`), which stands for a bridge's GART on the card's DMA.
#[derive(Clone)]
pub struct Ram(
    Arc<Mutex<Vec<u8>>>,
    Arc<Mutex<Option<Aperture>>>,
    Arc<std::sync::atomic::AtomicU32>,
    /// Every write of the scratch write-back area, in order.
    Arc<Mutex<Writes>>,
);

#[derive(Clone)]
struct Aperture {
    base: u64,
    page: u64,
    /// The RAM address each page maps; `None` is an entry that is not valid.
    pages: Vec<Option<u64>>,
    /// A page that translates for reads and refuses writes.
    read_only: Option<usize>,
}

impl Ram {
    pub fn new() -> Ram {
        Ram(
            Arc::new(Mutex::new(vec![0; 1 << 20])),
            Arc::new(Mutex::new(None)),
            Arc::default(),
            Arc::default(),
        )
    }

    pub fn writes(&self) -> Writes {
        self.3.lock().unwrap().clone()
    }

    pub fn put(&self, addr: u32, words: &[u32]) {
        let mut b = self.0.lock().unwrap();
        for (i, w) in words.iter().enumerate() {
            b[addr as usize + 4 * i..][..4].copy_from_slice(&w.to_le_bytes());
        }
    }

    pub fn get(&self, addr: u32) -> u32 {
        u32::from_le_bytes(
            self.0.lock().unwrap()[addr as usize..][..4]
                .try_into()
                .unwrap(),
        )
    }

    /// The card's DMA from `base` on goes through `pages`, a `page` at a time, as a bridge's table
    /// does; the rest of the bus is RAM at its own address.
    pub fn map_aperture(&self, base: u64, page: u64, pages: Vec<Option<u64>>) {
        *self.1.lock().unwrap() = Some(Aperture {
            base,
            page,
            pages,
            read_only: None,
        });
    }

    /// Refuse writes to one page of the aperture, which reads still reach.
    pub fn write_protect(&self, page: usize) {
        self.1.lock().unwrap().as_mut().expect("mapped").read_only = Some(page);
    }

    /// The bus accesses refused so far, which a bridge latches.
    pub fn refused(&self) -> u32 {
        self.2.load(std::sync::atomic::Ordering::Relaxed)
    }

    /// Whether the aperture translates `addr`: not an access.
    pub fn translates(&self, addr: u64) -> bool {
        self.through(addr, 1, false, |_, _| Ok(())).is_ok()
    }

    /// The bus splits a failing access into naturally aligned pieces of up to four bytes, and the
    /// bridge latches each it cannot translate.
    fn latch(
        &self,
        addr: u64,
        len: usize,
        write: bool,
        r: Result<(), MemFault>,
    ) -> Result<(), MemFault> {
        if r.is_err() {
            let mut at = addr;
            while at < addr + len as u64 {
                let align = 1u64 << at.trailing_zeros().min(2);
                let n = align.min(addr + len as u64 - at);
                if self.through(at, 1, write, |_, _| Ok(())).is_err() {
                    self.2.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
                }
                at += n;
            }
        }
        r
    }

    /// Split a bus access at the aperture's page boundaries: `f` gets each piece's RAM address and
    /// its range of the access.
    fn through(
        &self,
        addr: u64,
        len: usize,
        write: bool,
        mut f: impl FnMut(u64, std::ops::Range<usize>) -> Result<(), MemFault>,
    ) -> Result<(), MemFault> {
        let map = self.1.lock().unwrap().clone();
        let Some(m) =
            map.filter(|m| addr >= m.base && addr < m.base + m.page * m.pages.len() as u64)
        else {
            return f(addr, 0..len);
        };
        let mut done = 0;
        while done < len {
            let a = addr + done as u64 - m.base;
            let index = (a / m.page) as usize;
            let phys = m.pages.get(index).copied().flatten();
            let phys = phys.filter(|_| !(write && m.read_only == Some(index)));
            let n = (m.page - a % m.page).min((len - done) as u64) as usize;
            f(phys.ok_or(MemFault)? + a % m.page, done..done + n)?;
            done += n;
        }
        Ok(())
    }
}

impl Default for Ram {
    fn default() -> Ram {
        Ram::new()
    }
}

impl HostMem for Ram {
    fn ram_read(&self, addr: u64, out: &mut [u8], _: Swap) -> Result<(), MemFault> {
        let b = self.0.lock().unwrap();
        out.copy_from_slice(
            b.get(addr as usize..addr as usize + out.len())
                .ok_or(MemFault)?,
        );
        Ok(())
    }

    fn ram_write(&self, addr: u64, data: &[u8], _: Swap) -> Result<(), MemFault> {
        let mut b = self.0.lock().unwrap();
        b.get_mut(addr as usize..addr as usize + data.len())
            .ok_or(MemFault)?
            .copy_from_slice(data);
        if (SCRATCH_WB..SCRATCH_WB + 32).contains(&(addr as u32)) {
            self.3.lock().unwrap().push((addr, data.to_vec()));
        }
        Ok(())
    }

    fn bus_read(&self, addr: u64, out: &mut [u8], swap: Swap) -> Result<(), MemFault> {
        let len = out.len();
        let r = self.through(addr, len, false, |a, r| self.ram_read(a, &mut out[r], swap));
        self.latch(addr, len, false, r)
    }

    fn bus_write(&self, addr: u64, data: &[u8], swap: Swap) -> Result<(), MemFault> {
        let r = self.through(addr, data.len(), true, |a, r| {
            self.ram_write(a, &data[r], swap)
        });
        self.latch(addr, data.len(), true, r)
    }
}

/// Board memory: a host-owned buffer lent to the engine for its lifetime.
pub struct Board {
    words: Box<[u64]>,
}

impl Board {
    pub fn new() -> Board {
        Board::with_len(VRAM_BYTES)
    }

    /// Board memory of `len` bytes, a multiple of 8.
    pub fn with_len(len: usize) -> Board {
        Board {
            words: vec![0u64; len / 8].into_boxed_slice(),
        }
    }

    /// The buffer outlives every `Lent` made from it: `Bench` keeps both.
    #[allow(unsafe_code)]
    pub fn lend(&mut self) -> Lent {
        // SAFETY: 8-aligned, as long as the words, owned by the bench next to the engine.
        unsafe { Lent::new(self.words.as_mut_ptr().cast(), self.words.len() * 8).unwrap() }
    }

    pub fn bytes(&self) -> Vec<u8> {
        self.words.iter().flat_map(|w| w.to_ne_bytes()).collect()
    }

    pub fn dword(&self, off: u32) -> u32 {
        let b = self.bytes();
        u32::from_le_bytes(b[off as usize..][..4].try_into().unwrap())
    }
}

impl Default for Board {
    fn default() -> Board {
        Board::new()
    }
}

pub struct Bench {
    pub eng: R300Engine<Ram>,
    pub ram: Ram,
    /// The CPU's view of board memory, as the shell's mapping would be.
    pub cpu: Lent,
    pub board: Board,
    /// Where the next ring packet goes: a bench that takes over a saved CP state sets it.
    pub wptr: u32,
    notified: Arc<std::sync::atomic::AtomicU32>,
    /// `poke`s not yet reported to the engine.
    stored: std::sync::Mutex<Vec<(u64, u64)>>,
}

pub fn f(v: f32) -> u32 {
    v.to_bits()
}

/// The clip rectangles' and scissors' coordinate bias (see `pipeline::CLIP_BIAS`).
pub const BIAS: u32 = 1440;

/// A write of the 3D scissor registers for the inclusive pixel box (the bias is added).
pub fn scissor(x0: u32, y0: u32, x1: u32, y1: u32) -> [u32; 3] {
    [
        t0(0x43e0, 2),
        (x0 + BIAS) | (y0 + BIAS) << 13,
        (x1 + BIAS) | (y1 + BIAS) << 13,
    ]
}

pub fn t0(reg: u32, n: u32) -> u32 {
    (n - 1) << 16 | reg >> 2
}

pub fn t3(opcode: u8, n: u32) -> u32 {
    3 << 30 | (n - 1) << 16 | (opcode as u32) << 8
}

/// A packet stream under construction.
#[derive(Default)]
pub struct Pm4(pub Vec<u32>);

impl Pm4 {
    pub fn reg(&mut self, r: u32, v: &[u32]) -> &mut Pm4 {
        self.0.push(t0(r, v.len() as u32));
        self.0.extend_from_slice(v);
        self
    }

    /// One register written `v.len()` times (the one-register-write form).
    pub fn burst(&mut self, r: u32, v: &[u32]) -> &mut Pm4 {
        self.0.push(t0(r, v.len() as u32) | 1 << 15);
        self.0.extend_from_slice(v);
        self
    }

    pub fn t3(&mut self, opcode: u8, body: &[u32]) -> &mut Pm4 {
        self.0.push(t3(opcode, body.len() as u32));
        self.0.extend_from_slice(body);
        self
    }
}

impl Bench {
    pub fn new(backend: Box<dyn Backend>) -> Bench {
        Bench::with_vram(backend, VRAM_BYTES)
    }

    /// A bench whose board memory is `len` bytes.
    pub fn with_vram(backend: Box<dyn Backend>, len: usize) -> Bench {
        Bench::with_chip(backend, len, Chip::R3xx)
    }

    /// A bench whose board memory is `len` bytes and whose chip is `chip`.
    pub fn with_chip(backend: Box<dyn Backend>, len: usize, chip: Chip) -> Bench {
        let ram = Ram::new();
        let mut board = Board::with_len(len);
        let notified = Arc::new(std::sync::atomic::AtomicU32::new(0));
        let n = notified.clone();
        let mut eng = R300Engine::with_chip(
            ram.clone(),
            board.lend(),
            backend,
            Some(Box::new(move || {
                n.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
            })),
            chip,
        );
        let probe = ram.clone();
        eng.set_bus_probe(Box::new(move |addr| probe.translates(addr)));
        let cpu = board.lend();
        let mut b = Bench {
            eng,
            ram,
            cpu,
            board,
            wptr: 0,
            notified,
            stored: Default::default(),
        };
        b.program_cp();
        b
    }

    /// The ring, write-back, scratch and bus-master mode as the IRIX driver sets them: a
    /// 256-dword ring with block size 0x3f. A device reset needs it again.
    pub fn program_cp(&mut self) {
        let b = self;
        b.wr(CP_RB_BASE, RING);
        b.wr(CP_RB_CNTL, 7 | 0x3f << 8);
        b.wr(CP_RB_RPTR_ADDR, RPTR_WB);
        b.wr(SCRATCH_ADDR, SCRATCH_WB);
        b.wr(SCRATCH_UMSK, 0x3f);
        b.wr(CP_CSQ_CNTL, 8 << 28);
        b.wptr = 0;
    }

    pub fn wr(&mut self, off: u32, val: u32) {
        let done = self.eng.write(off, 32, val as u64);
        // A faulted engine takes no more writes.
        assert!(
            done == sgi_engine::Write::Done || self.fault().is_some(),
            "{done:?}"
        );
    }

    pub fn rd(&mut self, off: u32) -> u32 {
        match self.eng.read(off, 32) {
            sgi_engine::Read::Value(v) => v as u32,
            _ if self.fault().is_some() => 0,
            other => panic!("read {off:#x}: {other:?}"),
        }
    }

    pub fn fault(&self) -> Option<String> {
        self.eng.fault()
    }

    /// Run everything to completion, or until the engine faults.
    pub fn settle(&mut self) {
        let idle = self.eng.wait_idle(0, u64::MAX);
        assert!(idle == Idle::Yes || self.eng.fault().is_some(), "{idle:?}");
    }

    /// Put `words` in the ring, in pieces that fit, running the engine between them.
    pub fn submit(&mut self, words: &[u32]) {
        for piece in words.chunks(RING_DWORDS as usize / 2) {
            self.settle();
            for &w in piece {
                self.ram.put(RING + 4 * self.wptr, &[w]);
                self.wptr = (self.wptr + 1) % RING_DWORDS;
            }
            // What the shell's collect reports at a doorbell.
            for (off, len) in std::mem::take(&mut *self.stored.lock().unwrap()) {
                self.eng.guest_stores(off, len);
            }
            self.wr(CP_RB_WPTR, self.wptr);
        }
        self.settle();
    }

    pub fn irq(&self) -> u64 {
        self.eng.irq_levels()
    }

    pub fn device_reset(&mut self) {
        self.eng.reset().unwrap();
    }

    /// Run `words` from indirect buffer 1.
    pub fn submit_ib(&mut self, words: &[u32]) {
        self.ram.put(IB1, words);
        let mut p = Pm4::default();
        p.reg(CP_IB_BASE, &[IB1, words.len() as u32]);
        self.submit(&p.0);
    }

    /// Ring indirect buffer 1 with `words` and `pump` once; nothing waits for the device.
    pub fn start_ib(&mut self, words: &[u32]) {
        self.ring_ib(words);
        self.pump();
    }

    /// Ring indirect buffer 1 with `words` and run none of it.
    pub fn ring_ib(&mut self, words: &[u32]) {
        self.ram.put(IB1, words);
        for w in [t0(CP_IB_BASE, 2), IB1, words.len() as u32] {
            self.ram.put(RING + 4 * self.wptr, &[w]);
            self.wptr = (self.wptr + 1) % RING_DWORDS;
        }
        self.wr(CP_RB_WPTR, self.wptr);
    }

    /// Run one slice of the stream.
    pub fn slice(&mut self) {
        self.eng.wait_idle(0, 0);
    }

    /// One pass of the shell's bottom half; returns the interrupt lines.
    pub fn pump(&mut self) -> u64 {
        self.eng.wait_idle(0, 1_000_000_000);
        self.eng.advance(0).irq_levels
    }

    /// Program `scene`, apply `(register, value)` overrides, draw one triangle and settle.
    pub fn b_program_then(&mut self, scene: &Scene, over: &[(u32, u32)]) {
        self.ram.put(VERTS, &floats(&LOWER_LEFT));
        self.ram.put(COL_AT, &floats(&[FLAT, FLAT, FLAT].concat()));
        let mut p = scene.program();
        for &(r, v) in over {
            p.reg(r, &[v]);
        }
        p.0.extend(load_two_arrays(VERTS, COL_AT));
        p.0.extend(draw_list(4, 3));
        self.submit_ib(&p.0);
    }

    pub fn notes(&mut self) -> Vec<String> {
        let mut v = Vec::new();
        self.eng.drain_events(&mut v, usize::MAX);
        v.into_iter()
            .filter_map(|e| {
                if let Event::Note(t) = e {
                    Some(t)
                } else {
                    None
                }
            })
            .collect()
    }

    pub fn notifications(&self) -> u32 {
        self.notified.load(std::sync::atomic::Ordering::Relaxed)
    }

    /// A CPU store of `bytes` at board-memory offset `off`.
    pub fn poke(&self, off: u32, bytes: &[u8]) {
        for (i, &v) in bytes.iter().enumerate() {
            let a = off as usize + i;
            let mut w = self.cpu.load(a / 8).to_ne_bytes();
            w[a % 8] = v;
            self.cpu.store(a / 8, u64::from_ne_bytes(w));
        }
        let stored = (u64::from(off), bytes.len() as u64);
        self.stored.lock().unwrap().push(stored);
    }

    pub fn pixel(&self, x: u32, y: u32) -> u32 {
        self.board.dword(COLOR_AT + 4 * (y * W + x))
    }
}

// ---------------------------------------------------------------- assemblers

/// A PVS source: file 0 temp, 1 input, 2 constant, 3 alternate temp.
pub fn vsrc(file: u32, off: u32, swz: [u32; 4]) -> u32 {
    file | off << 5 | swz[0] << 13 | swz[1] << 16 | swz[2] << 19 | swz[3] << 22
}

pub const XYZW: [u32; 4] = [0, 1, 2, 3];

/// A PVS instruction. `code`: vector op number, or math op number with `math`.
pub fn vinst(code: u32, math: bool, dst_file: u32, dst: u32, mask: u32, s: [u32; 3]) -> [u32; 4] {
    [
        code | (math as u32) << 6 | dst_file << 8 | dst << 13 | mask << 20,
        s[0],
        s[1],
        s[2],
    ]
}

pub const V_DOT: u32 = 1;
pub const V_MUL: u32 = 2;
pub const V_ADD: u32 = 3;
pub const V_MAD: u32 = 4;
pub const M_RCP: u32 = 7;
const OUT: u32 = 2;
const TEMP: u32 = 0;

/// Pass the position and the colour through (an ADD of zero).
pub fn vs_pass() -> Vec<[u32; 4]> {
    let zero = vsrc(2, 0, [4, 4, 4, 4]);
    vec![
        vinst(V_ADD, false, OUT, 0, 15, [vsrc(1, 0, XYZW), zero, zero]),
        vinst(V_ADD, false, OUT, 1, 15, [vsrc(1, 1, XYZW), zero, zero]),
    ]
}

/// Position through the matrix whose rows are constants 0 to 3 (one DOT per component), colour passed through.
pub fn vs_transform() -> Vec<[u32; 4]> {
    let zero = vsrc(2, 0, [4, 4, 4, 4]);
    let mut v: Vec<_> = (0..4)
        .map(|c| {
            vinst(
                V_DOT,
                false,
                OUT,
                0,
                1 << c,
                [vsrc(1, 0, XYZW), vsrc(2, c, XYZW), zero],
            )
        })
        .collect();
    v.push(vinst(
        V_ADD,
        false,
        OUT,
        1,
        15,
        [vsrc(1, 1, XYZW), zero, zero],
    ));
    v
}

/// The position through, and the colour scaled by the reciprocal of its alpha and offset by constant 4:
/// the math engine, a temporary and a multiply-add.
pub fn vs_math() -> Vec<[u32; 4]> {
    let zero = vsrc(2, 0, [4, 4, 4, 4]);
    vec![
        vinst(V_ADD, false, OUT, 0, 15, [vsrc(1, 0, XYZW), zero, zero]),
        vinst(
            M_RCP,
            true,
            TEMP,
            0,
            15,
            [vsrc(1, 1, [3, 3, 3, 3]), zero, zero],
        ),
        vinst(
            V_MAD,
            false,
            OUT,
            1,
            15,
            [vsrc(1, 1, XYZW), vsrc(0, 0, XYZW), vsrc(2, 4, XYZW)],
        ),
    ]
}

/// Position, colour and a texture coordinate passed through.
pub fn vs_tex() -> Vec<[u32; 4]> {
    let zero = vsrc(2, 0, [4, 4, 4, 4]);
    (0..3)
        .map(|i| vinst(V_ADD, false, OUT, i, 15, [vsrc(1, i, XYZW), zero, zero]))
        .collect()
}

/// A fragment ALU slot: colour op and operands, alpha op and operands, as the registers hold them.
#[derive(Clone, Copy)]
pub struct Slot {
    pub rgb_addr: u32,
    pub alpha_addr: u32,
    pub rgb_inst: u32,
    pub alpha_inst: u32,
}

const ONE_RGB: u32 = 21;
const ZERO_RGB: u32 = 20;
const ONE_A: u32 = 17;
const ZERO_A: u32 = 16;

/// out0 = p0 * p1 + p2 for the colour half, with addresses `a` and selects (rgb) and (alpha).
pub fn slot(
    op_rgb: u32,
    sel: [u32; 3],
    op_a: u32,
    asel: [u32; 3],
    a: [u32; 3],
    dest: u32,
    out: bool,
) -> Slot {
    let (wm, om) = if out { (0, 7) } else { (7, 0) };
    Slot {
        rgb_addr: a[0] | a[1] << 6 | a[2] << 12 | dest << 18 | wm << 23 | om << 26,
        alpha_addr: a[0]
            | a[1] << 6
            | a[2] << 12
            | dest << 18
            | (!out as u32) << 23
            | (out as u32) << 24,
        rgb_inst: sel[0] | sel[1] << 7 | sel[2] << 14 | op_rgb << 23,
        alpha_inst: asel[0] | asel[1] << 7 | asel[2] << 14 | op_a << 23,
    }
}

/// r0 passed to the output.
pub fn fs_pass() -> Vec<Vec<Slot>> {
    vec![vec![slot(
        0,
        [0, ONE_RGB, ZERO_RGB],
        0,
        [9, ONE_A, ZERO_A],
        [0, 0, 0],
        0,
        true,
    )]]
}

/// out = r0 * k0 + k1: constants as addresses 32 and 33.
pub fn fs_constants() -> Vec<Vec<Slot>> {
    vec![vec![slot(
        0,
        [0, 4, 8],
        0,
        [9, 10, 11],
        [0, 32, 33],
        0,
        true,
    )]]
}

/// Two slots: r1 = min(r0 * k0, k1) (alpha: a * k0.a), out = dot3(r1, r1) in colour with r1's alpha through.
pub fn fs_chain() -> Vec<Vec<Slot>> {
    vec![vec![
        slot(0, [0, 4, 8], 0, [9, 10, ZERO_A], [0, 32, 0], 1, false),
        slot(
            1,
            [0, 0, ZERO_RGB],
            0,
            [9, ONE_A, ZERO_A],
            [1, 1, 0],
            0,
            true,
        ),
    ]]
}

/// Two indirection levels, ALU only: level 0 r1 = r0 * k0, level 1 out = r1 + k1.
pub fn fs_levels() -> Vec<Vec<Slot>> {
    vec![
        vec![slot(
            0,
            [0, 4, ZERO_RGB],
            0,
            [9, 10, ZERO_A],
            [0, 32, 0],
            1,
            false,
        )],
        vec![slot(
            0,
            [0, ONE_RGB, 8],
            0,
            [9, ONE_A, 11],
            [1, 0, 33],
            0,
            true,
        )],
    ]
}

/// out = colour (r0) times the texel (r2).
pub fn fs_tex() -> Vec<Vec<Slot>> {
    vec![vec![slot(
        0,
        [0, 4, ZERO_RGB],
        0,
        [9, 10, ZERO_A],
        [0, 2, 0],
        0,
        true,
    )]]
}

// ------------------------------------------------------------------ the state

pub struct Scene {
    pub vs: Vec<[u32; 4]>,
    pub vs_consts: Vec<[u32; 4]>,
    pub fs: Vec<Vec<Slot>>,
    pub fs_consts: Vec<[u32; 4]>,
    /// Vertex arrays: (element type, destination input, last of its array) and swizzle write mask per element.
    pub stream: Vec<(u32, u32, bool, bool)>,
    pub depth: Option<(u32, bool)>,
    pub cull: u32,
    pub w0_inverse: bool,
    /// Register writes appended after everything above: (register, values).
    pub extra: Vec<(u32, Vec<u32>)>,
}

impl Scene {
    pub fn new() -> Scene {
        Scene {
            vs: vs_pass(),
            vs_consts: vec![],
            fs: fs_pass(),
            fs_consts: vec![],
            // Position as float3 in its own array, then colour as float4 in another.
            stream: vec![(2, 0, true, false), (3, 1, true, false)],
            depth: None,
            cull: 0,
            w0_inverse: true,
            extra: vec![],
        }
    }

    /// The register writes that set the whole pipeline up.
    pub fn program(&self) -> Pm4 {
        let mut p = Pm4::default();
        p.reg(0x2200, &[0]);
        p.burst(
            0x2208,
            &self.vs.iter().flatten().copied().collect::<Vec<_>>(),
        );
        p.reg(0x2284, &[0]);
        let last = self.vs.len() as u32 - 1;
        p.reg(0x22d0, &[last << 10 | last << 20]);
        if !self.vs_consts.is_empty() {
            p.reg(0x2200, &[0x200]);
            p.burst(
                0x2208,
                &self.vs_consts.iter().flatten().copied().collect::<Vec<_>>(),
            );
        }
        // Stream program: two elements per register, with their swizzles.
        let mut cntl = [0u32; 8];
        let mut ext = [0u32; 8];
        for (i, &(ty, dst, last, norm)) in self.stream.iter().enumerate() {
            let c = ty | dst << 8 | (last as u32) << 13 | (norm as u32) << 15;
            let e = 0xf688u32;
            cntl[i / 2] |= c << (16 * (i % 2));
            ext[i / 2] |= e << (16 * (i % 2));
        }
        p.reg(0x2150, &cntl).reg(0x21e0, &ext);
        p.reg(0x2090, &[0b11]).reg(0x2094, &[0]);
        let vte = 0x3f | if self.w0_inverse { 1 << 10 } else { 0 };
        p.reg(0x20b0, &[vte]);
        p.reg(
            0x2098,
            &[f(32.0), f(32.0), f(-16.0), f(16.0), f(0.5), f(0.5)],
        );
        // Rasterizer: one colour, Gouraud, into register 0.
        p.reg(0x4300, &[1 << 7])
            .reg(0x4304, &[0])
            .reg(0x4310, &[0])
            .reg(0x4330, &[1 << 14]);
        p.reg(0x4278, &[0xa]).reg(0x42b8, &[self.cull]);
        // The rule resets to 0, which hides every pixel: drivers write all-visible.
        p.reg(0x43d0, &[0xffff]);
        // Fragment program: levels, code, constants.
        let nlevel = self.fs.len() as u32 - 1;
        let (mut addr, mut at) = ([0u32; 4], 0u32);
        for (i, lvl) in self.fs.iter().enumerate() {
            let slot = 4 - self.fs.len() + i;
            // A level after the first carries a one-instruction no-op texture segment.
            addr[slot] = at | (lvl.len() as u32 - 1) << 6;
            at += lvl.len() as u32;
        }
        p.reg(0x4600, &[nlevel, 8, 0]).reg(0x4610, &addr);
        for (i, s) in self.fs.iter().flatten().enumerate() {
            let o = 4 * i as u32;
            p.reg(0x46c0 + o, &[s.rgb_addr])
                .reg(0x47c0 + o, &[s.alpha_addr]);
            p.reg(0x48c0 + o, &[s.rgb_inst])
                .reg(0x49c0 + o, &[s.alpha_inst]);
        }
        for (i, k) in self.fs_consts.iter().enumerate() {
            p.reg(0x4c00 + 16 * i as u32, k);
        }
        p.reg(0x46a4, &[0x1b00]);
        // Targets: ARGB8888 colour buffer, optional 24-bit depth.
        p.reg(0x4e0c, &[0xf])
            .reg(0x4e28, &[COLOR_AT])
            .reg(0x4e38, &[(W / 2) << 1 | 6 << 21]);
        if let Some((func, write)) = self.depth {
            p.reg(0x4f00, &[2 | (write as u32) << 2])
                .reg(0x4f04, &[func])
                .reg(0x4f10, &[2]);
            p.reg(0x4f20, &[DEPTH_AT]).reg(0x4f24, &[(W / 4) << 2]);
        } else {
            p.reg(0x4f00, &[0]);
        }
        for (r, v) in &self.extra {
            p.reg(*r, v);
        }
        p
    }
}

impl Default for Scene {
    fn default() -> Scene {
        Scene::new()
    }
}

/// A DRAW_VBUF_2 of `n` vertices: `prim` 4 list, 5 fan, 6 strip.
pub fn draw_list(prim: u32, n: u32) -> Vec<u32> {
    vec![t3(op::DRAW_VBUF_2, 1), prim | 2 << 4 | n << 16]
}

/// LOAD_VBPNTR for float arrays: (address, dwords per vertex), tightly packed.
pub fn load_arrays(arrays: &[(u32, u32)]) -> Vec<u32> {
    let mut body = vec![arrays.len() as u32];
    for (i, pair) in arrays.chunks(2).enumerate() {
        let attr = pair
            .iter()
            .enumerate()
            .fold(0, |a, (k, &(_, n))| a | (n | n << 8) << (16 * k));
        body.push(attr);
        body.extend(pair.iter().map(|&(addr, _)| addr));
        let _ = i;
    }
    let mut v = vec![t3(op::LOAD_VBPNTR, body.len() as u32)];
    v.extend(body);
    v
}

/// LOAD_VBPNTR for two arrays: positions (3 dwords) and colours (4 dwords).
pub fn load_two_arrays(pos: u32, col: u32) -> Vec<u32> {
    vec![
        t3(op::LOAD_VBPNTR, 4),
        2,
        3 | 3 << 8 | 4 << 16 | 4 << 24,
        pos,
        col,
    ]
}

/// Everything a scene leaves behind.
#[derive(Debug, PartialEq, Eq)]
pub struct Outcome {
    pub irq: u64,
    pub regs: [u32; 2],
    pub dwords: u64,
    pub vram: Vec<u8>,
    pub host: Vec<u8>,
    /// The scratch write-backs, in the order they reached the host.
    pub fences: Writes,
    pub scan: Vec<u32>,
    pub notes: Vec<String>,
    pub stats: DrawStats,
    pub fault: Option<String>,
}

fn outcome(mut b: Bench, scan: Vec<u32>) -> Outcome {
    // A resident back end's draws reach board memory only when read.
    if let Some((from, end)) = b.eng.owned_span() {
        b.eng
            .aperture(from, &mut vec![0; (end - from) as usize], false);
    }
    let notes = b.notes();
    let host = b.ram.0.lock().unwrap()[..0x1000].to_vec();
    let fences = b.ram.3.lock().unwrap().clone();
    let regs = [b.rd(CP_RB_RPTR), b.rd(CP_RB_WPTR)];
    Outcome {
        irq: b.eng.irq_levels(),
        regs,
        dwords: b.eng.cp().stats().dwords,
        vram: b.board.bytes(),
        host,
        fences,
        scan,
        notes,
        stats: b.eng.stats(),
        fault: b.fault(),
    }
}

fn set_display(b: &mut Bench, pix: u32, w: u32, h: u32, pitch_px: u32, offset: u32) {
    b.wr(0x50, 1 << 25 | pix << 8);
    b.wr(0x200, (w / 8 - 1) << 16);
    b.wr(0x208, (h - 1) << 16);
    b.wr(0x224, offset);
    b.wr(0x22c, pitch_px / 8);
}

pub fn floats(v: &[f32]) -> Vec<u32> {
    v.iter().map(|&x| f(x)).collect()
}

/// An fp24 word for the fragment unit's constants.
pub fn h(v: f32) -> u32 {
    crate::shader::float::FP24.from_f32_bits(v.to_bits())
}

const COL_AT: u32 = VERTS + 0x1_0000;

/// Draw `pos` (3 floats a vertex) with `col` (4 a vertex) from separate arrays, after programming `scene`.
pub fn draw_with(b: &mut Bench, scene: &Scene, pos: &[f32], col: &[f32], prim: u32) {
    let n = pos.len() as u32 / 3;
    b.ram.put(VERTS, &floats(pos));
    b.ram.put(COL_AT, &floats(col));
    let mut p = scene.program();
    p.0.extend(load_two_arrays(VERTS, COL_AT));
    p.0.extend(draw_list(prim, n));
    b.submit_ib(&p.0);
}

pub const RED: [f32; 4] = [1.0, 0.0, 0.0, 1.0];
pub const GREEN: [f32; 4] = [0.0, 1.0, 0.0, 1.0];
pub const BLUE: [f32; 4] = [0.0, 0.0, 1.0, 1.0];
pub const FLAT: [f32; 4] = [0.2, 0.4, 0.8, 1.0];

fn colors(c: &[[f32; 4]]) -> Vec<f32> {
    c.iter().flatten().copied().collect()
}

/// The lower-left half of the screen.
pub const LOWER_LEFT: [f32; 9] = [-1.0, -1.0, 0.0, 1.0, -1.0, 0.0, -1.0, 1.0, 0.0];

type Scn = fn(&mut Bench);

fn finish(mut b: Bench) -> Outcome {
    let s = scan(&mut b);
    outcome(b, s)
}

pub fn scan(b: &mut Bench) -> Vec<u32> {
    let mut v = Vec::new();
    if b.rd(0x50) >> 25 & 1 != 0 {
        b.eng.picture(Head::One, &mut v).unwrap();
    }
    v
}

fn flat(b: &mut Bench) {
    draw_with(b, &Scene::new(), &LOWER_LEFT, &colors(&[FLAT; 3]), 4);
}

fn gouraud(b: &mut Bench) {
    draw_with(
        b,
        &Scene::new(),
        &[-1.0, -1.0, 0.0, 1.0, -1.0, 0.0, 0.0, 1.0, 0.0],
        &colors(&[RED, GREEN, BLUE]),
        4,
    );
    set_display(b, 6, W, H, W, COLOR_AT);
}

/// Identity matrix in constants 0 to 3, then the extra rows a scene wants.
pub fn identity() -> Vec<[u32; 4]> {
    (0..4)
        .map(|r| {
            (0..4)
                .map(|c| f((r == c) as u32 as f32))
                .collect::<Vec<_>>()
                .try_into()
                .unwrap()
        })
        .collect()
}

fn depth(b: &mut Bench) {
    // 24-bit depth cleared to 1.0 by a CPU store, then a far triangle over everything, a near one over the
    // left half and a farther one over everything again: only the first two show.
    for i in 0..(W * H) {
        b.poke(DEPTH_AT + 4 * i, &0xffff_ff00u32.to_le_bytes());
    }
    let mut sc = Scene::new();
    sc.vs = vs_transform();
    sc.vs_consts = identity();
    sc.depth = Some((1, true));
    let big = |z: f32| [-1.0, -1.0, z, 3.0, -1.0, z, -1.0, 3.0, z];
    let half = |z: f32| [-1.0, -1.0, z, 0.0, -1.0, z, -1.0, 3.0, z];
    draw_with(b, &sc, &big(0.0), &colors(&[RED; 3]), 4);
    draw_with(b, &sc, &half(-0.5), &colors(&[BLUE; 3]), 4);
    draw_with(b, &sc, &big(0.5), &colors(&[GREEN; 3]), 4);
}

fn state_between_draws(b: &mut Bench) {
    // Two draws in one stream with a register write between them: each must run under the state its
    // own packets left. The second draw writes only the blue channel.
    let sc = Scene::new();
    b.ram.put(VERTS, &floats(&LOWER_LEFT));
    b.ram.put(COL_AT, &floats(&colors(&[FLAT; 3])));
    b.ram.put(COL_AT + 0x1000, &floats(&colors(&[[1.0; 4]; 3])));
    let mut p = sc.program();
    p.0.extend(load_two_arrays(VERTS, COL_AT));
    p.0.extend(draw_list(4, 3));
    p.reg(0x4e0c, &[1]);
    p.0.extend(load_two_arrays(VERTS, COL_AT + 0x1000));
    p.0.extend(draw_list(4, 3));
    b.submit_ib(&p.0);
}

fn soft_reset(b: &mut Bench) {
    // A draw, a 3D soft reset, the state written again and a second draw, then another reset and
    // a full-screen draw that finds an empty pipe and is refused.
    let sc = Scene::new();
    let upper_right = [1.0, -1.0, 0.0, 1.0, 1.0, 0.0, -1.0, 1.0, 0.0];
    let all = [-1.0, -1.0, 0.0, 3.0, -1.0, 0.0, -1.0, 3.0, 0.0];
    for (i, (pos, c)) in [(LOWER_LEFT, FLAT), (upper_right, RED), (all, GREEN)]
        .into_iter()
        .enumerate()
    {
        b.ram.put(VERTS + 0x1000 * i as u32, &floats(&pos));
        b.ram
            .put(COL_AT + 0x1000 * i as u32, &floats(&colors(&[c; 3])));
    }
    let mut p = sc.program();
    for i in 0..3u32 {
        if i > 0 {
            p.reg(0x429c, &[0x100]);
        }
        if i == 1 {
            p.0.extend(sc.program().0);
        }
        p.0.extend(load_two_arrays(VERTS + 0x1000 * i, COL_AT + 0x1000 * i));
        p.0.extend(draw_list(4, 3));
    }
    b.submit_ib(&p.0);
}

fn cull_scissor(b: &mut Bench) {
    // Cull back faces, where a front face has positive screen-space area. A scissor keeps columns 4 to 13
    // and rows 16 to 27. The negative-area triangle must not show; the positive one shows inside the scissor.
    let mut sc = Scene::new();
    sc.cull = 2;
    let back = [-1.0, -1.0, 0.0, 0.0, -1.0, 0.0, -1.0, 0.0, 0.0];
    let front = [-1.0, -1.0, 0.0, -1.0, 0.0, 0.0, 0.0, -1.0, 0.0];
    b.submit(&scissor(4, 16, 13, 27));
    draw_with(b, &sc, &back, &colors(&[RED; 3]), 4);
    draw_with(b, &sc, &front, &colors(&[GREEN; 3]), 4);
}

fn quad_forms(b: &mut Bench) {
    // One quad three ways, each in its own quarter of the screen: two triangles in the lower right, a strip
    // in the upper right, a fan in the upper left.
    let q = [[0.0, -1.0], [1.0, -1.0], [1.0, 0.0], [0.0, 0.0]];
    let at = |i: &[usize], dx: f32, dy: f32| {
        i.iter()
            .flat_map(|&k| [q[k][0] + dx, q[k][1] + dy, 0.0])
            .collect::<Vec<f32>>()
    };
    let flat = |n: usize| colors(&vec![FLAT; n]);
    let sc = Scene::new();
    draw_with(b, &sc, &at(&[0, 1, 2, 0, 2, 3], 0.0, 0.0), &flat(6), 4);
    draw_with(b, &sc, &at(&[0, 1, 3, 2], 0.0, 1.0), &flat(4), 6);
    draw_with(b, &sc, &at(&[0, 1, 2, 3], -1.0, 1.0), &flat(4), 5);
}

/// Window positions (pixels, y down) as vertex positions in the scene's clip space.
pub fn window(pts: &[(f32, f32)]) -> Vec<f32> {
    pts.iter()
        .flat_map(|&(x, y)| [x / 32.0 - 1.0, 1.0 - y / 16.0, 0.0])
        .collect()
}

/// The vertices of the native quad forms: two quads in the left half, a quad strip of two quads
/// below on the right, and a pentagon above it.
pub const QUAD_PAIR: [(f32, f32); 8] = [
    (0.0, 31.0),
    (16.0, 31.0),
    (16.0, 0.0),
    (0.0, 0.0),
    (16.0, 31.0),
    (32.0, 31.0),
    (32.0, 0.0),
    (16.0, 0.0),
];
pub const QUAD_RUN: [(f32, f32); 6] = [
    (32.0, 31.0),
    (32.0, 16.0),
    (48.0, 31.0),
    (48.0, 16.0),
    (63.0, 31.0),
    (63.0, 16.0),
];
pub const PENTAGON: [(f32, f32); 5] = [
    (48.0, 15.0),
    (62.0, 11.0),
    (56.0, 1.0),
    (40.0, 1.0),
    (34.0, 11.0),
];

fn native_quads(b: &mut Bench) {
    // A quad list (two quads), a quad strip (two quads sharing an edge) and a polygon, one colour a
    // primitive so the cut of a quad into triangles does not show.
    let sc = Scene::new();
    draw_with(b, &sc, &window(&QUAD_PAIR), &colors(&[FLAT; 8]), 13);
    draw_with(b, &sc, &window(&QUAD_RUN), &colors(&[BLUE; 6]), 14);
    draw_with(b, &sc, &window(&PENTAGON), &colors(&[GREEN; 5]), 15);
}

/// GA_POINT_SIZE for a point `w` by `h` pixels: the half sizes in 1/12 pixel.
pub fn point_size(w: u32, h: u32) -> u32 {
    ((6 * w) << 16) | (6 * h)
}

/// The points: window position, size in pixels and colour.
pub const POINT_SET: [((f32, f32), Rgba); 6] = [
    ((4.5, 4.5), RED),
    ((10.5, 4.5), GREEN),
    ((20.0, 8.0), BLUE),
    ((30.5, 10.5), FLAT),
    // Outside the view volume, so dropped whole; and at the corner, so cut by the screen.
    ((-2.0, 20.0), RED),
    ((63.5, 31.5), GREEN),
];
type Rgba = [f32; 4];

fn points(b: &mut Bench) {
    // Four points, each its own size: all four share the register (one size a draw), so draw them
    // one at a time. The last is wider than tall.
    for (i, &(at, c)) in POINT_SET.iter().enumerate() {
        let (w, h) = [(1, 1), (3, 3), (4, 4), (5, 2), (3, 3), (3, 3)][i];
        let mut sc = Scene::new();
        sc.extra = vec![(0x421c, vec![point_size(w, h)])];
        draw_with(b, &sc, &window(&[at]), &colors(&[c]), 1);
    }
}

/// GA_LINE_CNTL: half the width in 1/12 pixel, and the end type (2 square, 3 computed).
pub fn line_cntl(width: u32, end: u32) -> u32 {
    (6 * width) | (end << 16)
}

fn lines(b: &mut Bench) {
    // One pixel wide, square ends: a horizontal, a vertical and a diagonal line from a list; then a
    // three wide line with ends perpendicular to its slope, a strip and a loop.
    let mut sc = Scene::new();
    sc.extra = vec![(0x4234, vec![line_cntl(1, 2)])];
    let list = [
        (2.5, 2.5),
        (12.5, 2.5),
        (20.5, 2.5),
        (20.5, 12.5),
        (30.5, 2.5),
        (40.5, 12.5),
    ];
    draw_with(b, &sc, &window(&list), &colors(&[RED; 6]), 2);
    sc.extra = vec![(0x4234, vec![line_cntl(3, 3)])];
    let wide = [(44.5, 20.5), (58.5, 26.5)];
    draw_with(b, &sc, &window(&wide), &colors(&[GREEN; 2]), 2);
    sc.extra = vec![(0x4234, vec![line_cntl(1, 2)])];
    let strip = [(2.5, 20.5), (2.5, 28.5), (12.5, 28.5)];
    draw_with(b, &sc, &window(&strip), &colors(&[BLUE; 3]), 3);
    let tri = [(18.5, 20.5), (28.5, 20.5), (23.5, 28.5)];
    draw_with(b, &sc, &window(&tri), &colors(&[FLAT; 3]), 12);
    // Cut at the left of the view volume.
    let cut = [(-30.5, 31.5), (6.5, 31.5)];
    draw_with(b, &sc, &window(&cut), &colors(&[GREEN; 2]), 2);
}

fn indexed_immediate(b: &mut Bench) {
    let sc = Scene::new();
    // Indices 2, 0, 1 through the second indirect buffer, over the position and colour arrays.
    b.ram.put(VERTS, &floats(&LOWER_LEFT));
    b.ram.put(COL_AT, &floats(&colors(&[RED, GREEN, BLUE])));
    b.ram.put(IB2, &[2, 1]);
    let mut p = sc.program();
    p.0.extend(load_two_arrays(VERTS, COL_AT));
    p.0.push(t3(op::DRAW_INDX_2, 1));
    p.0.push(4 | 1 << 4 | 3 << 16);
    p.t3(op::INDX_BUFFER, &[0x2040 >> 2, IB2, 2]);
    b.submit_ib(&p.0);
    // The same triangle again as immediate vertices, interleaved, in the upper right.
    let mut sc2 = Scene::new();
    sc2.stream = vec![(2, 0, false, false), (3, 1, true, false)];
    let v = [[0.0, 0.0, 0.0], [1.0, 0.0, 0.0], [1.0, 1.0, 0.0]];
    let mut imm = vec![];
    for (i, p) in v.iter().enumerate() {
        imm.extend(floats(p));
        imm.extend(floats(&[RED, GREEN, BLUE][i]));
    }
    let mut p = sc2.program();
    p.reg(0x20b4, &[7]);
    let mut body = vec![4 | 3 << 4 | 3 << 16];
    body.extend(imm);
    p.t3(op::DRAW_IMMD_2, &body);
    b.submit_ib(&p.0);
}

fn perspective(b: &mut Bench) {
    // w = z + 2: the three vertices have w 1, 2 and 3.
    let mut sc = Scene::new();
    sc.vs = vs_transform();
    let mut m = identity();
    m[3] = [0, 0, f(1.0), f(2.0)];
    sc.vs_consts = m;
    let pos = [-1.0, -1.0, -1.0, 1.0, -1.0, 0.0, -1.0, 1.0, 1.0];
    draw_with(b, &sc, &pos, &colors(&[RED, GREEN, BLUE]), 4);
}

fn programs(b: &mut Bench) {
    let mut sc = Scene::new();
    sc.vs = vs_math();
    let z = [0, 0, 0, 0];
    sc.vs_consts = vec![z, z, z, z, [f(0.05), f(0.12), 0, 0]];
    sc.fs = fs_constants();
    sc.fs_consts = vec![
        [h(0.5), h(0.3), h(0.5), h(1.0)],
        [h(0.1), h(0.2), h(0.05), h(0.0)],
    ];
    // Each program draws a band of the screen: a scissor per draw.
    let band = |y: u32| scissor(0, y, W - 1, y + 7);
    b.submit(&band(0));
    draw_with(b, &sc, &LOWER_LEFT, &colors(&[FLAT; 3]), 4);
    sc.vs = vs_pass();
    sc.fs = fs_chain();
    sc.fs_consts = vec![[h(0.5), h(0.3), h(-0.5), h(0.6)]];
    b.submit(&band(8));
    draw_with(b, &sc, &LOWER_LEFT, &colors(&[FLAT; 3]), 4);
    sc.fs = fs_levels();
    sc.fs_consts = vec![
        [h(0.5), h(0.3), h(0.5), h(0.6)],
        [h(0.1), h(0.2), h(0.05), h(0.12)],
    ];
    b.submit(&band(16));
    draw_with(b, &sc, &LOWER_LEFT, &colors(&[FLAT; 3]), 4);
}

const TEX_AT: u32 = 0x8_0000;
const TEX_COORDS_AT: u32 = VERTS + 0x2_0000;

/// A 4x4 8_8_8_8 texture (blue, green, red, alpha from the lowest byte), rows aligned to 32 bytes.
fn texture_bytes() -> Vec<u8> {
    (0..4u32)
        .flat_map(|y| {
            let row = (0..4u32).flat_map(move |x| {
                [
                    (x * 60 + 20) as u8,
                    (y * 60 + 10) as u8,
                    ((x ^ y) * 80 + 30) as u8,
                    255,
                ]
            });
            row.chain([0u8; 16])
        })
        .collect()
}

/// What one textured draw varies.
#[derive(Clone, Copy)]
pub struct TexDraw {
    pub linear: bool,
    /// Coordinate mode for S and T: 0 repeat, 1 mirror, 2 clamp, 6 border.
    pub wrap: u32,
    /// TX_FORMAT1's format and channel selects.
    pub format1: u32,
    /// The lookup: 1 LD, 2 TEXKILL, 3 PROJ.
    pub inst: u32,
    /// Coordinate scale (and q) for the projective lookup.
    pub q: f32,
    /// Rows of the screen the draw covers.
    pub rows: (u32, u32),
}

pub const FORMAT_8888: u32 = 12 | 3 << 9 | 2 << 12 | 1 << 15;

impl TexDraw {
    pub fn new(linear: bool, wrap: u32, rows: (u32, u32)) -> TexDraw {
        TexDraw {
            linear,
            wrap,
            format1: FORMAT_8888,
            inst: 1,
            q: 1.0,
            rows,
        }
    }
}

/// Draw the screen-covering quad with texture coordinates from -0.5 to 1.5 in the rows given,
/// under `d`'s texture state. The texture itself is at `TEX_AT`, `size` texels, `bytes` its words.
pub fn textured_draw(b: &mut Bench, d: TexDraw, size: (u32, u32), pitch: Option<u32>) {
    textured_draw_with(b, d, size, pitch, &[]);
}

/// As `textured_draw`, with register writes applied last.
pub fn textured_draw_with(
    b: &mut Bench,
    d: TexDraw,
    size: (u32, u32),
    pitch: Option<u32>,
    over: &[(u32, Vec<u32>)],
) {
    let mut sc = Scene::new();
    sc.vs = vs_tex();
    sc.fs = if d.inst == 2 { fs_pass() } else { fs_tex() };
    sc.stream = vec![
        (2, 0, true, false),
        (3, 1, true, false),
        (3, 2, true, false),
    ];
    let q = d.q;
    let corner = |x: f32, y: f32| (x, y);
    let quad = [
        corner(-1.0, -1.0),
        corner(1.0, -1.0),
        corner(1.0, 1.0),
        corner(-1.0, -1.0),
        corner(1.0, 1.0),
        corner(-1.0, 1.0),
    ];
    let pos: Vec<f32> = quad.iter().flat_map(|&(x, y)| [x, y, 0.0]).collect();
    let col: Vec<f32> = quad.iter().flat_map(|_| [1.0; 4]).collect();
    let tc: Vec<f32> = quad
        .iter()
        .flat_map(|&(x, y)| [(x + 0.5) * q, (y + 0.5) * q, 0.0, q])
        .collect();
    b.ram.put(VERTS, &floats(&pos));
    b.ram.put(COL_AT, &floats(&col));
    b.ram.put(TEX_COORDS_AT, &floats(&tc));
    let proj = if d.inst == 3 { 3 } else { 5 };
    let ip = 1 << 16 | 4 << 19 | proj << 22;
    sc.extra = vec![
        (0x2094, vec![4]),
        (0x4310, vec![ip]),
        (0x4330, vec![1 << 3 | 1 << 6 | 1 << 14]),
        (0x4600, vec![8, 8, 0]),
        (0x4620, vec![1 | 2 << 6 | d.inst << 15]),
        (0x4104, vec![1]),
        (
            0x4400,
            vec![d.wrap | d.wrap << 3 | (1 + d.linear as u32) << 9 | (1 + d.linear as u32) << 11],
        ),
        (
            0x4480,
            vec![(size.0 - 1) | ((size.1 - 1) << 11) | ((pitch.is_some() as u32) << 31)],
        ),
        (0x44c0, vec![d.format1]),
        (0x4500, vec![pitch.map_or(0, |p| p - 1)]),
        (0x4540, vec![TEX_AT]),
        (0x45c0, vec![0xff44_2288]),
    ];
    sc.extra.extend(over.iter().cloned());
    let mut p = Pm4::default();
    p.0.extend(scissor(0, d.rows.0, W - 1, d.rows.1));
    p.0.extend(sc.program().0);
    p.0.extend(load_arrays(&[(VERTS, 3), (COL_AT, 4), (TEX_COORDS_AT, 4)]));
    p.0.extend(draw_list(4, 6));
    b.submit_ib(&p.0);
}

fn textured(b: &mut Bench) {
    b.poke(TEX_AT, &texture_bytes());
    for (i, (linear, wrap)) in [
        (false, 0),
        (false, 1),
        (false, 2),
        (false, 6),
        (true, 0),
        (true, 1),
        (true, 2),
        (true, 6),
    ]
    .into_iter()
    .enumerate()
    {
        let y = 4 * i as u32;
        textured_draw(b, TexDraw::new(linear, wrap, (y, y + 3)), (4, 4), None);
    }
}

/// Each level of the mipmap scene's 16 by 16 texture is one colour, so the level a lookup read
/// shows in the pixel: red, green, blue, yellow, white (largest first); bytes are stored blue first.
pub const MIP_COLORS: [[u8; 3]; 5] = [
    [255, 0, 0],
    [0, 255, 0],
    [0, 0, 255],
    [255, 255, 0],
    [255, 255, 255],
];

fn mip_bytes() -> Vec<u8> {
    let mut v = Vec::new();
    for (l, c) in MIP_COLORS.iter().enumerate() {
        let side = 16usize >> l;
        for _ in 0..side {
            let row: Vec<u8> = (0..side).flat_map(|_| [c[2], c[1], c[0], 255]).collect();
            v.extend_from_slice(&row);
            v.resize(v.len().next_multiple_of(32), 0);
        }
    }
    v
}

/// The mipmap scene's bands: coordinate scale (level of detail is its log2), filter between levels
/// (0 none, 1 point, 2 linear), bias in 1/32 level, finest level allowed.
pub const MIP_BANDS: [(f32, u32, i32, u32); 12] = [
    (1.0, 1, 0, 0),
    (2.0, 1, 0, 0),
    (4.0, 1, 0, 0),
    (8.0, 1, 0, 0),
    (16.0, 1, 0, 0),
    (32.0, 1, 0, 0),
    (6.0, 2, 0, 0),
    (6.0, 1, 0, 0),
    (1.0, 1, 32, 0),
    (4.0, 1, -32, 0),
    (1.0, 1, 0, 2),
    (1.0, 0, 0, 3),
];

/// The register writes that make the 16 by 16 texture's five levels visible to unit 0.
pub fn mip_state(mip: u32, bias: i32, finest: u32) -> Vec<(u32, Vec<u32>)> {
    vec![
        (0x4480, vec![15 | 15 << 11 | 4 << 26]),
        (0x4400, vec![1 << 9 | 1 << 11 | mip << 13 | finest << 17]),
        (0x4440, vec![(bias as u32 & 0x3ff) << 3]),
    ]
}

fn mipmaps(b: &mut Bench) {
    b.poke(TEX_AT, &mip_bytes());
    for (i, &(q, mip, bias, finest)) in MIP_BANDS.iter().enumerate() {
        let y = 2 * i as u32;
        let mut d = TexDraw::new(false, 0, (y, y + 1));
        d.q = q;
        textured_draw_with(b, d, (16, 16), None, &mip_state(mip, bias, finest));
    }
}

fn point_sprites(b: &mut Bench) {
    // The mipmapped texture on sprites: texture 0's coordinates stuffed from corner words of both
    // orientations, over sizes that are and are not powers of two, so the levels differ.
    b.poke(TEX_AT, &mip_bytes());
    textured_draw_with(
        b,
        TexDraw::new(false, 0, (0, 31)),
        (16, 16),
        None,
        &mip_state(2, 0, 0),
    );
    b.wr(0x2094, 0);
    for (i, (size, source, corners)) in [
        ((8, 8), 1, [0.0, 1.0, 1.0, 0.0]),
        ((11, 13), 2, [0.0, 0.0, 1.0, 1.0]),
        ((16, 6), 1, [2.0, 3.0, -1.0, 0.0]),
        ((5, 30), 2, [0.25, 0.75, 4.0, -2.0]),
    ]
    .into_iter()
    .enumerate()
    {
        b.wr(0x4008, 1 | source << 16);
        for (k, v) in corners.into_iter().enumerate() {
            b.wr(0x4200 + 4 * k as u32, f(v));
        }
        b.wr(0x421c, point_size(size.0, size.1));
        let x = 8.0 + 16.0 * i as f32;
        b.ram.put(VERTS, &floats(&window(&[(x, 16.25)])));
        let mut p = load_arrays(&[(VERTS, 3), (COL_AT, 4), (TEX_COORDS_AT, 4)]);
        p.extend(draw_list(1, 1));
        b.submit_ib(&p);
    }
}

fn texture_formats(b: &mut Bench) {
    // One 8x2 texel row per format at its own offset, drawn in its own band with point sampling.
    let words: [(u32, u32, u32, Vec<u8>); 5] = [
        (0, 1, 0, (0..8u8).map(|i| i * 36).collect()),
        (
            3,
            2,
            0,
            (0..16u8)
                .map(|i| i.wrapping_mul(17).wrapping_add(3))
                .collect(),
        ),
        (
            6,
            2,
            0,
            (0..16u8)
                .map(|i| i.wrapping_mul(59).wrapping_add(7))
                .collect(),
        ),
        (
            10,
            2,
            0,
            (0..16u8)
                .map(|i| i.wrapping_mul(83).wrapping_add(1))
                .collect(),
        ),
        (
            11,
            2,
            0,
            (0..16u8)
                .map(|i| i.wrapping_mul(97).wrapping_add(5))
                .collect(),
        ),
    ];
    for (i, (fmt, _, _, data)) in words.iter().enumerate() {
        b.poke(TEX_AT, data);
        let y = 6 * i as u32;
        let mut d = TexDraw::new(false, 0, (y, y + 5));
        // Red, green, blue and alpha from components 0 to 3 whatever the format.
        d.format1 = fmt | 1 << 15 | 2 << 18 | 5 << 9;
        textured_draw(b, d, (8, 1), None);
    }
}

fn texture_pitch_kill_projection(b: &mut Bench) {
    // A 4x4 texture stored with a pitch of 6 texels, drawn plain, then the same lookup projective with
    // q = 2, then a TEXKILL that removes the pixels whose coordinate is negative.
    let mut bytes = Vec::new();
    for row in texture_bytes().chunks(32) {
        bytes.extend_from_slice(&row[..16]);
        bytes.extend_from_slice(&[9; 8]);
    }
    b.poke(TEX_AT, &bytes);
    textured_draw(b, TexDraw::new(false, 0, (0, 9)), (4, 4), Some(6));
    let mut d = TexDraw::new(false, 0, (10, 19));
    d.inst = 3;
    d.q = 2.0;
    textured_draw(b, d, (4, 4), Some(6));
    let mut d = TexDraw::new(false, 0, (20, 31));
    d.inst = 2;
    textured_draw(b, d, (4, 4), Some(6));
}

/// One screen-covering quad: the rows and columns it is scissored to, its depth in
/// window coordinates (0 near, 1 far), whether it winds clockwise, its colour and the
/// register writes applied last.
pub struct Quad<'a> {
    pub rows: (u32, u32),
    pub cols: (u32, u32),
    pub z: f32,
    pub clockwise: bool,
    pub rgba: [f32; 4],
    pub extra: &'a [(u32, Vec<u32>)],
}

impl<'a> Quad<'a> {
    pub fn new(rows: (u32, u32), rgba: [f32; 4], extra: &'a [(u32, Vec<u32>)]) -> Quad<'a> {
        Quad {
            rows,
            cols: (0, W - 1),
            z: 0.5,
            clockwise: false,
            rgba,
            extra,
        }
    }

    pub fn draw(&self, b: &mut Bench) {
        let mut sc = Scene::new();
        sc.vs = vs_transform();
        sc.vs_consts = identity();
        sc.extra = self.extra.to_vec();
        let mut quad = [
            (-1.0, -1.0),
            (1.0, -1.0),
            (1.0, 1.0),
            (-1.0, -1.0),
            (1.0, 1.0),
            (-1.0, 1.0),
        ];
        if self.clockwise {
            quad.reverse();
        }
        let z = self.z * 2.0 - 1.0;
        let pos: Vec<f32> = quad.iter().flat_map(|&(x, y)| [x, y, z]).collect();
        let col: Vec<f32> = quad.iter().flat_map(|_| self.rgba).collect();
        b.ram.put(VERTS, &floats(&pos));
        b.ram.put(COL_AT, &floats(&col));
        let mut p = Pm4::default();
        p.0.extend(scissor(self.cols.0, self.rows.0, self.cols.1, self.rows.1));
        p.0.extend(sc.program().0);
        p.0.extend(load_two_arrays(VERTS, COL_AT));
        p.0.extend(draw_list(4, 6));
        b.submit_ib(&p.0);
    }
}

/// The screen-covering quad in one colour over the rows given, with register writes applied last.
pub fn solid_quad(b: &mut Bench, rows: (u32, u32), rgba: [f32; 4], extra: &[(u32, Vec<u32>)]) {
    Quad::new(rows, rgba, extra).draw(b);
}

/// `RB3D_BLENDCNTL` with a colour function: combine, source and destination factor codes.
pub fn blendcntl(comb: u32, src: u32, dst: u32) -> u32 {
    1 | 1 << 2 | comb << 12 | src << 16 | dst << 24
}

pub const BLEND_SOURCE: [f32; 4] = [0.9, 0.3, 0.6, 0.5];
pub const BLEND_CONSTANT: u32 = 0xff80_4020;

/// The register writes of blend band `i`; see `blended`.
pub fn blend_band(i: usize) -> Vec<(u32, Vec<u32>)> {
    let c = |comb, s, d| {
        vec![
            (0x4e04, vec![blendcntl(comb, s, d)]),
            (0x4e10, vec![BLEND_CONSTANT]),
        ]
    };
    match i {
        0 => c(0, 5, 6),
        1 => c(0, 2, 2),
        2 => c(0, 9, 1),
        3 => c(2, 2, 2),
        4 => c(6, 2, 2),
        5 => c(4, 2, 2),
        6 => c(0, 43, 44),
        _ => vec![
            (0x4e04, vec![blendcntl(0, 5, 6) | 2]),
            (0x4e08, vec![blendcntl(0, 2, 1) & !1]),
        ],
    }
}

fn blended(b: &mut Bench) {
    solid_quad(b, (0, 31), FLAT, &[]);
    for i in 0..8 {
        let y = 4 * i as u32;
        solid_quad(b, (y, y + 3), BLEND_SOURCE, &blend_band(i));
    }
}

/// The three alphas the alpha test scene draws against a reference of `ALPHA_REF`: below, at and above.
pub const ALPHA_CELLS: [f32; 3] = [64.0 / 255.0, 128.0 / 255.0, 191.0 / 255.0];
pub const ALPHA_REF: u32 = 128;

fn alpha_tested(b: &mut Bench) {
    // One band a compare function (0 to 7), three columns an alpha each: below, at and above the reference.
    for func in 0..8u32 {
        for (j, a) in ALPHA_CELLS.into_iter().enumerate() {
            let y = 4 * func;
            let extra = [(0x4bd4, vec![1 << 11 | func << 8 | ALPHA_REF])];
            let mut q = Quad::new((y, y + 3), [1.0, 0.0, 1.0, a], &extra);
            q.cols = (
                21 * j as u32,
                if j == 2 { W - 1 } else { 21 * j as u32 + 20 },
            );
            q.draw(b);
        }
    }
}

/// Depth buffer state: 24-bit depth with 8-bit stencil at `DEPTH_AT`, `cntl` as `ZB_CNTL`.
pub fn zbuffer(cntl: u32, zsten: u32, refmask: u32) -> Vec<(u32, Vec<u32>)> {
    vec![
        (0x4f00, vec![cntl]),
        (0x4f04, vec![zsten]),
        (0x4f08, vec![refmask]),
        (0x4f10, vec![2]),
        (0x4f20, vec![DEPTH_AT]),
        (0x4f24, vec![(W / 4) << 2]),
    ]
}

/// `ZB_ZSTENCILCNTL`: z function, then front stencil function and the three operations.
pub fn zsten(zfunc: u32, func: u32, fail: u32, zpass: u32, zfail: u32) -> u32 {
    zfunc | func << 3 | fail << 6 | zpass << 9 | zfail << 12
}

/// `ZB_STENCILREFMASK`.
pub fn refmask(reference: u32, mask: u32, write: u32) -> u32 {
    reference | mask << 8 | write << 16
}

fn stenciled(b: &mut Bench) {
    for i in 0..W * H {
        b.poke(DEPTH_AT + 4 * i, &0xffff_ff00u32.to_le_bytes());
    }
    let off = |mut v: Vec<(u32, Vec<u32>)>| {
        v.push((0x4e0c, vec![0]));
        v
    };
    // Rows 0 to 7: a stencil-only draw of 1 over columns 0..39, another that increments over 20..63,
    // then two colour draws that test for 2 (green) and for 1 (red).
    let mut q = Quad::new((0, 7), [1.0; 4], &[]);
    let s = zbuffer(1, zsten(7, 7, 0, 2, 0), refmask(1, 255, 255));
    let s = off(s);
    q.cols = (0, 39);
    q.extra = &s;
    q.draw(b);
    let s = off(zbuffer(1, zsten(7, 7, 0, 3, 0), refmask(1, 255, 255)));
    q.cols = (20, 63);
    q.extra = &s;
    q.draw(b);
    let s = zbuffer(1, zsten(7, 3, 0, 0, 0), refmask(2, 255, 0));
    Quad::new((0, 7), GREEN, &s).draw(b);
    let s = zbuffer(1, zsten(7, 3, 0, 0, 0), refmask(1, 255, 0));
    Quad::new((0, 7), RED, &s).draw(b);
    // Rows 8 to 15: a near quad writes depth; a farther one fails the depth test, and the
    // depth-fail operation puts 9 in the stencil there without touching colour or depth.
    let s = zbuffer(3 | 4, zsten(1, 7, 0, 0, 0), refmask(0, 255, 0));
    let mut n = Quad::new((8, 15), BLUE, &s);
    n.z = 0.3;
    n.cols = (0, 31);
    n.draw(b);
    let s = zbuffer(3 | 4, zsten(1, 7, 0, 0, 2), refmask(9, 255, 255));
    let mut f = Quad::new((8, 15), RED, &s);
    f.z = 0.6;
    f.draw(b);
    // Rows 16 to 23: two-sided stencil. Front faces replace with 7; back faces (clockwise) invert.
    let both = |cntl: u32| {
        zbuffer(
            cntl,
            zsten(7, 7, 0, 2, 0) | 7 << 15 | 5 << 21,
            refmask(7, 255, 255),
        )
    };
    let s = both(1 | 1 << 4);
    let mut l = Quad::new((16, 23), BLUE, &s);
    l.cols = (0, 31);
    l.draw(b);
    let mut r = Quad::new((16, 23), BLUE, &s);
    r.cols = (32, 63);
    r.clockwise = true;
    r.draw(b);
}

/// A triangle through the bench's matrix pipeline, whose w is z + 2 (so a vertex at z = -3 is behind
/// the eye), scissored to `rows`.
pub fn clip_triangle(
    b: &mut Bench,
    rows: (u32, u32),
    pos: [[f32; 3]; 3],
    extra: &[(u32, Vec<u32>)],
) {
    let mut sc = Scene::new();
    sc.vs = vs_transform();
    let mut m = identity();
    m[3] = [0, 0, f(1.0), f(2.0)];
    sc.vs_consts = m;
    sc.extra = extra.to_vec();
    let flat: Vec<f32> = pos.iter().flatten().copied().collect();
    b.ram.put(VERTS, &floats(&flat));
    b.ram.put(COL_AT, &floats(&[RED, GREEN, BLUE].concat()));
    let mut p = Pm4::default();
    p.0.extend(scissor(0, rows.0, W - 1, rows.1));
    p.0.extend(sc.program().0);
    p.0.extend(load_two_arrays(VERTS, COL_AT));
    p.0.extend(draw_list(4, 3));
    b.submit_ib(&p.0);
}

pub const BEHIND_EYE: [[f32; 3]; 3] = [[-0.8, -0.8, -3.0], [0.8, -0.8, 1.0], [0.0, 0.8, 0.0]];
pub const HUGE: [[f32; 3]; 3] = [[-30.0, -30.0, 0.0], [30.0, -30.0, 0.0], [0.0, 30.0, 0.0]];

fn clipped(b: &mut Bench) {
    clip_triangle(b, (0, 15), BEHIND_EYE, &[]);
    clip_triangle(b, (16, 31), HUGE, &[]);
}

/// The `SC_CLIP_n_A` and `_B` words for an inclusive pixel box (the bias is added).
pub fn clip_rect(x0: u32, y0: u32, x1: u32, y1: u32) -> [u32; 2] {
    [
        (x0 + BIAS) | (y0 + BIAS) << 13,
        (x1 + BIAS) | (y1 + BIAS) << 13,
    ]
}

pub const RECT0: (u32, u32, u32, u32) = (10, 4, 30, 20);
pub const RECT1: (u32, u32, u32, u32) = (20, 12, 50, 28);

fn clip_rects(b: &mut Bench) {
    let rects = |rule: u32| {
        let a = clip_rect(RECT0.0, RECT0.1, RECT0.2, RECT0.3);
        let c = clip_rect(RECT1.0, RECT1.1, RECT1.2, RECT1.3);
        vec![(0x43b0, vec![a[0], a[1], c[0], c[1]]), (0x43d0, vec![rule])]
    };
    // Visible inside either rectangle (the IRIX rule), then, over it, only where exactly one holds the pixel.
    solid_quad(b, (0, 31), RED, &rects(0xfffe));
    solid_quad(b, (0, 31), GREEN, &rects(0x6));
}

fn scissor_registers(b: &mut Bench) {
    // The scissor registers limit the draw; a SET_SCISSORS packet, which programs the 2D clip,
    // does not.
    let s = clip_rect(8, 6, 40, 25);
    b.submit(&[t3(op::SET_SCISSORS, 2), 0x0005_0005, 0x0006_0006]);
    solid_quad(b, (0, 31), BLUE, &[(0x43e0, vec![s[0], s[1]])]);
}

/// A packed-byte colour array next to a float position array, and a D3D-order variant.
fn byte_colors(b: &mut Bench) {
    let mut sc = Scene::new();
    sc.stream = vec![(2, 0, true, false), (4, 1, true, true)];
    b.ram.put(VERTS, &floats(&LOWER_LEFT));
    b.ram.put(COL_AT, &[0xff00_00ff, 0xff00_ff00, 0xffff_0000]);
    let mut p = sc.program();
    p.0.extend([
        t3(op::LOAD_VBPNTR, 4),
        2,
        3 | 3 << 8 | 1 << 16 | 1 << 24,
        VERTS,
        COL_AT,
    ]);
    p.0.extend(draw_list(4, 3));
    b.submit_ib(&p.0);
}

fn stream(b: &mut Bench) {
    // The ring wraps (the stream is longer than 256 dwords), with filler, a two-register packet, a
    // scratch fence, an idle wait, and a software interrupt acknowledged by the host.
    let sc = Scene::new();
    b.ram.put(VERTS, &floats(&LOWER_LEFT));
    b.ram.put(COL_AT, &floats(&colors(&[FLAT; 3])));
    for round in 0..4u32 {
        let mut p = sc.program();
        p.0.push(0x8000_0000);
        p.0.push(1 << 30 | (0x15e8 >> 2) << 11 | 0x15e4 >> 2);
        p.0.extend([0x1111_0000 + round, 0x2222_0000 + round]);
        p.0.extend(load_two_arrays(VERTS, COL_AT));
        p.0.extend(draw_list(4, 3));
        p.t3(op::WAIT_FOR_IDLE, &[0]);
        p.reg(0x15e0, &[0xf00d_0000 + round]);
        b.submit(&p.0);
    }
    b.wr(0x40, 1 << 25);
    b.wr(0x44, 1 << 26);
    b.settle();
}

/// A pattern in board memory scanned out at each pixel width.
fn scan_formats(b: &mut Bench) {
    let bytes: Vec<u8> = (0..2048u32).map(|i| (i * 37 + 11) as u8).collect();
    b.poke(0x1000, &bytes);
    b.wr(0xb0, 0);
    for i in 0..256u32 {
        b.wr(0xb4, (i * 3) << 16 | (255 - i) << 8 | i);
    }
}

pub type SceneFn = fn(Box<dyn Backend>) -> Outcome;

fn build(be: Box<dyn Backend>, f: Scn) -> Outcome {
    let mut b = Bench::new(be);
    f(&mut b);
    finish(b)
}

macro_rules! scenes {
    ($($n:ident),*) => {
        pub const SCENES: &[(&str, SceneFn)] = &[$((stringify!($n), |be| build(be, $n))),*];
    };
}

scenes!(
    flat,
    gouraud,
    depth,
    state_between_draws,
    soft_reset,
    textured,
    mipmaps,
    blended,
    alpha_tested,
    stenciled,
    clip_rects,
    scissor_registers,
    clipped,
    texture_formats,
    texture_pitch_kill_projection,
    cull_scissor,
    quad_forms,
    native_quads,
    points,
    lines,
    point_sprites,
    indexed_immediate,
    perspective,
    programs,
    byte_colors,
    stream
);

/// The scan-out formats, one outcome per pixel width (8, 15, 16, 24, 32 bits).
pub fn scan_outcomes(be: &mut dyn FnMut() -> Box<dyn Backend>) -> Vec<Outcome> {
    [2u32, 3, 4, 5, 6]
        .iter()
        .map(|&pix| {
            let mut b = Bench::new(be());
            scan_formats(&mut b);
            set_display(&mut b, pix, 32, 8, 40, 0x1000);
            finish(b)
        })
        .collect()
}

pub fn run(name: &str, be: Box<dyn Backend>) -> Outcome {
    let (_, f) = SCENES
        .iter()
        .find(|(n, _)| *n == name)
        .unwrap_or_else(|| panic!("no scene {name}"));
    f(be)
}

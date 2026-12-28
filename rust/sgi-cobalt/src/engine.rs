// SPDX-License-Identifier: BSD-3-Clause
//! The window registers, the packet queue and the packet decoder.

use std::collections::{HashSet, VecDeque};
use std::sync::atomic::{fence, AtomicU64, Ordering};
use std::sync::Arc;

use crate::draw;
use crate::draw3d::{self, Attr, WIN};
use crate::light;
use crate::mem::{LogKind, Memory};
use crate::prof;
use crate::regs::*;
use crate::rendering_engine::{depth_test, link_word, prim_mode};
use crate::stale::{Probe, Stale};
use crate::surface::{self, unit_offset, Desc, Surface, TileTable};
use crate::texcache::{TexCache, Watch};
use crate::tiles::{execute, Kind, Pushed, TileRender};

/// Words of the status the guest reads while the engine runs, in this order.
pub(crate) const S_EXEC: usize = 0;
pub(crate) const S_SCISSOR: usize = 1;
pub(crate) const S_CHAIN: usize = 3;
pub(crate) const S_TEX: usize = 5;
pub(crate) const S_PARKED: usize = 7;
pub(crate) const S_WORDS: usize = 8;

/// The registers a guest reads back after a stop, as `s` holds them.
pub(crate) fn status_of(s: &State) -> [u32; S_WORDS] {
    [
        s.exec_pos << EXEC_POS_SHIFT,
        s.scissor[0],
        s.scissor[1],
        s.chain_next,
        s.chain_this,
        s.tex_id,
        s.dump,
        s.parked,
    ]
}

/// A completion the walk reached. It happens once the pool has retired the jobs it waits for.
struct Marker {
    /// The jobs it waits for: those before slot `at`.
    at: u64,
    /// Batches the GPU back end must have submitted: the lazy write-back's completion.
    sub: u64,
    /// The pool offset of its node, for a ring that comes round to the node.
    base: Option<u64>,
    /// The guest address of the node's link word, and whether the node is a sync node.
    release: Option<(u64, bool)>,
    /// A context dump: where it goes and its bytes, as the registers stood when it was asked.
    dump: Option<(u64, Vec<u8>)>,
    /// The cause bits it sets.
    cause: u32,
    /// The registers as the walk left them, published with it.
    status: [u32; S_WORDS],
    /// When the guest stored its node's owner bit and when the walk copied it, for the profile.
    stamp: (u64, u64),
    /// When the walk finished queueing it, for the profile.
    walked: u64,
    /// The occlusion latch as the walk left it: with no tile pool the CPU updates it in walk order.
    latch: Option<bool>,
}

/// Nodes one start or doorbell may walk before the engine gives up on a
/// ring that never reaches an unowned node.
const MAX_NODES: u32 = 1 << 16;

/// The pool's descriptor and table, a copy the engine keeps current so the CPU can reach the
/// pool while a walk holds the engine. Each entry is one atomic word: the CPU reads it, writes
/// halves of it and the processor publishes whole ones, all without a lock.
pub struct PoolMap {
    desc: [AtomicU64; DESC_ENTRIES],
    tlb: Box<[AtomicU64; TLB_ENTRIES]>,
    /// Counts changes of the descriptor or table, for a shell that mirrors them.
    gen: AtomicU64,
    /// Page frames the GPU or the tile pool holds newer pixels of than guest RAM.
    stale: Arc<Stale>,
}

impl PoolMap {
    /// A CPU access through window `id`: false where its buffer does not back it.
    pub fn access<M: Memory>(
        &self,
        id: usize,
        mem: &mut M,
        offset: u64,
        buf: &mut [u8],
        write: bool,
    ) -> bool {
        self.desc.get(id).is_some_and(|d| {
            window_access(
                d.load(Ordering::Relaxed),
                &*self.tlb,
                mem,
                id,
                offset,
                buf,
                write,
            )
        })
    }

    pub fn stale(&self) -> Arc<Stale> {
        Arc::clone(&self.stale)
    }

    /// Whether the CPU's write of `val` to table word `off` points a pool tile at pages the GPU
    /// has not written back, which the tile allocator recycling a render target would do.
    pub fn stale_tile(&self, off: u64, val: u32) -> bool {
        if self.stale.is_empty() || off & 4 != 0 || off < TLB_BASE {
            return false;
        }
        let slot = ((off - TLB_BASE) / ENTRY_STRIDE) as usize;
        let Some(d) = Desc::decode(self.desc[0].load(Ordering::Relaxed) as u32) else {
            return false;
        };
        let (first, bytes) = d.tile();
        // The window shows only POOL_WINDOW bytes of tiles from `first`; the other windows are
        // checked when accessed.
        let tiles = (POOL_WINDOW / u64::from(bytes).max(1)).min(4096) as usize;
        slot >= first as usize
            && slot < (first as usize + tiles).min(TLB_ENTRIES)
            && self
                .stale
                .any(u64::from(val & 0xff_ffff) << 12, u64::from(bytes))
    }

    /// Whether a write to descriptor 0 changes which slots are pool tiles while the GPU holds
    /// pixels RAM lacks.
    pub fn stale_descriptor(&self, off: u64) -> bool {
        !self.stale.is_empty() && (DESC_BASE..DESC_BASE + ENTRY_STRIDE).contains(&off)
    }

    /// Whether a CPU access through window `id` would touch a page the GPU has not written back.
    pub fn stale_hit(&self, id: usize, offset: u64, len: usize) -> bool {
        if self.stale.is_empty() {
            return false;
        }
        let mut probe = Probe {
            stale: &self.stale,
            hit: false,
        };
        let mut small = [0u8; 8];
        let mut big;
        let buf = if len <= small.len() {
            &mut small[..len]
        } else {
            big = vec![0; len];
            &mut big[..]
        };
        self.access(id, &mut probe, offset, buf, false);
        probe.hit
    }

    #[cfg(test)]
    pub(crate) fn tlb_word(&self, i: usize) -> u64 {
        self.tlb[i].load(Ordering::Relaxed)
    }

    /// Changes so far to the descriptor or table; read before the entries it counts.
    pub fn gen(&self) -> u64 {
        self.gen.load(Ordering::Acquire)
    }

    /// The CPU wrote table or descriptor word `off`: the map has it before the processor does,
    /// so the CPU's next window access goes through it.
    pub fn cpu_wrote(&self, off: u64, v: u32) {
        let entry = |base: u64, n: usize| {
            (base..base + n as u64 * ENTRY_STRIDE)
                .contains(&off)
                .then(|| ((off - base) / ENTRY_STRIDE) as usize)
        };
        let word = if let Some(i) = entry(TLB_BASE, TLB_ENTRIES) {
            &self.tlb[i]
        } else if let Some(i) = entry(DESC_BASE, DESC_ENTRIES) {
            &self.desc[i]
        } else {
            return;
        };
        let mut e = word.load(Ordering::Relaxed);
        loop {
            let mut n = e;
            set_half(&mut n, off, v);
            match word.compare_exchange_weak(e, n, Ordering::Relaxed, Ordering::Relaxed) {
                Ok(_) => break,
                Err(now) => e = now,
            }
        }
        self.gen.fetch_add(1, Ordering::Release);
    }

    /// Where byte `offset` of the pool is: its guest address and the bytes left in its tile.
    pub fn locate(&self, offset: u64) -> Option<(u64, u64)> {
        let d = Desc::decode(self.desc[0].load(Ordering::Relaxed) as u32)?;
        Surface::new(d, &*self.tlb, false).locate_offset(offset)
    }

    /// The pool's tile size and each tile's guest address over `out.len()` tiles of the window
    /// (0 where the table has no entry), or None for a bad descriptor.
    pub fn tiles(&self, out: &mut [u64]) -> Option<u32> {
        let d = Desc::decode(self.desc[0].load(Ordering::Relaxed) as u32)?;
        let (first, bytes) = d.tile();
        for (i, o) in out.iter_mut().enumerate() {
            *o = match self
                .tlb
                .get(first as usize + i)
                .map(|e| e.load(Ordering::Relaxed))
            {
                Some(e) if e & 0xff_ffff != 0 => (e & 0xff_ffff) << 12,
                _ => 0,
            };
        }
        Some(bytes)
    }
}

/// What `publish_map` copies.
enum Changed {
    Tlb(usize),
    Desc(usize),
    All,
}

/// Everything the engine keeps; a snapshot is exactly this.
#[derive(Clone, PartialEq, Eq)]
pub struct State {
    /// Shared with the snapshots the tile pool draws from, and copied on a write.
    pub tlb: Arc<[u64; TLB_ENTRIES]>,
    pub desc: [u64; DESC_ENTRIES],
    /// Registers of the window at 0x18000 that nothing else models.
    pub file: Arc<[u32; 1024]>,
    pub exec_pos: u32,
    pub exec_low: u32,
    pub cause: u32,
    pub enable: u32,
    pub scissor: [u32; 2],
    pub chain_next: u32,
    pub chain_this: u32,
    pub tex_id: u32,
    pub dump: u32,
    pub xform: u32,
    pub prim: u32,
    pub colour: u32,
    pub background: u32,
    pub mode: u32,
    pub colour_fmt: u32,
    /// The geometry run beside the draw flags: the model-view-projection and
    /// normal matrices and the viewport, as float bits.
    pub mvp: [u32; 16],
    pub nmat: [u32; 9],
    pub viewport: [u32; 6],
    /// The current colour (red, green, blue, alpha floats) and whether it,
    /// not the colour register, was written last.
    pub cur_colour: [u32; 4],
    pub colour_float: u32,
    /// The lighting run before the current colour: mode word, scene ambient,
    /// the eight material blocks, as `light` indexes them.
    pub lt: [u32; 32],
    /// Each light's six vector words, nine colour words and scalar.
    pub lamp: [[u32; 16]; 4],
    /// The current normal, secondary colour and fog value, which a vertex
    /// packet without its own takes.
    pub cur_normal: [u32; 3],
    pub cur_second: u32,
    pub cur_fog: u32,
    pub fog_colour: u32,
    pub blend: [u32; 2],
    pub cmask: u32,
    pub stencil: [u32; 2],
    pub depth_fmt: u32,
    pub depth_test: u32,
    /// The polygon offset packet: the factor, and the units times the depth step, as float bits.
    pub poly_offset: [u32; 2],
    pub tex_param: [u32; 4],
    pub tex_env: [u32; 2],
    pub key: [u32; 2],
    pub logic: u32,
    pub bias: [u32; 2],
    /// The colour matrix packet: four rows of coefficients and bias, then the clamp bounds.
    pub cmat: [u32; 22],
    /// The current texture coordinate (s, t, r, q), which a vertex without its own takes.
    pub cur_tex: [u32; 4],
    pub poly_stipple: [u32; 2],
    pub line_pattern: u32,
    pub line_repeat: u32,
    pub origin: u32,
    /// The window parameters: the valid mask, then five (min, max) corner pairs.
    pub clip: [u32; 11],
    /// The vertices of the primitive being assembled, x y s t as float bits.
    pub verts: [[u32; 4]; 4],
    pub nverts: u32,
    /// The last vertex of a line strip, kept across packets.
    pub last: [u32; 4],
    pub have_last: bool,
    /// How the primitive being assembled is drawn: 0 not decided, 1 by the
    /// 2D operations, 2 by the 3D path.
    pub route: u32,
    /// The 3D vertices as `draw3d::win` lays them out, how many are held, and
    /// the triangles a strip has made.
    pub v3: [[u32; WIN]; 3],
    pub n3: u32,
    pub k3: u32,
    /// 1 while the engine waits at a node that is not yet owned.
    pub parked: u32,
    /// The occlusion latch: 1 once a fragment has passed the tests while the depth word's
    /// enable bit was on, until a depth word with the init bit clears it.
    pub occlusion: u32,
}

/// Words a snapshot takes.
pub const STATE_WORDS: usize =
    TLB_ENTRIES * 2 + DESC_ENTRIES * 2 + 1024 + 65 + 56 + 107 + 9 + 22 + 4 + 9 + 1 + 2 + 1;

impl State {
    pub(crate) fn new() -> State {
        State {
            tlb: Arc::new([0; TLB_ENTRIES]),
            desc: [0; DESC_ENTRIES],
            file: Arc::new([0; 1024]),
            exec_pos: POS_NONE,
            exec_low: 0,
            cause: 0,
            enable: 0,
            // Everything, the value the kernel driver starts a window with.
            scissor: [0xf000_f000, 0x0fff_0fff],
            chain_next: 0,
            chain_this: 0,
            tex_id: 0,
            dump: 0,
            xform: 0,
            prim: 0,
            colour: 0,
            background: 0,
            mode: 0,
            colour_fmt: 0,
            mvp: [0; 16],
            nmat: [0; 9],
            viewport: [0; 6],
            cur_colour: [0; 4],
            colour_float: 0,
            lt: [0; 32],
            lamp: [[0; 16]; 4],
            cur_normal: [0; 3],
            cur_second: 0,
            cur_fog: 0,
            fog_colour: 0,
            blend: [0; 2],
            cmask: 0,
            stencil: [0; 2],
            depth_fmt: 0,
            depth_test: 0,
            poly_offset: [0; 2],
            tex_param: [0; 4],
            tex_env: [0; 2],
            key: [0; 2],
            logic: 0,
            bias: [0; 2],
            cmat: [0; 22],
            cur_tex: [0; 4],
            poly_stipple: [0; 2],
            line_pattern: 0,
            line_repeat: 0,
            origin: 0,
            clip: [0; 11],
            verts: [[0; 4]; 4],
            nverts: 0,
            last: [0; 4],
            have_last: false,
            route: 0,
            v3: [[0; WIN]; 3],
            n3: 0,
            k3: 0,
            parked: 0,
            occlusion: 0,
        }
    }

    /// Whether a triangle draws the same under `self` and `o`: every register but the walk's
    /// position and what vertex assembly keeps, which drawing does not read.
    pub(crate) fn draws_alike(&self, o: &State) -> bool {
        let State {
            tlb,
            desc,
            file: _,
            exec_pos: _,
            exec_low: _,
            cause: _,
            enable: _,
            scissor,
            chain_next: _,
            chain_this: _,
            tex_id,
            dump: _,
            xform,
            prim,
            colour,
            background,
            mode,
            colour_fmt,
            mvp,
            nmat: _,
            viewport,
            cur_colour: _,
            colour_float: _,
            lt: _,
            lamp: _,
            cur_normal: _,
            cur_second: _,
            cur_fog: _,
            fog_colour,
            blend,
            cmask,
            stencil,
            depth_fmt,
            depth_test,
            poly_offset,
            tex_param,
            tex_env,
            key,
            logic,
            bias,
            cmat,
            cur_tex: _,
            poly_stipple,
            line_pattern,
            line_repeat,
            origin,
            clip,
            verts: _,
            nverts: _,
            last: _,
            have_last: _,
            route: _,
            v3: _,
            n3: _,
            k3: _,
            parked: _,
            occlusion: _,
        } = self;
        (Arc::ptr_eq(tlb, &o.tlb) || tlb == &o.tlb)
            && (
                *desc,
                *scissor,
                *tex_id,
                *xform,
                *prim,
                *colour,
                *background,
                *mode,
                *colour_fmt,
            ) == (
                o.desc,
                o.scissor,
                o.tex_id,
                o.xform,
                o.prim,
                o.colour,
                o.background,
                o.mode,
                o.colour_fmt,
            )
            && (
                *mvp,
                *viewport,
                *fog_colour,
                *blend,
                *cmask,
                *stencil,
                *depth_fmt,
                *depth_test,
            ) == (
                o.mvp,
                o.viewport,
                o.fog_colour,
                o.blend,
                o.cmask,
                o.stencil,
                o.depth_fmt,
                o.depth_test,
            )
            && (
                *poly_offset,
                *tex_param,
                *tex_env,
                *key,
                *logic,
                *bias,
                *cmat,
                *poly_stipple,
            ) == (
                o.poly_offset,
                o.tex_param,
                o.tex_env,
                o.key,
                o.logic,
                o.bias,
                o.cmat,
                o.poly_stipple,
            )
            && (*line_pattern, *line_repeat, *origin, *clip)
                == (o.line_pattern, o.line_repeat, o.origin, o.clip)
    }

    /// Whether the depth word has the occlusion count on.
    pub(crate) fn counting(&self) -> bool {
        depth_test::en_occlusion_test::get(self.depth_test) != 0
    }

    /// A primitive drew; the latch sets if a fragment passed while counting.
    fn note_passed(&mut self, hit: bool) {
        self.occlusion |= u32::from(hit && self.counting());
    }

    fn scalars(&mut self) -> Vec<&mut u32> {
        let mut v: Vec<&mut u32> = vec![
            &mut self.exec_pos,
            &mut self.exec_low,
            &mut self.cause,
            &mut self.enable,
            &mut self.chain_next,
            &mut self.chain_this,
            &mut self.tex_id,
            &mut self.dump,
            &mut self.xform,
            &mut self.prim,
            &mut self.colour,
            &mut self.background,
            &mut self.mode,
            &mut self.colour_fmt,
            &mut self.logic,
            &mut self.line_pattern,
            &mut self.line_repeat,
            &mut self.origin,
            &mut self.nverts,
            &mut self.colour_float,
            &mut self.depth_fmt,
            &mut self.depth_test,
            &mut self.route,
            &mut self.n3,
            &mut self.k3,
            &mut self.cur_second,
            &mut self.cur_fog,
            &mut self.fog_colour,
            &mut self.cmask,
            &mut self.parked,
            &mut self.occlusion,
        ];
        v.extend(self.mvp.iter_mut());
        v.extend(self.nmat.iter_mut());
        v.extend(self.viewport.iter_mut());
        v.extend(self.cur_colour.iter_mut());
        v.extend(self.lt.iter_mut());
        v.extend(self.lamp.iter_mut().flatten());
        v.extend(self.cur_normal.iter_mut());
        v.extend(self.blend.iter_mut());
        v.extend(self.stencil.iter_mut());
        v.extend(self.v3.iter_mut().flatten());
        v.extend(self.clip.iter_mut());
        v.extend(self.scissor.iter_mut());
        v.extend(self.tex_param.iter_mut());
        v.extend(self.tex_env.iter_mut());
        v.extend(self.key.iter_mut());
        v.extend(self.bias.iter_mut());
        v.extend(self.cmat.iter_mut());
        v.extend(self.cur_tex.iter_mut());
        v.extend(self.poly_offset.iter_mut());
        v.extend(self.poly_stipple.iter_mut());
        v
    }
}

/// Consecutive accesses to one 4 KB page of one window, in one direction.
#[derive(PartialEq, Eq)]
struct ApertureRun {
    id: usize,
    page: u64,
    write: bool,
    count: u32,
    bytes: u64,
    /// The first writes, as ` offset:value` with the offset in the page.
    values: String,
    kept: u32,
}

impl ApertureRun {
    /// Keep a write's offset and value while fewer than `cap` are kept.
    fn note(&mut self, offset: u64, data: &[u8], cap: u32) {
        if !self.write || self.kept >= cap {
            return;
        }
        self.kept += 1;
        self.values.push_str(&format!(" {:x}:", offset & 0xfff));
        for b in data.iter().rev() {
            self.values.push_str(&format!("{b:02x}"));
        }
    }
}

pub struct Engine {
    pub st: State,
    unimp_seen: HashSet<u32>,
    /// The next position of the node being run, to check chain packets against.
    link_next: u32,
    /// The aperture accesses since the last trace line, as one run.
    aperture_run: Option<ApertureRun>,
    /// How many writes of each run to show the value of; 0 shows none.
    pub aperture_values: u32,
    /// The GPU back end for 3D triangles, when one is on.
    #[cfg(feature = "gpu")]
    pub gpu: Option<Box<crate::gpu::Gpu3d>>,
    /// Nodes run but not yet handed back, while a batch holds their pixels.
    #[cfg(feature = "gpu")]
    held: Vec<(u64, Option<bool>)>,
    /// A held node's batch holds pixel transfers, which the guest may read once it has the node back.
    #[cfg(feature = "gpu")]
    held_xfer: bool,
    /// The copy of the pool's translation `share_map` handed out.
    map: Option<Arc<PoolMap>>,
    /// Decoded texture levels, lent to the call that is running.
    pub(crate) texcache: TexCache,
    /// Counts changes of the tables and descriptors, for a pipeline that publishes them.
    tables_gen: u64,
    /// The pool that draws triangles tile by tile, when one is on.
    tiles: Option<TileRender>,
    /// A test holds the queued jobs back from the settle that ends a call.
    #[cfg(test)]
    pub(crate) hold_settle: bool,
    /// A command processor runs the engine: completions wait in `markers` for the pool.
    pipelined: bool,
    markers: VecDeque<Marker>,
    /// Writes taken of the shared map's lock.
    /// The status as of the last completion, which is what a guest reads.
    shown: [u32; S_WORDS],
    /// The pool's tail when `retire` last looked.
    seen_tail: u64,
    /// Cause bits raised since the pipeline last published, whatever a queued clear did to them.
    raised: u32,
    /// The profile's stamps of the marker node being walked.
    stamp: (u64, u64),
}

impl Default for Engine {
    fn default() -> Engine {
        Engine::new()
    }
}

fn le32(b: &[u8]) -> u32 {
    u32::from_le_bytes([b[0], b[1], b[2], b[3]])
}

impl Engine {
    pub fn new() -> Engine {
        let st = State::new();
        Engine {
            shown: status_of(&st),
            pipelined: false,
            markers: VecDeque::new(),
            seen_tail: 0,
            raised: 0,
            stamp: (0, 0),
            st,
            unimp_seen: HashSet::new(),
            link_next: 0,
            aperture_run: None,
            aperture_values: 0,
            #[cfg(feature = "gpu")]
            gpu: None,
            #[cfg(feature = "gpu")]
            held: Vec::new(),
            #[cfg(feature = "gpu")]
            held_xfer: false,
            map: None,
            texcache: TexCache::default(),
            tables_gen: 0,
            tiles: None,
            #[cfg(test)]
            hold_settle: false,
        }
    }

    /// Changes of the tables and descriptors so far.
    pub fn table_gen(&self) -> u64 {
        self.tables_gen
    }

    /// Whether a store to the owner bit of the node at pool offset `off` wakes a waiting engine.
    pub fn doorbell_hits(&self, off: u64) -> bool {
        self.st.parked != 0 && self.st.exec_pos == (off / UNIT) as u32
    }

    /// A copy of the pool's translation, kept current from here on.
    pub fn share_map(&mut self) -> Arc<PoolMap> {
        let map = Arc::new(PoolMap {
            desc: self.st.desc.map(AtomicU64::new),
            tlb: Box::new(std::array::from_fn(|i| AtomicU64::new(self.st.tlb[i]))),
            gen: AtomicU64::new(1),
            stale: Arc::new(Stale::new()),
        });
        #[cfg(feature = "gpu")]
        if let Some(g) = self.gpu.as_mut() {
            g.share_stale(map.stale());
        }
        if let Some(t) = self.tiles.as_mut() {
            t.share_stale(map.stale());
        }
        self.map = Some(map.clone());
        map
    }

    /// Copy the table entry or descriptor that changed (or all) to the shared map. Only the one
    /// entry: the CPU's own write of another may already be in the map.
    fn publish_map(&mut self, c: Changed) {
        self.tables_gen += 1;
        if let Some(t) = self.tiles.as_mut() {
            t.tables_changed(self.tables_gen);
        }
        let Some(m) = &self.map else { return };
        match c {
            Changed::Tlb(i) => m.tlb[i].store(self.st.tlb[i], Ordering::Relaxed),
            Changed::Desc(i) => m.desc[i].store(self.st.desc[i], Ordering::Relaxed),
            Changed::All => {
                for (w, v) in m.desc.iter().zip(&self.st.desc) {
                    w.store(*v, Ordering::Relaxed);
                }
                for (w, v) in m.tlb.iter().zip(self.st.tlb.iter()) {
                    w.store(*v, Ordering::Relaxed);
                }
            }
        }
        m.gen.fetch_add(1, Ordering::Release);
    }

    pub fn reset(&mut self) {
        self.tile_dirty();
        self.markers.clear();
        if let Some(t) = self.tiles.as_mut() {
            t.settle();
            self.seen_tail = t.head();
        }
        self.st = State::new();
        self.raised = 0;
        self.shown = status_of(&self.st);
        self.publish_map(Changed::All);
        self.unimp_seen.clear();
        #[cfg(feature = "gpu")]
        if let Some(g) = self.gpu.as_mut() {
            g.reset();
            self.held.clear();
            self.held_xfer = false;
        }
    }

    /// Cause bits that reach the interrupt line.
    pub fn irq_level(&self) -> bool {
        self.st.cause & self.st.enable & CAUSE_LINE_MASK != 0
    }

    /// Snapshot: the tables, then every other word, scalars last.
    pub fn export(&mut self, out: &mut [u32]) {
        assert_eq!(out.len(), STATE_WORDS);
        let mut it = out.iter_mut();
        let mut put = |v: u32| *it.next().unwrap() = v;
        for e in self.st.tlb.iter() {
            put(*e as u32);
            put((*e >> 32) as u32);
        }
        for e in &self.st.desc {
            put(*e as u32);
            put((*e >> 32) as u32);
        }
        for w in self.st.file.iter() {
            put(*w);
        }
        for v in &self.st.verts {
            for w in v {
                put(*w);
            }
        }
        for w in &self.st.last {
            put(*w);
        }
        put(u32::from(self.st.have_last));
        for w in self.st.scalars() {
            put(*w);
        }
    }

    pub fn import(&mut self, words: &[u32]) {
        assert_eq!(words.len(), STATE_WORDS);
        let mut it = words.iter();
        let mut get = || *it.next().unwrap();
        for e in Arc::make_mut(&mut self.st.tlb).iter_mut() {
            *e = u64::from(get());
            *e |= u64::from(get()) << 32;
        }
        for e in &mut self.st.desc {
            *e = u64::from(get());
            *e |= u64::from(get()) << 32;
        }
        for w in Arc::make_mut(&mut self.st.file).iter_mut() {
            *w = get();
        }
        for v in &mut self.st.verts {
            for w in v {
                *w = get();
            }
        }
        for w in &mut self.st.last {
            *w = get();
        }
        self.st.have_last = get() != 0;
        for w in self.st.scalars() {
            *w = get();
        }
        self.st.occlusion = u32::from(self.st.occlusion != 0);
        self.shown = status_of(&self.st);
        self.publish_map(Changed::All);
        #[cfg(feature = "gpu")]
        if let Some(g) = self.gpu.as_mut() {
            g.reset();
        }
    }

    /// A trace line; the aperture run before it is written first.
    fn trace<M: Memory>(&mut self, mem: &mut M, line: &str) {
        self.flush_trace(mem);
        mem.trace(line);
    }

    /// Write out the aperture run in progress.
    pub fn flush_trace<M: Memory>(&mut self, mem: &mut M) {
        if let Some(r) = self.aperture_run.take() {
            let dir = if r.write { 'W' } else { 'R' };
            mem.trace(&format!(
                "A {} {:x} {dir} {} {}{}",
                r.id, r.page, r.count, r.bytes, r.values
            ));
        }
    }

    fn trace_aperture<M: Memory>(
        &mut self,
        mem: &mut M,
        id: usize,
        offset: u64,
        data: &[u8],
        write: bool,
    ) {
        let (page, len) = (offset >> 12, data.len());
        match self.aperture_run.as_mut() {
            Some(r) if (r.id, r.page, r.write) == (id, page, write) => {
                r.count += 1;
                r.bytes += len as u64;
                r.note(offset, data, self.aperture_values);
            }
            _ => {
                self.flush_trace(mem);
                let mut run = ApertureRun {
                    id,
                    page,
                    write,
                    count: 1,
                    bytes: len as u64,
                    values: String::new(),
                    kept: 0,
                };
                run.note(offset, data, self.aperture_values);
                self.aperture_run = Some(run);
            }
        }
    }

    fn skipped<M: Memory>(&mut self, mem: &mut M, s: draw::Skipped) {
        if let Some((key, msg)) = s {
            self.unimp(mem, key, msg);
        }
    }

    pub fn unimp<M: Memory>(&mut self, mem: &mut M, key: u32, msg: &str) {
        if self.unimp_seen.insert(key) {
            mem.log(LogKind::Unimp, msg);
        }
    }

    pub fn read(&self, off: u64) -> u32 {
        let s = &self.st;
        match off {
            o if (TLB_BASE..TLB_BASE + TLB_ENTRIES as u64 * ENTRY_STRIDE).contains(&o) => {
                let e = s.tlb[((o - TLB_BASE) / ENTRY_STRIDE) as usize];
                (e >> (32 * ((o >> 2) & 1))) as u32
            }
            o if (DESC_BASE..DESC_BASE + DESC_ENTRIES as u64 * ENTRY_STRIDE).contains(&o) => {
                let e = s.desc[((o - DESC_BASE) / ENTRY_STRIDE) as usize];
                (e >> (32 * ((o >> 2) & 1))) as u32
            }
            EXEC => s.exec_pos << EXEC_POS_SHIFT,
            CAUSE => s.cause,
            ENABLE => s.enable,
            SCISSOR_MIN => s.scissor[0],
            SCISSOR_MAX => s.scissor[1],
            CHAIN_NEXT => s.chain_next,
            CHAIN_THIS => s.chain_this,
            TEX_ID => s.tex_id,
            CTX_DUMP => s.dump,
            o if (FILE_BASE..WINDOW_SIZE).contains(&o) => s.file[((o - FILE_BASE) / 4) as usize],
            _ => 0,
        }
    }

    /// A write from the guest.
    pub fn write<M: Memory>(&mut self, mem: &mut M, off: u64, v: u32) {
        self.watched(mem, true, |e, w| e.write_watched(w, off, v));
    }

    fn write_watched<M: Memory>(&mut self, mem: &mut M, off: u64, v: u32) {
        if mem.tracing() {
            self.trace(mem, &format!("W {off:x} {v:x}"));
        }
        self.write_reg(mem, off, v);
    }

    pub(crate) fn write_reg<M: Memory>(&mut self, mem: &mut M, off: u64, v: u32) {
        self.tile_dirty();
        // Pointing the pool window, which the CPU reads as RAM, at pages queued jobs store to.
        let stale = |m: &Arc<PoolMap>| m.stale_tile(off, v) || m.stale_descriptor(off);
        if self.tiles.is_some() && self.map.as_ref().is_some_and(stale) {
            self.tile_settle(mem);
        }
        match off {
            o if (TLB_BASE..TLB_BASE + TLB_ENTRIES as u64 * ENTRY_STRIDE).contains(&o) => {
                let i = ((o - TLB_BASE) / ENTRY_STRIDE) as usize;
                self.gpu_table(mem, false, i, o, v);
                set_half(&mut Arc::make_mut(&mut self.st.tlb)[i], o, v);
                self.publish_map(Changed::Tlb(i));
            }
            o if (DESC_BASE..DESC_BASE + DESC_ENTRIES as u64 * ENTRY_STRIDE).contains(&o) => {
                let i = ((o - DESC_BASE) / ENTRY_STRIDE) as usize;
                self.gpu_table(mem, true, i, o, v);
                set_half(&mut self.st.desc[i], o, v);
                self.publish_map(Changed::Desc(i));
            }
            EXEC => {
                self.st.exec_pos = v >> EXEC_POS_SHIFT;
                self.st.exec_low = v & 0xfff;
                self.st.parked = 0;
                if v & EXEC_START != 0 {
                    self.run(mem, false);
                }
            }
            // Only a waiting engine answers; a stopped one waits for a start.
            DOORBELL => {
                if v & DOORBELL_KICK != 0 && self.st.parked != 0 {
                    self.run(mem, true);
                }
            }
            // A zero written to a bit clears it; a one leaves it.
            CAUSE => self.st.cause &= v,
            ENABLE => self.st.enable = v,
            SCISSOR_MIN => self.st.scissor[0] = v,
            SCISSOR_MAX => self.st.scissor[1] = v,
            CHAIN_NEXT => self.st.chain_next = v,
            CHAIN_THIS => self.st.chain_this = v,
            TEX_ID => self.st.tex_id = v,
            CTX_DUMP => {
                // The driver reads the dump's bit 31 as "saved and stopped".
                self.st.parked = 0;
                self.st.dump = v;
                if self.deferring() {
                    self.queue_dump(mem);
                } else {
                    self.save_context(mem);
                    self.raise(CAUSE_DUMP_DONE);
                }
            }
            o if (FILE_BASE..WINDOW_SIZE).contains(&o) => {
                Arc::make_mut(&mut self.st.file)[((o - FILE_BASE) / 4) as usize] = v;
            }
            o => {
                let msg = format!("sgi-cobalt-engine: write of {v:#x} at {o:#x} is not modelled");
                self.unimp(mem, 0x1_0000 + (o >> 2) as u32, &msg);
            }
        }
    }

    pub fn pool_surface(&self) -> Option<Surface<'_>> {
        Some(Surface::new(
            Desc::decode(self.st.desc[0] as u32)?,
            &self.st.tlb,
            true,
        ))
    }

    fn pool_read<M: Memory>(&self, mem: &mut M, mut off: u64, buf: &mut [u8]) -> bool {
        let Some(pool) = self.pool_surface() else {
            return false;
        };
        let mut done = 0;
        while done < buf.len() {
            let Some((addr, run)) = pool.locate_offset(off) else {
                return false;
            };
            let n = buf.len().min(done + run as usize) - done;
            if !mem.read(addr, &mut buf[done..done + n]) {
                return false;
            }
            done += n;
            off += n as u64;
        }
        true
    }

    fn pool_write<M: Memory>(&self, mem: &mut M, off: u64, data: &[u8]) -> bool {
        let Some((addr, run)) = self.pool_surface().and_then(|pool| pool.locate_offset(off)) else {
            return false;
        };
        // A header word never straddles a tile.
        run as usize >= data.len() && mem.write(addr, data)
    }

    /// Hand a finished node back to the driver: the engine clears the owner
    /// bit of the link word in dword 0, which every driver waits on, and for
    /// a sync node sets bit 31 to `verdict` in the same store.
    fn release<M: Memory>(&self, mem: &mut M, base: u64, verdict: Option<bool>) {
        if let Some(addr) = self.link_addr(base) {
            self.release_at(mem, addr, verdict);
        }
    }

    /// Where the link word of the node at pool offset `base` is in guest memory.
    fn link_addr(&self, base: u64) -> Option<u64> {
        let (addr, run) = self
            .pool_surface()?
            .locate_offset(base + NODE_LINK_OFFSET)?;
        (run >= 4).then_some(addr)
    }

    /// Clear the owner bit of the link word at `addr` and set bit 31 to a sync verdict, in one
    /// 32-bit store: a bit 31 stored after the clear would be lost, and the guest rewrites a node
    /// once it reads the bit clear, so the copy of the node is done before it.
    fn release_at<M: Memory + ?Sized>(&self, mem: &mut M, addr: u64, verdict: Option<bool>) {
        let mut w = [0u8; 4];
        if !mem.read(addr, &mut w) || w[0] & 1 == 0 {
            return;
        }
        let link = le32(&w);
        match verdict {
            Some(true) => {
                mem.write(addr, &((link | 1 << 31) & !1).to_le_bytes());
            }
            Some(false) => {
                mem.and32(addr, (!(1u32 << 31 | 1)).to_le_bytes());
            }
            None => {
                mem.and32(addr, (!1u32).to_le_bytes());
            }
        }
    }

    /// Bit 31 of a sync node's first dword when it retires: the occlusion
    /// latch, taken after the node's own fragments. Other nodes get none.
    fn sync_verdict(&self, link: u32) -> Option<bool> {
        (link_word::sync::get(link) != 0).then_some(self.st.occlusion != 0)
    }

    /// Hand a node back now, or once the batch that draws its pixels has run.
    fn release_or_hold<M: Memory>(&mut self, mem: &mut M, base: u64, verdict: Option<bool>) {
        #[cfg(feature = "gpu")]
        if self.gpu_holds() {
            self.held.push((base, verdict));
            return;
        }
        self.release(mem, base, verdict);
    }

    /// Draw a 3D triangle: in a batch on the GPU, or on the CPU without one.
    fn draw_triangle<M: Memory>(
        &mut self,
        mem: &mut M,
        notes: &mut draw3d::Notes,
        t: &[draw3d::Win; 3],
    ) {
        #[cfg(feature = "gpu")]
        if let Some(g) = self.gpu.as_mut() {
            // A batch reports no passing fragment, so it cannot count one.
            if self.st.counting() {
                g.unsupported("a 3D triangle under an occlusion count");
            } else {
                g.triangle(&self.st, mem, t);
            }
            notes.extend(g.take_notes());
            draw3d::ignored(&self.st, notes);
            return;
        }
        self.cpu_draw(mem, notes, Kind::Tri(*t));
    }

    /// Draw a 2D primitive: on the GPU, or on the CPU without one.
    fn draw_2d<M: Memory>(&mut self, mem: &mut M, kind: Kind) {
        #[cfg(feature = "gpu")]
        if let Some(g) = self.gpu.as_mut() {
            g.twod(&self.st, mem, &kind);
            let skipped = g.skipped();
            self.skipped(mem, skipped);
            return;
        }
        self.cpu_draw(mem, &mut draw3d::Notes::new(), kind);
    }

    /// Draw `kind` on the CPU: queued on the pool when its pixels are the tiles' to order, else
    /// by the walk itself once the pool has retired every job before it (a barrier).
    fn cpu_draw<M: Memory>(&mut self, mem: &mut M, notes: &mut draw3d::Notes, kind: Kind) {
        // GPU mode draws nothing here: a primitive with no kernel stops the device.
        #[cfg(feature = "gpu")]
        if let Some(g) = self.gpu.as_mut() {
            match kind {
                Kind::Point3(_) => g.refuse_why(crate::gpu::Why::Point3d),
                Kind::Line3(_) => g.refuse_why(crate::gpu::Why::Line3d),
                _ => g.routed(crate::tiles::CLASSES[kind.class(&self.st)]),
            }
            return;
        }
        let (count, ns) = match &kind {
            Kind::Tri(_) => (Some(prof::C::Tris), Some(prof::C::TriPushNs)),
            Kind::Clear { .. } => (Some(prof::C::Clears), Some(prof::C::ClearNs)),
            Kind::XferTri(_) => (Some(prof::C::XferTris), Some(prof::C::XferNs)),
            Kind::XferLine(..) => (Some(prof::C::XferLines), Some(prof::C::XferNs)),
            Kind::Quad(_) => (Some(prof::C::Quads2d), Some(prof::C::QuadNs)),
            Kind::Point3(_) => (Some(prof::C::Points), None),
            Kind::Line3(_) => (Some(prof::C::Lines), None),
            _ => (None, None),
        };
        count.map(prof::bump);
        let _t = ns.map(prof::timer);
        let tri = matches!(kind, Kind::Tri(_));
        if let Some(tiles) = self.tiles.as_mut() {
            if matches!(tiles.submit(&self.st, mem, &kind, notes), Pushed::Done) {
                if tri {
                    prof::bump(prof::C::TrisTiled);
                }
                return;
            }
            if tri {
                prof::bump(prof::C::TrisSerial);
            }
            // A transfer row whose pages no queued job touches is drawn now, beside the pool.
            let beside = match &kind {
                Kind::XferLine(a, b) => crate::xfer::line_pages(&self.st, a, b)
                    .is_some_and(|(w, r)| tiles.beside(&w, &r)),
                _ => false,
            };
            if !beside {
                self.tile_settle(mem);
            }
        }
        let out = execute(&self.st, mem, &kind, notes);
        self.st.note_passed(out.hit);
        self.skipped(mem, out.skipped);
    }

    /// Walk the nodes from the current position until one is not owned or
    /// one asks to stop; the work is done before the register write that
    /// started it returns. The engine waits at an unowned node; only a
    /// doorbell that finds one stops it with the idle cause.
    fn run<M: Memory>(&mut self, mem: &mut M, kick: bool) {
        self.walk(mem, kick);
        if mem.tracing() {
            let line = format!("S {:x} {:x}", self.st.exec_pos, self.st.cause);
            self.trace(mem, &line);
        }
    }

    /// The save a write to the dump offset asks for: the state the model
    /// keeps, as the packets that set it, in the saved-state node at the
    /// position written. The driver rewrites the long chain packet after it.
    /// The window origin is not saved: the restore node sets it, and an
    /// older one in the image would override that.
    pub(crate) fn save_context<M: Memory>(&self, mem: &mut M) {
        let bytes = self.context_image();
        if !self.pool_write(mem, unit_offset(self.st.dump), &bytes) {
            mem.log(
                LogKind::GuestError,
                "sgi-cobalt-engine: context save outside the packet pool",
            );
        }
    }

    /// The bytes of the saved-state node, from the registers as they stand.
    fn context_image(&self) -> Vec<u8> {
        let s = &self.st;
        let mut image = vec![0u32; SAVED_STATE_DWORDS];
        let mut at = 0;
        let mut put = |header: u32, payload: &[u32]| {
            image[at] = header;
            image[at + 1..at + 1 + payload.len()].copy_from_slice(payload);
            at += 1 + payload.len();
        };
        put(header::MODE, &[s.mode]);
        put(header::COLOUR_FORMAT, &[s.colour_fmt]);
        put(header::COLOUR, &[s.colour]);
        // After the colour register: a restore ends with the one written last.
        if s.colour_float != 0 {
            put(header::CUR_COLOUR, &s.cur_colour);
        }
        put(header::BACKGROUND, &[s.background]);
        put(header::TEX_ENV, &s.tex_env);
        put(header::COLOUR_TEST, &s.key);
        put(header::LOGIC_OP, &[s.logic]);
        put(header::TEX_PARAM, &s.tex_param);
        put(header::POLY_STIPPLE, &s.poly_stipple);
        put(header::LINE_PATTERN, &[s.line_pattern]);
        put(header::LINE_REPEAT, &[s.line_repeat]);
        put(header::PRIM_MODE, &[s.prim]);
        put(header::DRAW_FLAGS, &[s.xform]);
        put(header::SCISSOR, &s.scissor);
        put(header::MVP, &s.mvp);
        put(header::NORMAL_MATRIX, &s.nmat);
        put(header::VIEWPORT, &s.viewport);
        put(header::DEPTH_BUF, &[s.depth_fmt]);
        put(header::DEPTH_TEST, &[s.depth_test]);
        put(header::POLY_OFFSET, &s.poly_offset);
        // The bias sits where the driver edits it.
        let bias = [header::BIAS, s.bias[0], s.bias[1]];
        image[BIAS_DWORD..BIAS_DWORD + 3].copy_from_slice(&bias);
        image.iter().flat_map(|w| w.to_le_bytes()).collect()
    }

    /// A parked engine looks at its node again and runs it once it is owned;
    /// true when it ran. A node it can no longer read stops it.
    pub fn poll<M: Memory>(&mut self, mem: &mut M) -> bool {
        self.watched(mem, true, |e, w| e.poll_watched(w))
    }

    /// Whether a parked engine's node has been closed, or can no longer be read: a read only, so
    /// the processor can poll it cheaply and let `poll` do the run.
    pub fn link_ready<M: Memory>(&self, mem: &mut M) -> bool {
        let mut w = [0u8; 4];
        let base = unit_offset(self.st.exec_pos) + NODE_LINK_OFFSET;
        let ready = self.st.parked != 0 && (!self.pool_read(mem, base, &mut w) || w[0] & 1 != 0);
        if ready {
            // The pool read is a relaxed load: order the node's body after the link word.
            fence(Ordering::Acquire);
        }
        ready
    }

    fn poll_watched<M: Memory>(&mut self, mem: &mut M) -> bool {
        let mut w = [0u8; 4];
        let base = unit_offset(self.st.exec_pos) + NODE_LINK_OFFSET;
        if self.st.parked == 0 {
            return false;
        }
        if !self.pool_read(mem, base, &mut w) {
            self.st.parked = 0;
            let msg = "sgi-cobalt-engine: the node a waiting engine looks at left the packet pool; the engine stops";
            self.unimp(mem, 0xa_0000, msg);
            return false;
        }
        if w[0] & 1 == 0 {
            return false;
        }
        fence(Ordering::Acquire);
        if mem.tracing() {
            let line = format!("P {:x}", self.st.exec_pos);
            self.trace(mem, &line);
        }
        self.run(mem, false);
        true
    }

    fn walk<M: Memory>(&mut self, mem: &mut M, kick: bool) {
        self.walk_nodes(mem, kick);
        self.gpu_settle(mem);
    }

    fn walk_nodes<M: Memory>(&mut self, mem: &mut M, kick: bool) {
        self.st.parked = 0;
        for _ in 0..MAX_NODES {
            if self.st.exec_pos == POS_NONE {
                return;
            }
            let base = unit_offset(self.st.exec_pos);
            // A ring that comes round to a node still held reads it as handed back.
            self.gpu_settle_if_held(mem, base);
            self.wait_marker(mem, base);
            if self.faulted_now() {
                return;
            }
            let mut w = [0u8; 4];
            if !self.pool_read(mem, base + NODE_LINK_OFFSET, &mut w) {
                mem.log(
                    LogKind::GuestError,
                    "sgi-cobalt-engine: node outside the packet pool",
                );
                return;
            }
            let link = le32(&w);
            if link & LINK_OWNED == 0 {
                // The drivers close a node after the engine may reach it;
                // only a doorbell asks for the idle stop.
                if kick {
                    if self.deferring() {
                        self.queue_marker(None, None, CAUSE_IDLE);
                    } else {
                        self.raise(CAUSE_IDLE);
                    }
                } else {
                    self.st.parked = 1;
                }
                return;
            }
            // The guest may have stored since the last node: what it reads is compared again.
            if let Some(t) = self.tiles.as_mut() {
                t.pass_ends();
            }
            let units = link_word::size::get(link) as usize;
            let mut data = vec![0u8; units * UNIT as usize];
            if !self.pool_read(mem, base + NODE_DATA_OFFSET, &mut data) {
                mem.log(
                    LogKind::GuestError,
                    "sgi-cobalt-engine: node data outside the packet pool",
                );
                return;
            }
            let words: Vec<u32> = data.chunks_exact(4).map(le32).collect();
            if link & (LINK_INTERRUPT | LINK_SYNC) != 0 {
                self.stamp = prof::marker_copied(base, link & LINK_INTERRUPT != 0);
            }
            prof::bump(prof::C::Nodes);
            prof::add(prof::C::NodeUnits, units as u64);
            if link & LINK_SYNC != 0 {
                prof::bump(prof::C::SyncNodes);
            }
            if link & LINK_INTERRUPT != 0 {
                prof::bump(prof::C::IntrNodes);
            }
            if mem.tracing() {
                let mut line = format!("N {:x} {link:x}", self.st.exec_pos);
                for word in &words {
                    line.push_str(&format!(" {word:x}"));
                }
                self.trace(mem, &line);
            }
            self.link_next = link_word::next::get(link);
            {
                let _t = prof::timer(prof::C::DrawNodeNs);
                self.exec_packets(mem, &words);
            }
            // Finish and sync nodes are markers: they hand back only once every draw before them
            // has retired, and not at all after a fault.
            let marker = link & (LINK_INTERRUPT | LINK_SYNC) != 0;
            // Nodes hand back in stream order: the drivers reuse a node once a later one is clear.
            let later = self.deferring() && (marker || !self.markers.is_empty());
            if marker && !later {
                self.tile_settle(mem);
            }
            if self.faulted_now() {
                return;
            }
            self.st.exec_pos = link_word::next::get(link);
            if later {
                let release = self
                    .link_addr(base)
                    .map(|a| (a, link_word::sync::get(link) != 0));
                let stop = link & LINK_INTERRUPT != 0;
                self.queue_marker(Some(base), release, if stop { CAUSE_PACKET } else { 0 });
            } else {
                let verdict = self.sync_verdict(link);
                self.release_or_hold(mem, base, verdict);
            }
            // Sync only orders earlier writes, which the settle above has finished, and carries
            // the occlusion verdict; it is not a stop.
            if link & LINK_INTERRUPT != 0 {
                self.gpu_settle(mem);
                if !later {
                    self.raise(CAUSE_PACKET);
                }
                return;
            }
        }
        mem.log(
            LogKind::GuestError,
            "sgi-cobalt-engine: packet ring never ends",
        );
    }

    /// Run `f` over guest memory watched by the texture cache, which a tile pool shares with its
    /// workers; `settle` waits for the pool before the call returns.
    fn watched<M: Memory + ?Sized, R>(
        &mut self,
        mem: &mut M,
        settle: bool,
        f: impl FnOnce(&mut Engine, &mut Watch<'_, M>) -> R,
    ) -> R {
        let mut cache = std::mem::take(&mut self.texcache);
        let r = if let Some(t) = self.tiles.as_mut() {
            // The guest's bytes are compared at the first use in a pass.
            if t.take_fresh() {
                cache.begin();
            }
            f(self, &mut Watch::continued(mem, &mut cache))
        } else {
            f(self, &mut Watch::new(mem, &mut cache))
        };
        self.texcache = cache;
        if settle && !self.deferring() {
            self.tile_settle(mem);
        }
        r
    }

    /// Draw on `workers` threads, tile by tile, whatever the guest's memory lets them reach.
    pub fn enable_tiles(&mut self, workers: usize) {
        #[cfg(feature = "gpu")]
        if self.gpu.is_some() {
            return;
        }
        let mut t = TileRender::new(workers);
        if let Some(m) = &self.map {
            t.share_stale(m.stale());
        }
        self.tiles = Some(t);
    }

    /// Whether a tile pool draws this engine's triangles.
    pub fn tiles_on(&self) -> bool {
        self.tiles.is_some()
    }

    /// Lock acquisitions on the data path so far: the tile pool's.
    pub fn data_locks(&self) -> u64 {
        self.tiles.as_ref().map_or(0, TileRender::locks)
    }

    /// Triangles queued, drains, drains a clash forced and triangles left to the caller.
    pub fn tile_stats(&self) -> [u64; 5] {
        self.tiles.as_ref().map_or([0; 5], |t| {
            [t.jobs, t.drains, t.clashes, t.serial, t.clash_reads]
        })
    }

    /// Hold the pool to `pixels` of box area in flight.
    #[cfg(test)]
    pub(crate) fn tile_budget(&mut self, pixels: u64) {
        if let Some(t) = self.tiles.as_mut() {
            t.set_budget(pixels);
        }
    }

    /// What the pool's state table and budget did.
    #[cfg(test)]
    pub(crate) fn tile_counts(&self) -> crate::tiles::TileCounts {
        self.tiles
            .as_ref()
            .map_or_else(Default::default, |t| t.counts)
    }

    /// Wait for the pool, so what it drew is in guest memory and reported.
    pub(crate) fn tile_settle<M: Memory + ?Sized>(&mut self, mem: &mut M) {
        #[cfg(test)]
        if self.hold_settle {
            return;
        }
        if let Some(t) = self.tiles.as_mut() {
            let _t = prof::timer(prof::C::SettleNs);
            let told = t.settle();
            self.tell(mem, told);
        }
        self.complete_ready(mem);
        if let Some(t) = self.tiles.as_mut() {
            // A counted job's fragment passed, as the pool saw it at retirement.
            self.st.occlusion |= u32::from(t.take_hit());
        }
    }

    /// The engine is run by a command processor and draws on the pool: finish and sync nodes,
    /// the idle stop and the context dump wait for the pool in `markers`.
    fn deferring(&self) -> bool {
        self.pipelined && (self.tiles.is_some() || self.has_gpu())
    }

    /// A command processor runs this engine.
    pub fn set_pipelined(&mut self) {
        self.pipelined = true;
    }

    fn raise(&mut self, bits: u32) {
        self.st.cause |= bits;
        self.raised |= bits;
    }

    /// The bits raised since the last call that are still set: a clear queued before a raise in
    /// the same step must not hide the raise from the guest.
    pub(crate) fn take_raised(&mut self) -> u32 {
        std::mem::take(&mut self.raised) & self.st.cause
    }

    /// The registers a guest reads back, as of the last completion.
    pub(crate) fn published(&self) -> [u32; S_WORDS] {
        if self.deferring() {
            self.shown
        } else {
            status_of(&self.st)
        }
    }

    /// Jobs or completions are waiting for the pool.
    pub fn pending(&self) -> bool {
        self.deferring()
            && (!self.markers.is_empty()
                || self.tiles.as_ref().is_some_and(|t| t.in_flight())
                || self.gpu_busy())
    }

    /// A test that holds the pool at a gate: the processor leaves the tiles to the workers.
    #[cfg(test)]
    pub(crate) fn no_help(&mut self) {
        if let Some(t) = self.tiles.as_mut() {
            t.no_help = true;
        }
    }

    #[cfg(test)]
    pub(crate) fn help_again(&mut self) {
        if let Some(t) = self.tiles.as_mut() {
            t.no_help = false;
        }
    }

    /// Run a tile if one is ready, or give the workers the processor.
    pub fn help(&self) {
        if let Some(t) = &self.tiles {
            t.help();
        }
    }

    /// Queue a completion behind the jobs queued so far, with the registers as they stand.
    fn queue_marker(&mut self, base: Option<u64>, release: Option<(u64, bool)>, cause: u32) {
        let sync = release.is_some_and(|r| r.1);
        let (at, sub) = match self.tiles.as_ref() {
            // A sync verdict waits for the counted jobs; otherwise only the jobs whose pixels the
            // CPU could see unfinished are waited for, and the vCPU's windows settle the rest.
            Some(t) if sync && t.counting_pending() => (t.head(), 0),
            Some(t) => (t.eager_mark(), 0),
            None => self.gpu_mark(),
        };
        let status = status_of(&self.st);
        let latch = self.tiles.is_none().then_some(self.st.occlusion != 0);
        self.markers.push_back(Marker {
            at,
            sub,
            base,
            release,
            dump: None,
            cause,
            status,
            stamp: self.stamp,
            walked: prof::now_ns(),
            latch,
        });
        self.stamp = (0, 0);
    }

    /// A context dump: the bytes are those of the registers now, and land with the completion.
    fn queue_dump<M: Memory>(&mut self, mem: &mut M) {
        let bytes = self.context_image();
        let at = self
            .pool_surface()
            .and_then(|p| p.locate_offset(unit_offset(self.st.dump)))
            .filter(|&(_, run)| run as usize >= bytes.len())
            .map(|(addr, _)| addr);
        if at.is_none() {
            mem.log(
                LogKind::GuestError,
                "sgi-cobalt-engine: context save outside the packet pool",
            );
        }
        self.queue_marker(None, None, CAUSE_DUMP_DONE);
        if let Some(m) = self.markers.back_mut() {
            m.dump = at.map(|a| (a, bytes));
        }
        self.gpu_settle(mem);
    }

    /// Wait, running tiles, until the hand-back of the node at `base` has completed: a ring that
    /// comes round to it would read the owner bit as a new node.
    fn wait_marker<M: Memory>(&mut self, mem: &mut M, base: u64) {
        if self.markers.iter().any(|m| m.base == Some(base)) {
            self.gpu_settle(mem);
        }
        while self.markers.iter().any(|m| m.base == Some(base)) && !self.faulted_now() {
            if !self.retire(mem, false) {
                self.help();
                self.gpu_wait();
            }
        }
    }

    /// Retire the jobs the workers have finished and complete the markers the tail has reached,
    /// in order, never waiting; true if anything moved. With `rest`, once nothing is in flight
    /// the status is the walk's own.
    pub(crate) fn retire<M: Memory + ?Sized>(&mut self, mem: &mut M, rest: bool) -> bool {
        let Some(t) = self.tiles.as_mut() else {
            let mut did = self.gpu_poll(mem);
            did |= self.complete_ready(mem);
            if rest && self.markers.is_empty() && !self.gpu_busy() {
                self.shown = status_of(&self.st);
            }
            return did;
        };
        let tail = t.poll();
        let mut did = std::mem::replace(&mut self.seen_tail, tail) != tail;
        if let Some(told) = t.told() {
            did |= !told.logs.is_empty() || !told.skips.is_empty();
            self.tell(mem, told);
        }
        did |= self.complete_ready(mem);
        if let Some(t) = self.tiles.as_mut() {
            if rest && self.markers.is_empty() && !t.in_flight() {
                self.st.occlusion |= u32::from(t.take_hit());
                self.shown = status_of(&self.st);
            }
        }
        did
    }

    /// Log what the workers told.
    fn tell<M: Memory + ?Sized>(&mut self, mem: &mut M, told: crate::tiles::Told) {
        for (kind, msg) in told.logs {
            mem.log(kind, &msg);
        }
        for (key, msg) in told.skips {
            if self.unimp_seen.insert(key) {
                mem.log(LogKind::Unimp, msg);
            }
        }
    }

    /// Complete the markers the pool has retired up to, in order. After a fault none is: they are
    /// dropped and their nodes stay owned.
    fn complete_ready<M: Memory + ?Sized>(&mut self, mem: &mut M) -> bool {
        let tail = self.tiles.as_ref().map_or_else(|| self.gpu_retired(), |t| t.tail());
        let mut did = false;
        let sub = self.gpu_submitted();
        while self
            .markers
            .front()
            .is_some_and(|m| m.at <= tail && m.sub <= sub)
        {
            if self.faulted_now() {
                self.markers.clear();
                return true;
            }
            let Some(m) = self.markers.pop_front() else {
                break;
            };
            if let Some(t) = self.tiles.as_mut() {
                t.report_dirty();
                t.pass_ends();
                self.st.occlusion |= u32::from(t.hits_before(m.at));
            }
            prof::marker_retired(m.stamp, m.cause & CAUSE_PACKET != 0);
            if m.cause != 0 {
                prof::stop_retired(m.walked);
            }
            if let Some((addr, sync)) = m.release {
                let verdict = sync.then(|| m.latch.unwrap_or(self.st.occlusion != 0));
                self.release_at(mem, addr, verdict);
            }
            if let Some((addr, bytes)) = m.dump {
                mem.write(addr, &bytes);
            }
            self.raise(m.cause);
            self.shown = m.status;
            did = true;
        }
        did
    }

    /// The GPU or a tile worker has failed.
    fn faulted_now(&self) -> bool {
        self.gpu_faulted() || self.tiles.as_ref().is_some_and(|t| t.fault().is_some())
    }

    /// A register the pixels depend on changed.
    fn tile_dirty(&mut self) {
        prof::bump(prof::C::StateDirty);
        if let Some(t) = self.tiles.as_mut() {
            t.invalidate();
        }
    }

    /// A packet may have changed a register the pixels depend on; the pool compares at the next
    /// triangle, since a game mostly sends the values it sent before.
    fn tile_maybe_dirty(&mut self) {
        prof::bump(prof::C::StateDirty);
        if let Some(t) = self.tiles.as_mut() {
            t.maybe_changed();
        }
    }

    fn exec_packets<M: Memory>(&mut self, mem: &mut M, w: &[u32]) {
        let mut i = 0;
        while i < w.len() {
            let h = w[i];
            i += 1;
            if h == 0 {
                continue;
            }
            let a = h >> 21;
            let inst = h & 0x1f;
            let len = packet_len(h);
            if i + len > w.len() {
                mem.log(
                    LogKind::GuestError,
                    "sgi-cobalt-engine: packet runs past its node",
                );
                return;
            }
            let p = &w[i..i + len];
            i += len;
            if a >= 0x600 {
                prof::bump(prof::C::TableLoads);
                self.table_load(mem, (h >> 16) & 0x3fff, p);
            } else {
                self.packet(mem, a, inst, p);
                self.note_wide_flat(mem);
            }
        }
    }

    /// Log once that a flat buffer's row ran past the pitch the model uses.
    fn note_wide_flat<M: Memory>(&mut self, mem: &mut M) {
        if surface::take_wide_flat() {
            self.unimp(
                mem,
                0x6_0000,
                "sgi-cobalt-engine: a flat buffer row wider than 2048 bytes runs into the next",
            );
        }
    }

    /// A direct write of table entries or descriptors: payload dword `k`
    /// goes to window position `pos + k`, eight bytes apart.
    fn table_load<M: Memory>(&mut self, mem: &mut M, pos: u32, p: &[u32]) {
        for (k, v) in p.iter().enumerate() {
            let off = (u64::from(pos) + k as u64) * ENTRY_STRIDE;
            if off < EXEC {
                self.write_reg(mem, off, *v);
            } else {
                self.unimp(
                    mem,
                    0x2_0000,
                    "sgi-cobalt-engine: direct write above the tables",
                );
            }
        }
    }

    fn packet<M: Memory>(&mut self, mem: &mut M, a: u32, inst: u32, p: &[u32]) {
        if a == addr::CHAIN && p.first().is_some_and(|n| n >> 12 != self.link_next) {
            self.unimp(
                mem,
                0x5_0000,
                "sgi-cobalt-engine: a chain packet and its node's link word name different nodes",
            );
        }
        // Vertex and lighting packets set what vertices are made of, not what pixels are drawn with.
        if !matches!(
            a,
            addr::PORT_A
                | addr::PORT_B
                | addr::CUR_COLOUR
                | addr::NORMAL
                | addr::TEX_COORD
                | addr::SECOND
                | addr::FOG_VALUE
        ) && !addr::GEOMETRY.contains(&a)
            && !addr::LIGHTING.contains(&a)
            && !matches!(a, addr::LIGHT_VEC | addr::LIGHT_COL | addr::LIGHT_SCALAR)
        {
            self.tile_maybe_dirty();
        }
        let s = &mut self.st;
        let p1 = |dst: &mut [u32]| {
            for (d, v) in dst.iter_mut().zip(p) {
                *d = *v;
            }
        };
        match a {
            a if addr::GEOMETRY.contains(&a) => self.geometry(mem, a, p),
            addr::LINE_REPEAT => s.line_repeat = p.first().copied().unwrap_or(0),
            addr::LINE_PATTERN => s.line_pattern = p.first().copied().unwrap_or(0),
            addr::POLY_STIPPLE => p1(&mut s.poly_stipple),
            addr::PRIM_MODE => {
                if s.nverts != 0 && prim_mode::prim_type::get(s.prim) == prim::SPANS {
                    let msg = "sgi-cobalt-engine: a span vertex with no partner is dropped";
                    self.unimp(mem, 0x7_0102, msg);
                }
                let s = &mut self.st;
                s.prim = p.first().copied().unwrap_or(0);
                s.nverts = 0;
                s.have_last = false;
                (s.route, s.n3, s.k3) = (0, 0, 0);
            }
            addr::PORT_A | addr::PORT_B => self.vertex(mem, a, inst, p),
            addr::COLOUR => {
                s.colour = p.first().copied().unwrap_or(0);
                s.colour_float = 0;
            }
            addr::CUR_COLOUR => {
                p1(&mut s.cur_colour);
                s.colour_float = 1;
            }
            a if addr::LIGHTING.contains(&a) => self.lighting(a, inst, p),
            addr::LIGHT_VEC | addr::LIGHT_COL | addr::LIGHT_SCALAR => {
                // The instance picks the light; each block ends where its own words do.
                let (at, len) = match a {
                    addr::LIGHT_VEC => (0, 6),
                    addr::LIGHT_COL => (6, 9),
                    _ => (15, 1),
                };
                let bank = &mut s.lamp[inst as usize & 3];
                for (d, v) in bank[at..at + len].iter_mut().zip(p) {
                    *d = *v;
                }
            }
            addr::NORMAL => p1(&mut s.cur_normal),
            addr::TEX_COORD => p1(&mut s.cur_tex),
            addr::SECOND => s.cur_second = p.first().copied().unwrap_or(0),
            addr::FOG_VALUE => s.cur_fog = p.first().copied().unwrap_or(0),
            addr::FOG_COLOUR => s.fog_colour = p.first().copied().unwrap_or(0),
            addr::BLEND => p1(&mut s.blend),
            addr::COLOUR_MASK => s.cmask = p.first().copied().unwrap_or(0),
            addr::STENCIL => p1(&mut s.stencil),
            addr::DEPTH_BUF => s.depth_fmt = p.first().copied().unwrap_or(0),
            addr::DEPTH_TEST => {
                // Counted jobs before this word fold into the latch, and sync nodes before it
                // take its value, before it may clear it.
                let sync_waits = self.markers.iter().any(|m| m.release.is_some_and(|r| r.1));
                if sync_waits
                    || self
                        .tiles
                        .as_ref()
                        .is_some_and(TileRender::counting_pending)
                {
                    self.tile_settle(mem);
                }
                let s = &mut self.st;
                s.depth_test = p.first().copied().unwrap_or(0);
                if depth_test::init_occlusion_test::get(s.depth_test) != 0 {
                    s.occlusion = 0;
                }
            }
            addr::POLY_OFFSET => p1(&mut s.poly_offset),
            addr::MODE => s.mode = p.first().copied().unwrap_or(0),
            addr::SCISSOR => p1(&mut s.scissor),
            addr::COLOUR_FORMAT => s.colour_fmt = p.first().copied().unwrap_or(0),
            addr::BACKGROUND => s.background = p.first().copied().unwrap_or(0),
            addr::TEX_ENV => p1(&mut s.tex_env),
            addr::COLOUR_TEST => p1(&mut s.key),
            addr::LOGIC_OP => s.logic = p.first().copied().unwrap_or(0),
            addr::TEX_PARAM => p1(&mut s.tex_param),
            addr::COLOUR_MATRIX => p1(&mut s.cmat),
            addr::CHAIN => {
                s.chain_next = p.first().copied().unwrap_or(s.chain_next);
                s.chain_this = p.get(1).copied().unwrap_or(s.chain_this);
                s.tex_id = p.get(2).copied().unwrap_or(s.tex_id);
            }
            addr::TEX_ID => s.tex_id = p.first().copied().unwrap_or(0),
            addr::WINDOW_PARAMS => p1(&mut s.clip),
            addr::ORIGIN => s.origin = p.first().copied().unwrap_or(0),
            addr::CLIP_ID | addr::FLUSH => {}
            addr::CLEAR | addr::CLEAR_BANK2 => {
                if let Ok(p) = <[u32; 5]>::try_from(p) {
                    if self.gpu_clear(mem, &p) {
                        return;
                    }
                    self.cpu_draw(mem, &mut draw3d::Notes::new(), Kind::Clear { p, bpp: 0 });
                }
            }
            _ => {
                let msg = format!("sgi-cobalt-engine: packet at {a:#x} is not modelled");
                self.unimp(mem, a, &msg);
            }
        }
    }

    /// A write of the geometry run: payload dword `k` of a packet at `a` is
    /// word `a - 1 + k` of draw flags, matrices, viewport and bias.
    fn geometry<M: Memory>(&mut self, mem: &mut M, a: u32, p: &[u32]) {
        let s = &mut self.st;
        let mut past = false;
        for (k, v) in p.iter().enumerate() {
            match a as usize - 1 + k {
                0 => s.xform = *v,
                i @ 1..=16 => s.mvp[i - 1] = *v,
                i @ 17..=25 => s.nmat[i - 17] = *v,
                i @ 26..=31 => s.viewport[i - 26] = *v,
                i @ 32..=33 => s.bias[i - 32] = *v,
                _ => past = true,
            }
        }
        if past {
            let msg =
                "sgi-cobalt-engine: words of a geometry packet past the bias are not modelled";
            self.unimp(mem, 0x9_0000, msg);
        }
    }

    /// A write of the lighting run: payload dword `k` of a packet at `a` is
    /// word `a - 0x029 + k`, the current colour's four words last.
    fn lighting(&mut self, a: u32, inst: u32, p: &[u32]) {
        let s = &mut self.st;
        let first = (a - *addr::LIGHTING.start()) as usize;
        for (k, v) in p.iter().enumerate() {
            match first + k {
                i @ 0..=31 => s.lt[i] = *v,
                i @ 32..=35 => s.cur_colour[i - 32] = *v,
                _ => {}
            }
        }
        // Instance 1 on a diffuse block also sets that side's ambient colour.
        let side = match a {
            addr::DIFFUSE_FRONT => Some((light::word::AMBIENT_FRONT, light::word::DIFFUSE_FRONT)),
            addr::DIFFUSE_BACK => Some((light::word::AMBIENT_BACK, light::word::DIFFUSE_BACK)),
            _ => None,
        };
        if let (1, Some((amb, dif))) = (inst, side) {
            for k in 0..3.min(p.len()) {
                s.lt[amb + k] = s.lt[dif + k];
            }
        }
    }

    fn vertex<M: Memory>(&mut self, mem: &mut M, a: u32, inst: u32, p: &[u32]) {
        let v = parse_vertex(a, inst, p);
        if self.st.route == 0 {
            self.st.route = if self.three_d(&v) { 2 } else { 1 };
        }
        if self.st.route == 2 {
            return self.vertex3(mem, &v);
        }
        let ty = prim_mode::prim_type::get(self.st.prim);
        if self.gpu_faulted() {
            return;
        }
        let (s, t) = v.st.unwrap_or((0, 0));
        let v = [v.x, v.y, s, t];
        match ty {
            prim::POINT => self.draw_2d(mem, Kind::Point2(v)),
            prim::LINE => {
                let n = self.st.nverts as usize;
                self.st.verts[n] = v;
                self.st.nverts += 1;
                if self.st.nverts == 2 {
                    self.st.nverts = 0;
                    let [v0, v1] = [self.st.verts[0], self.st.verts[1]];
                    self.line2(mem, &v0, &v1);
                }
            }
            prim::TRIANGLES if self.transfer() => {
                let n = self.st.nverts as usize;
                self.st.verts[n] = v;
                self.st.nverts += 1;
                if self.st.nverts == 3 {
                    self.st.nverts = 0;
                    let [v0, v1, v2] = [self.st.verts[0], self.st.verts[1], self.st.verts[2]];
                    if self.gpu_xfer_triangle(mem, &[v0, v1, v2]) {
                        return;
                    }
                    let mut notes = draw3d::Notes::new();
                    self.cpu_draw(mem, &mut notes, Kind::XferTri([v0, v1, v2]));
                    self.xfer_notes(mem, notes);
                }
            }
            prim::LINE_STRIP => {
                if self.st.have_last {
                    let last = self.st.last;
                    self.line2(mem, &last, &v);
                }
                self.st.last = v;
                self.st.have_last = true;
            }
            prim::SPANS => {
                let n = self.st.nverts as usize;
                self.st.verts[n] = v;
                self.st.nverts += 1;
                if self.st.nverts == 2 {
                    self.st.nverts = 0;
                    let [v0, v1] = [self.st.verts[0], self.st.verts[1]];
                    self.draw_2d(mem, Kind::Span(v0, v1));
                }
            }
            prim::STRIP | prim::FAN => {
                let n = self.st.nverts as usize;
                self.st.verts[n] = v;
                self.st.nverts += 1;
                if self.st.nverts == 4 {
                    self.st.nverts = 0;
                    let q = self.st.verts;
                    self.draw_2d(mem, Kind::Quad(q));
                    // Each further pair of a strip closes the next quad.
                    if ty == prim::STRIP {
                        self.st.verts[..2].copy_from_slice(&q[2..]);
                        self.st.nverts = 2;
                    }
                }
            }
            _ => {
                let msg = format!("sgi-cobalt-engine: primitive type {ty} is not modelled");
                self.unimp(mem, 0x3_0000 + ty, &msg);
            }
        }
    }

    /// Whether the primitive is a pixel transfer: the texture path with bit 19.
    fn transfer(&self) -> bool {
        self.st.mode & mode::PIXEL_XFER != 0 && self.st.mode & mode::TEXTURE != 0
    }

    fn line2<M: Memory>(&mut self, mem: &mut M, a: &[u32; 4], b: &[u32; 4]) {
        if self.transfer() {
            if self.gpu_xfer_line(mem, a, b) {
                return;
            }
            let mut notes = draw3d::Notes::new();
            self.cpu_draw(mem, &mut notes, Kind::XferLine(*a, *b));
            return self.xfer_notes(mem, notes);
        }
        self.draw_2d(mem, Kind::Line2(*a, *b));
    }

    fn xfer_notes<M: Memory>(&mut self, mem: &mut M, notes: draw3d::Notes) {
        for (key, what) in notes {
            let msg = format!("sgi-cobalt-engine: pixel transfer {what} is not modelled");
            self.unimp(mem, key, &msg);
        }
    }

    /// Whether this vertex starts a 3D primitive; a pixel transfer (mode bit
    /// 19) never does, whatever else its mode word keeps.
    fn three_d(&self, v: &Attr) -> bool {
        let s = &self.st;
        s.mode & mode::PIXEL_XFER == 0
            && (s.xform >> 30 != 0
                || prim_mode::prim_type::get(s.prim) == prim::TRIANGLES
                || s.mode & mode::DEPTH_TEST != 0
                || (s.colour_float != 0 && s.mode & mode::TEXTURE == 0)
                || v.colour.is_some())
    }

    /// Assemble a triangle, line or point from 3D vertices.
    fn vertex3<M: Memory>(&mut self, mem: &mut M, v: &Attr) {
        if !matches!(
            prim_mode::prim_type::get(self.st.prim),
            prim::TRIANGLES | prim::STRIP | prim::FAN
        ) && !self.gpu_sync(mem)
        {
            return;
        }
        let s = &mut self.st;
        let mut notes = draw3d::Notes::new();
        let (rgba, back) = if light::lit(s) {
            light::shade(s, v, &mut notes)
        } else {
            let c = match v.colour {
                Some(c) => draw3d::pack_colour(c),
                None if s.colour_float != 0 => draw3d::pack_colour(s.cur_colour),
                None => s.colour,
            };
            (c, c)
        };
        let w = draw3d::window(s, v, rgba, back);
        let ty = prim_mode::prim_type::get(s.prim);
        let n = s.n3 as usize;
        match ty {
            prim::TRIANGLES | prim::STRIP | prim::FAN => {
                if n < 3 {
                    s.v3[n] = w;
                    s.n3 += 1;
                } else {
                    // A strip slides along, a fan keeps its first vertex.
                    if ty == prim::STRIP {
                        s.v3[0] = s.v3[1];
                    }
                    s.v3[1] = s.v3[2];
                    s.v3[2] = w;
                    s.k3 += 1;
                }
                if s.n3 == 3 {
                    let mut t = s.v3;
                    // Each other triangle of a strip runs the other way.
                    if ty == prim::STRIP && s.k3 & 1 != 0 {
                        t.swap(0, 1);
                    }
                    if ty == prim::TRIANGLES {
                        s.n3 = 0;
                    }
                    self.draw_triangle(mem, &mut notes, &t);
                }
            }
            prim::POINT => {
                draw3d::line_notes(&self.st, &mut notes);
                self.cpu_draw(mem, &mut notes, Kind::Point3(w));
            }
            prim::LINE | prim::LINE_STRIP => {
                if n == 0 {
                    s.v3[0] = w;
                    s.n3 = 1;
                } else {
                    let pair = [s.v3[0], w];
                    // A strip goes on from here, a list of lines starts afresh.
                    (s.v3[0], s.n3) = (w, u32::from(ty == prim::LINE_STRIP));
                    draw3d::line_notes(&self.st, &mut notes);
                    self.cpu_draw(mem, &mut notes, Kind::Line3(pair));
                }
            }
            _ => {
                let msg = format!("sgi-cobalt-engine: primitive type {ty} is not modelled");
                self.unimp(mem, 0x3_0000 + ty, &msg);
            }
        }
        for (key, what) in notes {
            let msg = format!("sgi-cobalt-engine: 3D {what} is not modelled");
            self.unimp(mem, key, &msg);
        }
    }

    /// The CPU's view of a buffer through its 16 MiB aperture window: rows
    /// `APERTURE_PITCH` bytes apart whatever the buffer's own row length,
    /// converted to its tiles. The packet pool, id 0, is a flat run of bytes.
    /// Returns false, and logs once, where the buffer does not back the access.
    pub fn aperture<M: Memory>(
        &mut self,
        mem: &mut M,
        id: usize,
        offset: u64,
        buf: &mut [u8],
        write: bool,
    ) -> bool {
        self.watched(mem, false, |e, w| {
            e.aperture_watched(w, id, offset, buf, write)
        })
    }

    fn aperture_watched<M: Memory>(
        &mut self,
        mem: &mut M,
        id: usize,
        offset: u64,
        buf: &mut [u8],
        write: bool,
    ) -> bool {
        if mem.tracing() {
            self.trace_aperture(mem, id, offset, buf, write);
        }
        let _t = prof::timer(prof::C::ApNs);
        if id == 0 {
            prof::bump(prof::C::ApPoolOps);
        } else if write {
            prof::bump(prof::C::ApWrite);
            prof::add(prof::C::ApWriteBytes, buf.len() as u64);
        } else {
            prof::bump(prof::C::ApRead);
            prof::add(prof::C::ApReadBytes, buf.len() as u64);
        }
        let ok = self.aperture_access(mem, id, offset, buf, write);
        self.note_wide_flat(mem);
        if !ok {
            let msg = format!(
                "sgi-cobalt-engine: aperture window {id} at {offset:#x} is not backed by its buffer"
            );
            self.unimp(mem, 0x4_0000 + id as u32, &msg);
        }
        ok
    }

    fn aperture_access<M: Memory>(
        &self,
        mem: &mut M,
        id: usize,
        offset: u64,
        buf: &mut [u8],
        write: bool,
    ) -> bool {
        match self.st.desc.get(id) {
            Some(&d) => window_access(d, &*self.st.tlb, mem, id, offset, buf, write),
            None => false,
        }
    }
}

/// A CPU access through window `id`, whose descriptor is `desc`, in the table `tlb`.
fn window_access<M: Memory, T: TileTable + ?Sized>(
    desc: u64,
    tlb: &T,
    mem: &mut M,
    id: usize,
    offset: u64,
    buf: &mut [u8],
    write: bool,
) -> bool {
    let Some(desc) = Desc::decode(desc as u32) else {
        return false;
    };
    let surf = Surface::new(desc, tlb, false);
    let mut done = 0;
    while done < buf.len() {
        let at = offset + done as u64;
        let (y, x) = (at / APERTURE_PITCH, at % APERTURE_PITCH);
        let found = if id == 0 {
            surf.locate_offset(at)
        } else {
            u32::try_from(y).ok().and_then(|y| surf.locate(x as u32, y))
        };
        let Some((addr, run)) = found else {
            return false;
        };
        let mut n = (buf.len() - done).min(run as usize);
        if id != 0 {
            n = n.min((APERTURE_PITCH - x) as usize);
        }
        let ok = if write {
            mem.write(addr, &buf[done..done + n])
        } else {
            mem.read(addr, &mut buf[done..done + n])
        };
        if !ok {
            return false;
        }
        done += n;
    }
    true
}

#[cfg(feature = "gpu")]
impl Engine {
    /// Run the open batch: something is about to read or write its pixels.
    /// False once the device has failed: the CPU does not draw in its place.
    fn gpu_sync<M: Memory>(&mut self, mem: &mut M) -> bool {
        self.gpu_sync_for(mem, crate::gpu::Close::Engine)
    }

    fn gpu_sync_for<M: Memory>(&mut self, mem: &mut M, why: crate::gpu::Close) -> bool {
        let failed = self.gpu.as_mut().is_some_and(|g| {
            g.flush_for(mem, why);
            g.fault().is_some()
        });
        self.note_wide_flat(mem);
        !failed
    }

    fn gpu_faulted(&self) -> bool {
        self.gpu.as_ref().is_some_and(|g| g.faulted())
    }

    pub(crate) fn has_gpu(&self) -> bool {
        self.gpu.is_some()
    }

    /// The GPU failure that stopped the engine, if any.
    pub fn gpu_fault(&mut self) -> Option<String> {
        if let Some(why) = self.tiles.as_ref().and_then(TileRender::fault) {
            return Some(why);
        }
        self.gpu.as_mut()?.fault().map(str::to_string)
    }

    /// Record a transfer's primitive for the GPU: false where there is none.
    fn gpu_xfer_triangle<M: Memory>(&mut self, mem: &mut M, t: &[[u32; 4]; 3]) -> bool {
        let Some(g) = self.gpu.as_mut() else {
            return false;
        };
        g.xfer_triangle(&self.st, mem, t);
        let notes = g.take_notes();
        self.held_xfer = true;
        self.xfer_notes(mem, notes);
        true
    }

    /// Record a clear for the GPU; false where there is none.
    fn gpu_clear<M: Memory>(&mut self, mem: &mut M, p: &[u32; 5]) -> bool {
        let Some(g) = self.gpu.as_mut() else {
            return false;
        };
        g.clear(&self.st, mem, p);
        true
    }

    fn gpu_xfer_line<M: Memory>(&mut self, mem: &mut M, a: &[u32; 4], b: &[u32; 4]) -> bool {
        let Some(g) = self.gpu.as_mut() else {
            return false;
        };
        g.xfer_line(&self.st, mem, a, b);
        let notes = g.take_notes();
        self.held_xfer = true;
        self.xfer_notes(mem, notes);
        true
    }

    /// The batch is closed and the nodes it kept are handed back, or queued behind it as markers.
    /// Under a command processor nothing waits: a marker completes when its readback has landed.
    pub(crate) fn gpu_settle<M: Memory>(&mut self, mem: &mut M) {
        if !self.deferring() {
            self.gpu_drain(mem);
            return;
        }
        if self.gpu.is_none() {
            return;
        }
        // Transfers store pixels the guest may read once it has the node back: those nodes are
        // markers, behind the readback the batch gets.
        if std::mem::take(&mut self.held_xfer) {
            let (at, sub) = self.gpu_mark();
            let status = status_of(&self.st);
            for (base, verdict) in std::mem::take(&mut self.held).into_iter().rev() {
                let release = self.link_addr(base).map(|a| (a, false));
                self.markers.push_front(Marker {
                    at,
                    sub,
                    base: Some(base),
                    release,
                    dump: None,
                    cause: 0,
                    status,
                    stamp: (0, 0),
                    walked: 0,
                    latch: verdict,
                });
            }
        }
        let made = self.gpu_made();
        let armed = self.markers.iter().any(|m| m.at > made);
        if let Some(g) = self.gpu.as_mut() {
            g.settle(mem, armed);
        }
        self.note_wide_flat(mem);
        if !self.gpu_faulted() {
            for (base, verdict) in std::mem::take(&mut self.held) {
                self.release(mem, base, verdict);
            }
        }
    }

    /// Close the batch and wait until everything it and the earlier ones stored is in guest RAM,
    /// then hand back what was kept.
    pub(crate) fn gpu_drain<M: Memory>(&mut self, mem: &mut M) {
        if self.gpu_sync_for(mem, crate::gpu::Close::Settle) {
            self.held_xfer = false;
            for (base, verdict) in std::mem::take(&mut self.held) {
                self.release(mem, base, verdict);
            }
            self.complete_ready(mem);
        }
    }

    fn gpu_settle_if_held<M: Memory>(&mut self, mem: &mut M, base: u64) {
        if self.held.iter().any(|h| h.0 == base) {
            self.gpu_settle(mem);
        }
    }

    /// Whether a node run now must wait to be handed back: the batch that draws it is not sent.
    fn gpu_holds(&self) -> bool {
        self.gpu.as_ref().is_some_and(|g| {
            if self.deferring() {
                g.holding()
            } else {
                g.is_open()
            }
        })
    }

    /// What a marker queued now waits for: a readback, or with the lazy write-back a submission.
    fn gpu_mark(&self) -> (u64, u64) {
        self.gpu.as_ref().map_or((0, 0), |g| g.mark())
    }

    fn gpu_submitted(&self) -> u64 {
        self.gpu.as_ref().map_or(0, |g| g.submitted())
    }

    fn gpu_retired(&self) -> u64 {
        self.gpu.as_ref().map_or(0, |g| g.retired())
    }

    fn gpu_made(&self) -> u64 {
        self.gpu.as_ref().map_or(0, |g| g.made())
    }

    /// Readbacks are queued that are not yet written back.
    fn gpu_busy(&self) -> bool {
        self.gpu
            .as_ref()
            .is_some_and(|g| g.made() != g.retired() || g.lazy_in_flight())
    }

    /// Stores of the GPU back end are not in guest RAM yet: a batch records, or a readback is
    /// not queued or not written back.
    pub(crate) fn gpu_unwritten(&self) -> bool {
        self.gpu.as_ref().is_some_and(|g| g.unwritten())
    }

    /// Queue the readback of the stores no marker asked for, so a caller that waits for the engine
    /// finds them in guest RAM. True if it queued one.
    pub(crate) fn drain_gpu<M: Memory>(&mut self, mem: &mut M) -> bool {
        let queue = self.deferring()
            && self.markers.is_empty()
            && self.gpu.as_ref().is_some_and(|g| g.recording() || g.unqueued());
        if queue {
            if let Some(g) = self.gpu.as_mut() {
                g.close(mem, true);
            }
            self.note_wide_flat(mem);
            for (base, verdict) in std::mem::take(&mut self.held) {
                self.release(mem, base, verdict);
            }
        }
        queue
    }

    /// The processor is about to sleep: submit the batch the last stop left open, so the GPU starts
    /// on it and a failure of it is found. True if it did.
    pub(crate) fn gpu_idle<M: Memory>(&mut self, mem: &mut M) -> bool {
        let open = self.deferring() && self.gpu.as_ref().is_some_and(|g| g.recording());
        if open {
            if let Some(g) = self.gpu.as_mut() {
                g.close(mem, false);
            }
            self.note_wide_flat(mem);
        }
        open
    }

    /// Block until the GPU has finished the oldest readback.
    fn gpu_wait(&mut self) {
        if let Some(g) = self.gpu.as_mut() {
            g.wait_oldest();
        }
    }

    /// Write back the readbacks the GPU has finished; whether any were.
    fn gpu_poll<M: Memory + ?Sized>(&mut self, mem: &mut M) -> bool {
        self.gpu.as_mut().is_some_and(|g| g.poll(mem) > 0)
    }

    /// The GPU back end, wherever the draws run.
    pub fn with_gpu<R>(&mut self, f: impl FnOnce(&mut crate::gpu::Gpu3d) -> R) -> Option<R> {
        self.gpu.as_deref_mut().map(f)
    }

    /// The back end takes the triangles the pool would draw: a triangle it declines is drawn
    /// on the CPU in order with its batch, which a pool running beside it would not keep.
    pub fn install_gpu(&mut self, mut g: crate::gpu::Gpu3d) {
        if let Some(m) = &self.map {
            g.share_stale(m.stale());
        }
        self.tiles = None;
        self.gpu = Some(Box::new(g));
    }

    /// The plane Arsenic describes, composed on the GPU into `dst`: see `Gpu3d::compose`.
    pub fn compose<M: Memory>(
        &mut self,
        mem: &mut M,
        plane: &[u32],
        dst: &wgpu::Buffer,
        stride: u32,
    ) -> Result<Option<(u32, u32)>, String> {
        self.gpu_drain(mem);
        match self.gpu.as_mut() {
            Some(g) => g.compose(mem, plane, dst, stride),
            None => Ok(None),
        }
    }

    /// A table entry or descriptor is rewritten: close a batch that reads it.
    fn gpu_table<M: Memory>(&mut self, mem: &mut M, desc: bool, index: usize, off: u64, v: u32) {
        // A packet that points the pool at frames the GPU holds newer, or moves the pool, is a
        // CPU write's twin: write the pixels back before the CPU can touch those frames.
        if self
            .map
            .as_ref()
            .is_some_and(|m| m.stale_tile(off, v) || m.stale_descriptor(off))
        {
            self.gpu_drain(mem);
        }
        if let Some(g) = self.gpu.as_mut() {
            g.table_written();
            if g.uses(desc, index) {
                g.flush_for(mem, crate::gpu::Close::Table);
            }
        }
        self.note_wide_flat(mem);
    }
}

#[cfg(not(feature = "gpu"))]
impl Engine {
    fn gpu_xfer_triangle<M: Memory>(&mut self, _mem: &mut M, _t: &[[u32; 4]; 3]) -> bool {
        false
    }
    fn gpu_xfer_line<M: Memory>(&mut self, _mem: &mut M, _a: &[u32; 4], _b: &[u32; 4]) -> bool {
        false
    }
    fn gpu_clear<M: Memory>(&mut self, _mem: &mut M, _p: &[u32; 5]) -> bool {
        false
    }
    fn gpu_sync<M: Memory>(&mut self, _mem: &mut M) -> bool {
        true
    }
    fn gpu_faulted(&self) -> bool {
        false
    }
    pub(crate) fn has_gpu(&self) -> bool {
        false
    }
    pub fn gpu_fault(&mut self) -> Option<String> {
        self.tiles.as_ref()?.fault()
    }
    pub(crate) fn gpu_settle<M: Memory>(&mut self, _mem: &mut M) {}
    fn gpu_settle_if_held<M: Memory>(&mut self, _mem: &mut M, _base: u64) {}
    fn gpu_mark(&self) -> (u64, u64) {
        (0, 0)
    }
    fn gpu_submitted(&self) -> u64 {
        0
    }
    fn gpu_retired(&self) -> u64 {
        0
    }
    fn gpu_busy(&self) -> bool {
        false
    }
    fn gpu_poll<M: Memory + ?Sized>(&mut self, _mem: &mut M) -> bool {
        false
    }
    pub(crate) fn gpu_unwritten(&self) -> bool {
        false
    }
    pub(crate) fn drain_gpu<M: Memory>(&mut self, _mem: &mut M) -> bool {
        false
    }
    fn gpu_wait(&mut self) {}
    pub(crate) fn gpu_idle<M: Memory>(&mut self, _mem: &mut M) -> bool {
        false
    }
    fn gpu_table<M: Memory>(
        &mut self,
        _mem: &mut M,
        _desc: bool,
        _index: usize,
        _off: u64,
        _v: u32,
    ) {
    }
}

fn set_half(e: &mut u64, off: u64, v: u32) {
    if off & 4 == 0 {
        *e = (*e & !0xffff_ffff) | u64::from(v);
    } else {
        *e = (*e & 0xffff_ffff) | (u64::from(v) << 32);
    }
}

/// A vertex packet's payload by its instance mask: colour, normal, w, then x
/// and y, z for port B, and the texture coordinate last.
fn parse_vertex(a: u32, inst: u32, p: &[u32]) -> Attr {
    let mut k = 0;
    let mut take = |n: usize| {
        k += n;
        &p[k - n..k]
    };
    let colour = (inst & 2 != 0).then(|| <[u32; 4]>::try_from(take(4)).unwrap_or_default());
    let normal = (inst & 4 != 0).then(|| <[u32; 3]>::try_from(take(3)).unwrap_or_default());
    let w = (inst & 16 != 0).then(|| take(1)[0]);
    let [x, y] = take(2) else { unreachable!() };
    let z = (a == addr::PORT_B).then(|| take(1)[0]);
    let st = if inst & 8 != 0 {
        let t = take(2);
        Some((t[0], t[1]))
    } else {
        None
    };
    Attr {
        x: *x,
        y: *y,
        z,
        w,
        colour,
        normal,
        st,
    }
}

/// Payload dwords of the packet a header opens.
fn packet_len(h: u32) -> usize {
    let (a, inst) = (h >> 21, h & 0x1f);
    if a >= 0x600 {
        (h & 0xffff) as usize
    } else if a == addr::PORT_A || a == addr::PORT_B {
        vertex_len(a, inst)
    } else {
        ((h >> 5) & 0x7f) as usize
    }
}

/// Payload dwords of a vertex packet: the header's count does not give it.
fn vertex_len(a: u32, inst: u32) -> usize {
    let mut n = 2;
    if a == addr::PORT_B {
        n += 1;
    }
    if inst & 2 != 0 {
        n += 4;
    }
    if inst & 4 != 0 {
        n += 3;
    }
    if inst & 16 != 0 {
        n += 1;
    }
    if inst & 8 != 0 {
        n += 2;
    }
    n
}

// SPDX-License-Identifier: BSD-3-Clause
//! Surfaces and textures in system memory. A draw that reaches them runs alone: a dry run of it
//! finds the pages it touches, they are read, it runs, and the words it stored are written back.

use std::collections::BTreeMap;
use std::sync::Arc;

use super::{texture, vertex, GpuContext, WgpuBackend};
use crate::backend::{Failure, Prims};
use crate::mc::{SystemBus, SystemReport, SYSTEM};
use crate::pipeline::Config;
use crate::shader::vertex::VertexState;

const PAGE: usize = 4096;
/// Bitmap words of one page, a bit a word.
const MARKS: usize = PAGE / 4 / 32;
/// A page's record: 0 if valid, else 1 and the refused accesses; the lowest of each kind,
/// as `offset << 4 | width`.
const RECORD: usize = 4;
/// Dry runs of one draw: one for each level of lookups that depend on an earlier one, and spares.
const ROUNDS: u32 = 8;

/// The system pages a kernel may reach, as `rop.wgsl` binds them.
pub(super) struct Bound {
    words: wgpu::Buffer,
    table: wgpu::Buffer,
    /// The first page the table covers, the byte after the window's end, and the pages it has room
    /// for.
    state: [u32; 3],
    probe: bool,
}

impl Bound {
    pub(super) fn buffers(&self) -> [&wgpu::Buffer; 2] {
        [&self.words, &self.table]
    }

    pub(super) fn words(&self) -> [u32; 3] {
        self.state
    }

    pub(super) fn probe(&self) -> bool {
        self.probe
    }
}

/// A page read for the draw.
struct Page {
    /// Its index from the table's first page.
    index: u32,
    data: Vec<u8>,
    valid: bool,
}

/// The pages a draw can reach, from its surfaces and textures.
#[derive(Debug)]
struct Range {
    first: u32,
    pages: u32,
    /// The byte after the AGP window, saturated to 32 bits.
    end: u32,
}

impl Range {
    fn of(cfg: &Config, rows: u32) -> Result<Range, Failure> {
        let no = |why: &str| Failure::Unsupported(why.into());
        let (_, last) = cfg
            .mc
            .window()
            .ok_or_else(|| no("system memory and no AGP window"))?;
        let end = (last + 1).min(u64::from(u32::MAX));
        let mut span: Option<(u64, u64)> = None;
        let mut add = |a: u64, b: u64| {
            let (lo, hi) = span.unwrap_or((a, b));
            span = Some((lo.min(a), hi.max(b)));
        };
        let targets = [
            Some((cfg.color.offset, cfg.color.layout)),
            cfg.depth.as_ref().map(|d| (d.offset, d.layout)),
            cfg.cb_clear.as_ref().map(|z| (z.offset, z.layout)),
        ];
        for (at, l) in targets.into_iter().flatten() {
            if at & SYSTEM != 0 {
                let rows = u64::from(rows.next_multiple_of(l.unit().1));
                let len = rows * u64::from(l.pitch()) * u64::from(l.bytes());
                let bus = at & !SYSTEM;
                add(bus, (bus + len).min(end));
            }
        }
        for t in cfg.tex.iter().flatten().filter(|t| t.enabled) {
            if t.offset & SYSTEM != 0 {
                let bus = t.offset & !SYSTEM;
                let (_, stop) = texture::extent(t);
                let stop = stop * PAGE as u64 - SYSTEM;
                if stop > end.next_multiple_of(PAGE as u64) {
                    return Err(no("a texture past the AGP window"));
                }
                add(bus, stop.min(end));
            }
        }
        let (lo, hi) = span.ok_or_else(|| no("no surface in system memory"))?;
        let first = (lo / PAGE as u64) as u32;
        let stop = hi.max(lo).div_ceil(PAGE as u64) as u32;
        Ok(Range {
            first,
            pages: stop - first,
            end: end as u32,
        })
    }
}

fn le(words: &[u32]) -> Vec<u8> {
    words.iter().flat_map(|w| w.to_le_bytes()).collect()
}

fn words(bytes: &[u8]) -> Vec<u32> {
    let word = |w: &[u8]| u32::from_le_bytes([w[0], w[1], w[2], w[3]]);
    bytes.chunks_exact(4).map(word).collect()
}

/// Where the parts of the table start, as `rop.wgsl` computes them.
#[derive(Clone, Copy)]
struct Parts {
    wanted: usize,
    records: usize,
    marks: usize,
    len: usize,
}

impl Parts {
    fn new(pages: u32, room: usize) -> Parts {
        let wanted = 2 + pages as usize;
        let records = wanted + (pages as usize).div_ceil(32);
        let marks = records + RECORD * room;
        Parts {
            wanted,
            records,
            marks,
            len: marks + MARKS * room,
        }
    }
}

impl GpuContext {
    /// The buffers over `loaded`, ready for one run of the draw.
    fn bind_pages(&self, range: &Range, loaded: &[Page], probe: bool) -> Result<Bound, Failure> {
        use wgpu::BufferUsages as U;
        let room = loaded.len().max(1);
        let parts = Parts::new(range.pages, room);
        let limit = self
            .gpu
            .caps
            .max_storage_binding
            .min(self.gpu.caps.max_buffer);
        if (room * PAGE) as u64 > limit || (parts.len * 4) as u64 > limit {
            return Err(Failure::Unsupported(
                "a draw that reaches more system memory than a binding holds".into(),
            ));
        }
        let mut table = vec![0u32; parts.len];
        table[0] = range.pages;
        let mut data = vec![0u8; room * PAGE];
        for (slot, p) in loaded.iter().enumerate() {
            table[2 + p.index as usize] = slot as u32 + 1;
            let r = &mut table[parts.records + RECORD * slot..][..RECORD];
            r.copy_from_slice(&[u32::from(!p.valid), u32::MAX, u32::MAX, u32::MAX]);
            data[slot * PAGE..][..PAGE].copy_from_slice(&p.data);
        }
        let make = |label, bytes: &[u8]| {
            let usage = U::STORAGE | U::COPY_SRC | U::COPY_DST;
            let b = self.gpu.buffer(label, bytes.len() as u64, usage);
            self.gpu.write(&b, 0, bytes);
            b
        };
        Ok(Bound {
            words: make("r300 system pages", &data),
            table: make("r300 system table", &le(&table)),
            state: [range.first, range.end, room as u32],
            probe,
        })
    }

    fn read_table(&self, b: &Bound, from: usize, len: usize) -> Result<Vec<u32>, Failure> {
        Ok(words(&self.read_bytes(&b.table, from * 4, len * 4)?))
    }

    fn read_bytes(&self, b: &wgpu::Buffer, from: usize, len: usize) -> Result<Vec<u8>, Failure> {
        let mut got = vec![0; len];
        self.read_bounded(b, from as u64, &mut got)?;
        Ok(got)
    }
}

fn set_bits(map: &[u32]) -> impl Iterator<Item = usize> + '_ {
    map.iter().enumerate().flat_map(|(i, &w)| {
        (0..32)
            .filter(move |b| w >> b & 1 != 0)
            .map(move |b| 32 * i + b)
    })
}

/// The bus address of the table's page `index`.
fn page_at(range: &Range, index: u32) -> u64 {
    u64::from(range.first + index) * PAGE as u64
}

impl WgpuBackend {
    /// One draw that reaches system memory, from the pages it touches to its stores on the bus.
    pub(super) fn system_draw(
        &mut self,
        cfg: &Config,
        states: &[VertexState],
        prims: Prims,
        clip: (i32, i32, i32, i32),
        bus: &dyn SystemBus,
    ) -> Result<SystemReport, Failure> {
        let range = Range::of(cfg, u32::try_from(clip.3 + 1).unwrap_or(0))?;
        let program = Self::program(&mut self.programs, &cfg.vprog);
        let done = self.run_system(cfg, &program, states, prims, clip, bus, &range);
        self.board.set_system(None);
        done
    }

    /// Take all of a draw with nothing else in flight, waiting for room as often as it asks.
    fn record_alone(
        &mut self,
        cfg: &Config,
        program: &Arc<vertex::Program>,
        states: &[VertexState],
        prims: Prims,
        clip: (i32, i32, i32, i32),
    ) -> Result<(), Failure> {
        while !self
            .batch
            .draw(&self.ctx, &self.board, program, cfg, states, prims, clip)?
        {
            self.batch.retire(&self.ctx, Some(self.batch.newest()))?;
        }
        Ok(())
    }

    #[allow(clippy::too_many_arguments)]
    fn run_system(
        &mut self,
        cfg: &Config,
        program: &Arc<vertex::Program>,
        states: &[VertexState],
        prims: Prims,
        clip: (i32, i32, i32, i32),
        bus: &dyn SystemBus,
        range: &Range,
    ) -> Result<SystemReport, Failure> {
        let mut loaded: Vec<Page> = Vec::new();
        let mut have = BTreeMap::new();
        let mut round = 0;
        loop {
            let bound = self.ctx.bind_pages(range, &loaded, true)?;
            self.board.set_system(Some(bound));
            self.record_alone(cfg, program, states, prims, clip)?;
            // The dry run's counts are not the draw's.
            self.batch.retire(&self.ctx, Some(self.batch.newest()))?;
            let bound = self.board.system().expect("set above");
            let parts = Parts::new(range.pages, loaded.len().max(1));
            let head = self.ctx.read_table(bound, 1, 1)?;
            let wanted = self
                .ctx
                .read_table(bound, parts.wanted, parts.records - parts.wanted)?;
            let before = loaded.len();
            for index in set_bits(&wanted).map(|i| i as u32) {
                have.entry(index).or_insert_with(|| {
                    let mut data = vec![0; PAGE];
                    // An entry that is not valid is not read: the fragments that reach it decide.
                    let at = page_at(range, index);
                    let valid = bus.valid(at) && bus.read(at, &mut data);
                    if !valid {
                        data.fill(0);
                    }
                    loaded.push(Page { index, data, valid });
                });
            }
            // A lookup that missed a page hid what depended on it.
            if head[0] & 1 == 0 || loaded.len() == before {
                break;
            }
            round += 1;
            if round == ROUNDS {
                return Err(Failure::Unsupported(
                    "texture lookups that depend on each other too deeply".into(),
                ));
            }
        }

        let bound = self.ctx.bind_pages(range, &loaded, false)?;
        self.board.set_system(Some(bound));
        self.record_alone(cfg, program, states, prims, clip)?;
        self.batch.submit(&self.ctx)?;
        let bound = self.board.system().expect("set above");
        let parts = Parts::new(range.pages, loaded.len().max(1));
        if self.ctx.read_table(bound, 1, 1)?[0] & 2 != 0 {
            return Err(Failure::Device(
                "a draw reached a system page its dry run did not".into(),
            ));
        }
        if loaded.is_empty() {
            return Ok(SystemReport::default());
        }
        let records = self
            .ctx
            .read_table(bound, parts.records, RECORD * loaded.len())?;
        let marks = self
            .ctx
            .read_table(bound, parts.marks, MARKS * loaded.len())?;
        let data = self.ctx.read_bytes(&bound.words, 0, loaded.len() * PAGE)?;

        let mut report = SystemReport::default();
        let mut refused = false;
        'pages: for (slot, page) in loaded.iter().enumerate() {
            let at = page_at(range, page.index);
            if !page.valid {
                let r = &records[RECORD * slot..][..RECORD];
                let hit = |o: u32| (o != u32::MAX).then(|| at + u64::from(o >> 4));
                report.pixels.extend(hit(r[1]).map(|a| (a, false)));
                report.pixels.extend(hit(r[2]).map(|a| (a, true)));
                // The CPU engine notes one refused texel of a run of fragments; one a draw will do.
                if report.texels.is_empty() {
                    report.texels.extend(hit(r[3]));
                }
                continue;
            }
            let marks = &marks[MARKS * slot..][..MARKS];
            let mut stored = set_bits(marks).peekable();
            while let Some(w) = stored.next() {
                let mut end = w + 1;
                while stored.next_if_eq(&end).is_some() {
                    end += 1;
                }
                let run = &data[slot * PAGE + 4 * w..slot * PAGE + 4 * end];
                if !bus.write(at + 4 * w as u64, run) {
                    refused = true;
                    break 'pages;
                }
            }
        }
        // After the stores, so that a bridge's error interrupt never precedes them.
        latch_refused(range, &loaded, &records, bus);
        if refused {
            return Err(Failure::Unsupported(
                "a write-back the bus refused on a page it let be read".into(),
            ));
        }
        Ok(report)
    }
}

/// Make the refused accesses the fragments made, so the bridge latches them: its first error,
/// and its repeated error from the second on.
fn latch_refused(range: &Range, loaded: &[Page], records: &[u32], bus: &dyn SystemBus) {
    let mut count = 0u32;
    let mut first = None;
    for (slot, page) in loaded.iter().enumerate().filter(|(_, p)| !p.valid) {
        let r = &records[RECORD * slot..][..RECORD];
        count = count.saturating_add(r[0].saturating_sub(1));
        let at = r[1..].iter().min().copied().filter(|&o| o != u32::MAX);
        first = first.or(at.map(|o| {
            let at = page_at(range, page.index) + u64::from(o >> 4);
            (at, (o & 15) as usize)
        }));
    }
    // The width and alignment of the access decide how many pieces the bus splits it into.
    for _ in 0..count.min(2) {
        let (at, width) = first.expect("a counted access has an offset");
        let _ = bus.read(at, &mut [0; 8][..width]);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn set_bits_and_the_table_parts_match_the_kernel() {
        assert_eq!(
            set_bits(&[1 << 31, 0b101]).collect::<Vec<_>>(),
            [31, 32, 34]
        );
        // rop.wgsl: 2 + n, then (n + 31) / 32 words, then 4 per page of room.
        let p = Parts::new(33, 2);
        assert_eq!((p.wanted, p.records, p.marks, p.len), (35, 37, 45, 45 + 64));
    }
}

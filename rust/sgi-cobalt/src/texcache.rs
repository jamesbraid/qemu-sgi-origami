// SPDX-License-Identifier: BSD-3-Clause
//! Decoded texture levels, so a texel is an array lookup. A copy goes stale at an engine store to
//! its pages and is compared with the guest's bytes at its first use in each engine call.

use std::collections::HashMap;
use std::hash::{BuildHasherDefault, Hasher};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};

use crate::draw::read_span;
use crate::mem::{LogKind, Memory};
use crate::pixel::{texel_to_rgba, Depth};
use crate::surface::Surface;
use crate::texture::classed;

const PAGE_SHIFT: u32 = 12;
/// Decoded and raw bytes the cache holds before it starts over.
const BUDGET: usize = 192 << 20;
/// Texels in the largest level kept: a call that reads a bigger one pays for all of it however
/// few texels it samples, so it is read texel by texel instead.
const MAX_TEXELS: u32 = 1 << 20;

/// A level to decode: `w` by `h` texels from row `row0` of the surface.
pub struct LevelSpec<'a> {
    pub surf: &'a Surface<'a>,
    pub row0: u32,
    pub w: u32,
    pub h: u32,
    pub ty: u32,
    pub depth: Depth,
    pub class: u32,
}

/// A decoded level: colour bytes as the sampler uses them, row by row.
pub struct Level {
    pub w: u32,
    texels: Vec<[u8; 4]>,
    /// The engine stored to a page the level was read from.
    stale: AtomicBool,
}

impl Level {
    #[inline]
    pub fn texel(&self, x: u32, y: u32) -> [u8; 4] {
        self.texels[(y * self.w + x) as usize]
    }

    #[inline]
    pub(crate) fn texels(&self) -> &[[u8; 4]] {
        &self.texels
    }

    #[inline]
    pub fn is_stale(&self) -> bool {
        self.stale.load(Ordering::Relaxed)
    }
}

/// What a level was decoded for: equal keys read the same bytes the same way.
#[derive(PartialEq, Eq)]
struct Key {
    shape: [u32; 9],
    tiles: Vec<u64>,
}

struct Entry {
    key: Key,
    level: Arc<Level>,
    /// The guest bytes the level was decoded from.
    raw: Vec<u8>,
    /// The call the bytes were last compared in; 0 once stale.
    epoch: u64,
    /// Page ranges (first, end) of the tiles.
    pages: Vec<(u64, u64)>,
}

/// Hashes a page number, which is already spread out.
#[derive(Default)]
struct PageHash(u64);

impl Hasher for PageHash {
    fn finish(&self) -> u64 {
        self.0
    }

    fn write(&mut self, bytes: &[u8]) {
        bytes.iter().for_each(|&b| self.write_u64(u64::from(b)));
    }

    fn write_u64(&mut self, i: u64) {
        self.0 = (self.0 ^ i).wrapping_mul(0x9e37_79b9_7f4a_7c15);
    }
}

pub struct TexCache {
    epoch: u64,
    entries: HashMap<u64, Entry>,
    bytes: usize,
    /// One bit for each page some entry reads.
    tracked: Vec<u64>,
    /// The entries that read each page, so a store finds them without a walk of all of them.
    readers: HashMap<u64, Vec<u64>, BuildHasherDefault<PageHash>>,
    pub(crate) off: bool,
    pub(crate) max_texels: u32,
}

impl Default for TexCache {
    fn default() -> TexCache {
        TexCache {
            epoch: 0,
            entries: HashMap::new(),
            bytes: 0,
            tracked: Vec::new(),
            readers: HashMap::default(),
            off: false,
            max_texels: MAX_TEXELS,
        }
    }
}

fn hash(shape: &[u32], tiles: &[u64]) -> u64 {
    let mix = |h: u64, v: u64| (h ^ v).wrapping_mul(0x100_0000_01b3);
    let h = shape
        .iter()
        .fold(0xcbf2_9ce4_8422_2325, |h, &v| mix(h, v.into()));
    tiles.iter().fold(h, |h, &v| mix(h, v))
}

impl TexCache {
    /// An engine call begins: the guest may have stored since the last one.
    pub fn begin(&mut self) {
        self.epoch += 1;
    }

    #[cfg(test)]
    pub(crate) fn epoch(&self) -> u64 {
        self.epoch
    }

    fn is_tracked(&self, page: u64) -> bool {
        self.tracked
            .get((page / 64) as usize)
            .is_some_and(|w| w >> (page % 64) & 1 != 0)
    }

    /// The engine stored `len` bytes at `addr`.
    #[inline]
    pub fn written(&mut self, addr: u64, len: usize) {
        if self.entries.is_empty() || len == 0 {
            return;
        }
        let (p0, p1) = (addr >> PAGE_SHIFT, (addr + len as u64 - 1) >> PAGE_SHIFT);
        if (p0..=p1).any(|p| self.is_tracked(p)) {
            self.mark_stale(p0, p1);
        }
    }

    fn mark_stale(&mut self, p0: u64, p1: u64) {
        for p in p0..=p1 {
            for id in self.readers.get(&p).into_iter().flatten() {
                if let Some(e) = self.entries.get_mut(id) {
                    e.level.stale.store(true, Ordering::Relaxed);
                    e.epoch = 0;
                }
            }
        }
    }

    fn clear(&mut self) {
        for e in self.entries.values() {
            e.level.stale.store(true, Ordering::Relaxed);
        }
        self.entries.clear();
        self.readers.clear();
        self.tracked.clear();
        self.bytes = 0;
    }

    /// Entry `id` no longer reads `pages`.
    fn forget(&mut self, id: u64, pages: &[(u64, u64)]) {
        for &(a, b) in pages {
            for p in a..b {
                if let Some(ids) = self.readers.get_mut(&p) {
                    ids.retain(|&i| i != id);
                    if ids.is_empty() {
                        self.readers.remove(&p);
                    }
                }
            }
        }
    }

    /// The level decoded, or None where a texel is not backed.
    pub fn level<M: Memory + ?Sized>(
        &mut self,
        mem: &mut M,
        s: &LevelSpec<'_>,
    ) -> Option<Arc<Level>> {
        if self.off || u64::from(s.w) * u64::from(s.h) > u64::from(self.max_texels) {
            return None;
        }
        let n = s.depth.bytes() as u32;
        let fp = s.surf.footprint(s.w * n, s.row0 + s.h)?;
        let shape = [
            fp.layout[0],
            fp.layout[1],
            fp.layout[2],
            s.row0,
            s.w,
            s.h,
            s.ty,
            n,
            s.class,
        ];
        let id = hash(&shape, fp.tiles);
        let same = |e: &Entry| e.key.shape == shape && e.key.tiles == fp.tiles;
        if let Some(e) = self.entries.get(&id).filter(|e| same(e)) {
            if e.epoch == self.epoch {
                return Some(e.level.clone());
            }
        }
        let _t = crate::prof::timer(crate::prof::C::TexNs);
        let mut raw = vec![0u8; (s.w * s.h * n) as usize];
        let known = self.entries.get_mut(&id).filter(|e| same(e));
        if let Some(e) = known {
            crate::prof::bump(crate::prof::C::TexRecheck);
            // Same pages: read them again, and keep the decode if they hold the same bytes.
            if !read_rows(mem, s, n, &mut raw) {
                return None;
            }
            if raw == e.raw {
                e.epoch = self.epoch;
                e.level.stale.store(false, Ordering::Relaxed);
                return Some(e.level.clone());
            }
        } else if !read_rows(mem, s, n, &mut raw) {
            return None;
        }
        crate::prof::bump(crate::prof::C::TexMiss);
        let texels = decode(s, n, &raw)?;
        let size = raw.len() + texels.len() * 4;
        if size > BUDGET {
            return None;
        }
        if self.bytes + size > BUDGET {
            self.clear();
        }
        if let Some(old) = self.entries.remove(&id) {
            old.level.stale.store(true, Ordering::Relaxed);
            self.bytes -= old.raw.len() + old.level.texels.len() * 4;
            self.forget(id, &old.pages);
        }
        let tile_pages = u64::from(fp.layout[2]) >> PAGE_SHIFT;
        let pages: Vec<(u64, u64)> = fp
            .tiles
            .iter()
            .map(|t| {
                let first = t & 0xff_ffff;
                (first, first + tile_pages)
            })
            .collect();
        for &(a, b) in &pages {
            let need = (b as usize).div_ceil(64);
            if self.tracked.len() < need {
                self.tracked.resize(need, 0);
            }
            for p in a..b {
                self.tracked[(p / 64) as usize] |= 1 << (p % 64);
                let ids = self.readers.entry(p).or_default();
                if !ids.contains(&id) {
                    ids.push(id);
                }
            }
        }
        let level = Arc::new(Level {
            w: s.w,
            texels,
            stale: AtomicBool::new(false),
        });
        self.bytes += size;
        self.entries.insert(
            id,
            Entry {
                key: Key {
                    shape,
                    tiles: fp.tiles.to_vec(),
                },
                level: level.clone(),
                raw,
                epoch: self.epoch,
                pages,
            },
        );
        Some(level)
    }
}

/// The level's bytes, row by row; false where a row is not backed.
fn read_rows<M: Memory + ?Sized>(mem: &mut M, s: &LevelSpec<'_>, n: u32, raw: &mut [u8]) -> bool {
    let row = (s.w * n) as usize;
    raw.chunks_exact_mut(row)
        .enumerate()
        .all(|(y, buf)| read_span(mem, s.surf, 0, s.row0 + y as u32, buf))
}

fn decode(s: &LevelSpec<'_>, n: u32, raw: &[u8]) -> Option<Vec<[u8; 4]>> {
    raw.chunks_exact(n as usize)
        .map(|b| texel_to_rgba(s.ty, s.depth.load(b)).map(|c| classed(c, s.class)))
        .collect()
}

/// Guest memory as the engine sees it during one call, with the stores
/// reported to the cache and the cache offered to the sampler.
pub struct Watch<'a, M: Memory + ?Sized> {
    mem: &'a mut M,
    cache: CacheRef<'a>,
}

/// The cache the engine owns, or the one its tile pool's workers share.
enum CacheRef<'a> {
    Own(&'a mut TexCache),
    Shared(&'a Mutex<TexCache>),
}

impl<'a, M: Memory + ?Sized> Watch<'a, M> {
    pub fn new(mem: &'a mut M, cache: &'a mut TexCache) -> Watch<'a, M> {
        cache.begin();
        Watch {
            mem,
            cache: CacheRef::Own(cache),
        }
    }

    /// A call over the cache the tile pool's workers share.
    pub fn shared(mem: &'a mut M, cache: &'a Mutex<TexCache>) -> Watch<'a, M> {
        Watch {
            mem,
            cache: CacheRef::Shared(cache),
        }
    }

    /// The same call goes on: the cache keeps the epoch it has.
    pub fn resumed(mem: &'a mut M, cache: &'a mut TexCache) -> Watch<'a, M> {
        Watch {
            mem,
            cache: CacheRef::Own(cache),
        }
    }

    fn written(&mut self, addr: u64, len: usize) {
        match &mut self.cache {
            CacheRef::Own(c) => c.written(addr, len),
            CacheRef::Shared(c) => lock(c).written(addr, len),
        }
    }
}

impl<M: Memory + ?Sized> Memory for Watch<'_, M> {
    #[inline]
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> bool {
        self.mem.read(addr, buf)
    }

    #[inline]
    fn write(&mut self, addr: u64, data: &[u8]) -> bool {
        match &mut self.cache {
            CacheRef::Own(c) => c.written(addr, data.len()),
            CacheRef::Shared(c) => lock(c).written(addr, data.len()),
        }
        self.mem.write(addr, data)
    }

    fn lend(&mut self, addr: u64, len: usize, write: bool) -> Option<*mut u8> {
        if write {
            match &mut self.cache {
                CacheRef::Own(c) => c.written(addr, len),
                CacheRef::Shared(c) => lock(c).written(addr, len),
            }
        }
        self.mem.lend(addr, len, write)
    }

    fn lent_written(&mut self, addr: u64, len: usize) {
        self.mem.lent_written(addr, len);
    }

    fn unlend(&mut self) {
        self.mem.unlend();
    }

    fn write_runs(&mut self, base: u64, data: &[u8], runs: &[(usize, usize)]) -> bool {
        if let (Some(first), Some(last)) = (runs.first(), runs.last()) {
            self.written(base + first.0 as u64, last.1 - first.0);
        }
        self.mem.write_runs(base, data, runs)
    }

    fn write_diff(&mut self, base: u64, was: &[u8], now: &[u8]) -> Option<u64> {
        let n = self.mem.write_diff(base, was, now)?;
        if n > 0 {
            self.written(base, now.len());
        }
        Some(n)
    }

    fn log(&mut self, kind: LogKind, msg: &str) {
        self.mem.log(kind, msg);
    }

    fn tracing(&self) -> bool {
        self.mem.tracing()
    }

    fn trace(&mut self, line: &str) {
        self.mem.trace(line);
    }

    fn texture_level(&mut self, spec: &LevelSpec<'_>) -> Option<Arc<Level>> {
        match &mut self.cache {
            CacheRef::Own(c) => c.level(self.mem, spec),
            CacheRef::Shared(c) => lock(c).level(self.mem, spec),
        }
    }

    fn tile_ram(&mut self) -> Option<Arc<dyn crate::mem::TileRam>> {
        self.mem.tile_ram()
    }
}

pub(crate) fn lock<T>(m: &Mutex<T>) -> std::sync::MutexGuard<'_, T> {
    m.lock().unwrap_or_else(|e| e.into_inner())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::regs::TLB_ENTRIES;
    use crate::surface::Desc;

    struct Flat(Vec<u8>);

    impl Memory for Flat {
        fn read(&mut self, addr: u64, buf: &mut [u8]) -> bool {
            let at = addr as usize;
            self.0
                .get(at..at + buf.len())
                .map(|s| buf.copy_from_slice(s))
                .is_some()
        }

        fn write(&mut self, addr: u64, data: &[u8]) -> bool {
            let at = addr as usize;
            self.0
                .get_mut(at..at + data.len())
                .map(|s| s.copy_from_slice(data))
                .is_some()
        }

        fn log(&mut self, _: LogKind, _: &str) {}
    }

    /// A 4 by 4 texture of 32-bit texels in one 4 KB tile at slot `slot`.
    fn tlb(slot: usize, pfn: u64) -> Box<[u64; TLB_ENTRIES]> {
        let mut t = Box::new([0; TLB_ENTRIES]);
        t[slot] = pfn;
        t
    }

    fn level(c: &mut TexCache, m: &mut Flat, t: &[u64; TLB_ENTRIES]) -> Option<Arc<Level>> {
        level_h(c, m, t, 4)
    }

    fn level_h(
        c: &mut TexCache,
        m: &mut Flat,
        t: &[u64; TLB_ENTRIES],
        h: u32,
    ) -> Option<Arc<Level>> {
        let desc = Desc::decode(3 << 21 | 1 << 14).unwrap();
        let surf = Surface::new(desc, t, false);
        let spec = LevelSpec {
            surf: &surf,
            row0: 0,
            w: 4,
            h,
            ty: 4,
            depth: Depth::B32,
            class: 1,
        };
        c.level(m, &spec)
    }

    /// Memory of four pages, each texel's bytes `page * 16 + 1`.
    fn pages() -> Flat {
        let mut m = Flat(vec![0; 4 * 4096]);
        for (p, page) in m.0.chunks_mut(4096).enumerate() {
            page.fill(p as u8 * 16 + 1);
        }
        m
    }

    #[test]
    fn two_tile_tables_in_one_call_give_two_levels() {
        let (mut c, mut m) = (TexCache::default(), pages());
        c.begin();
        let a = level(&mut c, &mut m, &tlb(3, 1)).unwrap();
        let b = level(&mut c, &mut m, &tlb(3, 2)).unwrap();
        assert_eq!(a.texel(0, 0), [0x11; 4]);
        assert_eq!(b.texel(0, 0), [0x21; 4]);
    }

    #[test]
    fn an_engine_store_to_a_page_makes_the_level_stale_and_it_is_decoded_again() {
        let (mut c, mut m) = (TexCache::default(), pages());
        let t = tlb(3, 1);
        c.begin();
        let old = level(&mut c, &mut m, &t).unwrap();
        m.write(4096 + 8, &[0x77; 4]);
        c.written(4096 + 8, 4);
        assert!(old.is_stale());
        let new = level(&mut c, &mut m, &t).unwrap();
        assert_eq!(new.texel(2, 0), [0x77; 4]);
        // A store elsewhere leaves it alone.
        c.written(0, 4096);
        assert!(!new.is_stale());
    }

    #[test]
    fn a_store_to_a_later_tile_of_the_level_makes_it_stale() {
        let (mut c, mut m) = (TexCache::default(), pages());
        let mut t = tlb(3, 1);
        t[4] = 2;
        c.begin();
        // 40 rows of 128 bytes cover two 4 KB tiles.
        let old = level_h(&mut c, &mut m, &t, 40).unwrap();
        c.written(2 * 4096 + 100, 4);
        assert!(old.is_stale());
    }

    #[test]
    fn a_level_decoded_again_is_listed_once_for_each_page() {
        let (mut c, mut m) = (TexCache::default(), pages());
        let t = tlb(3, 1);
        c.begin();
        level(&mut c, &mut m, &t).unwrap();
        m.write(4096, &[9; 4]);
        c.written(4096, 4);
        level(&mut c, &mut m, &t).unwrap();
        assert_eq!(c.readers.values().map(Vec::len).collect::<Vec<_>>(), [1]);
        assert_eq!(c.readers.len(), 1);
    }

    #[test]
    fn a_guest_store_between_calls_is_seen_at_the_next_use() {
        let (mut c, mut m) = (TexCache::default(), pages());
        let t = tlb(3, 1);
        c.begin();
        level(&mut c, &mut m, &t).unwrap();
        m.0[4096 + 12] = 0x55;
        // Same call: the cached copy stands.
        assert_eq!(level(&mut c, &mut m, &t).unwrap().texel(3, 0), [0x11; 4]);
        c.begin();
        assert_eq!(
            level(&mut c, &mut m, &t).unwrap().texel(3, 0),
            [0x11, 0x11, 0x11, 0x55]
        );
    }

    #[test]
    fn a_level_over_the_texel_limit_is_read_texel_by_texel() {
        let (mut c, mut m) = (TexCache::default(), pages());
        c.begin();
        c.max_texels = 15;
        assert!(level(&mut c, &mut m, &tlb(3, 1)).is_none());
        c.max_texels = 16;
        assert!(level(&mut c, &mut m, &tlb(3, 1)).is_some());
    }

    #[test]
    fn a_level_with_an_unbacked_texel_is_not_kept() {
        let (mut c, mut m) = (TexCache::default(), pages());
        c.begin();
        assert!(level(&mut c, &mut m, &tlb(3, 9)).is_none());
    }

    #[test]
    fn a_level_read_another_way_is_decoded_again_in_the_same_call() {
        let (mut c, mut m) = (TexCache::default(), pages());
        m.0[4096..4096 + 4].copy_from_slice(&[1, 2, 3, 4]);
        m.0[4096 + 512..4096 + 516].copy_from_slice(&[9, 8, 7, 6]);
        let t = tlb(3, 1);
        let desc = Desc::decode(3 << 21 | 1 << 14).unwrap();
        let surf = Surface::new(desc, &t, false);
        let spec = |ty, class, row0| LevelSpec {
            surf: &surf,
            row0,
            w: 4,
            h: 4,
            ty,
            depth: Depth::B32,
            class,
        };
        c.begin();
        let base = c.level(&mut m, &spec(4, 1, 0)).unwrap().texel(0, 0);
        for (ty, class, row0) in [(5, 1, 0), (4, 0, 0), (4, 1, 4)] {
            let other = c.level(&mut m, &spec(ty, class, row0)).unwrap().texel(0, 0);
            assert_ne!(base, other, "{ty} {class} {row0}");
        }
    }

    /// A tile of four pages, a store to its third page.
    #[test]
    fn a_store_to_a_later_page_of_a_big_tile_makes_the_level_stale() {
        let (mut c, mut m) = (TexCache::default(), Flat(vec![0x11; 8 * 4096]));
        let t = tlb(3, 1);
        let desc = Desc::decode(3 << 21 | 1 << 14 | 1 << 10).unwrap();
        let surf = Surface::new(desc, &t, false);
        let spec = LevelSpec {
            surf: &surf,
            row0: 0,
            w: 4,
            h: 4,
            ty: 4,
            depth: Depth::B32,
            class: 1,
        };
        c.begin();
        let old = c.level(&mut m, &spec).unwrap();
        c.written(3 * 4096 + 100, 4);
        assert!(old.is_stale());
    }
}

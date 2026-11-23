// SPDX-License-Identifier: BSD-3-Clause
//! Replay of an engine trace against a fresh engine and a sparse memory.
//!
//! A trace is text, one record a line, hex numbers without a prefix:
//!
//! - `W offset value`: a guest write to the window;
//! - `N position link word...`: a node the engine walked, with its link word
//!   and the packet words that followed its header unit;
//! - `S position cause`: where the engine stopped and the cause bits then;
//! - `A id page R|W count bytes`: a run of CPU window accesses to one 4 KB
//!   page of window `id`, which a replay skips.
//!
//! Lines starting with `#` are comments. A write that starts the engine is
//! followed by the `N` records it walked and one `S` record.

use std::collections::HashMap;

use crate::engine::Engine;
use crate::mem::{LogKind, Memory};
use crate::regs::{DOORBELL, DOORBELL_KICK, EXEC, EXEC_START, NODE_DATA_OFFSET, NODE_LINK_OFFSET};
use crate::surface::{Desc, Surface};

const PAGE: u64 = 4096;

/// Memory that reads zero until written.
#[derive(Default)]
pub struct Sparse {
    pages: HashMap<u64, Box<[u8; PAGE as usize]>>,
    pub log: Vec<(LogKind, String)>,
}

impl Memory for Sparse {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> bool {
        for (i, b) in buf.iter_mut().enumerate() {
            let a = addr + i as u64;
            *b = self
                .pages
                .get(&(a / PAGE))
                .map_or(0, |p| p[(a % PAGE) as usize]);
        }
        true
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> bool {
        for (i, b) in data.iter().enumerate() {
            let a = addr + i as u64;
            let page = self
                .pages
                .entry(a / PAGE)
                .or_insert_with(|| Box::new([0; PAGE as usize]));
            page[(a % PAGE) as usize] = *b;
        }
        true
    }

    fn log(&mut self, kind: LogKind, msg: &str) {
        self.log.push((kind, msg.to_string()));
    }
}

#[derive(Debug, PartialEq, Eq)]
enum Rec {
    Write(u64, u32),
    Node(u32, u32, Vec<u32>),
    Stop(u32, u32),
}

#[derive(Debug, Default)]
pub struct Report {
    pub writes: usize,
    pub starts: usize,
    pub nodes: usize,
    /// Places where the replay stopped somewhere else than the trace did.
    pub mismatches: Vec<String>,
}

fn hex(field: Option<&str>, line: usize) -> Result<u64, String> {
    let f = field.ok_or_else(|| format!("line {line}: a field is missing"))?;
    u64::from_str_radix(f, 16).map_err(|e| format!("line {line}: {f}: {e}"))
}

fn parse(text: &str) -> Result<Vec<Rec>, String> {
    let mut out = Vec::new();
    for (n, line) in text.lines().enumerate() {
        let n = n + 1;
        let mut it = line.split_whitespace();
        match it.next() {
            None => {}
            Some(c) if c.starts_with('#') => {}
            Some("W") => out.push(Rec::Write(hex(it.next(), n)?, hex(it.next(), n)? as u32)),
            // Aperture runs are counts, not accesses, so there is nothing to replay.
            Some("A") => {}
            Some("S") => out.push(Rec::Stop(
                hex(it.next(), n)? as u32,
                hex(it.next(), n)? as u32,
            )),
            Some("N") => {
                let (pos, link) = (hex(it.next(), n)? as u32, hex(it.next(), n)? as u32);
                let words = it
                    .map(|w| hex(Some(w), n).map(|w| w as u32))
                    .collect::<Result<_, _>>()?;
                out.push(Rec::Node(pos, link, words));
            }
            Some(other) => return Err(format!("line {n}: unknown record {other}")),
        }
    }
    Ok(out)
}

/// Put a node where the engine will look for it.
fn install(e: &Engine, mem: &mut Sparse, pos: u32, link: u32, words: &[u32]) -> Result<(), String> {
    let pool = e
        .pool_surface()
        .ok_or("the packet pool has no descriptor yet")?;
    let base = u64::from(pos) * 32;
    let mut put = |off: u64, bytes: &[u8]| -> Result<(), String> {
        let mut done = 0;
        while done < bytes.len() {
            let (addr, run) = pool
                .locate_offset(off + done as u64)
                .ok_or_else(|| format!("node {pos:x} is outside the pool"))?;
            let n = bytes.len().min(done + run as usize) - done;
            mem.write(addr, &bytes[done..done + n]);
            done += n;
        }
        Ok(())
    };
    put(base + NODE_LINK_OFFSET, &link.to_le_bytes())?;
    let data: Vec<u8> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
    put(base + NODE_DATA_OFFSET, &data)
}

/// Run a trace. Returns the engine and memory as the trace left them.
pub fn replay(text: &str) -> Result<(Engine, Sparse, Report), String> {
    let recs = parse(text)?;
    let (mut e, mut mem, mut report) = (Engine::new(), Sparse::default(), Report::default());
    let mut i = 0;
    while i < recs.len() {
        let Rec::Write(off, v) = recs[i] else {
            return Err(format!(
                "record {i}: a node or stop with no write before it"
            ));
        };
        i += 1;
        report.writes += 1;
        let starts =
            (off == EXEC && v & EXEC_START != 0) || (off == DOORBELL && v & DOORBELL_KICK != 0);
        if !starts {
            e.write(&mut mem, off, v);
            continue;
        }
        report.starts += 1;
        while let Some(Rec::Node(pos, link, words)) = recs.get(i) {
            install(&e, &mut mem, *pos, *link, words)?;
            report.nodes += 1;
            i += 1;
        }
        e.write(&mut mem, off, v);
        if let Some(Rec::Stop(pos, cause)) = recs.get(i) {
            if (e.st.exec_pos, e.st.cause) != (*pos, *cause) {
                report.mismatches.push(format!(
                    "start {}: the trace stopped at {pos:x} with cause {cause:x}, the replay at {:x} with {:x}",
                    report.starts, e.st.exec_pos, e.st.cause
                ));
            }
            i += 1;
        }
    }
    Ok((e, mem, report))
}

/// The front buffer as a binary PPM of `width` by `height` pixels at `bytes`
/// bytes a pixel (1, 2 or 4); an index is drawn as grey.
pub fn front_buffer_ppm(
    e: &Engine,
    mem: &mut Sparse,
    width: u32,
    height: u32,
    bytes: u32,
) -> Option<Vec<u8>> {
    let desc = Desc::decode(e.st.desc[crate::regs::FRONT_BUFFER_ID] as u32)?;
    let surf = Surface::new(desc, &e.st.tlb, false);
    let mut out = format!("P6\n{width} {height}\n255\n").into_bytes();
    for y in 0..height {
        for x in 0..width {
            let (addr, _) = surf.locate(x * bytes, y)?;
            let mut b = [0u8; 4];
            mem.read(addr, &mut b[..bytes as usize]);
            let p = u32::from_le_bytes(b);
            let widen = |v: u32| ((v << 3) | (v >> 2)) as u8;
            out.extend(match bytes {
                1 => [p as u8; 3],
                2 => [
                    widen((p >> 11) & 31),
                    widen((p >> 6) & 31),
                    widen((p >> 1) & 31),
                ],
                _ => [(p >> 24) as u8, (p >> 16) as u8, (p >> 8) as u8],
            });
        }
    }
    Some(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parse_records_and_comments() {
        let r = parse("# x\nW 10000 800\nN 0 9 1 2\n\nS 80 40000000\n").unwrap();
        assert_eq!(
            r,
            [
                Rec::Write(0x10000, 0x800),
                Rec::Node(0, 9, vec![1, 2]),
                Rec::Stop(0x80, 0x4000_0000)
            ]
        );
        parse("Q 1\n").unwrap_err();
        parse("W 10000\n").unwrap_err();
        parse("W zz 1\n").unwrap_err();
    }

    /// A run recorded from the engine replays to the same screen and stops.
    #[test]
    fn a_recorded_run_replays_to_the_same_pixels() {
        let (log, screen) = crate::tests::recorded_fill();
        let (e, mut mem, report) = replay(&log).unwrap();
        assert_eq!((report.starts, report.nodes), (1, 1));
        assert!(report.mismatches.is_empty(), "{:?}", report.mismatches);
        let ppm = front_buffer_ppm(&e, &mut mem, 8, 4, 1).unwrap();
        assert_eq!(ppm, screen);
    }
}

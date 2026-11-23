// SPDX-License-Identifier: BSD-3-Clause
//! Packet streams against guest memory in a vector.

use crate::engine::{Engine, STATE_WORDS};
use crate::mem::{LogKind, Memory};
use crate::regs::*;

const RAM: usize = 16 << 20;
const POOL: u64 = 0x10_0000;
const SCREEN: u64 = 0x40_0000;
const SCREEN_TILES_PER_ROW: u64 = 3;
const TEXTURE: u64 = 0x80_0000;

// Packet headers the display driver writes.
const H_PRIM: u32 = 0x1800_2020;
const H_PORT: u32 = 0x18a3_3060;
const H_COLOUR: u32 = 0x18e8_4020;
const H_MODE: u32 = 0x8000_3020;
const H_ORIGIN: u32 = 0x9845_b020;
const H_CHAIN: u32 = 0x9700_0040;
const H_STIPPLE: u32 = 0x04a4_2040;

struct Ram {
    bytes: Vec<u8>,
    log: Vec<(LogKind, String)>,
}

impl Memory for Ram {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> bool {
        let a = addr as usize;
        match self.bytes.get(a..a + buf.len()) {
            Some(s) => buf.copy_from_slice(s),
            None => return false,
        }
        true
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> bool {
        let a = addr as usize;
        match self.bytes.get_mut(a..a + data.len()) {
            Some(s) => s.copy_from_slice(data),
            None => return false,
        }
        true
    }

    fn log(&mut self, kind: LogKind, msg: &str) {
        self.log.push((kind, msg.to_string()));
    }
}

struct Rig {
    e: Engine,
    ram: Ram,
    next_node: u32,
}

fn f(v: i32) -> u32 {
    (v as f32).to_bits()
}

impl Rig {
    /// A packet pool of one 1 MB tile, a screen of 3 tile columns of 512
    /// bytes with 64 KB tiles, and an 8 by 8 texture on one 4 KB page.
    fn new() -> Rig {
        let mut r = Rig {
            e: Engine::new(),
            ram: Ram {
                bytes: vec![0; RAM],
                log: Vec::new(),
            },
            next_node: 0,
        };
        r.set_desc(0, 0x5200);
        r.set_tlb(0, POOL >> 12);
        // Screen: 8 tile rows of 3 tiles from slot 16.
        r.set_desc(2, (16 << 21) | (3 << 14) | (1 << 13) | (2 << 10));
        for i in 0..24 {
            r.set_tlb(16 + i, (SCREEN >> 12) + i * 16);
        }
        // Texture 12: 128-byte tile rows, one page a tile, one tile.
        r.set_desc(12, (40 << 21) | (1 << 14));
        r.set_tlb(40, TEXTURE >> 12);
        r.e.write(&mut r.ram, ENABLE, CAUSE_LINE_MASK);
        r
    }

    fn set_desc(&mut self, id: u64, v: u32) {
        self.e.write(&mut self.ram, DESC_BASE + id * 8, v);
    }

    fn set_tlb(&mut self, slot: u64, pfn: u64) {
        self.e.write(&mut self.ram, TLB_BASE + slot * 8, pfn as u32);
    }

    /// Where byte `x` of row `y` of the screen is, worked out by hand.
    fn screen_at(x: u64, y: u64) -> usize {
        let tile = (y / 128) * SCREEN_TILES_PER_ROW + x / 512;
        (SCREEN + tile * 0x10000 + (y % 128) * 512 + x % 512) as usize
    }

    fn get(&self, depth: usize, x: u64, y: u64) -> u32 {
        let a = Self::screen_at(x * depth as u64, y);
        let mut b = [0u8; 4];
        b[..depth].copy_from_slice(&self.ram.bytes[a..a + depth]);
        u32::from_le_bytes(b)
    }

    /// Queue one node of packets, owned, with `flags` in the link word's
    /// interrupt and sync bits, and return its position.
    fn node(&mut self, packets: &[u32], flags: u32) -> u32 {
        // Nodes are 4 KB apart; the next one is the one after this.
        let pos = self.next_node * 128;
        self.next_node += 1;
        let units = (packets.len() * 4).div_ceil(32) as u32;
        let link = LINK_OWNED | flags | (units << 3) | ((pos + 128) << 12);
        let base = POOL as usize + pos as usize * 32;
        self.ram.bytes[base + 8..base + 12].copy_from_slice(&link.to_le_bytes());
        for (i, w) in packets.iter().enumerate() {
            let at = base + 0x20 + i * 4;
            self.ram.bytes[at..at + 4].copy_from_slice(&w.to_le_bytes());
        }
        pos
    }

    fn start(&mut self, pos: u32) {
        self.e.write(&mut self.ram, EXEC, (pos << 12) | EXEC_START);
    }

    /// Run `packets` as one node.
    fn run(&mut self, packets: &[u32]) {
        let pos = self.node(packets, 0);
        self.start(pos);
    }

    fn owned(&self, pos: u32) -> bool {
        let at = POOL as usize + pos as usize * 32 + 8;
        self.ram.bytes[at] & 1 != 0
    }
}

#[test]
fn a_node_is_released_and_the_chain_is_followed() {
    let mut r = Rig::new();
    let a = r.node(&[H_CHAIN, 0x1000, 0x2000], 0);
    let b = r.node(&[H_COLOUR, 1], 0);
    let c = r.node(&[H_COLOUR, 2], 0);
    r.e.st.cause = 0;
    r.start(a);
    assert!(!r.owned(a) && !r.owned(b) && !r.owned(c));
    // The chain packet left its words in the registers the driver reads.
    assert_eq!(r.e.read(CHAIN_NEXT), 0x1000);
    assert_eq!(r.e.read(CHAIN_THIS), 0x2000);
    // All three ran, then the engine found the next node unowned.
    assert_eq!(r.e.read(EXEC) >> 12, c + 128);
    assert_eq!(r.e.st.colour, 2);
    assert_eq!(r.e.read(CAUSE), CAUSE_IDLE);
    assert!(r.e.irq_level());
}

#[test]
fn an_interrupt_flag_stops_the_engine_after_that_node() {
    let mut r = Rig::new();
    let a = r.node(&[H_COLOUR, 1], 0);
    let b = r.node(&[H_COLOUR, 2], LINK_INTERRUPT);
    let c = r.node(&[H_COLOUR, 3], 0);
    r.start(a);
    assert_eq!(r.e.st.colour, 2);
    assert_eq!(r.e.read(CAUSE), CAUSE_PACKET);
    assert_eq!(r.e.read(EXEC) >> 12, c);
    assert!(r.owned(c) && !r.owned(b));
    // A write of zero to the cause clears it and drops the line.
    r.e.write(&mut r.ram, CAUSE, 0);
    assert!(!r.e.irq_level());
    // Restarting where it stopped runs the rest.
    r.e.write(&mut r.ram, DOORBELL, DOORBELL_KICK);
    assert_eq!(r.e.st.colour, 3);
    assert_eq!(r.e.read(CAUSE), CAUSE_IDLE);
}

#[test]
fn the_doorbell_resumes_at_a_node_that_became_owned() {
    let mut r = Rig::new();
    let a = r.node(&[H_COLOUR, 1], 0);
    r.start(a);
    r.e.write(&mut r.ram, CAUSE, 0);
    // Nothing queued: a start at an empty node raises nothing.
    r.start(a + 128);
    assert_eq!(r.e.read(CAUSE), 0);
    let at = POOL as usize + (a as usize + 128) * 32;
    r.ram.bytes[at + 8] = 1 | (1 << 3);
    r.ram.bytes[at + 0x20..at + 0x24].copy_from_slice(&[0; 4]);
    r.e.write(&mut r.ram, DOORBELL, DOORBELL_KICK);
    assert_eq!(r.e.read(CAUSE), CAUSE_IDLE);
}

#[test]
fn the_interrupt_line_follows_cause_and_enable() {
    let mut r = Rig::new();
    r.e.st.cause = CAUSE_PACKET;
    r.e.write(&mut r.ram, ENABLE, 0);
    assert!(!r.e.irq_level());
    r.e.write(&mut r.ram, ENABLE, CAUSE_PACKET);
    assert!(r.e.irq_level());
    // Bit 31 is not an interrupt.
    r.e.write(&mut r.ram, CAUSE, 0);
    r.e.write(&mut r.ram, CTX_DUMP, 0x1234);
    assert_eq!(r.e.read(CAUSE), CAUSE_DUMP_DONE);
    assert!(!r.e.irq_level());
    // Writing everything but bit 31 clears only that bit.
    r.e.st.cause |= CAUSE_PACKET;
    r.e.write(&mut r.ram, CAUSE, 0x7fff_ffff);
    assert_eq!(r.e.read(CAUSE), CAUSE_PACKET);
}

#[test]
fn start_without_the_start_bit_only_moves_the_position() {
    let mut r = Rig::new();
    let a = r.node(&[H_COLOUR, 1], 0);
    r.e.write(&mut r.ram, EXEC, (a << 12) | 0x40);
    assert!(r.owned(a));
    assert_eq!(r.e.read(EXEC) >> 12, a);
    r.e.write(&mut r.ram, DOORBELL, DOORBELL_KICK);
    assert!(!r.owned(a));
}

#[test]
fn class_11_packets_load_table_entries_and_descriptors() {
    let mut r = Rig::new();
    // Entries 100 and 101, then descriptor 9.
    r.run(&[
        0xc000_0000 | ((0x1000 + 100) << 16) | 2,
        0x1111,
        0x2222,
        0xc000_0000 | ((0x1800 + 9) << 16) | 1,
        0x5200,
    ]);
    assert_eq!(r.e.read(TLB_BASE + 100 * 8), 0x1111);
    assert_eq!(r.e.read(TLB_BASE + 101 * 8), 0x2222);
    assert_eq!(r.e.read(DESC_BASE + 9 * 8), 0x5200);
}

#[test]
fn unmodelled_packets_are_skipped_and_logged_once() {
    let mut r = Rig::new();
    // A matrix packet, twice: 16 payload dwords each.
    let mut p = Vec::new();
    for _ in 0..2 {
        p.push(0x0041_1200);
        p.extend([0u32; 16]);
    }
    p.extend([H_COLOUR, 4]);
    r.run(&p);
    assert_eq!(r.e.st.colour, 4);
    let n = r
        .ram
        .log
        .iter()
        .filter(|(k, _)| *k == LogKind::Unimp)
        .count();
    assert_eq!(n, 1);
}

#[test]
fn a_node_outside_the_pool_is_a_guest_error() {
    let mut r = Rig::new();
    // Tile 14 of the pool is past the end of memory.
    r.set_tlb(14, 0xff_ffff);
    r.start(0x7_0000);
    assert!(r.ram.log.iter().any(|(k, _)| *k == LogKind::GuestError));
}

#[test]
fn state_survives_export_and_import() {
    let mut r = Rig::new();
    let mut p = vec![H_MODE, 0x100_0000];
    p.extend([
        H_COLOUR,
        0x1234_5600,
        H_ORIGIN,
        0x0003_0004,
        H_PRIM,
        0xa000_0000,
    ]);
    p.extend([H_PORT, f(1), f(1), H_STIPPLE, 1, 0xabcd]);
    r.run(&p);
    r.e.write(&mut r.ram, DESC_BASE + 8 * 63, 0xdead_beef);
    let mut words = vec![0xfeed_f00d_u32; STATE_WORDS];
    r.e.export(&mut words);
    // Every word is written, the last of them the stipple's second word.
    assert!(!words.contains(&0xfeed_f00d));
    assert_eq!(words.last().copied(), Some(0xabcd));
    let mut other = Engine::new();
    other.import(&words);
    assert!(other.st == r.e.st);
}

#[test]
fn the_cpu_window_reads_and_writes_the_front_buffer_linearly() {
    let mut r = Rig::new();
    // Row pitch 0x2000: byte 5 of row 130 is in the second tile row.
    let at = 130 * CPU_WINDOW_PITCH + 515;
    let mut ok = r.e.cpu_window(&mut r.ram, at, &mut [1, 2, 3], true);
    assert!(ok);
    assert_eq!(r.get(1, 515, 130), 1);
    assert_eq!(r.get(1, 517, 130), 3);
    // A run that crosses a tile column boundary.
    ok =
        r.e.cpu_window(&mut r.ram, 130 * CPU_WINDOW_PITCH + 510, &mut [7; 4], true);
    assert!(ok);
    assert_eq!(r.get(1, 511, 130), 7);
    assert_eq!(r.get(1, 512, 130), 7);
    let mut back = [0u8; 4];
    assert!(r
        .e
        .cpu_window(&mut r.ram, 130 * CPU_WINDOW_PITCH + 510, &mut back, false));
    assert_eq!(back, [7; 4]);
    // Past the three tile columns of the descriptor there is nothing.
    assert!(!r.e.cpu_window(&mut r.ram, 3 * 512, &mut [0], true));
}

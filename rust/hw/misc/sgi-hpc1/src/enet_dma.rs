// SPDX-License-Identifier: BSD-3-Clause

//! The HPC1's Ethernet DMA channels, after docs/system/mips/sgi/hardware/hpc1.rst:
//! transmit gathers frames for the Seeq chip, receive takes those it passes.

use std::{ffi::c_void, ptr::addr_of};

use migration::prelude::*;
use system::{bindings as sys, MEMTXATTRS_UNSPECIFIED};

use crate::{
    regs::{
        enet_ctl, enet_desc_w0, enet_desc_w1, enet_desc_w2, enet_intdelay, enet_rcv_cur_desc,
        enet_rcv_next_desc, enet_rcv_status, enet_xmit_cur_desc, enet_xmit_cur_first_desc,
        enet_xmit_next_desc, enet_xmit_status,
    },
    state::lane,
};

const MEMTX_OK: sys::MemTxResult = 0;
const COUNT: u32 = enet_desc_w0::byte_count::MASK;
const EOP: u32 = enet_desc_w0::eop::MASK << enet_desc_w0::eop::SHIFT;
const OWN: u32 = enet_desc_w0::own::MASK << enet_desc_w0::own::SHIFT;
const INTR: u32 = enet_desc_w0::intr::MASK << enet_desc_w0::intr::SHIFT;
const EOCHAIN: u32 = enet_desc_w1::eochain::MASK << enet_desc_w1::eochain::SHIFT;
const BUFFER: u32 = enet_desc_w1::buffer::MASK;
const NEXT: u32 = enet_desc_w2::next::MASK;
const CTL_RESET: u32 = enet_ctl::reset::MASK << enet_ctl::reset::SHIFT;
const CTL_CLEAR_INT: u32 = enet_ctl::clear_int::MASK << enet_ctl::clear_int::SHIFT;
const CTL_CLEAR_OVERFLOW: u32 = enet_ctl::clear_overflow::MASK << enet_ctl::clear_overflow::SHIFT;
/// Bit 2 is kept and read back; what it does is unknown.
const CTL_BIT2: u32 = 4;
const TX_ACTIVE: u32 = enet_xmit_status::tx_active::MASK << enet_xmit_status::tx_active::SHIFT;
const RX_ACTIVE: u32 = enet_rcv_status::rx_active::MASK << enet_rcv_status::rx_active::SHIFT;
/// The chip status byte sits above the channel bit, with bit 6 given to it.
const STATUS_KEPT: u8 = 0xbf;
/// Words of a descriptor the channel reads.
const DESCRIPTOR: u64 = 12;
/// Receive drops that are logged before the log goes quiet.
const DROPS_LOGGED: u32 = 16;

/// Bounds on one start of the transmit channel, so a chain that never ends
/// cannot run for ever: descriptors per frame, then frames.
const TX_DESCRIPTORS_PER_FRAME: u32 = 32;
const TX_FRAMES_PER_START: u32 = 256;

/// A descriptor as fetched: flags and count, buffer and end of chain, next.
struct Desc {
    w0: u32,
    w1: u32,
    w2: u32,
}

/// The channel registers software writes, and the working state of the
/// descriptors in flight. `tx_stat` and `rx_stat` copy the chip's status.
#[derive(Default, ToMigrationState)]
pub struct EnetDma {
    xmit_next_desc: u32,
    xmit_cur_desc: u32,
    xmit_cur_first_desc: u32,
    intdelay: u32,
    rcv_next_desc: u32,
    rcv_cur_desc: u32,
    tx_stat: u8,
    rx_stat: u8,
    tx_frames: u32,
    drops_stopped: u32,
    drops_small: u32,
    tx_active: bool,
    rx_active: bool,
    pending: bool,
    overflow: bool,
    reset: bool,
    bit2: bool,
}

fn word(bytes: &[u8], little: bool) -> u32 {
    let b = [bytes[0], bytes[1], bytes[2], bytes[3]];
    if little {
        u32::from_le_bytes(b)
    } else {
        u32::from_be_bytes(b)
    }
}

/// Read or write guest memory; true when the access completed.
fn access(addr: u32, buf: &mut [u8], write: bool) -> bool {
    let (at, len) = (u64::from(addr), buf.len() as u64);
    let ptr = buf.as_mut_ptr().cast::<c_void>();
    // SAFETY: `buf` holds `len` bytes.
    let res = unsafe {
        if write {
            sys::address_space_write(
                addr_of!(sys::address_space_memory),
                at,
                MEMTXATTRS_UNSPECIFIED,
                ptr,
                len,
            )
        } else {
            sys::address_space_read_full(
                addr_of!(sys::address_space_memory),
                at,
                MEMTXATTRS_UNSPECIFIED,
                ptr,
                len,
            )
        }
    };
    res == MEMTX_OK
}

impl Desc {
    fn fetch(at: u32, little: bool) -> Option<Desc> {
        let mut raw = [0u8; DESCRIPTOR as usize];
        access(at, &mut raw, false).then(|| Desc {
            w0: word(&raw[0..], little),
            w1: word(&raw[4..], little),
            w2: word(&raw[8..], little),
        })
    }

    fn store_w0(at: u32, w0: u32, little: bool) -> bool {
        let mut raw = if little {
            w0.to_le_bytes()
        } else {
            w0.to_be_bytes()
        };
        access(at, &mut raw, true)
    }
}

impl EnetDma {
    pub fn handles(off: u64) -> bool {
        matches!(
            off & !3,
            enet_xmit_next_desc::OFFSET
                | enet_xmit_cur_desc::OFFSET
                | enet_xmit_cur_first_desc::OFFSET
                | enet_intdelay::OFFSET
                | enet_xmit_status::OFFSET
                | enet_rcv_status::OFFSET
                | enet_ctl::OFFSET
                | enet_rcv_next_desc::OFFSET
                | enet_rcv_cur_desc::OFFSET
        )
    }

    pub fn reset(&mut self) {
        *self = Self::default();
    }

    /// The chip's reset line, the transmit channel running and the
    /// interrupt output.
    pub fn lines(&self) -> (bool, bool, bool) {
        (self.reset, self.tx_active, self.pending)
    }

    fn word(&self, off: u64) -> u32 {
        match off & !3 {
            enet_xmit_next_desc::OFFSET => self.xmit_next_desc,
            enet_xmit_cur_desc::OFFSET => self.xmit_cur_desc,
            enet_xmit_cur_first_desc::OFFSET => self.xmit_cur_first_desc,
            enet_intdelay::OFFSET => self.intdelay,
            enet_rcv_next_desc::OFFSET => self.rcv_next_desc,
            enet_rcv_cur_desc::OFFSET => self.rcv_cur_desc,
            enet_xmit_status::OFFSET => {
                u32::from(self.tx_stat & STATUS_KEPT) << enet_xmit_status::seeq_tx_status_low::SHIFT
                    | if self.tx_active { TX_ACTIVE } else { 0 }
            }
            enet_rcv_status::OFFSET => {
                u32::from(self.rx_stat & STATUS_KEPT) << enet_rcv_status::seeq_rx_status_low::SHIFT
                    | if self.rx_active { RX_ACTIVE } else { 0 }
            }
            _ => {
                u32::from(self.reset)
                    | u32::from(self.pending) << enet_ctl::clear_int::SHIFT
                    | u32::from(self.bit2) << 2
                    | u32::from(self.overflow) << enet_ctl::clear_overflow::SHIFT
            }
        }
    }

    pub fn read(&self, off: u64, size: u32) -> u32 {
        let (mask, shift) = lane(off, size);
        (self.word(off) & mask) >> shift
    }

    pub fn write(&mut self, off: u64, size: u32, value: u32) {
        let (mask, shift) = lane(off, size);
        let new = (self.word(off) & !mask) | ((value << shift) & mask);
        match off & !3 {
            enet_xmit_next_desc::OFFSET => self.xmit_next_desc = new,
            enet_xmit_cur_desc::OFFSET => self.xmit_cur_desc = new,
            enet_xmit_cur_first_desc::OFFSET => self.xmit_cur_first_desc = new,
            enet_intdelay::OFFSET => self.intdelay = new,
            enet_rcv_next_desc::OFFSET => self.rcv_next_desc = new,
            enet_rcv_cur_desc::OFFSET => self.rcv_cur_desc = new,
            enet_xmit_status::OFFSET => {
                let was = self.tx_active;
                self.tx_active = new & TX_ACTIVE != 0;
                if self.tx_active && !was {
                    self.tx_frames = 0;
                }
            }
            enet_rcv_status::OFFSET => self.rx_active = new & RX_ACTIVE != 0,
            _ => {
                let written = (value << shift) & mask;
                if new & CTL_RESET != 0 {
                    // Reset stops both channels and drops what they had pending.
                    (self.tx_active, self.rx_active) = (false, false);
                    (self.pending, self.overflow) = (false, false);
                    (self.tx_stat, self.rx_stat) = (0, 0);
                }
                self.reset = new & CTL_RESET != 0;
                self.bit2 = new & CTL_BIT2 != 0;
                self.pending &= written & CTL_CLEAR_INT == 0;
                self.overflow &= written & CTL_CLEAR_OVERFLOW == 0;
            }
        }
    }

    /// Gather descriptors into @buf up to the one ending a frame and return
    /// the frame's length; 0 when the channel has stopped.
    pub fn tx_fetch(&mut self, little: bool, buf: &mut [u8]) -> (usize, Option<&'static str>) {
        let mut len = 0;
        let mut descriptors = 0;
        while self.tx_active {
            // Checked per descriptor: empty frames loop here and count too.
            if self.tx_frames >= TX_FRAMES_PER_START {
                self.tx_active = false;
                return (
                    0,
                    Some("transmit chain without an end: stopped after 256 frames"),
                );
            }
            descriptors += 1;
            if descriptors > TX_DESCRIPTORS_PER_FRAME {
                self.tx_active = false;
                return (0, Some("transmit frame of more than 32 descriptors"));
            }
            let at = self.xmit_next_desc & NEXT;
            let Some(d) = Desc::fetch(at, little) else {
                self.tx_active = false;
                return (0, Some("transmit descriptor not readable"));
            };
            let n = (d.w0 & COUNT) as usize;
            if len + n > buf.len() {
                self.tx_active = false;
                return (0, Some("transmit frame too long"));
            }
            if !access(d.w1 & BUFFER, &mut buf[len..len + n], false) {
                self.tx_active = false;
                return (0, Some("transmit buffer not readable"));
            }
            // The channel never writes a transmit descriptor: the driver owns
            // bit 30 and clears it itself when it reclaims.
            if len == 0 {
                self.xmit_cur_first_desc = at;
            }
            len += n;
            self.xmit_cur_desc = at;
            self.xmit_next_desc = d.w2 & NEXT;
            self.pending |= d.w0 & INTR != 0;
            self.tx_active &= d.w1 & EOCHAIN == 0;
            if d.w0 & EOP != 0 {
                self.tx_frames += 1;
                if len > 0 || !self.tx_active {
                    return (len, None);
                }
                // Returning here would leave the channel running, the chip's
                // line high and no later start an edge.
                descriptors = 0;
                continue;
            }
            if !self.tx_active {
                return (0, Some("transmit chain ended inside a frame"));
            }
        }
        (0, None)
    }

    /// The first few drops are logged, so a stalled receive shows in the log
    /// without a busy network filling it.
    fn drop_note(&mut self, stopped: bool) -> Option<&'static str> {
        let (count, why) = if stopped {
            (&mut self.drops_stopped, "receive channel not running")
        } else {
            (
                &mut self.drops_small,
                "frame does not fit the receive descriptor's count",
            )
        };
        *count += 1;
        (*count <= DROPS_LOGGED).then_some(why)
    }

    /// Record the chip's transmit status after a frame.
    pub fn tx_done(&mut self, status: u8, interrupt: bool) {
        self.tx_stat = status;
        self.pending |= interrupt;
    }

    /// Deliver a frame: two bytes, the frame, then the chip's status byte,
    /// into the current receive descriptor. False when it was dropped.
    pub fn rx(
        &mut self,
        little: bool,
        frame: &[u8],
        status: u8,
        interrupt: bool,
    ) -> (bool, Option<&'static str>) {
        if !self.rx_active {
            self.overflow = true;
            return (false, self.drop_note(true));
        }
        let at = self.rcv_next_desc & NEXT;
        let Some(d) = Desc::fetch(at, little) else {
            self.rx_active = false;
            return (false, Some("receive descriptor not readable"));
        };
        let (count, need) = ((d.w0 & COUNT) as usize, frame.len() + 3);
        if need > count {
            self.overflow = true;
            return (false, self.drop_note(false));
        }
        // `need <= count` bounds the frame, so the largest count fits.
        let mut data = [0u8; COUNT as usize + 1];
        data[2..need - 1].copy_from_slice(frame);
        data[need - 1] = status;
        if !access(d.w1 & BUFFER, &mut data[..need], true) {
            self.rx_active = false;
            return (false, Some("receive buffer not writable"));
        }
        // The channel leaves the unused count and clears both flags the
        // drivers poll for completion.
        if !Desc::store_w0(
            at,
            d.w0 & !(COUNT | EOP | OWN) | (count - need) as u32,
            little,
        ) {
            self.rx_active = false;
            return (false, Some("receive descriptor not writable"));
        }
        self.rcv_cur_desc = at;
        self.rcv_next_desc = d.w2 & NEXT;
        self.rx_stat = status;
        self.pending |= interrupt || d.w0 & INTR != 0;
        self.rx_active &= d.w1 & EOCHAIN == 0;
        (true, None)
    }
}

impl_vmstate_struct!(
    EnetDmaMigration,
    VMStateDescriptionBuilder::<EnetDmaMigration>::new()
        .name(c"sgi-hpc1/enet")
        .version_id(1)
        .minimum_version_id(1)
        .fields(vmstate_fields! {
            vmstate_of!(EnetDmaMigration, xmit_next_desc),
            vmstate_of!(EnetDmaMigration, xmit_cur_desc),
            vmstate_of!(EnetDmaMigration, xmit_cur_first_desc),
            vmstate_of!(EnetDmaMigration, intdelay),
            vmstate_of!(EnetDmaMigration, rcv_next_desc),
            vmstate_of!(EnetDmaMigration, rcv_cur_desc),
            vmstate_of!(EnetDmaMigration, tx_frames),
            vmstate_of!(EnetDmaMigration, drops_stopped),
            vmstate_of!(EnetDmaMigration, drops_small),
            vmstate_of!(EnetDmaMigration, tx_stat),
            vmstate_of!(EnetDmaMigration, rx_stat),
            vmstate_of!(EnetDmaMigration, tx_active),
            vmstate_of!(EnetDmaMigration, rx_active),
            vmstate_of!(EnetDmaMigration, pending),
            vmstate_of!(EnetDmaMigration, overflow),
            vmstate_of!(EnetDmaMigration, reset),
            vmstate_of!(EnetDmaMigration, bit2),
        })
        .build()
);

// SPDX-License-Identifier: BSD-3-Clause

//! The Seeq 8003's registers and receive filter, after
//! docs/system/mips/sgi/hardware/seeq8003.rst; the C shell is hw/net/seeq8003.c.

/// Receive status bits of a good frame: end of frame and good.
const RX_END_OF_FRAME: u8 = 0x10;
const RX_GOOD: u8 = 0x20;
/// Both status registers read bit 7 set once software, or the HPC1 on its
/// behalf, has read them.
const OLD: u8 = 0x80;
const TX_SUCCESS: u8 = 0x08;
const RX_INT_ENABLES: u8 = 0x3f;
const TX_INT_ENABLES: u8 = 0x0f;
/// Transmit command bits 6:5 pick what writes to registers 0 to 5 reach.
const BANK_SHIFT: u32 = 5;

/// The chip's registers, one byte each. Its layout is the C struct's.
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct SeeqCore {
    station: [u8; 6],
    hash: [u8; 8],
    tx_cmd: u8,
    rx_cmd: u8,
    gap: u8,
    control: u8,
    config: u8,
    tx_status: u8,
    rx_status: u8,
}

const _: () = assert!(std::mem::size_of::<SeeqCore>() == 21);

impl SeeqCore {
    /// Reset clears the commands and sets both status registers old. The
    /// station and hash bytes are not listed as cleared, so they stay.
    pub fn reset(&mut self) {
        *self = SeeqCore {
            station: self.station,
            hash: self.hash,
            tx_status: OLD,
            rx_status: OLD,
            ..SeeqCore::default()
        };
    }

    /// Registers 0 to 5 read the 80C03's collision counters and flags, which
    /// stay zero: no frame collides.
    pub fn read(&self, reg: u32) -> u8 {
        match reg {
            6 => self.rx_status,
            7 => self.tx_status,
            _ => 0,
        }
    }

    /// False when the write reached nothing the model keeps.
    pub fn write(&mut self, reg: u32, value: u8) -> bool {
        let slot = reg as usize;
        match (reg, self.tx_cmd >> BANK_SHIFT & 3) {
            (0..=5, 0) => self.station[slot] = value,
            (0..=5, 1) => self.hash[slot] = value,
            (0 | 1, 2) => self.hash[6 + slot] = value,
            (2, 2) => self.gap = value,
            (3, 2) => self.control = value,
            (4, 2) => self.config = value,
            (6, _) => self.rx_cmd = value,
            (7, _) => self.tx_cmd = value,
            _ => return false,
        }
        true
    }

    /// Whether a frame passes the receive mode and address filter.
    fn accepts(&self, frame: &[u8]) -> bool {
        let Some(dest) = frame.get(..6) else {
            return false;
        };
        match self.rx_cmd >> 6 {
            0 => false,
            1 => true,
            mode => dest == self.station || dest == [0xff; 6] || (mode == 3 && dest[0] & 1 != 0),
        }
    }

    /// Filter @frame, then load the receive status the HPC1 reads at once.
    /// Returns the status and whether the chip raises INT.
    pub fn receive(&mut self, frame: &[u8]) -> Option<(u8, bool)> {
        if !self.accepts(frame) {
            return None;
        }
        let status = RX_END_OF_FRAME | RX_GOOD;
        self.rx_status = status | OLD;
        Some((status, status & self.rx_cmd & RX_INT_ENABLES != 0))
    }

    /// A frame left the transmitter: load the status, as `receive` does.
    pub fn transmitted(&mut self) -> (u8, bool) {
        self.tx_status = TX_SUCCESS | OLD;
        (TX_SUCCESS, TX_SUCCESS & self.tx_cmd & TX_INT_ENABLES != 0)
    }
}

/// # Safety
/// `core` must point to a live `SeeqCore` nothing else accesses.
#[no_mangle]
pub unsafe extern "C" fn seeq_core_reset(core: *mut SeeqCore) {
    unsafe { (*core).reset() }
}

/// # Safety
/// As [`seeq_core_reset`].
#[no_mangle]
pub unsafe extern "C" fn seeq_core_read(core: *const SeeqCore, reg: u32) -> u8 {
    unsafe { (*core).read(reg) }
}

/// # Safety
/// As [`seeq_core_reset`].
#[no_mangle]
pub unsafe extern "C" fn seeq_core_write(core: *mut SeeqCore, reg: u32, value: u8) -> bool {
    unsafe { (*core).write(reg, value) }
}

/// # Safety
/// As [`seeq_core_reset`]; `frame` must hold `len` bytes, `status` and
/// `interrupt` be writable.
#[no_mangle]
pub unsafe extern "C" fn seeq_core_receive(
    core: *mut SeeqCore,
    frame: *const u8,
    len: usize,
    status: *mut u8,
    interrupt: *mut bool,
) -> bool {
    let frame = unsafe { std::slice::from_raw_parts(frame, len) };
    match unsafe { (*core).receive(frame) } {
        Some((s, i)) => {
            unsafe {
                *status = s;
                *interrupt = i;
            }
            true
        }
        None => false,
    }
}

/// # Safety
/// As [`seeq_core_reset`]; `interrupt` must be writable.
#[no_mangle]
pub unsafe extern "C" fn seeq_core_transmitted(core: *mut SeeqCore, interrupt: *mut bool) -> u8 {
    let (status, int) = unsafe { (*core).transmitted() };
    unsafe {
        *interrupt = int;
    }
    status
}

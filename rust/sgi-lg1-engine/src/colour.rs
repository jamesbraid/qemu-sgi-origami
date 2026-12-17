// SPDX-License-Identifier: BSD-3-Clause

//! The colour map behind the RWDAC port: a Bt479 below board revision 2, a
//! LUT1 from 2. Both give 256 entries of 8-bit red, green and blue.

pub const BANKS: usize = 4;
/// The write that makes the next selector-6 write a command byte on a Bt479.
const COMMAND_ADDRESS: u8 = 0x82;
/// The Bt479's four control registers, at 0x82 to 0x85; no other address holds one.
pub const CONTROL_REGS: usize = 4;

pub struct Dac {
    pub waddr: u8,
    pub wphase: u8,
    pub raddr: u8,
    pub rphase: u8,
    pub mask: u8,
    /// The bank selectors 0, 1 and 3 address; a window's mode word picks the one it shows.
    pub bank: u8,
    pub lut_command: u8,
    pub control: [u8; CONTROL_REGS],
    pub pal: [[u8; 768]; BANKS],
}

impl Default for Dac {
    fn default() -> Self {
        Dac {
            waddr: 0,
            wphase: 0,
            raddr: 0,
            rphase: 0,
            mask: 0,
            bank: 0,
            lut_command: 0,
            control: [0; CONTROL_REGS],
            pal: [[0; 768]; BANKS],
        }
    }
}

fn step(addr: &mut u8, phase: &mut u8) {
    *phase += 1;
    if *phase == 3 {
        *phase = 0;
        *addr = addr.wrapping_add(1);
    }
}

impl Dac {
    fn control_slot(&self) -> Option<usize> {
        let c = usize::from(self.waddr.checked_sub(COMMAND_ADDRESS)?);
        (c < CONTROL_REGS).then_some(c)
    }

    /// Whether the picture changes; `None` for a selector with no register.
    pub fn write(&mut self, lut1: bool, sel: u8, v: u8) -> Option<bool> {
        let mut changed = false;
        match sel {
            0 => {
                self.waddr = v;
                self.wphase = 0;
            }
            1 => {
                let at = usize::from(self.waddr) * 3 + usize::from(self.wphase);
                self.pal[usize::from(self.bank)][at] = v;
                step(&mut self.waddr, &mut self.wphase);
                changed = true;
            }
            2 => {
                self.mask = v;
                changed = true;
            }
            3 => {
                self.raddr = v;
                self.rphase = 0;
            }
            6 if lut1 => {
                self.lut_command = v;
                self.bank = v >> 6;
            }
            6 => {
                // The address register names the control register this byte lands in.
                if let Some(c) = self.control_slot() {
                    self.control[c] = v;
                }
                if self.waddr == COMMAND_ADDRESS {
                    self.bank = (v >> 4) & 3;
                }
                self.waddr = self.waddr.wrapping_add(1);
                self.wphase = 0;
            }
            _ => return None,
        }
        Some(changed)
    }

    pub fn read(&mut self, lut1: bool, sel: u8) -> Option<u8> {
        Some(match sel {
            0 => self.waddr,
            1 => {
                let at = usize::from(self.raddr) * 3 + usize::from(self.rphase);
                step(&mut self.raddr, &mut self.rphase);
                self.pal[usize::from(self.bank)][at]
            }
            2 => self.mask,
            3 => self.raddr,
            6 if lut1 => self.lut_command,
            6 => {
                // The data sheet reads the control register at the address register, then steps it.
                let v = self.control_slot().map_or(0, |c| self.control[c]);
                self.waddr = self.waddr.wrapping_add(1);
                self.wphase = 0;
                v
            }
            _ => return None,
        })
    }

    /// The colour of `index` through the pixel mask, in `bank`.
    pub fn rgb(&self, bank: usize, index: u8) -> u32 {
        self.entry(bank, index & self.mask)
    }

    pub fn entry(&self, bank: usize, index: u8) -> u32 {
        let e = &self.pal[bank][usize::from(index) * 3..][..3];
        u32::from(e[0]) << 16 | u32::from(e[1]) << 8 | u32::from(e[2])
    }
}

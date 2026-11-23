// SPDX-License-Identifier: BSD-3-Clause

//! The VC1 behind the RWVC1 port. Its tables are held but not interpreted:
//! the model always scans out 1024 by 768.

/// `SYS_CTL` bit 2: video output on.
const VIDEO_ON: u8 = 0x04;
const SRAM_BYTES: usize = 0x8000;

pub struct Vc1 {
    /// The address counter windows 0 to 2 share; it counts up after each byte.
    pub addr: u16,
    pub sysctl: u8,
    pub regs: [u8; 256],
    pub xmap: [u8; 256],
    pub sram: [u8; SRAM_BYTES],
}

impl Default for Vc1 {
    fn default() -> Self {
        Vc1 {
            addr: 0,
            sysctl: 0,
            regs: [0; 256],
            xmap: [0; 256],
            sram: [0; SRAM_BYTES],
        }
    }
}

impl Vc1 {
    pub fn video_on(&self) -> bool {
        self.sysctl & VIDEO_ON != 0
    }

    /// Whether the picture changes; `None` for a selector with no register.
    pub fn write(&mut self, sel: u8, v: u8) -> Option<bool> {
        let at = usize::from(self.addr);
        match sel {
            0 => self.regs[at & 0xff] = v,
            1 => self.xmap[at & 0xff] = v,
            2 => self.sram[at % SRAM_BYTES] = v,
            4 => self.addr = (self.addr & 0xff00) | u16::from(v),
            5 => self.addr = (self.addr & 0x00ff) | (u16::from(v) << 8),
            6 => {
                self.sysctl = v;
                return Some(true);
            }
            _ => return None,
        }
        if sel < 3 {
            self.addr = self.addr.wrapping_add(1);
        }
        Some(false)
    }

    pub fn read(&mut self, sel: u8, revision: u8) -> Option<u8> {
        let at = usize::from(self.addr);
        let v = match sel {
            0 => self.regs[at & 0xff],
            1 => self.xmap[at & 0xff],
            2 => self.sram[at % SRAM_BYTES],
            3 => revision & 7,
            4 => self.addr as u8,
            5 => (self.addr >> 8) as u8,
            6 => self.sysctl,
            _ => return None,
        };
        if sel < 3 {
            self.addr = self.addr.wrapping_add(1);
        }
        Some(v)
    }
}

// SPDX-License-Identifier: BSD-3-Clause
//! Little-endian byte stream for saved state.

#[derive(Default)]
pub struct Put(pub Vec<u8>);

impl Put {
    pub fn u32(&mut self, v: u32) {
        self.0.extend_from_slice(&v.to_le_bytes());
    }

    pub fn u64(&mut self, v: u64) {
        self.0.extend_from_slice(&v.to_le_bytes());
    }

    pub fn opt32(&mut self, v: Option<u32>) {
        self.u32(v.is_some() as u32);
        self.u32(v.unwrap_or(0));
    }

    pub fn words(&mut self, v: &[u32]) {
        v.iter().for_each(|&w| self.u32(w));
    }
}

pub struct Get<'a>(pub &'a [u8]);

impl Get<'_> {
    fn take<const N: usize>(&mut self) -> Result<[u8; N], String> {
        let (a, b) = self
            .0
            .split_at_checked(N)
            .ok_or("saved state is truncated")?;
        self.0 = b;
        Ok(a.try_into().unwrap())
    }

    pub fn u32(&mut self) -> Result<u32, String> {
        self.take().map(u32::from_le_bytes)
    }

    pub fn u64(&mut self) -> Result<u64, String> {
        self.take().map(u64::from_le_bytes)
    }

    pub fn opt32(&mut self) -> Result<Option<u32>, String> {
        let (some, v) = (self.u32()?, self.u32()?);
        Ok((some != 0).then_some(v))
    }

    pub fn words(&mut self, out: &mut [u32]) -> Result<(), String> {
        for w in out.iter_mut() {
            *w = self.u32()?;
        }
        Ok(())
    }

    pub fn end(&self) -> Result<(), String> {
        if self.0.is_empty() {
            Ok(())
        } else {
            Err("saved state has trailing bytes".into())
        }
    }
}

// SPDX-License-Identifier: BSD-3-Clause
//! The driver's compiled kernels, kept in a file between runs.

use std::path::{Path, PathBuf};

/// The wgpu major version of Cargo.toml: its cache data does not carry across versions.
const WGPU: &str = "30";

pub struct PipelineStore {
    cache: Option<wgpu::PipelineCache>,
    path: PathBuf,
    /// The first bytes of a file this build and driver can use.
    key: [u8; 8],
}

fn hash(parts: &[&str]) -> u64 {
    parts.iter().fold(0xcbf2_9ce4_8422_2325, |h, s| {
        s.bytes()
            .chain([0])
            .fold(h, |h, b| (h ^ u64::from(b)).wrapping_mul(0x100_0000_01b3))
    })
}

/// `$XDG_CACHE_HOME` or `$HOME/.cache`, then `qemu/ati-r300`.
pub fn user_dir() -> Option<PathBuf> {
    let set = |name| std::env::var_os(name).filter(|v| !v.is_empty());
    let base = set("XDG_CACHE_HOME")
        .map(PathBuf::from)
        .or_else(|| set("HOME").map(|h| Path::new(&h).join(".cache")))?;
    Some(base.join("qemu/ati-r300"))
}

impl PipelineStore {
    /// One file an adapter; a changed driver, wgpu or `source` (every kernel's text) discards it,
    /// so the directory does not grow. A device without `PIPELINE_CACHE` gets no cache.
    #[allow(unsafe_code)]
    pub fn open(
        device: &wgpu::Device,
        info: &wgpu::AdapterInfo,
        dir: &Path,
        source: &str,
    ) -> PipelineStore {
        let key = hash(&[&info.driver, &info.driver_info, WGPU, source]).to_le_bytes();
        let path = dir.join(format!("{:016x}.bin", hash(&[&info.name, &info.driver])));
        let cache = device
            .features()
            .contains(wgpu::Features::PIPELINE_CACHE)
            .then(|| {
                let file = std::fs::read(&path).unwrap_or_default();
                let data = file.strip_prefix(&key);
                // SAFETY: after its key the file holds what `save` got from `get_data`, and
                // `fallback` starts empty when wgpu rejects the data's header.
                unsafe {
                    device.create_pipeline_cache(&wgpu::PipelineCacheDescriptor {
                        label: Some("ati-r300"),
                        data,
                        fallback: true,
                    })
                }
            });
        PipelineStore { cache, path, key }
    }

    pub fn cache(&self) -> Option<&wgpu::PipelineCache> {
        self.cache.as_ref()
    }

    pub fn path(&self) -> &Path {
        &self.path
    }

    /// Write the cache, atomically. Returns the bytes written; 0 without a cache.
    pub fn save(&self) -> std::io::Result<usize> {
        let Some(data) = self.cache.as_ref().and_then(|c| c.get_data()) else {
            return Ok(0);
        };
        let dir = self.path.parent().unwrap_or(Path::new("."));
        std::fs::create_dir_all(dir)?;
        let tmp = self
            .path
            .with_extension(format!("tmp{}", std::process::id()));
        std::fs::write(&tmp, [&self.key[..], &data].concat())?;
        std::fs::rename(&tmp, &self.path)?;
        Ok(data.len())
    }
}

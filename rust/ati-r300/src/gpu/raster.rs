// SPDX-License-Identifier: BSD-3-Clause
//! Triangle coverage and interpolation on the device (`raster.wgsl`), with a standalone output of
//! fragments that the parity test compares with `raster::Triangle`.

use super::setup::{bind, buffer, kernel, source, Setup, TriDraw, COUNTERS, WALK};

pub(crate) const WGSL: &str = include_str!("raster.wgsl");

/// A covered pixel that passed the clip rectangle rule.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Fragment {
    /// Primitive number times `setup::SLOTS`, plus the triangle's place in the clipped polygon.
    pub key: u32,
    pub x: i32,
    pub y: i32,
    pub z: u32,
    pub front: bool,
    pub packet: Vec<u32>,
    /// Empty unless the draw asked for them.
    pub dx: Vec<u32>,
    pub dy: Vec<u32>,
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Coverage {
    /// In the CPU engine's order: by triangle, then row, then column.
    pub fragments: Vec<Fragment>,
    /// Triangles that passed the cull, as `DrawStats::triangles` counts them.
    pub triangles: u32,
    /// Primitives setup could not take.
    pub dropped: u32,
    /// Covered pixels, and those the clip rectangle rule hid.
    pub seen: u32,
    pub hidden: u32,
}

pub struct Triangles {
    setup: Setup,
    raster: wgpu::ComputePipeline,
}

impl Triangles {
    pub fn new(device: &wgpu::Device) -> Result<Triangles, String> {
        Triangles::edited(device, &|s| s)
    }

    /// `new` with the kernels' sources changed by `edit`, for the tests' mutants.
    pub fn edited(
        device: &wgpu::Device,
        edit: &dyn Fn(String) -> String,
    ) -> Result<Triangles, String> {
        Ok(Triangles {
            setup: Setup::new(device, edit)?,
            raster: kernel(device, &edit(source(&[WALK, WGSL].concat())), "raster")?,
        })
    }

    /// Rasterise a draw into at most `layers` fragments a pixel; more is an error.
    pub fn run(
        &self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        d: &TriDraw,
        layers: u32,
    ) -> Result<Coverage, String> {
        let frame = self.setup.prepare(device, queue, d, layers)?;
        let (x0, y0, x1, y1) = d.bounds;
        let width = u64::try_from(x1 - x0 + 1).unwrap_or(0);
        let pixels = width * u64::try_from(y1 - y0 + 1).unwrap_or(0);
        let n = d.words as usize;
        let record = 3 + 3 * n;
        let pixel = 1 + layers as usize * record;
        let words = pixels * pixel as u64;
        let limits = device.limits();
        let limit = limits
            .max_storage_buffer_binding_size
            .min(limits.max_buffer_size);
        if words * 4 > limit {
            return Err(format!("the fragments exceed the device's {limit} bytes"));
        }
        let frags = buffer(device, words);
        let out = bind(
            device,
            &self.raster,
            0,
            &[(0, &frags), (1, &frame.counters)],
        );
        for chunks in frame.chunks.chunks(16) {
            let mut enc = device.create_command_encoder(&Default::default());
            for c in chunks {
                self.setup.encode(&mut enc, c);
                let data = bind(
                    device,
                    &self.raster,
                    1,
                    &[
                        (0, &c.params),
                        (1, &frame.records),
                        (2, &frame.order),
                        (3, &c.mask),
                    ],
                );
                let mut pass = enc.begin_compute_pass(&Default::default());
                pass.set_pipeline(&self.raster);
                pass.set_bind_group(0, &out, &[]);
                pass.set_bind_group(1, &data, &[]);
                pass.dispatch_workgroups(frame.tiles.0, frame.tiles.1, 1);
            }
            queue.submit([enc.finish()]);
        }
        let counters = read(device, queue, &frame.counters, COUNTERS / 4)?;
        if counters[4] != 0 {
            return Err(format!(
                "{} overflows of the clip polygon or of {layers} fragments a pixel",
                counters[4]
            ));
        }
        let got = read(device, queue, &frags, words)?;
        let mut fragments = Vec::new();
        for (at, p) in got.chunks_exact(pixel).take(pixels as usize).enumerate() {
            let (x, y) = (
                x0 + (at as u64 % width) as i32,
                y0 + (at as u64 / width) as i32,
            );
            for f in p[1..].chunks_exact(record).take(p[0] as usize) {
                let part = |s: usize| f[3 + s * n..3 + (s + 1) * n].to_vec();
                let (dx, dy) = if d.deriv {
                    (part(1), part(2))
                } else {
                    (vec![], vec![])
                };
                fragments.push(Fragment {
                    key: f[0],
                    x,
                    y,
                    z: f[2],
                    front: f[1] != 0,
                    packet: part(0),
                    dx,
                    dy,
                });
            }
        }
        fragments.sort_by_key(|f| (f.key, f.y, f.x));
        Ok(Coverage {
            fragments,
            triangles: counters[0],
            dropped: counters[1],
            seen: counters[2],
            hidden: counters[3],
        })
    }
}

fn read(
    device: &wgpu::Device,
    queue: &wgpu::Queue,
    from: &wgpu::Buffer,
    words: u64,
) -> Result<Vec<u32>, String> {
    let size = words.max(1) * 4;
    let stage = device.create_buffer(&wgpu::BufferDescriptor {
        label: None,
        size,
        usage: wgpu::BufferUsages::MAP_READ | wgpu::BufferUsages::COPY_DST,
        mapped_at_creation: false,
    });
    let mut enc = device.create_command_encoder(&Default::default());
    enc.copy_buffer_to_buffer(from, 0, &stage, 0, size);
    queue.submit([enc.finish()]);
    let (tx, rx) = std::sync::mpsc::channel();
    stage.slice(..).map_async(wgpu::MapMode::Read, move |r| {
        let _ = tx.send(r);
    });
    device
        .poll(wgpu::PollType::wait_indefinitely())
        .map_err(|e| e.to_string())?;
    rx.recv()
        .map_err(|e| e.to_string())?
        .map_err(|e| e.to_string())?;
    let view = stage
        .slice(..)
        .get_mapped_range()
        .map_err(|e| e.to_string())?;
    let out = view
        .chunks_exact(4)
        .take(words as usize)
        .map(|c| u32::from_le_bytes([c[0], c[1], c[2], c[3]]))
        .collect();
    drop(view);
    stage.unmap();
    Ok(out)
}

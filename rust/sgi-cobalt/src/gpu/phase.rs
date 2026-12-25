// SPDX-License-Identifier: BSD-3-Clause
//! Where the GPU back end's wall time goes: nanoseconds a phase of a batch took, bytes moved, and why
//! batches closed. Read through `sgi_cobalt_gpu_phases`; a clock read costs about 25 ns a phase.

use std::time::Instant;

/// Why a batch was closed.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Close {
    /// A primitive reads what the open batch writes, or the reverse, or reads a page the guest has
    /// changed since a stop that an earlier draw of the batch read.
    Hazard,
    /// A primitive draws into other buffers than the open batch.
    Buffers,
    /// The batch holds as many pages or primitives as it can.
    Full,
    /// The CPU reference draws, or something else reads or writes the batch's pixels.
    Engine,
    /// A look at the pixels waited for the GPU, or a stop or the end of a walk could not leave
    /// the batch open.
    Settle,
    /// A table entry or descriptor a batch's buffers or transfers read was rewritten, or a
    /// primitive needs one a batch holds with another value and has no room for a copy.
    Table,
}

pub const CLOSES: usize = 6;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Phases {
    /// Recording primitives, between batches, and running batches (`flush_ns`: all phases below).
    pub record_ns: u64,
    pub flush_ns: u64,
    /// Reading each needed page from guest RAM.
    pub read_ns: u64,
    /// Not the hash alone: also the copy kept of a stored-to page, the slot bookkeeping, and the
    /// hash of a page after its write-back.
    pub hash_ns: u64,
    /// Writing the changed pages and the table entries to the GPU.
    pub upload_ns: u64,
    /// Table entries, board words and the submission.
    pub submit_ns: u64,
    /// Waiting for the GPU.
    pub fence_ns: u64,
    /// Queueing the copies of the stored-to pages back from the GPU.
    pub readback_ns: u64,
    /// Finding the changed bytes of each, writing them to guest RAM, and hashing the result.
    pub diff_ns: u64,
    pub write_ns: u64,
    /// Bytes uploaded to the pool, bytes copied back from it, and bytes written to guest RAM.
    pub bytes_up: u64,
    pub read_back: u64,
    pub bytes_down: u64,
    /// Waits for the GPU that blocked.
    pub fences: u64,
    /// Pages the batches asked for.
    pub pages: u64,
    pub closes: [u64; CLOSES],
}

/// Add the time since `t` to `acc`, and return now.
pub fn lap(acc: &mut u64, t: Instant) -> Instant {
    let now = Instant::now();
    *acc += now.duration_since(t).as_nanos() as u64;
    now
}

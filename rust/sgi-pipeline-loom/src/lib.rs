// SPDX-License-Identifier: BSD-3-Clause
//! loom models of the Cobalt command pipeline. The register ring, the doorbell and the idle
//! sleep are the pipeline's own files, mounted here.
#![cfg(loom)]

#[path = "../../../subprojects/sgi-engines/crates/sgi-odyssey/src/gfifo.rs"]
#[allow(dead_code)]
mod gfifo;
#[path = "../../sgi-cobalt/src/irq.rs"]
#[allow(dead_code)]
mod irq;
#[cfg(test)]
mod models;
#[path = "../../sgi-cobalt/src/park.rs"]
#[allow(dead_code)]
mod park;

// SPDX-License-Identifier: BSD-3-Clause
//! Replay a trace of the rendering engine, as -global sgi-cobalt-engine.trace
//! writes it, against the engine model, and optionally save the front buffer.
//!
//! scripts/sgi-cobalt-replay.py builds and runs it. By hand, from
//! rust/hw/i386/sgi, with no cargo needed:
//!
//!   rustc --edition 2021 -O --crate-type rlib --crate-name sgi_cobalt_engine \
//!       src/lib.rs -o /tmp/libsgi_cobalt_engine.rlib
//!   rustc --edition 2021 -O replay-tool.rs --extern \
//!       sgi_cobalt_engine=/tmp/libsgi_cobalt_engine.rlib -o /tmp/replay
//!   /tmp/replay TRACE [--ppm OUT.ppm --size WIDTHxHEIGHT --bytes 1|2|4]
//!
//! It exits 1 if the replay stopped anywhere the trace did not.

use std::{env, fs, process};

use sgi_cobalt_engine::replay::{front_buffer_ppm, replay};
use sgi_cobalt_engine::LogKind;

fn main() {
    let args: Vec<String> = env::args().skip(1).collect();
    let Some(trace) = args.first() else {
        eprintln!("usage: replay TRACE [--ppm OUT --size WxH --bytes N]");
        process::exit(2);
    };
    let opt = |name: &str| {
        args.iter()
            .position(|a| a == name)
            .and_then(|i| args.get(i + 1))
    };
    let text = fs::read_to_string(trace).unwrap_or_else(|e| {
        eprintln!("{trace}: {e}");
        process::exit(2)
    });
    let (engine, mut mem, report) = replay(&text).unwrap_or_else(|e| {
        eprintln!("{trace}: {e}");
        process::exit(2)
    });
    println!(
        "{} writes, {} starts, {} nodes, {} mismatches",
        report.writes,
        report.starts,
        report.nodes,
        report.mismatches.len()
    );
    for m in &report.mismatches {
        println!("mismatch: {m}");
    }
    for (kind, msg) in &mem.log {
        let kind = if *kind == LogKind::Unimp {
            "unimplemented"
        } else {
            "guest error"
        };
        println!("{kind}: {msg}");
    }
    if let Some(out) = opt("--ppm") {
        let (w, h) = opt("--size")
            .and_then(|s| s.split_once('x'))
            .and_then(|(w, h)| Some((w.parse().ok()?, h.parse().ok()?)))
            .unwrap_or((1024, 768));
        let bytes = opt("--bytes").and_then(|b| b.parse().ok()).unwrap_or(1);
        match front_buffer_ppm(&engine, &mut mem, w, h, bytes) {
            Some(ppm) => fs::write(out, ppm).unwrap_or_else(|e| eprintln!("{out}: {e}")),
            None => eprintln!("the front buffer is not backed for {w}x{h}"),
        }
    }
    process::exit(i32::from(!report.mismatches.is_empty()));
}

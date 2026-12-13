// SPDX-License-Identifier: BSD-3-Clause
//! Draws with extreme extents finish quickly inside an address-space limit: a guest's
//! coordinates cost what it backs, not what they say.

use super::*;
use std::process::{Command, Stdio};
use std::time::{Duration, Instant};

/// Set in the child process, where the inner tests run for real.
const INNER: &str = "COBALT_BOUNDS_INNER";

/// Run the test `inner` of this binary in a child under an address-space limit of `mib` and a
/// time limit of `secs`: a draw that allocates for the guest's extent aborts there.
fn limited(inner: &str, mib: u64, secs: u64) {
    let exe = std::env::current_exe().expect("test binary");
    let script = format!(
        "ulimit -v {} && exec \"$0\" --exact tests::bounds::{inner} --test-threads 1",
        mib * 1024
    );
    let mut child = Command::new("sh")
        .args(["-c", &script])
        .arg(exe)
        .env(INNER, "1")
        .stdout(Stdio::null())
        .stderr(Stdio::piped())
        .spawn()
        .expect("sh");
    let start = Instant::now();
    let status = loop {
        if let Some(s) = child.try_wait().expect("wait") {
            break s;
        }
        if start.elapsed() > Duration::from_secs(secs) {
            child.kill().ok();
            panic!("{inner}: not done in {secs} s");
        }
        std::thread::sleep(Duration::from_millis(20));
    };
    let mut err = String::new();
    std::io::Read::read_to_string(&mut child.stderr.take().expect("stderr"), &mut err).ok();
    let tail: String = err.lines().rev().take(12).collect::<Vec<_>>().join("\n");
    assert!(status.success(), "{inner}: {status}\n{tail}");
}

fn inner() -> bool {
    std::env::var_os(INNER).is_some()
}

fn faults(r: &Rig) -> usize {
    r.ram
        .log
        .iter()
        .filter(|(k, _)| *k == LogKind::GuestError)
        .count()
}

/// A rectangle `w` wide at the origin of the screen, in 32 bits a pixel, under `mode`.
fn wide_fill(w: i32, mode: u32, extra: &[u32]) -> Rig {
    let mut r = Rig::new();
    let mut p = setup(FMT32, mode);
    p.extend(extra);
    p.extend([H_COLOUR, 0x1122_3344]);
    p.extend(rect(0xa000_0000, 0, 0, w, 1));
    r.run(&p);
    r
}

#[test]
fn a_fill_a_billion_pixels_wide_stores_the_row_it_has_and_faults() {
    limited("wide_fill_inner", 2048, 5);
}

#[test]
fn wide_fill_inner() {
    if !inner() {
        return;
    }
    let r = wide_fill(1 << 30, 0, &[]);
    // The screen's row holds 384 pixels: the write stops there, as a short row does.
    assert_eq!(r.get(4, 383, 0), 0x1122_3344);
    assert_eq!(r.get(4, 0, 1), 0);
    assert_eq!(faults(&r), 1);
}

#[test]
fn a_fill_that_reads_first_a_billion_pixels_wide_stores_nothing_and_faults() {
    limited("wide_logic_fill_inner", 2048, 5);
}

#[test]
fn wide_logic_fill_inner() {
    if !inner() {
        return;
    }
    let r = wide_fill(1 << 30, mode::LOGIC_OP, &[]);
    assert_eq!(r.get(4, 0, 0), 0);
    assert_eq!(faults(&r), 1);
}

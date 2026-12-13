// SPDX-License-Identifier: BSD-3-Clause
//! Draws with extreme extents finish quickly inside an address-space limit: a guest's
//! coordinates cost what it backs, not what they say.

use super::*;
use std::process::{Command, Stdio};
use std::time::{Duration, Instant};

/// Names the case the child process runs for real.
const CASE: &str = "COBALT_BOUNDS_CASE";

/// Run `case` in a child process of this test binary under an address-space limit of `mib` and a
/// time limit of `secs`: a draw that allocates for the guest's extent aborts there.
fn limited(case: &str, mib: u64, secs: u64) {
    let exe = std::env::current_exe().expect("test binary");
    let script = format!(
        "ulimit -v {} && exec \"$0\" --exact tests::bounds::child --test-threads 1",
        mib * 1024
    );
    let mut child = Command::new("sh")
        .args(["-c", &script])
        .arg(exe)
        .env(CASE, case)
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
            panic!("{case}: not done in {secs} s");
        }
        std::thread::sleep(Duration::from_millis(20));
    };
    let mut err = String::new();
    std::io::Read::read_to_string(&mut child.stderr.take().expect("stderr"), &mut err).ok();
    let tail: String = err.lines().rev().take(12).collect::<Vec<_>>().join("\n");
    assert!(status.success(), "{case}: {status}\n{tail}");
}

fn count(r: &Rig, kind: LogKind) -> usize {
    r.ram.log.iter().filter(|(k, _)| *k == kind).count()
}

/// A rectangle `w` wide at the origin of the screen, in 32 bits a pixel, under `mode`.
fn wide_fill(w: i32, mode: u32) -> Rig {
    let mut r = Rig::new();
    let mut p = setup(FMT32, mode);
    p.extend([H_COLOUR, 0x1122_3344]);
    p.extend(rect(0xa000_0000, 0, 0, w, 1));
    r.run(&p);
    r
}

/// A copy of the screen onto itself over the rectangle from `(x0, y0)` to `(x1, y1)`, whose
/// texels run from 0 to 8 across and 1 down. The first screen row holds a gradient.
fn big_copy(x0: f32, y0: f32, x1: f32, y1: f32) -> Rig {
    let mut r = Rig::new();
    for x in 0..8 {
        r.put(4, x, 0, 0x100 + x as u32);
    }
    let mut p = copy_setup(FMT32, 0);
    p.extend([H_PRIM, 0x8000_0000]);
    for (x, y, s, t) in [
        (x0, y0, 0.0f32, 0.0f32),
        (x1, y0, 8.0, 0.0),
        (x1, y1, 8.0, 1.0),
        (x0, y1, 0.0, 1.0),
    ] {
        p.extend([
            H_PORT_TEX,
            x.to_bits(),
            y.to_bits(),
            s.to_bits(),
            t.to_bits(),
        ]);
    }
    r.run(&p);
    r
}

/// The cases run under limits: each asserts what it should leave, and aborts if it allocates.
#[test]
fn child() {
    let Ok(case) = std::env::var(CASE) else {
        return;
    };
    match case.as_str() {
        "fill" => {
            let r = wide_fill(1 << 30, 0);
            // The screen's row holds 384 pixels: the write stops there, as a short row does.
            assert_eq!(r.get(4, 383, 0), 0x1122_3344);
            assert_eq!(r.get(4, 0, 1), 0);
            assert_eq!(count(&r, LogKind::GuestError), 1);
        }
        "fill_read_first" => {
            let r = wide_fill(1 << 30, mode::LOGIC_OP);
            assert_eq!(r.get(4, 0, 0), 0);
            assert_eq!(count(&r, LogKind::GuestError), 1);
        }
        "wide_copy" | "tall_copy" | "extreme_copy" => {
            let (x1, y1) = match case.as_str() {
                "wide_copy" => (268_435_456.0, 1.0),
                "tall_copy" => (4.0, 2_147_483_648.0),
                _ => (2_147_483_648.0, 2_147_483_648.0),
            };
            let x0 = if case == "extreme_copy" {
                -2_147_483_648.0
            } else {
                0.0
            };
            let r = big_copy(x0, 0.0, x1, y1);
            assert_eq!(r.get(4, 0, 0), 0x100);
            assert_eq!(r.get(4, 8, 0), 0);
            assert_eq!(count(&r, LogKind::Unimp), 1);
            assert_eq!(count(&r, LogKind::GuestError), 0);
        }
        // The production limit, 2^26 texels: 8192 by 8192 is drawn (and faults on the screen's
        // bounds, not on size), 2^26 + 1 (13421773 by 5) is noted.
        "limit_at" | "limit_over" => {
            let (w, h) = if case == "limit_at" {
                (8192.0, 8192.0)
            } else {
                (13_421_773.0, 5.0)
            };
            let r = big_copy(0.0, 0.0, w, h);
            assert_eq!(count(&r, LogKind::Unimp), usize::from(case == "limit_over"));
        }
        "line_left_of_the_buffer" | "line_far_left" | "line_across" | "line_off_the_row" => {
            let (a, b): ((f32, f32), (f32, f32)) = match case.as_str() {
                "line_left_of_the_buffer" => ((-2_147_483_648.0, 0.0), (-1.0, 0.0)),
                "line_far_left" => ((-1_073_741_824.0, 0.0), (0.0, 0.0)),
                "line_across" => (
                    (-2_147_483_648.0, -2_147_483_648.0),
                    (2_147_483_648.0, 2_147_483_648.0),
                ),
                _ => ((0.0, 0.0), (2_147_483_648.0, 0.0)),
            };
            let mut r = Rig::new();
            let mut p = setup(FMT32, 0);
            p.extend([H_COLOUR, 0x1122_3344, H_PRIM, 0x2000_8000]);
            for (x, y) in [a, b] {
                p.extend([H_PORT, x.to_bits(), y.to_bits()]);
            }
            r.run(&p);
            let faults = count(&r, LogKind::GuestError);
            match case.as_str() {
                // Only pixels in front of the origin draw: one at most, backed, and no fault.
                "line_left_of_the_buffer" | "line_far_left" => {
                    assert_eq!(r.get(4, 1, 0), 0);
                    assert_eq!(faults, 0);
                }
                // A line stops after the faults of its unbacked pixels.
                _ => assert!(faults > 0 && faults <= 1 << 16, "{faults}"),
            }
        }
        "line_window_hidden" => {
            // A window rectangle on row 5 hides every pixel of a row-0 line a billion long.
            let mut r = Rig::new();
            let mut p = vec![H_CLIP, 0x0800_0000, 5 << 16, 5 << 16 | 9];
            p.extend([0; 8]);
            p.extend(setup(FMT32, 0));
            p.extend([H_COLOUR, 0x1122_3344, H_PRIM, 0x2000_8000]);
            for x in [0.0f32, 1_073_741_824.0] {
                p.extend([H_PORT, x.to_bits(), 0f32.to_bits()]);
            }
            r.run(&p);
            assert_eq!((r.get(4, 0, 0), count(&r, LogKind::GuestError)), (0, 0));
        }
        "line_window_columns" => {
            // A window rectangle on columns 5 to 9 of row 0 leaves five pixels of a billion.
            let mut r = Rig::new();
            let mut p = vec![H_CLIP, 0x0800_0000, 5, 9];
            p.extend([0; 8]);
            p.extend(setup(FMT32, 0));
            p.extend([H_COLOUR, 0x1122_3344, H_PRIM, 0x2000_8000]);
            for x in [0.0f32, 1_073_741_824.0] {
                p.extend([H_PORT, x.to_bits(), 0f32.to_bits()]);
            }
            r.run(&p);
            let row: Vec<u32> = (3..12).map(|x| r.get(4, x, 0)).collect();
            let hit = 0x1122_3344;
            assert_eq!(row, [0, 0, hit, hit, hit, hit, hit, 0, 0]);
            assert_eq!(count(&r, LogKind::GuestError), 0);
        }
        "fan_extreme" => {
            let mut r = Rig::new();
            let mut p = setup(FMT32, 0);
            p.extend([H_COLOUR, 0x1122_3344]);
            p.extend(fan([
                (i32::MIN, 0),
                (i32::MAX, 0),
                (i32::MAX, 3),
                (i32::MIN, 5),
            ]));
            r.run(&p);
            // Over the screen's row the fan faults once, as the fill of any wide row does.
            assert!(count(&r, LogKind::GuestError) <= 1);
        }
        other => panic!("no case {other}"),
    }
}

#[test]
fn a_fill_a_billion_pixels_wide_stores_the_row_it_has_and_faults() {
    limited("fill", 2048, 5);
    limited("fill_read_first", 2048, 5);
}

#[test]
fn a_textured_rectangle_a_quarter_billion_pixels_wide_is_noted_and_not_drawn() {
    limited("wide_copy", 2048, 5);
}

#[test]
fn a_textured_rectangle_two_billion_pixels_tall_is_noted_and_not_drawn() {
    limited("tall_copy", 2048, 5);
}

#[test]
fn a_textured_rectangle_across_the_whole_range_is_noted_and_not_drawn() {
    limited("extreme_copy", 2048, 5);
}

#[test]
fn a_textured_rectangle_is_drawn_at_two_to_the_26_texels_and_refused_one_over() {
    limited("limit_at", 2048, 60);
    limited("limit_over", 2048, 5);
}

#[test]
fn a_line_that_ends_left_of_the_buffer_is_not_walked() {
    // The stepping loop never ended on the first; the second ran 11 s in release (debug panics).
    limited("line_left_of_the_buffer", 2048, 5);
    limited("line_far_left", 2048, 5);
}

#[test]
fn a_line_across_the_range_or_off_the_end_of_its_row_stops_after_its_faults() {
    limited("line_across", 2048, 5);
    limited("line_off_the_row", 2048, 5);
}

#[test]
fn a_line_hidden_by_the_window_rectangles_is_not_walked() {
    limited("line_window_hidden", 2048, 5);
}

#[test]
fn a_line_cut_to_a_few_columns_by_the_window_is_not_walked() {
    limited("line_window_columns", 2048, 5);
}

#[test]
fn a_fan_between_the_extremes_of_the_range_is_a_fill_that_faults() {
    limited("fan_extreme", 2048, 5);
}

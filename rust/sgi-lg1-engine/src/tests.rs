// SPDX-License-Identifier: BSD-3-Clause

use super::*;

const CFG: Config = Config {
    rev: 1,
    monitor: 3,
    video_board: true,
    vc1_rev: 2,
};
const FILL: u32 = 0x3000_0329;
const GLYPH: u32 = 0x3000_05b9;

struct T(Board);

impl T {
    fn new() -> Self {
        T(Board::new(CFG))
    }
    fn w(&mut self, off: u64, v: u32) {
        self.0.write(off, v).unwrap();
    }
    fn r(&mut self, off: u64) -> u32 {
        let (v, unimp) = self.0.read(off);
        assert_eq!(unimp, None);
        v
    }
    /// A port write the way the software does it: the plain offset, then GO.
    fn port(&mut self, off: u64, sel: u32, v: u32) {
        self.w(CONFIGSEL, sel);
        self.w(off, v);
        self.w(off + GO, v);
    }
    fn px(&self, x: usize, row: usize) -> u8 {
        self.0.fb[row * WIDTH + x]
    }
    /// Fill rows `r0..=r1` of columns `x0..=x1` with `c`.
    fn fill(&mut self, x0: u32, r0: u32, x1: u32, r1: u32, c: u32) {
        self.w(0x38, c);
        self.w(0x1c, r0);
        self.w(0x0c, x0);
        self.w(0x84, x1);
        self.w(0x88, r1);
        self.w(COMMAND + GO, FILL);
    }
}

#[test]
fn probe_needs_xstart_derived_from_xstarti() {
    let mut t = T::new();
    t.w(0x0c, 0x1234_5678);
    t.w(0x00, 0);
    t.r(0x800);
    assert_eq!(t.r(0x14), 0x033c_0000);
    assert_eq!(t.r(0x0c), 0x678);
}

#[test]
fn reads_come_back_shifted() {
    let mut t = T::new();
    t.w(0x84, 0xf234);
    assert_eq!(t.r(0x18), 0x234 << 11);
    t.w(0x38, 0x1ab);
    assert_eq!(t.r(0x3c), 0xab << 11);
    t.w(0x50, 0x8_0000);
    assert_eq!(t.r(0x50), 0x18_0000);
    t.w(0x10, 0xffff_ffff);
    assert_eq!(t.r(0x14), 0x7ff_fff0);
    t.w(CONFIGSEL, 8);
    assert_eq!(t.r(CONFIGSEL), 0);
    t.w(CONFIGMODE, 0x807f_e001);
    assert_eq!(
        t.r(CONFIGMODE),
        0x007f_e000,
        "bit 31 reads inverted, busy reads 0"
    );
}

#[test]
fn go_alias_is_what_draws() {
    let mut t = T::new();
    t.w(0x38, 9);
    t.w(0x1c, 10);
    t.w(0x0c, 1);
    t.w(0x84, 2);
    t.w(0x88, 10);
    t.w(COMMAND, FILL);
    assert!(t.0.fb.iter().all(|&p| p == 0), "a SET write draws nothing");
    t.r(COMMAND + GO);
    assert_eq!(t.0.fb.iter().filter(|&&p| p == 9).count(), 2);
}

#[test]
fn fill_is_inclusive_on_both_ends() {
    let mut t = T::new();
    t.fill(10, 100, 19, 102, 5);
    assert_eq!(t.0.fb.iter().filter(|&&p| p == 5).count(), 30);
    assert_eq!(
        (
            t.px(10, 100),
            t.px(19, 102),
            t.px(9, 100),
            t.px(20, 101),
            t.px(10, 103)
        ),
        (5, 5, 0, 0, 0)
    );
    assert_eq!(
        t.0.take_dirty(),
        Some((0, HEIGHT)),
        "a fresh board repaints it all"
    );
    assert_eq!(t.0.take_dirty(), None);
    t.fill(0, 0, 1023, 0, 1);
    assert_eq!(t.0.take_dirty(), Some((0, 1)));
}

#[test]
fn clear_logic_op_writes_zero() {
    let mut t = T::new();
    t.fill(0, 0, 3, 3, 7);
    t.w(0x1c, 0);
    t.w(0x0c, 0);
    t.w(0x84, 1023);
    t.w(COMMAND, 0x329);
    t.w(0x88 + GO, 767);
    assert!(t.0.fb.iter().all(|&p| p == 0));
}

#[test]
fn point_runs_when_the_go_alias_is_read() {
    let mut t = T::new();
    t.w(0x38, 4);
    t.w(0x0c, 30);
    t.w(0x1c, 40);
    t.w(COMMAND, 0x3000_0001);
    t.r(COMMAND + GO);
    assert_eq!(t.0.fb.iter().filter(|&&p| p == 4).count(), 1);
    assert_eq!(t.px(30, 40), 4);
}

#[test]
fn copy_moves_by_xymove_and_overlap_is_safe() {
    let mut t = T::new();
    for x in 0..8 {
        t.fill(x, 0, x, 0, x + 1);
    }
    // Columns 2..=5 take the source two columns to the left, which overlaps them.
    t.w(0x1c, 0);
    t.w(0x0c, 2);
    t.w(0x84, 5);
    t.w(0x88, 0);
    t.w(COMMAND, 0x3008_0329);
    t.w(XYMOVE + GO, 0x7fe << 16);
    let row: Vec<u8> = (0..8).map(|x| t.px(x, 0)).collect();
    assert_eq!(row, [1, 2, 1, 2, 3, 4, 7, 8]);
}

#[test]
fn glyph_rows_step_to_lower_y_and_leave_zeros_alone() {
    let mut t = T::new();
    t.fill(18, 48, 30, 52, 3);
    t.w(0x38, 6);
    t.w(0x0c, 20);
    t.w(0x1c, 50);
    t.w(0x84, 20 + 5 - 1);
    t.w(0x88, 0);
    t.w(COMMAND + GO, 0);
    t.w(COMMAND, GLYPH);
    t.w(0x60 + GO, 0xa800_0000);
    t.w(0x60 + GO, 0xf800_0000);
    let rows: Vec<Vec<u8>> = [50, 49]
        .iter()
        .map(|&r| (20..25).map(|x| t.px(x, r)).collect())
        .collect();
    assert_eq!(rows, [[6, 3, 6, 3, 6], [6, 6, 6, 6, 6]]);
    assert_eq!(t.px(25, 50), 3);
}

#[test]
fn pieces_carry_on_in_x_until_the_block_piece() {
    let mut t = T::new();
    t.w(0x38, 8);
    t.w(0x0c, 100);
    t.w(0x1c, 10);
    t.w(0x84, 100 + 20 - 1);
    t.w(COMMAND + GO, 0);
    t.w(COMMAND, 0x3000_05a1);
    t.w(0x60 + GO, 0xffff_0000);
    t.w(COMMAND, 0x3000_05a9);
    t.w(0x60 + GO, 0xf000_0000);
    assert_eq!((100..120).filter(|&x| t.px(x, 10) == 8).count(), 20);
    t.w(COMMAND, 0x3000_05a1);
    t.w(0x60 + GO, 0xffff_0000);
    assert_eq!(
        t.px(100, 9),
        8,
        "the next row starts at the left, one y lower"
    );
}

#[test]
fn unsupported_commands_and_offsets_are_reported() {
    let mut t = T::new();
    t.w(COMMAND, 0x3020_0021);
    assert_eq!(
        t.0.write(COMMAND + GO, 0x3020_0021),
        Err(Unimp::Command(0x3020_0021))
    );
    assert_eq!(t.0.read(0x1234), (0, Some(Unimp::Offset(0x1234))));
    assert_eq!(t.0.read(SRAM_PEEK), (0, None));
    t.w(0x70, 0x0108_1020);
    assert_eq!(
        t.0.read(0x70 + GO),
        (0x0108_1020, Some(Unimp::Command(0x3020_0021))),
        "a GO read still returns the register"
    );
}

#[test]
fn config_byte_and_vc1_revision_come_through_configsel() {
    let mut t = T::new();
    t.w(CONFIGSEL, 4);
    t.r(WCLOCK + GO);
    assert_eq!(t.r(WCLOCK), 1 | 3 << 3);
    t.0.set_config(Config {
        video_board: false,
        ..CFG
    });
    t.w(CONFIGSEL, 4);
    assert_eq!(t.r(WCLOCK + GO) & 0x40, 0x40);
    t.port(RWVC1, 5, 0);
    t.port(RWVC1, 4, 5);
    t.w(CONFIGSEL, 3);
    t.r(RWVC1 + GO);
    assert_eq!(t.r(RWVC1), 2);
}

#[test]
fn vc1_address_counts_up_through_sram() {
    let mut t = T::new();
    t.port(RWVC1, 5, 0x12);
    t.port(RWVC1, 4, 0x34);
    for b in [1, 2, 3] {
        t.port(RWVC1, 2, b);
    }
    t.w(CONFIGSEL, 4);
    assert_eq!(t.r(RWVC1 + GO), 0x37);
    t.port(RWVC1, 4, 0x34);
    let got: Vec<u32> = (0..3)
        .map(|_| {
            t.w(CONFIGSEL, 2);
            t.r(RWVC1 + GO)
        })
        .collect();
    assert_eq!(got, [1, 2, 3]);
}

fn paint(t: &mut T, pixel: u8, rgb: [u32; 3]) {
    t.port(RWDAC, 0, 0x82);
    t.port(RWDAC, 6, 0x0f);
    t.port(RWDAC, 0, u32::from(pixel));
    rgb.iter().for_each(|&c| t.port(RWDAC, 1, c));
}

#[test]
fn bt479_palette_mask_banks_and_blanking_reach_the_screen() {
    let mut t = T::new();
    t.fill(0, 0, 1, 0, 9);
    t.port(RWDAC, 2, 0xff);
    paint(&mut t, 9, [0x11, 0x22, 0x33]);
    let mut line = vec![0; WIDTH];
    t.0.resolve_row(0, &mut line);
    assert_eq!(line[0], 0, "video is off until SYS_CTL bit 2 is set");
    t.port(RWVC1, 6, 0xfc);
    t.0.resolve_row(0, &mut line);
    assert_eq!((line[0], line[2]), (0x11_2233, 0));
    // Bank 1 is written but not shown.
    t.port(RWDAC, 0, 0x82);
    t.port(RWDAC, 6, 0x10);
    t.port(RWDAC, 0, 9);
    [0xaa, 0xbb, 0xcc].iter().for_each(|&c| t.port(RWDAC, 1, c));
    t.0.resolve_row(0, &mut line);
    assert_eq!(line[0], 0x11_2233);
    t.port(RWDAC, 2, 0x00);
    t.0.resolve_row(0, &mut line);
    assert_eq!(line[0], 0, "a pixel mask of 0 selects entry 0");
}

#[test]
fn palette_reads_back_through_the_read_address() {
    let mut t = T::new();
    paint(&mut t, 7, [1, 2, 3]);
    t.port(RWDAC, 3, 7);
    let got: Vec<u32> = (0..3)
        .map(|_| {
            t.w(CONFIGSEL, 1);
            t.r(RWDAC + GO)
        })
        .collect();
    assert_eq!(got, [1, 2, 3]);
}

#[test]
fn lut1_takes_its_bank_from_selector_6() {
    let mut t = T::new();
    t.0.set_config(Config { rev: 2, ..CFG });
    t.port(RWDAC, 6, 0x42);
    t.port(RWDAC, 0, 0);
    [5, 6, 7].iter().for_each(|&c| t.port(RWDAC, 1, c));
    t.port(RWDAC, 6, 0x02);
    t.port(RWDAC, 3, 0);
    t.w(CONFIGSEL, 1);
    assert_eq!(t.r(RWDAC + GO), 0);
}

#[test]
fn state_round_trips() {
    let mut a = T::new();
    a.fill(3, 3, 9, 9, 2);
    paint(&mut a, 2, [9, 8, 7]);
    a.port(RWDAC, 2, 0xff);
    a.port(RWVC1, 6, 4);
    a.port(RWVC1, 2, 0x5a);
    let mut image = vec![0; STATE_BYTES];
    a.0.save(&mut image);
    let mut b = T::new();
    b.0.load(&image).unwrap();
    let (mut x, mut y) = (vec![0; WIDTH], vec![0; WIDTH]);
    a.0.resolve_row(3, &mut x);
    b.0.resolve_row(3, &mut y);
    assert_eq!(x, y);
    assert_eq!(x[3], 0x09_0807);
    assert_eq!(b.0.take_dirty(), Some((0, HEIGHT)));
    let mut again = vec![0; STATE_BYTES];
    b.0.save(&mut again);
    assert_eq!(image, again);
    assert!(
        image[FB_BYTES + 36_634..].iter().all(|&v| v == 0),
        "STATE_BYTES covers the whole image"
    );
}

#[test]
fn state_with_a_colour_map_out_of_range_is_refused() {
    for (field, bad) in [("bank", 4), ("wphase", 3), ("rphase", 3)] {
        let mut a = T::new();
        match field {
            "bank" => a.0.dac.bank = bad,
            "wphase" => a.0.dac.wphase = bad,
            _ => a.0.dac.rphase = bad,
        }
        let mut image = vec![0; STATE_BYTES];
        a.0.save(&mut image);
        let mut b = T::new();
        assert!(b.0.load(&image).is_err(), "{field} {bad}");
        // The colour map is back to a state that cannot index past its tables.
        b.port(RWDAC, 1, 7);
        assert_eq!(b.0.dac.bank, 0);
    }
}

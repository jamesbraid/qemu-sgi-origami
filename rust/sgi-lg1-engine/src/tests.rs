// SPDX-License-Identifier: BSD-3-Clause

use super::*;

const CFG: Config = Config {
    rev: 1,
    monitor: 3,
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
        // A bit that is accepted and ignored is reported once; tests that care ask.
        if let Err(u @ (Unimp::Offset(_) | Unimp::Command(_) | Unimp::Port(..))) =
            self.0.write(off, v)
        {
            panic!("{u:?}");
        }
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
    /// The first four pixels of row 0.
    fn quad(&self) -> Vec<u8> {
        (0..4).map(|x| self.px(x, 0)).collect()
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
fn aux1_keeps_ten_bits() {
    let mut t = T::new();
    t.w(0x04, 0x5555_5555);
    assert_eq!(t.r(0x04), 0x155);
    t.w(0x04, 0xaaaa_aaaa);
    assert_eq!(t.r(0x04), 0x2aa);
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

/// A rectangle with the command's operation nibble empty, so XSTATE rules.
fn state_fill(t: &mut T, state: u32, dst: u8) {
    t.w(0x08, 0x0300_0000 | 0xff << 16);
    t.fill(0, 0, 0, 0, u32::from(dst));
    t.w(0x08, state);
    t.w(0x0c, 0);
    t.w(0x1c, 0);
    t.w(0x84, 0);
    t.w(0x88, 0);
    t.w(COMMAND, 0x329);
    t.w(0x28 + GO, 0);
}

#[test]
fn xstate_packs_colour_mask_and_operation() {
    let mut t = T::new();
    assert_eq!(t.r(0x08), 0x00ff_0000, "reset: every plane writable");
    // Colour 0x0c over destination 0x0a, X rops 0 to 15.
    let want = [
        0, 8, 4, 0x0c, 2, 0x0a, 6, 0x0e, 0xf1, 0xf9, 0xf5, 0xfd, 0xf3, 0xfb, 0xf7, 0xff,
    ];
    for (op, expected) in (0..16u32).zip(want) {
        state_fill(&mut t, op << 24 | 0x00ff_0000 | 0x0c, 0x0a);
        assert_eq!(t.px(0, 0), expected, "operation {op}");
    }
}

#[test]
fn xstate_colour_is_coloredi_and_its_mask_gates_planes() {
    let mut t = T::new();
    t.w(0x38, 0x55);
    assert_eq!(t.r(0x08) & 0xff, 0x55);
    t.w(0x08, 0x0300_0000 | 0x0f << 16 | 0xa5);
    assert_eq!(t.r(0x3c), 0xa5 << 11);
    state_fill(&mut t, 0x0300_0000 | 0x0f << 16 | 0xa5, 0x3c);
    assert_eq!(t.px(0, 0), 0x35, "only the low four planes take the colour");
    // The command's own nibble wins over XSTATE's operation.
    t.w(0x08, 0xff << 16 | 0x0f);
    t.w(COMMAND, 0x3000_0329);
    t.w(0x28 + GO, 0);
    assert_eq!(t.px(0, 0), 0x0f);
}

/// Set the start and end of a run and latch `cmd`.
fn run(t: &mut T, cmd: u32, x0: u32, y0: u32, x1: u32, y1: u32) {
    t.w(0x0c, x0);
    t.w(0x1c, y0);
    t.w(0x84, x1);
    t.w(0x88, y1);
    t.w(COMMAND, cmd);
}

fn row(t: &T, y: usize, x0: usize, n: usize) -> Vec<u8> {
    (x0..x0 + n).map(|x| t.px(x, y)).collect()
}

#[test]
fn span_and_vertical_run_take_the_operation_in_the_command() {
    let mut t = T::new();
    t.w(0x38, 5);
    run(&mut t, 0x3000_0121, 10, 20, 13, 99);
    t.w(0x88 + GO, 99);
    assert_eq!(row(&t, 20, 9, 6), [0, 5, 5, 5, 5, 0]);
    assert_eq!(t.px(10, 21), 0, "a span is one row");
    // A vertical run is a one-pixel-wide rectangle, here XORed in.
    run(&mut t, 6 << 28 | 0x329, 10, 20, 10, 22);
    t.w(0x88 + GO, 22);
    assert_eq!(t.px(10, 20), 0);
    assert_eq!((t.px(10, 21), t.px(10, 22), t.px(11, 20)), (5, 5, 5));
}

#[test]
fn a_span_is_clipped_after_the_window_origin_is_applied() {
    let mut t = T::new();
    t.w(0x38, 5);
    // Origin four lower: drawn columns 1020 to 1027 are screen columns 1016 to 1023.
    t.w(0x47fc, 0x07fc_0800);
    run(&mut t, 0x3000_0121, 1020, 20, 1027, 99);
    t.w(0x88 + GO, 99);
    assert_eq!(row(&t, 20, 1014, 10), [0, 0, 5, 5, 5, 5, 5, 5, 5, 5]);
}

#[test]
fn stipple_follows_lspattern_and_a_pattern_of_zeros_draws_nothing() {
    let mut t = T::new();
    t.w(0x38, 7);
    t.w(0x64, 0xa000_0000);
    run(&mut t, 0x3000_0921, 0, 4, 5, 4);
    t.w(0x88 + GO, 4);
    assert_eq!(row(&t, 4, 0, 6), [7, 0, 7, 0, 0, 0]);
}

#[test]
fn sloped_segments_step_by_go_stores_to_the_start() {
    let mut t = T::new();
    t.w(0x38, 9);
    run(&mut t, 0x3000_0001, 30, 40, 0, 0);
    t.w(0x0c + GO, 30);
    t.w(0x0c + GO, 31);
    t.w(0x1c + GO, 41);
    t.w(0x0c + GO, 32);
    let hit: Vec<(usize, usize)> = [(30, 40), (31, 40), (31, 41), (32, 41)]
        .into_iter()
        .filter(|&(x, y)| t.px(x, y) == 9)
        .collect();
    assert_eq!(hit.len(), 4);
}

#[test]
fn put_image_writes_four_pixels_a_word_high_byte_first() {
    let mut t = T::new();
    t.w(0x78, 0xff);
    // Two rows of six pixels; the last two of each word pair are past XENDI.
    run(&mut t, 0x0020_00a9 | 3 << 28, 10, 20, 15, 21);
    for w in [0x0102_0304, 0x0506_0708, 0x1112_1314, 0x1516_1718] {
        t.w(0x70 + GO, w);
    }
    assert_eq!(row(&t, 20, 9, 8), [0, 1, 2, 3, 4, 5, 6, 0]);
    assert_eq!(row(&t, 21, 10, 7), [0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0]);
}

#[test]
fn put_image_draws_with_rwmask_zero_as_the_x_server_leaves_it() {
    let mut t = T::new();
    t.w(0x78, 0);
    run(&mut t, 0x0020_00a9 | 3 << 28, 10, 20, 13, 20);
    t.w(0x70 + GO, 0x0102_0304);
    assert_eq!(row(&t, 20, 10, 4), [1, 2, 3, 4]);
}

#[test]
fn put_image_rev_a_does_not_step_and_the_operation_applies() {
    let mut t = T::new();
    t.w(0x78, 0xff);
    t.fill(10, 20, 13, 20, 0x0f);
    run(&mut t, 0x0020_00a1 | 6 << 28, 10, 20, 13, 21);
    t.w(0x70 + GO, 0xf0f0_f0f0);
    assert_eq!(row(&t, 20, 10, 4), [0xff; 4]);
    t.w(0x70 + GO, 0x0101_0101);
    assert_eq!(t.px(10, 21), 0, "no BLOCK, so no second row");
    assert_eq!(row(&t, 20, 10, 4), [0xff; 4], "the run is over");
}

#[test]
fn get_image_throws_away_the_first_read_and_pads_each_row_to_a_word() {
    let mut t = T::new();
    for (x, y, c) in [
        (10, 20, 1),
        (11, 20, 2),
        (12, 20, 3),
        (13, 20, 4),
        (14, 20, 5),
    ] {
        t.fill(x, y, x, y, c);
    }
    t.fill(10, 21, 10, 21, 6);
    t.w(0x70, 0xdead_beef);
    run(&mut t, 0x0020_00ab, 10, 20, 14, 21);
    t.r(0x70 + GO);
    let words: Vec<u32> = (0..4).map(|_| t.r(0x70 + GO)).collect();
    assert_eq!(
        words,
        [0x0102_0304, 0x0500_0000, 0x0600_0000, 0],
        "rows of five pixels take two words; pixels past XENDI read 0"
    );
}

#[test]
fn the_command_opcode_is_the_whole_three_bit_field() {
    let mut t = T::new();
    t.fill(10, 20, 10, 20, 1);
    t.w(0x70, 0xdead_beef);
    // Opcode 2 is the stipple save, not a read: GetImage's word with bit 0 clear fetches nothing.
    run(&mut t, 0x0020_00aa, 10, 20, 14, 20);
    t.r(0x70 + GO);
    assert_eq!(t.r(0x70 + GO), 0xdead_beef);
    // Opcodes 4 to 7 (the antialiasing ones and the unnamed 7) are reported, not run as a
    // draw, a read or a no-op.
    for cmd in [
        0x3000_0145,
        0x3000_0144,
        0x3000_0146,
        0x0020_00af,
        0x3000_0147,
    ] {
        let mut t = T::new();
        t.w(0x38, 7);
        run(&mut t, cmd, 0, 0, 3, 0);
        assert_eq!(
            t.0.write(COMMAND + GO, cmd),
            Err(Unimp::Command(cmd)),
            "{cmd:#x}"
        );
        assert!(t.0.fb.iter().all(|&p| p == 0), "{cmd:#x}");
    }
}

#[test]
fn a_tile_word_repeats_across_one_row_from_xstarti_and_leaves_the_x_registers() {
    let mut t = T::new();
    t.w(XSTATE, 0x13ff_0000);
    t.w(0x47a8, 0x2000_0000);
    run(&mut t, 0x0020_0121, 1, 2, 9, 2);
    t.w(0x70 + GO, 0x0a0b_0c0d);
    assert_eq!(row(&t, 2, 0, 11), [0, 10, 11, 12, 13, 10, 11, 12, 13, 10, 0]);
    t.w(0x1c, 3);
    t.w(0x70 + GO, 0x0102_0304);
    assert_eq!(row(&t, 3, 0, 11), [0, 1, 2, 3, 4, 1, 2, 3, 4, 1, 0]);
    assert_eq!(t.px(1, 4), 0, "one row for each store");
    assert_eq!(t.r(0x0c), 1, "XSTARTI is not moved");
}

#[test]
fn plain_spans_and_rectangles_take_a_zero_command_operation_from_xstate() {
    let mut t = T::new();
    t.fill(0, 0, 3, 1, 0xf0);
    t.w(XSTATE, 0x06ff_0000);
    t.w(0x38, 0x0f);
    run(&mut t, 0x0000_0121, 0, 0, 3, 0);
    t.w(COMMAND + GO, 0x0000_0121);
    assert_eq!(row(&t, 0, 0, 4), [0xff; 4], "span: XOR");
    run(&mut t, 0x0000_0329, 0, 1, 3, 1);
    t.w(COMMAND + GO, 0x0000_0329);
    assert_eq!(row(&t, 1, 0, 4), [0xff; 4], "rectangle: XOR");
}

#[test]
fn a_tile_takes_its_operation_and_mask_from_xstate() {
    let mut t = T::new();
    t.w(0x47a8, 0x2000_0000);
    t.fill(0, 0, 3, 0, 0xff);
    t.w(XSTATE, 0x110f_0000);
    run(&mut t, 0x0020_0121, 0, 0, 3, 0);
    t.w(0x70 + GO, 0x1122_3344);
    assert_eq!(row(&t, 0, 0, 4), [0xf1, 0xf2, 0xf3, 0xf4], "AND, low four planes");
}

#[test]
fn only_the_pixel_plane_group_changes_the_frame_buffer() {
    let mut t = T::new();
    t.w(0x38, 5);
    t.w(0x47a8, 0x4000_0000);
    t.fill(0, 0, 3, 0, 5);
    assert_eq!(t.px(0, 0), 0, "the overlay planes are apart");
    assert_eq!(t.0.overlay[..5], [1, 1, 1, 1, 0], "and keep two bits");
    t.w(0x47a8, 0x6000_0000);
    t.fill(0, 0, 3, 0, 5);
    assert_eq!(t.px(3, 0), 0, "so are the window-id planes");
    t.w(0x47a8, 0x2000_0000);
    t.fill(0, 0, 3, 0, 5);
    assert_eq!(t.px(3, 0), 5);
}

const AUX1_SINGLE: u32 = 0x202;
/// Double-buffered, drawing to buffer 0 (GL_FRONT, not swapped).
const AUX1_DOUBLE: u32 = 0x226;
/// A GL context: its AUX1 and the full write mask it stores with it.
fn gl(t: &mut T, aux1: u32) {
    t.w(AUX1, aux1);
    t.w(0x78, 0xff);
}

const RGB_CLEAR: u32 = 0x3000_4329;
const RGB_CLEAR_DITHERED: u32 = 0x3000_c329;

/// The float the GL stores for colour `c`: 6144.0 plus `c`, low 20 bits kept.
fn col(c: f64) -> u32 {
    0x45c0_0000 + (c * 2048.0) as u32
}

/// Clear columns 0..=3 of rows 0..=3 with the three colours (R, G, B) and `cmd`.
fn rgb_clear(t: &mut T, cmd: u32, rgb: [f64; 3]) {
    for (off, c) in [(0x3c, rgb[0]), (0x44, rgb[1]), (0x4c, rgb[2])] {
        t.w(off, col(c));
    }
    run(t, cmd, 0, 0, 3, 3);
    t.w(COMMAND + GO, cmd);
}

#[test]
fn an_rgb_clear_keeps_the_top_bits_of_each_channel() {
    let mut t = T::new();
    gl(&mut t, AUX1_SINGLE);
    // Red 7:5, blue 4:3, green 2:0: 180 is level 5 of 8, 170 is level 2 of 4.
    rgb_clear(&mut t, RGB_CLEAR, [180.0, 180.0, 170.0]);
    assert_eq!(t.quad(), [0xb5; 4]);
    // Rounding would give 2 for 63, 3 for 100.5 and 6 for 223.
    rgb_clear(&mut t, RGB_CLEAR, [63.0, 223.0, 100.5]);
    assert_eq!(t.px(2, 2), 1 << 5 | 1 << 3 | 6);
    gl(&mut t, AUX1_DOUBLE);
    // Red 3, green 2:1, blue 0: the pixel is the low nibble, buffer 0.
    rgb_clear(&mut t, RGB_CLEAR, [200.0, 170.0, 100.0]);
    assert_eq!(t.px(0, 0) & 0xf, 0b1100);
    rgb_clear(&mut t, RGB_CLEAR, [127.0, 255.0, 128.0]);
    assert_eq!(t.px(1, 1) & 0xf, 0b0110 | 1);
}

#[test]
fn an_out_of_range_colour_saturates_to_383_and_is_negative_above() {
    let mut t = T::new();
    gl(&mut t, AUX1_SINGLE);
    // Integer parts 256 to 383 are colours above 1.0 and draw full scale; 384 to 511
    // are the two's complement of 9 bits, minus 128 to minus 1, and draw 0.
    for (c, full) in [(255.0, true), (256.0, true), (300.0, true), (383.0, true)]
        .into_iter()
        .chain([(384.0, false), (509.0, false), (511.0, false), (0.0, false)])
    {
        rgb_clear(&mut t, RGB_CLEAR, [c; 3]);
        assert_eq!(t.px(0, 0), if full { 0xff } else { 0 }, "{c}");
    }
    // Register bits 19:11 are all there is: 512.0 is 0 again.
    rgb_clear(&mut t, RGB_CLEAR, [512.0 + 255.0, 0.0, 0.0]);
    assert_eq!(t.px(0, 0), 7 << 5);
}

#[test]
fn an_index_clear_ignores_the_rgb_registers_and_the_dither_bit() {
    let mut t = T::new();
    t.w(0x44, col(200.0));
    t.w(0x4c, col(200.0));
    t.w(0x38, 3);
    run(&mut t, 0x3000_8329, 0, 0, 3, 3);
    t.w(COMMAND + GO, 0x3000_8329);
    assert_eq!(t.quad(), [3; 4]);
}

fn ones(t: &T, shift: u32, mask: u8) -> usize {
    (0..4)
        .flat_map(|y| (0..4).map(move |x| (x, y)))
        .filter(|&(x, y)| t.px(x, y) >> shift & mask != 0)
        .count()
}

/// The low nibble of each pixel of the 4 by 4 block whose top left is screen `x0`, `y0`.
fn nibbles(t: &T, x0: usize, y0: usize) -> [[u8; 4]; 4] {
    std::array::from_fn(|y| std::array::from_fn(|x| t.px(x0 + x, y0 + y) & 0xf))
}

#[test]
fn dither_lifts_a_pixel_when_the_bits_below_its_field_beat_the_matrix() {
    let mut t = T::new();
    gl(&mut t, AUX1_SINGLE);
    // Red is 3 bits: 18 scales to (18 >> 1) - (18 >> 4) = 8, level 0 and compare value 8,
    // above the eight matrix entries 0 to 7 and no others.
    rgb_clear(&mut t, RGB_CLEAR_DITHERED, [18.0; 3]);
    assert_eq!(ones(&t, 5, 7), 8);
    // 240 scales to 105: level 6, compare value 9, lifted to 7 where the entry is 0 to 8.
    rgb_clear(&mut t, RGB_CLEAR_DITHERED, [240.0; 3]);
    let lifted = (0..16).filter(|&i| t.px(i % 4, i / 4) >> 5 == 7).count();
    assert_eq!(lifted, 9);
    // Full scale has no fraction left, so the lift cannot carry past the top of a field.
    rgb_clear(&mut t, RGB_CLEAR_DITHERED, [255.0; 3]);
    assert_eq!(nibbles(&t, 0, 0), [[0xf; 4]; 4]);
    assert_eq!(t.quad(), [7 << 5 | 3 << 3 | 7; 4]);
    // Without the dither bit the same colour is truncated.
    rgb_clear(&mut t, RGB_CLEAR, [18.0; 3]);
    assert_eq!(ones(&t, 5, 7), 0);
}

#[test]
fn the_four_bit_window_dithers_with_the_rex3_matrix() {
    let mut t = T::new();
    gl(&mut t, AUX1_DOUBLE);
    // Each channel is lifted where the matrix entry is below its compare value (red 8,
    // green 3, blue 4); the nibble is red 3, green 2:1, blue 0.
    rgb_clear(&mut t, RGB_CLEAR_DITHERED, [128.0, 100.0, 64.0]);
    let expect = [
        [0xd, 0x2, 0xd, 0x2],
        [0x2, 0xa, 0x2, 0xa],
        [0xb, 0x2, 0xd, 0x2],
        [0x2, 0xa, 0x2, 0xa],
    ];
    assert_eq!(nibbles(&t, 0, 0), expect);
}

#[test]
fn the_dither_pattern_follows_the_window_not_the_screen() {
    let mut t = T::new();
    gl(&mut t, AUX1_DOUBLE);
    // The window's origin at screen (1, 2): the block drawn from window (0, 0) is the same
    // pattern as at the screen origin.
    t.w(XYWIN, 0x0801_0802);
    rgb_clear(&mut t, RGB_CLEAR_DITHERED, [128.0, 100.0, 64.0]);
    assert_eq!(
        nibbles(&t, 1, 2),
        [
            [0xd, 0x2, 0xd, 0x2],
            [0x2, 0xa, 0x2, 0xa],
            [0xb, 0x2, 0xd, 0x2],
            [0x2, 0xa, 0x2, 0xa],
        ]
    );
}

/// The slope register image of `m` steps a pixel: 6144.0 plus `m`, or minus 6144.0.
fn slope(m: f64) -> u32 {
    if m < 0.0 {
        0xc5c0_0000 + (-m * 2048.0) as u32
    } else {
        0x45c0_0000 + (m * 2048.0) as u32
    }
}

#[test]
fn slope_registers_keep_bit_31_as_the_sign_and_read_back_in_bit_20() {
    let mut t = T::new();
    for (written, read) in [
        (0x45c0_0800, 0x800),
        (0xc5c0_0800, 0x1f_f800),
        (0xc5d0_0800, 0x1f_f800),
        (0x45c8_0000, 0x18_0000),
        (0x0000_0000, 0),
    ] {
        for off in [0x50, 0x54, 0x58] {
            t.w(off, written);
            assert_eq!(t.r(off), read, "{written:#x} at {off:#x}");
        }
    }
    t.w(0x3c, 0x1234_5678);
    assert_eq!(t.r(0x3c), 0x4_5678);
    t.w(0x38, 0xff);
    assert_eq!(t.r(0x3c), 0x7_f800);
}

/// Colour and slope registers for a row, then `cmd` latched at `y` from `x0` to `x1`.
fn shaded(t: &mut T, cmd: u32, start: [f64; 3], step: [f64; 3], (x0, x1, y): (u32, u32, u32)) {
    for (i, (colour, slope_reg)) in [(0x3c, 0x50), (0x44, 0x54), (0x4c, 0x58)]
        .into_iter()
        .enumerate()
    {
        t.w(colour, col(start[i]));
        t.w(slope_reg, slope(step[i]));
    }
    run(t, cmd, x0, y, x1, y);
}

const SHADED_SPAN: u32 = 0x3002_4121;
const SHADED_PIECE: u32 = 0x3002_05b1;

#[test]
fn a_shaded_span_adds_the_slope_for_every_pixel_from_xstarti() {
    let mut t = T::new();
    gl(&mut t, AUX1_SINGLE);
    // Red rises 32 a pixel (levels 0 to 3), green falls 64 from 255, blue stays 0.
    shaded(
        &mut t,
        SHADED_SPAN | 0x4000,
        [0.0, 255.0, 0.0],
        [32.0, -64.0, 0.0],
        (10, 13, 5),
    );
    t.w(0x1c + GO, 5);
    assert_eq!(
        row(&t, 5, 9, 6),
        [0, 7, 1 << 5 | 5, 2 << 5 | 3, 3 << 5 | 1, 0]
    );
}

#[test]
fn a_flat_span_ignores_the_slope_registers_and_a_shaded_index_span_steps_the_index() {
    let mut t = T::new();
    gl(&mut t, AUX1_SINGLE);
    shaded(&mut t, 0x3000_4121, [64.0; 3], [32.0; 3], (0, 3, 0));
    t.w(0x1c + GO, 0);
    assert_eq!(t.quad(), [2 << 5 | 1 << 3 | 2; 4]);
    shaded(
        &mut t,
        0x3002_0121,
        [10.0, 0.0, 0.0],
        [2.0, 0.0, 0.0],
        (0, 3, 1),
    );
    t.w(0x1c + GO, 1);
    assert_eq!(row(&t, 1, 0, 4), [10, 12, 14, 16]);
}

#[test]
fn a_slope_steps_the_colour_past_255_and_the_pixel_saturates() {
    let mut t = T::new();
    gl(&mut t, AUX1_SINGLE);
    // 250, 254 then 258: the third is past 255 and saturates to full scale.
    shaded(
        &mut t,
        SHADED_SPAN | 0x4000,
        [250.0, 0.0, 0.0],
        [4.0, 0.0, 0.0],
        (0, 2, 0),
    );
    t.w(0x1c + GO, 0);
    assert_eq!(row(&t, 0, 0, 3), [7 << 5; 3]);
}

#[test]
fn a_shaded_index_span_saturates_the_same_way() {
    let mut t = T::new();
    gl(&mut t, AUX1_SINGLE);
    shaded(
        &mut t,
        0x3002_0121,
        [250.0, 0.0, 0.0],
        [4.0, 0.0, 0.0],
        (0, 2, 0),
    );
    t.w(0x1c + GO, 0);
    assert_eq!(row(&t, 0, 0, 3), [250, 254, 255]);
}

#[test]
fn masked_pixels_still_step_the_colour() {
    let mut t = T::new();
    gl(&mut t, AUX1_SINGLE);
    shaded(
        &mut t,
        SHADED_PIECE | 0x4000,
        [0.0; 3],
        [32.0, 0.0, 0.0],
        (100, 103, 2),
    );
    t.w(0x60 + GO, 0xa000_0000);
    assert_eq!(row(&t, 2, 100, 4), [0, 0, 2 << 5, 0]);
}

#[test]
fn shadecontinue_carries_the_colour_into_the_next_32_pixel_piece() {
    for (cmd, level) in [(SHADED_PIECE | 0x10_4000, 4), (SHADED_PIECE | 0x4000, 0)] {
        let mut t = T::new();
        gl(&mut t, AUX1_SINGLE);
        // Red climbs 4 a pixel over 40 pixels: the second piece starts at 128.
        shaded(&mut t, cmd, [0.0; 3], [4.0, 0.0, 0.0], (100, 139, 3));
        t.w(0x60 + GO, 0xffff_ffff);
        t.w(0x60 + GO, 0xffff_ffff);
        assert_eq!(t.px(131, 3) >> 5, 3, "{cmd:#x}");
        assert_eq!(t.px(132, 3) >> 5, level, "{cmd:#x}");
    }
}

#[test]
fn lrqpoly_draws_as_if_clear_and_is_not_reported() {
    let mut t = T::new();
    gl(&mut t, AUX1_SINGLE);
    t.w(0x3c, col(64.0));
    run(&mut t, 0x3200_4329, 0, 0, 1, 0);
    assert_eq!(t.0.write(COMMAND + GO, 0x3200_4329), Ok(()));
    assert_eq!(t.px(1, 0), 2 << 5);
}

/// SMASK1's rectangle: x 3 to 7, y 2 to 5, inclusive.
fn smask(t: &mut T, aux2: u32) {
    t.w(0x7c, 7 << 16 | 3);
    t.w(0x80, 5 << 16 | 2);
    t.w(0x47a8, aux2);
}

fn painted(t: &T, c: u8) -> Vec<(usize, usize)> {
    (0..16)
        .flat_map(|y| (0..16).map(move |x| (x, y)))
        .filter(|&(x, y)| t.px(x, y) == c)
        .collect()
}

#[test]
fn smask1_clips_every_draw_to_its_rectangle_in_screen_coordinates() {
    let inside: Vec<_> = (2..=5).flat_map(|y| (3..=7).map(move |x| (x, y))).collect();
    for origin in [0x0800_0800, 0x0802_0802] {
        let mut t = T::new();
        t.w(0x38, 5);
        t.w(0x47fc, origin);
        smask(&mut t, 0x2000_0011);
        t.fill(0, 0, 15, 15, 5);
        // The origin moves what is drawn, not the mask.
        assert_eq!(painted(&t, 5), inside, "fill, origin {origin:#x}");
    }
    let mut t = T::new();
    t.w(0x38, 5);
    smask(&mut t, 0x2000_0011);
    run(&mut t, 0x3000_0121, 0, 3, 15, 3);
    t.w(0x1c + GO, 3);
    run(&mut t, 0x3000_0001, 0, 9, 0, 0);
    t.w(COMMAND + GO, 0x3000_0001);
    run(&mut t, 0x3000_0001, 4, 4, 0, 0);
    t.w(COMMAND + GO, 0x3000_0001);
    assert_eq!(
        painted(&t, 5),
        (3..=7).map(|x| (x, 3)).chain([(4, 4)]).collect::<Vec<_>>()
    );
}

/// Screen mask `n` (0 to 3, the register pairs SMASK1 to SMASK4) as x 0..=x1, y 0..=y1.
fn rect_mask(t: &mut T, n: u64, (x0, x1): (u32, u32), (y0, y1): (u32, u32)) {
    let at = [0x7c, 0x4790, 0x4798, 0x47a0][n as usize];
    t.w(at, x1 << 16 | x0);
    t.w(at + 4, y1 << 16 | y0);
}

#[test]
fn a_disabled_screen_mask_clips_nothing_and_a_clear_polarity_bit_means_outside() {
    let mut t = T::new();
    t.w(0x38, 5);
    smask(&mut t, 0x2000_0010);
    t.fill(0, 0, 15, 15, 5);
    assert_eq!(painted(&t, 5).len(), 256, "enable bit clear");
    // Enabled with the polarity bit clear: every pixel but the rectangle's.
    smask(&mut t, 0x2000_0001);
    t.w(0x38, 6);
    t.fill(0, 0, 15, 15, 6);
    let outside: Vec<_> = (0..16)
        .flat_map(|y| (0..16).map(move |x| (x, y)))
        .filter(|&(x, y)| !((3..=7).contains(&x) && (2..=5).contains(&y)))
        .collect();
    assert_eq!(painted(&t, 6), outside);
}

#[test]
fn an_outside_mask_removes_its_rectangle_from_the_window_box() {
    // The page's check for the X server's obscured-area words: 0xff13.
    let mut t = T::new();
    t.w(0x38, 5);
    rect_mask(&mut t, 0, (0, 7), (0, 7));
    rect_mask(&mut t, 1, (2, 3), (2, 3));
    t.w(0x47a8, 0x2000_ff13);
    t.fill(0, 0, 15, 15, 5);
    let want: Vec<_> = (0..8)
        .flat_map(|y| (0..8).map(move |x| (x, y)))
        .filter(|&(x, y)| !((2..=3).contains(&x) && (2..=3).contains(&y)))
        .collect();
    assert_eq!(painted(&t, 5), want);
}

#[test]
fn inside_masks_two_to_four_pass_a_pixel_when_any_of_them_holds_it() {
    let mut t = T::new();
    t.w(0x38, 5);
    rect_mask(&mut t, 0, (0, 9), (0, 9));
    rect_mask(&mut t, 1, (1, 2), (1, 2));
    rect_mask(&mut t, 2, (6, 7), (6, 7));
    // Masks 0 to 2 enabled, all inside: the X server's two-rectangle word.
    t.w(0x47a8, 0x2000_ff77);
    t.fill(0, 0, 15, 15, 5);
    let want: Vec<_> = [(1, 1), (2, 1), (1, 2), (2, 2), (6, 6), (7, 6), (6, 7), (7, 7)].into();
    assert_eq!(painted(&t, 5), want);
}

/// CID plane (group 3) value 1 in x 4..=5, y 4..=5, 0 elsewhere.
fn cid_square(t: &mut T) {
    t.w(0x47a8, 0x6000_0000);
    t.fill(4, 4, 5, 5, 1);
}

#[test]
fn the_cid_plane_is_written_by_plane_group_3_and_is_not_displayed() {
    let mut t = T::new();
    cid_square(&mut t);
    assert!(t.0.fb.iter().all(|&p| p == 0), "the pixel planes are untouched");
    assert_eq!(t.0.cid.iter().filter(|&&c| c == 1).count(), 4);
    t.w(0x47a8, 0x6000_0000);
    t.fill(4, 4, 4, 4, 7);
    assert_eq!(t.0.cid[4 * WIDTH + 4], 3, "two bits are kept");
}

#[test]
fn a_cid_nibble_passes_only_the_pixels_whose_cid_plane_value_has_its_bit() {
    let mut t = T::new();
    cid_square(&mut t);
    t.w(0x38, 9);
    rect_mask(&mut t, 0, (0, 15), (0, 15));
    // 0xf1 | (1 << 1) << 8: the kernel's word for a window whose CID is 1.
    t.w(0x47a8, 0x2000_02f1);
    t.fill(0, 0, 15, 15, 9);
    assert_eq!(painted(&t, 9), [(4, 4), (5, 4), (4, 5), (5, 5)]);
    t.w(0x47a8, 0x2000_0ff1);
    t.fill(0, 0, 15, 15, 9);
    assert_eq!(painted(&t, 9).len(), 256, "0xf passes every pixel");
}

#[test]
fn a_cid_nibble_on_masks_two_to_four_is_reported_once() {
    let mut t = T::new();
    t.w(0x38, 5);
    rect_mask(&mut t, 0, (0, 15), (0, 15));
    rect_mask(&mut t, 1, (0, 15), (0, 15));
    // Mask 1 enabled with a nibble of 1: only the first mask's nibble is applied.
    t.w(0x47a8, 0x2000_1f33);
    run(&mut t, FILL, 0, 0, 3, 3);
    assert_eq!(t.0.write(0x88 + GO, 3), Err(Unimp::ClipCid(0x2000_1f33)));
    run(&mut t, FILL, 0, 0, 3, 3);
    assert_eq!(t.0.write(0x88 + GO, 3), Ok(()), "once");
}

#[test]
fn the_write_mask_is_rwmask_or_xstates_mask_on_every_draw() {
    let mut t = T::new();
    // The page's two checks: RWMASK 0 with an XSTATE mask draws, with both empty nothing does.
    t.w(0x08, 0x03ff_0000);
    t.w(0x78, 0);
    t.w(0x38, 0x5a);
    run(&mut t, 0x329, 0, 0, 3, 0);
    t.w(0x88 + GO, 0);
    assert_eq!(t.quad(), [0x5a; 4], "XSTATE's mask alone");
    t.w(0x08, 0);
    t.fill(0, 0, 3, 0, 0xff);
    assert_eq!(t.quad(), [0x5a; 4], "both masks empty");
    // RWMASK alone, whether or not AUX1 marks a GL context.
    for aux1 in [0, AUX1_SINGLE] {
        t.w(AUX1, aux1);
        t.w(0x78, 0x0f);
        t.fill(0, 0, 3, 0, 0x3c);
        assert_eq!(t.quad(), [0x5c; 4], "RWMASK alone, AUX1 {aux1:#x}");
        t.w(0x78, 0);
        t.fill(0, 0, 3, 0, 0xa5);
        assert_eq!(t.quad(), [0x5c; 4], "glDrawBuffer(GL_NONE)");
        t.fill(0, 0, 3, 0, 0x5a);
        t.w(0x78, 0x0f);
    }
    // The two masks are ORed.
    t.w(0x08, 0x00f0_0000);
    t.fill(0, 0, 3, 0, 0x00);
    assert_eq!(t.quad(), [0x00; 4]);
}

#[test]
fn host_data_takes_the_same_write_mask() {
    let mut t = T::new();
    t.w(0x08, 0);
    t.w(0x78, 0);
    run(&mut t, 0x0020_00a9 | 3 << 28, 10, 20, 13, 20);
    t.w(0x70 + GO, 0x0102_0304);
    assert_eq!(row(&t, 20, 10, 4), [0; 4], "PutImage with both masks empty");
    t.w(0x78, 0x03);
    run(&mut t, 0x0020_00a9 | 3 << 28, 10, 20, 13, 20);
    t.w(0x70 + GO, 0x0102_0304);
    assert_eq!(row(&t, 20, 10, 4), [1, 2, 3, 0], "RWMASK's planes");
    t.w(0x78, 0);
    t.w(0x08, 0x0330_0000);
    run(&mut t, 0x0020_0121, 0, 0, 3, 0);
    t.w(0x70 + GO, 0x3f3f_3f3f);
    assert_eq!(row(&t, 0, 0, 4), [0x30; 4], "a tile takes XSTATE's");
}

#[test]
fn double_buffer_destinations_steer_the_low_four_bits_into_a_nibble() {
    // GL_FRONT and GL_BACK, each way round after a swap, then both and neither.
    for (aux1, want) in [(0x226, 0xac), (0x23a, 0xc5), (0x22e, 0xcc), (0x222, 0xa5)] {
        let mut t = T::new();
        gl(&mut t, 0x202);
        t.fill(0, 0, 3, 0, 0xa5);
        gl(&mut t, aux1);
        t.w(0x78, 0x0f);
        t.fill(0, 0, 3, 0, 0x3c);
        assert_eq!(t.quad(), [want; 4], "AUX1 {aux1:#x}");
    }
}

#[test]
fn a_nibble_write_takes_its_plane_mask_and_operation_in_four_bits() {
    let mut t = T::new();
    gl(&mut t, 0x202);
    t.fill(0, 0, 3, 0, 0xa5);
    gl(&mut t, 0x23a);
    t.w(0x08, 0);
    t.w(0x78, 0x03);
    t.fill(0, 0, 3, 0, 0x0f);
    assert_eq!(
        t.quad(),
        [0xb5; 4],
        "high nibble 0xa keeps bits 3:2, takes 1:0"
    );
    t.w(0x78, 0x0f);
    run(&mut t, 6 << 28 | 0x329, 0, 0, 3, 0);
    t.w(0x88 + GO, 0);
    assert_eq!(t.quad(), [0x45; 4], "xor with the high nibble");
}

#[test]
fn a_double_buffered_window_shows_the_nibble_its_mode_word_names() {
    let mut t = T::new();
    t.fill(0, 0, 3, 0, 0xa5);
    paint_bank(&mut t, 3, 0x5, [1, 1, 1]);
    paint_bank(&mut t, 3, 0xa, [2, 2, 2]);
    paint_bank(&mut t, 3, 0xa5, [3, 3, 3]);
    vc1_put(&mut t, 0, 0x40, &[0x09, 0x00]);
    vc1_put(&mut t, 2, 0x900, &[0x20, 0x00]);
    // One run: display id 1 from the left edge.
    vc1_put(&mut t, 2, 0x2000, &[0, 1, 0, 1]);
    t.port(RWVC1, 6, 0xfc);
    t.port(RWDAC, 2, 0xff);
    for (word, want) in [(0x0f, 0x020202), (0x0d, 0x010101), (0x0e, 0x030303)] {
        vc1_put(&mut t, 1, 2, &[0x03, word]);
        assert_eq!(shown(&t, &[0, 3]), [want; 2], "mode word {word:#x}");
    }
}

/// A line: the ends, the minor start as a float and the slope image, then the
/// command at SET and again at its GO alias.
fn line(t: &mut T, cmd: u32, (a, b): (u32, u32), minor: (u32, u32)) {
    let y_major = cmd & 0x200 != 0;
    let (start, end, frac) = if y_major {
        (0x1c, 0x88, 0x10)
    } else {
        (0x0c, 0x84, 0x20)
    };
    t.w(start, a);
    t.w(end, b);
    t.w(frac, minor.0);
    t.w(0x30, minor.1);
    t.w(COMMAND, cmd);
    t.w(COMMAND + GO, cmd);
}

#[test]
fn a_line_accumulates_the_minor_coordinate_without_rounding() {
    let mut t = T::new();
    t.w(0x38, 7);
    // y 4096.0 + 5.75 stepping 256.0 + 0.5: 5.75, 6.25, 6.75, 7.25.
    line(&mut t, 0x3000_0141, (10, 13), (0x4580_2e00, 0x4380_4000));
    let hit: Vec<_> = (0..16)
        .flat_map(|y| (8..16).map(move |x| (x, y)))
        .filter(|&(x, y)| t.px(x, y) == 7)
        .collect();
    assert_eq!(hit, [(10, 5), (11, 6), (12, 6), (13, 7)]);
}

#[test]
fn lines_run_either_way_along_either_axis_and_a_negative_slope_has_bit_31() {
    let mut t = T::new();
    t.w(0x38, 7);
    // Right to left, y falling 0.5 a pixel from 7.25.
    line(&mut t, 0x3000_0141, (13, 10), (0x4580_3a00, 0xc380_4000));
    for p in [(13, 7), (12, 6), (11, 6), (10, 5)] {
        assert_eq!(t.px(p.0, p.1), 7, "{p:?}");
    }
    // y-major, top to bottom, x from 10.5 falling 0.25 a row.
    let mut t = T::new();
    t.w(0x38, 7);
    line(&mut t, 0x3000_0201, (4, 7), (0x4580_5400, 0xc380_2000));
    for p in [(10, 4), (10, 5), (10, 6), (9, 7)] {
        assert_eq!(t.px(p.0, p.1), 7, "{p:?}");
    }
}

#[test]
fn a_smooth_line_steps_the_colour_per_major_pixel_and_runs_on_the_last_go_store() {
    let mut t = T::new();
    gl(&mut t, AUX1_SINGLE);
    // The GL's order: colours and slopes, the command at SET, then SLOPEBLUE's GO alias.
    for (off, v) in [
        (0x3c, col(0.0)),
        (0x50, slope(32.0)),
        (0x44, col(0.0)),
        (0x54, slope(0.0)),
        (0x4c, col(0.0)),
    ] {
        t.w(off, v);
    }
    t.w(0x58, slope(0.0));
    t.w(0x0c, 20);
    t.w(0x84, 23);
    t.w(0x20, 0x4580_0000);
    t.w(0x30, 0x4380_0000);
    t.w(COMMAND, 0x3002_4141);
    assert_eq!(row(&t, 0, 20, 4), [0; 4], "SET runs nothing");
    t.w(0x58 + GO, slope(0.0));
    assert_eq!(row(&t, 0, 20, 4), [0, 1 << 5, 2 << 5, 3 << 5]);
}

#[test]
fn a_stippled_line_follows_lspattern_msb_first() {
    let mut t = T::new();
    t.w(0x38, 7);
    t.w(0x64, 0xa000_0000);
    t.w(0x68, 0x101);
    line(&mut t, 0x3000_0941, (30, 35), (0x4580_0000, 0x4380_0000));
    assert_eq!(row(&t, 0, 30, 6), [7, 0, 7, 0, 0, 0]);
}

const LSCONTINUE: u32 = 0x2000;

/// A stippled x-major line on row 0, from `a` to `b`, with LSADVLAST as both clients set it.
fn stippled(t: &mut T, extra: u32, a: u32, b: u32) {
    line(t, 0x3000_1941 | extra, (a, b), (0x4580_0000, 0x4380_0000));
}

#[test]
fn a_stipple_draw_starts_at_bit_31_and_lscontinue_carries_the_position_on() {
    let mut t = T::new();
    t.w(0x38, 7);
    t.w(0x64, 0xa000_0000);
    t.w(0x68, 0x101);
    stippled(&mut t, 0, 30, 32);
    assert_eq!(row(&t, 0, 30, 3), [7, 0, 7]);
    stippled(&mut t, 0, 40, 42);
    assert_eq!(row(&t, 0, 40, 3), [7, 0, 7], "no LSCONTINUE: bit 31 again");
    // The joint: three bits are used, so the next piece starts at bit 28.
    stippled(&mut t, 0, 50, 52);
    stippled(&mut t, LSCONTINUE, 53, 56);
    assert_eq!(row(&t, 0, 50, 7), [7, 0, 7, 0, 0, 0, 0]);
}

#[test]
fn a_no_op_go_store_loads_the_stipple_position_from_lspattern() {
    let mut t = T::new();
    t.w(0x38, 7);
    t.w(0x64, 0xa000_0000);
    t.w(0x68, 0x101);
    stippled(&mut t, 0, 10, 12);
    t.w(0x64, 0xf000_0000);
    t.w(COMMAND + GO, 0);
    stippled(&mut t, LSCONTINUE, 20, 23);
    assert_eq!(row(&t, 0, 20, 5), [7, 7, 7, 7, 0], "bit 31 first, new pattern");
    stippled(&mut t, LSCONTINUE, 30, 31);
    assert_eq!(row(&t, 0, 30, 2), [0, 0], "and it carries on from there");
}

/// The pixels `a..=b` of row 0 that a stippled line painted, as offsets from `a`.
fn lit(t: &T, a: usize, n: usize) -> Vec<usize> {
    (0..n).filter(|&i| t.px(a + i, 0) == 7).collect()
}

#[test]
fn the_stipple_length_is_field_plus_17_and_bits_below_it_are_ignored() {
    let mut t = T::new();
    t.w(0x38, 7);
    t.w(0x64, 0x8000_0001);
    t.w(0x68, 0x3_0101);
    stippled(&mut t, 0, 0, 39);
    assert_eq!(lit(&t, 0, 40), [0, 20], "length 20: bit 31 at k = 0 and 20");
    t.w(0x68, 0x101);
    stippled(&mut t, 0, 100, 139);
    assert_eq!(lit(&t, 100, 40), [0, 17, 34], "field 0 is length 17, not 32");
    t.w(0x68, 0xf_0101);
    stippled(&mut t, 0, 200, 239);
    assert_eq!(lit(&t, 200, 40), [0, 31, 32], "length 32 reaches bit 0 at k = 31");
}

#[test]
fn a_line_holds_each_bit_for_the_reload_byte_and_the_first_for_the_live_byte() {
    let mut t = T::new();
    t.w(0x38, 7);
    t.w(0x64, 0xa000_0000);
    t.w(0x68, 0xf_0303);
    stippled(&mut t, 0, 0, 11);
    assert_eq!(lit(&t, 0, 12), [0, 1, 2, 6, 7, 8]);
    // A reload of 0 is 256 pixels (approximation), so four pixels all take bit 31.
    t.w(0x68, 0xf_0000);
    stippled(&mut t, 0, 100, 103);
    assert_eq!(lit(&t, 100, 4), [0, 1, 2, 3]);
    // Live 3, reload 2 (length 17): the first bit is held 3 pixels, then 2 each.
    t.w(0x64, 0x8000_0000);
    t.w(0x68, 0x0_0203);
    stippled(&mut t, 0, 200, 239);
    assert_eq!(lit(&t, 200, 40), [0, 1, 2, 35, 36]);
}

/// A stippled x-major line on row 0 without LSADVLAST.
fn unadvanced(t: &mut T, extra: u32, a: u32, b: u32) {
    line(t, 0x3000_0941 | extra, (a, b), (0x4580_0000, 0x4380_0000));
}

#[test]
fn fills_take_one_pixel_a_bit_whatever_the_repeat_byte() {
    let mut t = T::new();
    t.w(0x38, 7);
    t.w(0x64, 0xa000_0000);
    t.w(0x68, 0xf_0505);
    run(&mut t, 0x3000_0921, 0, 4, 5, 4);
    t.w(0x88 + GO, 4);
    assert_eq!(row(&t, 4, 0, 6), [7, 0, 7, 0, 0, 0], "spans");
    run(&mut t, 0x3000_09a9, 0, 5, 5, 5);
    t.w(0x88 + GO, 5);
    t.w(0x64 + GO, 0xa000_0000);
    assert_eq!(row(&t, 5, 0, 6), [7, 0, 7, 0, 0, 0], "rows");
}

#[test]
fn lsadvlast_takes_the_last_pixels_step_and_without_it_lscontinue_repeats_the_bit() {
    let mut t = T::new();
    t.w(0x38, 7);
    t.w(0x64, 0xa000_0000);
    t.w(0x68, 0x101);
    stippled(&mut t, 0, 0, 2);
    stippled(&mut t, LSCONTINUE, 10, 10);
    assert_eq!(t.px(10, 0), 0, "bit 28 follows the three pixels");
    unadvanced(&mut t, 0, 20, 22);
    unadvanced(&mut t, LSCONTINUE, 30, 30);
    assert_eq!(
        t.px(30, 0),
        7,
        "the last pixel's step is not taken: bit 29 again"
    );
}

#[test]
fn the_save_command_writes_the_working_stipple_back_for_the_copies_of_a_wide_line() {
    let mut t = T::new();
    t.w(0x38, 7);
    t.w(0x64, 0xa000_0000);
    t.w(0x68, 0x0_0303);
    stippled(&mut t, 0, 0, 3);
    // The save, as the wide-line code stores it: opcode 2 with LSCONTINUE at COMMAND's GO.
    t.w(COMMAND + GO, 0x2002);
    assert_eq!(t.r(0x64), 0x4000_8000, "bit 1 is next, rotated to the top");
    assert_eq!(t.r(0x68), 0x0_0302, "two pixels left on it");
    // Each copy, without LSCONTINUE, starts where the line stood.
    for (a, b) in [(100, 103), (200, 203)] {
        stippled(&mut t, 0, a, b);
        assert_eq!(lit(&t, a as usize, 4), [2, 3], "copy at {a}");
    }
    // The GL then rewrites both registers; the next segment starts from the top.
    t.w(0x68, 0x0_0303);
    t.w(0x64, 0xa000_0000);
    stippled(&mut t, 0, 300, 303);
    assert_eq!(lit(&t, 300, 4), [0, 1, 2]);
}

#[test]
fn lscontinue_carries_the_pixel_count_on_through_the_repeat() {
    let mut t = T::new();
    t.w(0x38, 7);
    t.w(0x64, 0xa000_0000);
    t.w(0x68, 0xf_0303);
    stippled(&mut t, 0, 0, 3);
    stippled(&mut t, LSCONTINUE, 10, 13);
    // k = 4 to 7: bit 31 - 1 (clear) for 4 and 5, then bit 31 - 2 (set) for 6 and 7.
    assert_eq!(lit(&t, 10, 4), [2, 3]);
    stippled(&mut t, 0, 20, 21);
    assert_eq!(lit(&t, 20, 2), [0, 1], "a draw without it restarts at k = 0");
    t.w(0x64, 0xa000_0000);
    t.w(COMMAND + GO, 0);
    stippled(&mut t, LSCONTINUE, 30, 31);
    assert_eq!(lit(&t, 30, 2), [0, 1], "and so does the no-op GO store");
}

#[test]
fn a_stippled_fill_row_takes_the_length_from_lsmode() {
    let mut t = T::new();
    t.w(0x38, 7);
    t.w(0x68, 0x1_0000);
    run(&mut t, 0x3000_09a9, 0, 5, 39, 5);
    t.w(0x88 + GO, 5);
    t.w(0x64 + GO, 0x8000_0000);
    assert_eq!(
        (0..40).filter(|&x| t.px(x, 5) == 7).collect::<Vec<_>>(),
        [0, 18, 36],
        "length 18"
    );
}

#[test]
fn unequal_repeat_bytes_and_a_zero_repeat_are_modelled_not_reported() {
    for mode in [0xf_0302, 0x1_0000, 0xf_0101] {
        let mut t = T::new();
        t.w(0x64, 0xffff_ffff);
        t.w(0x68, mode);
        t.w(0x0c, 0);
        t.w(0x84, 3);
        t.w(0x20, 0x4580_0000);
        t.w(0x30, 0x4380_0000);
        t.w(COMMAND, 0x3000_1941);
        assert_eq!(t.0.write(COMMAND + GO, 0x3000_1941), Ok(()), "{mode:#x}");
    }
}

#[test]
fn rgb_points_and_spans_take_the_same_conversion() {
    let mut t = T::new();
    gl(&mut t, AUX1_SINGLE);
    t.w(0x3c, col(180.0));
    t.w(0x44, col(180.0));
    t.w(0x4c, col(170.0));
    run(&mut t, 0x3000_4121, 10, 0, 12, 0);
    t.w(0x1c + GO, 0);
    assert_eq!(row(&t, 0, 9, 5), [0, 0xb5, 0xb5, 0xb5, 0]);
    run(&mut t, 0x3000_4001, 20, 1, 0, 0);
    t.w(COMMAND + GO, 0x3000_4001);
    assert_eq!(t.px(20, 1), 0xb5);
}

#[test]
fn stippled_rows_carry_on_and_step_toward_yendi() {
    let mut t = T::new();
    t.w(0x38, 7);
    run(&mut t, 0x3000_09a9, 2, 9, 7, 7);
    t.w(0x64 + GO, 0xf000_0000);
    t.w(0x64 + GO, 0xf000_0000);
    assert_eq!(row(&t, 9, 2, 6), [7, 7, 7, 7, 0, 0]);
    assert_eq!(row(&t, 8, 2, 4), [7, 7, 7, 7]);
}

#[test]
fn a_stippled_fill_draws_a_row_only_for_each_lspattern_go_store() {
    let mut t = T::new();
    t.w(0x38, 7);
    run(&mut t, 0x3000_09a9, 0, 5, 5, 4);
    t.w(0x88 + GO, 4);
    t.w(0x64, 0xa000_0000);
    t.r(0x84 + GO);
    assert!(t.0.fb.iter().all(|&p| p == 0), "no other GO alias draws");
    t.w(0x64 + GO, 0xa000_0000);
    t.w(0x64 + GO, 0x5000_0000);
    assert_eq!(row(&t, 5, 0, 6), [7, 0, 7, 0, 0, 0]);
    assert_eq!(row(&t, 4, 0, 6), [0, 7, 0, 7, 0, 0]);
}

#[test]
fn the_opaque_stippled_fill_paints_xstate_bits_15_to_8_where_the_pattern_is_clear() {
    let mut t = T::new();
    t.w(XSTATE, 0x00ff_0307);
    run(&mut t, 0x3040_09a9, 0, 5, 3, 5);
    t.w(0x64 + GO, 0xa000_0000);
    assert_eq!(row(&t, 5, 0, 5), [7, 3, 7, 3, 0]);
}

#[test]
fn copy_runs_with_its_corners_in_either_order_and_both_scroll_ways() {
    let mut t = T::new();
    for x in 0..6 {
        t.fill(x, 5, x, 5, x + 1);
    }
    // Source minus destination is -2: right to left start, as the X server loads it.
    run(&mut t, 0x3008_0329, 7, 5, 2, 5);
    t.w(0x34 + GO, 0x7fe << 16);
    assert_eq!(row(&t, 5, 0, 8), [1, 2, 1, 2, 3, 4, 5, 6]);
    // And the other way, +2, with the corners left to right.
    run(&mut t, 0x3008_0329, 0, 5, 5, 5);
    t.w(0x34 + GO, 2 << 16);
    assert_eq!(row(&t, 5, 0, 8), [1, 2, 3, 4, 5, 6, 5, 6]);
    // Rows: start below end, each row taking the one below it.
    t.fill(0, 6, 0, 6, 9);
    run(&mut t, 0x3008_0329, 0, 6, 0, 5);
    t.w(0x34 + GO, 1);
    assert_eq!((t.px(0, 5), t.px(0, 6)), (9, 0));
}

#[test]
fn xywin_offsets_every_drawn_coordinate() {
    let mut t = T::new();
    assert_eq!(t.r(0x47fc), 0x0800_0800, "reset: no offset");
    t.w(0x47fc, 0x07fc_0801);
    t.fill(4, 10, 7, 10, 3);
    assert_eq!(row(&t, 11, 0, 5), [3, 3, 3, 3, 0]);
    assert_eq!(t.px(4, 11), 0);
}

#[test]
fn copy_with_the_x_servers_window_bracket_reaches_the_left_edge() {
    let mut t = T::new();
    for x in 0..4 {
        t.fill(x, 5, x, 5, x + 1);
    }
    // Destination columns 2..=5 from columns 0..=3: start 9, end 6, origin four lower.
    t.w(0x47fc, 0x07fc_0800);
    run(&mut t, 0x3008_0329, 9, 5, 6, 5);
    t.w(0x34 + GO, 0x7fe << 16);
    t.w(0x47fc, 0x0800_0800);
    assert_eq!(row(&t, 5, 0, 6), [1, 2, 1, 2, 3, 4]);
}

/// The X server's window move, box by box (newport a4e0391): `boxes` are (x1, y1, x2, y2)
/// with x2 and y2 exclusive, `(dx, dy)` is the source minus the destination.
fn drag(t: &mut T, boxes: &[(u32, u32, u32, u32)], (dx, dy): (i32, i32)) {
    t.w(XSTATE, 0x23ff_0000);
    t.w(AUX2, 0x2000_0000);
    t.w(COMMAND, 0x0008_0329);
    let mut shifted = false;
    for &(x1, y1, x2, y2) in boxes {
        let edge = dx < 0 && x1 < 4;
        if shifted != edge {
            t.w(XYWIN, if edge { 0x07fc_0800 } else { 0x0800_0800 });
            shifted = edge;
        }
        let (xs, xe) = match (dx < 0, edge) {
            (false, _) => (x1, x2 - 1),
            (true, false) => (x2 - 1, x1),
            (true, true) => (x2 + 3, x1 + 4),
        };
        let (ys, ye) = if dy >= 0 { (y1, y2 - 1) } else { (y2 - 1, y1) };
        t.w(0x0c, xs);
        t.w(0x84, xe);
        t.w(0x1c, ys);
        t.w(0x88, ye);
        t.w(0x34 + GO, ((dx as u32) << 16) | (dy as u32 & 0xffff));
    }
    t.w(XYWIN, 0x0800_0800);
}

/// The frame buffer after copying each box's source over it, taken from `before` whole.
fn memmoved(before: &[u8], boxes: &[(u32, u32, u32, u32)], (dx, dy): (i32, i32)) -> Vec<u8> {
    let mut out = before.to_vec();
    for &(x1, y1, x2, y2) in boxes {
        for y in y1..y2 {
            for x in x1..x2 {
                let (sx, sy) = (x as i32 + dx, y as i32 + dy);
                if (0..WIDTH as i32).contains(&sx) && (0..HEIGHT as i32).contains(&sy) {
                    out[y as usize * WIDTH + x as usize] = before[sy as usize * WIDTH + sx as usize];
                }
            }
        }
    }
    out
}

/// A frame buffer where no two nearby pixels agree, so a copy off by one shows.
fn scribble(t: &mut T) {
    for (i, p) in t.0.fb.iter_mut().enumerate() {
        *p = (i.wrapping_mul(2_654_435_761) >> 13) as u8 | 1;
    }
}

#[test]
fn a_down_right_drag_replays_as_a_memmove_with_both_xymove_halves_negative() {
    let mut t = T::new();
    scribble(&mut t);
    let before = t.0.fb.clone();
    // The window at (100, 100) to (160, 140) moves by (+20, +15): two bands, bottom band
    // first and its rightmost box first, so the box at the top left goes last.
    let boxes = [
        (150, 135, 180, 155),
        (120, 135, 150, 155),
        (150, 115, 180, 135),
        (120, 115, 150, 135),
    ];
    drag(&mut t, &boxes, (-20, -15));
    assert_eq!(t.r(XYMOVE) & 0x07ff_07ff, 0x7ec_07f1, "both halves negative");
    assert_eq!(t.0.fb, memmoved(&before, &boxes, (-20, -15)).as_slice());
    assert_eq!(t.0.fb[115 * WIDTH + 120], before[100 * WIDTH + 100], "the top-left corner");
}

#[test]
fn an_up_left_drag_replays_as_a_memmove_without_reordering_the_boxes() {
    let mut t = T::new();
    scribble(&mut t);
    let before = t.0.fb.clone();
    let boxes = [(100, 100, 130, 120), (130, 100, 160, 120), (100, 120, 130, 140), (130, 120, 160, 140)];
    drag(&mut t, &boxes, (20, 15));
    assert_eq!(t.0.fb, memmoved(&before, &boxes, (20, 15)).as_slice());
}

#[test]
fn a_drag_at_the_left_edge_brackets_only_the_boxes_that_start_below_x_4() {
    let mut t = T::new();
    scribble(&mut t);
    let before = t.0.fb.clone();
    // A window at (0, 100) moves by (+2, +1); its first two columns are boxes of their own.
    let boxes = [(4, 121, 42, 141), (2, 121, 4, 141), (4, 101, 42, 121), (2, 101, 4, 121)];
    drag(&mut t, &boxes, (-2, -1));
    assert_eq!(t.0.fb, memmoved(&before, &boxes, (-2, -1)).as_slice());
    assert_eq!(t.r(XYWIN), 0x0800_0800, "restored after the last box");
}

fn fifo_count(t: &mut T) -> u32 {
    t.r(0x47f8) >> 8 & 0x1f
}

#[test]
fn configmode_counts_queued_commands_and_drains_with_time() {
    let mut t = T::new();
    t.w(0x47f8, 0xc018_e000);
    t.0.set_time(1000);
    assert_eq!(fifo_count(&mut t), 0);
    for _ in 0..10 {
        t.fill(0, 0, 0, 0, 1);
    }
    assert_eq!(fifo_count(&mut t), 10);
    t.0.set_time(1000 + 4 * FIFO_DRAIN_NS);
    assert_eq!(fifo_count(&mut t), 6);
    t.fill(0, 0, 0, 0, 1);
    assert_eq!(fifo_count(&mut t), 7);
    t.0.set_time(1000 + 100 * FIFO_DRAIN_NS);
    assert_eq!(fifo_count(&mut t), 0);
    assert_eq!(t.r(0x47f8), 0x4018_e000, "level and constants read back");
}

#[test]
fn a_full_fifo_asserts_its_interrupt_until_one_entry_drains() {
    let mut t = T::new();
    t.0.set_time(5000);
    for _ in 0..30 {
        t.fill(0, 0, 0, 0, 1);
    }
    assert_eq!(t.0.fifo_irq(), None);
    for _ in 0..5 {
        t.fill(0, 0, 0, 0, 1);
    }
    assert_eq!(fifo_count(&mut t), 31, "the FIFO never holds more");
    assert_eq!(t.0.fifo_irq(), Some(5000 + FIFO_DRAIN_NS));
    t.0.set_time(5000 + FIFO_DRAIN_NS);
    assert_eq!(t.0.fifo_irq(), None);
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
fn glyph_rows_step_toward_yendi_whichever_way_it_lies() {
    let mut t = T::new();
    t.w(0x38, 6);
    t.w(0x0c, 20);
    t.w(0x84, 24);
    // A driver that sends rows top first stores YENDI above YSTARTI.
    t.w(0x1c, 50);
    t.w(0x88, 52);
    t.w(COMMAND + GO, 0);
    t.w(COMMAND, GLYPH);
    for _ in 0..3 {
        t.w(0x60 + GO, 0xf800_0000);
    }
    let rows: Vec<bool> = (49..=53).map(|r| t.px(20, r) == 6).collect();
    assert_eq!(rows, [false, true, true, true, false]);
    // A row sent past YENDI stays on its row.
    t.w(0x60 + GO, 0xf800_0000);
    assert_eq!(t.px(20, 53), 0);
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

/// One pattern word, 0xCAF01865, at row 5 from x 10 to XENDI `10 + len - 1`: for the 110 pixels
/// from x 5, a 1 where it set the colour (6) and a 0 where not.
fn pattern_row_bits(cmd: u32, len: u32) -> String {
    let mut t = T::new();
    gl(&mut t, AUX1_SINGLE);
    t.0.fb.fill(0x31);
    t.w(0x38, 6);
    t.w(0x0c, 10);
    t.w(0x1c, 5);
    t.w(0x84, 10 + len - 1);
    t.w(0x88, 0);
    t.w(COMMAND + GO, 0);
    t.w(COMMAND, cmd);
    t.w(0x60 + GO, 0xcaf0_1865);
    (0..110)
        .map(|x| if t.0.fb[5 * WIDTH + 5 + x] == 6 { '1' } else { '0' })
        .collect()
}

/// What `pattern_row_bits` shows when the first `n` pixels are drawn from the word repeating
/// every 32.
fn drawn(n: usize) -> String {
    (0..110usize)
        .map(|x| match x.checked_sub(5) {
            Some(i) if i < n && 0xcaf0_1865u32 >> (31 - i % 32) & 1 != 0 => '1',
            _ => '0',
        })
        .collect()
}

#[test]
fn a_pattern_row_that_nothing_continues_runs_to_xendi_repeating_every_32_pixels() {
    // A piece that XYCONTINUE carries on stops at 16 pixels, or 32 with the length bit.
    for (cmd, len, n) in [
        (0x3000_05a9, 100, 100),
        (0x3000_0521, 100, 100),
        (0x3000_0521, 10, 10),
        (0x3000_05a1, 100, 16),
        (0x3000_05b9, 100, 32),
        (0x3000_05b1, 100, 32),
    ] {
        assert_eq!(pattern_row_bits(cmd, len), drawn(n), "{cmd:#x} to {len}");
    }
}

/// Pins an unknown (approximation): the model starts a pattern word at XSTARTI, so XYWIN only
/// moves the row, and a screen-aligned grid would light other columns than 3 mod 32.
#[test]
fn a_pattern_row_in_a_window_at_a_non_zero_origin_starts_its_word_at_xstarti() {
    for (ox, oy) in [(25u32, 25u32), (7, 40)] {
        let mut t = T::new();
        gl(&mut t, AUX1_SINGLE);
        t.w(XYWIN, ox << 16 | oy);
        t.w(0x38, 6);
        t.w(0x84, 0x800 + 100);
        t.w(0x88, 0);
        let starts = [0u32, 3, 5, 40];
        for (row, start) in starts.into_iter().enumerate() {
            t.w(0x0c, 0x800 + start);
            t.w(0x1c, 0x800 + row as u32);
            t.w(COMMAND + GO, 0);
            t.w(COMMAND, 0x3000_0521);
            // The table word rotated by the start x, as the IRIS GL stores it.
            t.w(0x60 + GO, (1u32 << 28).rotate_left(start & 31));
        }
        let want: Vec<_> = (0..starts.len())
            .flat_map(|row| {
                let start = starts[row];
                (start..=100)
                    .filter(|c| c % 32 == 3)
                    .map(move |c| ((c + ox) as usize, row + oy as usize))
            })
            .collect();
        let got: Vec<_> = (0..starts.len() + oy as usize)
            .flat_map(|y| (0..WIDTH).map(move |x| (x, y)))
            .filter(|&(x, y)| t.px(x, y) == 6)
            .collect();
        assert_eq!(got, want, "origin ({ox}, {oy})");
    }
}

#[test]
fn unsupported_commands_and_offsets_are_reported() {
    let mut t = T::new();
    t.w(COMMAND, 0x3000_0007);
    assert_eq!(
        t.0.write(COMMAND + GO, 0x3000_0007),
        Err(Unimp::Command(0x3000_0007))
    );
    assert_eq!(t.0.read(0x1234), (0, Some(Unimp::Offset(0x1234))));
    assert_eq!(t.0.read(SRAM_PEEK), (0, None));
    t.w(COMMAND, 0x3000_0007);
    t.w(0x70, 0x0108_1020);
    assert_eq!(
        t.0.read(0x70 + GO),
        (0x0108_1020, Some(Unimp::Command(0x3000_0007))),
        "a GO read still returns the register"
    );
}

/// The frame buffer, the position, the stipple and RWAUX1 after `cmd` runs from a fixed state on
/// `trigger`, and whether the frame buffer or a register changed.
fn after(cmd: u32, trigger: u64) -> (Vec<u8>, [usize; 3], [u32; 3], u32, bool) {
    let mut t = T::new();
    gl(&mut t, AUX1_SINGLE);
    for (i, p) in t.0.fb.iter_mut().enumerate() {
        *p = (i * 37 + 11) as u8;
    }
    for (reg, v) in [(0x3c, col(200.0)), (0x44, col(90.0)), (0x4c, col(30.0))] {
        t.w(reg, v);
    }
    for (reg, v) in [(0x50, slope(1.5)), (0x54, slope(-2.0)), (0x58, slope(0.5))] {
        t.w(reg, v);
    }
    t.w(0x5c, 0x42);
    t.w(0x34, 3 << 16 | 2);
    t.w(0x64, 0xa5c3_0f1e);
    t.w(0x70, 0x1234_5678);
    run(&mut t, cmd, 10, 20, 45, 22);
    t.w(COMMAND + GO, 0);
    t.w(COMMAND, cmd);
    let before = (t.0.fb.clone(), t.0.words);
    t.w(trigger + GO, if trigger == COMMAND { cmd } else { 0x9e37_79b9 });
    let b = &t.0;
    let changed = b.fb != before.0 || b.words[1..] != before.1[1..];
    (
        b.fb.clone(),
        [b.pos.x, b.pos.y, b.pos.row_x],
        [b.ls.pat, b.ls.pos, b.ls.count],
        b.word(RWAUX1),
        changed,
    )
}

#[test]
fn initfrac_changes_nothing_about_how_a_command_draws() {
    for (word, trigger) in [
        (0x3000_0001, COMMAND),
        (0x3000_c329, COMMAND),
        (0x3008_0329, COMMAND),
        (0x3000_0941, COMMAND),
        (0x3002_c121, 0x1c),
        (0x3000_09a9, LSPATTERN),
        (0x3000_05a9, ZPATTERN),
        (0x3000_0002, COMMAND),
        (0x3020_0021, RWAUX1),
        (0x3020_00a9, RWAUX1),
    ] {
        let plain = after(word, trigger);
        assert!(plain.4, "{word:#x} does something");
        assert!(after(word | 0x4_0000, trigger) == plain, "{word:#x}");
    }
}

#[test]
fn initfrac_does_not_make_an_unknown_command_known() {
    for cmd in [0x3000_0041, 0x3004_0041, 0x3000_0007, 0x3004_0007] {
        let mut t = T::new();
        t.w(COMMAND, cmd);
        assert_eq!(t.0.write(COMMAND + GO, cmd), Err(Unimp::Command(cmd)));
    }
}

/// The board-info probe, as the PROM runs it with every register at reset but RWMASK.
fn probe(t: &mut T) -> u32 {
    t.w(0x78, 0xff);
    t.w(0x0c, 0);
    t.w(0x1c, 0);
    t.w(0x84, 3);
    t.w(0x88, 0);
    t.w(COMMAND, 0x3020_0021);
    t.w(0x70 + GO, 0x0108_1020);
    t.w(COMMAND, 0x3021_0021);
    t.w(0x04, 0x100);
    t.w(0x70 + GO, 0x0909_0909);
    t.w(COMMAND, 0x3020_0023);
    t.r(0x70 + GO);
    let outcome = t.r(0x70 + GO);
    // The PROM's next store is a GO alias that still has the read latched.
    t.w(CONFIGSEL + GO, 2);
    outcome
}

#[test]
fn pixel_memory_probe_reads_back_outcome_0() {
    let mut t = T::new();
    assert_eq!(probe(&mut t), 0x0108_0909);
    assert_eq!(t.quad(), [1, 8, 9, 9]);
}

#[test]
fn pixel_memory_write_without_the_pair_select_replaces_all_four() {
    let mut t = T::new();
    probe(&mut t);
    t.w(0x04, 0);
    t.w(COMMAND, 0x3021_0021);
    t.w(0x70 + GO, 0x1a1b_1c1d);
    assert_eq!(t.quad(), [0x1a, 0x1b, 0x1c, 0x1d]);
    t.w(0x08, 0);
    t.w(0x78, 0x0f);
    t.w(COMMAND, 0x3020_0021);
    t.w(0x70 + GO, 0xf1f2_f3f4);
    assert_eq!(t.quad(), [0x11, 0x12, 0x13, 0x14]);
}

#[test]
fn config_byte_and_vc1_revision_come_through_configsel() {
    let mut t = T::new();
    t.w(CONFIGSEL, 4);
    t.r(WCLOCK + GO);
    // Bit 6 is set: a board without the video option reads it set.
    assert_eq!(t.r(WCLOCK), 1 | 3 << 3 | 0x40);
    t.port(RWVC1, 5, 0);
    t.port(RWVC1, 4, 5);
    t.w(CONFIGSEL, 3);
    t.r(RWVC1 + GO);
    assert_eq!(t.r(RWVC1), 2);
}

/// Select a VC1 window and set its address counter.
fn vc1_at(t: &mut T, sel: u32, addr: u32) {
    t.port(RWVC1, 5, addr >> 8);
    t.port(RWVC1, 4, addr & 0xff);
    t.w(CONFIGSEL, sel);
}

#[test]
fn go_reads_are_one_deep_so_the_first_is_discarded() {
    let mut t = T::new();
    vc1_at(&mut t, 2, 0x100);
    for b in 1..=5 {
        t.port(RWVC1, 2, b);
    }
    // A bulk read: one discarded GO read, then one per byte.
    vc1_at(&mut t, 2, 0x100);
    t.r(RWVC1 + GO);
    let got: Vec<u32> = (0..5).map(|_| t.r(RWVC1 + GO)).collect();
    assert_eq!(got, [1, 2, 3, 4, 5]);
    // The scan reader's pair: a plain read gives the byte the last GO read fetched.
    vc1_at(&mut t, 0, 0x40);
    for b in [0xaa, 0xbb] {
        t.port(RWVC1, 0, b);
    }
    vc1_at(&mut t, 0, 0x40);
    t.r(RWVC1 + GO);
    assert_eq!(t.r(RWVC1 + GO), 0xaa);
    assert_eq!(t.r(RWVC1), 0xbb);
}

#[test]
fn vc1_register_0x80_reads_the_last_byte_a_data_window_moved() {
    let mut t = T::new();
    vc1_at(&mut t, 2, 0x300);
    t.port(RWVC1, 2, 0x5a);
    vc1_at(&mut t, 0, 0x80);
    t.r(RWVC1 + GO);
    assert_eq!(t.r(RWVC1), 0x5a);
}

#[test]
fn a_context_swap_reads_every_register_and_writes_it_back_whole() {
    let mut t = T::new();
    let regs: Vec<u64> = REGS.iter().map(|r| u64::from(r.off)).collect();
    for (i, &off) in regs.iter().enumerate() {
        if ![0x47e4, 0x47e8, 0x47f0].contains(&off) {
            t.w(off, 0x0101_0101 * (i as u32 + 1));
        }
    }
    let read = |board: &mut T| -> Vec<u32> { regs.iter().map(|&o| board.0.read(o).0).collect() };
    let first = read(&mut t);
    // CONFIGMODE reads with bit 31 inverted, which the swap undoes before it stores.
    for (&off, &v) in regs.iter().zip(&first) {
        if ![0x47e4, 0x47e8, 0x47f0].contains(&off) {
            t.w(off, if off == 0x47f8 { v ^ 0x8000_0000 } else { v });
        }
    }
    assert_eq!(read(&mut t), first);
}

#[test]
fn every_register_below_0x5000_and_its_go_alias_answers() {
    // The kernel maps 0x5000 bytes to user mode; the engine has no notion of privilege.
    let mut t = T::new();
    for (off, read_sel, write_sel) in [(RWDAC, 2, 2), (WCLOCK, 4, 2), (RWVC1, 6, 6)] {
        for o in [off, off + GO] {
            t.w(CONFIGSEL, write_sel);
            assert_eq!(t.0.write(o, 0), Ok(()), "write {o:#x}");
            t.w(CONFIGSEL, read_sel);
            assert_eq!(t.0.read(o).1, None, "read {o:#x}");
        }
    }
    for r in REGS
        .iter()
        .filter(|r| ![0x47e4, 0x47e8, 0x47f0].contains(&r.off))
    {
        let off = u64::from(r.off);
        assert!(off + GO < 0x5000);
        for o in [off, off + GO] {
            assert_eq!(t.0.write(o, 0), Ok(()), "write {o:#x}");
            assert_eq!(t.0.read(o).1, None, "read {o:#x}");
        }
    }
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
    t.r(RWVC1 + GO);
    assert_eq!(t.r(RWVC1), 0x37);
    t.port(RWVC1, 4, 0x34);
    t.w(CONFIGSEL, 2);
    t.r(RWVC1 + GO);
    let got: Vec<u32> = (0..3).map(|_| t.r(RWVC1 + GO)).collect();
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

/// Colour `index` of `bank` gets `rgb`, by the Bt479's command byte.
fn paint_bank(t: &mut T, bank: u32, index: u32, rgb: [u32; 3]) {
    t.port(RWDAC, 0, 0x82);
    t.port(RWDAC, 6, bank << 4 | 0x0f);
    t.port(RWDAC, 0, index);
    rgb.iter().for_each(|&c| t.port(RWDAC, 1, c));
}

/// Colour `index` of the access bank gets `rgb`.
fn paint_entry(t: &mut T, index: u32, rgb: [u32; 3]) {
    t.port(RWDAC, 0, index);
    rgb.iter().for_each(|&c| t.port(RWDAC, 1, c));
}

/// Store `bytes` in a VC1 window from `addr` on.
fn vc1_put(t: &mut T, sel: u32, addr: u32, bytes: &[u32]) {
    vc1_at(t, sel, addr);
    bytes.iter().for_each(|&b| t.port(RWVC1, sel, b));
}

/// Read `n` bytes of a VC1 window: the discarded GO read, then one per byte.
fn vc1_get(t: &mut T, sel: u32, addr: u32, n: usize) -> Vec<u32> {
    vc1_at(t, sel, addr);
    t.r(RWVC1 + GO);
    (0..n).map(|_| t.r(RWVC1 + GO)).collect()
}

/// Row 0 is DID 0 up to x = 100, DID 4 up to 200, then DID 7; DIDs 4 and 7 are
/// the X server's: bank 1, and bank 3 with the index offset 0x30.
fn did_tables(t: &mut T) {
    vc1_put(t, 0, 0x40, &[0x09, 0x00]);
    vc1_put(t, 2, 0x900, &[0x20, 0x00]);
    // Three entries: (0, 0), (100, 4) and (200, 7).
    vc1_put(t, 2, 0x2000, &[0, 3, 0, 0, 0x0c, 0x84, 0x19, 0x07]);
    vc1_put(t, 1, 0, &[0x03, 0x00]);
    vc1_put(t, 1, 8, &[0x03, 0x04]);
    vc1_put(t, 1, 14, &[0x03, 0x3d]);
    t.port(RWVC1, 6, 0xfc);
    t.port(RWDAC, 2, 0xff);
}

fn shown(t: &T, xs: &[usize]) -> Vec<u32> {
    let mut line = vec![0; WIDTH];
    t.0.resolve_row(0, &mut line);
    xs.iter().map(|&x| line[x]).collect()
}

#[test]
fn each_display_id_picks_its_banks_colour_and_offset() {
    let mut t = T::new();
    t.fill(0, 0, 299, 0, 5);
    paint_bank(&mut t, 0, 5, [1, 1, 1]);
    paint_bank(&mut t, 1, 5, [2, 2, 2]);
    paint_bank(&mut t, 3, 0x35, [3, 3, 3]);
    paint_bank(&mut t, 3, 5, [4, 4, 4]);
    did_tables(&mut t);
    assert_eq!(
        shown(&t, &[0, 99, 100, 199, 200, 299]),
        [0x010101, 0x010101, 0x020202, 0x020202, 0x030303, 0x030303]
    );
}

#[test]
fn a_frame_table_rewritten_in_place_shows_on_the_next_scan_out() {
    // The X server's window move: the tables change last, with no register write after.
    let mut t = T::new();
    t.fill(0, 0, 299, 0, 5);
    paint_bank(&mut t, 0, 5, [1, 1, 1]);
    paint_bank(&mut t, 1, 5, [2, 2, 2]);
    did_tables(&mut t);
    t.0.take_dirty();
    assert_eq!(shown(&t, &[50, 150]), [0x010101, 0x020202]);
    // A second line record in the other area, all DID 4, then the frame table points at it.
    vc1_put(&mut t, 2, 0x5000, &[0, 1, 0, 4]);
    vc1_put(&mut t, 2, 0x900, &[0x50, 0x00]);
    assert_eq!(shown(&t, &[50, 150]), [0x020202, 0x020202]);
    assert_eq!(t.0.take_dirty(), Some((0, HEIGHT)), "and the console repaints");
}

#[test]
fn zero_tables_or_no_display_id_generator_show_bank_0() {
    let mut t = T::new();
    t.fill(0, 0, 299, 0, 5);
    paint_bank(&mut t, 0, 5, [1, 1, 1]);
    paint_bank(&mut t, 1, 5, [2, 2, 2]);
    t.port(RWVC1, 6, 0xfc);
    t.port(RWDAC, 2, 0xff);
    assert_eq!(shown(&t, &[0]), [0x010101], "the tables are empty");
    did_tables(&mut t);
    assert_eq!(shown(&t, &[0, 150]), [0x010101, 0x020202]);
    t.port(RWVC1, 6, 0xf4);
    assert_eq!(
        shown(&t, &[0, 150]),
        [0x010101; 2],
        "SYS_CTL bit 3 is clear"
    );
}

#[test]
fn vc1_tables_read_back_as_stored() {
    let mut t = T::new();
    did_tables(&mut t);
    assert_eq!(vc1_get(&mut t, 0, 0x40, 2), [0x09, 0x00]);
    assert_eq!(vc1_get(&mut t, 2, 0x900, 2), [0x20, 0x00]);
    assert_eq!(vc1_get(&mut t, 2, 0x2002, 2), [0, 0]);
    assert_eq!(vc1_get(&mut t, 1, 8, 2), [0x03, 0x04]);
}

/// The width table's rows: offset and bits kept.
const VC1_WIDTHS: [(u32, u32); 13] = [
    (0x00, 16),
    (0x20, 16),
    (0x22, 11),
    (0x24, 12),
    (0x26, 8),
    (0x27, 8),
    (0x28, 11),
    (0x40, 16),
    (0x42, 16),
    (0x44, 8),
    (0x45, 3),
    (0x60, 8),
    (0x62, 8),
];

#[test]
fn vc1_registers_keep_only_their_width_as_the_proms_read_back_test_expects() {
    let mut t = T::new();
    for pattern in [0x5555u32, 0xaaaa] {
        for (off, width) in VC1_WIDTHS {
            if off == 0x22 {
                vc1_put(&mut t, 0, 0x24, &[pattern >> 8, pattern & 0xff]);
            }
            vc1_put(&mut t, 0, off, &[pattern >> 8, pattern & 0xff]);
            let got = vc1_get(&mut t, 0, off, 2);
            // The PROM compares the second byte only for a width above 8.
            let (seen, want) = if width > 8 {
                (got[0] << 8 | got[1], pattern & ((1 << width) - 1))
            } else {
                (got[0], pattern >> 8 & ((1 << width) - 1))
            };
            assert_eq!(seen, want, "register {off:#x}, pattern {pattern:#x}");
        }
    }
}

#[test]
fn a_masked_vc1_register_shows_the_cut_down_byte_and_its_neighbour_keeps_all_eight() {
    let mut t = T::new();
    vc1_put(&mut t, 0, 0x22, &[0x55, 0x55]);
    assert_eq!(vc1_get(&mut t, 0, 0x22, 2), [0x05, 0x55]);
    vc1_put(&mut t, 0, 0x24, &[0xaa, 0xaa]);
    assert_eq!(vc1_get(&mut t, 0, 0x24, 2), [0x0a, 0xaa]);
    vc1_put(&mut t, 0, 0x45, &[0x55]);
    assert_eq!(vc1_get(&mut t, 0, 0x45, 1), [0x05]);
}

#[test]
fn the_vc1_tables_are_not_registers_and_keep_whole_bytes() {
    let mut t = T::new();
    vc1_put(&mut t, 2, 0x22, &[0xff, 0xff]);
    assert_eq!(vc1_get(&mut t, 2, 0x22, 2), [0xff, 0xff]);
    vc1_put(&mut t, 1, 0x22, &[0xff, 0xff]);
    assert_eq!(vc1_get(&mut t, 1, 0x22, 2), [0xff, 0xff]);
}

#[test]
fn only_a_selector_6_write_at_address_0x82_sets_the_access_bank() {
    let mut t = T::new();
    t.port(RWDAC, 0, 0x84);
    t.port(RWDAC, 6, 0x3f);
    assert_eq!(t.0.dac.bank, 0);
    // The kernel's four command bytes: the address steps after each, so only the first lands.
    t.port(RWDAC, 0, 0x82);
    for b in [0x2f, 0x32, 0x00, 0x00] {
        t.port(RWDAC, 6, b);
    }
    assert_eq!(t.0.dac.bank, 2);
    // A bank takes all 256 entries.
    paint_bank(&mut t, 2, 255, [7, 8, 6]);
    assert_eq!(&t.0.dac.pal[2][765..], [7, 8, 6]);
    assert_eq!(&t.0.dac.pal[0][765..], [0; 3]);
}

#[test]
fn a_selector_6_read_returns_the_control_register_at_the_address_and_steps_it() {
    let mut t = T::new();
    t.port(RWDAC, 0, 0x82);
    for b in [0x1f, 0x0a, 0x33, 0x44] {
        t.port(RWDAC, 6, b);
    }
    t.port(RWDAC, 0, 0x82);
    t.w(CONFIGSEL, 6);
    let got: Vec<u32> = (0..5)
        .map(|_| {
            t.r(RWDAC + GO);
            t.r(RWDAC)
        })
        .collect();
    assert_eq!(got, [0x1f, 0x0a, 0x33, 0x44, 0]);
}

#[test]
fn the_access_bank_stays_until_the_0x82_0x0f_restore_and_any_low_nibble_picks_by_bits_5_4() {
    let mut t = T::new();
    // The normal-map install leaves its bank selected: a later entry lands there.
    t.port(RWDAC, 0, 0x82);
    t.port(RWDAC, 6, 0x20);
    paint_entry(&mut t, 0x10, [1, 2, 3]);
    assert_eq!(&t.0.dac.pal[2][0x30..0x33], [1, 2, 3]);
    // The pop-up pair selects bank 3, loads 0x10 + index, then restores bank 0.
    t.port(RWDAC, 0, 0x82);
    t.port(RWDAC, 6, 0x3f);
    paint_entry(&mut t, 0x11, [4, 5, 6]);
    t.port(RWDAC, 0, 0x82);
    t.port(RWDAC, 6, 0x0f);
    assert_eq!(t.0.dac.bank, 0);
    paint_entry(&mut t, 0x11, [7, 8, 9]);
    assert_eq!(&t.0.dac.pal[3][0x33..0x36], [4, 5, 6]);
    assert_eq!(&t.0.dac.pal[0][0x33..0x36], [7, 8, 9]);
}

/// A cursor at screen (100, 50): in row 0 of the glyph pixel 0 is code 1,
/// pixel 1 code 2, pixel 31 code 3 and the rest transparent.
fn cursor_scene(t: &mut T) {
    t.fill(0, 50, 299, 51, 5);
    paint_bank(t, 0, 5, [1, 1, 1]);
    for (entry, c) in [(0x21, 0x10), (0x22, 0x20), (0x23, 0x30)] {
        paint_bank(t, 3, entry, [c, c, c]);
    }
    vc1_put(t, 0, 0x20, &[0x07, 0x00, 0x00, 0xf0, 0x00, 0x59]);
    vc1_put(t, 2, 0x700, &[0x80, 0, 0, 1]);
    vc1_put(t, 2, 0x780, &[0x40, 0, 0, 1]);
    t.port(RWVC1, 6, 0xfc);
    t.port(RWDAC, 2, 0xff);
}

fn row_at(t: &T, line: usize, xs: &[usize]) -> Vec<u32> {
    let mut out = vec![0; WIDTH];
    t.0.resolve_row(line, &mut out);
    xs.iter().map(|&x| out[x]).collect()
}

#[test]
fn the_cursor_draws_its_glyph_in_bank_3_colours_and_code_0_is_transparent() {
    let mut t = T::new();
    cursor_scene(&mut t);
    assert_eq!(
        row_at(&t, 50, &[99, 100, 101, 102, 131, 132]),
        [0x010101, 0x101010, 0x202020, 0x010101, 0x303030, 0x010101]
    );
    assert_eq!(
        row_at(&t, 51, &[100, 131]),
        [0x010101; 2],
        "glyph row 1 is clear"
    );
    assert_eq!(row_at(&t, 49, &[100]), [0], "nothing above it");
    for sysctl in [0xec, 0xdc] {
        t.port(RWVC1, 6, sysctl);
        assert_eq!(
            row_at(&t, 50, &[100]),
            [0x010101],
            "bits 5 and 4 both enable"
        );
    }
}

#[test]
fn a_cursor_past_the_top_left_edge_is_clipped() {
    let mut t = T::new();
    cursor_scene(&mut t);
    t.fill(0, 0, 40, 0, 5);
    // Registers 0x8a and 0x27 put the glyph at (-2, 0).
    vc1_put(&mut t, 0, 0x22, &[0x00, 0x8a, 0x00, 0x27]);
    assert_eq!(row_at(&t, 0, &[0, 29, 30]), [0x010101, 0x303030, 0x010101]);
}

#[test]
fn moving_the_cursor_repaints_the_lines_it_left_and_reached() {
    let mut t = T::new();
    cursor_scene(&mut t);
    t.0.take_dirty();
    vc1_put(&mut t, 0, 0x24, &[0x00, 0x27 + 200]);
    assert_eq!(
        t.0.take_dirty(),
        Some((50, 182)),
        "old rows 50..81, new 200..231"
    );
}

#[test]
fn palette_reads_back_through_the_read_address() {
    let mut t = T::new();
    paint(&mut t, 7, [1, 2, 3]);
    t.port(RWDAC, 3, 7);
    t.w(CONFIGSEL, 1);
    t.r(RWDAC + GO);
    let got: Vec<u32> = (0..3).map(|_| t.r(RWDAC + GO)).collect();
    assert_eq!(got, [1, 2, 3]);
}

#[test]
fn the_kernels_read_back_of_every_bank_is_not_shifted_by_its_discarded_read() {
    let mut t = T::new();
    // The X server's initial maps: bank 1 a grey ramp, the others zero.
    t.port(RWDAC, 0, 0x82);
    t.port(RWDAC, 6, 0x1f);
    t.port(RWDAC, 0, 0);
    for i in 0..256 {
        (0..3).for_each(|_| t.port(RWDAC, 1, i));
    }
    for bank in 0..4 {
        t.port(RWDAC, 0, 0x82);
        t.port(RWDAC, 6, bank << 4 | 0x0f);
        t.port(RWDAC, 0, 0x82);
        t.port(RWDAC, 3, 0);
        t.w(CONFIGSEL, 1);
        t.r(RWDAC + GO);
        let got: Vec<u32> = (0..768).map(|_| t.r(RWDAC + GO)).collect();
        let want: Vec<u32> = (0..768).map(|i| if bank == 1 { i / 3 } else { 0 }).collect();
        assert_eq!(got, want, "bank {bank}");
    }
}

#[test]
fn the_proms_colour_map_test_reads_back_what_it_wrote_on_either_revision() {
    for (rev, map) in [(1, 0), (1, 2), (2, 0), (2, 3)] {
        let mut t = T(Board::new(Config { rev, ..CFG }));
        for pat in [0x55, 0xaa] {
            // Bt479 selects the bank through address 0x82; the LUT1 takes it in bits 7:6.
            let control = if rev < 2 {
                map << 4 | 0xf
            } else {
                map << 6 | 1 | 2
            };
            let select = |t: &mut T| {
                if rev < 2 {
                    t.port(RWDAC, 0, 0x82);
                }
                t.port(RWDAC, 6, control);
            };
            select(&mut t);
            t.port(RWDAC, 0, 0);
            (0..768).for_each(|_| t.port(RWDAC, 1, pat));
            select(&mut t);
            t.port(RWDAC, 3, 0);
            t.w(CONFIGSEL, 1);
            t.r(RWDAC + GO);
            let got: Vec<u32> = (0..768)
                .map(|_| {
                    t.r(RWDAC);
                    t.r(RWDAC + GO)
                })
                .collect();
            assert!(
                got.iter().all(|&b| b == pat),
                "rev {rev} map {map} {pat:#x}"
            );
        }
    }
}

#[test]
fn a_line_record_with_the_last_entry_copied_one_pixel_on_shows_what_it_did_before() {
    let mut t = T::new();
    t.fill(0, 0, 299, 0, 5);
    paint_bank(&mut t, 0, 5, [1, 1, 1]);
    paint_bank(&mut t, 1, 5, [2, 2, 2]);
    paint_bank(&mut t, 3, 0x35, [3, 3, 3]);
    did_tables(&mut t);
    let xs = [0, 99, 100, 199, 200, 201, 299];
    let before = shown(&t, &xs);
    // The line-table writer's extra entry, (201, 7), for a VC1 that reads back 1.
    vc1_put(&mut t, 2, 0x2000, &[0, 4, 0, 0, 0x0c, 0x84, 0x19, 0x07, 0x19, 0x27]);
    assert_eq!(shown(&t, &xs), before);
}

#[test]
fn the_kernels_last_frame_entry_names_display_id_16_and_shows_bank_0_like_id_0() {
    let mut t = T::new();
    let last = HEIGHT as u32 - 1;
    t.fill(0, 0, 9, 0, 5);
    t.fill(0, last, 9, last, 5);
    paint_bank(&mut t, 0, 5, [1, 1, 1]);
    paint_bank(&mut t, 1, 5, [2, 2, 2]);
    // Frame table at 0x4000: line 0 to record 0 at 0x4800, the last line to
    // record 16 at 0x4840; each record is a count of 1 and one entry.
    vc1_put(&mut t, 0, 0x40, &[0x40, 0x00]);
    vc1_put(&mut t, 2, 0x4000, &[0x48, 0x00]);
    vc1_put(&mut t, 2, 0x4000 + 2 * last, &[0x48, 0x40]);
    vc1_put(&mut t, 2, 0x4800, &[0, 1, 0, 0]);
    vc1_put(&mut t, 2, 0x4840, &[0, 1, 0, 16]);
    (0..32).for_each(|did| vc1_put(&mut t, 1, 2 * did, &[0, 0]));
    t.port(RWVC1, 6, 0xfc);
    t.port(RWDAC, 2, 0xff);
    let mut line = vec![0; WIDTH];
    for y in [0, last as usize] {
        t.0.resolve_row(y, &mut line);
        assert_eq!(line[0], 0x01_0101, "line {y}");
    }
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
    t.r(RWDAC + GO);
    assert_eq!(t.r(RWDAC), 0);
}

#[test]
fn state_round_trips() {
    let mut a = T::new();
    a.fill(3, 3, 9, 9, 2);
    paint(&mut a, 2, [9, 8, 7]);
    a.port(RWDAC, 2, 0xff);
    a.port(RWDAC, 0, 0x83);
    a.port(RWDAC, 6, 0x0a);
    a.port(RWVC1, 6, 4);
    a.port(RWVC1, 2, 0x5a);
    a.w(0x64, 0xa000_0000);
    a.w(0x68, 0x101);
    stippled(&mut a, 0, 30, 32);
    a.0.set_time(100);
    let mut image = vec![0; STATE_BYTES];
    a.0.save(&mut image);
    let mut b = T::new();
    b.0.load(&image).unwrap();
    b.0.set_time(100);
    assert_eq!(fifo_count(&mut b), fifo_count(&mut a), "the FIFO fill");
    let (mut x, mut y) = (vec![0; WIDTH], vec![0; WIDTH]);
    a.0.resolve_row(3, &mut x);
    b.0.resolve_row(3, &mut y);
    assert_eq!(x, y);
    assert_eq!(x[3], 0x09_0807);
    assert_eq!(b.0.dac.control, [0x0f, 0x0a, 0, 0], "the control registers");
    assert_eq!(
        (b.0.ls.pat, b.0.ls.pos, b.0.ls.count),
        (0xa000_0000, 3, 1),
        "the stipple"
    );
    assert_eq!(b.0.take_dirty(), Some((0, HEIGHT)));
    let mut again = vec![0; STATE_BYTES];
    b.0.save(&mut again);
    assert_eq!(image, again);
    assert!(
        image[2 * FB_BYTES + 36_663..].iter().all(|&v| v == 0),
        "STATE_BYTES covers the whole image"
    );
}

#[test]
fn state_with_a_future_fifo_stamp_cannot_hold_the_interrupt() {
    let mut a = T::new();
    (a.0.fifo_fill, a.0.fifo_at) = (31, u64::MAX);
    let mut image = vec![0; STATE_BYTES];
    a.0.save(&mut image);
    let mut b = T::new();
    b.0.load(&image).unwrap();
    b.0.set_time(1000);
    assert_eq!(b.0.fifo_irq(), Some(1200));
    b.0.set_time(1200);
    assert_eq!(b.0.fifo_irq(), None);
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

/// What random fills, spans and polygon pieces leave in the planes, the dirty rows and the
/// position, as a hash.
mod sweep {
    use super::*;

    const CASES: usize = 500;

    struct S {
        t: T,
        seed: u64,
        hash: u64,
        /// The first screen row of the band a case draws in, and the window y it starts at.
        band: usize,
        y: u32,
    }

    impl S {
        fn new() -> Self {
            let mut s = S {
                t: T::new(),
                seed: 0x9e37_79b9_7f4a_7c15,
                hash: 0xcbf2_9ce4_8422_2325,
                band: 0,
                y: 0,
            };
            gl(&mut s.t, AUX1_SINGLE);
            s
        }

        fn w(&mut self, off: u64, v: u32) {
            self.t.w(off, v);
        }

        /// `rare` one time in `one_in`, else `common`.
        fn mix(&mut self, one_in: u32, rare: u32, common: u32) -> u32 {
            if self.below(one_in) == 0 {
                rare
            } else {
                common
            }
        }

        fn below(&mut self, n: u32) -> u32 {
            self.seed ^= self.seed << 13;
            self.seed ^= self.seed >> 7;
            self.seed ^= self.seed << 17;
            (self.seed >> 16) as u32 % n
        }

        fn eat(&mut self, v: u64) {
            self.hash = (self.hash ^ v).wrapping_mul(0x100_0000_01b3);
            self.hash ^= self.hash >> 29;
        }

        fn eat_bytes(&mut self, from: usize, to: usize) {
            for plane in 0..2 {
                let b = [&self.t.0.fb, &self.t.0.cid][plane];
                let words: Vec<u64> = b[from..to]
                    .chunks(8)
                    .map(|c| c.iter().fold(0, |w, &p| w << 8 | u64::from(p)))
                    .collect();
                words.into_iter().for_each(|w| self.eat(w));
            }
        }

        /// Random window, plane group, masks, plane mask and operation, and a noisy band of both planes.
        fn state(&mut self) {
            let aux1 = 0x202 | self.below(2) << 5 | self.below(4) << 2;
            let rwmask = self.below(256);
            let rwmask = self.mix(2, 0xff, rwmask);
            let xstate = self.below(16) << 24 | self.below(256) << 16 | self.below(256);
            let group = [1, 1, 1, 1, 1, 3, 0, 2][self.below(8) as usize];
            let enabled = self.below(16);
            let enabled = self.mix(4, enabled, 1);
            let inside = self.below(16);
            let inside = self.mix(3, inside, 0xf);
            let nibbles = self.below(1 << 16);
            let nibbles = self.mix(4, nibbles, 0xffff);
            self.w(AUX1, aux1);
            self.w(0x78, rwmask);
            self.w(XSTATE, xstate);
            self.w(0x47a8, group << 29 | nibbles << 8 | inside << 4 | enabled);
            let (ox, oy) = (self.below(49), self.below(49));
            self.w(0x47fc, (0x7e8 + ox) << 16 | (0x7e8 + oy));
            // The screen row to draw on: mostly in the middle, else at an edge or just off it.
            let (middle, edge) = (30 + self.below(700), self.below(8));
            let row = self.mix(4, [0, 1, 2, 766, 767, 768, 769, 770][edge as usize], middle);
            self.y = (row + 24).saturating_sub(oy);
            self.band = ((self.y + oy) as usize - 24).clamp(1, HEIGHT - 7) - 1;
            for n in 0..4 {
                let (x0, x1) = (self.below(400), 500 + self.below(524));
                let (x0, x1) = (self.mix(2, 0, x0), self.mix(2, 1023, x1));
                let band = self.band as u32;
                let (y0, y1) = (band + self.below(3), band + 5 + self.below(5));
                let (y0, y1) = (self.mix(2, 0, y0), self.mix(2, 767, y1));
                rect_mask(&mut self.t, n, (x0, x1), (y0, y1));
            }
            for i in self.band * WIDTH..(self.band + 8) * WIDTH {
                let (f, c) = (self.below(256) as u8, self.below(4) as u8);
                (self.t.0.fb[i], self.t.0.cid[i]) = (f, c);
            }
        }

        /// The colour registers and the command bits that select them.
        fn paint(&mut self) -> u32 {
            let rgb = if self.below(4) == 0 { 0 } else { 0x4000 };
            let dither = self.below(2) << 15;
            let shade = self.below(2) << 17;
            for (colour, slope) in [(0x3c, 0x50), (0x44, 0x54), (0x4c, 0x58)] {
                let c = self.below(1 << 20);
                let step = match self.below(3) {
                    0 => 0,
                    1 => self.below(0x400) << self.below(11),
                    _ => self.below(u32::MAX),
                };
                self.w(colour, c);
                self.w(slope, step);
            }
            let op = self.below(16);
            let op = self.mix(2, 3, op);
            op << 28 | rgb | dither | shade
        }

        fn x(&mut self) -> u32 {
            let (near, far, small) = (200 + self.below(600), self.below(1100), self.below(40));
            let x = self.mix(4, far, near);
            self.mix(6, small, x)
        }

        fn finish(&mut self, case: usize) {
            let (a, b) = (self.band * WIDTH, (self.band + 8) * WIDTH);
            self.eat_bytes(a, b);
            let dirty = self.t.0.take_dirty();
            self.eat(dirty.map_or(u64::MAX, |(a, n)| (a * 4096 + n) as u64));
            self.eat((self.t.0.pos.x << 20 ^ self.t.0.pos.y) as u64);
            if case % 64 == 63 {
                self.eat_bytes(0, FB_BYTES);
            }
        }

        fn fills(&mut self) -> u64 {
            for case in 0..CASES {
                self.state();
                let cmd = self.paint() | 0x329;
                let (x0, w) = (self.x(), self.below(300));
                let w = self.mix(3, 1100, w);
                let x1 = self.mix(4, x0.saturating_sub(w), x0 + w);
                let (y0, h) = (self.y, self.below(4));
                let y1 = self.mix(4, y0.saturating_sub(h), y0 + h);
                run(&mut self.t, cmd, x0, y0, x1, y1);
                self.w(COMMAND + GO, cmd);
                self.finish(case);
            }
            self.hash
        }

        fn spans(&mut self) -> u64 {
            for case in 0..CASES {
                self.state();
                let cmd = self.paint() | 0x121;
                let x0 = self.x();
                let (short, long) = (self.below(40), self.below(1100));
                let len = self.mix(3, long, short);
                let x1 = self.mix(8, x0.saturating_sub(len), x0 + len);
                run(&mut self.t, cmd, x0, self.y, x1, self.y);
                let y = self.y;
                self.w(0x1c + GO, y);
                self.finish(case);
            }
            self.hash
        }

        /// Polygon pieces: 16 or 32 pixels a store, block and continue bits, opaque holes.
        fn pieces(&mut self) -> u64 {
            for case in 0..CASES {
                self.state();
                let bits = [0x421, 0x4a1, 0x4b1, 0x4a9, 0x5b1, 0x5b9][self.below(6) as usize];
                let cmd = self.paint() | bits | self.below(2) << 23 | self.below(2) << 20;
                let (x0, len) = (self.x(), self.below(130));
                self.w(0x0c, x0);
                self.w(0x1c, self.y);
                self.w(0x84, x0 + len);
                let up = self.below(3);
                self.w(0x88, self.y.saturating_sub(up));
                self.w(COMMAND, cmd);
                let back = self.below(256);
                self.w(0x5c, back);
                // A restored state can leave the position behind XSTARTI.
                let behind = self.below(8);
                let behind = self.mix(8, behind, 0) as usize;
                self.t.0.pos.x = self.t.0.pos.x.saturating_sub(behind);
                for _ in 0..1 + self.below(5) {
                    let pattern = self.below(u32::MAX);
                    let pattern = self.mix(2, u32::MAX, pattern);
                    self.w(0x60 + GO, pattern);
                }
                self.finish(case);
            }
            self.hash
        }
    }

    #[test]
    fn fills_are_as_the_pixel_routines_draw_them() {
        assert_eq!(S::new().fills(), 0x21ba96b5402f7a5);
    }

    #[test]
    fn spans_are_as_the_pixel_routines_draw_them() {
        assert_eq!(S::new().spans(), 0xbbbf4bce707681f9);
    }

    #[test]
    fn pieces_are_as_the_pixel_routines_draw_them() {
        assert_eq!(S::new().pieces(), 0xb4b1deb2089c4961);
    }
}

/// Replays GL, flat and colour-index drawing traffic:
/// `cargo test --features bench -- --ignored --nocapture bench::`.
/// The frame-buffer hash must not change between builds; the instruction count is the measure.
#[cfg(feature = "bench")]
mod bench {
    use super::*;

    const FRAMES: usize = 12;
    const TRIANGLES: usize = 200;
    const INDEX_CLEAR: u32 = 0x3000_0329;

    /// The traffic generator: a xorshift stream and the pixels the commands cover.
    struct G {
        t: T,
        seed: u32,
        pixels: u64,
        start: std::time::Instant,
    }

    impl G {
        fn new(aux1: u32) -> Self {
            let mut t = T::new();
            gl(&mut t, aux1);
            // A window offset by 8, clipped by SMASK1 to a margin inside the screen.
            t.w(0x47fc, 0x0808_0808);
            t.w(0x7c, 1015 << 16 | 8);
            t.w(0x80, 759 << 16 | 8);
            t.w(0x47a8, 0x2000_0011);
            G {
                t,
                seed: 0x1234_5678,
                pixels: 0,
                start: std::time::Instant::now(),
            }
        }

        fn below(&mut self, n: u32) -> u32 {
            self.seed ^= self.seed << 13;
            self.seed ^= self.seed >> 17;
            self.seed ^= self.seed << 5;
            self.seed % n
        }

        fn rgb(&mut self) -> [f64; 3] {
            [0; 3].map(|_| f64::from(self.below(256)))
        }

        /// A rectangle `w` by `h` of the colour registers as they stand.
        fn rect(&mut self, cmd: u32, (x, y, w, h): (u32, u32, u32, u32)) {
            run(&mut self.t, cmd, x, y, x + w - 1, y + h - 1);
            self.t.w(COMMAND + GO, cmd);
            self.pixels += u64::from(w * h);
        }

        fn colour(&mut self, rgb: [f64; 3]) {
            for (off, c) in [(0x3c, rgb[0]), (0x44, rgb[1]), (0x4c, rgb[2])] {
                self.t.w(off, col(c));
            }
        }

        /// One row from `x0` to `x1` as a span, or as pieces of 32 pixels with a few holes.
        fn row(&mut self, cmd: u32, piece: bool, (x0, x1, y): (u32, u32, u32)) {
            let (start, step) = (
                self.rgb(),
                [0; 3].map(|_| f64::from(self.below(9)) / 2.0 - 2.0),
            );
            shaded(&mut self.t, cmd, start, step, (x0, x1, y));
            self.pixels += u64::from(x1 - x0 + 1);
            if !piece {
                return self.t.w(0x1c + GO, y);
            }
            for _ in 0..(x1 - x0) / 32 + 1 {
                let bits = if self.below(8) == 0 {
                    self.seed
                } else {
                    u32::MAX
                };
                self.t.w(0x60 + GO, bits);
            }
        }

        /// Triangles drawn as rows, alternately by spans and by pieces.
        fn triangles(&mut self, span: u32, piece: u32) {
            for n in 0..TRIANGLES {
                let (cx, top, h) = (100 + self.below(800), self.below(640), 8 + self.below(100));
                let w = 4 + self.below(90);
                for k in 0..h {
                    let half = w * k / h;
                    let cmd = if n % 2 == 0 { span } else { piece };
                    self.row(cmd, n % 2 == 1, (cx - half, cx + half, top + k));
                }
            }
        }

        fn rects(&mut self, cmd: u32, n: usize) {
            for _ in 0..n {
                let (x, y) = (self.below(900), self.below(700));
                let (w, h) = (1 + self.below(120), 1 + self.below(60));
                self.rect(cmd, (x, y, w, h));
            }
        }

        fn report(&self, name: &str) {
            let hash = self.t.0.fb.iter().fold(0xcbf2_9ce4_8422_2325u64, |h, &p| {
                (h ^ u64::from(p)).wrapping_mul(0x100_0000_01b3)
            });
            let s = self.start.elapsed().as_secs_f64();
            let mpx = self.pixels as f64 / 1e6;
            println!(
                "{name}: {mpx:.1} Mpx in {:.0} ms = {:.1} Mpx/s, fb {hash:016x}",
                s * 1e3,
                mpx / s
            );
        }
    }

    /// What a GL animation sends: a dithered clear, then shaded dithered spans and polygon rows.
    fn gl_frames(name: &str, aux1: u32) {
        let mut g = G::new(aux1);
        for f in 0..FRAMES {
            g.colour([f as f64 * 9.0, 40.0, 90.0]);
            g.rect(RGB_CLEAR_DITHERED, (0, 0, 1008, 752));
            g.triangles(0x3002_c121, 0x3212_c5b1);
        }
        g.report(name);
    }

    #[test]
    #[ignore]
    fn gl_double_buffered() {
        gl_frames("gl_double_buffered", AUX1_DOUBLE);
    }

    #[test]
    #[ignore]
    fn gl_single_buffered() {
        gl_frames("gl_single_buffered", AUX1_SINGLE);
    }

    /// Flat colour: index and undithered RGB fills and spans, as the X server and flat GL draw.
    #[test]
    #[ignore]
    fn flat() {
        let mut g = G::new(AUX1_SINGLE);
        for f in 0..FRAMES * 4 {
            g.t.w(0x38, f as u32);
            g.rect(INDEX_CLEAR, (0, 0, 1008, 752));
            g.rects(0x3000_0329, 100);
            let rgb = g.rgb();
            g.colour(rgb);
            g.rects(0x3000_4329, 100);
            for y in 0..700 {
                let (x, w) = (g.below(500), 1 + g.below(400));
                run(&mut g.t, 0x3000_0121, x, y, x + w - 1, y);
                g.t.w(0x1c + GO, y);
                g.pixels += u64::from(w);
            }
        }
        g.report("flat");
    }

    /// Colour index: shaded index spans and pieces, and XORed rectangles.
    #[test]
    #[ignore]
    fn colour_index() {
        let mut g = G::new(AUX1_SINGLE);
        for _ in 0..FRAMES {
            g.t.w(0x38, 0);
            g.rect(INDEX_CLEAR, (0, 0, 1008, 752));
            g.triangles(0x3002_0121, 0x3012_05b1);
            g.t.w(0x38, 0x5a);
            g.rects(0x6000_0329, 100);
        }
        g.report("colour_index");
    }
}

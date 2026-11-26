// SPDX-License-Identifier: BSD-3-Clause
use super::*;

const MS: i64 = 1_000_000;
const ALL: u32 = 0xf;
const RING: u32 = 0x1000;
/// Base register for a ring at `RING`: physical address shifted right 8, bit 29.
const BASE_REG: u32 = RING >> 8 | 1 << 29;
/// 16-bit stereo, output.
const CFG_OUT: u32 = 1 | 4 | 8;
const CFG_IN: u32 = 1 | 4;
/// The NT driver's control word: 8 KiB, enabled, both pointers 0.
const CTL_RUN: u32 = 7 << 28 | CTL_ENABLE;

fn codec_write(c: &mut Core, now: i64, reg: u32, val: u32) -> u32 {
    c.write(now, CODEC_DATA, val, ALL);
    c.write(now, CODEC_CMD, reg, 0x3)
}

fn codec_read(c: &mut Core, now: i64, reg: u32) -> u32 {
    c.write(now, CODEC_CMD, 0x80 | reg, 0x3);
    c.read(now, CODEC_DATA)
}

/// The driver's link-up, then the waits and writes that make the codec convert
/// on generator 2 (DAC1) and generator 1 (ADC). Returns the time afterwards.
fn up(c: &mut Core, mut now: i64) -> i64 {
    c.write(now, HOST_CTL, 0x8000, 0x3);
    now += MS;
    c.write(now, HOST_CTL, 0, 0x3);
    c.write(now, HOST_CTL, 0x4000, 0x3);
    now += 2 * MS;
    codec_write(c, now, 26, 0x0195);
    codec_write(c, now, 28, 0x4400);
    now += 480 * MS;
    codec_write(c, now, 27, 0x01d3);
    codec_write(c, now, 28, 0x5c00);
    codec_write(c, now, 15, 0x0205);
    now
}

fn start(c: &mut Core, now: i64, chan: usize, cfg: u32, ctl: u32) {
    c.write(now, BASE[chan], BASE_REG, ALL);
    c.write(now, CFG[chan], cfg, ALL);
    c.write(now, CTL[chan], ctl, ALL);
}

fn run(c: &mut Core, now: i64) -> Moves {
    let mut m = Moves::default();
    c.advance(now, &mut m);
    m
}

fn rptr(c: &Core, chan: usize) -> u32 {
    c.read(0, CTL[chan]) >> 8 & 0xff
}

fn wptr(c: &Core, chan: usize) -> u32 {
    c.read(0, CTL[chan]) & 0xff
}

#[test]
fn state_layout_matches_the_c_mirror() {
    assert_eq!(std::mem::size_of::<Core>(), 200);
    assert_eq!(std::mem::size_of::<Moves>(), 104);
}

#[test]
fn link_up_and_reset_values() {
    let mut c = Core::default();
    c.write(0, HOST_CTL, 0x8000, 0x3);
    assert_eq!(c.read(0, HOST_CTL) & 4, 0);
    c.write(0, HOST_CTL, 0, 0x3);
    c.write(0, HOST_CTL, 0x4000, 0x3);
    assert_eq!(c.read(0, HOST_CTL), 0x4001);
    c.write(0, HOST_CTL, 0xffff_ffff, ALL);
    assert_eq!(c.read(0, HOST_CTL), 0xffff_fff9);
    assert_eq!(c.read(0, CODEC_CMD) & CMD_BUSY, 0);
    c.write(0, HOST_CTL, 0x4000, ALL);
    assert_eq!(codec_read(&mut c, MS, 0), 0x4001);
    assert_eq!(codec_read(&mut c, MS, 3), 0x8888);
    assert_eq!(codec_read(&mut c, MS, 17), 48000);
    assert_eq!(codec_read(&mut c, MS, 28), 0xc400);
}

#[test]
fn init_clears_after_600_us_and_power_up_after_474_ms() {
    let mut c = Core::default();
    c.write(0, HOST_CTL, 0x4000, 0x3);
    /* A read issued now stays busy until INIT clears, then sees it clear. */
    c.write(0, CODEC_CMD, 0x80, 0x3);
    assert_eq!(c.read(599_000, CODEC_CMD), 0x8080);
    assert_eq!(c.read(600_000, CODEC_CMD), 0x80);
    assert_eq!(c.read(600_000, CODEC_DATA), 0x4001);
    /* The driver reads at 0, 1 and 2 ms: the second read already sees it. */
    let t = 2 * MS;
    assert_eq!(codec_write(&mut c, t, 28, 0x4400), 0);
    assert_eq!(codec_read(&mut c, t + 473 * MS, 0), 0x4001);
    assert_eq!(codec_read(&mut c, t + 474 * MS, 0), 0x0001);
    /* The driver's 6 + 480 ms wait is enough, and under its 580 ms limit. */
    assert!(474 < 486 && 474 < 580);
}

#[test]
fn codec_writes_wait_for_init_and_power_up() {
    let mut c = Core::default();
    c.write(0, HOST_CTL, 0x4000, 0x3);
    /* Held busy through INIT, then applied. */
    assert_eq!(codec_write(&mut c, 0, 26, 0x0195), 0);
    assert_eq!(codec_read(&mut c, MS, 26), 0x0195);
    /* Mixer registers wait for power-up; 16 to 24, 26 and 28 do not. */
    assert_eq!(codec_write(&mut c, MS, 9, 0x0808), FX_CODEC_DROPPED);
    assert_eq!(codec_write(&mut c, MS, 17, 44100), 0);
    assert_eq!(codec_write(&mut c, MS, 28, 0x4400), 0);
    /* A second PDNI change while the transition runs is ignored. */
    assert_eq!(codec_write(&mut c, 2 * MS, 28, 0xc400), 0);
    assert_eq!(codec_read(&mut c, 2 * MS, 28), 0x4400);
    assert_eq!(codec_write(&mut c, 500 * MS, 9, 0x0808), 0);
    assert_eq!(codec_read(&mut c, 500 * MS, 9), 0x0808);
    /* Read-only status and reserved bits. */
    assert_eq!(codec_write(&mut c, 500 * MS, 0, 0), FX_CODEC_DROPPED);
    codec_write(&mut c, 500 * MS, 15, 0xffff);
    assert_eq!(codec_read(&mut c, 500 * MS, 15), 0x0f0f);
}

#[test]
fn codec_needs_the_link_and_reset_restores_defaults() {
    let mut c = Core::default();
    assert_eq!(codec_write(&mut c, 0, 26, 1), FX_CODEC_DROPPED);
    let t = up(&mut c, 0);
    assert_eq!(codec_read(&mut c, t, 27), 0x01d3);
    c.write(t, HOST_CTL, 0x8000, 0x3);
    c.write(t, HOST_CTL, 0x4000, 0x3);
    assert_eq!(codec_read(&mut c, t + MS, 27), 0x00c0);
    assert_eq!(codec_read(&mut c, t + MS, 0), 0x4001);
}

#[test]
fn linux_probe_sequence_finds_init_clear() {
    let mut c = Core::default();
    /* li_init: reset, 1 us, link, 1 us, then one read of register 0. */
    c.write(0, HOST_CTL, 0x8000, 0x3);
    c.write(1_000, HOST_CTL, 0x4000, 0x3);
    c.write(2_000, CODEC_CMD, 0x80, 0x3);
    let mut t = 2_000;
    while c.read(t, CODEC_CMD) & CMD_BUSY != 0 {
        t += 1_000;
        assert!(t < 20 * MS, "busy outlasts the driver's two jiffies");
    }
    assert_eq!(c.read(t, CODEC_DATA) & 0x8000, 0);
}

#[test]
fn output_ring_drains_at_the_dac_rate() {
    let mut c = Core::default();
    let t = up(&mut c, 0);
    start(&mut c, t, 1, CFG_OUT, CTL_RUN);
    /* The driver stores its pointer as one byte: 64 steps are 2 KiB. */
    c.write(t, CTL[1], 64, 0x1);
    /* 5 ms at 48 kHz is 240 frames of 4 bytes, so 30 steps. */
    let m = run(&mut c, t + 5 * MS);
    assert_eq!(rptr(&c, 1), 30);
    assert_eq!(m.n, 1);
    assert_eq!((m.mv[0].chan, m.mv[0].addr, m.mv[0].len), (1, RING.into(), 960));
    assert_eq!(c.read(0, COUNT[1]), 240);
    assert_eq!(c.chan[1].stamp, (t + 5 * MS) as u32 / 1000);
    run(&mut c, t + 10 * MS);
    assert_eq!(rptr(&c, 1), 60);
    assert_eq!(c.read(0, INTR_STATUS), 0);
    /* The ring runs dry: the pointer stops at the software one. */
    let m = run(&mut c, t + 15 * MS);
    assert_eq!(rptr(&c, 1), 64);
    assert_eq!(m.mv[0].addr, u64::from(RING + 60 * 32));
    assert_eq!(c.read(0, INTR_STATUS), ST_OUT_UNDERFLOW);
    /* Time spent dry is not repaid: the next data plays from then on. */
    run(&mut c, t + 100 * MS);
    c.write(t + 100 * MS, CTL[1], 70, 0x1);
    run(&mut c, t + 101 * MS);
    assert_eq!(rptr(&c, 1), 70);
}

#[test]
fn output_ring_wraps_in_two_spans() {
    let mut c = Core::default();
    let t = up(&mut c, 0);
    /* A word store loads the pointers: read pointer 250, write pointer 10. */
    start(&mut c, t, 1, CFG_OUT, CTL_RUN | 250 << 8 | 10);
    let m = run(&mut c, t + 10 * MS);
    assert_eq!(rptr(&c, 1), 10);
    assert_eq!(m.n, 2);
    assert_eq!((m.mv[0].addr, m.mv[0].len), (u64::from(RING + 250 * 32), 6 * 32));
    assert_eq!((m.mv[1].addr, m.mv[1].len), (RING.into(), 10 * 32));
}

#[test]
fn rate_follows_the_generator_either_way_round() {
    let mut c = Core::default();
    let t = up(&mut c, 0);
    codec_write(&mut c, t, 17, 44100);
    codec_write(&mut c, t, 20, 22050);
    /* NT: ADC on generator 1, DAC1 on generator 2. */
    assert_eq!((c.rate(0), c.rate(1)), (44100, 22050));
    /* Linux: DAC1 on generator 1, ADC on generator 2. */
    codec_write(&mut c, t, 15, 0x010a);
    assert_eq!((c.rate(0), c.rate(1)), (22050, 44100));
    /* Selector 0 is the fixed 48 kHz. */
    codec_write(&mut c, t, 15, 0);
    assert_eq!((c.rate(0), c.rate(1)), (48000, 48000));
    /* A generator that is not enabled gives no clock; the link must be up. */
    codec_write(&mut c, t, 15, 0x0205);
    codec_write(&mut c, t, 28, 0x4c00);
    assert_eq!((c.rate(0), c.rate(1)), (44100, 0));
    c.write(t, HOST_CTL, 0, 0x3);
    assert_eq!((c.rate(0), c.rate(1)), (0, 0));
}

#[test]
fn stopped_clock_moves_nothing() {
    let mut c = Core::default();
    let t = up(&mut c, 0);
    codec_write(&mut c, t, 28, 0x4c00);
    start(&mut c, t, 1, CFG_OUT, CTL_RUN | 32);
    run(&mut c, t + 50 * MS);
    assert_eq!(rptr(&c, 1), 0);
    assert_eq!(c.read(0, INTR_STATUS), 0);
}

#[test]
fn input_ring_fills_with_silence_and_overflows() {
    let mut c = Core::default();
    let t = up(&mut c, 0);
    start(&mut c, t, 0, CFG_IN, CTL_RUN);
    let m = run(&mut c, t + MS);
    assert_eq!(wptr(&c, 0), 6);
    assert_eq!((m.mv[0].chan, m.mv[0].len), (0, 192));
    /* The driver reads the data out and moves its pointer. */
    c.write(t + MS, CTL[0], 6 << 8, 0x2);
    run(&mut c, t + 100 * MS);
    /* A ring never fills completely: one step stays free. */
    assert_eq!(wptr(&c, 0), 5);
    assert_eq!(c.read(0, INTR_STATUS), ST_IN_OVERFLOW);
}

#[test]
fn eight_bit_mono_counts_frames_not_bytes() {
    let mut c = Core::default();
    let t = up(&mut c, 0);
    /* Format 0, mono: a frame is one ring byte, so 480 frames take 10 ms. */
    start(&mut c, t, 1, 8, CTL_RUN | 100);
    let m = run(&mut c, t + 10 * MS);
    assert_eq!(rptr(&c, 1), 15);
    assert_eq!(m.mv[0].len, 480);
    assert_eq!(c.read(0, COUNT[1]), 480);
}

#[test]
fn control_word_writes() {
    let mut c = Core::default();
    c.write(0, CTL[1], 0x70001234, ALL);
    assert_eq!(c.read(0, CTL[1]), 0x70001234);
    /* Single bytes change only themselves. */
    c.write(0, CTL[1], 0x55, 0x1);
    c.write(0, CTL[1], 0x66 << 8, 0x2);
    assert_eq!(c.read(0, CTL[1]), 0x70006655);
    /* The reset bit clears the row and does not stay set. */
    c.write(0, CTL[1], 0xf800_0000 | 0x3344, ALL);
    assert_eq!(c.read(0, CTL[1]), 0x7000_0000);
    /* Enabling is an edge: the clock starts then. */
    c.write(7 * MS, CTL[1], CTL_RUN, ALL);
    assert_eq!(c.chan[1].last_ns, 7 * MS);
}

#[test]
fn time_counter_runs_at_one_megahertz_and_loads() {
    let mut c = Core::default();
    c.reset(5 * MS);
    assert_eq!(c.read(5 * MS, UST_LOW), 0);
    assert_eq!(c.read(5 * MS + 1_500, UST_LOW), 1);
    assert_eq!(c.read(5 * MS + 2 * MS, UST_LOW), 2000);
    c.write(10 * MS, UST_LOW, 0xffff_fff0, ALL);
    c.write(10 * MS, UST_HIGH, 7, ALL);
    assert_eq!(c.read(10 * MS, UST_HIGH), 7);
    /* 16 microseconds later the low word carries into the high one. */
    assert_eq!(c.read(10 * MS + 16_000, UST_LOW), 0);
    assert_eq!(c.read(10 * MS + 16_000, UST_HIGH), 8);
    /* A zero store to both words, as the time driver does at load. */
    c.write(20 * MS, UST_LOW, 0, ALL);
    c.write(20 * MS, UST_HIGH, 0, ALL);
    assert_eq!(c.ust(20 * MS), 0);
}

#[test]
fn interrupt_status_clears_by_writing_ones_and_gates_the_line() {
    let mut c = Core::default();
    let t = up(&mut c, 0);
    start(&mut c, t, 1, CFG_OUT, CTL_RUN);
    run(&mut c, t + MS);
    assert_eq!(c.read(0, INTR_STATUS), ST_OUT_UNDERFLOW);
    assert!(!c.irq());
    c.write(t, INTR_MASK, ST_OUT_UNDERFLOW, ALL);
    assert!(c.irq());
    c.write(t, INTR_STATUS, ST_IN_OVERFLOW, ALL);
    assert!(c.irq());
    c.write(t, INTR_STATUS, 0xffff_ffff, ALL);
    assert_eq!(c.read(0, INTR_STATUS), 0);
    assert!(!c.irq());
}

#[test]
fn conversion_to_sixteen_bit_stereo() {
    let mut out = [0u8; 16];
    /* 8-bit unsigned mono: 0x80 is zero, 0xff is the top. */
    assert_eq!(convert_out(8, &[0x80, 0xff], &mut out), 8);
    assert_eq!(out[..8], [0, 0, 0, 0, 0, 0x7f, 0, 0x7f]);
    /* 16-bit stereo is copied. */
    assert_eq!(convert_out(CFG_OUT, &[1, 2, 3, 4], &mut out), 4);
    assert_eq!(out[..4], [1, 2, 3, 4]);
    /* 16-bit mono is doubled; 8-bit stereo keeps the pair. */
    assert_eq!(convert_out(1 | 8, &[1, 2], &mut out), 4);
    assert_eq!(out[..4], [1, 2, 1, 2]);
    assert_eq!(convert_out(4 | 8, &[0x80, 0x00], &mut out), 4);
    assert_eq!(out[..4], [0, 0, 0, 0x80]);
    silence_in(0, &mut out[..2]);
    assert_eq!(out[..2], [0x80, 0x80]);
    silence_in(1, &mut out[..2]);
    assert_eq!(out[..2], [0, 0]);
}

#[test]
fn audible_needs_dac1_powered() {
    let mut c = Core::default();
    assert!(!c.audible(0));
    let t = up(&mut c, 0);
    assert!(c.audible(t));
    codec_write(&mut c, t, 27, 0x00c0);
    assert!(!c.audible(t));
}

#[test]
fn busy_tracks_pending_work() {
    let mut c = Core::default();
    let t = up(&mut c, 0);
    assert!(!c.busy());
    start(&mut c, t, 1, CFG_OUT, CTL_RUN);
    assert!(!c.busy());
    c.write(t, CTL[1], 4, 0x1);
    assert!(c.busy());
    c.write(t, CTL[1], 0, 0x1);
    assert!(!c.busy());
    start(&mut c, t, 0, CFG_IN, CTL_RUN);
    assert!(c.busy());
}

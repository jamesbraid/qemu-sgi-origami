// SPDX-License-Identifier: BSD-3-Clause
//! Board memory on the device, on the hardware adapter and the software one.

use ati_r300::gpu::Resident;
use ati_r300_gpu_parity::common::Rng;
use ati_r300_gpu_parity::contexts;

#[test]
fn a_whole_board_is_written_and_read_across_its_slices() {
    // 256 MiB is two bindings on lavapipe.
    let size = 256u64 << 20;
    let mut rng = Rng(7);
    let page: Vec<u8> = (0..2048).flat_map(|_| rng.next().to_le_bytes()).collect();
    for ctx in contexts() {
        let board = Resident::new(&ctx, size).unwrap();
        for off in [0, size / 2 - 4096, size - 8192] {
            board.write(off, &page);
            assert!(board.read(off, 8192).unwrap() == page, "at {off:#x}");
        }
        assert!(Resident::sliced(&ctx, size, size / 4).is_err());
        println!("PARITY board memory on {}: 3 pages of 8 KiB", ctx.adapter());
    }
}

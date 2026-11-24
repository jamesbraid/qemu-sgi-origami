// SPDX-License-Identifier: BSD-3-Clause

//! `log_mask_ln!` stops after its first fragment: `rust_fwrite` returns 0 on
//! success, which `write_all` takes for failure. `log_ln!` writes in one call.

use std::{ffi::c_uint, fmt, io::Write};

pub use util::log::Log;
use util::{bindings::qemu_loglevel, log::LogGuard};

/// True if the log mask is selected.
pub fn enabled(mask: Log) -> bool {
    // SAFETY: qemu_loglevel is a plain flag word.
    unsafe { qemu_loglevel & (mask as c_uint) != 0 }
}

/// Write `args` and a newline to the log, in one write.
pub fn write_line(args: fmt::Arguments<'_>) {
    if let Some(mut log) = LogGuard::new() {
        let _ = log.write(format!("{args}\n").as_bytes());
    }
}

/// Log a line under a `Log` mask, formatting only if the mask is selected.
#[macro_export]
macro_rules! log_ln {
    ($mask:expr, $($arg:tt)*) => {{
        if $crate::enabled($mask) {
            $crate::write_line(format_args!($($arg)*));
        }
    }};
}

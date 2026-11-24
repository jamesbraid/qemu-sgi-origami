// SPDX-License-Identifier: BSD-3-Clause

//! Protocol state of the Indigo's serial keyboard and mouse; the C shell in
//! hw/input/sgi-kbd-mouse.c owns the input handlers, timers and the line.

use std::ffi::c_void;

pub mod keyboard;
pub mod mouse;

use keyboard::{Keyboard, Timer};
use mouse::Mouse;

pub const TIMER_KEEP: i32 = 0;
pub const TIMER_ARM: i32 = 1;
pub const TIMER_CANCEL: i32 = 2;

#[repr(C)]
pub struct KeyboardInfo {
    pub lamps: u8,
    pub dip: u8,
    pub auto_repeat: bool,
    pub legacy: bool,
    pub short_beeps: u32,
    pub long_beeps: u32,
}

/// # Safety
/// `ptr` must come from the matching `new` function and not be freed.
unsafe fn state<'a, T>(ptr: *mut c_void) -> &'a mut T {
    // SAFETY: the caller passes a live object or valid out pointer.
    unsafe { &mut *ptr.cast::<T>() }
}

#[no_mangle]
pub extern "C" fn sgi_kbd_new() -> *mut c_void {
    Box::into_raw(Box::<Keyboard>::default()).cast()
}

/// # Safety
/// `k` must come from [`sgi_kbd_new`], once.
#[no_mangle]
pub unsafe extern "C" fn sgi_kbd_free(k: *mut c_void) {
    // SAFETY: the caller passes a live object or valid out pointer.
    drop(unsafe { Box::from_raw(k.cast::<Keyboard>()) });
}

/// # Safety
/// `k` must be live.
#[no_mangle]
pub unsafe extern "C" fn sgi_kbd_reset(k: *mut c_void) {
    // SAFETY: the caller passes a live object or valid out pointer.
    unsafe { state::<Keyboard>(k) }.reset();
}

/// # Safety
/// `k` must be live.
#[no_mangle]
pub unsafe extern "C" fn sgi_kbd_host_byte(k: *mut c_void, byte: u8) {
    // SAFETY: the caller passes a live object or valid out pointer.
    unsafe { state::<Keyboard>(k) }.host_byte(byte);
}

/// # Safety
/// `k` must be live.
#[no_mangle]
pub unsafe extern "C" fn sgi_kbd_key(k: *mut c_void, number: u8, down: bool) {
    // SAFETY: the caller passes a live object or valid out pointer.
    unsafe { state::<Keyboard>(k) }.key(number, down);
}

/// # Safety
/// `k` must be live.
#[no_mangle]
pub unsafe extern "C" fn sgi_kbd_repeat(k: *mut c_void) {
    // SAFETY: the caller passes a live object or valid out pointer.
    unsafe { state::<Keyboard>(k) }.repeat();
}

/// The next byte for the host, or false when there is none.
///
/// # Safety
/// `k` must be live and `byte` writable.
#[no_mangle]
pub unsafe extern "C" fn sgi_kbd_pop(k: *mut c_void, byte: *mut u8) -> bool {
    // SAFETY: the caller passes a live object or valid out pointer.
    match unsafe { state::<Keyboard>(k) }.pop() {
        Some(b) => {
            // SAFETY: the caller passes a live object or valid out pointer.
            unsafe {
                *byte = b;
            }
            true
        }
        None => false,
    }
}

/// What the repeat timer must do; `ns` is set for `TIMER_ARM`.
///
/// # Safety
/// `k` must be live and `ns` writable.
#[no_mangle]
pub unsafe extern "C" fn sgi_kbd_take_timer(k: *mut c_void, ns: *mut u64) -> i32 {
    // SAFETY: the caller passes a live object or valid out pointer.
    match unsafe { state::<Keyboard>(k) }.take_timer() {
        Timer::Keep => TIMER_KEEP,
        Timer::Arm(delay) => {
            // SAFETY: the caller passes a live object or valid out pointer.
            unsafe {
                *ns = delay;
            }
            TIMER_ARM
        }
        Timer::Cancel => TIMER_CANCEL,
    }
}

/// # Safety
/// `k` must be live and `info` writable.
#[no_mangle]
pub unsafe extern "C" fn sgi_kbd_info(k: *mut c_void, info: *mut KeyboardInfo) {
    // SAFETY: the caller passes a live object or valid out pointer.
    let k = unsafe { state::<Keyboard>(k) };
    // SAFETY: the caller passes a live object or valid out pointer.
    unsafe {
        info.write(KeyboardInfo {
            lamps: k.lamps(),
            dip: k.dip,
            auto_repeat: k.auto_repeat(),
            legacy: k.legacy,
            short_beeps: k.short_beeps,
            long_beeps: k.long_beeps,
        });
    }
}

/// # Safety
/// `k` must be live.
#[no_mangle]
pub unsafe extern "C" fn sgi_kbd_configure(k: *mut c_void, dip: u8, legacy: bool) {
    // SAFETY: the caller passes a live object or valid out pointer.
    let k = unsafe { state::<Keyboard>(k) };
    k.dip = dip;
    k.legacy = legacy;
}

#[no_mangle]
pub extern "C" fn sgi_mouse_new() -> *mut c_void {
    Box::into_raw(Box::<Mouse>::default()).cast()
}

/// # Safety
/// `m` must come from [`sgi_mouse_new`], once.
#[no_mangle]
pub unsafe extern "C" fn sgi_mouse_free(m: *mut c_void) {
    // SAFETY: the caller passes a live object or valid out pointer.
    drop(unsafe { Box::from_raw(m.cast::<Mouse>()) });
}

/// # Safety
/// `m` must be live.
#[no_mangle]
pub unsafe extern "C" fn sgi_mouse_reset(m: *mut c_void) {
    // SAFETY: the caller passes a live object or valid out pointer.
    unsafe { state::<Mouse>(m) }.reset();
}

/// # Safety
/// `m` must be live.
#[no_mangle]
pub unsafe extern "C" fn sgi_mouse_motion(m: *mut c_void, dx: i32, dy: i32) {
    // SAFETY: the caller passes a live object or valid out pointer.
    unsafe { state::<Mouse>(m) }.motion(dx, dy);
}

/// # Safety
/// `m` must be live.
#[no_mangle]
pub unsafe extern "C" fn sgi_mouse_button(m: *mut c_void, mask: u8, down: bool) {
    // SAFETY: the caller passes a live object or valid out pointer.
    unsafe { state::<Mouse>(m) }.button(mask, down);
}

/// Queue the next packet; false when none is pending or the last is unread.
///
/// # Safety
/// `m` must be live.
#[no_mangle]
pub unsafe extern "C" fn sgi_mouse_packet(m: *mut c_void) -> bool {
    // SAFETY: the caller passes a live object or valid out pointer.
    unsafe { state::<Mouse>(m) }.packet()
}

/// # Safety
/// `m` must be live.
#[no_mangle]
pub unsafe extern "C" fn sgi_mouse_pending(m: *mut c_void) -> bool {
    // SAFETY: the caller passes a live object or valid out pointer.
    unsafe { state::<Mouse>(m) }.pending()
}

/// # Safety
/// `m` must be live and `byte` writable.
#[no_mangle]
pub unsafe extern "C" fn sgi_mouse_pop(m: *mut c_void, byte: *mut u8) -> bool {
    // SAFETY: the caller passes a live object or valid out pointer.
    match unsafe { state::<Mouse>(m) }.pop() {
        Some(b) => {
            // SAFETY: the caller passes a live object or valid out pointer.
            unsafe {
                *byte = b;
            }
            true
        }
        None => false,
    }
}

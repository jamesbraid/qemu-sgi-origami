// SPDX-License-Identifier: BSD-3-Clause

//! A device's back-pointer to itself and the timer built on it.

use std::{pin::Pin, ptr::NonNull};

use common::uninit::MaybeUninitField;
use util::timer::{Timer, CLOCK_VIRTUAL};

/// A pointer from a part of a device back to the device that owns it, for
/// callbacks that get only the part.
pub struct BackRef<T>(NonNull<T>);

// SAFETY: the pointer is only dereferenced to a shared reference.
unsafe impl<T> Sync for BackRef<T> {}

impl<T> BackRef<T> {
    /// # Safety
    ///
    /// `owner` must be non-null and outlive every use of the `BackRef`.
    pub unsafe fn new(owner: *const T) -> Self {
        // SAFETY: not null, by the caller.
        Self(unsafe { NonNull::new_unchecked(owner.cast_mut()) })
    }

    pub fn get(&self) -> &T {
        // SAFETY: the owner outlives the `BackRef`, by `new`.
        unsafe { self.0.as_ref() }
    }
}

/// A virtual-clock timer in device `D`, which `fire` runs on expiry.
pub struct DeviceTimer<D> {
    timer: Timer,
    owner: BackRef<D>,
    fire: fn(&D),
}

impl<D> DeviceTimer<D> {
    /// Initialise the field `slot` of a device, from its instance init.
    ///
    /// # Safety
    ///
    /// The device must stay at its address, as a QOM object does, until the
    /// timer is gone.
    pub unsafe fn init(mut slot: MaybeUninitField<'_, D, Self>, fire: fn(&D)) {
        // SAFETY: the device owns the timer, so outlives it.
        let owner = unsafe { BackRef::new(MaybeUninitField::parent(&slot)) };
        let timer = slot.write(Self {
            // SAFETY: initialized just below, before it can be armed.
            timer: unsafe { Timer::new() },
            owner,
            fire,
        });
        // SAFETY: the device is pinned in QOM memory, by the caller.
        let timer = unsafe { Pin::new_unchecked(timer) };
        Timer::init_full(
            timer,
            None,
            CLOCK_VIRTUAL,
            Timer::NS,
            0,
            |t: &Self| (t.fire)(t.owner.get()),
            |t| &mut t.timer,
        );
    }
}

impl<D> std::ops::Deref for DeviceTimer<D> {
    type Target = Timer;

    fn deref(&self) -> &Timer {
        &self.timer
    }
}

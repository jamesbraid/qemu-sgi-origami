// SPDX-License-Identifier: BSD-3-Clause

//! Fork-join over parked host threads for one command: jobs are plain data, every call returns
//! before `run` does, results in job order. Replaceable by `sgi_engine::tile_pool` once pinned.

use std::collections::VecDeque;
use std::ffi::{c_char, CStr};
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering::Relaxed};
use std::sync::{Condvar, Mutex, MutexGuard, PoisonError};

/// Most workers one command may use.
pub const MAX_WORKERS: usize = 64;

/// Fewest samples (triangle and rectangle) or pixels (execute) a command
/// needs before it goes wide.
pub const DEFAULT_MIN: usize = 1024;

pub(crate) const BAD_SETTING: &CStr = c"SGI_CRIME_WORKERS or SGI_CRIME_WIDE_MIN is out of range";
pub(crate) const WORKER_FAILED: &CStr = c"render worker failed";

/// How wide commands run: `workers` threads for commands of `min` or more.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Wide {
    pub workers: usize,
    pub min: usize,
}

impl Wide {
    /// One thread: nothing goes wide.
    pub const ONE: Self = Self { workers: 1, min: 0 };

    pub fn applies(&self, size: usize) -> bool {
        self.workers > 1 && size >= self.min
    }
}

#[cfg(test)]
thread_local! {
    static WIDE_RUNS: std::cell::Cell<[usize; 2]> = const { std::cell::Cell::new([0; 2]) };
}

/// Note that a command's plan (0) or execute (1) ran wide, for the test that it did.
pub(crate) fn ran_wide(stage: usize) {
    #[cfg(test)]
    WIDE_RUNS.with(|n| {
        let mut runs = n.get();
        runs[stage] += 1;
        n.set(runs);
    });
    #[cfg(not(test))]
    let _ = stage;
}

#[cfg(test)]
pub(crate) fn wide_runs() -> [usize; 2] {
    WIDE_RUNS.with(std::cell::Cell::get)
}

static WORKERS: AtomicUsize = AtomicUsize::new(0);
/// The smallest wide command plus one; zero until set.
static MIN: AtomicUsize = AtomicUsize::new(0);

/// An environment variable that must be a whole number from `low` to `high` if set.
struct Setting {
    name: &'static CStr,
    low: usize,
    high: usize,
}

const WORKER_COUNT: Setting = Setting {
    name: c"SGI_CRIME_WORKERS",
    low: 1,
    high: MAX_WORKERS,
};
const WIDE_MIN: Setting = Setting {
    name: c"SGI_CRIME_WIDE_MIN",
    low: 0,
    high: 1 << 24,
};

/// The value of `setting`, `None` if unset.
fn number(setting: &Setting) -> Result<Option<usize>, &'static CStr> {
    let (low, high) = (setting.low, setting.high);

    match std::env::var(setting.name.to_str().unwrap_or_default()) {
        Ok(text) => text
            .parse::<usize>()
            .ok()
            .filter(|n| (low..=high).contains(n))
            .map(Some)
            .ok_or(BAD_SETTING),
        Err(std::env::VarError::NotPresent) => Ok(None),
        Err(_) => Err(BAD_SETTING),
    }
}

/// `SGI_CRIME_WORKERS` (1 to 64) and `SGI_CRIME_WIDE_MIN`, else the host's cores up to 8 and
/// `DEFAULT_MIN`; a value that is not a whole number in range is refused, not replaced.
pub fn wide() -> Result<Wide, &'static CStr> {
    let mut workers = WORKERS.load(Relaxed);
    let mut min = MIN.load(Relaxed);

    if workers == 0 {
        workers = number(&WORKER_COUNT)?.unwrap_or_else(|| {
            std::thread::available_parallelism()
                .map_or(1, usize::from)
                .min(8)
        });
        WORKERS.store(workers, Relaxed);
    }
    if min == 0 {
        min = number(&WIDE_MIN)?.unwrap_or(DEFAULT_MIN) + 1;
        MIN.store(min, Relaxed);
    }
    Ok(Wide {
        workers,
        min: min - 1,
    })
}

/// `sgi_crime_wide_check`: false if a worker variable in the environment is out of range,
/// naming it and its range in `*name`, `*low` and `*high`; realize calls it.
///
/// # Safety
/// `name`, `low` and `high` must be writable.
#[no_mangle]
pub unsafe extern "C" fn sgi_crime_wide_check(
    name: *mut *const c_char,
    low: *mut u64,
    high: *mut u64,
) -> bool {
    for setting in [&WORKER_COUNT, &WIDE_MIN] {
        if number(setting).is_err() {
            // SAFETY: guaranteed by the caller.
            unsafe {
                *name = setting.name.as_ptr();
                *low = setting.low as u64;
                *high = setting.high as u64;
            }
            return false;
        }
    }
    wide().is_ok()
}

type Task = *const (dyn Fn() + Sync);

/// What the parked workers look at under the lock.
struct Gate {
    task: Option<Task>,
    generation: u64,
    /// Workers that may still join this generation, and those running it.
    open: usize,
    active: usize,
    spawned: usize,
}

// SAFETY: the task is only called while `run` holds the borrow it came from.
unsafe impl Send for Gate {}

struct Pool {
    gate: Mutex<Gate>,
    wake: Condvar,
    idle: Condvar,
    /// One command at a time: a task slot is one command's.
    one_at_a_time: Mutex<()>,
}

static POOL: Pool = Pool {
    gate: Mutex::new(Gate {
        task: None,
        generation: 0,
        open: 0,
        active: 0,
        spawned: 0,
    }),
    wake: Condvar::new(),
    idle: Condvar::new(),
    one_at_a_time: Mutex::new(()),
};

fn lock<T>(mutex: &Mutex<T>) -> MutexGuard<'_, T> {
    mutex.lock().unwrap_or_else(PoisonError::into_inner)
}

/// A parked worker: join each generation with room left, run its task, park.
fn worker() {
    let mut seen = 0;
    let mut gate = lock(&POOL.gate);

    loop {
        if gate.generation != seen {
            seen = gate.generation;
            if let (Some(task), true) = (gate.task, gate.open > 0) {
                gate.open -= 1;
                gate.active += 1;
                drop(gate);
                // SAFETY: `broadcast` keeps the task alive until `active` is zero.
                unsafe {
                    (*task)();
                }
                gate = lock(&POOL.gate);
                gate.active -= 1;
                if gate.active == 0 {
                    POOL.idle.notify_all();
                }
                continue;
            }
        }
        gate = POOL.wake.wait(gate).unwrap_or_else(PoisonError::into_inner);
    }
}

/// Call `task` on the calling thread and on up to `helpers` parked workers,
/// returning when every call has returned. `task` must not unwind.
fn broadcast(helpers: usize, task: &(dyn Fn() + Sync)) {
    let _only = lock(&POOL.one_at_a_time);

    {
        let mut gate = lock(&POOL.gate);

        while gate.spawned < helpers {
            if std::thread::Builder::new()
                .name("crime-worker".into())
                .spawn(worker)
                .is_err()
            {
                break;
            }
            gate.spawned += 1;
        }
        // SAFETY: the pointer is cleared and `active` waited to zero below, so
        // no worker holds it once this returns.
        let erased: Task = unsafe { std::mem::transmute::<&(dyn Fn() + Sync), Task>(task) };

        gate.task = Some(erased);
        gate.generation += 1;
        gate.open = helpers.min(gate.spawned);
    }
    POOL.wake.notify_all();
    task();
    let mut gate = lock(&POOL.gate);

    gate.task = None;
    gate.open = 0;
    while gate.active != 0 {
        gate = POOL.idle.wait(gate).unwrap_or_else(PoisonError::into_inner);
    }
    drop(gate);
}

/// Run `work` on every job over `workers` threads counting the caller, each with a state from
/// `init`; results come back in job order, the states for the caller to total, a panic is an `Err`.
pub fn run<J, S, T>(
    workers: usize,
    jobs: Vec<J>,
    init: impl Fn() -> S + Sync,
    work: impl Fn(&mut S, J) -> T + Sync,
) -> Result<(Vec<T>, Vec<S>), &'static CStr>
where
    J: Send,
    S: Send,
    T: Send,
{
    let count = jobs.len();
    let queue = Mutex::new(jobs.into_iter().enumerate().collect::<VecDeque<_>>());
    let parts = Mutex::new(Vec::new());
    let failed = AtomicBool::new(false);
    let share = || {
        let ran = catch_unwind(AssertUnwindSafe(|| {
            let mut state = init();
            let mut done = Vec::new();

            loop {
                let next = lock(&queue).pop_front();
                let Some((index, job)) = next else { break };

                done.push((index, work(&mut state, job)));
            }
            (done, state)
        }));

        match ran {
            Ok(part) => lock(&parts).push(part),
            Err(_) => failed.store(true, Relaxed),
        }
    };

    broadcast(workers.min(count).saturating_sub(1), &share);
    if failed.load(Relaxed) {
        return Err(WORKER_FAILED);
    }
    let mut results: Vec<Option<T>> = (0..count).map(|_| None).collect();
    let mut states = Vec::new();

    let parts = std::mem::take(&mut *lock(&parts));

    for (done, state) in parts {
        for (index, result) in done {
            results[index] = Some(result);
        }
        states.push(state);
    }
    let results = results.into_iter().collect::<Option<Vec<T>>>();

    results.map(|r| (r, states)).ok_or(WORKER_FAILED)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn results_come_back_in_job_order_whatever_the_width() {
        for workers in [1, 2, 3, 8] {
            let (results, states) = run(
                workers,
                (0..100u32).collect(),
                || 0u32,
                |n, job| {
                    *n += 1;
                    job * 3
                },
            )
            .unwrap();

            assert_eq!(results, (0..100u32).map(|j| j * 3).collect::<Vec<_>>());
            assert_eq!(states.iter().sum::<u32>(), 100);
        }
    }

    #[test]
    fn a_panicking_job_is_an_error_not_a_lost_result() {
        for workers in [1, 4] {
            let out = run(
                workers,
                (0..16u32).collect(),
                || (),
                |(), job| {
                    assert_ne!(job, 11);
                    job
                },
            );

            assert_eq!(out.err(), Some(WORKER_FAILED));
        }
    }

    #[test]
    fn jobs_may_borrow_disjoint_slices() {
        let mut data = vec![0u32; 1000];
        let jobs: Vec<&mut [u32]> = data.chunks_mut(64).collect();

        run(
            3,
            jobs,
            || (),
            |(), chunk| chunk.iter_mut().for_each(|v| *v += 1),
        )
        .unwrap();
        assert!(data.iter().all(|&v| v == 1));
    }

    #[test]
    fn a_setting_outside_its_range_is_refused_not_replaced() {
        const NAME: &str = "SGI_CRIME_TEST_SETTING";
        const TEST: Setting = Setting {
            name: c"SGI_CRIME_TEST_SETTING",
            low: 1,
            high: 64,
        };

        assert_eq!(number(&TEST), Ok(None));
        for (text, want) in [
            ("1", Ok(Some(1))),
            ("64", Ok(Some(64))),
            ("0", Err(BAD_SETTING)),
        ] {
            std::env::set_var(NAME, text);
            assert_eq!(number(&TEST), want, "{text}");
        }
        for text in ["65", "-1", "", "auto", "8 "] {
            std::env::set_var(NAME, text);
            assert_eq!(number(&TEST), Err(BAD_SETTING), "{text:?}");
        }
        std::env::remove_var(NAME);
    }
}

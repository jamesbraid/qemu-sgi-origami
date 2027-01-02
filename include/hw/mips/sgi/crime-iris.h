/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The shared iris CRIME renderer over board RAM (rust/sgi-gpu/src/crime.rs).
 * Register writes queue for the engine's own threads, which draw into RAM
 * off the BQL; the shell publishes what they wrote from the BQL.
 */
#ifndef HW_MIPS_SGI_CRIME_IRIS_H
#define HW_MIPS_SGI_CRIME_IRIS_H

#ifdef CONFIG_HAVE_SGI_GPU
#define CRIME_HAS_IRIS true
#else
#define CRIME_HAS_IRIS false
#endif

/* The library's bound, which builds without it still need to load its state. */
#define SGI_CRIME_IRIS_STATE_WORDS_MAX (3 + 0x6000 / 4 + 3 * 65536)

typedef struct CrimeIris CrimeIris;

/* Callbacks run on engine threads, except mark, which publish calls. */
typedef struct CrimeIrisHost {
    void *opaque;
    /* Board RAM as one host block; a RAM identity is an offset into it. */
    uint8_t *ram;
    uint64_t ram_size;
    /* Bumped (atomically, from 1) whenever resolve could answer differently. */
    uint64_t *map_generation;
    /* True if the bus range is wholly writable RAM; *ram is its identity. */
    bool (*resolve)(void *opaque, uint64_t bus, uint32_t length, uint64_t *ram);
    void (*mark)(void *opaque, uint64_t ram, uint64_t length);
    void (*thread_enter)(void *opaque);
    void (*thread_exit)(void *opaque);
    /* The engine went busy or idle. */
    void (*busy)(void *opaque, bool busy);
    void (*note)(void *opaque, const char *text);
} CrimeIrisHost;

/* Offsets are from CRIME_RE_BASE. threads 0 keeps the engine's default. */
CrimeIris *sgi_crime_iris_new(const CrimeIrisHost *host, uint32_t threads);
/* Ends the engine's threads; what is still queued is dropped. */
void sgi_crime_iris_free(CrimeIris *it);
/* False only if the interface buffer stayed full for seconds. */
bool sgi_crime_iris_write(CrimeIris *it, uint32_t off, uint64_t val,
                          uint32_t bits);
/* CRIME's answer now; false where it makes the CPU retry (caller waits). */
bool sgi_crime_iris_read(CrimeIris *it, uint32_t off, uint32_t *val);
/* The same while the engine is halted: registers as it left them, no wait. */
void sgi_crime_iris_read_halted(CrimeIris *it, uint32_t off, uint32_t *val);
uint32_t sgi_crime_iris_level(CrimeIris *it);
bool sgi_crime_iris_idle(CrimeIris *it);
bool sgi_crime_iris_drain(CrimeIris *it, uint64_t ns);
/* Calls mark for the RAM drawn since the last call. */
void sgi_crime_iris_publish(CrimeIris *it);
/* Primitives drawn, and how many of them the interpreter drew. */
uint64_t sgi_crime_iris_drawn(CrimeIris *it);
uint64_t sgi_crime_iris_interp_draws(CrimeIris *it);
/* Halts the engine and publishes what it wrote; queued writes stay queued. */
void sgi_crime_iris_halt(CrimeIris *it);
/* Test aid: wait this many microseconds before each MTE transfer. */
void sgi_crime_iris_set_transfer_lag(CrimeIris *it, uint64_t us);
/* Power-on registers and an empty queue. */
void sgi_crime_iris_reset(CrimeIris *it);
size_t sgi_crime_iris_state_words_max(void);
/* Halts the engine and gives its state: 0 on failure. Restart with _start. */
size_t sgi_crime_iris_export(CrimeIris *it, uint32_t *out, size_t cap);
void sgi_crime_iris_start(CrimeIris *it);
/*
 * Halts the engine and loads an exported state, leaving it halted: false if
 * the words are not one.
 */
bool sgi_crime_iris_import(CrimeIris *it, const uint32_t *words, size_t n);

#endif

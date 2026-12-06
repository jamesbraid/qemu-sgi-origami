/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Check that no TLB write or ASID change leaves a stale translation behind:
 * one cached in each mode is read again after its entry is replaced.
 */

#include "rom.h"
#include "probe-symbols.h"

const char rom_name[] = "tlbflush";

#define KSEG1_OF(pa) (0xffffffffa0000000ull + (pa))

/* 64 Kbyte aligned frames, each holding its own number at offset 0. */
#define FRAME(n)  (0x00500000ull + (n) * 0x10000ull)
#define PAT(n)    (0xc0de0000u + (n))
#define NFRAMES   6

/* Wired global pair holding the user and supervisor probe and its marker. */
#define PROBE_CODE_VA 0x0000000040400000ull
#define PROBE_DATA_VA 0x0000000040401000ull
#define PROBE_CODE_PA 0x00300000ull
#define PROBE_DATA_PA 0x00301000ull
#define MARKER_VALUE  0x5a5aa5a5u

enum { KERNEL, USER, SUPERVISOR, ERL, MODES };

static const uint64_t mode_va[MODES] = {
    0x0000000011000000ull, 0x0000000012000000ull, 0x0000000013000000ull,
    0xffffffffe0100000ull,
};

static uint32_t kstatus;
static int seq;

/* Loads a word in the mode under test, then returns to the kernel. */
__asm__(".pushsection .text.rom_flush_probe, \"ax\"\n\t"
        ".set push\n\t"
        ".set noreorder\n\t"
        ".globl rom_flush_probe\n"
        "rom_flush_probe:\n\t"
        "lw $27, 0($27)\n\t"
        "sw $27, 8($26)\n\t"
        "syscall\n\t"
        "nop\n\t"
        ".globl rom_flush_probe_end\n"
        "rom_flush_probe_end:\n\t"
        ".set pop\n\t"
        ".popsection");

/* Volatile keeps the accesses through the uncached alias. */
static volatile uint32_t *phys(uint64_t pa)
{
    /* Volatile keeps the accesses through the uncached alias. */
    return (volatile uint32_t *)(unsigned long)KSEG1_OF(pa);
}

static uint64_t lo(int n, int global)
{
    return rom_entrylo(FRAME(n), ROM_ENTRYLO_V | ROM_ENTRYLO_D |
                       (global ? ROM_ENTRYLO_G : 0), ROM_CACHE_NONCOHERENT);
}

static void stage(uint64_t va, uint32_t mask, uint64_t lo0, uint64_t lo1,
                  uint32_t asid)
{
    rom_set_pagemask(mask);
    rom_set_entryhi(va | asid);
    rom_set_entrylo0(lo0);
    rom_set_entrylo1(lo1);
}

static void wi(int idx, uint64_t va, uint32_t mask, uint64_t lo0,
               uint64_t lo1, uint32_t asid)
{
    stage(va, mask, lo0, lo1, asid);
    rom_set_index(idx);
    __asm__ __volatile__("tlbwi" : : : "memory");
}

/* Park an entry at a VPN nothing else uses, so no two entries match. */
static void kill(int idx)
{
    wi(idx, 0x3e000000ull + idx * 0x20000ull, ROM_PAGEMASK_4K, 0, 0, 0);
}

static void wr(uint64_t va, uint32_t mask, uint64_t lo0, uint64_t lo1)
{
    stage(va, mask, lo0, lo1, 0);
    __asm__ __volatile__("tlbwr" : : : "memory");
}

static uint32_t load(int mode, uint64_t va)
{
    uint32_t v, st;
    /* Volatile keeps the stores through the uncached alias. */
    volatile unsigned char *dst = (volatile unsigned char *)
        KSEG1_OF(PROBE_CODE_PA);
    unsigned long i;

    switch (mode) {
    case KERNEL:
        __asm__ __volatile__("lw %0, 0(%1)" : "=r"(v) : "r"(va) : "memory");
        return v;
    case ERL:
        st = rom_get_status();
        rom_set_status(st | ROM_ST_ERL);
        __asm__ __volatile__("lw %0, 0(%1)" : "=r"(v) : "r"(va) : "memory");
        rom_set_status(st);
        return v;
    default:
        break;
    }
    for (i = 0; i < (unsigned long)(rom_flush_probe_end - rom_flush_probe);
         i++) {
        dst[i] = rom_flush_probe[i];
    }
    *phys(PROBE_DATA_PA + 8) = 0;
    rom_exc_reset();
    rom_exc.status_set = kstatus | ROM_ST_EXL;
    ROM_TRY("move $27, %[va]\n\t"
            "move $26, %[data]\n\t"
            "dmtc0 %[entry], $14\n\t"
            "mtc0 %[st], $12\n\t"
            "eret",
            [va] "r"(va), [data] "r"(PROBE_DATA_VA),
            [entry] "r"(PROBE_CODE_VA),
            [st] "r"(ROM_ST_BEV | ROM_ST_EXL |
                     (mode == USER ? ROM_ST_KSU_USER :
                                     ROM_ST_KSU_SUPERVISOR)));
    return *phys(PROBE_DATA_PA + 8);
}

static void chk(int mode, uint64_t va, int frame)
{
    rom_assert_eq(++seq, PAT(frame), load(mode, va));
}

/* Replace both halves of a pair, by index and at random, and read them. */
static void pair_test(int mode, uint32_t mask, uint64_t half, int last)
{
    uint64_t va = mode_va[mode], odd = va + half, far = va + 0x100000;

    wi(1, va, mask, lo(0, 1), lo(1, 1), 0);
    chk(mode, va, 0);
    chk(mode, odd, 1);
    wi(1, va, mask, lo(2, 1), lo(3, 1), 0);
    chk(mode, va, 2);
    chk(mode, odd, 3);
    /* An unchanged rewrite still translates. */
    wi(1, va, mask, lo(2, 1), lo(3, 1), 0);
    chk(mode, va, 2);
    chk(mode, odd, 3);
    wi(1, va, mask, lo(0, 1), lo(3, 1), 0);
    chk(mode, va, 0);
    chk(mode, odd, 3);
    wi(1, va, mask, lo(0, 1), lo(1, 1), 0);
    chk(mode, va, 0);
    chk(mode, odd, 1);

    kill(1);

    /* Random writes: the displaced entry is shadowed, then covered. */
    wi(last, va, mask, lo(0, 1), lo(1, 1), 0);
    chk(mode, va, 0);
    chk(mode, odd, 1);
    wr(va, mask, lo(2, 1), lo(3, 1));
    chk(mode, va, 2);
    chk(mode, odd, 3);
    wr(far, mask, lo(4, 1), lo(5, 1));
    wr(va, mask, lo(4, 1), lo(5, 1));
    chk(mode, va, 4);
    chk(mode, odd, 5);

    /* A displaced entry with an invalid half is flushed outright. */
    wi(last, va, mask, lo(0, 1), 0, 0);
    chk(mode, va, 0);
    wr(far, mask, lo(1, 1), lo(1, 1));
    wi(1, va, mask, lo(2, 1), lo(3, 1), 0);
    chk(mode, va, 2);
    chk(mode, odd, 3);
    kill(1);
    kill(last);
}

/* An ASID change must hide non-global translations and keep global ones. */
static void asid_test(int mode)
{
    uint64_t va = mode_va[mode], g = va + 0x200000;

    wi(1, va, ROM_PAGEMASK_4K, lo(0, 0), lo(0, 0), 1);
    wi(2, va, ROM_PAGEMASK_4K, lo(1, 0), lo(1, 0), 2);
    wi(3, g, ROM_PAGEMASK_4K, lo(2, 1), lo(2, 1), 0);
    rom_set_entryhi(1);
    chk(mode, va, 0);
    chk(mode, g, 2);
    rom_set_entryhi(2);
    chk(mode, va, 1);
    chk(mode, g, 2);
    rom_set_entryhi(1);
    chk(mode, va, 0);
    wi(3, g, ROM_PAGEMASK_4K, lo(3, 1), lo(3, 1), 1);
    chk(mode, g, 3);
    rom_set_entryhi(2);
    chk(mode, g, 3);
    rom_set_entryhi(0);
    kill(1);
    kill(2);
    kill(3);
}

void rom_main(void)
{
    unsigned int probe = ROM_TLB_ENTRIES - 1, back;
    int mode, i, last;

    kstatus = rom_get_status();
    rom_exc_reset();
    rom_tlb_park(ROM_TLB_ENTRIES);
    for (i = 0; i < NFRAMES; i++) {
        *phys(FRAME(i)) = PAT(i);
    }

    /* Smaller TLBs reduce Wired modulo their entry count. */
    rom_set_wired(probe);
    back = rom_get_wired();
    last = (back == probe ? ROM_TLB_ENTRIES : (int)(probe - back)) - 1;
    rom_set_wired(0);

    wi(0, PROBE_CODE_VA, ROM_PAGEMASK_4K,
       rom_entrylo(PROBE_CODE_PA, ROM_ENTRYLO_V | ROM_ENTRYLO_D |
                   ROM_ENTRYLO_G, ROM_CACHE_NONCOHERENT),
       rom_entrylo(PROBE_DATA_PA, ROM_ENTRYLO_V | ROM_ENTRYLO_D |
                   ROM_ENTRYLO_G, ROM_CACHE_NONCOHERENT), 0);
    /* Wire every entry below the victim so Random selects it. */
    rom_set_wired(last);
    rom_assert_eq(++seq, last, rom_get_random());

    for (mode = 0; mode < MODES; mode++) {
        pair_test(mode, ROM_PAGEMASK_4K, 0x1000, last);
        pair_test(mode, ROM_PAGEMASK_64K, 0x10000, last);
        asid_test(mode);
    }
}

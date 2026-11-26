/*
 * Addresses and widths the SGI register tests share.
 *
 * Every value here is a literal repeated from the machine's published
 * address map. None of it is included from the model's own headers: a test
 * that borrowed the model's constant could not catch the model getting that
 * constant wrong.
 *
 * A name belongs here only when every test that defines it means the same
 * address. Spelling differences do not matter, values do. Names two tests
 * give genuinely different values stay local to each test.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

#ifndef SGI_TEST_H
#define SGI_TEST_H

#include "prereq.h"

/*
 * The processor-physical I/O space (007-3410's "I/O space"), whose small
 * and big windows reach the XIO widgets.
 */
#define SPACE_IO                UINT64_C(0x20000000000)
#define DEV_MEMORY_SPACE        (1u << 12)

/* The Hub and the stride between nodes. */
#define SPACE_HUB               UINT64_C(0x10000000000)
#define HUB_LOCAL               (SPACE_IO + 0x01000000)
#define NODE_STRIDE             UINT64_C(0x100000000)
#define PI_INT_PEND0            0x98

/*
 * PCI configuration space. A few of these tests reach Linux's pci_regs.h
 * through hw/pci/pci.h, which gives the first three the same values under
 * the same names but spells the literals differently, so defer to whatever
 * is already in scope rather than redefine it. The two base-address offsets
 * are this project's shorter names for what Linux calls PCI_BASE_ADDRESS_0
 * and PCI_BASE_ADDRESS_1.
 */
#ifndef PCI_COMMAND
#define PCI_COMMAND             0x04
#endif
#ifndef PCI_COMMAND_MEMORY
#define PCI_COMMAND_MEMORY      0x0002
#endif
#ifndef PCI_COMMAND_MASTER
#define PCI_COMMAND_MASTER      0x0004
#endif
#define PCI_BAR0                0x10
#define PCI_BAR1                0x14

/* The PROM image, and where a test plants generated processor code. */
#define PROM_SIZE               UINT64_C(0x1686a8)
#define CODE_START              0x400

/*
 * Guest RAM of size, written as a string such as "32768M" or as the format
 * "%uM", for a machine whose total is larger than a builder host's memory.
 * Plain -m maps the RAM as one reservation, and the kernel's overcommit
 * heuristic refuses a reservation larger than RAM plus swap whether or not
 * a test touches the pages; reserve=off maps it without one. Use it only
 * for the launches a small host cannot back, so the ordinary ones keep
 * exercising -m.
 */
#define SGI_UNRESERVED_RAM(size) \
    "-object memory-backend-ram,id=sgi-ram,size=" size ",reserve=off " \
    "-machine memory-backend=sgi-ram"

/*
 * Whether a launch of @smp processors is left to the thorough speed. From
 * 256 processors a launch peaks near 34 GiB under meson's malloc
 * perturbation, more than a CI shard has.
 */
static inline bool sgi_launch_is_thorough_only(int64_t smp)
{
    return smp >= 256 && !g_test_slow();
}

/* The memory in MiB the host gives this process: RAM, or a tighter cgroup. */
static inline uint64_t sgi_host_memory_mib(void)
{
    g_autofree char *meminfo = NULL, *groups = NULL;
    uint64_t mib = UINT64_MAX;
    const char *total, *unified;
    char *dir;

    g_file_get_contents("/proc/meminfo", &meminfo, NULL, NULL);
    total = meminfo ? strstr(meminfo, "MemTotal:") : NULL;
    if (total) {
        mib = g_ascii_strtoull(total + strlen("MemTotal:"), NULL, 10) / 1024;
    }
    g_file_get_contents("/proc/self/cgroup", &groups, NULL, NULL);
    unified = groups && g_str_has_prefix(groups, "0::") ? groups :
              groups ? strstr(groups, "\n0::") : NULL;
    if (!unified) {
        return mib;
    }
    unified += unified[0] == '\n';
    dir = g_strndup(unified + 3, strcspn(unified + 3, "\n"));
    while (dir[0] == '/') {
        g_autofree char *file = g_strdup_printf("/sys/fs/cgroup%s/memory.max",
                                                dir);
        g_autofree char *max = NULL;
        char *up;

        if (g_file_get_contents(file, &max, NULL, NULL) &&
            g_ascii_isdigit(max[0])) {
            mib = MIN(mib, g_ascii_strtoull(max, NULL, 10) >> 20);
        }
        if (!strcmp(dir, "/")) {
            break;
        }
        up = g_path_get_dirname(dir);
        g_free(dir);
        dir = up;
    }
    g_free(dir);
    return mib;
}

/* Launches the runner may have going at once: QEMU_TEST_PROCESSES, else 1. */
static inline unsigned int sgi_test_processes(void)
{
    const char *value = g_getenv("QEMU_TEST_PROCESSES");
    uint64_t n = value ? g_ascii_strtoull(value, NULL, 10) : 0;

    return n ? MIN(n, 1024) : 1;
}

/*
 * MiB for @processes launches of @nodes nodes at once: a launch peaks near
 * 1 GiB plus 192 MiB a node. Even one process leaves room for a peer.
 */
static inline uint64_t sgi_launch_need_mib(unsigned int nodes,
                                           unsigned int processes)
{
    return MAX(processes, 2u) * (1024 + UINT64_C(192) * nodes);
}

/*
 * Skip unless the host holds every concurrent launch of this size; true when
 * it skipped. QEMU_TEST_REQUIRE_HOST_MEMORY makes it a failure.
 */
static inline bool sgi_skip_if_host_too_small(unsigned int nodes)
{
    unsigned int processes = sgi_test_processes();
    uint64_t need = sgi_launch_need_mib(nodes, processes);
    uint64_t have = sgi_host_memory_mib();
    g_autofree char *why = NULL;

    if (have >= need) {
        return false;
    }
    why = g_strdup_printf("needs %" PRIu64 " GiB for %u nodes with %u "
                          "launches at once, host has %" PRIu64 " GiB",
                          (need + 1023) / 1024, nodes, MAX(processes, 2u),
                          have / 1024);
    qtest_prereq_missing("HOST_MEMORY", why);
    return true;
}

#endif /* SGI_TEST_H */

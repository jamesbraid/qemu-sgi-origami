/* SPDX-License-Identifier: BSD-3-Clause */
/* SGI SHub 2 node controller, local and global MMR windows. */
#ifndef HW_IA64_SGI_SHUB2_H
#define HW_IA64_SGI_SHUB2_H

#include "hw/core/sysbus.h"
#include "chardev/char-fe.h"
#include "qom/object.h"
#include "qemu/notify.h"
#include "hw/mips/sgi/net-cable.h"

#define TYPE_SGI_SHUB2 "sgi-shub2"
OBJECT_DECLARE_SIMPLE_TYPE(SGIShub2State, SGI_SHUB2)

/* Both windows span the 32-bit register offset space. */
#define SGI_SHUB2_MMR_SIZE 0x100000000ULL

/* Words firmware stores and reads back, one slot per instance of a row. */
#define SGI_SHUB2_STORE_SLOTS 3826

/* Bytes of L1 reply held behind the word the firmware is looking at. */
#define SGI_SHUB2_L1_RX_SIZE 512

/*
 * The board's flash fills the last 16 MiB of both windows, and the last 12 MiB
 * of it is the PROM the processors see at the reset window.
 */
#define SGI_SHUB2_FLASH_BASE  0xff000000ULL
#define SGI_SHUB2_FLASH_SIZE  0x1000000ULL
#define SGI_SHUB2_FLASH_IMAGE 0x400000ULL

/* Where the board maps the local window, and the global one at NASID 0. */
#define SGI_SHUB2_LOCAL_MMR_BASE  0x200000000ULL
#define SGI_SHUB2_GLOBAL_MMR_BASE 0x300000000ULL

/* Every NASID's space: the 50 physical address bits. */
#define SGI_SHUB2_NASID_SPACE     (1ULL << 50)

/* Block transfer engines. */
#define SGI_SHUB2_BTES 4

typedef struct SGIShub2Bte {
    uint64_t csr;
    uint64_t addr[3];       /* source, destination, notification */
} SGIShub2Bte;

struct SGIShub2State {
    SysBusDevice parent_obj;

    MemoryRegion local_mmr;
    MemoryRegion global_mmr;
    MemoryRegion remote_mmr;
    MemoryRegion flash;
    MemoryRegion flash_local;
    MemoryRegion flash_global;

    /* Properties: the address mode, the node's processors and the L1 link. */
    uint8_t address_mode;
    uint64_t rack_slot;
    /* The flash file, unset for a flash that starts erased. */
    BlockBackend *flash_blk;
    CPUState *slice_cpu[2];
    CharFrontend l1_chr;
    MemoryRegion *dma_mr;
    AddressSpace dma_as;
    SGINetCableState *ni_cable[2];
    uint64_t net_generation;
    /* The last NASID looked up over the cables; not migrated. */
    Object *reach;
    unsigned reach_nasid;
    uint64_t reach_generation;
    /* The other SHub 2s over up cables, kept as reach is. */
    GPtrArray *peers;
    uint64_t peers_generation;

    uint64_t node_word;
    NotifierList nasid_notifiers;

    /* A store is valid once written; reset clears it. */
    uint64_t store[SGI_SHUB2_STORE_SLOTS];
    bool store_valid[SGI_SHUB2_STORE_SLOTS];
    uint64_t election;
    uint64_t lock[2];
    uint64_t rtc_ctl;
    int64_t rtc_base_ns;
    uint64_t rtc_base_count;
    uint64_t mbist_ctl;
    uint8_t lbi_ctl;
    uint64_t event;
    SGIShub2Bte bte[SGI_SHUB2_BTES];

    /* L1 reply bytes, and the word the firmware is looking at. */
    uint8_t l1_rx[SGI_SHUB2_L1_RX_SIZE];
    uint32_t l1_rx_len;
    uint64_t l1_rx_word;
    bool l1_rx_full;
    /* Not migrated: only keeps the log to one line. */
    bool l1_tx_noted;
};

/*
 * The flash array: 16 MiB, erased at realize and kept over a reset. The board
 * puts the PROM image in it and maps its top as the reset window.
 */
MemoryRegion *sgi_shub2_flash(SGIShub2State *s);

/* The NASID in the node identification word now. */
unsigned sgi_shub2_nasid(SGIShub2State *s);

/* The RTC now: a slave's is its master's. */
uint64_t sgi_shub2_rtc_count(SGIShub2State *s);

/*
 * Raise @vector on this node's processor with id @pid, as an I/O node's
 * interrupt does. False when there is none or the vector is reserved.
 */
bool sgi_shub2_deliver_vector(SGIShub2State *s, unsigned pid, uint8_t vector);

/* @notifier runs with the SHub as data after a NASID write, reset or load. */
void sgi_shub2_add_nasid_notifier(SGIShub2State *s, Notifier *notifier);

#endif

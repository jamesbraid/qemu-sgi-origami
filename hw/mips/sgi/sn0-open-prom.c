/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Open-source ARCS/IP27 PROM for SGI SN0 machines
 * (Origin 200, Origin 2000, Onyx2).
 *
 * Allows booting 64-bit IRIX kernels directly via -kernel without requiring a
 * copyrighted SGI PROM image. Preserves the IP27CONFIG block populated by
 * sgi_ip27_initial_flash(), configures per-node Hub registers and IOC3 BAR0,
 * populates KLDIR, GDA, per-node klconfig, and a 64-bit ARCS System Parameter
 * Block (SPB), and handles PROM/ARCS hypercalls including multi-CPU
 * LAUNCHSLAVE.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "qemu/log.h"
#include "qemu/units.h"
#include "chardev/char-fe.h"
#include "hw/core/boards.h"
#include "hw/core/cpu.h"
#include "hw/core/loader.h"
#include "hw/mips/sgi/net-cable.h"
#include "hw/mips/sgi/sn-machine.h"
#include "hw/mips/sgi/sn0.h"
#include "hw/mips/sgi/xio-board.h"
#include "hw/misc/sgi-hub.h"
#include "hw/misc/sgi-router.h"
#include "hw/pci/pci_device.h"
#include "system/address-spaces.h"
#include "system/memory.h"
#include "system/runstate.h"
#include "system/system.h"
#include "elf.h"
#include "cpu.h"
#include "target/mips/internal.h"
#include "sn0-open-prom.h"

#define SN0_ARCS_MMIO_BASE      0x1fb00000ULL
#define SN0_ARCS_MMIO_SIZE      0x1000
#define SN0_SPACE_HUB           0x10000000000ULL
#define SN0_ARCS_DATA_PHYS      0x0000e000ULL
#define SN0_UNCAC_BASE          0x9600000000000000ULL
#define SN0_CAC_BASE            0xa800000000000000ULL
#define SN0_IO_BASE             0x9200000000000000ULL

#define KLDIR_OFFSET            0x2000ULL
#define KLDIR_MAGIC             0x434d5f53505f5357ULL
#define GDA_OFFSET              0x11000ULL
#define GDA_MAGIC               0x58464552U
#define KLCFGINFO_MAGIC         0xbeedbabeU
#define SPB_OFFSET              0x1000ULL

/* Hub register offsets (SGIHubState.regs, 8 MiB big-endian window) */
#define SN0_HUB_PI_CALIAS_SIZE  0x000028ULL
#define SN0_HUB_MD_CONFIG       0x200018ULL
#define SN0_HUB_IO_WIDGET_CTRL  0x400020ULL
#define SN0_HUB_IO_OUTBOUND     0x400110ULL
#define SN0_HUB_IO_INBOUND      0x400118ULL
#define SN0_HUB_IO_LINK_STATUS  0x400128ULL
#define SN0_HUB_NI_STATUS       0x600000ULL
#define SN0_HUB_NI_LOCAL_TABLE  0x638100ULL

#define SN0_RR_PROTECTION_CFG   0x00010ULL
#define SN0_RR_LOCAL_TABLE_BASE 0x70100ULL
#define SN0_RR_PROT_FORCE_LOCAL (0x3fULL | (1ULL << 12))

#define SN0_MD_CONFIG_RESET_HI  0x001e7fbc3f000000ULL
#define SN0_NI_STATUS_REGION    (1ULL << 17)
#define SN0_NI_STATUS_NODE_MASK (0x1ffULL << 8)
#define SN0_IO_LINK_ENABLED     (1ULL << 10)

static uint64_t sn0_kernel_entry;
static SN0NodeState **sn0_nodes;
static unsigned int sn0_num_nodes;
static SGIRouterState **sn0_routers;
static unsigned int sn0_router_count;
static SGIXioLink *sn0_node_links;
static SGIXioBoardState **sn0_io_boards;
static unsigned int sn0_io_board_count;
static bool sn0_is_sn00;
static bool sn0_has_kona;
static MemoryRegion sn0_arcs_mmio_mr;
static MemoryRegion sn0_arcs_hub_alias;
static CharFrontend sn0_open_chr;

static uint8_t *node_ram_ptr(unsigned int node_idx, uint64_t *out_size)
{
    if (!sn0_nodes || node_idx >= sn0_num_nodes) {
        return NULL;
    }
    SN0NodeState *node = sn0_nodes[node_idx];
    if (!node || !node->ram) {
        return NULL;
    }
    if (out_size) {
        uint64_t total_mb = 0;
        for (unsigned int b = 0; b < node->populated_banks; b++) {
            total_mb += node->bank_mb[b];
        }
        *out_size = total_mb * MiB;
    }
    return (uint8_t *)memory_region_get_ram_ptr(node->ram) + node->ram_start;
}

static inline void ram_w8(uint8_t *ram, uint64_t off, uint8_t v)
{
    ram[off] = v;
}

static inline void ram_w16(uint8_t *ram, uint64_t off, uint16_t v)
{
    stw_be_p(ram + off, v);
}

static inline void ram_w32(uint8_t *ram, uint64_t off, uint32_t v)
{
    stl_be_p(ram + off, v);
}

static inline void ram_w64(uint8_t *ram, uint64_t off, uint64_t v)
{
    stq_be_p(ram + off, v);
}

static void emit_u32(uint8_t *buf, uint32_t *off, uint32_t insn)
{
    stl_be_p(buf + *off, insn);
    *off += 4;
}

static void emit_dli64(uint8_t *buf, uint32_t *off, int reg, uint64_t val)
{
    emit_u32(buf, off,
             0x3c000000U | (reg << 16) | ((val >> 48) & 0xffff));
    emit_u32(buf, off,
             0x34000000U | (reg << 21) | (reg << 16) | ((val >> 32) & 0xffff));
    emit_u32(buf, off, 0x00000038U | (reg << 16) | (reg << 11) | (16 << 6));
    emit_u32(buf, off,
             0x34000000U | (reg << 21) | (reg << 16) | ((val >> 16) & 0xffff));
    emit_u32(buf, off, 0x00000038U | (reg << 16) | (reg << 11) | (16 << 6));
    emit_u32(buf, off,
             0x34000000U | (reg << 21) | (reg << 16) | (val & 0xffff));
}

static uint64_t sn0_arcs_getenv(const char *key)
{
    static const struct {
        const char *k;
        const char *v;
        uint32_t off;
    } env[] = {
        { "console",     "d",        0x000 },
        { "dbaud",       "9600",     0x020 },
        { "OSLoadPartition", "scsi(0)disk(1)rdisk(0)partition(1)", 0x080 },
        { "OSLoadFilename",  "/unix", 0x0c0 },
        { "root",        "dks0d1s1", 0x100 },
        { "AutoLoad",    "Yes",      0x140 },
        { "gfx",         "alive",    0x160 },
    };
    uint8_t *ram0 = node_ram_ptr(0, NULL);
    if (!ram0) {
        return 0;
    }
    for (size_t i = 0; i < ARRAY_SIZE(env); i++) {
        if (g_ascii_strcasecmp(key, env[i].k) == 0) {
            if (i == 6 && !sn0_has_kona) {
                return 0;
            }
            hwaddr dst = SN0_ARCS_DATA_PHYS + env[i].off;
            const char *val = (i == 0 && sn0_has_kona) ? "g" : env[i].v;
            memcpy(ram0 + dst, val, strlen(val) + 1);
            return SN0_CAC_BASE | dst;
        }
    }
    return 0;
}

static void arcs_mmio_write(void *opaque, hwaddr addr, uint64_t val,
                            unsigned size)
{
    CPUMIPSState *env = current_cpu ? &MIPS_CPU(current_cpu)->env : NULL;
    if (!env) {
        return;
    }
    uint8_t *ram0 = node_ram_ptr(0, NULL);
    uint32_t call_id = (uint32_t)(addr >> 2);
    uint64_t a0 = env->active_tc.gpr[4];
    uint64_t a1 = env->active_tc.gpr[5];
    uint64_t a2 = env->active_tc.gpr[6];
    uint64_t a3 = env->active_tc.gpr[7];
    uint64_t ret = 0;

    switch (call_id) {
    case 2: /* Halt */
    case 3: /* PowerDown */
    case 4: /* Restart */
    case 5: /* Reboot */
    case 6: /* EnterInteractiveMode */
        qemu_system_shutdown_request(SHUTDOWN_CAUSE_GUEST_SHUTDOWN);
        break;
    case 27: /* Write(fd, buf, count, &written) */
        if (a0 == 1 || a0 == 2) {
            uint8_t tmp[256];
            uint32_t cnt = (uint32_t)MIN(a2, sizeof(tmp));
            if (cnt > 0 &&
                cpu_memory_rw_debug(current_cpu, a1, tmp, cnt, false) == 0) {
                if (qemu_chr_fe_backend_connected(&sn0_open_chr)) {
                    qemu_chr_fe_write_all(&sn0_open_chr, tmp, cnt);
                } else {
                    fwrite(tmp, 1, cnt, stdout);
                    fflush(stdout);
                }
            }
            if (a3) {
                uint32_t be_cnt = cpu_to_be32(cnt);
                cpu_memory_rw_debug(current_cpu, a3, &be_cnt, 4, true);
            }
        }
        ret = 0;
        break;
    case 30: /* GetEnvironmentVariable(name) */
        if (a0) {
            char key[64] = { 0 };
            if (cpu_memory_rw_debug(current_cpu, a0, key, sizeof(key) - 1,
                                    false) == 0) {
                ret = sn0_arcs_getenv(key);
            }
        }
        break;
    case 60: /* IP27PROM_LAUNCHSLAVE(nasid, slice, call, parm, sp, gp) */
        if (ram0 && a0 < sn0_num_nodes && a1 < SN0_MAX_CPUS_PER_NODE) {
            SN0NodeState *node = sn0_nodes[a0];
            MIPSCPU *tcpu = (a1 < node->nr_cpus) ? node->cpu[a1] : NULL;
            CPUState *tcs = tcpu ? CPU(tcpu) : NULL;
            if (tcs && tcs->cpu_index > 0) {
                CPUMIPSState *tenv = &tcpu->env;
                hwaddr slot = 0x00002400ULL + (hwaddr)tcs->cpu_index * 0x40;
                ram_w64(ram0, slot + 0x00, a2);                  /* call */
                ram_w64(ram0, slot + 0x08, a3);                  /* parm */
                ram_w64(ram0, slot + 0x10, env->active_tc.gpr[8]); /* sp */
                ram_w64(ram0, slot + 0x18, env->active_tc.gpr[9]); /* gp */
                tenv->active_tc.PC = 0xffffffffbfc00400ULL;
                tenv->active_tc.gpr[16] = SN0_UNCAC_BASE | slot;
                sgi_hub_set_cpu_enable(&node->hub, (unsigned int)a1,
                                       true, false);
                tcs->halted = 0;
                qemu_cpu_kick(tcs);
            }
        }
        ret = 0;
        break;
    default:
        ret = 0;
        break;
    }
    env->active_tc.gpr[2] = (target_ulong)ret;
}

static uint64_t arcs_mmio_read(void *opaque, hwaddr addr, unsigned size)
{
    return 0;
}

static const MemoryRegionOps arcs_mmio_ops = {
    .read = arcs_mmio_read,
    .write = arcs_mmio_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 8,
};

/*
 * Overlay SN0 PROM entry vectors, secondary-CPU launch trampoline, and ARCS
 * hypercall trampolines onto a flash buffer already formatted by
 * sgi_ip27_initial_flash(), leaving IP27CONFIG at 0x60..0xaf and the promlog
 * sector untouched.
 */
void sgi_sn0_open_prom_install(uint8_t *flash, size_t size)
{
    g_assert(size >= 0x2000);

    /* IP27 PROM entry vectors at 0x0000..0x004f (below IP27CONFIG at 0x60) */
    for (int i = 0; i < 10; i++) {
        uint32_t off = i * 8;
        int call_num = (i == 7) ? 60 : 0; /* 0x38 = IP27PROM_LAUNCHSLAVE */
        uint32_t target = 0xbfc01000U + call_num * 16;
        emit_u32(flash, &off, 0x08000000U | ((target >> 2) & 0x03ffffffU));
        emit_u32(flash, &off, 0x00000000U);
    }

    /* Secondary CPU launch trampoline at 0x0400 */
    uint32_t off = 0x400;
    emit_u32(flash, &off, 0x3c083400U); /* lui t0, 0x3400 */
    emit_u32(flash, &off, 0x350800e0U); /* ori t0, t0, 0x00e0 (CU1|CU0|FR|KX) */
    emit_u32(flash, &off, 0x40886000U); /* mtc0 t0, $12 */
    emit_u32(flash, &off, 0x00000000U);
    emit_u32(flash, &off, 0x3c0801ffU);
    emit_u32(flash, &off, 0x3508e000U);
    emit_u32(flash, &off, 0x40882800U); /* mtc0 t0, $5 (PageMask=16MB) */
    emit_dli64(flash, &off, 8, 0xc000000000000000ULL);
    emit_u32(flash, &off, 0x40a85000U); /* dmtc0 t0, $10 (EntryHi) */
    emit_u32(flash, &off, 0x2408002fU);
    emit_u32(flash, &off, 0x40a81000U); /* dmtc0 t0, $2 (EntryLo0: PFN 0) */
    emit_u32(flash, &off, 0x40a81800U); /* dmtc0 t0, $3 (EntryLo1: PFN 0) */
    emit_u32(flash, &off, 0x40800000U); /* mtc0 zero, $0 */
    emit_u32(flash, &off, 0x24080001U);
    emit_u32(flash, &off, 0x40883000U); /* mtc0 t0, $6 (Wired=1) */
    emit_u32(flash, &off, 0x00000000U);
    emit_u32(flash, &off, 0x42000002U); /* tlbwi */
    emit_u32(flash, &off, 0x00000000U);
    emit_u32(flash, &off, 0xde190000U); /* ld t9, 0x00(s0) */
    emit_u32(flash, &off, 0xde040008U); /* ld a0, 0x08(s0) */
    emit_u32(flash, &off, 0xde1d0010U); /* ld sp, 0x10(s0) */
    emit_u32(flash, &off, 0xde1c0018U); /* ld gp, 0x18(s0) */
    emit_u32(flash, &off, 0x03200008U); /* jr t9 */
    emit_u32(flash, &off, 0x00000000U);

    /* 64 ARCS hypercall trampolines at 0x1000 */
    uint32_t toff = 0x1000;
    for (int i = 0; i < 64; i++) {
        emit_u32(flash, &toff, 0x3c18bfb0U);
        emit_u32(flash, &toff, 0xaf000000U | ((uint32_t)(i * 4) & 0xffff));
        emit_u32(flash, &toff, 0x03e00008U);
        emit_u32(flash, &toff, 0x00000000U);
    }
}

static uint64_t load_elf64_into_ram(uint8_t *ram0, uint64_t ram0_size,
                                    const char *filename)
{
    gsize len = 0;
    g_autofree char *data = NULL;
    if (!g_file_get_contents(filename, &data, &len, NULL) || len < 64) {
        error_report("sn0-open-prom: failed to read kernel %s", filename);
        exit(1);
    }
    const Elf64_Ehdr *eh = (const Elf64_Ehdr *)data;
    uint64_t entry = be64_to_cpu(eh->e_entry);
    uint64_t phoff = be64_to_cpu(eh->e_phoff);
    uint16_t phentsize = be16_to_cpu(eh->e_phentsize);
    uint16_t phnum = be16_to_cpu(eh->e_phnum);

    for (uint16_t i = 0; i < phnum; i++) {
        const Elf64_Phdr *ph =
            (const Elf64_Phdr *)(data + phoff + i * phentsize);
        if (be32_to_cpu(ph->p_type) != PT_LOAD) {
            continue;
        }
        uint64_t offset = be64_to_cpu(ph->p_offset);
        uint64_t vaddr = be64_to_cpu(ph->p_vaddr);
        uint64_t filesz = be64_to_cpu(ph->p_filesz);
        uint64_t memsz = be64_to_cpu(ph->p_memsz);
        uint64_t paddr = vaddr & 0x00ffffffULL;
        if (paddr + memsz > ram0_size) {
            error_report("sn0-open-prom: segment 0x%" PRIx64
                         " exceeds Node 0 RAM", paddr);
            exit(1);
        }
        if (filesz > 0 && offset + filesz <= len) {
            memcpy(ram0 + paddr, data + offset, filesz);
        }
        if (memsz > filesz) {
            memset(ram0 + paddr + filesz, 0, memsz - filesz);
        }
    }
    return entry;
}

static void write_kldir_ent(uint8_t *ram, int idx, uint64_t offset,
                            uint64_t pointer, uint64_t size,
                            uint64_t count, uint64_t stride)
{
    uint64_t e = KLDIR_OFFSET + (uint64_t)idx * 64;
    ram_w64(ram, e + 0x00, KLDIR_MAGIC);
    ram_w64(ram, e + 0x08, offset);
    ram_w64(ram, e + 0x10, pointer);
    ram_w64(ram, e + 0x18, size);
    ram_w64(ram, e + 0x20, count);
    ram_w64(ram, e + 0x28, stride);
}

static unsigned int sn0_md_bank_code(uint16_t mb)
{
    switch (mb) {
    case 64:
        return 4;
    case 128:
        return 5;
    case 256:
        return 6;
    case 512:
        return 7;
    default:
        return 0;
    }
}

static unsigned int sn0_node_hub_widget(unsigned int nasid)
{
    if (sn0_node_links && sn0_node_links[nasid].end[1].port) {
        return sn0_node_links[nasid].end[1].index;
    }
    return 1;
}

static void configure_node_hub(unsigned int nasid, SN0NodeState *node)
{
    MemoryRegion *regs = &node->hub.regs;
    uint64_t ni_status = 0;
    uint64_t link_status = 0;
    uint64_t md_cfg = SN0_MD_CONFIG_RESET_HI;
    unsigned int hub_widget = sn0_node_hub_widget(nasid);

    /* Assign this Hub's NASID (updates fabric claim views via store hook) */
    memory_region_dispatch_read(regs, SN0_HUB_NI_STATUS, &ni_status, MO_BEUQ,
                                MEMTXATTRS_UNSPECIFIED);
    ni_status = (ni_status & ~SN0_NI_STATUS_NODE_MASK) |
                SN0_NI_STATUS_REGION | ((uint64_t)nasid << 8);
    memory_region_dispatch_write(regs, SN0_HUB_NI_STATUS, ni_status, MO_BEUQ,
                                 MEMTXATTRS_UNSPECIFIED);

    /* Shrink CALIAS to 4 KiB so cross-node cached accesses reach Node 0 */
    memory_region_dispatch_write(regs, SN0_HUB_PI_CALIAS_SIZE, 1ULL, MO_BEUQ,
                                 MEMTXATTRS_UNSPECIFIED);

    /* Program MD_MEMORY_CONFIG bank size triplets from installed DIMM banks */
    for (unsigned int b = 0; b < SN0_MAX_MEMORY_BANKS; b++) {
        uint64_t code = sn0_md_bank_code(node->bank_mb[b]);
        md_cfg |= code << (b * 3);
    }
    memory_region_dispatch_write(regs, SN0_HUB_MD_CONFIG, md_cfg, MO_BEUQ,
                                 MEMTXATTRS_UNSPECIFIED);

    /* Program Hub's own XIO widget number, link enable, and widget access */
    memory_region_dispatch_write(regs, SN0_HUB_IO_WIDGET_CTRL,
                                 (uint64_t)(hub_widget & 0xfU) | (2ULL << 13),
                                 MO_BEUQ, MEMTXATTRS_UNSPECIFIED);
    memory_region_dispatch_read(regs, SN0_HUB_IO_LINK_STATUS, &link_status,
                                MO_BEUQ, MEMTXATTRS_UNSPECIFIED);
    memory_region_dispatch_write(regs, SN0_HUB_IO_LINK_STATUS,
                                 link_status | SN0_IO_LINK_ENABLED, MO_BEUQ,
                                 MEMTXATTRS_UNSPECIFIED);
    memory_region_dispatch_write(regs, SN0_HUB_IO_OUTBOUND, 0xff01ULL, MO_BEUQ,
                                 MEMTXATTRS_UNSPECIFIED);
    memory_region_dispatch_write(regs, SN0_HUB_IO_INBOUND, 0xff01ULL, MO_BEUQ,
                                 MEMTXATTRS_UNSPECIFIED);

    /* Initialize Hub PCF8584 I2C controller so ELSC arbitration grants work */
    hwaddr i2c_base = sn0_model_node_address(
        &sn0_hub_address_map, &sn0_hub_address_map.io, nasid,
        sn0_hub_address_map.hub_registers_local.offset + 0x220000ULL);
    address_space_stq_be(&address_space_memory, i2c_base + 0x08, 0x80,
                         MEMTXATTRS_UNSPECIFIED, NULL);
    address_space_stq_be(&address_space_memory, i2c_base + 0x00, 0x09 + nasid,
                         MEMTXATTRS_UNSPECIFIED, NULL);
    address_space_stq_be(&address_space_memory, i2c_base + 0x08, 0xa0,
                         MEMTXATTRS_UNSPECIFIED, NULL);
    address_space_stq_be(&address_space_memory, i2c_base + 0x00, 0x1c,
                         MEMTXATTRS_UNSPECIFIED, NULL);
    address_space_stq_be(&address_space_memory, i2c_base + 0x08, 0xc0,
                         MEMTXATTRS_UNSPECIFIED, NULL);
}

static int find_router_index(Object *obj)
{
    if (!obj || !object_dynamic_cast(obj, TYPE_SGI_ROUTER)) {
        return -1;
    }
    SGIRouterState *r = SGI_ROUTER(obj);
    for (unsigned int i = 0; i < sn0_router_count; i++) {
        if (sn0_routers[i] == r) {
            return (int)i;
        }
    }
    return -1;
}

static int find_hub_nasid(Object *obj)
{
    if (!obj || !object_dynamic_cast(obj, TYPE_SGI_HUB)) {
        return -1;
    }
    SGIHubState *h = SGI_HUB(obj);
    for (unsigned int i = 0; i < sn0_num_nodes; i++) {
        if (&sn0_nodes[i]->hub == h) {
            return (int)i;
        }
    }
    return -1;
}

static void router_write_reg(SGIRouterState *router, hwaddr addr, uint64_t data)
{
    SGINetPacket pkt = {
        .op = SGI_NET_PACKET_WRITE,
        .addr = addr,
        .data = data,
    };
    sgi_router_access(router, 1, &pkt);
}

/*
 * Program local CrayLink routing tables across all SN0 Routers and Hubs so
 * every Hub's claim_view reaches every remote node's memory and registers.
 */
static void configure_sn0_fabric_routes(void)
{
    if (!sn0_routers || sn0_router_count == 0 || sn0_num_nodes <= 1) {
        return;
    }

    for (unsigned int r = 0; r < sn0_router_count; r++) {
        router_write_reg(sn0_routers[r], SN0_RR_PROTECTION_CFG,
                         SN0_RR_PROT_FORCE_LOCAL);
    }

    g_autofree bool *visited = g_new0(bool, sn0_router_count);
    g_autofree unsigned int *best_exit = g_new0(unsigned int, sn0_router_count);
    g_autofree unsigned int *queue = g_new0(unsigned int, sn0_router_count);

    for (unsigned int dest = 0; dest < sn0_num_nodes && dest < 16; dest++) {
        SGIHubState *dest_hub = &sn0_nodes[dest]->hub;
        Object *peer = NULL;
        unsigned int peer_port = 0;
        unsigned int head = 0, tail = 0;

        memset(visited, 0, sizeof(bool) * sn0_router_count);
        memset(best_exit, 0, sizeof(unsigned int) * sn0_router_count);

        if (dest_hub->net_cable &&
            sgi_net_cable_neighbor(dest_hub->net_cable, OBJECT(dest_hub), 0,
                                   &peer, &peer_port)) {
            int r0 = find_router_index(peer);
            if (r0 >= 0) {
                visited[r0] = true;
                best_exit[r0] = peer_port;
                queue[tail++] = (unsigned int)r0;
            }
        }

        while (head < tail) {
            unsigned int cur = queue[head++];
            for (unsigned int p = 1; p <= SGI_ROUTER_PORTS; p++) {
                if (!sgi_router_port_neighbor(sn0_routers[cur], p,
                                              &peer, &peer_port)) {
                    continue;
                }
                int rn = find_router_index(peer);
                if (rn >= 0 && !visited[rn]) {
                    visited[rn] = true;
                    best_exit[rn] = peer_port;
                    queue[tail++] = (unsigned int)rn;
                }
            }
        }

        for (unsigned int r = 0; r < sn0_router_count; r++) {
            uint64_t tbl = 0;
            for (unsigned int exit_p = 1; exit_p <= SGI_ROUTER_PORTS;
                 exit_p++) {
                if (!sgi_router_port_neighbor(sn0_routers[r], exit_p,
                                              &peer, &peer_port)) {
                    continue;
                }
                int r_next = find_router_index(peer);
                if (r_next >= 0 && visited[r_next]) {
                    unsigned int turn =
                        (best_exit[r_next] + SGI_ROUTER_PORTS - peer_port) %
                        SGI_ROUTER_PORTS;
                    tbl |= (uint64_t)turn << (4 * (exit_p - 1));
                }
            }
            router_write_reg(sn0_routers[r],
                             SN0_RR_LOCAL_TABLE_BASE + (hwaddr)dest * 8, tbl);
        }

        for (unsigned int src = 0; src < sn0_num_nodes; src++) {
            if (src == dest) {
                continue;
            }
            SGIHubState *src_hub = &sn0_nodes[src]->hub;
            if (!src_hub->net_cable ||
                !sgi_net_cable_neighbor(src_hub->net_cable, OBJECT(src_hub), 0,
                                        &peer, &peer_port)) {
                continue;
            }
            int r_first = find_router_index(peer);
            if (r_first >= 0 && visited[r_first]) {
                unsigned int turn =
                    (best_exit[r_first] + SGI_ROUTER_PORTS - peer_port) %
                    SGI_ROUTER_PORTS;
                memory_region_dispatch_write(
                    &sn0_nodes[src]->hub.regs,
                    SN0_HUB_NI_LOCAL_TABLE + (hwaddr)dest * 8,
                    turn, MO_BEUQ, MEMTXATTRS_UNSPECIFIED);
            }
        }
    }
}

static void populate_node_klconfig(unsigned int nasid,
                                   SN0NodeState *node,
                                   uint8_t *ram, uint64_t ram_size,
                                   unsigned int baseio_widget,
                                   unsigned int ioc3_slot,
                                   bool has_kona,
                                   unsigned int kona_widget)
{
    uint64_t hdr = 0x4000;
    uint32_t brd_off = 0x4200;
    uint32_t mid_brd_off = 0x5000;
    uint32_t comp_off = 0x6800;
    int num_compts = 0;
    bool has_xbow = sn0_node_links && sn0_node_links[nasid].end[1].port != NULL;

    uint64_t nbase = (uint64_t)nasid << 32;
    uint64_t uncac = SN0_UNCAC_BASE | nbase;
    uint64_t freemem_off = (nasid == 0) ? 0x01000000ULL : 0x00100000ULL;
    uint64_t bank0_size = (uint64_t)node->bank_mb[0] * MiB;
    if (freemem_off > bank0_size) {
        freemem_off = 0x00100000ULL;
    }

    /* KLDIR entries (SN0 standard indices 0..7) */
    write_kldir_ent(ram, 0, 0x2400, uncac | 0x2400, 0x400, 2, 0x100);
    write_kldir_ent(ram, 1, 0x4000, uncac | 0x4000, 0xc000, 1, 0);
    write_kldir_ent(ram, 2, 0x3000, uncac | 0x3000, 0x1000, 2, 0x40);
    write_kldir_ent(ram, 3, GDA_OFFSET, SN0_UNCAC_BASE | GDA_OFFSET,
                    0x400, 1, 0);
    write_kldir_ent(ram, 4, freemem_off, uncac | freemem_off,
                    ram_size - freemem_off, 1, 0);
    write_kldir_ent(ram, 5, 0x25000, uncac | 0x25000, 0x10000, 2, 0x8000);
    write_kldir_ent(ram, 6, 0x12000, uncac | 0x12000, 0x4000, 1, 0);
    write_kldir_ent(ram, 7, 0x16000, uncac | 0x16000, 0x2000, 1, 0);

    /* kl_config_hdr_t */
    ram_w64(ram, hdr + 0x00, KLCFGINFO_MAGIC);
    ram_w32(ram, hdr + 0x08, 0x00020000);
    ram_w32(ram, hdr + 0x10, 0x18);
    ram_w32(ram, hdr + 0x14, brd_off);

    /* lboard_t (KLTYPE_IP27 = 0x11) */
    ram_w32(ram, brd_off + 0x00, mid_brd_off);
    ram_w8(ram,  brd_off + 0x04, 1);    /* LOCAL_BOARD */
    ram_w8(ram,  brd_off + 0x05, 0x11); /* KLTYPE_IP27 */
    ram_w8(ram,  brd_off + 0x06, 2);
    ram_w8(ram,  brd_off + 0x07, 1);
    ram_w8(ram,  brd_off + 0x08, 1);
    ram_w8(ram,  brd_off + 0x09, 1);    /* ENABLE_BOARD */
    ram_w8(ram,  brd_off + 0x0a, (uint8_t)(1 + nasid));
    ram_w16(ram, brd_off + 0x0e, 1);    /* module 1 */
    ram_w16(ram, brd_off + 0x20, (uint16_t)nasid);

    uint16_t cpu_mhz = 180;
    if (node->processor && node->processor->clock_hz) {
        cpu_mhz = (uint16_t)(node->processor->clock_hz / 1000000ULL);
    }
    for (unsigned int slice = 0; slice < node->nr_cpus; slice++) {
        MIPSCPU *cpu = node->cpu[slice];
        uint16_t prid = cpu ? (uint16_t)cpu->env.CP0_PRid : 0x0926;

        ram_w8(ram,  comp_off + 0x00, 1); /* KLSTRUCT_CPU */
        ram_w8(ram,  comp_off + 0x01, 2);
        ram_w8(ram,  comp_off + 0x02, 1);
        ram_w8(ram,  comp_off + 0x18, (uint8_t)slice);
        ram_w32(ram, comp_off + 0x1c, (uint32_t)CPU(cpu)->cpu_index);
        ram_w16(ram, comp_off + 0x22, (uint16_t)nasid);
        ram_w16(ram, comp_off + 0x38, prid);
        ram_w16(ram, comp_off + 0x3a, 0x0900);
        ram_w16(ram, comp_off + 0x3c, cpu_mhz);
        ram_w16(ram, comp_off + 0x3e, 4);
        ram_w16(ram, comp_off + 0x40, cpu_mhz);
        ram_w32(ram, brd_off + 0x24 + num_compts * 4, comp_off);
        num_compts++;
        comp_off += 0x80;
    }

    /* klhub_t */
    {
        uint32_t nic_off = comp_off + 0x80;
        const char *nic_str = sn0_is_sn00
            ? "Part:030-0880-001;Name:IP29;Serial:QEMU01;Revision:A;"
            : "Part:030-0853-001;Name:IP27;Serial:QEMU01;Revision:A;";
        uint16_t port_nasid = 0xffff;
        uint8_t port_flag = 0;
        uint32_t port_offset = 0;

        if (node->hub.net_cable) {
            Object *peer = NULL;
            unsigned int peer_port = 0;
            if (sgi_net_cable_neighbor(node->hub.net_cable, OBJECT(&node->hub),
                                       0, &peer, &peer_port)) {
                int r_idx = find_router_index(peer);
                int h_idx = find_hub_nasid(peer);
                if (r_idx >= 0) {
                    port_nasid = 0;
                    port_flag = 1;
                    port_offset = 0x5800U + (uint32_t)r_idx * 0x100U;
                } else if (h_idx >= 0) {
                    port_nasid = (uint16_t)h_idx;
                    port_flag = 1;
                    port_offset = brd_off;
                }
            }
        }

        ram_w8(ram,  comp_off + 0x00, 2); /* KLSTRUCT_HUB */
        ram_w8(ram,  comp_off + 0x01, 2);
        ram_w8(ram,  comp_off + 0x02, 1);
        ram_w8(ram,  comp_off + 0x03, 5); /* HUB_REV_2_4 */
        ram_w16(ram, comp_off + 0x22, (uint16_t)nasid);
        ram_w16(ram, comp_off + 0x3c, port_nasid);
        ram_w8(ram,  comp_off + 0x3e, port_flag);
        ram_w32(ram, comp_off + 0x40, port_offset);
        ram_w32(ram, comp_off + 0x50, nic_off);
        ram_w64(ram, comp_off + 0x58, SN0_HUB_CLOCK_HZ);
        memcpy(ram + nic_off, nic_str, strlen(nic_str) + 1);
        ram_w32(ram, brd_off + 0x24 + num_compts * 4, comp_off);
        num_compts++;
        comp_off += 0x100;
    }

    /* klmembnk_t */
    {
        uint16_t total_mb = (uint16_t)(ram_size / MiB);
        ram_w8(ram,  comp_off + 0x00, 3); /* KLSTRUCT_MEMBNK */
        ram_w8(ram,  comp_off + 0x01, 2);
        ram_w8(ram,  comp_off + 0x02, 1);
        ram_w16(ram, comp_off + 0x22, (uint16_t)nasid);
        ram_w16(ram, comp_off + 0x38, total_mb);
        for (unsigned int b = 0; b < SN0_MAX_MEMORY_BANKS; b++) {
            ram_w16(ram, comp_off + 0x3c + b * 2, node->bank_mb[b]);
        }
        ram_w32(ram, brd_off + 0x24 + num_compts * 4, comp_off);
        num_compts++;
        comp_off += 0x80;
    }
    ram_w8(ram, brd_off + 0x17, (uint8_t)num_compts);

    /* KLTYPE_MIDPLANE8 (0x41) */
    {
        uint32_t io_brd_off = (nasid == 0) ? 0x5400 : 0;
        uint32_t snum_off = comp_off;
        int mid_compts = 1;

        ram_w32(ram, mid_brd_off + 0x00, io_brd_off);
        ram_w8(ram,  mid_brd_off + 0x04, 1);
        ram_w8(ram,  mid_brd_off + 0x05, 0x41); /* KLTYPE_MIDPLANE8 */
        ram_w8(ram,  mid_brd_off + 0x06, 2);
        ram_w8(ram,  mid_brd_off + 0x07, 1);
        ram_w8(ram,  mid_brd_off + 0x09, 1);
        ram_w8(ram,  mid_brd_off + 0x0a, 0x30);
        ram_w16(ram, mid_brd_off + 0x0e, 1);
        ram_w16(ram, mid_brd_off + 0x20, (uint16_t)nasid);
        ram_w32(ram, mid_brd_off + 0x24, snum_off);
        ram_w8(ram,  snum_off + 0x00, 26); /* KLSTRUCT_MOD_SERIAL_NUM */
        ram_w8(ram,  snum_off + 0x01, 1);
        ram_w8(ram,  snum_off + 0x02, 1);
        ram_w16(ram, snum_off + 0x22, (uint16_t)nasid);
        memcpy(ram + snum_off + 0x38, "ORIGAMI0", 9);
        comp_off += 0x80;

        if (nasid == 0 && has_xbow) {
            uint32_t xbow_off = comp_off;
            unsigned int hub_widget = sn0_node_hub_widget(0);
            unsigned int hub_idx = (hub_widget >= 8) ? (hub_widget - 8) : 0;
            unsigned int bio_idx =
                (baseio_widget >= 8) ? (baseio_widget - 8) : 0;

            ram_w32(ram, mid_brd_off + 0x28, xbow_off);
            mid_compts = 2;
            ram_w8(ram,  xbow_off + 0x00, 4); /* KLSTRUCT_XBOW */
            ram_w8(ram,  xbow_off + 0x01, 2);
            ram_w8(ram,  xbow_off + 0x02, 1); /* KLINFO_ENABLE */
            ram_w16(ram, xbow_off + 0x22, 0);
            for (int p = 0; p < 16; p++) {
                ram_w16(ram, xbow_off + 0x38 + p * 8, 0xffff);
            }
            /* Hub port(s) on this Crossbow */
            ram_w16(ram, xbow_off + 0x38 + hub_idx * 8 + 0, 0);
            ram_w8(ram,  xbow_off + 0x38 + hub_idx * 8 + 2, 0x06); /* HUB */
            ram_w32(ram, xbow_off + 0x38 + hub_idx * 8 + 4, brd_off);
            /* BaseIO port: ENABLE (0x4) | IO (0x1) */
            ram_w16(ram, xbow_off + 0x38 + bio_idx * 8 + 0, 0);
            ram_w8(ram,  xbow_off + 0x38 + bio_idx * 8 + 2, 0x05);
            ram_w32(ram, xbow_off + 0x38 + bio_idx * 8 + 4, io_brd_off);
            ram_w32(ram, xbow_off + 0x38 + 16 * 8, hub_widget);
            comp_off += 0x100;
        }
        ram_w8(ram, mid_brd_off + 0x17, (uint8_t)mid_compts);

        if (nasid == 0) {
            uint32_t first_rou_off =
                (sn0_routers && sn0_router_count > 0) ? 0x5800U : 0;
            uint32_t gfx_brd_off = has_kona ? 0x5600U : first_rou_off;
            uint32_t bri_off = comp_off;
            uint32_t ioc3_off = comp_off + 0x80;
            uint32_t scsi0_off = comp_off + 0x100;
            uint32_t scsi1_off = comp_off + 0x180;
            uint32_t next_comp_off = comp_off + 0x200;
            uint64_t bri_base =
                SN0_IO_BASE | ((uint64_t)baseio_widget << 24);

            /* KLTYPE_BASEIO (0x21) */
            ram_w32(ram, io_brd_off + 0x00, gfx_brd_off);
            ram_w8(ram,  io_brd_off + 0x04, 1);
            ram_w8(ram,  io_brd_off + 0x05, 0x21); /* KLTYPE_BASEIO */
            ram_w8(ram,  io_brd_off + 0x06, 2);
            ram_w8(ram,  io_brd_off + 0x07, 1);
            ram_w8(ram,  io_brd_off + 0x09, 1);
            ram_w8(ram,  io_brd_off + 0x0a, (uint8_t)(0x20 | baseio_widget));
            ram_w16(ram, io_brd_off + 0x0e, 1);
            ram_w8(ram,  io_brd_off + 0x17, 4);
            ram_w16(ram, io_brd_off + 0x20, 0);
            ram_w32(ram, io_brd_off + 0x24, bri_off);
            ram_w32(ram, io_brd_off + 0x28, ioc3_off);
            ram_w32(ram, io_brd_off + 0x2c, scsi0_off);
            ram_w32(ram, io_brd_off + 0x30, scsi1_off);

            /* KLSTRUCT_BRI (5) */
            ram_w8(ram,  bri_off + 0x00, 5);
            ram_w8(ram,  bri_off + 0x01, 2);
            ram_w8(ram,  bri_off + 0x02, 1);
            ram_w8(ram,  bri_off + 0x20, (uint8_t)baseio_widget);
            ram_w16(ram, bri_off + 0x22, 0);

            /* KLSTRUCT_IOC3 (6) */
            ram_w8(ram,  ioc3_off + 0x00, 6);
            ram_w8(ram,  ioc3_off + 0x01, 2);
            ram_w8(ram,  ioc3_off + 0x02, 1);
            ram_w8(ram,  ioc3_off + 0x18, (uint8_t)ioc3_slot);
            ram_w8(ram,  ioc3_off + 0x20, (uint8_t)baseio_widget);
            ram_w16(ram, ioc3_off + 0x22, 0);
            ram_w64(ram, ioc3_off + 0x38, bri_base);

            /* KLSTRUCT_SCSI (11) at PCI slot 0 and slot 1 */
            ram_w8(ram,  scsi0_off + 0x00, 11);
            ram_w8(ram,  scsi0_off + 0x01, 2);
            ram_w8(ram,  scsi0_off + 0x02, 1);
            ram_w8(ram,  scsi0_off + 0x18, 0);
            ram_w8(ram,  scsi0_off + 0x20, (uint8_t)baseio_widget);
            ram_w16(ram, scsi0_off + 0x22, 0);

            ram_w8(ram,  scsi1_off + 0x00, 11);
            ram_w8(ram,  scsi1_off + 0x01, 2);
            ram_w8(ram,  scsi1_off + 0x02, 1);
            ram_w8(ram,  scsi1_off + 0x18, 1);
            ram_w8(ram,  scsi1_off + 0x20, (uint8_t)baseio_widget);
            ram_w16(ram, scsi1_off + 0x22, 0);

            if (has_kona) {
                /* KLTYPE_GFX_KONA (0x51) + KLSTRUCT_GFX (0x0a) */
                uint32_t gfx_comp_off = next_comp_off;
                next_comp_off += 0x80;
                ram_w32(ram, gfx_brd_off + 0x00, first_rou_off);
                ram_w8(ram,  gfx_brd_off + 0x04, 1);
                ram_w8(ram,  gfx_brd_off + 0x05, 0x51); /* KLTYPE_GFX_KONA */
                ram_w8(ram,  gfx_brd_off + 0x06, 2);
                ram_w8(ram,  gfx_brd_off + 0x07, 1);
                ram_w8(ram,  gfx_brd_off + 0x09, 1);
                ram_w8(ram,  gfx_brd_off + 0x0a,
                       (uint8_t)(0x20 | (kona_widget & 0xf)));
                ram_w16(ram, gfx_brd_off + 0x0e, 1);
                ram_w8(ram,  gfx_brd_off + 0x17, 1);
                ram_w16(ram, gfx_brd_off + 0x20, 0);
                ram_w32(ram, gfx_brd_off + 0x24, gfx_comp_off);

                ram_w8(ram,  gfx_comp_off + 0x00, 0x0a); /* KLSTRUCT_GFX */
                ram_w8(ram,  gfx_comp_off + 0x01, 2);
                ram_w8(ram,  gfx_comp_off + 0x02, 1);    /* KLINFO_ENABLE */
                ram_w8(ram,  gfx_comp_off + 0x20, (uint8_t)kona_widget);
                ram_w16(ram, gfx_comp_off + 0x22, 0);
                ram_w32(ram, gfx_comp_off + 0x40, 0x0c0de000U); /* cookie */
            }

            /* KLTYPE_ROUTER (0x31) + KLSTRUCT_ROU (9) for CrayLink graph */
            for (unsigned int r = 0; sn0_routers && r < sn0_router_count &&
                 r < 16; r++) {
                uint32_t r_brd = 0x5800U + r * 0x100U;
                uint32_t r_next = (r + 1 < sn0_router_count && r + 1 < 16)
                                  ? (r_brd + 0x100U) : 0;
                uint32_t r_comp = next_comp_off;
                next_comp_off += 0x100;

                ram_w32(ram, r_brd + 0x00, r_next);
                ram_w8(ram,  r_brd + 0x04, 1);
                ram_w8(ram,  r_brd + 0x05, 0x31); /* KLTYPE_ROUTER */
                ram_w8(ram,  r_brd + 0x06, 2);
                ram_w8(ram,  r_brd + 0x07, 1);
                ram_w8(ram,  r_brd + 0x09, 1);
                ram_w8(ram,  r_brd + 0x0a, (uint8_t)(0x10 | (r + 1)));
                ram_w16(ram, r_brd + 0x0e, 1);
                ram_w8(ram,  r_brd + 0x17, 1);
                ram_w16(ram, r_brd + 0x20, 0);
                ram_w32(ram, r_brd + 0x24, r_comp);

                ram_w8(ram,  r_comp + 0x00, 9); /* KLSTRUCT_ROU */
                ram_w8(ram,  r_comp + 0x01, 2);
                ram_w8(ram,  r_comp + 0x02, 1); /* KLINFO_ENABLE */
                ram_w8(ram,  r_comp + 0x03, 2); /* router rev */
                ram_w16(ram, r_comp + 0x22, 0);
                for (unsigned int p = 0; p <= SGI_ROUTER_PORTS; p++) {
                    ram_w16(ram, r_comp + 0x48 + p * 8, 0xffff);
                }
                for (unsigned int p = 1; p <= SGI_ROUTER_PORTS; p++) {
                    Object *peer = NULL;
                    unsigned int peer_port = 0;
                    if (!sgi_router_port_neighbor(sn0_routers[r], p,
                                                  &peer, &peer_port)) {
                        continue;
                    }
                    int h_idx = find_hub_nasid(peer);
                    int r_idx = find_router_index(peer);
                    if (h_idx >= 0) {
                        ram_w16(ram, r_comp + 0x48 + p * 8 + 0,
                                (uint16_t)h_idx);
                        ram_w8(ram,  r_comp + 0x48 + p * 8 + 2, 1);
                        ram_w32(ram, r_comp + 0x48 + p * 8 + 4, brd_off);
                    } else if (r_idx >= 0 && r_idx < 16) {
                        ram_w16(ram, r_comp + 0x48 + p * 8 + 0, 0);
                        ram_w8(ram,  r_comp + 0x48 + p * 8 + 2, 1);
                        ram_w32(ram, r_comp + 0x48 + p * 8 + 4,
                                0x5800U + (uint32_t)r_idx * 0x100U);
                    }
                }
            }
        }
    }
}

void sgi_sn0_open_prom_init(MachineState *machine,
                            SN0NodeState **nodes,
                            unsigned int num_nodes,
                            SGIRouterState **routers,
                            unsigned int router_count,
                            SGIXioLink *node_links,
                            SGIXioBoardState **io_boards,
                            unsigned int io_board_count,
                            bool is_sn00)
{
    MemoryRegion *as = get_system_memory();

    sn0_nodes = nodes;
    sn0_num_nodes = num_nodes;
    sn0_routers = routers;
    sn0_router_count = router_count;
    sn0_node_links = node_links;
    sn0_io_boards = io_boards;
    sn0_io_board_count = io_board_count;
    sn0_is_sn00 = is_sn00;

    memory_region_init_io(&sn0_arcs_mmio_mr, OBJECT(machine), &arcs_mmio_ops,
                          machine, "sn0-open-arcs", SN0_ARCS_MMIO_SIZE);
    memory_region_add_subregion_overlap(as, SN0_ARCS_MMIO_BASE,
                                        &sn0_arcs_mmio_mr, 10);
    memory_region_init_alias(&sn0_arcs_hub_alias, OBJECT(machine),
                             "sn0-open-arcs-hub", &sn0_arcs_mmio_mr, 0,
                             SN0_ARCS_MMIO_SIZE);
    memory_region_add_subregion_overlap(as, SN0_SPACE_HUB + SN0_ARCS_MMIO_BASE,
                                        &sn0_arcs_hub_alias, 10);

    if (serial_hd(0) && !serial_hd(0)->fe) {
        qemu_chr_fe_init(&sn0_open_chr, serial_hd(0), NULL);
    }

    uint64_t ram0_size = 0;
    uint8_t *ram0 = node_ram_ptr(0, &ram0_size);
    if (!ram0) {
        error_report("sn0-open-prom: Node 0 RAM not initialized");
        exit(1);
    }
    sn0_kernel_entry = load_elf64_into_ram(ram0, ram0_size,
                                           machine->kernel_filename);
}

typedef struct SN0IOC3Search {
    PCIDevice *best;
    unsigned int best_slot;
} SN0IOC3Search;

static int find_console_ioc3_cb(Object *obj, void *opaque)
{
    SN0IOC3Search *s = opaque;
    if (object_dynamic_cast(obj, "sgi-ioc3")) {
        PCIDevice *dev = PCI_DEVICE(obj);
        unsigned int slot = PCI_SLOT(dev->devfn);
        if (!s->best || slot < s->best_slot) {
            s->best = dev;
            s->best_slot = slot;
        }
    }
    return 0;
}

static unsigned int configure_console_ioc3(MachineState *machine,
                                           uint64_t *out_devio_off)
{
    SN0IOC3Search search = { .best = NULL, .best_slot = UINT_MAX };
    object_child_foreach_recursive(OBJECT(machine), find_console_ioc3_cb,
                                   &search);
    if (!search.best) {
        if (out_devio_off) {
            *out_devio_off = 0x00600000ULL;
        }
        return 2;
    }
    unsigned int slot = search.best_slot;
    /* Match sgi-bridge DEVICE_WINDOW_RESET(slot): 0..1 are 2MiB, 2..7 1MiB */
    uint32_t pci_bar = (slot < 2) ? (slot * 2 * MiB) : ((slot + 2) * MiB);
    uint64_t devio_off =
        (slot < 2) ? (0x200000ULL + (uint64_t)slot * 0x200000ULL)
                   : (0x400000ULL + (uint64_t)slot * 0x100000ULL);
    pci_default_write_config(search.best, PCI_BASE_ADDRESS_0, pci_bar, 4);
    pci_default_write_config(search.best, PCI_COMMAND,
                             PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER, 2);
    if (out_devio_off) {
        *out_devio_off = devio_off;
    }
    return slot;
}

static void discover_xio_boards(unsigned int *baseio_widget,
                                bool *has_kona,
                                unsigned int *kona_widget)
{
    /* Origin 200 direct Bridge resets BRIDGE_CONTROL widget ID to 0xf */
    *baseio_widget = 0x0f;
    *has_kona = false;
    *kona_widget = 0;

    if (!sn0_io_boards) {
        return;
    }
    for (unsigned int i = 0; i < sn0_io_board_count; i++) {
        SGIXioBoardState *brd = sn0_io_boards[i];
        if (!brd) {
            continue;
        }
        if (object_dynamic_cast(OBJECT(brd), "sgi-xio-baseio")) {
            *baseio_widget = brd->slot;
        } else if (object_dynamic_cast(OBJECT(brd), "sgi-kona")) {
            *has_kona = true;
            *kona_widget = brd->slot;
        }
    }
}

void sgi_sn0_open_prom_reset(MachineState *machine)
{
    unsigned int num_nodes = sn0_num_nodes;
    uint64_t ram0_size = 0;
    uint8_t *ram0 = node_ram_ptr(0, &ram0_size);
    unsigned int baseio_widget = 0x0f;
    unsigned int kona_widget = 0;
    bool has_kona = false;

    if (!ram0) {
        return;
    }

    discover_xio_boards(&baseio_widget, &has_kona, &kona_widget);
    sn0_has_kona = has_kona;

    uint64_t ioc3_devio_off = 0x00600000ULL;
    unsigned int ioc3_slot = configure_console_ioc3(machine, &ioc3_devio_off);
    uint64_t bri_base = SN0_IO_BASE | ((uint64_t)baseio_widget << 24);
    uint64_t ioc3_base = bri_base | ioc3_devio_off;

    /* Program Hub registers and populate per-node KLDIR + klconfig */
    for (unsigned int n = 0; n < num_nodes; n++) {
        SN0NodeState *node = sn0_nodes[n];
        uint64_t rsz = 0;
        uint8_t *ram = node_ram_ptr(n, &rsz);

        configure_node_hub(n, node);
        if (ram) {
            populate_node_klconfig(n, node, ram, rsz, baseio_widget,
                                   ioc3_slot, has_kona, kona_widget);
            /* console_t at kl_config_hdr + 0x18 */
            ram_w64(ram, 0x4000 + 0x18 + 0x00, ioc3_base + 0x20178ULL);
            ram_w64(ram, 0x4000 + 0x18 + 0x08,
                    bri_base | 0x00020000ULL | ((uint64_t)ioc3_slot << 12));
            ram_w64(ram, 0x4000 + 0x18 + 0x10, ioc3_base);
            ram_w32(ram, 0x4000 + 0x18 + 0x18, 9600);
            ram_w32(ram, 0x4000 + 0x18 + 0x1c, 1);
            ram_w16(ram, 0x4000 + 0x18 + 0x24, 0);
            ram_w8(ram,  0x4000 + 0x18 + 0x26, (uint8_t)baseio_widget);
        }
    }
    configure_sn0_fabric_routes();

    /* Populate shared GDA on Node 0 at 0x11000 */
    ram_w32(ram0, GDA_OFFSET + 0x00, GDA_MAGIC);
    ram_w16(ram0, GDA_OFFSET + 0x04, 2); /* g_version */
    ram_w16(ram0, GDA_OFFSET + 0x06, 0); /* g_masterid */
    ram_w32(ram0, GDA_OFFSET + 0x08, 0); /* g_promop */
    ram_w32(ram0, GDA_OFFSET + 0x0c, 0); /* g_vds */
    ram_w32(ram0, GDA_OFFSET + 0x28, 0); /* g_partid */
    for (unsigned int i = 0; i < 129; i++) {
        ram_w16(ram0, GDA_OFFSET + 128 + i * 2,
                (i < num_nodes) ? (uint16_t)i : 0xffff);
    }

    /* Populate 64-bit ARCS SPB (0x1000), FW vector (0x2800), Priv (0x2c00) */
    ram_w32(ram0, SPB_OFFSET + 0x00, 0x53435241U); /* "ARCS" */
    ram_w32(ram0, SPB_OFFSET + 0x04, 0x60);        /* Length */
    ram_w16(ram0, SPB_OFFSET + 0x08, 1);           /* Version */
    ram_w16(ram0, SPB_OFFSET + 0x0a, 10);          /* Revision */
    ram_w32(ram0, SPB_OFFSET + 0x38, 36 * 8);      /* TVLength */
    ram_w64(ram0, SPB_OFFSET + 0x40, SN0_UNCAC_BASE | 0x2800ULL);
    ram_w32(ram0, SPB_OFFSET + 0x48, 16 * 8);      /* PTVLength */
    ram_w64(ram0, SPB_OFFSET + 0x50, SN0_UNCAC_BASE | 0x2c00ULL);
    for (int i = 0; i < 36; i++) {
        ram_w64(ram0, 0x2800 + i * 8,
                0xffffffffbfc01000ULL + (uint64_t)i * 16);
    }
    for (int i = 0; i < 16; i++) {
        ram_w64(ram0, 0x2c00 + i * 8,
                0xffffffffbfc01000ULL + (uint64_t)(36 + i) * 16);
    }

    /* Populate ARCS argv[] and envp[], honoring -append if supplied */
    const char *console_arg = has_kona ? "console=g" : "console=d";
    const char *gfx_arg = has_kona ? "gfx=alive" : "gfx=dead";
    const char *root_arg = "root=dks0d1s1";
    g_auto(GStrv) extra_args = NULL;
    const char *argv_list[32];
    size_t argc = 0;

    if (machine->kernel_cmdline && *machine->kernel_cmdline) {
        extra_args = g_strsplit_set(machine->kernel_cmdline, " \t", 0);
        for (size_t i = 0; extra_args[i]; i++) {
            if (!*extra_args[i]) {
                continue;
            }
            if (g_str_has_prefix(extra_args[i], "console=")) {
                console_arg = extra_args[i];
            } else if (g_str_has_prefix(extra_args[i], "gfx=")) {
                gfx_arg = extra_args[i];
            } else if (g_str_has_prefix(extra_args[i], "root=")) {
                root_arg = extra_args[i];
            }
        }
    }

    argv_list[argc++] = "unix.IP27";
    argv_list[argc++] = console_arg;
    argv_list[argc++] = gfx_arg;
    argv_list[argc++] = root_arg;
    if (extra_args) {
        for (size_t i = 0; extra_args[i] && argc < ARRAY_SIZE(argv_list) - 1;
             i++) {
            const char *tok = extra_args[i];
            if (!*tok || g_str_has_prefix(tok, "console=") ||
                g_str_has_prefix(tok, "gfx=") ||
                g_str_has_prefix(tok, "root=")) {
                continue;
            }
            argv_list[argc++] = tok;
        }
    }

    const char *envp_strs[] = {
        console_arg,
        gfx_arg,
        "dbaud=9600",
        "OSLoader=sash64",
        "OSLoadFilename=/unix",
        "AutoLoad=No",
    };
    uint64_t sbase = SN0_ARCS_DATA_PHYS + 0x200;
    uint64_t argv_arr = SN0_ARCS_DATA_PHYS + 0x600;
    uint64_t envp_arr = SN0_ARCS_DATA_PHYS + 0x700;
    for (size_t i = 0; i < argc; i++) {
        size_t slen = strlen(argv_list[i]) + 1;
        memcpy(ram0 + sbase, argv_list[i], slen);
        ram_w64(ram0, argv_arr + i * 8, SN0_CAC_BASE | sbase);
        sbase += slen;
    }
    ram_w64(ram0, argv_arr + argc * 8, 0);
    for (size_t i = 0; i < ARRAY_SIZE(envp_strs); i++) {
        size_t slen = strlen(envp_strs[i]) + 1;
        memcpy(ram0 + sbase, envp_strs[i], slen);
        ram_w64(ram0, envp_arr + i * 8, SN0_CAC_BASE | sbase);
        sbase += slen;
    }
    ram_w64(ram0, envp_arr + ARRAY_SIZE(envp_strs) * 8, 0);

    /* Boot CPU 0 directly into kernel; halt secondary CPUs for LAUNCHSLAVE */
    for (unsigned int n = 0; n < num_nodes; n++) {
        SN0NodeState *node = sn0_nodes[n];
        for (unsigned int slice = 0; slice < node->nr_cpus; slice++) {
            MIPSCPU *cpu = node->cpu[slice];
            CPUState *cs = CPU(cpu);
            CPUMIPSState *env = &cpu->env;

            if (cs->cpu_index == 0) {
                env->CP0_Status = 0x340000e0ULL;
                env->CP0_PageMask = 0x01ffe000U;
                env->tlb->mmu.r4k.tlb[0].VPN = 0xc000000000000000ULL;
                env->tlb->mmu.r4k.tlb[0].PageMask = 0x01ffe000U;
                env->tlb->mmu.r4k.tlb[0].PFN[0] = 0x00000000ULL;
                env->tlb->mmu.r4k.tlb[0].PFN[1] = 0x00000000ULL;
                env->tlb->mmu.r4k.tlb[0].C0 = 5;
                env->tlb->mmu.r4k.tlb[0].C1 = 5;
                env->tlb->mmu.r4k.tlb[0].D0 = 1;
                env->tlb->mmu.r4k.tlb[0].D1 = 1;
                env->tlb->mmu.r4k.tlb[0].V0 = 1;
                env->tlb->mmu.r4k.tlb[0].V1 = 1;
                env->tlb->mmu.r4k.tlb[0].G = 1;
                env->CP0_Wired = 1;
                env->active_tc.PC = sn0_kernel_entry;
                env->active_tc.gpr[4] = argc;
                env->active_tc.gpr[5] = SN0_UNCAC_BASE | argv_arr;
                env->active_tc.gpr[6] = SN0_UNCAC_BASE | envp_arr;
                env->active_tc.gpr[29] = 0xc000000000ff0000ULL;
            } else {
                sgi_hub_set_cpu_enable(&node->hub, slice, false, true);
                cs->halted = 1;
            }
        }
    }
}

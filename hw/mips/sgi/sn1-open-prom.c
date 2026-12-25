/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Open-source ARCS/IP35 PROM for SGI SN1 machines
 * (Origin 300/350, Onyx 350, Tezro, Fuel).
 *
 * Allows booting 64-bit IRIX kernels directly via -kernel without requiring a
 * copyrighted SGI PROM image. Populates KLDIR, GDA, per-node klconfig, and a
 * 64-bit ARCS System Parameter Block (SPB), and handles PROM/ARCS hypercalls
 * including multi-CPU LAUNCHSLAVE.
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
#include "hw/mips/sgi/sn-machine.h"
#include "hw/mips/sgi/sn1-node.h"
#include "hw/misc/sgi-bedrock.h"
#include "hw/pci/pci_device.h"
#include "system/address-spaces.h"
#include "system/memory.h"
#include "system/runstate.h"
#include "system/system.h"
#include "elf.h"
#include "cpu.h"
#include "target/mips/internal.h"
#include "sn1-open-prom.h"

#define SN1_ARCS_MMIO_BASE   0x1fb00000ULL
#define SN1_ARCS_MMIO_SIZE   0x1000
#define SN1_SPACE_HUB        0x10000000000ULL
#define SN1_ARCS_DATA_PHYS   0x0000e000ULL
#define SN1_UNCAC_BASE       0x9600000000000000ULL
#define SN1_CAC_BASE         0xa800000000000000ULL

#define KLDIR_OFFSET         0x2000ULL
#define KLDIR_MAGIC          0x434d5f53505f5357ULL
#define GDA_OFFSET           0x11000ULL
#define GDA_MAGIC            0x58464552U
#define KLCFGINFO_MAGIC      0xbeedbabeU
#define SPB_OFFSET           0x1000ULL

static uint64_t sn1_kernel_entry;
static DeviceState **sn1_bedrock_nodes;
static unsigned int sn1_num_nodes;
static MemoryRegion sn1_arcs_mmio_mr;
static MemoryRegion sn1_arcs_hub_alias;
static CharFrontend sn1_open_chr;

static uint8_t *node_ram_ptr(unsigned int node_idx, uint64_t *out_size)
{
    if (!sn1_bedrock_nodes || node_idx >= sn1_num_nodes) {
        return NULL;
    }
    SN1NodeState *node = SN1_NODE(sn1_bedrock_nodes[node_idx]);
    if (!node || !node->ram) {
        return NULL;
    }
    if (out_size) {
        *out_size = memory_region_size(node->ram);
    }
    return memory_region_get_ram_ptr(node->ram);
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

static bool sn1_has_odyssey;

static uint64_t sn1_arcs_getenv(const char *key)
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
            if (i == 6 && !sn1_has_odyssey) {
                return 0;
            }
            hwaddr dst = SN1_ARCS_DATA_PHYS + env[i].off;
            const char *val = (i == 0 && sn1_has_odyssey) ? "g" : env[i].v;
            memcpy(ram0 + dst, val, strlen(val) + 1);
            return SN1_CAC_BASE | dst;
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
                if (qemu_chr_fe_backend_connected(&sn1_open_chr)) {
                    qemu_chr_fe_write_all(&sn1_open_chr, tmp, cnt);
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
                ret = sn1_arcs_getenv(key);
            }
        }
        break;
    case 60: /* IP27PROM_LAUNCHSLAVE(nasid, slice, call, parm, sp, gp) */
        if (ram0 && a0 < sn1_num_nodes && a1 < SGI_BEDROCK_PROCESSORS) {
            SN1NodeState *node = SN1_NODE(sn1_bedrock_nodes[a0]);
            SGIBedrockState *bedrock = SGI_BEDROCK(node->bedrock);
            int target_idx = bedrock->slot_cpu_index[a1];
            uint64_t call_addr = a2;
            uint64_t call_parm = a3;
            uint64_t stack_addr = env->active_tc.gpr[8];
            uint64_t gp_val = env->active_tc.gpr[9];
            CPUState *tcs = (target_idx >= 0) ? qemu_get_cpu(target_idx) : NULL;
            if (tcs && target_idx > 0) {
                CPUMIPSState *tenv = &MIPS_CPU(tcs)->env;
                hwaddr slot = 0x00002400ULL + (hwaddr)target_idx * 0x40;
                ram_w64(ram0, slot + 0x00, call_addr);
                ram_w64(ram0, slot + 0x08, call_parm);
                ram_w64(ram0, slot + 0x10, stack_addr);
                ram_w64(ram0, slot + 0x18, gp_val);
                tenv->active_tc.PC = 0xffffffffbfc00400ULL;
                tenv->active_tc.gpr[16] = SN1_UNCAC_BASE | slot;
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

uint8_t *sgi_sn1_open_prom_build(size_t size)
{
    g_assert(size >= 0x2000);
    uint8_t *rom = g_malloc0(size);

    /* SN1 PROM entry vectors at 0xbfc00000..0xbfc00048 */
    for (int i = 0; i < 10; i++) {
        uint32_t off = i * 8;
        int call_num = (i == 7) ? 60 : 0; /* 0x38 = LAUNCHSLAVE */
        uint32_t target = 0xbfc01000U + call_num * 16;
        emit_u32(rom, &off, 0x08000000U | ((target >> 2) & 0x03ffffffU));
        emit_u32(rom, &off, 0x00000000U);
    }

    /* Secondary CPU launch trampoline at 0xbfc00400 */
    uint32_t off = 0x400;
    emit_u32(rom, &off, 0x3c083400U); /* lui t0, 0x3400 */
    emit_u32(rom, &off, 0x350800e0U); /* ori t0, t0, 0x00e0 (CU1|CU0|FR|KX) */
    emit_u32(rom, &off, 0x40886000U); /* mtc0 t0, $12 */
    emit_u32(rom, &off, 0x00000000U);
    emit_u32(rom, &off, 0x3c0801ffU);
    emit_u32(rom, &off, 0x3508e000U);
    emit_u32(rom, &off, 0x40882800U); /* mtc0 t0, $5 (PageMask=16MB) */
    emit_dli64(rom, &off, 8, 0xc000000000000000ULL);
    emit_u32(rom, &off, 0x40a85000U); /* dmtc0 t0, $10 (EntryHi) */
    emit_u32(rom, &off, 0x2408002fU);
    emit_u32(rom, &off, 0x40a81000U); /* dmtc0 t0, $2 (EntryLo0: PFN 0) */
    emit_u32(rom, &off, 0x40a81800U); /* dmtc0 t0, $3 (EntryLo1: PFN 0 alias) */
    emit_u32(rom, &off, 0x40800000U); /* mtc0 zero, $0 */
    emit_u32(rom, &off, 0x24080001U);
    emit_u32(rom, &off, 0x40883000U); /* mtc0 t0, $6 (Wired=1) */
    emit_u32(rom, &off, 0x00000000U);
    emit_u32(rom, &off, 0x42000002U); /* tlbwi */
    emit_u32(rom, &off, 0x00000000U);
    emit_u32(rom, &off, 0xde190000U); /* ld t9, 0x00(s0) */
    emit_u32(rom, &off, 0xde040008U); /* ld a0, 0x08(s0) */
    emit_u32(rom, &off, 0xde1d0010U); /* ld sp, 0x10(s0) */
    emit_u32(rom, &off, 0xde1c0018U); /* ld gp, 0x18(s0) */
    emit_u32(rom, &off, 0x03200008U); /* jr t9 */
    emit_u32(rom, &off, 0x00000000U);

    /* 64 ARCS hypercall trampolines at 0xbfc01000 */
    uint32_t toff = 0x1000;
    for (int i = 0; i < 64; i++) {
        emit_u32(rom, &toff, 0x3c18bfb0U);
        emit_u32(rom, &toff, 0xaf000000U | ((uint32_t)(i * 4) & 0xffff));
        emit_u32(rom, &toff, 0x03e00008U);
        emit_u32(rom, &toff, 0x00000000U);
    }

    return rom;
}

static uint64_t load_elf64_into_ram(uint8_t *ram0, uint64_t ram0_size,
                                    const char *filename)
{
    gsize len = 0;
    g_autofree char *data = NULL;
    if (!g_file_get_contents(filename, &data, &len, NULL) || len < 64) {
        error_report("sn1-open-prom: failed to read kernel %s", filename);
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
            error_report("sn1-open-prom: segment 0x%" PRIx64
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

static void populate_node_klconfig(unsigned int nasid,
                                   SGIBedrockState *bedrock,
                                   uint8_t *ram, uint64_t ram_size,
                                   unsigned int ioc3_slot,
                                   bool has_odyssey)
{
    uint64_t hdr = 0x4000;
    uint32_t brd_off = 0x4200;
    uint32_t mid_brd_off = 0x5000;
    uint32_t comp_off = 0x5800;
    int num_compts = 0;

    uint64_t nbase = (uint64_t)nasid << 33;
    uint64_t uncac = SN1_UNCAC_BASE | nbase;
    uint64_t freemem_off = (nasid == 0) ? 0x01000000ULL : 0x00100000ULL;

    /* KLDIR entries (SN1 standard indices 0..7) */
    write_kldir_ent(ram, 0, 0x2400, uncac | 0x2400, 0x400, 4, 0x100);
    write_kldir_ent(ram, 1, 0x4000, uncac | 0x4000, 0xc000, 1, 0);
    write_kldir_ent(ram, 2, 0x3000, uncac | 0x3000, 0x1000, 4, 0x40);
    write_kldir_ent(ram, 3, GDA_OFFSET, SN1_UNCAC_BASE | GDA_OFFSET,
                    0x400, 1, 0);
    write_kldir_ent(ram, 4, freemem_off, uncac | freemem_off,
                    ram_size - freemem_off, 1, 0);
    write_kldir_ent(ram, 5, 0x25000, uncac | 0x25000, 0x20000, 4, 0x8000);
    write_kldir_ent(ram, 6, 0x12000, uncac | 0x12000, 0x4000, 1, 0);
    write_kldir_ent(ram, 7, 0x16000, uncac | 0x16000, 0x2000, 1, 0);

    /* kl_config_hdr_t */
    ram_w64(ram, hdr + 0x00, KLCFGINFO_MAGIC);
    ram_w32(ram, hdr + 0x08, 0x00020000);
    ram_w32(ram, hdr + 0x10, 0x18);
    ram_w32(ram, hdr + 0x14, brd_off);

    /* console_t at hdr + 0x18 (populated per ioc3_slot in reset) */
    ram_w64(ram, hdr + 0x18 + 0x00, 0x920000000f820178ULL);
    ram_w64(ram, hdr + 0x18 + 0x08, 0x920000000f020000ULL);
    ram_w64(ram, hdr + 0x18 + 0x10, 0x920000000f800000ULL);
    ram_w32(ram, hdr + 0x18 + 0x18, 9600);
    ram_w32(ram, hdr + 0x18 + 0x1c, 1);
    ram_w16(ram, hdr + 0x18 + 0x24, 0);
    ram_w8(ram,  hdr + 0x18 + 0x26, 0x0f);

    /* lboard_t (KLTYPE_IP35 = 0x11) */
    ram_w32(ram, brd_off + 0x00, mid_brd_off);
    ram_w8(ram,  brd_off + 0x04, 1);    /* LOCAL_BOARD */
    ram_w8(ram,  brd_off + 0x05, 0x11); /* KLTYPE_IP35 */
    ram_w8(ram,  brd_off + 0x06, 2);
    ram_w8(ram,  brd_off + 0x07, 1);
    ram_w8(ram,  brd_off + 0x08, 1);
    ram_w8(ram,  brd_off + 0x09, 1);    /* ENABLE_BOARD */
    ram_w8(ram,  brd_off + 0x0a, (uint8_t)(1 + nasid));
    ram_w16(ram, brd_off + 0x0e, (uint16_t)(1 + nasid));
    ram_w16(ram, brd_off + 0x20, (uint16_t)nasid);

    for (int slice = 0; slice < SGI_BEDROCK_PROCESSORS; slice++) {
        int cpu_idx = bedrock->slot_cpu_index[slice];
        if (cpu_idx < 0) {
            continue;
        }
        ram_w8(ram,  comp_off + 0x00, 1); /* KLSTRUCT_CPU */
        ram_w8(ram,  comp_off + 0x01, 2);
        ram_w8(ram,  comp_off + 0x02, 1);
        ram_w8(ram,  comp_off + 0x18, (uint8_t)slice);
        ram_w32(ram, comp_off + 0x1c, (uint32_t)cpu_idx);
        ram_w16(ram, comp_off + 0x22, (uint16_t)nasid);
        ram_w16(ram, comp_off + 0x38, 0x0e23); /* R14000 */
        ram_w16(ram, comp_off + 0x3a, 0x0900);
        ram_w16(ram, comp_off + 0x3c, 500);
        ram_w16(ram, comp_off + 0x3e, 4);
        ram_w16(ram, comp_off + 0x40, 250);
        ram_w32(ram, brd_off + 0x24 + num_compts * 4, comp_off);
        num_compts++;
        comp_off += 0x80;
    }

    /* klhub_t */
    {
        uint32_t nic_off = comp_off + 0x80;
        const char *nic_str =
            "Part:030-1234-001;Name:IP35;Serial:QEMU01;Revision:A;";
        ram_w8(ram,  comp_off + 0x00, 2); /* KLSTRUCT_HUB */
        ram_w8(ram,  comp_off + 0x01, 2);
        ram_w8(ram,  comp_off + 0x02, 1);
        ram_w16(ram, comp_off + 0x22, (uint16_t)nasid);
        ram_w16(ram, comp_off + 0x3c, 0xffff);
        ram_w32(ram, comp_off + 0x50, nic_off);
        ram_w64(ram, comp_off + 0x58, 200000000ULL);
        memcpy(ram + nic_off, nic_str, strlen(nic_str) + 1);
        ram_w32(ram, brd_off + 0x24 + num_compts * 4, comp_off);
        num_compts++;
        comp_off += 0x100;
    }

    /* klmembnk_t */
    {
        uint16_t mb = (uint16_t)(ram_size / MiB);
        ram_w8(ram,  comp_off + 0x00, 3); /* KLSTRUCT_MEMBNK */
        ram_w8(ram,  comp_off + 0x01, 2);
        ram_w8(ram,  comp_off + 0x02, 1);
        ram_w16(ram, comp_off + 0x22, (uint16_t)nasid);
        ram_w16(ram, comp_off + 0x38, mb);
        ram_w16(ram, comp_off + 0x3c, mb);
        ram_w32(ram, brd_off + 0x24 + num_compts * 4, comp_off);
        num_compts++;
        comp_off += 0x80;
    }
    ram_w8(ram, brd_off + 0x17, (uint8_t)num_compts);

    /* KLTYPE_IOBRICK_XBOW (0x42) */
    {
        uint32_t io_brd_off = (nasid == 0) ? 0x5400 : 0;
        uint32_t snum_off = comp_off;

        ram_w32(ram, mid_brd_off + 0x00, io_brd_off);
        ram_w8(ram,  mid_brd_off + 0x04, 1);
        ram_w8(ram,  mid_brd_off + 0x05, 0x42);
        ram_w8(ram,  mid_brd_off + 0x06, 2);
        ram_w8(ram,  mid_brd_off + 0x07, 1);
        ram_w8(ram,  mid_brd_off + 0x09, 1);
        ram_w8(ram,  mid_brd_off + 0x0a, 0x30);
        ram_w16(ram, mid_brd_off + 0x0e, (uint16_t)(1 + nasid));
        ram_w8(ram,  mid_brd_off + 0x17, (nasid == 0) ? 2 : 1);
        ram_w16(ram, mid_brd_off + 0x20, (uint16_t)nasid);
        ram_w32(ram, mid_brd_off + 0x24, snum_off);
        ram_w8(ram,  snum_off + 0x00, 26); /* KLSTRUCT_MOD_SERIAL_NUM */
        ram_w8(ram,  snum_off + 0x01, 1);
        ram_w8(ram,  snum_off + 0x02, 1);
        ram_w16(ram, snum_off + 0x22, (uint16_t)nasid);
        memcpy(ram + snum_off + 0x38, "ORIGAMI1", 9);
        comp_off += 0x80;

        if (nasid == 0) {
            uint32_t xbow_off = comp_off;
            unsigned int host_widget = bedrock->host_widget;
            unsigned int hub_idx = (host_widget >= 8) ? (host_widget - 8) : 0;

            /* brd_compts[1] = XBOW */
            ram_w32(ram, mid_brd_off + 0x28, xbow_off);
            ram_w8(ram,  xbow_off + 0x00, 4);           /* KLSTRUCT_XBOW */
            ram_w8(ram,  xbow_off + 0x01, 2);
            ram_w8(ram,  xbow_off + 0x02, 1);           /* KLINFO_ENABLE */
            ram_w16(ram, xbow_off + 0x22, 0);
            for (int p = 0; p < 16; p++) {
                ram_w16(ram, xbow_off + 0x38 + p * 8, 0xffff);
            }
            /* Bedrock Hub port: ENABLE (0x4) | HUB (0x2) */
            ram_w16(ram, xbow_off + 0x38 + hub_idx * 8 + 0, 0);
            ram_w8(ram,  xbow_off + 0x38 + hub_idx * 8 + 2, 0x06);
            ram_w32(ram, xbow_off + 0x38 + hub_idx * 8 + 4, brd_off);
            /* Widget 15 (index 7) = BaseIO XBridge: ENABLE (0x4) | IO (0x1) */
            ram_w16(ram, xbow_off + 0x38 + 7 * 8 + 0, 0);
            ram_w8(ram,  xbow_off + 0x38 + 7 * 8 + 2, 0x05);
            ram_w32(ram, xbow_off + 0x38 + 7 * 8 + 4, io_brd_off);
            /* Widget 13 (index 5) = Odyssey VPro GPU if present */
            uint32_t gfx_brd_off = has_odyssey ? 0x5600 : 0;
            ram_w32(ram, xbow_off + 0x38 + 16 * 8, host_widget);
            comp_off += 0x100;

            /* KLTYPE_IBRICK (0x71) on Widget 15 */
            uint32_t bri_off = comp_off;
            uint32_t ioc3_off = comp_off + 0x80;
            uint32_t scsi_off = comp_off + 0x100;

            ram_w32(ram, io_brd_off + 0x00, gfx_brd_off);
            ram_w8(ram,  io_brd_off + 0x04, 1);
            ram_w8(ram,  io_brd_off + 0x05, 0x71); /* KLTYPE_IBRICK */
            ram_w8(ram,  io_brd_off + 0x06, 2);
            ram_w8(ram,  io_brd_off + 0x07, 1);
            ram_w8(ram,  io_brd_off + 0x09, 1);
            ram_w8(ram,  io_brd_off + 0x0a, 0x21);
            ram_w16(ram, io_brd_off + 0x0e, 1);
            ram_w8(ram,  io_brd_off + 0x17, 3);
            ram_w16(ram, io_brd_off + 0x20, 0);
            ram_w32(ram, io_brd_off + 0x24, bri_off);
            ram_w32(ram, io_brd_off + 0x28, ioc3_off);
            ram_w32(ram, io_brd_off + 0x2c, scsi_off);

            /* KLSTRUCT_BRI (5) at Widget 15 */
            ram_w8(ram,  bri_off + 0x00, 5);
            ram_w8(ram,  bri_off + 0x01, 2);
            ram_w8(ram,  bri_off + 0x02, 1);
            ram_w8(ram,  bri_off + 0x20, 0x0f);
            ram_w16(ram, bri_off + 0x22, 0);

            /* KLSTRUCT_IOC3 (6) on Widget 15 */
            ram_w8(ram,  ioc3_off + 0x00, 6);
            ram_w8(ram,  ioc3_off + 0x01, 2);
            ram_w8(ram,  ioc3_off + 0x02, 1);
            ram_w8(ram,  ioc3_off + 0x18, (uint8_t)ioc3_slot);
            ram_w8(ram,  ioc3_off + 0x20, 0x0f);
            ram_w16(ram, ioc3_off + 0x22, 0);
            ram_w64(ram, ioc3_off + 0x38, 0x920000000f000000ULL);

            /* KLSTRUCT_SCSI (11) on Widget 15, PCI slot 1 */
            ram_w8(ram,  scsi_off + 0x00, 11);
            ram_w8(ram,  scsi_off + 0x01, 2);
            ram_w8(ram,  scsi_off + 0x02, 1);
            ram_w8(ram,  scsi_off + 0x18, 1);
            ram_w8(ram,  scsi_off + 0x20, 0x0f);
            ram_w16(ram, scsi_off + 0x22, 0);

            if (has_odyssey) {
                /* KLTYPE_GFX_ODSY (0x54) + KLSTRUCT_GFX (0x0a) on Widget 13 */
                uint32_t gfx_comp_off = scsi_off + 0x80;
                ram_w32(ram, gfx_brd_off + 0x00, 0);
                ram_w8(ram,  gfx_brd_off + 0x04, 1);
                ram_w8(ram,  gfx_brd_off + 0x05, 0x54); /* KLTYPE_GFX_ODSY */
                ram_w8(ram,  gfx_brd_off + 0x06, 2);
                ram_w8(ram,  gfx_brd_off + 0x07, 1);
                ram_w8(ram,  gfx_brd_off + 0x09, 1);
                ram_w8(ram,  gfx_brd_off + 0x0a, 0x0d);
                ram_w16(ram, gfx_brd_off + 0x0e, 1);
                ram_w8(ram,  gfx_brd_off + 0x17, 1);    /* brd_numcompts = 1 */
                ram_w16(ram, gfx_brd_off + 0x20, 0);
                ram_w32(ram, gfx_brd_off + 0x24, gfx_comp_off);

                ram_w8(ram,  gfx_comp_off + 0x00, 0x0a); /* KLSTRUCT_GFX */
                ram_w8(ram,  gfx_comp_off + 0x01, 2);
                ram_w8(ram,  gfx_comp_off + 0x02, 1);    /* KLINFO_ENABLE */
                ram_w8(ram,  gfx_comp_off + 0x20, 0x0d); /* widid = 13 */
                ram_w16(ram, gfx_comp_off + 0x22, 0);    /* nasid = 0 */
            }
        }
    }
}

void sgi_sn1_open_prom_init(MachineState *machine,
                            DeviceState **bedrock_nodes,
                            unsigned int num_nodes)
{
    MemoryRegion *as = get_system_memory();

    sn1_bedrock_nodes = bedrock_nodes;
    sn1_num_nodes = num_nodes;

    memory_region_init_io(&sn1_arcs_mmio_mr, OBJECT(machine), &arcs_mmio_ops,
                          machine, "sn1-open-arcs", SN1_ARCS_MMIO_SIZE);
    memory_region_add_subregion_overlap(as, SN1_ARCS_MMIO_BASE,
                                        &sn1_arcs_mmio_mr, 10);
    memory_region_init_alias(&sn1_arcs_hub_alias, OBJECT(machine),
                             "sn1-open-arcs-hub", &sn1_arcs_mmio_mr, 0,
                             SN1_ARCS_MMIO_SIZE);
    memory_region_add_subregion_overlap(as, SN1_SPACE_HUB + SN1_ARCS_MMIO_BASE,
                                        &sn1_arcs_hub_alias, 10);

    if (serial_hd(0) && !serial_hd(0)->fe) {
        qemu_chr_fe_init(&sn1_open_chr, serial_hd(0), NULL);
    }

    uint64_t ram0_size = 0;
    uint8_t *ram0 = node_ram_ptr(0, &ram0_size);
    if (!ram0) {
        error_report("sn1-open-prom: Node 0 RAM not initialized");
        exit(1);
    }
    sn1_kernel_entry = load_elf64_into_ram(ram0, ram0_size,
                                           machine->kernel_filename);
}

static void configure_node_bedrock_md(SN1NodeState *node)
{
    SGIBedrockState *bedrock = SGI_BEDROCK(node->bedrock);
    SGIBedrockMDState *md = &bedrock->md;
    uint64_t mem_cfg = 0;

    for (unsigned slot = 0; slot < 4; slot++) {
        uint16_t max_mib = 0;
        for (unsigned half = 0; half < 2; half++) {
            unsigned bank = slot * 2 + half;
            if ((md->installed_memory_bank_mask & (1U << bank)) &&
                md->installed_memory_bank_mib[bank]) {
                mem_cfg |= UINT64_C(1) << (slot * 8 + half);
                if (md->installed_memory_bank_mib[bank] > max_mib) {
                    max_mib = md->installed_memory_bank_mib[bank];
                }
            }
        }
        if (max_mib) {
            unsigned code = 1; /* 64 MiB */
            while (code < 5 && (32U << code) < max_mib) {
                code++;
            }
            mem_cfg |= (uint64_t)code << (slot * 8 + 4);
        }
    }

    MemoryRegion *md_mr = sysbus_mmio_get_region(SYS_BUS_DEVICE(md), 0);
    memory_region_dispatch_write(md_mr, 0x8, mem_cfg, MO_BEUQ,
                                 MEMTXATTRS_UNSPECIFIED);

    /* Enable Bedrock RT global clock (USE_INTERNAL | GCLK_ENABLE) */
    MemoryRegion *lb_mr =
        sysbus_mmio_get_region(SYS_BUS_DEVICE(&bedrock->lb), 0);
    memory_region_dispatch_write(lb_mr, 0x4200, 0x100000641ULL, MO_BEUQ,
                                 MEMTXATTRS_UNSPECIFIED);
}

static int find_ioc3_cb(Object *obj, void *opaque)
{
    PCIDevice **out = opaque;
    if (!*out && object_dynamic_cast(obj, "sgi-ioc3")) {
        *out = PCI_DEVICE(obj);
        return 1;
    }
    return 0;
}

static unsigned int configure_console_ioc3(MachineState *machine,
                                           uint64_t *out_devio_off)
{
    PCIDevice *ioc3 = NULL;
    object_child_foreach_recursive(OBJECT(machine), find_ioc3_cb, &ioc3);
    if (!ioc3) {
        if (out_devio_off) {
            *out_devio_off = 0x00400000ULL;
        }
        return 0;
    }
    unsigned int slot = PCI_SLOT(ioc3->devfn);
    /* Match XBridge DEVICE_WINDOW_RESET(slot): 0..1 are 2MiB, 2..7 are 1MiB */
    uint32_t pci_bar = (slot < 2) ? (slot * 2 * MiB) : ((slot + 2) * MiB);
    uint64_t devio_off =
        (slot < 2) ? (0x200000ULL + (uint64_t)slot * 0x200000ULL)
                   : (0x400000ULL + (uint64_t)slot * 0x100000ULL);
    pci_default_write_config(ioc3, PCI_BASE_ADDRESS_0, pci_bar, 4);
    pci_default_write_config(ioc3, PCI_COMMAND,
                             PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER, 2);
    if (out_devio_off) {
        *out_devio_off = devio_off;
    }
    return slot;
}

static int find_odyssey_cb(Object *obj, void *opaque)
{
    bool *found = opaque;
    if (!*found && object_dynamic_cast(obj, "sgi-odyssey")) {
        *found = true;
        return 1;
    }
    return 0;
}

void sgi_sn1_open_prom_reset(MachineState *machine)
{
    unsigned int num_nodes = sn1_num_nodes;
    uint64_t ram0_size = 0;
    uint8_t *ram0 = node_ram_ptr(0, &ram0_size);
    bool has_odyssey = false;

    if (!ram0) {
        return;
    }

    uint64_t ioc3_devio_off = 0x00800000ULL;
    unsigned int ioc3_slot = configure_console_ioc3(machine, &ioc3_devio_off);
    object_child_foreach_recursive(OBJECT(machine), find_odyssey_cb,
                                   &has_odyssey);
    sn1_has_odyssey = has_odyssey;

    /* Enable Bedrock MD memory banks and populate per-node KLDIR + klconfig */
    for (unsigned int n = 0; n < num_nodes; n++) {
        SN1NodeState *node = SN1_NODE(sn1_bedrock_nodes[n]);
        SGIBedrockState *bedrock = SGI_BEDROCK(node->bedrock);
        uint64_t rsz = 0;
        uint8_t *ram = node_ram_ptr(n, &rsz);

        configure_node_bedrock_md(node);
        if (ram) {
            uint64_t ioc3_base = 0x920000000f000000ULL | ioc3_devio_off;
            populate_node_klconfig(n, bedrock, ram, rsz, ioc3_slot,
                                   has_odyssey);
            ram_w64(ram, 0x4000 + 0x18 + 0x00, ioc3_base + 0x20178ULL);
            ram_w64(ram, 0x4000 + 0x18 + 0x08,
                    0x920000000f020000ULL | ((uint64_t)ioc3_slot << 12));
            ram_w64(ram, 0x4000 + 0x18 + 0x10, ioc3_base);
        }
    }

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
    ram_w64(ram0, SPB_OFFSET + 0x40, SN1_UNCAC_BASE | 0x2800ULL);
    ram_w32(ram0, SPB_OFFSET + 0x48, 16 * 8);      /* PTVLength */
    ram_w64(ram0, SPB_OFFSET + 0x50, SN1_UNCAC_BASE | 0x2c00ULL);
    for (int i = 0; i < 36; i++) {
        ram_w64(ram0, 0x2800 + i * 8,
                0xffffffffbfc01000ULL + (uint64_t)i * 16);
    }
    for (int i = 0; i < 16; i++) {
        ram_w64(ram0, 0x2c00 + i * 8,
                0xffffffffbfc01000ULL + (uint64_t)(36 + i) * 16);
    }

    /* Populate ARCS argv[] and envp[], honoring -append if supplied */
    const char *console_arg = has_odyssey ? "console=g" : "console=d";
    const char *gfx_arg = has_odyssey ? "gfx=alive" : "gfx=dead";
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

    argv_list[argc++] = "unix.IP35";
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
    uint64_t sbase = SN1_ARCS_DATA_PHYS + 0x200;
    uint64_t argv_arr = SN1_ARCS_DATA_PHYS + 0x600;
    uint64_t envp_arr = SN1_ARCS_DATA_PHYS + 0x700;
    for (size_t i = 0; i < argc; i++) {
        size_t slen = strlen(argv_list[i]) + 1;
        memcpy(ram0 + sbase, argv_list[i], slen);
        ram_w64(ram0, argv_arr + i * 8, SN1_CAC_BASE | sbase);
        sbase += slen;
    }
    ram_w64(ram0, argv_arr + argc * 8, 0);
    for (size_t i = 0; i < ARRAY_SIZE(envp_strs); i++) {
        size_t slen = strlen(envp_strs[i]) + 1;
        memcpy(ram0 + sbase, envp_strs[i], slen);
        ram_w64(ram0, envp_arr + i * 8, SN1_CAC_BASE | sbase);
        sbase += slen;
    }
    ram_w64(ram0, envp_arr + ARRAY_SIZE(envp_strs) * 8, 0);

    /* Boot CPU 0 directly into kernel; halt secondary CPUs for LAUNCHSLAVE */
    CPUState *cs;
    CPU_FOREACH(cs) {
        MIPSCPU *cpu = MIPS_CPU(cs);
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
            env->active_tc.PC = sn1_kernel_entry;
            env->active_tc.gpr[4] = argc;
            env->active_tc.gpr[5] = SN1_UNCAC_BASE | argv_arr;
            env->active_tc.gpr[6] = SN1_UNCAC_BASE | envp_arr;
            env->active_tc.gpr[29] = 0xc00000000003ff00ULL;
        } else {
            cs->halted = 1;
        }
    }
}

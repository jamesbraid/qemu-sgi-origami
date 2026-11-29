/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Intel PIIX4 as the Visual Workstation wires it: the stock piix4-isa plus
 * the datasheet's GPIO, upper clock RAM and BIOS decode registers. See
 * docs/system/i386/sgi/piix4.rst.
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/log.h"
#include "qemu/error-report.h"
#include "qapi/error.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/core/resettable.h"
#include "hw/acpi/piix4.h"
#include "hw/southbridge/piix.h"
#include "hw/usb/uhci-regs.h"
#include "hw/core/registerfields.h"
#include "migration/vmstate.h"
#include "system/block-backend.h"
#include "sgi-piix4.h"
#include "sgi-piix4-regs.h"

/* Not in the generated file: reset values and write masks. */
#define RTCCFG_RESET    0x21
#define GENCFG_WMASK    0xfbffdf73u
#define GPO_RESET       0x7fffbfffu

/* Writable bits: reserved and strap-status bits read 0. */
#define XBCS_WMASK_HI   ((R_PIIX4_F0_XBCS_MC_LOC_MASK | \
                          R_PIIX4_F0_XBCS_BIOS_1MEG_MASK | \
                          R_PIIX4_F0_XBCS_APIC_CS_MASK) >> 8)
#define RTCCFG_WMASK    (R_PIIX4_F0_RTCCFG_POS_DECODE_MASK | \
                         R_PIIX4_F0_RTCCFG_LOCK_UPPER_MASK | \
                         R_PIIX4_F0_RTCCFG_LOCK_LOWER_MASK | \
                         R_PIIX4_F0_RTCCFG_UPPER_EN_MASK | \
                         R_PIIX4_F0_RTCCFG_RTC_EN_MASK)
#define RTCCFG_LOCKS    (R_PIIX4_F0_RTCCFG_LOCK_UPPER_MASK | \
                         R_PIIX4_F0_RTCCFG_LOCK_LOWER_MASK)

/* XBCS bits with no effect on the model besides the BIOS decode. */
#define XBCS_UNMODELLED (R_PIIX4_F0_XBCS_MC_LOC_MASK | \
                         R_PIIX4_F0_XBCS_APIC_CS_MASK | \
                         R_PIIX4_F0_XBCS_COPROC_ERR_MASK | \
                         R_PIIX4_F0_XBCS_MOUSE_MASK | \
                         R_PIIX4_F0_XBCS_PORT61_ALIAS_MASK)
/* GENCFG bits with no effect: PnP decode, alternate access, IDE pins. */
#define GENCFG_UNMODELLED (R_PIIX4_F0_GENCFG_SEC_IDE_TRISTATE_MASK | \
                           R_PIIX4_F0_GENCFG_PRI_IDE_TRISTATE_MASK | \
                           R_PIIX4_F0_GENCFG_PNP_DECODE_MASK | \
                           R_PIIX4_F0_GENCFG_ALT_ACCESS_MASK | \
                           R_PIIX4_F0_GENCFG_IDE_SPLIT_MASK)

/* GPIREG and GPOREG, in the power management block. */
#define GPI_PINS        MAKE_64BIT_MASK(0, R_PIIX4_GPIREG_BOARD_ID_SHIFT + \
                                           R_PIIX4_GPIREG_BOARD_ID_LENGTH)
#define GPO_MASK        MAKE_64BIT_MASK(0, R_PIIX4_GPOREG_GPO30_SHIFT + 1)
#define GPO_BYTE0       (A_PIIX4_GPOREG - A_PIIX4_GPIREG)

#define UPPER_RAM_SIZE  (R_PIIX4_RTCEI_ADDR_MASK + 1)

typedef struct SgiPiix4State {
    PIIXState parent_obj;

    MemoryRegion gpio_io;
    MemoryRegion upper_io;
    MemoryRegion nmi_io;
    BlockBackend *blk;
    uint32_t gpi_value;
    uint32_t gpo;
    uint32_t bios_decode;
    bool upper_enabled;
    bool rtc_enabled;
    bool nmi_disabled;
    uint8_t upper_index;
    uint8_t upper_ram[UPPER_RAM_SIZE];
    qemu_irq gpo_irq[SGI_PIIX4_GPO_LINES];
    qemu_irq bios_irq[SGI_PIIX4_BIOS_LINES];
    qemu_irq ide_irq[SGI_PIIX4_IDE_CHANNELS];
    IRQState ide_fwd[SGI_PIIX4_IDE_CHANNELS];
} SgiPiix4State;

typedef struct SgiPiix4Class {
    PCIDeviceClass parent_class;

    void (*parent_realize)(PCIDevice *dev, Error **errp);
    PCIConfigWriteFunc *parent_config_write;
    ResettablePhases parent_phases;
} SgiPiix4Class;

OBJECT_DECLARE_TYPE(SgiPiix4State, SgiPiix4Class, SGI_PIIX4)

/* Inputs that double as another function, and what makes them inputs. */
static const struct {
    uint8_t gpi;
    uint8_t bit;
    bool xbcs;
    bool set;
} gpi_select[] = {
    { R_PIIX4_GPIREG_GPI0_SHIFT, R_PIIX4_F0_GENCFG_ISA_MODE_SHIFT, false,
        false },
    { R_PIIX4_GPIREG_GPI2_SHIFT, R_PIIX4_F0_GENCFG_REQA_SEL_SHIFT, false,
        false },
    { R_PIIX4_GPIREG_GPI3_SHIFT, R_PIIX4_F0_GENCFG_REQB_SEL_SHIFT, false,
        false },
    { R_PIIX4_GPIREG_GPI4_SHIFT, R_PIIX4_F0_GENCFG_REQC_SEL_SHIFT, false,
        false },
    { R_PIIX4_GPIREG_GPI5_SHIFT, R_PIIX4_F0_XBCS_APIC_CS_SHIFT, true, false },
    { R_PIIX4_GPIREG_GPI6_SHIFT, R_PIIX4_F0_GENCFG_IRQ8_SEL_SHIFT, false,
        false },
    { R_PIIX4_GPIREG_GPI7_SHIFT, R_PIIX4_F0_GENCFG_SERIRQ_SEL_SHIFT, false,
        false },
    { R_PIIX4_GPIREG_GPI8_SHIFT, R_PIIX4_F0_GENCFG_THRM_GPI8_SHIFT, false,
        true },
    { R_PIIX4_GPIREG_GPI9_SHIFT, R_PIIX4_F0_GENCFG_BATLOW_GPI9_SHIFT, false,
        true },
    { R_PIIX4_GPIREG_GPI10_SHIFT, R_PIIX4_F0_GENCFG_LID_GPI10_SHIFT, false,
        true },
    { R_PIIX4_GPIREG_GPI11_SHIFT, R_PIIX4_F0_GENCFG_SMBALERT_SEL_SHIFT, false,
        true },
    { R_PIIX4_GPIREG_GPI12_SHIFT, R_PIIX4_F0_GENCFG_RI_GPI12_SHIFT, false,
        true },
};

static uint32_t gpi_read(SgiPiix4State *s)
{
    uint8_t *config = PCI_DEVICE(s)->config;
    uint32_t gencfg = pci_get_long(config + A_PIIX4_F0_GENCFG);
    uint16_t xbcs = pci_get_word(config + A_PIIX4_F0_XBCS);
    uint32_t pins = GPI_PINS;

    for (int i = 0; i < ARRAY_SIZE(gpi_select); i++) {
        uint32_t reg = gpi_select[i].xbcs ? xbcs : gencfg;

        if (extract32(reg, gpi_select[i].bit, 1) != gpi_select[i].set) {
            pins &= ~BIT(gpi_select[i].gpi);
        }
    }
    return s->gpi_value & pins;
}

static void gpo_set(SgiPiix4State *s, uint32_t val, bool force)
{
    uint32_t changed = force ? ~0u : s->gpo ^ val;

    s->gpo = val;
    for (int i = 0; i < SGI_PIIX4_GPO_LINES; i++) {
        if (changed & BIT(i)) {
            qemu_set_irq(s->gpo_irq[i], extract32(val, i, 1));
        }
    }
}

static uint64_t gpio_read(void *opaque, hwaddr addr, unsigned size)
{
    SgiPiix4State *s = opaque;

    if (addr < 3) {
        return extract32(gpi_read(s), addr * 8, 8);
    }
    if (addr == 3) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-piix4-isa: read of the unlisted byte after GPIREG\n");
        return 0;
    }
    return extract32(s->gpo, (addr - GPO_BYTE0) * 8, 8);
}

static void gpio_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    SgiPiix4State *s = opaque;

    if (addr < GPO_BYTE0) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-piix4-isa: write to read-only GPIREG\n");
        return;
    }
    gpo_set(s, deposit32(s->gpo, (addr - GPO_BYTE0) * 8, 8, val) & GPO_MASK,
            false);
}

/* The registers take byte accesses only; a wider one splits into bytes. */
static const MemoryRegionOps gpio_ops = {
    .read = gpio_read,
    .write = gpio_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .impl = { .min_access_size = 1, .max_access_size = 1 },
};

static void upper_ram_store(SgiPiix4State *s, unsigned index)
{
    if (s->blk && blk_pwrite(s->blk, index, 1, &s->upper_ram[index], 0) < 0) {
        warn_report_once("sgi-piix4-isa: cannot write the clock RAM backing");
    }
}

static uint64_t upper_read(void *opaque, hwaddr addr, unsigned size)
{
    SgiPiix4State *s = opaque;

    /*
     * The index port is write-only; like the stock clock, read ones, but
     * bit 7 is the NMI disable of port 0x70 (an approximation: the update
     * does not say what a read returns).
     */
    if (addr == 0) {
        return FIELD_DP8(R_PIIX4_RTCEI_ADDR_MASK, PIIX4_RTCEI, NMI_DIS,
                         s->nmi_disabled);
    }
    return s->upper_ram[s->upper_index];
}

static void upper_write(void *opaque, hwaddr addr, uint64_t val,
                        unsigned size)
{
    SgiPiix4State *s = opaque;

    if (addr == 0) {
        s->upper_index = val & R_PIIX4_RTCEI_ADDR_MASK;
        return;
    }
    s->upper_ram[s->upper_index] = val;
    upper_ram_store(s, s->upper_index);
}

static const MemoryRegionOps upper_ops = {
    .read = upper_read,
    .write = upper_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .impl = { .min_access_size = 1, .max_access_size = 1 },
};

/* The stock clock drops port 0x70's NMI disable bit, so watch the write. */
static uint64_t nmi_read(void *opaque, hwaddr addr, unsigned size)
{
    SgiPiix4State *s = opaque;
    uint64_t val = 0;

    memory_region_dispatch_read(&s->parent_obj.rtc.io, addr, &val, MO_8,
                                MEMTXATTRS_UNSPECIFIED);
    return val;
}

static void nmi_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    SgiPiix4State *s = opaque;

    s->nmi_disabled = FIELD_EX8(val, PIIX4_RTCI, NMI_DIS);
    memory_region_dispatch_write(&s->parent_obj.rtc.io, addr, val, MO_8,
                                 MEMTXATTRS_UNSPECIFIED);
}

static const MemoryRegionOps nmi_ops = {
    .read = nmi_read,
    .write = nmi_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .impl = { .min_access_size = 1, .max_access_size = 1 },
};

static void upper_enable(SgiPiix4State *s, bool enable)
{
    s->upper_enabled = enable;
    memory_region_set_enabled(&s->upper_io, enable);
}

/* With RTCCFG bit 0 clear, ports 0x70 and 0x71 go on to the ISA bus. */
static void rtc_enable(SgiPiix4State *s, bool enable)
{
    s->rtc_enabled = enable;
    memory_region_set_enabled(&s->parent_obj.rtc.io, enable);
    memory_region_set_enabled(&s->nmi_io, enable);
}

static uint32_t bios_decode_of(uint16_t xbcs)
{
    return FIELD_EX16(xbcs, PIIX4_F0_XBCS, LOWER_BIOS) << SGI_PIIX4_BIOS_LOWER |
           FIELD_EX16(xbcs, PIIX4_F0_XBCS,
                      EXT_BIOS) << SGI_PIIX4_BIOS_EXTENDED |
           FIELD_EX16(xbcs, PIIX4_F0_XBCS, BIOS_1MEG) << SGI_PIIX4_BIOS_1M |
           FIELD_EX16(xbcs, PIIX4_F0_XBCS, BIOSCS_WP) << SGI_PIIX4_BIOS_WRITE;
}

static void bios_decode_set(SgiPiix4State *s, uint32_t val, bool force)
{
    uint32_t changed = force ? ~0u : s->bios_decode ^ val;

    s->bios_decode = val;
    for (int i = 0; i < SGI_PIIX4_BIOS_LINES; i++) {
        if (changed & BIT(i)) {
            qemu_set_irq(s->bios_irq[i], extract32(val, i, 1));
        }
    }
}

static void sgi_piix4_config_write(PCIDevice *dev, uint32_t addr,
                                   uint32_t val, int len)
{
    SgiPiix4State *s = SGI_PIIX4(dev);
    SgiPiix4Class *c = SGI_PIIX4_GET_CLASS(s);
    uint8_t *config = dev->config;
    uint16_t xbcs = pci_get_word(config + A_PIIX4_F0_XBCS);
    uint32_t gencfg = pci_get_long(config + A_PIIX4_F0_GENCFG);
    uint8_t rtccfg = config[A_PIIX4_F0_RTCCFG];

    c->parent_config_write(dev, addr, val, len);

    if (ranges_overlap(addr, len, A_PIIX4_F0_XBCS, 2)) {
        uint16_t now = pci_get_word(config + A_PIIX4_F0_XBCS);

        if (now & ~xbcs & XBCS_UNMODELLED) {
            qemu_log_mask(LOG_UNIMP, "sgi-piix4-isa: XBCS 0x%04x has no "
                          "effect\n", now & ~xbcs & XBCS_UNMODELLED);
        }
        bios_decode_set(s, bios_decode_of(now), false);
    }
    if (ranges_overlap(addr, len, A_PIIX4_F0_GENCFG, 4)) {
        uint32_t now = pci_get_long(config + A_PIIX4_F0_GENCFG);

        if (now & ~gencfg & GENCFG_UNMODELLED) {
            qemu_log_mask(LOG_UNIMP, "sgi-piix4-isa: GENCFG 0x%08x has no "
                          "effect\n", now & ~gencfg & GENCFG_UNMODELLED);
        }
    }
    if (ranges_overlap(addr, len, A_PIIX4_F0_RTCCFG, 1)) {
        rtc_enable(s, config[A_PIIX4_F0_RTCCFG] &
                      R_PIIX4_F0_RTCCFG_RTC_EN_MASK);
        if (config[A_PIIX4_F0_RTCCFG] & ~rtccfg & RTCCFG_LOCKS) {
            qemu_log_mask(LOG_UNIMP, "sgi-piix4-isa: RTCCFG lock bits have "
                          "no effect\n");
        }
        upper_enable(s, config[A_PIIX4_F0_RTCCFG] &
                        R_PIIX4_F0_RTCCFG_UPPER_EN_MASK);
    }
}

/*
 * Runs in the exit phase because the power management function, a separate
 * PCI device, resets in the hold phase and leaves most of its base registers.
 */
static void sgi_piix4_reset_exit(Object *obj, ResetType type)
{
    SgiPiix4State *s = SGI_PIIX4(obj);
    SgiPiix4Class *c = SGI_PIIX4_GET_CLASS(s);
    PCIDevice *dev = PCI_DEVICE(s);
    PCIDevice *pm = PCI_DEVICE(&s->parent_obj.pm);
    PCIDeviceClass *pmc = PCI_DEVICE_GET_CLASS(pm);

    if (c->parent_phases.exit) {
        c->parent_phases.exit(obj, type);
    }
    pci_set_long(dev->config + A_PIIX4_F0_GENCFG, 0);
    dev->config[A_PIIX4_F0_RTCCFG] = RTCCFG_RESET;
    upper_enable(s, false);
    rtc_enable(s, true);
    s->upper_index = 0;
    s->nmi_disabled = true;
    pmc->config_write(pm, A_PIIX4_F3_PMBA, R_PIIX4_F3_PMBA_RTE_MASK, 4);
    pmc->config_write(pm, A_PIIX4_F3_SMBBA, R_PIIX4_F3_SMBBA_RTE_MASK, 4);
    pmc->config_write(pm, A_PIIX4_F3_SMBHSTCFG, 0, 1);
    gpo_set(s, GPO_RESET, true);
    bios_decode_set(s,
                    bios_decode_of(pci_get_word(dev->config + A_PIIX4_F0_XBCS)),
                    true);
}

/* The board takes each IDE channel's interrupt, not the 8259. */
static void ide_forward(void *opaque, int n, int level)
{
    SgiPiix4State *s = opaque;

    qemu_set_irq(s->ide_irq[n], level);
}

static int sgi_piix4_post_load(void *opaque, int version_id)
{
    SgiPiix4State *s = opaque;

    upper_enable(s, s->upper_enabled);
    rtc_enable(s, s->rtc_enabled);
    gpo_set(s, s->gpo, true);
    bios_decode_set(s, s->bios_decode, true);
    if (s->blk && blk_pwrite(s->blk, 0, UPPER_RAM_SIZE, s->upper_ram, 0) < 0) {
        warn_report_once("sgi-piix4-isa: cannot write the clock RAM backing");
    }
    return 0;
}

/*
 * Registered apart from the stock function's state, so a load sees the
 * PCI configuration only after this section.
 */
static const VMStateDescription vmstate_sgi_piix4 = {
    .name = TYPE_SGI_PIIX4,
    .version_id = 1,
    .minimum_version_id = 1,
    .post_load = sgi_piix4_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(gpo, SgiPiix4State),
        VMSTATE_UINT32(bios_decode, SgiPiix4State),
        VMSTATE_BOOL(upper_enabled, SgiPiix4State),
        VMSTATE_BOOL(nmi_disabled, SgiPiix4State),
        VMSTATE_BOOL(rtc_enabled, SgiPiix4State),
        VMSTATE_UINT8(upper_index, SgiPiix4State),
        VMSTATE_UINT8_ARRAY(upper_ram, SgiPiix4State, UPPER_RAM_SIZE),
        VMSTATE_END_OF_LIST()
    }
};

static void sgi_piix4_realize(PCIDevice *dev, Error **errp)
{
    ERRP_GUARD();
    SgiPiix4State *s = SGI_PIIX4(dev);
    SgiPiix4Class *c = SGI_PIIX4_GET_CLASS(s);
    PIIXState *piix = &s->parent_obj;
    PCIDevice *pm;
    int64_t len;

    /* The power management function is ours: the stock one maps SMBBA wrong. */
    piix->has_acpi = false;
    /* The USB function is ours too: a reset must keep its frame list base. */
    piix->has_usb = false;
    if (s->blk) {
        len = blk_getlength(s->blk);
        if (len < UPPER_RAM_SIZE) {
            error_setg(errp, "%s: backing file is %" PRId64 " bytes, "
                       "need %d", TYPE_SGI_PIIX4, len, UPPER_RAM_SIZE);
            return;
        }
        if (blk_set_perm(s->blk, BLK_PERM_CONSISTENT_READ | BLK_PERM_WRITE,
                         BLK_PERM_ALL, errp) < 0 ||
            blk_pread(s->blk, 0, UPPER_RAM_SIZE, s->upper_ram, 0) < 0) {
            error_prepend(errp, "%s: cannot use the backing file: ",
                          TYPE_SGI_PIIX4);
            return;
        }
    }

    c->parent_realize(dev, errp);
    if (*errp) {
        return;
    }
    object_initialize_child(OBJECT(s), "uhci", &piix->uhci,
                            TYPE_SGI_PIIX4_USB);
    qdev_prop_set_int32(DEVICE(&piix->uhci), "addr", dev->devfn + 2);
    if (!qdev_realize(DEVICE(&piix->uhci), BUS(pci_get_bus(dev)), errp)) {
        return;
    }
    object_initialize_child(OBJECT(s), "pm", &piix->pm, TYPE_SGI_PIIX4_PM);
    qdev_prop_set_int32(DEVICE(&piix->pm), "addr", dev->devfn + 3);
    qdev_prop_set_bit(DEVICE(&piix->pm), "smm-enabled", piix->smm_enabled);
    if (!qdev_realize(DEVICE(&piix->pm), BUS(pci_get_bus(dev)), errp)) {
        return;
    }
    qdev_connect_gpio_out(DEVICE(&piix->pm), 0, piix->isa_irqs_in[9]);
    /* The SMBus block is 16 bytes (datasheet); the stock window is 64. */
    memory_region_set_size(&piix->pm.smb.io, 16);
    pm = PCI_DEVICE(&piix->pm);
    /* The BMIDE status wrapper stays in the path; only its output moves. */
    for (unsigned i = 0; i < SGI_PIIX4_IDE_CHANNELS; i++) {
        qemu_init_irq_child(OBJECT(s), "ide-fwd[*]", &s->ide_fwd[i],
                            ide_forward, s, i);
        piix->ide.bmdma[i].irq = &s->ide_fwd[i];
    }

    /* No public API places a register in the stock block, so check it fits. */
    assert(memory_region_size(&piix->pm.io) >= A_PIIX4_GPIREG + 8);
    memory_region_init_io(&s->gpio_io, OBJECT(s), &gpio_ops, s,
                          "sgi-piix4-gpio", 8);
    memory_region_add_subregion(&piix->pm.io, A_PIIX4_GPIREG, &s->gpio_io);
    memory_region_init_io(&s->upper_io, OBJECT(s), &upper_ops, s,
                          "sgi-piix4-rtc-upper", 2);
    memory_region_add_subregion(pci_address_space_io(dev), A_PIIX4_RTCEI,
                                &s->upper_io);
    upper_enable(s, false);
    memory_region_init_io(&s->nmi_io, OBJECT(s), &nmi_ops, s,
                          "sgi-piix4-nmi", 1);
    memory_region_add_subregion_overlap(pci_address_space_io(dev), A_PIIX4_RTCI,
                                        &s->nmi_io, 1);

    dev->wmask[A_PIIX4_F0_XBCS + 1] = XBCS_WMASK_HI;
    pci_set_long(dev->wmask + A_PIIX4_F0_GENCFG, GENCFG_WMASK);
    dev->wmask[A_PIIX4_F0_RTCCFG] = RTCCFG_WMASK;
    /* PMBA: bits 15:6 only; bit 0 stays at its reset value 1. */
    pm->wmask[A_PIIX4_F3_PMBA] = R_PIIX4_F3_PMBA_BASE_MASK & 0xff;
    pm->wmask[A_PIIX4_F3_PMBA + 2] = 0;
    pm->wmask[A_PIIX4_F3_PMBA + 3] = 0;
    /* SMBBA: bits 15:4 only; bit 0 stays at its reset value 1. */
    pm->wmask[A_PIIX4_F3_SMBBA] = R_PIIX4_F3_SMBBA_BASE_MASK & 0xff;
    pm->wmask[A_PIIX4_F3_SMBBA + 2] = 0;
    pm->wmask[A_PIIX4_F3_SMBBA + 3] = 0;

    vmstate_register_any(VMSTATE_IF(dev), &vmstate_sgi_piix4, s);
}

static void sgi_piix4_init(Object *obj)
{
    SgiPiix4State *s = SGI_PIIX4(obj);

    qdev_init_gpio_out_named(DEVICE(obj), s->gpo_irq, "gpo",
                             SGI_PIIX4_GPO_LINES);
    qdev_init_gpio_out_named(DEVICE(obj), s->bios_irq, "bios-decode",
                             SGI_PIIX4_BIOS_LINES);
    qdev_init_gpio_out_named(DEVICE(obj), s->ide_irq, "ide-irq",
                             SGI_PIIX4_IDE_CHANNELS);
    object_property_add_uint32_ptr(obj, "gpi-value", &s->gpi_value,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "bios-decode", &s->bios_decode,
                                   OBJ_PROP_FLAG_READ);
}

static const Property sgi_piix4_props[] = {
    DEFINE_PROP_DRIVE("drive", SgiPiix4State, blk),
};

static void sgi_piix4_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    PCIDeviceClass *k = PCI_DEVICE_CLASS(oc);
    SgiPiix4Class *c = SGI_PIIX4_CLASS(oc);

    c->parent_realize = k->realize;
    k->realize = sgi_piix4_realize;
    c->parent_config_write = k->config_write;
    k->config_write = sgi_piix4_config_write;
    resettable_class_set_parent_phases(RESETTABLE_CLASS(oc), NULL, NULL,
                                       sgi_piix4_reset_exit,
                                       &c->parent_phases);
    device_class_set_props(dc, sgi_piix4_props);
}

static const TypeInfo sgi_piix4_info = {
    .name = TYPE_SGI_PIIX4,
    .parent = TYPE_PIIX4_PCI_DEVICE,
    .instance_size = sizeof(SgiPiix4State),
    .instance_init = sgi_piix4_init,
    .class_size = sizeof(SgiPiix4Class),
    .class_init = sgi_piix4_class_init,
};

/*
 * The stock power management function keeps bits 15:6 of SMBBA, but the
 * register holds 15:4 and the PROM writes 0xfd0, so the window landed on the
 * Super I/O's ports at 0xfc0. Only the base calculation differs.
 */
static void (*parent_pm_realize)(PCIDevice *dev, Error **errp);
static PCIConfigWriteFunc *parent_pm_config_write;
static const VMStateDescription *parent_pm_vmsd;
static VMStateDescription sgi_pm_vmstate;

static void sgi_pm_fix_smbus(PIIX4PMState *pm)
{
    PCIDevice *d = PCI_DEVICE(pm);

    pm->smb_io_base = pci_get_long(d->config + A_PIIX4_F3_SMBBA) &
                      R_PIIX4_F3_SMBBA_BASE_MASK;
    memory_region_set_address(&pm->smb.io, pm->smb_io_base);
}

static void sgi_pm_config_write(PCIDevice *d, uint32_t address, uint32_t val,
                                int len)
{
    parent_pm_config_write(d, address, val, len);
    /* The stock code moves the window again on a write of SMBHSTCFG too. */
    sgi_pm_fix_smbus(PIIX4_PM(d));
}

static int sgi_pm_post_load(void *opaque, int version_id)
{
    int ret = parent_pm_vmsd->post_load(opaque, version_id);

    sgi_pm_fix_smbus(opaque);
    return ret;
}

static void sgi_pm_realize(PCIDevice *dev, Error **errp)
{
    ERRP_GUARD();

    parent_pm_realize(dev, errp);
    if (*errp) {
        return;
    }
    /* The specification update says INTPN is not implemented and reads 0. */
    dev->config[A_PIIX4_F3_INTPN] = 0;
}

static void sgi_pm_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    PCIDeviceClass *k = PCI_DEVICE_CLASS(oc);

    parent_pm_realize = k->realize;
    k->realize = sgi_pm_realize;
    parent_pm_config_write = k->config_write;
    k->config_write = sgi_pm_config_write;
    parent_pm_vmsd = dc->vmsd;
    sgi_pm_vmstate = *parent_pm_vmsd;
    sgi_pm_vmstate.post_load = sgi_pm_post_load;
    dc->vmsd = &sgi_pm_vmstate;
}

static const TypeInfo sgi_pm_info = {
    .name = TYPE_SGI_PIIX4_PM,
    .parent = TYPE_PIIX4_PM,
    .class_init = sgi_pm_class_init,
};

/*
 * The stock reset runs inside the register write, so wrap the BAR's write to
 * keep the frame list base NT's USB driver sets once (see the PIIX4 page).
 */
static const MemoryRegionOps *stock_uhci_ops;
static MemoryRegionOps sgi_uhci_ops;
static void (*parent_uhci_realize)(PCIDevice *dev, Error **errp);

static void sgi_uhci_write(void *opaque, hwaddr addr, uint64_t val,
                           unsigned size)
{
    UHCIState *s = opaque;
    uint32_t fl_base_addr = s->fl_base_addr;

    stock_uhci_ops->write(opaque, addr, val, size);
    if (addr == UHCI_USBCMD && (val & (UHCI_CMD_GRESET | UHCI_CMD_HCRESET))) {
        s->fl_base_addr = fl_base_addr;
    }
}

static void sgi_uhci_realize(PCIDevice *dev, Error **errp)
{
    ERRP_GUARD();
    UHCIState *s = UHCI(dev);

    parent_uhci_realize(dev, errp);
    if (*errp) {
        return;
    }
    if (!stock_uhci_ops) {
        stock_uhci_ops = s->io_bar.ops;
        sgi_uhci_ops = *stock_uhci_ops;
        sgi_uhci_ops.write = sgi_uhci_write;
    }
    s->io_bar.ops = &sgi_uhci_ops;
}

static void sgi_uhci_class_init(ObjectClass *oc, const void *data)
{
    PCIDeviceClass *k = PCI_DEVICE_CLASS(oc);

    parent_uhci_realize = k->realize;
    k->realize = sgi_uhci_realize;
}

static const TypeInfo sgi_uhci_info = {
    .name = TYPE_SGI_PIIX4_USB,
    .parent = TYPE_PIIX4_USB_UHCI,
    .class_init = sgi_uhci_class_init,
};

static void sgi_piix4_register_types(void)
{
    type_register_static(&sgi_piix4_info);
    type_register_static(&sgi_pm_info);
    type_register_static(&sgi_uhci_info);
}

type_init(sgi_piix4_register_types)

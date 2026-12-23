/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/*
 * The Indigo: -cpu R4000 builds the IP20 board (docs/system/mips/sgi/ip20.rst),
 * -cpu R3000A the IP12 board (ip12.rst, indigo-r3000.c).
 */
#include "qemu/osdep.h"
#include CONFIG_DEVICES
#include "qemu/cutils.h"
#include "qemu/datadir.h"
#include "qemu/log.h"
#include "qemu/error-report.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "block/block.h"
#include "system/block-backend.h"
#include "hw/audio/sgi-hal1.h"
#include "hw/core/boards.h"
#include "hw/core/clock.h"
#include "hw/core/hotplug.h"
#include "hw/core/loader.h"
#include "hw/core/irq.h"
#include "hw/core/or-irq.h"
#include "hw/core/qdev.h"
#include "hw/core/qdev-clock.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/sysbus.h"
#include "hw/display/sgi-gr2.h"
#include "hw/display/sgi-lg1.h"
#include "hw/input/sgi-kbd-mouse.h"
#include "hw/misc/sgi-hpc1.h"
#include "hw/misc/sgi-mc.h"
#include "hw/net/seeq8003.h"
#include "hw/scsi/wd33c93.h"
#include "system/address-spaces.h"
#include "system/qtest.h"
#include "system/reset.h"
#include "system/rtc.h"
#include "system/runstate.h"
#include "system/system.h"
#include "target/mips/cpu.h"
#include "hw/mips/sgi/indigo.h"
#include "hw/mips/sgi/sgi-board-cdrom.h"
#include "hw/mips/sgi/sgi-board-mac.h"
#include "hw/mips/sgi/sgi-graphics.h"
#include "hw/mips/sgi/sgi-machines.h"
#include "hw/mips/sgi/sgi-storage.h"
#include "net/net.h"
#include "net/util.h"

#define INDIGO_MC_BASE    0x1fa00000ULL
/* Where this board's PROM keeps the station address in the EEPROM. */
#define INDIGO_R4000_EADDR_OFFSET 250
/* The first 512 KiB of memory also answers at physical zero. */
#define INDIGO_RAM_ALIAS  (512 * KiB)
/* Writes logged for each GIO window before it goes quiet. */
#define INDIGO_GIO_LOG_CAP 64
/* The second and third HPC1 slots, empty on this model. */
#define INDIGO_HPC1_SECOND_BASE 0x1fb00000ULL
#define INDIGO_HPC1_THIRD_BASE  0x1f980000ULL
static const unsigned indigo_gio_int2_input[INDIGO_GIO_LINES] = { 0, 6, 15 };

/* An unclaimed read in the graphics window gives 0; a write is dropped. */
static uint64_t indigo_gio_zero_read(void *opaque, hwaddr addr, unsigned size)
{
    return 0;
}

static void indigo_gio_drop_write(void *opaque, hwaddr addr, uint64_t data,
                                  unsigned size)
{
    IndigoGioWindow *w = opaque;
    hwaddr at = w->base + addr;

    if (w->mc) {
        sgi_mc_gio_timeout(w->mc, at);
    }
    if (w->logged > INDIGO_GIO_LOG_CAP ||
        !g_hash_table_add(w->seen, GUINT_TO_POINTER((guint)(at >> 2)))) {
        return;
    }
    if (++w->logged > INDIGO_GIO_LOG_CAP) {
        qemu_log_mask(LOG_UNIMP, "indigo: further dropped writes to the "
                      "%s are not logged\n", w->what);
        return;
    }
    qemu_log_mask(LOG_UNIMP, "indigo: write of 0x%" PRIx64 " to the %s "
                  "at 0x%" HWADDR_PRIx " dropped\n", data, w->what, at);
}

/* An empty option slot times out: a read bus-errors, a write does not. */
static MemTxResult indigo_gio_empty_read(void *opaque, hwaddr addr,
                                         uint64_t *data, unsigned size,
                                         MemTxAttrs attrs)
{
    IndigoGioWindow *w = opaque;

    sgi_mc_gio_timeout(w->mc, w->base + addr);
    return MEMTX_ERROR;
}

static const MemoryRegionOps indigo_gio_window_ops = {
    .read = indigo_gio_zero_read,
    .write = indigo_gio_drop_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8 },
};

static const MemoryRegionOps indigo_gio_empty_ops = {
    .read_with_attrs = indigo_gio_empty_read,
    .write = indigo_gio_drop_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8 },
};

/* Below the boards and the HPC1 windows, which map over them. */
static void indigo_create_gio(IndigoMachineState *s, DeviceState *mc)
{
    MemoryRegion *system = get_system_memory();

    s->gfx_window = (IndigoGioWindow) {
        .what = "graphics window", .base = INDIGO_GFX_BASE,
        .seen = g_hash_table_new(NULL, NULL),
    };
    s->option_window = (IndigoGioWindow) {
        .what = "option slots", .base = INDIGO_OPTION_BASE,
        .mc = SGI_MC(mc),
        .seen = g_hash_table_new(NULL, NULL),
    };
    memory_region_init_io(&s->gio_graphics, OBJECT(s), &indigo_gio_window_ops,
                          &s->gfx_window, "indigo.gio-graphics",
                          INDIGO_GFX_SIZE);
    memory_region_add_subregion_overlap(system, INDIGO_GFX_BASE,
                                        &s->gio_graphics, -1000);
    memory_region_init_io(&s->gio_options, OBJECT(s), &indigo_gio_empty_ops,
                          &s->option_window, "indigo.gio-options",
                          INDIGO_OPTION_SIZE);
    memory_region_add_subregion_overlap(system, INDIGO_OPTION_BASE,
                                        &s->gio_options, -1000);
}

/* An HPC1 window at @base; an empty slot bus-errors, so software sees it. */
DeviceState *indigo_create_hpc1(MachineState *machine,
                                const char *name, hwaddr base,
                                bool present)
{
    DeviceState *hpc1 = qdev_new("sgi-hpc1");
    SysBusDevice *sbd = SYS_BUS_DEVICE(hpc1);

    qdev_prop_set_bit(hpc1, "present", present);
    object_property_add_child(OBJECT(machine), name, OBJECT(hpc1));
    sysbus_realize_and_unref(sbd, &error_fatal);
    sysbus_mmio_map_overlap(sbd, 0, base, -1);
    return hpc1;
}

/* A word the guest programmed into the EEPROM goes to the store at once. */
static void indigo_nvram_write(void *opaque, unsigned word, uint16_t value)
{
    uint8_t bytes[2] = { value >> 8, value };
    int ret = blk_pwrite(opaque, 2 * word, sizeof(bytes), bytes, 0);

    if (ret < 0) {
        error_report_once("indigo: cannot write nvram0: %s",
                          strerror(-ret));
    }
}

/* nvram0 is the EEPROM: read in whole, every programmed word written back. */
static BlockBackend *indigo_open_nvram(const char *node, DeviceState *hpc1)
{
    BlockDriverState *bs = bdrv_lookup_bs(node, node, &error_fatal);
    BlockBackend *blk;

    if (bdrv_is_read_only(bs)) {
        error_setg(&error_fatal, "indigo: nvram0 needs a writable node");
    }
    blk = blk_new(qemu_get_aio_context(),
                  BLK_PERM_CONSISTENT_READ | BLK_PERM_WRITE, BLK_PERM_ALL);
    if (blk_insert_bs(blk, bs, &error_fatal) < 0 ||
        blk_attach_dev(blk, hpc1) < 0) {
        error_setg(&error_fatal, "indigo: cannot attach nvram0");
    }
    return blk;
}

/* After an incoming migration the node is inactive: bind it on first run. */
static void indigo_nvram_late(void *opaque, bool running, RunState state)
{
    IndigoMachineState *s = opaque;

    if (running && !s->nvram) {
        s->nvram = indigo_open_nvram(sgi_storage_node(s->storage, "nvram0"),
                                     s->nvram_hpc1);
        sgi_hpc1_set_nvram_writer(s->nvram_hpc1, indigo_nvram_write, s->nvram);
        sgi_hpc1_flush_nvram(s->nvram_hpc1);
    }
}

void indigo_bind_nvram(IndigoMachineState *s, DeviceState *hpc1)
{
    const char *node = sgi_storage_node(s->storage, "nvram0");
    uint8_t image[256];
    int ret;

    if (!node) {
        return;
    }
    if (runstate_check(RUN_STATE_INMIGRATE)) {
        s->nvram_hpc1 = hpc1;
        qemu_add_vm_change_state_handler(indigo_nvram_late, s);
        return;
    }
    s->nvram = indigo_open_nvram(node, hpc1);
    ret = blk_pread(s->nvram, 0, sizeof(image), image, 0);
    if (ret < 0) {
        error_setg_errno(&error_fatal, -ret,
                         "indigo: cannot read nvram0");
    }
    sgi_hpc1_load_nvram(hpc1, image);
    sgi_hpc1_set_nvram_writer(hpc1, indigo_nvram_write, s->nvram);
}

/* An EEPROM that never held an address reads all zeros or all ones. */
static bool indigo_blank_address(const uint8_t *a)
{
    static const uint8_t zero[6], ones[6] = {
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff
    };

    return !memcmp(a, zero, 6) || !memcmp(a, ones, 6);
}

/* INT2 overlays the first HPC1's window. */
DeviceState *indigo_create_int2_device(MachineState *machine)
{
    DeviceState *int2 = qdev_new("sgi-int2");
    SysBusDevice *sbd = SYS_BUS_DEVICE(int2);

    object_property_add_child(OBJECT(machine), "int2", OBJECT(int2));
    sysbus_realize_and_unref(sbd, &error_fatal);
    sysbus_mmio_map(sbd, 0, INDIGO_INT2_BASE);
    return int2;
}

/* The MC forwards INT2's four outputs to IP2 to IP5; its own error is IP6. */
static DeviceState *indigo_create_int2(MachineState *machine, MIPSCPU *cpu,
                                       DeviceState *mc)
{
    DeviceState *int2 = indigo_create_int2_device(machine);
    SysBusDevice *sbd = SYS_BUS_DEVICE(int2);

    for (int i = 0; i < 4; i++) {
        sysbus_connect_irq(sbd, i, qdev_get_gpio_in(mc, i));
        qdev_connect_gpio_out(mc, i, cpu->env.irq[2 + i]);
    }
    qdev_connect_gpio_out(mc, SGI_MC_OUT_DMA_DONE, qdev_get_gpio_in(int2, 4));
    qdev_connect_gpio_out(mc, SGI_MC_OUT_BUS_ERROR, cpu->env.irq[6]);
    return int2;
}

/* Each GIO line is the OR of its slots' outputs; no board drives one yet. */
void indigo_create_gio_irqs(MachineState *machine, DeviceState *int2)
{
    for (int i = 0; i < INDIGO_GIO_LINES; i++) {
        g_autofree char *name = g_strdup_printf("gio-irq%d", i);
        DeviceState *gate = qdev_new(TYPE_OR_IRQ);

        qdev_prop_set_uint16(gate, "num-lines", INDIGO_GIO_SLOTS);
        object_property_add_child(OBJECT(machine), name, OBJECT(gate));
        qdev_realize_and_unref(gate, NULL, &error_fatal);
        qdev_connect_gpio_out(gate, 0,
                              qdev_get_gpio_in(int2, indigo_gio_int2_input[i]));
    }
}

/* -serial 0 is connector 1 (block 1, channel B), -serial 1 connector 2. */
void indigo_create_scc(MachineState *machine, DeviceState *int2)
{
    DeviceState *gate = qdev_new(TYPE_OR_IRQ);

    qdev_prop_set_uint16(gate, "num-lines", INDIGO_SCC_BLOCKS);
    object_property_add_child(OBJECT(machine), "scc-irq", OBJECT(gate));
    qdev_realize_and_unref(gate, NULL, &error_fatal);
    qdev_connect_gpio_out(gate, 0, qdev_get_gpio_in(int2, INDIGO_INT2_SERIAL));
    for (int i = 0; i < INDIGO_SCC_BLOCKS; i++) {
        g_autofree char *name = g_strdup_printf("scc%d", i);
        DeviceState *scc = qdev_new("z85c30");
        SysBusDevice *sbd = SYS_BUS_DEVICE(scc);

        if (i == 0) {
            sgi_kbd_mouse_attach(scc);
        } else if (i == 1) {
            qdev_prop_set_chr(scc, "chrB", serial_hd(0));
            qdev_prop_set_chr(scc, "chrA", serial_hd(1));
        }
        object_property_add_child(OBJECT(machine), name, OBJECT(scc));
        sysbus_realize_and_unref(sbd, &error_fatal);
        sysbus_mmio_map(sbd, 0, INDIGO_HPC1_BASE + INDIGO_SCC_OFFSET +
                                i * INDIGO_SCC_SIZE);
        sysbus_connect_irq(sbd, 0, qdev_get_gpio_in(gate, i));
    }
}

/* The real-time clock starts at -rtc and counts on the virtual clock. */
void indigo_create_rtc(MachineState *machine)
{
    DeviceState *rtc = qdev_new("dp8573a");
    struct tm tm;

    qemu_get_timedate(&tm, 0);
    qdev_prop_set_uint64(rtc, "base-time", mktimegm(&tm));
    object_property_add_child(OBJECT(machine), "rtc", OBJECT(rtc));
    sysbus_realize_and_unref(SYS_BUS_DEVICE(rtc), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(rtc), 0,
                    INDIGO_HPC1_BASE + INDIGO_RTC_OFFSET);
}

/* The first HPC1's DSP interrupt, INT2 local 1 bit 4. */
void indigo_wire_dsp(MachineState *machine, DeviceState *int2)
{
    Object *hpc1 = object_resolve_path_component(OBJECT(machine), "hpc1");

    sysbus_connect_irq(SYS_BUS_DEVICE(hpc1), SGI_HPC1_OUT_DSP_IRQ,
                       qdev_get_gpio_in(int2, INDIGO_INT2_DSP));
}

/* The DSP's audio block, unrealized: the board sets its properties first. */
DeviceState *indigo_audio_new(MachineState *machine)
{
    DeviceState *hpc1 = DEVICE(object_resolve_path_component(OBJECT(machine),
                                                             "hpc1"));
    DeviceState *audio = qdev_new(TYPE_SGI_HAL1);

    object_property_add_child(OBJECT(machine), "audio", OBJECT(audio));
    sgi_hal1_set_hpc1(SGI_HAL1(audio), hpc1);
    return audio;
}

void indigo_audio_realize(MachineState *machine, DeviceState *audio)
{
    DeviceState *hpc1 = DEVICE(object_resolve_path_component(OBJECT(machine),
                                                             "hpc1"));

    sysbus_realize_and_unref(SYS_BUS_DEVICE(audio), &error_fatal);
    sysbus_connect_irq(SYS_BUS_DEVICE(hpc1), SGI_HPC1_OUT_DSP_RESET,
                       qdev_get_gpio_in(audio, SGI_HAL1_GPIO_RESET));
    sysbus_connect_irq(SYS_BUS_DEVICE(hpc1), SGI_HPC1_OUT_DSP_WAKE,
                       qdev_get_gpio_in(audio, SGI_HAL1_GPIO_WAKE));
    sysbus_connect_irq(SYS_BUS_DEVICE(hpc1), SGI_HPC1_OUT_DSP_IRQA,
                       qdev_get_gpio_in(audio, SGI_HAL1_GPIO_IRQA));
}

/* The SCSI controller over the first HPC1's window; INT2 local 0 bit 2. */
void indigo_create_scsi(MachineState *machine, DeviceState *int2)
{
    DeviceState *hpc1 = DEVICE(object_resolve_path_component(OBJECT(machine),
                                                             "hpc1"));
    DeviceState *chip = qdev_new(TYPE_WD33C93);
    SysBusDevice *sbd = SYS_BUS_DEVICE(chip);

    object_property_add_child(OBJECT(machine), "scsi", OBJECT(chip));
    sysbus_realize_and_unref(sbd, &error_fatal);
    sysbus_mmio_map(sbd, 0, INDIGO_HPC1_BASE + INDIGO_SCSI_OFFSET);
    sysbus_connect_irq(sbd, 0, qdev_get_gpio_in(int2, INDIGO_INT2_SCSI));
    sysbus_connect_irq(SYS_BUS_DEVICE(hpc1), SGI_HPC1_OUT_SCSI_RESET,
                       qdev_get_gpio_in(chip, WD33C93_GPIO_RESET));
    sysbus_connect_irq(SYS_BUS_DEVICE(hpc1), SGI_HPC1_OUT_SCSI_DMA_RUN,
                       qdev_get_gpio_in(chip, WD33C93_GPIO_DMA_RUN));
    wd33c93_set_dma(WD33C93(chip), sgi_hpc1_scsi_dma, hpc1);
}

/* The station address in the EEPROM's big-endian words from byte @offset. */
static void indigo_eaddr_get(DeviceState *hpc1, unsigned offset, uint8_t mac[6])
{
    for (unsigned i = 0; i < 3; i++) {
        uint16_t word = sgi_hpc1_nvram_word(hpc1, offset / 2 + i);

        mac[2 * i] = word >> 8;
        mac[2 * i + 1] = word;
    }
}

static void indigo_eaddr_set(DeviceState *hpc1, unsigned offset,
                             const uint8_t mac[6])
{
    for (unsigned i = 0; i < 3; i++) {
        sgi_hpc1_set_nvram_word(hpc1, offset / 2 + i,
                                lduw_be_p(mac + 2 * i));
    }
}

/* The station address goes in the EEPROM where the PROM reads it. */
void indigo_create_enet(MachineState *machine, DeviceState *int2,
                        unsigned eaddr_offset)
{
    IndigoMachineState *s = (IndigoMachineState *)machine;
    DeviceState *hpc1 = DEVICE(object_resolve_path_component(OBJECT(machine),
                                                             "hpc1"));
    DeviceState *nic = qdev_new(TYPE_SEEQ8003);
    SysBusDevice *sbd = SYS_BUS_DEVICE(nic);
    g_autofree char *text = sgi_board_mac(s->mac, &s->identity.id, 0,
                                          &error_fatal);
    NICInfo *nd = qemu_find_nic_info(TYPE_SEEQ8003, true, NULL);
    MACAddr address;
    uint8_t stored[6];
    bool seed = true;

    net_parse_macaddr(address.a, text);
    if (s->nvram) {
        indigo_eaddr_get(hpc1, eaddr_offset, stored);
        if (!indigo_blank_address(stored)) {
            /* The store's address stands: the PROM does not change it. */
            if (s->mac && memcmp(stored, address.a, sizeof(stored))) {
                error_setg(&error_fatal, "indigo: mac=%s conflicts "
                           "with the station address %02x:%02x:%02x:%02x:"
                           "%02x:%02x that nvram0 holds; drop mac= or use "
                           "a new store", text, stored[0], stored[1],
                           stored[2], stored[3], stored[4], stored[5]);
            }
            memcpy(address.a, stored, sizeof(stored));
            g_free(s->mac);
            s->mac = g_strdup_printf("%02x:%02x:%02x:%02x:%02x:%02x",
                                     stored[0], stored[1], stored[2],
                                     stored[3], stored[4], stored[5]);
            g_free(text);
            text = g_strdup(s->mac);
            seed = false;
        }
    }
    if (nd && !nd->mac_generated &&
        memcmp(nd->macaddr.a, address.a, sizeof(address.a))) {
        error_setg(&error_fatal, "indigo: -nic mac= conflicts with the "
                   "machine's address %s; set the machine's mac= instead",
                   text);
    }
    qemu_configure_nic_device(nic, true, NULL);
    qdev_prop_set_macaddr(nic, "mac", address.a);
    object_property_add_child(OBJECT(machine), "enet", OBJECT(nic));
    sysbus_realize_and_unref(sbd, &error_fatal);
    sysbus_mmio_map(sbd, 0, INDIGO_HPC1_BASE + INDIGO_ENET_OFFSET);
    seeq8003_set_hpc1(SEEQ8003(nic), hpc1);
    sysbus_connect_irq(SYS_BUS_DEVICE(hpc1), SGI_HPC1_OUT_ENET_RESET,
                       qdev_get_gpio_in(nic, SEEQ8003_GPIO_RESET));
    sysbus_connect_irq(SYS_BUS_DEVICE(hpc1), SGI_HPC1_OUT_ENET_TX_RUN,
                       qdev_get_gpio_in(nic, SEEQ8003_GPIO_TX_RUN));
    sysbus_connect_irq(SYS_BUS_DEVICE(hpc1), SGI_HPC1_OUT_ENET_IRQ,
                       qdev_get_gpio_in(int2, INDIGO_INT2_ENET));
    if (seed) {
        indigo_eaddr_set(hpc1, eaddr_offset, address.a);
    }
}

void indigo_cpu_reset(void *opaque)
{
    cpu_reset(CPU(opaque));
}

/* The graphics reset line goes to every graphics board plugged in. */
void indigo_gfx_reset(void *opaque, int n, int level)
{
    IndigoMachineState *s = opaque;

    if (s->gr2) {
        qemu_set_irq(qdev_get_gpio_in(s->gr2, 0), level);
    }

    for (unsigned i = 0; i < INDIGO_LG1_HEADS; i++) {
        if (s->lg1[i]) {
            qemu_set_irq(qdev_get_gpio_in(s->lg1[i], 0), level);
        }
    }
}

/* A warm restart or system init written to the controller. */
static void indigo_reset_request(void *opaque, int n, int level)
{
    if (level) {
        qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
    }
}

/* IRIX takes the host id from the last four bytes of the station address. */
static bool indigo_hostids(Object *obj, GArray *ids, Error **errp)
{
    IndigoMachineState *s = (IndigoMachineState *)obj;
    g_autofree char *text = sgi_board_mac(s->mac, &s->identity.id, 0, errp);
    uint8_t mac[6];
    uint32_t id;

    if (!text || net_parse_macaddr(mac, text) < 0) {
        return false;
    }
    id = sgi_board_hostid_from_mac(mac);
    g_array_append_val(ids, id);
    return true;
}

/* A graphics board is a -device, checked against the catalogue's slots. */
static const HotplugHandler *indigo_get_hotplug_handler(MachineState *machine,
                                                        DeviceState *dev)
{
    return object_dynamic_cast(OBJECT(dev), TYPE_SGI_LG1) ||
           object_dynamic_cast(OBJECT(dev), TYPE_SGI_GR2) ||
           object_dynamic_cast(OBJECT(dev), INDIGO_MC_GDMA_TEST) ?
           HOTPLUG_HANDLER(machine) : NULL;
}

/* The Express decodes the whole window, so it takes no Entry board with it. */
static bool indigo_window_free(IndigoMachineState *s, bool express,
                               Error **errp)
{
    if (express && (s->gr2 || s->lg1[0] || s->lg1[1])) {
        error_setg(errp, "indigo: the Express board fills the graphics "
                   "window, which already holds another graphics board");
        return false;
    }
    if (!express && s->gr2) {
        error_setg(errp, "indigo: the graphics window holds an Express "
                   "board, which leaves no room for an Entry board");
        return false;
    }
    return true;
}

static void indigo_pre_plug(const HotplugHandler *hotplug_dev,
                            DeviceState *dev, Error **errp)
{
    IndigoMachineState *s = (IndigoMachineState *)hotplug_dev;
    bool express = object_dynamic_cast(OBJECT(dev), TYPE_SGI_GR2);

    if (object_dynamic_cast(OBJECT(dev), INDIGO_MC_GDMA_TEST)) {
        /* Only the IP20 board allowed this test device outside qtest. */
        if (s->board == INDIGO_BOARD_IP12 && !qtest_enabled()) {
            error_setg(errp, "indigo: %s is a qtest device on the -cpu R3000A "
                       "board", INDIGO_MC_GDMA_TEST);
        }
        return;
    }
    SGIModelGraphicsFamilyKind family = express ?
        SGI_MODEL_GRAPHICS_FAMILY_KIND_GR2 : SGI_MODEL_GRAPHICS_FAMILY_KIND_LG1;
    const SGIModelGraphicsSlot *slot;
    g_autofree char *name = object_property_get_str(OBJECT(dev), "slot",
                                                    &error_abort);

    if (!indigo_window_free(s, express, errp)) {
        return;
    }
    /* Without slot=, an Express board takes head-0, an Entry the first free. */
    if (!*name && express) {
        g_free(name);
        name = g_strdup("head-0");
        object_property_set_str(OBJECT(dev), "slot", name, &error_abort);
    } else if (!*name) {
        unsigned head = 0;

        while (head < INDIGO_LG1_HEADS && s->lg1[head]) {
            head++;
        }
        if (head == INDIGO_LG1_HEADS) {
            error_setg(errp, "indigo: the graphics window takes at most %d "
                       "Entry boards", INDIGO_LG1_HEADS);
            return;
        }
        g_free(name);
        name = g_strdup_printf("head-%u", head);
        object_property_set_str(OBJECT(dev), "slot", name, &error_abort);
    }
    if (!sgi_graphics_pipes_pre_plug(&s->pipes, dev, errp)) {
        return;
    }
    slot = sgi_graphics_pipe_slot(s->pipes.graphics, dev, family);
    if (s->lg1[sgi_graphics_slot_position(s->pipes.graphics, slot->name)]) {
        error_setg(errp, "indigo: graphics slot %s already holds an Entry "
                   "board", slot->name);
    }
}

/* The Express board's FIFO is GIO line 0 and its retrace line 2. */
static void indigo_plug_express(IndigoMachineState *s, DeviceState *dev,
                                Error **errp)
{
#ifdef CONFIG_SGI_GR2
    /* Register first: a refusal leaves nothing mapped or wired to undo. */
    if (!sgi_gr2_gdma_register(dev, INDIGO_GFX_BASE)) {
        error_setg(errp, "indigo: no graphics DMA window for the Express "
                   "board");
        return;
    }
#endif
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, INDIGO_GFX_BASE);
    for (int i = 0; i < 2; i++) {
        g_autofree char *name = g_strdup_printf("gio-irq%d", i * 2);
        Object *gate = object_resolve_path_component(OBJECT(s), name);

        sysbus_connect_irq(SYS_BUS_DEVICE(dev), i,
                           qdev_get_gpio_in(DEVICE(gate), 0));
    }
    sysbus_connect_irq(SYS_BUS_DEVICE(dev), 2,
                       qdev_get_gpio_in(DEVICE(object_resolve_path_component(
                           OBJECT(s), "int2")), INDIGO_INT2_RETRACE_STATUS));
    sgi_graphics_pipes_plug(&s->pipes, dev);
    s->gr2 = dev;
}

static void indigo_plug(const HotplugHandler *hotplug_dev, DeviceState *dev,
                        Error **errp)
{
    IndigoMachineState *s = (IndigoMachineState *)hotplug_dev;
    const SGIModelGraphicsSlot *slot;
    int head;
    uint64_t base;

    if (object_dynamic_cast(OBJECT(dev), TYPE_SGI_GR2)) {
        indigo_plug_express(s, dev, errp);
        return;
    }
    slot = sgi_graphics_pipe_slot(s->pipes.graphics, dev,
                                  SGI_MODEL_GRAPHICS_FAMILY_KIND_LG1);
    head = sgi_graphics_slot_position(s->pipes.graphics, slot->name);
    base = INDIGO_LG1_BASE + head * INDIGO_LG1_SIZE;

    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, base);
    /* FIFO is GIO line 0, retrace line 2; one gate input per head. */
    for (int i = 0; i < 2; i++) {
        g_autofree char *name = g_strdup_printf("gio-irq%d", i * 2);
        Object *gate = object_resolve_path_component(OBJECT(s), name);

        sysbus_connect_irq(SYS_BUS_DEVICE(dev), i,
                           qdev_get_gpio_in(DEVICE(gate), head));
    }
    if (!sgi_lg1_gdma_register(dev, base, INDIGO_LG1_SIZE)) {
        error_setg(errp, "indigo: no graphics DMA window for the Entry board");
        return;
    }
    sgi_graphics_pipes_plug(&s->pipes, dev);
    s->lg1[head] = dev;
}

static void indigo_instance_finalize(Object *obj)
{
    IndigoMachineState *s = (IndigoMachineState *)obj;

    sgi_graphics_pipes_cleanup(&s->pipes);
    g_free(s->mac);
    sgi_machine_build_free(s->build);
    sgi_selection_cleanup(&s->selection);
    g_free(s->identity.serial);
    g_free(s->identity.hostid);
    if (s->storage) {
        g_hash_table_destroy(s->storage);
    }
}

void indigo_load_prom(IndigoMachineState *s, uint64_t size)
{
    MachineState *machine = MACHINE(s);
    const char *name = MACHINE_GET_CLASS(machine)->name;
    g_autofree char *path = NULL;
    int64_t length;

    if (!machine->firmware) {
        error_setg(&error_fatal, "%s: no boot PROM: pass -bios", name);
    }
    path = qemu_find_file(QEMU_FILE_TYPE_BIOS, machine->firmware);
    if (!path) {
        error_setg(&error_fatal, "%s: cannot find the boot PROM '%s'", name,
                   machine->firmware);
    }
    length = get_image_size(path, &error_fatal);
    if (length != size) {
        error_setg(&error_fatal, "%s: the boot PROM must be %" PRIu64
                   " bytes, '%s' is %" PRId64, name, size, machine->firmware,
                   length);
    }
    memory_region_init_rom(&s->prom, NULL, "indigo.prom", size,
                           &error_fatal);
    if (load_image_mr(path, &s->prom) != size) {
        error_setg(&error_fatal, "%s: cannot read the boot PROM '%s'", name,
                   path);
    }
    memory_region_add_subregion(get_system_memory(), INDIGO_PROM_BASE,
                                &s->prom);
}

void indigo_check_launch(MachineState *machine)
{
    IndigoMachineState *s = (IndigoMachineState *)machine;
    const SGIModelNode *node = s->build->record->nodes->value;
    const char *name = MACHINE_GET_CLASS(machine)->name;
    uint64List *accepted;

    if (machine->kernel_filename) {
        error_setg(&error_fatal, "%s does not support -kernel: boot through "
                   "the PROM", name);
    }
    sgi_board_identity_resolve(&s->identity, SGI_BOARD_FAMILY_ADDRESS, s->mac,
                               &error_fatal);
    sgi_storage_check(s->storage, name, s->build, &error_fatal);
    for (accepted = node->accepted_memory_mib; accepted;
         accepted = accepted->next) {
        if (accepted->value * MiB == machine->ram_size) {
            break;
        }
    }
    if (!accepted) {
        g_autoptr(GString) sizes = g_string_new(NULL);

        for (accepted = node->accepted_memory_mib; accepted;
             accepted = accepted->next) {
            g_string_append_printf(sizes, "%s%" PRIu64,
                                   sizes->len ? ", " : "", accepted->value);
        }
        error_setg(&error_fatal, "%s: memory must be one of %s MiB", name,
                   sizes->str);
    }
}

static void indigo_ip20_init(MachineState *machine)
{
    IndigoMachineState *s = (IndigoMachineState *)machine;
    const SGIModelTopology *t = s->build->record;
    const SGIModelNode *node = t->nodes->value;
    const SGIModelProcessor *processor = node->cpu_slots->value->assembly;
    MemoryRegion *system = get_system_memory();
    DeviceState *cpu_dev;
    MIPSCPU *cpu;
    Clock *cpuclk;
    DeviceState *mc;
    DeviceState *int2;

    if (s->aud1_set) {
        error_setg(&error_fatal, "indigo: aud1 is the IP12 board's setting: "
                   "give -cpu R3000A to build that board");
    }
    indigo_check_launch(machine);
    indigo_load_prom(s, node->flash->size);
    sgi_graphics_pipes_init(&s->pipes, MACHINE_GET_CLASS(s)->name, t, false,
                            &error_fatal);

    cpuclk = clock_new(OBJECT(machine), "cpu-refclk");
    clock_set_hz(cpuclk, processor->clock_hz);
    /* The board's R4000SC has a secondary cache; IRIX 5.3 tests Config.SC. */
    cpu_dev = qdev_new(machine->cpu_type);
    qdev_connect_clock_in(cpu_dev, "clk-in", cpuclk);
    object_property_set_bool(OBJECT(cpu_dev), "big-endian", true,
                             &error_fatal);
    object_property_set_bool(OBJECT(cpu_dev), "r4000-sc", true, &error_fatal);
    /* Branch, delay slot and the two instructions a taken branch kills. */
    qdev_prop_set_uint32(cpu_dev, "self-loop-cycles", 4);
    qdev_realize(cpu_dev, NULL, &error_fatal);
    cpu = MIPS_CPU(cpu_dev);
    cpu_mips_irq_init_cpu(cpu);
    cpu_mips_clock_init(cpu);
    qemu_register_reset(indigo_cpu_reset, cpu);

    /* The memory controller maps the RAM at 0x08000000 from its bank words. */
    mc = qdev_new(TYPE_SGI_MC);
    qdev_prop_set_uint32(mc, "bank0-mib", machine->ram_size / MiB);
    sgi_mc_set_ram(SGI_MC(mc), machine->ram);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(mc), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(mc), 0, INDIGO_MC_BASE);
    qdev_connect_gpio_out(mc, SGI_MC_OUT_RESET_REQUEST,
                          qemu_allocate_irq(indigo_reset_request, NULL, 0));
    qdev_connect_gpio_out(mc, SGI_MC_OUT_GFX_RESET,
                          qemu_allocate_irq(indigo_gfx_reset, s, 0));
    memory_region_init_alias(&s->ram_alias, OBJECT(machine),
                             "indigo.ram-alias", machine->ram, 0,
                             INDIGO_RAM_ALIAS);
    memory_region_add_subregion(system, 0, &s->ram_alias);

    indigo_create_gio(s, mc);
    indigo_bind_nvram(s, indigo_create_hpc1(machine, "hpc1", INDIGO_HPC1_BASE,
                                            true));
    indigo_create_hpc1(machine, "hpc1-second", INDIGO_HPC1_SECOND_BASE,
                       false);
    indigo_create_hpc1(machine, "hpc1-third", INDIGO_HPC1_THIRD_BASE, false);
    int2 = indigo_create_int2(machine, cpu, mc);
    indigo_create_gio_irqs(machine, int2);
    indigo_create_scc(machine, int2);
    indigo_create_rtc(machine);
    indigo_wire_dsp(machine, int2);
    /* The DSP core stays off unless dsp-core asks for it. */
    indigo_audio_realize(machine, indigo_audio_new(machine));
    indigo_create_scsi(machine, int2);
    indigo_create_enet(machine, int2, INDIGO_R4000_EADDR_OFFSET);
}

static void indigo_init(MachineState *machine)
{
    IndigoMachineState *s = (IndigoMachineState *)machine;
    const SGIProcessorList *p = sgi_machine_describe(
        sgi_machine_entry(MACHINE_GET_CLASS(machine)->name))->processors;
    g_autofree char *cpu = cpu_model_from_type(machine->cpu_type);

    /* The two boards take different CPUs, so -cpu names one as well. */
    for (; p && !s->selection.processor; p = p->next) {
        if (g_str_equal(p->value->cpu_type, cpu)) {
            s->selection.processor = g_strdup(p->value->id);
        }
    }
    s->build = sgi_selection_build(&s->selection, machine, &error_fatal);
    sgi_selection_check_cpu(s->build, machine, &error_fatal);
    s->board = s->build->record->generation == SGI_MODEL_GENERATION_IP12 ?
               INDIGO_BOARD_IP12 : INDIGO_BOARD_IP20;
    if (s->board == INDIGO_BOARD_IP12) {
        indigo_r3000_init(machine);
    } else {
        indigo_ip20_init(machine);
    }
}

static bool indigo_get_aud1(Object *obj, Error **errp)
{
    return ((IndigoMachineState *)obj)->aud1;
}

static void indigo_set_aud1(Object *obj, bool value, Error **errp)
{
    IndigoMachineState *s = (IndigoMachineState *)obj;

    s->aud1 = value;
    s->aud1_set = true;
}

static void indigo_machine_plug(const HotplugHandler *hotplug_dev,
                                DeviceState *dev, Error **errp)
{
    ERRP_GUARD();
    IndigoMachineState *s = (IndigoMachineState *)hotplug_dev;

    if (!object_dynamic_cast(OBJECT(dev), TYPE_SGI_LG1) &&
        !object_dynamic_cast(OBJECT(dev), TYPE_SGI_GR2)) {
        return;
    }
    indigo_plug(hotplug_dev, dev, errp);
    if (!*errp && s->board == INDIGO_BOARD_IP12) {
        indigo_r3000_plugged(s);
    }
}

static const char *indigo_get_default_cpu_type(const MachineState *ms)
{
    return sgi_selection_cpu_type(&((IndigoMachineState *)ms)->selection,
                                  MACHINE_GET_CLASS(ms));
}

static void indigo_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);
    HotplugHandlerClass *hc = HOTPLUG_HANDLER_CLASS(oc);

    sgi_selection_class_init(oc, offsetof(IndigoMachineState, selection),
                             MIPS_CPU_TYPE_SUFFIX);
    mc->get_default_cpu_type = indigo_get_default_cpu_type;
    /* -m is read before the board is known, so the boards must agree. */
    mc->default_ram_size =
        sgi_model_ram(sgi_model_find_topology("indigo-ip20"));
    g_assert(mc->default_ram_size ==
             sgi_model_ram(sgi_model_find_topology("indigo-ip12")));
    mc->default_ram_id = "indigo.ram";
    sgi_board_mac_class_add_property(oc, offsetof(IndigoMachineState, mac),
        "Station address of the Ethernet controller, kept with the identity inputs");
    sgi_board_identity_class_add_properties(oc,
        offsetof(IndigoMachineState, identity), indigo_hostids);
    /* The catalogue's one writable store, the HPC1's serial EEPROM. */
    sgi_storage_class_add_machine(oc, offsetof(IndigoMachineState, storage),
                                  INDIGO_PRODUCT);
    object_class_property_add_bool(oc, "aud1", indigo_get_aud1,
                                   indigo_set_aud1);
    object_class_property_set_description(oc, "aud1",
        "IP12 board only: fit the AUD1 audio gate array, "
        "revision 10, in place of the HAL1, revision 3");
    sgi_board_cdrom_class_init(mc);
    mc->no_serial = true;
    mc->no_parallel = true;
    mc->no_floppy = true;
    mc->no_cdrom = true;
    mc->init = indigo_init;
    mc->get_hotplug_handler = indigo_get_hotplug_handler;
    hc->pre_plug = indigo_pre_plug;
    hc->plug = indigo_machine_plug;
    machine_class_allow_dynamic_sysbus_dev(mc, TYPE_SGI_LG1);
    machine_class_allow_dynamic_sysbus_dev(mc, TYPE_SGI_GR2);
    machine_class_allow_dynamic_sysbus_dev(mc, INDIGO_MC_GDMA_TEST);
}

static const TypeInfo indigo_machine_types[] = {
    {
        .name = MACHINE_TYPE_NAME(INDIGO_PRODUCT),
        .parent = TYPE_MACHINE,
        .instance_size = sizeof(IndigoMachineState),
        .instance_finalize = indigo_instance_finalize,
        .class_init = indigo_class_init,
        .interfaces = (const InterfaceInfo[]) {
            { TYPE_HOTPLUG_HANDLER },
            { }
        },
    },
};

DEFINE_TYPES(indigo_machine_types)

/*
 * SPDX-License-Identifier: BSD-3-Clause
 * SGI Visual Workstation 320 and 540.
 *
 * See docs/system/i386/sgi/visual-workstation.rst. IEEE 1394 has registers
 * only; video in and out add a field timer and interrupts.
 */

#include "qemu/osdep.h"
#include "qemu/accel.h"
#include "qemu/log.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "hw/core/boards.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/audio/pcspk.h"
#include "accel/tcg/cpu-loop.h"
#include "hw/i386/apic_internal.h"
#include "hw/i386/pc.h"
#include "hw/i386/x86.h"
#include "hw/core/registerfields.h"
#include "hw/ide/pci.h"
#include "hw/input/i8042.h"
#include "hw/pci/pci_bus.h"
#include "hw/pci/pci_device.h"
#include "hw/southbridge/piix.h"
#include "hw/timer/i8254.h"
#include "migration/vmstate.h"
#include "net/net.h"
#include "system/address-spaces.h"
#include "system/blockdev.h"
#include "system/kvm.h"
#include "system/qtest.h"
#include "qapi/visitor.h"
#include "system/reset.h"
#include "system/system.h"
#include "qemu/datadir.h"
#include "cpu.h"
#include "kvm/kvm_i386.h"
#include "pc87307.h"
#include "sgi-piix4.h"
#include "sgi-piix4-regs.h"
#include "sgi-arsenic.h"
#include "sgi-i82557.h"
#include "sgi-cobalt.h"
#include "cobalt.h"
#include "sgi-cobalt-engine.h"
#include "sgi-lithium.h"
#include "lithium.h"
#include "sgi-video-io.h"
#include "sgi-jack.h"
#include "sgi-ieee1394.h"
#include "visws-io-trace.h"
#include "visws-tpr.h"
#include "sgi-visws-flash.h"

#define TYPE_VISWS_MACHINE MACHINE_TYPE_NAME("visws")
OBJECT_DECLARE_TYPE(VisWSState, VisWSClass, VISWS_MACHINE)

#define FLASH_BASE 0xfff80000
#define FLASH_SIZE (512 * KiB)
#define ENV_OFFSET 0x7a000
#define ENV_SIZE 0x2000
#define ENV_TRAILER 0x1fe8
#define RAM_STEP (128 * MiB)
#define PIIX4_DEVFN PCI_DEVFN(4, 0)
#define ETHERNET_DEVFN PCI_DEVFN(3, 0)
#define BOARD_REVISION 0x11
#define APIC_ICR_LOW 0x300
#define APIC_ICR_HIGH 0x310
/* Turns an INIT waits for a started processor to halt before it goes anyway. */
#define INIT_YIELDS 4

#define ENTRY_IDE_SECONDARY 2
#define ENTRY_IDE_PRIMARY 4
#define ENTRY_8259 12

struct VisWSClass {
    X86MachineClass parent;

    unsigned board_type;
    uint64_t max_ram;
    bool secondary_ide;
};

struct VisWSState {
    X86MachineState parent;

    MemoryRegion unassigned;
    MemoryRegion flash_top;
    MemoryRegion flash_lower;
    MemoryRegion flash_extended;
    MemoryRegion icr;
    MemoryRegion *apic_io;
    unsigned init_yields;
    MemoryRegion apic_page;
    MemoryRegion apic_leaf;
    MemoryRegion io_lower;
    MemoryRegion vapic_alias;

    char *io_trace_path;
    bool io_trace_apertures;
    bool sd1100;
    bool tpr_patching;
    bool auto_continue;
    MC146818RtcState *rtc;
    VisWSTPR *tpr;
    VisWSIOTrace *io_trace;
};

/* Memory nothing claims reads as ones and drops writes. */
static uint64_t unassigned_read(void *opaque, hwaddr addr, unsigned size)
{
    VisWSState *s = opaque;
    uint64_t val = MAKE_64BIT_MASK(0, size * 8);

    qemu_log_mask(LOG_UNIMP, "visws: read of %u bytes at unclaimed "
                  "0x%" HWADDR_PRIx "\n", size, addr);
    visws_io_trace_unclaimed(s->io_trace, addr, size, val, false);
    return val;
}

static void unassigned_write(void *opaque, hwaddr addr, uint64_t val,
                             unsigned size)
{
    VisWSState *s = opaque;

    qemu_log_mask(LOG_UNIMP, "visws: write of %u bytes at unclaimed "
                  "0x%" HWADDR_PRIx "\n", size, addr);
    visws_io_trace_unclaimed(s->io_trace, addr, size, val, true);
}

/*
 * On one TCG thread a start-up IPI does not end the sender's turn, so the
 * woken processor waits for a kick while the sender's bounded wait runs out.
 * An INIT is held back the same way while a started processor is not done.
 */
static uint64_t icr_read(void *opaque, hwaddr addr, unsigned size)
{
    VisWSState *s = opaque;
    uint64_t val = 0;

    memory_region_dispatch_read(s->apic_io, APIC_ICR_LOW + addr, &val,
                                size_memop(size), MEMTXATTRS_UNSPECIFIED);
    return val;
}

/* Is a processor this INIT reaches still inside the start-up it was sent? */
static bool init_hits_startup(VisWSState *s, uint32_t icr_low)
{
    uint64_t high = 0;
    bool broadcast = extract32(icr_low, 18, 2) != 0 ||
                     extract32(icr_low, 11, 1);
    CPUState *cs;

    memory_region_dispatch_read(s->apic_io, APIC_ICR_HIGH, &high, MO_32,
                                MEMTXATTRS_UNSPECIFIED);
    CPU_FOREACH(cs) {
        APICCommonState *a = APIC_COMMON(X86_CPU(cs)->apic_state);

        if (cs == current_cpu || cpu_test_interrupt(cs, CPU_INTERRUPT_INIT) ||
            (!broadcast && a->id != extract32(high, 24, 8))) {
            continue;
        }
        if (!a->wait_for_sipi && !cs->halted) {
            return true;
        }
    }
    return false;
}

static void icr_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    VisWSState *s = opaque;

    if (current_cpu && size == 4 && !addr &&
        extract32(val, 8, 3) == APIC_DM_INIT) {
        if (tcg_enabled() && !qemu_tcg_mttcg_enabled() &&
            init_hits_startup(s, val)) {
            if (s->init_yields < INIT_YIELDS) {
                s->init_yields++;
                cpu_exit(current_cpu);
                cpu_loop_exit_restore(current_cpu, current_cpu->mem_io_pc);
            }
            qemu_log_mask(LOG_UNIMP, "visws: INIT sent to a processor still "
                          "in its start-up after %u turns\n", INIT_YIELDS);
        }
        s->init_yields = 0;
    }
    memory_region_dispatch_write(s->apic_io, APIC_ICR_LOW + addr, val,
                                 size_memop(size), MEMTXATTRS_UNSPECIFIED);
    if (current_cpu && size == 4 && !addr &&
        extract32(val, 8, 3) == APIC_DM_SIPI) {
        cpu_exit(current_cpu);
    }
}

static const MemoryRegionOps icr_ops = {
    .read = icr_read,
    .write = icr_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
    .impl = { .min_access_size = 1, .max_access_size = 4 },
};

/* The whole APIC page, for the access log; the ICR overlay sits inside it. */
static uint64_t apic_page_read(void *opaque, hwaddr addr, unsigned size)
{
    uint64_t val = 0;

    memory_region_dispatch_read(opaque, addr, &val, size_memop(size),
                                MEMTXATTRS_UNSPECIFIED);
    return val;
}

static void apic_page_write(void *opaque, hwaddr addr, uint64_t val,
                            unsigned size)
{
    memory_region_dispatch_write(opaque, addr, val, size_memop(size),
                                 MEMTXATTRS_UNSPECIFIED);
}

static const MemoryRegionOps apic_page_ops = {
    .read = apic_page_read,
    .write = apic_page_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
    .impl = { .min_access_size = 1, .max_access_size = 4 },
};

/* Bulk apertures stay out of the access log unless asked for. */
static void visws_mmio_map_ex(VisWSState *s, SysBusDevice *sbd, int n,
                              hwaddr base, int priority, bool bulk)
{
    MemoryRegion *mr = sysbus_mmio_get_region(sbd, n);

    if (!s->io_trace || (bulk && !s->io_trace_apertures)) {
        if (priority) {
            sysbus_mmio_map_overlap(sbd, n, base, priority);
        } else {
            sysbus_mmio_map(sbd, n, base);
        }
        return;
    }
    visws_io_trace_map(s->io_trace, get_system_memory(), VISWS_TAP_MEM, base,
                       mr, memory_region_name(mr), priority);
}

static void visws_mmio_map(VisWSState *s, SysBusDevice *sbd, int n,
                           hwaddr base)
{
    visws_mmio_map_ex(s, sbd, n, base, 0, false);
}

/* The logged ports sit behind one forwarder, so window gaps stay open. */
static void visws_tap_vapic(VisWSState *s, MemoryRegion *lower)
{
    MemoryRegion *io = get_system_io();
    MemoryRegionSection vapic = memory_region_find(io, 0x7e, 2);

    if (vapic.mr) {
        memory_region_init_alias(&s->vapic_alias, OBJECT(s), "visws.kvmvapic",
                                 vapic.mr, vapic.offset_within_region,
                                 int128_get64(vapic.size));
        memory_region_add_subregion(lower,
                                    vapic.offset_within_address_space,
                                    &s->vapic_alias);
        memory_region_unref(vapic.mr);
    }
}

static const MemoryRegionOps unassigned_ops = {
    .read = unassigned_read,
    .write = unassigned_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8 },
    .impl = { .min_access_size = 1, .max_access_size = 8 },
};

/*
 * An erased ARC environment sector makes the PROM pick the display, so give
 * it one holding "console=d" for the serial port. A -drive if=pflash image is
 * used as it is.
 */
static void visws_seed_environment(uint8_t *flash)
{
    uint8_t *env = flash + ENV_OFFSET;
    uint32_t sum = 0;

    for (unsigned i = 0; i < ENV_SIZE; i++) {
        if (env[i] != 0xff) {
            return;
        }
    }
    memcpy(env, "console=d\0", 11);
    memset(env + ENV_TRAILER, 0, 12);
    memcpy(env + ENV_TRAILER + 12, "0001", 4);
    stl_le_p(env + ENV_SIZE - 4, ENV_SIZE);
    stl_le_p(env + ENV_SIZE - 8, 0);
    for (unsigned i = 0; i < ENV_SIZE; i += 4) {
        sum += ldl_le_p(env + i);
    }
    stl_le_p(env + ENV_SIZE - 8, -sum);
}

/* The PROM rejects an adapter address outside SGI's 08:00:69 block. */
static void visws_default_mac(NICInfo *nd)
{
    if (nd->mac_generated) {
        nd->macaddr.a[0] = 0x08;
        nd->macaddr.a[1] = 0x00;
        nd->macaddr.a[2] = 0x69;
    }
}

static void visws_a20(void *opaque, int n, int level)
{
    x86_cpu_set_a20(X86_CPU(first_cpu), level);
}

static void visws_check_limits(MachineState *machine)
{
    VisWSClass *vc = VISWS_MACHINE_GET_CLASS(machine);

    if (machine->ram_size < RAM_STEP || machine->ram_size % RAM_STEP) {
        error_setg(&error_fatal, "%s: RAM must be a multiple of 128 MiB, "
                   "at least 128 MiB", MACHINE_GET_CLASS(machine)->name);
    }
    if (machine->ram_size > vc->max_ram) {
        error_setg(&error_fatal, "%s: RAM is at most %" PRIu64 " MiB",
                   MACHINE_GET_CLASS(machine)->name, vc->max_ram / MiB);
    }
    if (machine->kernel_filename || machine->initrd_filename) {
        error_setg(&error_fatal, "%s: direct kernel loading is not supported",
                   MACHINE_GET_CLASS(machine)->name);
    }
}

/* The top 64 KiB always shows; the PIIX4's decode lines add the rest. */
static void visws_map_flash(VisWSState *s, MemoryRegion *flash)
{
    MemoryRegion *memory = get_system_memory();
    Object *owner = OBJECT(s);

    memory_region_init_alias(&s->flash_top, owner, "visws.flash.top", flash,
                             0x70000, 64 * KiB);
    memory_region_add_subregion(memory, FLASH_BASE + 0x70000, &s->flash_top);
    memory_region_init_alias(&s->flash_lower, owner, "visws.flash.lower",
                             flash, 0x60000, 64 * KiB);
    memory_region_add_subregion(memory, FLASH_BASE + 0x60000,
                                &s->flash_lower);
    memory_region_init_alias(&s->flash_extended, owner,
                             "visws.flash.extended", flash, 0, 0x60000);
    memory_region_add_subregion(memory, FLASH_BASE, &s->flash_extended);
}

/* BIOSCS# decode lines of the PIIX4: the flash shows through as it grows. */
static void visws_bios_decode(void *opaque, int line, int level)
{
    VisWSState *s = opaque;

    if (line == SGI_PIIX4_BIOS_LOWER) {
        memory_region_set_enabled(&s->flash_lower, level);
    } else if (line == SGI_PIIX4_BIOS_EXTENDED) {
        memory_region_set_enabled(&s->flash_extended, level);
    }
}

static qemu_irq visws_cobalt_line(VisWSState *s, DeviceState *cobalt,
                                  unsigned line)
{
    return visws_io_trace_irq(s->io_trace, qdev_get_gpio_in(cobalt, line),
                              "cobalt", line);
}

static qemu_irq visws_entry_line(VisWSState *s, DeviceState *lithium,
                                 unsigned line)
{
    return visws_io_trace_irq(s->io_trace, qdev_get_gpio_in(lithium, line),
                              "lithium", line);
}

/* No public API sets a root bus's hooks back: the PIIX4 takes them over. */
static PCIDevice *visws_realize_piix4(VisWSState *s, DeviceState *lithium,
                                      PCIBus *bus)
{
    VisWSClass *vc = VISWS_MACHINE_GET_CLASS(s);
    pci_set_irq_fn set_irq = bus->set_irq;
    void *opaque = bus->irq_opaque;
    int nirq = bus->nirq;
    PCIDevice *piix4 = pci_new_multifunction(PIIX4_DEVFN, TYPE_SGI_PIIX4);
    DeviceState *dev = DEVICE(piix4);
    qemu_irq *decode = qemu_allocate_irqs(visws_bios_decode, s,
                                          SGI_PIIX4_BIOS_LINES);

    object_property_set_uint(OBJECT(dev), "gpi-value",
                             FIELD_DP32(0, PIIX4_GPIREG, BOARD_ID,
                                        vc->board_type),
                             &error_abort);
    for (unsigned i = 0; i < SGI_PIIX4_BIOS_LINES; i++) {
        qdev_connect_gpio_out_named(dev, "bios-decode", i, decode[i]);
    }
    g_free(decode);
    pci_realize_and_unref(piix4, bus, &error_fatal);
    pci_bus_irqs(bus, set_irq, opaque, nirq);
    pci_bus_set_route_irq_fn(bus, NULL);
    qdev_connect_gpio_out_named(dev, "intr", 0,
                                visws_entry_line(s, lithium, ENTRY_8259));
    qdev_connect_gpio_out_named(dev, "ide-irq", 0,
                                visws_entry_line(s, lithium,
                                                 ENTRY_IDE_PRIMARY));
    if (vc->secondary_ide) {
        qdev_connect_gpio_out_named(dev, "ide-irq", 1,
            visws_entry_line(s, lithium, ENTRY_IDE_SECONDARY));
    }
    return piix4;
}

/* For the qtest: install the patcher with no Windows guest to wait for. */
static void visws_set_test_tpr_install(Object *obj, Visitor *v,
                                       const char *name, void *opaque,
                                       Error **errp)
{
    VisWSState *s = VISWS_MACHINE(obj);
    uint32_t unused;

    if (!visit_type_uint32(v, name, &unused, errp)) {
        return;
    }
    if (!s->tpr) {
        error_setg(errp, "tpr-patching is not active");
    } else if (!visws_tpr_install(s->tpr, first_cpu)) {
        error_setg(errp, "kvmvapic did not take the ROM");
    }
}

static void visws_init(MachineState *machine)
{
    VisWSState *s = VISWS_MACHINE(machine);
    MemoryRegion *memory = get_system_memory();
    MemoryRegion *io = get_system_io();
    DeviceState *cobalt = qdev_new(TYPE_SGI_COBALT);
    DeviceState *lithium = qdev_new(TYPE_SGI_LITHIUM);
    DeviceState *audio = qdev_new(TYPE_SGI_LITHIUM_AUDIO);
    DeviceState *arsenic = qdev_new(TYPE_SGI_ARSENIC);
    DeviceState *video = qdev_new(TYPE_SGI_VIDEO_IO);
    DeviceState *jack = qdev_new(TYPE_SGI_JACK);
    DeviceState *link1394 = qdev_new(TYPE_SGI_IEEE1394);
    DeviceState *engine = qdev_new(TYPE_SGI_COBALT_ENGINE);
    DeviceState *flash = qdev_new(TYPE_SGI_VISWS_FLASH);
    SysBusDevice *cbd = SYS_BUS_DEVICE(cobalt);
    SysBusDevice *lbd = SYS_BUS_DEVICE(lithium);
    SysBusDevice *abd = SYS_BUS_DEVICE(audio);
    PCIBus *bus_a, *bus_b;
    PCIDevice *piix4;
    ISABus *isa_bus;
    ISADevice *sio, *port92, *i8042, *pcspk;
    qemu_irq *a20_line;
    NICInfo *nd;
    g_autofree char *firmware = NULL;
    g_autofree char *image = NULL;
    gsize image_len = 0;
    DriveInfo *flash_drive = drive_get(IF_PFLASH, 0, 0);
    uint8_t *flash_ram;

    visws_check_limits(machine);
    if (qtest_driver()) {
        object_property_add(OBJECT(machine), "x-test-tpr-install", "uint32",
                            NULL, NULL, visws_set_test_tpr_install, NULL,
                            NULL);
    }
    s->io_trace = visws_io_trace_open(s->io_trace_path,
                                      MACHINE_GET_CLASS(machine)->name,
                                      &error_fatal);
    if (machine->firmware) {
        firmware = qemu_find_file(QEMU_FILE_TYPE_BIOS, machine->firmware);
        if (flash_drive) {
            error_setg(&error_fatal, "-bios and -drive if=pflash both back "
                       "the flash");
        }
        if (!firmware ||
            !g_file_get_contents(firmware, &image, &image_len, NULL) ||
            image_len != FLASH_SIZE) {
            error_setg(&error_fatal, "-bios must name a %u KiB flash image",
                       (unsigned)(FLASH_SIZE / KiB));
        }
    }

    memory_region_add_subregion(memory, 0, machine->ram);
    memory_region_init_io(&s->unassigned, OBJECT(machine), &unassigned_ops,
                          s, "visws.unassigned", 4 * GiB);
    memory_region_add_subregion_overlap(memory, 0, &s->unassigned, -1);

    if (kvm_enabled() && !VISWS_MACHINE_GET_CLASS(machine)->board_type) {
        /* The host runs FXRSTOR and faults on a non-SSE guest's junk MXCSR. */
        static GlobalProperty no_fxsr = { TYPE_X86_CPU, "fxsr", "off" };

        qdev_prop_register_global(&no_fxsr);
    }
    x86_cpus_init(X86_MACHINE(machine), CPU_VERSION_LATEST);
    /* A single processor without an APIC has no ICR to overlay. */
    if (X86_CPU(first_cpu)->apic_state) {
        MemoryRegion *apic_io = &X86_CPU(first_cpu)->apic_state->io_memory;

        s->apic_io = apic_io;
        memory_region_init_io(&s->icr, OBJECT(machine), &icr_ops, s,
                              "visws.apic-icr", 0x10);
        if (s->io_trace) {
            memory_region_init(&s->apic_page, OBJECT(machine),
                               "visws.apic-page", memory_region_size(apic_io));
            memory_region_init_io(&s->apic_leaf, OBJECT(machine),
                                  &apic_page_ops, apic_io, "visws.apic",
                                  memory_region_size(apic_io));
            memory_region_add_subregion(&s->apic_page, 0, &s->apic_leaf);
            memory_region_add_subregion_overlap(&s->apic_page, APIC_ICR_LOW,
                                                &s->icr, 1);
            visws_io_trace_map(s->io_trace, memory, VISWS_TAP_APIC,
                               APIC_DEFAULT_ADDRESS, &s->apic_page, "apic",
                               0x1002);
        } else {
            memory_region_add_subregion_overlap(memory,
                                                APIC_DEFAULT_ADDRESS +
                                                APIC_ICR_LOW, &s->icr, 0x1001);
        }
    }

    object_property_add_child(OBJECT(machine), "cobalt", OBJECT(cobalt));
    qdev_prop_set_uint64(cobalt, "ram-size", machine->ram_size);
    object_property_set_link(OBJECT(cobalt), "apic-memory", OBJECT(memory),
                             &error_abort);
    sysbus_realize_and_unref(cbd, &error_fatal);
    visws_mmio_map(s, cbd, SGI_COBALT_MMIO_IC, COBALT_APIC_PHYS);
    visws_mmio_map(s, cbd, SGI_COBALT_MMIO_CPU, COBALT_CPU_PHYS);
    visws_mmio_map(s, cbd, SGI_COBALT_MMIO_MC, SGI_COBALT_MC_BASE);

    object_property_add_child(OBJECT(machine), "lithium", OBJECT(lithium));
    object_property_set_link(OBJECT(lithium), "dma-memory", OBJECT(memory),
                             &error_abort);
    sysbus_realize_and_unref(lbd, &error_fatal);
    for (unsigned i = 0; i < SGI_LITHIUM_LINES; i++) {
        qdev_connect_gpio_out(lithium, i, visws_cobalt_line(s, cobalt, i));
    }
    visws_mmio_map(s, lbd, SGI_LITHIUM_MMIO_WINDOW_A, LITHIUM_PCI_A_PHYS);
    visws_mmio_map(s, lbd, SGI_LITHIUM_MMIO_WINDOW_B, LITHIUM_PCI_B_PHYS);
    visws_mmio_map(s, lbd, SGI_LITHIUM_MMIO_PCI_MEM_A,
                   LITHIUM_BRIDGE_A_PCI_MEM_PHYS);
    visws_mmio_map(s, lbd, SGI_LITHIUM_MMIO_PCI_MEM_B,
                   LITHIUM_BRIDGE_B_PCI_MEM_PHYS);
    visws_mmio_map(s, lbd, SGI_LITHIUM_MMIO_GENERATION, LITHIUM_STAMP_PHYS);
    /*
     * The configuration ports go in first: the PIIX4's reset port, 0xcf9,
     * lies inside bridge B's window and has to win over the address port.
     */
    if (s->io_trace) {
        io = &s->io_lower;
        memory_region_init(io, OBJECT(machine), "visws.io", 64 * KiB);
        visws_tap_vapic(s, io);
    }
    memory_region_add_subregion(io, SGI_LITHIUM_CFG_ADDR_PORT,
        sysbus_mmio_get_region(lbd, SGI_LITHIUM_MMIO_CFG_ADDR));
    memory_region_add_subregion(io, SGI_LITHIUM_CFG_DATA_PORT,
        sysbus_mmio_get_region(lbd, SGI_LITHIUM_MMIO_CFG_DATA));
    memory_region_add_subregion(io, SGI_LITHIUM_PCI_IO_A_BASE,
        sysbus_mmio_get_region(lbd, SGI_LITHIUM_MMIO_PCI_IO_A));
    memory_region_add_subregion(io, SGI_LITHIUM_PCI_IO_B_BASE,
        sysbus_mmio_get_region(lbd, SGI_LITHIUM_MMIO_PCI_IO_B));
    if (s->io_trace) {
        visws_io_trace_map(s->io_trace, get_system_io(), VISWS_TAP_PORT, 0,
                           io, "io", 1);
    }
    object_property_add_child(OBJECT(machine), "lithium-audio",
                              OBJECT(audio));
    object_property_set_link(OBJECT(audio), "dma-memory", OBJECT(memory),
                             &error_abort);
    sysbus_realize_and_unref(abd, &error_fatal);
    sysbus_connect_irq(abd, 0,
                       visws_cobalt_line(s, cobalt, SGI_LITHIUM_AUDIO_LINE));
    visws_mmio_map(s, abd, SGI_LITHIUM_AUDIO_MMIO_REGS, LITHIUM_AUDIO_PHYS);
    visws_mmio_map(s, abd, SGI_LITHIUM_AUDIO_MMIO_SILENCE, LITHIUM_AUDIO_PAGE1);
    visws_mmio_map(s, abd, SGI_LITHIUM_AUDIO_MMIO_WORDS, LITHIUM_AUDIO_PAGE2);
    sysbus_mmio_map(abd, SGI_LITHIUM_AUDIO_MMIO_WINDOW,
                    LITHIUM_TABLE_WINDOW_PHYS);

    object_property_add_child(OBJECT(machine), "video-io", OBJECT(video));
    object_property_set_link(OBJECT(video), "dma-memory", OBJECT(memory),
                             &error_abort);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(video), &error_fatal);
    for (unsigned i = 0; i < SGI_VIDEO_IO_CHANNELS; i++) {
        visws_mmio_map(s, SYS_BUS_DEVICE(video), i,
                       SGI_VIDEO_IO_BASE + i * SGI_VIDEO_IO_STRIDE);
    }
    visws_mmio_map_ex(s, SYS_BUS_DEVICE(video), SGI_VIDEO_IO_MMIO_PAIRS,
                      SGI_VIDEO_IO_PAIRS_BASE, 1, false);
    for (unsigned i = 0; i < SGI_VIDEO_IO_CHANNELS; i++) {
        sysbus_connect_irq(SYS_BUS_DEVICE(video), i,
                           visws_cobalt_line(s, cobalt,
                                             SGI_VIDEO_IO_LINE + i));
    }
    sgi_jack_set_sd1100(SGI_JACK(jack), s->sd1100);
    object_property_add_child(OBJECT(machine), "jack", OBJECT(jack));
    sysbus_realize_and_unref(SYS_BUS_DEVICE(jack), &error_fatal);
    visws_mmio_map(s, SYS_BUS_DEVICE(jack), 0, SGI_JACK_BASE);
    object_property_add_child(OBJECT(machine), "ieee1394", OBJECT(link1394));
    sysbus_realize_and_unref(SYS_BUS_DEVICE(link1394), &error_fatal);
    visws_mmio_map(s, SYS_BUS_DEVICE(link1394), 0, SGI_IEEE1394_BASE);
    sysbus_connect_irq(SYS_BUS_DEVICE(link1394), 0,
                       visws_cobalt_line(s, cobalt, SGI_IEEE1394_LINE));

    object_property_add_child(OBJECT(machine), "arsenic", OBJECT(arsenic));
    object_property_set_link(OBJECT(arsenic), "dma-memory", OBJECT(memory),
                             &error_abort);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(arsenic), &error_fatal);
    visws_mmio_map(s, SYS_BUS_DEVICE(arsenic), SGI_ARSENIC_MMIO_REGS,
                   SGI_ARSENIC_REGS_BASE);
    visws_mmio_map(s, SYS_BUS_DEVICE(arsenic), SGI_ARSENIC_MMIO_RETRACE,
                   SGI_ARSENIC_RETRACE_BASE);
    sysbus_connect_irq(SYS_BUS_DEVICE(arsenic), 0,
                       visws_cobalt_line(s, cobalt,
                                         SGI_ARSENIC_RETRACE_LINE));

    object_property_add_child(OBJECT(machine), "engine", OBJECT(engine));
    object_property_set_link(OBJECT(engine), "dma-memory", OBJECT(memory),
                             &error_abort);
    object_property_set_link(OBJECT(engine), "display", OBJECT(arsenic),
                             &error_abort);
    /* The I/O trace sees every line change, so its engine line stays put. */
    if (!s->io_trace) {
        object_property_set_link(OBJECT(engine), "cobalt", OBJECT(cobalt),
                                 &error_abort);
    }
    sysbus_realize_and_unref(SYS_BUS_DEVICE(engine), &error_fatal);
    s->tpr = s->tpr_patching ? visws_tpr_new(machine) : NULL;
    if (s->tpr) {
        qdev_connect_gpio_out_named(engine, "regs-written", 0,
                                    qemu_allocate_irq(visws_tpr_regs_written,
                                                      s->tpr, 0));
    }
    visws_mmio_map(s, SYS_BUS_DEVICE(engine), SGI_COBALT_ENGINE_MMIO_REGS,
                   SGI_COBALT_ENGINE_REGS_BASE);
    visws_mmio_map_ex(s, SYS_BUS_DEVICE(engine), SGI_COBALT_ENGINE_MMIO_POOL,
                      SGI_COBALT_ENGINE_APERTURE_BASE(0), 0, true);
    visws_mmio_map_ex(s, SYS_BUS_DEVICE(engine), SGI_COBALT_ENGINE_MMIO_FRONT,
                      SGI_COBALT_ENGINE_APERTURE_BASE(2), 0, true);
    visws_mmio_map_ex(s, SYS_BUS_DEVICE(engine), SGI_COBALT_ENGINE_MMIO_OVERLAY,
                      SGI_COBALT_ENGINE_APERTURE_BASE(5), 0, true);
    visws_mmio_map_ex(s, SYS_BUS_DEVICE(engine),
                      SGI_COBALT_ENGINE_MMIO_OVERLAY_BACK,
                      SGI_COBALT_ENGINE_APERTURE_BASE(6), 0, true);
    visws_mmio_map_ex(s, SYS_BUS_DEVICE(engine),
                      SGI_COBALT_ENGINE_MMIO_POOL_FLUSH,
                      SGI_COBALT_ENGINE_POOL_FLUSH_BASE, 0, true);
    sysbus_connect_irq(SYS_BUS_DEVICE(engine), 0,
                       visws_cobalt_line(s, cobalt, SGI_COBALT_ENGINE_LINE));

    bus_a = sgi_lithium_pci_bus(SGI_LITHIUM(lithium), SGI_LITHIUM_BRIDGE_A);
    bus_b = sgi_lithium_pci_bus(SGI_LITHIUM(lithium), SGI_LITHIUM_BRIDGE_B);

    piix4 = visws_realize_piix4(s, lithium, bus_b);
    s->rtc = &PIIX_PCI_DEVICE(piix4)->rtc;
    isa_bus = ISA_BUS(qdev_get_child_bus(DEVICE(piix4), "isa.0"));
    pci_ide_create_devs(PCI_DEVICE(
        object_resolve_path_component(OBJECT(piix4), "ide")));

    sio = isa_new(TYPE_PC87307);
    object_property_add_child(OBJECT(machine), "sio", OBJECT(sio));
    qdev_prop_set_uint8(DEVICE(sio), "gpio-value", BOARD_REVISION);
    if (serial_hd(0)) {
        qdev_prop_set_chr(DEVICE(sio), "uart1-chardev", serial_hd(0));
    }
    if (serial_hd(1)) {
        qdev_prop_set_chr(DEVICE(sio), "uart2-chardev", serial_hd(1));
    }
    if (parallel_hds[0]) {
        qdev_prop_set_chr(DEVICE(sio), "parallel-chardev", parallel_hds[0]);
    }
    isa_realize_and_unref(sio, isa_bus, &error_fatal);
    for (unsigned i = 0; i < PC87307_NUM_IRQS; i++) {
        qdev_connect_gpio_out(DEVICE(sio), i,
            visws_io_trace_irq(s->io_trace,
                               PIIX_PCI_DEVICE(piix4)->isa_irqs_in[i],
                               "isa", i));
    }

    i8042 = isa_create_simple(isa_bus, TYPE_I8042);
    port92 = isa_create_simple(isa_bus, TYPE_PORT92);
    a20_line = qemu_allocate_irqs(visws_a20, NULL, 2);
    qdev_connect_gpio_out_named(DEVICE(i8042), I8042_A20_LINE, 0, a20_line[0]);
    qdev_connect_gpio_out_named(DEVICE(port92), PORT92_A20_LINE, 0,
                                a20_line[1]);
    g_free(a20_line);

    /* PIIX4 port 0x61: timer 2 gate and the refresh toggle the BIOS polls. */
    pcspk = isa_new(TYPE_PC_SPEAKER);
    object_property_set_link(OBJECT(pcspk), "pit",
                             object_resolve_type_unambiguous(TYPE_PIT_COMMON,
                                                             &error_abort),
                             &error_abort);
    isa_realize_and_unref(pcspk, isa_bus, &error_fatal);

    nd = qemu_find_nic_info("i82557b", true, NULL);
    if (nd) {
        PCIDevice *nic = pci_new(ETHERNET_DEVFN, "i82557b");

        visws_default_mac(nd);
        qdev_set_nic_properties(DEVICE(nic), nd);
        /* An x86 option ROM makes the PROM run its legacy BIOS. */
        qdev_prop_set_string(DEVICE(nic), "romfile", "");
        pci_realize_and_unref(nic, bus_a, &error_fatal);
        sgi_i82557_fix_scb(nic);
    }

    if (flash_drive) {
        qdev_prop_set_drive(flash, "drive", blk_by_legacy_dinfo(flash_drive));
    }
    object_property_add_child(OBJECT(machine), "flash", OBJECT(flash));
    sysbus_realize_and_unref(SYS_BUS_DEVICE(flash), &error_fatal);
    visws_map_flash(s, sysbus_mmio_get_region(SYS_BUS_DEVICE(flash), 0));
    if (!flash_drive) {
        flash_ram = memory_region_get_ram_ptr(
            sysbus_mmio_get_region(SYS_BUS_DEVICE(flash), 0));
        memset(flash_ram, 0xff, FLASH_SIZE);
        if (image) {
            memcpy(flash_ram, image, FLASH_SIZE);
            visws_seed_environment(flash_ram);
        }
        memory_region_flush_rom_device(
            sysbus_mmio_get_region(SYS_BUS_DEVICE(flash), 0), 0, FLASH_SIZE);
    }
}

static void visws_reset(MachineState *machine, ResetType type)
{
    VisWSState *s = VISWS_MACHINE(machine);
    CPUState *cs;

    qemu_devices_reset(type);
    if (s->auto_continue) {
        /* The PROM's one-shot marker: the failed-test report times out. */
        mc146818rtc_set_cmos_data(s->rtc, 0x7d, 0xbb);
        mc146818rtc_set_cmos_data(s->rtc, 0x7e, 0x71);
    }
    if (s->tpr) {
        visws_tpr_reset(s->tpr);
    }
    /* The local APICs reset after the devices, as on the PC. */
    CPU_FOREACH(cs) {
        X86CPU *cpu = X86_CPU(cs);

        x86_cpu_after_reset(cpu);
        /* KVM ignores a start-up IPI until an INIT; the PROM sends no INIT. */
        if (kvm_enabled() && !cpu_is_bsp(cpu)) {
            kvm_arch_do_init_vcpu(cpu);
        }
    }
}

/* QEMU's own ACPI hot-plug blocks have no place on this board. */
static GlobalProperty visws_compat[] = {
    /* The PROM's fixed wake-up spin outruns a cold vCPU thread: take turns. */
    { ACCEL_CLASS_NAME("tcg"), "thread", "single" },
    /* A turn ended by the kick timer can cut a woken processor's start-up. */
    { ACCEL_CLASS_NAME("tcg"), "rr-kick-period-ns", "1000000000" },
    /* The PROM parses CPUID[2] as a P6 descriptor list and faults on QEMU's. */
    { TYPE_X86_CPU, "x-cpuid2-eax", "0x03020101" },
    { TYPE_X86_CPU, "x-cpuid2-edx", "0x0c040843" },
    { "PIIX4_PM", "memory-hotplug-support", "off" },
    { "PIIX4_PM", "acpi-pci-hotplug-with-bridge-support", "off" },
    { "PIIX4_PM", "acpi-root-pci-hotplug", "off" },
    { "PIIX4_PM", "x-not-migrate-acpi-index", "true" },
};

static char *visws_get_io_trace(Object *obj, Error **errp)
{
    return g_strdup(VISWS_MACHINE(obj)->io_trace_path);
}

static void visws_set_io_trace(Object *obj, const char *value, Error **errp)
{
    VisWSState *s = VISWS_MACHINE(obj);

    g_free(s->io_trace_path);
    s->io_trace_path = g_strdup(value);
}

static bool visws_get_io_trace_apertures(Object *obj, Error **errp)
{
    return VISWS_MACHINE(obj)->io_trace_apertures;
}

static void visws_set_io_trace_apertures(Object *obj, bool value, Error **errp)
{
    VISWS_MACHINE(obj)->io_trace_apertures = value;
}

static bool visws_get_sd1100(Object *obj, Error **errp)
{
    return VISWS_MACHINE(obj)->sd1100;
}

static void visws_set_sd1100(Object *obj, bool value, Error **errp)
{
    VISWS_MACHINE(obj)->sd1100 = value;
}

static bool visws_get_tpr_patching(Object *obj, Error **errp)
{
    return VISWS_MACHINE(obj)->tpr_patching;
}

static void visws_set_tpr_patching(Object *obj, bool value, Error **errp)
{
    VISWS_MACHINE(obj)->tpr_patching = value;
}

static bool visws_get_auto_continue(Object *obj, Error **errp)
{
    return VISWS_MACHINE(obj)->auto_continue;
}

static void visws_set_auto_continue(Object *obj, bool value, Error **errp)
{
    VISWS_MACHINE(obj)->auto_continue = value;
}

static void visws_instance_init(Object *obj)
{
    VISWS_MACHINE(obj)->tpr_patching = true;
}

static void visws_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    object_class_property_add_bool(oc, "tpr-patching",
                                   visws_get_tpr_patching,
                                   visws_set_tpr_patching);
    object_class_property_set_description(oc, "tpr-patching",
        "On (the default), under KVM with one processor, rewrite a Windows "
        "guest's local-APIC task-priority accesses in guest memory to avoid "
        "an exit for each; off leaves guest memory alone");

    object_class_property_add_bool(oc, "auto-continue",
                                   visws_get_auto_continue,
                                   visws_set_auto_continue);
    object_class_property_set_description(oc, "auto-continue",
        "On, ask the PROM at every reset to go on by itself after a failed "
        "self-test instead of waiting for Esc (default off)");

    object_class_property_add_str(oc, "io-trace", visws_get_io_trace,
                                  visws_set_io_trace);
    object_class_property_set_description(oc, "io-trace",
        "Write an access log of port I/O, device memory, interrupt lines and "
        "APIC traffic to this file");
    object_class_property_add_bool(oc, "io-trace-apertures",
                                   visws_get_io_trace_apertures,
                                   visws_set_io_trace_apertures);
    object_class_property_set_description(oc, "io-trace-apertures",
        "Include the engine's bulk apertures in the access log");

    mc->init = visws_init;
    mc->reset = visws_reset;
    mc->default_ram_size = 128 * MiB;
    mc->default_cpus = 1;
    mc->min_cpus = 1;
    /* The PIIX4's 8259s and the PIT stay in user space, so KVM gets no PIC. */
    mc->default_kernel_irqchip_split = true;
}

static void visws320_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);
    VisWSClass *vc = VISWS_MACHINE_CLASS(oc);

    compat_props_add(mc->compat_props, visws_compat,
                     G_N_ELEMENTS(visws_compat));
    mc->desc = "SGI Visual Workstation 320";
    mc->max_cpus = 2;
    mc->default_cpu_type = X86_CPU_TYPE_NAME("pentium2");
    mc->default_ram_id = "visws320.ram";
    vc->board_type = 0;
    vc->max_ram = 1 * GiB;
    vc->secondary_ide = true;
}

static void visws540_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);
    VisWSClass *vc = VISWS_MACHINE_CLASS(oc);

    compat_props_add(mc->compat_props, visws_compat,
                     G_N_ELEMENTS(visws_compat));
    mc->desc = "SGI Visual Workstation 540";
    object_class_property_add_bool(oc, "x-sd1100", visws_get_sd1100,
                                   visws_set_sd1100);
    object_class_property_set_description(oc, "x-sd1100",
        "Report no signal on the serial digital video board's inputs "
        "(the expander byte reads 0x15, not 0)");
    mc->max_cpus = 4;
    mc->default_cpu_type = X86_CPU_TYPE_NAME("pentium3");
    mc->default_ram_id = "visws540.ram";
    vc->board_type = 1;
    vc->max_ram = 2 * GiB;
    vc->secondary_ide = false;
}

static const TypeInfo visws_types[] = {
    {
        .name = TYPE_VISWS_MACHINE,
        .parent = TYPE_X86_MACHINE,
        .abstract = true,
        .instance_size = sizeof(VisWSState),
        .instance_init = visws_instance_init,
        .class_size = sizeof(VisWSClass),
        .class_init = visws_class_init,
    }, {
        .name = MACHINE_TYPE_NAME("visws320"),
        .parent = TYPE_VISWS_MACHINE,
        .class_init = visws320_class_init,
    }, {
        .name = MACHINE_TYPE_NAME("visws540"),
        .parent = TYPE_VISWS_MACHINE,
        .class_init = visws540_class_init,
    },
};

DEFINE_TYPES(visws_types)

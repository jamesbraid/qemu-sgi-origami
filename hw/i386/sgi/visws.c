/*
 * SPDX-License-Identifier: BSD-3-Clause
 * SGI Visual Workstation 320 and 540.
 *
 * The board is described in docs/system/i386/sgi/visual-workstation.rst. Not
 * modelled: the Arsenic display and 3D engine, video, IEEE 1394 and host
 * audio, so the PROM console is the first serial port.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "hw/core/boards.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/block/flash.h"
#include "hw/i386/apic.h"
#include "hw/i386/pc.h"
#include "hw/i386/x86.h"
#include "hw/ide/pci.h"
#include "hw/input/i8042.h"
#include "hw/intc/i8259.h"
#include "hw/pci/pci_bus.h"
#include "hw/pci/pci_device.h"
#include "hw/southbridge/piix.h"
#include "migration/vmstate.h"
#include "net/net.h"
#include "system/address-spaces.h"
#include "system/blockdev.h"
#include "system/reset.h"
#include "system/system.h"
#include "qemu/datadir.h"
#include "cpu.h"
#include "pc87307.h"
#include "sgi-cobalt.h"
#include "sgi-lithium.h"

#define TYPE_VISWS_MACHINE MACHINE_TYPE_NAME("visws")
OBJECT_DECLARE_TYPE(VisWSState, VisWSClass, VISWS_MACHINE)

#define TYPE_VISWS_STANDIN "visws-piix4-standin"
OBJECT_DECLARE_SIMPLE_TYPE(VisWSStandInState, VISWS_STANDIN)

#define FLASH_BASE 0xfff80000
#define FLASH_SIZE (512 * KiB)
#define ENV_OFFSET 0x7a000
#define ENV_SIZE 0x2000
#define ENV_TRAILER 0x1fe8
#define RAM_STEP (128 * MiB)
#define PIIX4_DEVFN PCI_DEVFN(4, 0)
#define ETHERNET_DEVFN PCI_DEVFN(3, 0)
#define GPIO_PORT 0xfb0
#define CMOS_PORT 0x72
#define PIIX4_XBCS 0xcb
#define PIIX4_XBCS_UPPER_CMOS BIT(2)
#define SMBUS_PORT 0xf40
#define BOARD_REVISION 0x11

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
    qemu_irq pic[ISA_NUM_IRQS];
};

/*
 * Stand-in for what stock piix4-isa lacks: the general-purpose input and
 * output bytes at 0xfb0, which carry the board type, and the upper CMOS bank
 * at 0x72 and 0x73. It goes when the PIIX4 model has them.
 */
struct VisWSStandInState {
    SysBusDevice parent_obj;

    MemoryRegion gpio_io;
    MemoryRegion cmos_io;
    PCIDevice *piix4;
    uint8_t board_type;
    uint8_t out[4];
    uint8_t cmos_index;
    uint8_t cmos[128];
};

static const uint8_t gpo_reset[4] = { 0xff, 0xbf, 0xff, 0x7f };

static uint64_t gpio_read(void *opaque, hwaddr addr, unsigned size)
{
    VisWSStandInState *s = opaque;

    if (addr < 4) {
        return addr == 2 ? s->board_type << 2 : 0;
    }
    return s->out[addr - 4];
}

static void gpio_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    VisWSStandInState *s = opaque;

    if (addr < 4) {
        qemu_log_mask(LOG_GUEST_ERROR, "visws: write to general-purpose "
                      "input byte %u\n", (unsigned)addr);
        return;
    }
    s->out[addr - 4] = val;
}

static const MemoryRegionOps gpio_ops = {
    .read = gpio_read,
    .write = gpio_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .impl = { .min_access_size = 1, .max_access_size = 1 },
};

/* The bank answers only while the PIIX4's extended-bank enable is set. */
static uint64_t cmos_read(void *opaque, hwaddr addr, unsigned size)
{
    VisWSStandInState *s = opaque;

    if (!(s->piix4->config[PIIX4_XBCS] & PIIX4_XBCS_UPPER_CMOS)) {
        return 0xff;
    }
    return addr ? s->cmos[s->cmos_index] : 0xff;
}

static void cmos_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    VisWSStandInState *s = opaque;

    if (!(s->piix4->config[PIIX4_XBCS] & PIIX4_XBCS_UPPER_CMOS)) {
        return;
    }
    if (addr) {
        s->cmos[s->cmos_index] = val;
    } else {
        s->cmos_index = val & 0x7f;
    }
}

static const MemoryRegionOps cmos_ops = {
    .read = cmos_read,
    .write = cmos_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .impl = { .min_access_size = 1, .max_access_size = 1 },
};

static void standin_reset_hold(Object *obj, ResetType type)
{
    VisWSStandInState *s = VISWS_STANDIN(obj);

    memcpy(s->out, gpo_reset, sizeof(gpo_reset));
    s->cmos_index = 0;
}

static void standin_init(Object *obj)
{
    VisWSStandInState *s = VISWS_STANDIN(obj);

    memory_region_init_io(&s->gpio_io, obj, &gpio_ops, s,
                          "visws-piix4-gpio", 8);
    memory_region_init_io(&s->cmos_io, obj, &cmos_ops, s,
                          "visws-piix4-upper-cmos", 2);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->gpio_io);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->cmos_io);
}

static const VMStateDescription standin_vmstate = {
    .name = TYPE_VISWS_STANDIN,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8_ARRAY(out, VisWSStandInState, 4),
        VMSTATE_UINT8(cmos_index, VisWSStandInState),
        VMSTATE_UINT8_ARRAY(cmos, VisWSStandInState, 128),
        VMSTATE_END_OF_LIST()
    }
};

static const Property standin_properties[] = {
    DEFINE_PROP_UINT8("board-type", VisWSStandInState, board_type, 0),
    DEFINE_PROP_LINK("piix4", VisWSStandInState, piix4, TYPE_PCI_DEVICE,
                     PCIDevice *),
};

static void standin_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->vmsd = &standin_vmstate;
    device_class_set_props(dc, standin_properties);
    dc->user_creatable = false;
    rc->phases.hold = standin_reset_hold;
}

/* Memory nothing claims reads as ones and drops writes. */
static uint64_t unassigned_read(void *opaque, hwaddr addr, unsigned size)
{
    qemu_log_mask(LOG_UNIMP, "visws: read of %u bytes at unclaimed "
                  "0x%" HWADDR_PRIx "\n", size, addr);
    return MAKE_64BIT_MASK(0, size * 8);
}

static void unassigned_write(void *opaque, hwaddr addr, uint64_t val,
                             unsigned size)
{
    qemu_log_mask(LOG_UNIMP, "visws: write of %u bytes at unclaimed "
                  "0x%" HWADDR_PRIx "\n", size, addr);
}

static const MemoryRegionOps unassigned_ops = {
    .read = unassigned_read,
    .write = unassigned_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8 },
    .impl = { .min_access_size = 1, .max_access_size = 8 },
};

/*
 * With no display the PROM must be told to use the first serial port. If the
 * image's ARC environment sector is erased, give it one holding "console=d".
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

static void visws_isa_irq(void *opaque, int n, int level)
{
    VisWSState *s = opaque;

    qemu_set_irq(s->pic[n], level);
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

/*
 * Stock PIIX4: the IDE channels are wired to Lithium, not the 8259, so the
 * ISA interrupts go through a forwarder until the pair exists. The PIIX4 also
 * takes over the bus's interrupt hooks; give them back to Lithium.
 */
static PCIDevice *visws_realize_piix4(VisWSState *s, DeviceState *lithium,
                                      PCIBus *bus)
{
    VisWSClass *vc = VISWS_MACHINE_GET_CLASS(s);
    pci_set_irq_fn set_irq = bus->set_irq;
    void *opaque = bus->irq_opaque;
    int nirq = bus->nirq;
    PCIDevice *piix4 = pci_new_multifunction(PIIX4_DEVFN,
                                             TYPE_PIIX4_PCI_DEVICE);
    DeviceState *dev = DEVICE(piix4);
    qemu_irq *routes = qemu_allocate_irqs(visws_isa_irq, s, ISA_NUM_IRQS);

    qdev_prop_set_bit(dev, "has-pic", false);
    qdev_prop_set_uint32(dev, "smb_io_base", SMBUS_PORT);
    for (unsigned i = 0; i < ISA_NUM_IRQS; i++) {
        qemu_irq irq = routes[i];

        if (i == 14) {
            irq = qdev_get_gpio_in(lithium, ENTRY_IDE_PRIMARY);
        } else if (i == 15) {
            irq = vc->secondary_ide ?
                  qdev_get_gpio_in(lithium, ENTRY_IDE_SECONDARY) : NULL;
        }
        qdev_connect_gpio_out_named(dev, "isa-irqs", i, irq);
    }
    g_free(routes);
    pci_realize_and_unref(piix4, bus, &error_fatal);
    pci_bus_irqs(bus, set_irq, opaque, nirq);
    pci_bus_set_route_irq_fn(bus, NULL);
    return piix4;
}

static void visws_init(MachineState *machine)
{
    VisWSState *s = VISWS_MACHINE(machine);
    VisWSClass *vc = VISWS_MACHINE_GET_CLASS(machine);
    MemoryRegion *memory = get_system_memory();
    MemoryRegion *io = get_system_io();
    DeviceState *cobalt = qdev_new(TYPE_SGI_COBALT);
    DeviceState *lithium = qdev_new(TYPE_SGI_LITHIUM);
    DeviceState *audio = qdev_new(TYPE_SGI_LITHIUM_AUDIO);
    DeviceState *standin = qdev_new(TYPE_VISWS_STANDIN);
    DeviceState *flash = qdev_new(TYPE_PFLASH_CFI02);
    SysBusDevice *cbd = SYS_BUS_DEVICE(cobalt);
    SysBusDevice *lbd = SYS_BUS_DEVICE(lithium);
    SysBusDevice *abd = SYS_BUS_DEVICE(audio);
    PCIBus *bus_a, *bus_b;
    PCIDevice *piix4;
    ISABus *isa_bus;
    ISADevice *sio, *port92, *i8042;
    qemu_irq *a20_line;
    qemu_irq *pic;
    NICInfo *nd;
    g_autofree char *firmware = NULL;
    g_autofree char *image = NULL;
    gsize image_len = 0;
    DriveInfo *flash_drive = drive_get(IF_PFLASH, 0, 0);
    uint8_t *flash_ram;

    visws_check_limits(machine);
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

    apic_set_max_apic_id(machine->smp.max_cpus);
    for (unsigned i = 0; i < machine->smp.cpus; i++) {
        Object *cpu = object_new(machine->cpu_type);

        object_property_set_uint(cpu, "apic-id", i, &error_fatal);
        qdev_realize_and_unref(DEVICE(cpu), NULL, &error_fatal);
    }

    object_property_add_child(OBJECT(machine), "cobalt", OBJECT(cobalt));
    qdev_prop_set_uint64(cobalt, "ram-size", machine->ram_size);
    object_property_set_link(OBJECT(cobalt), "apic-memory", OBJECT(memory),
                             &error_abort);
    sysbus_realize_and_unref(cbd, &error_fatal);
    sysbus_mmio_map(cbd, SGI_COBALT_MMIO_IC, SGI_COBALT_IC_BASE);
    sysbus_mmio_map(cbd, SGI_COBALT_MMIO_CPU, SGI_COBALT_CPU_BASE);
    sysbus_mmio_map(cbd, SGI_COBALT_MMIO_MC, SGI_COBALT_MC_BASE);

    object_property_add_child(OBJECT(machine), "lithium", OBJECT(lithium));
    object_property_set_link(OBJECT(lithium), "dma-memory", OBJECT(memory),
                             &error_abort);
    sysbus_realize_and_unref(lbd, &error_fatal);
    for (unsigned i = 0; i < SGI_LITHIUM_LINES; i++) {
        qdev_connect_gpio_out(lithium, i, qdev_get_gpio_in(cobalt, i));
    }
    sysbus_mmio_map(lbd, SGI_LITHIUM_MMIO_WINDOW_A, SGI_LITHIUM_WINDOW_A_BASE);
    sysbus_mmio_map(lbd, SGI_LITHIUM_MMIO_WINDOW_B, SGI_LITHIUM_WINDOW_B_BASE);
    sysbus_mmio_map(lbd, SGI_LITHIUM_MMIO_PCI_MEM_A,
                    SGI_LITHIUM_PCI_MEM_A_BASE);
    sysbus_mmio_map(lbd, SGI_LITHIUM_MMIO_PCI_MEM_B,
                    SGI_LITHIUM_PCI_MEM_B_BASE);
    sysbus_mmio_map(lbd, SGI_LITHIUM_MMIO_GENERATION,
                    SGI_LITHIUM_GENERATION_BASE);
    /*
     * The configuration ports go in first: the PIIX4's reset port, 0xcf9,
     * lies inside bridge B's window and has to win over the address port.
     */
    memory_region_add_subregion(io, SGI_LITHIUM_CFG_ADDR_PORT,
        sysbus_mmio_get_region(lbd, SGI_LITHIUM_MMIO_CFG_ADDR));
    memory_region_add_subregion(io, SGI_LITHIUM_CFG_DATA_PORT,
        sysbus_mmio_get_region(lbd, SGI_LITHIUM_MMIO_CFG_DATA));
    memory_region_add_subregion(io, SGI_LITHIUM_PCI_IO_A_BASE,
        sysbus_mmio_get_region(lbd, SGI_LITHIUM_MMIO_PCI_IO_A));
    memory_region_add_subregion(io, SGI_LITHIUM_PCI_IO_B_BASE,
        sysbus_mmio_get_region(lbd, SGI_LITHIUM_MMIO_PCI_IO_B));
    object_property_add_child(OBJECT(machine), "lithium-audio",
                              OBJECT(audio));
    sysbus_realize_and_unref(abd, &error_fatal);
    sysbus_mmio_map(abd, SGI_LITHIUM_AUDIO_MMIO_REGS,
                    SGI_LITHIUM_AUDIO_REGS_BASE);
    sysbus_mmio_map(abd, SGI_LITHIUM_AUDIO_MMIO_SILENCE,
                    SGI_LITHIUM_AUDIO_SILENCE_BASE);
    sysbus_mmio_map(abd, SGI_LITHIUM_AUDIO_MMIO_WORDS,
                    SGI_LITHIUM_AUDIO_WORDS_BASE);
    sysbus_mmio_map(abd, SGI_LITHIUM_AUDIO_MMIO_WINDOW,
                    SGI_LITHIUM_AUDIO_WINDOW_BASE);

    bus_a = sgi_lithium_pci_bus(SGI_LITHIUM(lithium), SGI_LITHIUM_BRIDGE_A);
    bus_b = sgi_lithium_pci_bus(SGI_LITHIUM(lithium), SGI_LITHIUM_BRIDGE_B);

    piix4 = visws_realize_piix4(s, lithium, bus_b);
    isa_bus = ISA_BUS(qdev_get_child_bus(DEVICE(piix4), "isa.0"));
    pci_ide_create_devs(PCI_DEVICE(
        object_resolve_path_component(OBJECT(piix4), "ide")));

    /* The 8259 pair reaches Cobalt only through Lithium input 12. */
    pic = i8259_init(isa_bus, qdev_get_gpio_in(lithium, ENTRY_8259));
    memcpy(s->pic, pic, sizeof(s->pic));
    g_free(pic);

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
        qdev_connect_gpio_out(DEVICE(sio), i, s->pic[i]);
    }

    i8042 = isa_create_simple(isa_bus, TYPE_I8042);
    port92 = isa_create_simple(isa_bus, TYPE_PORT92);
    a20_line = qemu_allocate_irqs(visws_a20, NULL, 2);
    qdev_connect_gpio_out_named(DEVICE(i8042), I8042_A20_LINE, 0, a20_line[0]);
    qdev_connect_gpio_out_named(DEVICE(port92), PORT92_A20_LINE, 0,
                                a20_line[1]);
    g_free(a20_line);

    nd = qemu_find_nic_info("i82557b", true, NULL);
    if (nd) {
        PCIDevice *nic = pci_new(ETHERNET_DEVFN, "i82557b");

        qdev_set_nic_properties(DEVICE(nic), nd);
        pci_realize_and_unref(nic, bus_a, &error_fatal);
    }

    object_property_add_child(OBJECT(machine), "standin", OBJECT(standin));
    qdev_prop_set_uint8(standin, "board-type", vc->board_type);
    object_property_set_link(OBJECT(standin), "piix4", OBJECT(piix4),
                             &error_abort);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(standin), &error_fatal);
    memory_region_add_subregion_overlap(io, GPIO_PORT,
        sysbus_mmio_get_region(SYS_BUS_DEVICE(standin), 0), 1);
    memory_region_add_subregion_overlap(io, CMOS_PORT,
        sysbus_mmio_get_region(SYS_BUS_DEVICE(standin), 1), 1);
    if (flash_drive) {
        qdev_prop_set_drive(flash, "drive", blk_by_legacy_dinfo(flash_drive));
    }
    qdev_prop_set_uint32(flash, "num-blocks0", 7);
    qdev_prop_set_uint32(flash, "sector-length0", 64 * KiB);
    qdev_prop_set_uint32(flash, "num-blocks1", 1);
    qdev_prop_set_uint32(flash, "sector-length1", 32 * KiB);
    qdev_prop_set_uint32(flash, "num-blocks2", 2);
    qdev_prop_set_uint32(flash, "sector-length2", 8 * KiB);
    qdev_prop_set_uint32(flash, "num-blocks3", 1);
    qdev_prop_set_uint32(flash, "sector-length3", 16 * KiB);
    qdev_prop_set_uint8(flash, "width", 2);
    /* AMD unlock cycles at words 0x5555 and 0x2aaa; ids as the board page. */
    qdev_prop_set_uint16(flash, "unlock-addr0", 0x5555);
    qdev_prop_set_uint16(flash, "unlock-addr1", 0x2aaa);
    qdev_prop_set_uint16(flash, "id0", 0x20);
    qdev_prop_set_uint16(flash, "id1", 0xd5);
    qdev_prop_set_string(flash, "name", "visws.flash");
    object_property_add_child(OBJECT(machine), "flash", OBJECT(flash));
    sysbus_realize_and_unref(SYS_BUS_DEVICE(flash), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(flash), 0, FLASH_BASE);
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
    CPUState *cs;

    qemu_devices_reset(type);
    /* The local APICs reset after the devices, as on the PC. */
    CPU_FOREACH(cs) {
        x86_cpu_after_reset(X86_CPU(cs));
    }
}

/* QEMU's own ACPI hot-plug blocks have no place on this board. */
static GlobalProperty visws_compat[] = {
    { "PIIX4_PM", "memory-hotplug-support", "off" },
    { "PIIX4_PM", "acpi-pci-hotplug-with-bridge-support", "off" },
    { "PIIX4_PM", "acpi-root-pci-hotplug", "off" },
    { "PIIX4_PM", "x-not-migrate-acpi-index", "true" },
};

static void visws_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    compat_props_add(mc->compat_props, visws_compat,
                     G_N_ELEMENTS(visws_compat));
    mc->init = visws_init;
    mc->reset = visws_reset;
    mc->default_ram_size = 128 * MiB;
    mc->default_cpus = 1;
    mc->min_cpus = 1;
}

static void visws320_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);
    VisWSClass *vc = VISWS_MACHINE_CLASS(oc);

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

    mc->desc = "SGI Visual Workstation 540";
    mc->max_cpus = 4;
    mc->default_cpu_type = X86_CPU_TYPE_NAME("pentium3");
    mc->default_ram_id = "visws540.ram";
    vc->board_type = 1;
    vc->max_ram = 2 * GiB;
    vc->secondary_ide = false;
}

static const TypeInfo visws_types[] = {
    {
        .name = TYPE_VISWS_STANDIN,
        .parent = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(VisWSStandInState),
        .instance_init = standin_init,
        .class_init = standin_class_init,
    }, {
        .name = TYPE_VISWS_MACHINE,
        .parent = TYPE_X86_MACHINE,
        .abstract = true,
        .instance_size = sizeof(VisWSState),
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

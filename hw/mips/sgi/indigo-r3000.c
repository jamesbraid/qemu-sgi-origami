/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/* Indigo R3000 (IP12), described in docs/system/mips/sgi/ip12.rst. */
#include "qemu/osdep.h"
#include CONFIG_DEVICES
#include "qemu/log.h"
#include "qemu/error-report.h"
#include "qemu/bitops.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "hw/core/boards.h"
#include "hw/core/clock.h"
#include "hw/core/irq.h"
#include "hw/core/qdev.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-clock.h"
#include "hw/core/sysbus.h"
#include "hw/audio/sgi-hal1.h"
#include "hw/display/sgi-gr2.h"
#include "hw/display/sgi-lg1.h"
#include "hw/misc/sgi-hpc1.h"
#include "hw/misc/sgi-pic1.h"
#include "system/address-spaces.h"
#include "system/reset.h"
#include "target/mips/cpu.h"
#include "hw/mips/sgi/indigo.h"
#include "hw/mips/sgi/sgi-machines.h"

#define INDIGO_R3000_PIC1_BASE   0x1fa00000ULL
#define INDIGO_R3000_BANKS       3
/* The board id word, in the HPC1's window. */
#define INDIGO_R3000_ID_BASE     0x1fbd0000ULL
/* Bit 15 marks the Indigo, bits 14:12 the board revision. */
#define INDIGO_R3000_ID_INDIGO   0x8000
#define INDIGO_R3000_ID_REV_SHIFT 12
#define INDIGO_R3000_BOARD_REV   0
/* INT0 to INT5 are irq[2] to irq[7]; the CPU model raises INT0 (FPINT). */
#define INDIGO_R3000_IRQ_INT2_FIRST 3
#define INDIGO_R3000_IRQ_PIC1       7
/* The PROM's 64-word EEPROM image: address at byte 122, checksum at byte 49. */
#define INDIGO_R3000_EADDR_OFFSET 122
#define INDIGO_R3000_NVRAM_WORDS  64
#define INDIGO_R3000_SUM_WORD     24
/* An empty GIO window logs this many accesses before it goes quiet. */
#define INDIGO_R3000_LOG_CAP     16

/* A GIO window nothing answers raises PIC1's bus error; graphics is silent. */
typedef struct IndigoEmptyGio {
    const char *what;
    hwaddr base;
    DeviceState *pic1;
    bool silent;
    unsigned logged;
} IndigoEmptyGio;

typedef struct IndigoR3000State {
    IndigoMachineState parent;
    MemoryRegion board_id;
    MemoryRegion gio_empty[3];
    IndigoEmptyGio empty[3];
    DeviceState *hpc1;
    bool aud1;
} IndigoR3000State;

static const SGIModelNode *indigo_r3000_node(void)
{
    return sgi_model_find_topology("indigo-r3000")->nodes->value;
}

static uint64_t indigo_r3000_id_read(void *opaque, hwaddr addr, unsigned size)
{
    uint32_t word = INDIGO_R3000_ID_INDIGO |
                    (uint32_t)(uintptr_t)opaque << INDIGO_R3000_ID_REV_SHIFT;

    return word >> (8 * (4 - (addr & 3) - size));
}

static void indigo_r3000_id_write(void *opaque, hwaddr addr, uint64_t data,
                                  unsigned size)
{
    qemu_log_mask(LOG_GUEST_ERROR, "indigo-r3000: write to the read-only "
                  "board id word\n");
}

static const MemoryRegionOps indigo_r3000_id_ops = {
    .read = indigo_r3000_id_read,
    .write = indigo_r3000_id_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
};

static void indigo_r3000_gio_timeout(IndigoEmptyGio *w, hwaddr addr,
                                     const char *what)
{
    if (!w->silent) {
        qemu_irq_pulse(qdev_get_gpio_in(w->pic1, SGI_PIC1_IN_GIO_TIMEOUT));
    }
    if (w->logged < INDIGO_R3000_LOG_CAP) {
        w->logged++;
        qemu_log_mask(LOG_UNIMP, "indigo-r3000: %s of the %s at 0x%" HWADDR_PRIx
                      " is unanswered\n", what, w->what, w->base + addr);
    }
}

static uint64_t indigo_r3000_gio_read(void *opaque, hwaddr addr, unsigned size)
{
    indigo_r3000_gio_timeout(opaque, addr, "read");
    return 0;
}

static void indigo_r3000_gio_write(void *opaque, hwaddr addr, uint64_t data,
                                   unsigned size)
{
    indigo_r3000_gio_timeout(opaque, addr, "write");
}

static const MemoryRegionOps indigo_r3000_gio_ops = {
    .read = indigo_r3000_gio_read,
    .write = indigo_r3000_gio_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8 },
};

/* Empty windows sit below whatever a board maps over them. */
static void indigo_r3000_create_gio(IndigoR3000State *r, DeviceState *pic1)
{
    static const struct {
        const char *what;
        hwaddr base, size;
        bool silent;
    } windows[] = {
        { "graphics window", INDIGO_GFX_BASE, INDIGO_GFX_SIZE, true },
        { "option slots", INDIGO_OPTION_BASE, INDIGO_OPTION_SIZE },
        { "second HPC1 slot", 0x1fb00000ULL, 512 * KiB },
    };

    for (int i = 0; i < ARRAY_SIZE(windows); i++) {
        r->empty[i] = (IndigoEmptyGio) {
            .what = windows[i].what, .base = windows[i].base, .pic1 = pic1,
            .silent = windows[i].silent,
        };
        memory_region_init_io(&r->gio_empty[i], OBJECT(r),
                              &indigo_r3000_gio_ops, &r->empty[i],
                              "indigo-r3000.gio-empty", windows[i].size);
        memory_region_add_subregion_overlap(get_system_memory(),
                                            windows[i].base, &r->gio_empty[i],
                                            -1000);
    }
}

/* At most three banks of 4 to 32 MiB, the largest first. */
static void indigo_r3000_banks(uint64_t ram_mib, uint32_t bank[])
{
    static const unsigned sizes[] = { 32, 16, 8, 4 };

    for (int i = 0; i < INDIGO_R3000_BANKS; i++) {
        bank[i] = 0;
        for (int j = 0; j < ARRAY_SIZE(sizes); j++) {
            if (sizes[j] <= ram_mib) {
                bank[i] = sizes[j];
                ram_mib -= sizes[j];
                break;
            }
        }
    }
    g_assert(!ram_mib);
}

static DeviceState *indigo_r3000_create_pic1(MachineState *machine,
                                             MIPSCPU *cpu)
{
    DeviceState *pic1 = qdev_new(TYPE_SGI_PIC1);
    uint32_t bank[INDIGO_R3000_BANKS];

    indigo_r3000_banks(machine->ram_size / MiB, bank);
    for (int i = 0; i < INDIGO_R3000_BANKS; i++) {
        g_autofree char *name = g_strdup_printf("bank%d-mib", i);

        qdev_prop_set_uint32(pic1, name, bank[i]);
    }
    object_property_add_child(OBJECT(machine), "pic1", OBJECT(pic1));
    sgi_pic1_set_ram(SGI_PIC1(pic1), machine->ram);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(pic1), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(pic1), 0, INDIGO_R3000_PIC1_BASE);
    qdev_connect_gpio_out(pic1, SGI_PIC1_OUT_BUS_ERROR,
                          cpu->env.irq[INDIGO_R3000_IRQ_PIC1]);
    return pic1;
}

/* INT2's outputs are INT1 to INT4: local 0, local 1 and the two counters. */
static DeviceState *indigo_r3000_create_int2(MachineState *machine,
                                             MIPSCPU *cpu)
{
    DeviceState *int2 = indigo_create_int2_device(machine);

    for (int i = 0; i < 4; i++) {
        sysbus_connect_irq(SYS_BUS_DEVICE(int2), i,
                           cpu->env.irq[INDIGO_R3000_IRQ_INT2_FIRST + i]);
    }
    return int2;
}

/* The PROM's checksum of its image, which leaves out byte 49 itself. */
static uint8_t indigo_r3000_nvram_sum(DeviceState *hpc1)
{
    uint8_t sum = 0xa5;

    for (unsigned i = 0; i < INDIGO_R3000_NVRAM_WORDS; i++) {
        uint16_t word = sgi_hpc1_nvram_word(hpc1, i);

        sum ^= i == INDIGO_R3000_SUM_WORD ? word >> 8 : (word >> 8) ^ word;
        sum = rol8(sum, 1);
    }
    return sum;
}

static bool indigo_r3000_nvram_valid(DeviceState *hpc1)
{
    uint16_t word = sgi_hpc1_nvram_word(hpc1, INDIGO_R3000_SUM_WORD);

    return (uint8_t)word == indigo_r3000_nvram_sum(hpc1);
}

static bool indigo_r3000_get_aud1(Object *obj, Error **errp)
{
    return ((IndigoR3000State *)obj)->aud1;
}

static void indigo_r3000_set_aud1(Object *obj, bool value, Error **errp)
{
    ((IndigoR3000State *)obj)->aud1 = value;
}

/* The audio DSP always runs: the PROM's probe is its program's answer. */
static void indigo_r3000_create_audio(IndigoR3000State *r)
{
    MachineState *machine = MACHINE(r);
    DeviceState *audio = indigo_audio_new(machine);

    qdev_prop_set_bit(audio, "dsp-core", true);
    qdev_prop_set_uint8(audio, "audio-revision",
                        r->aud1 ? SGI_HAL1_REVISION_AUD1 :
                                  SGI_HAL1_REVISION_HAL1);
    indigo_audio_realize(machine, audio);
}

/* The HPC1's counter runs the GIO clock, 25 MHz with two Entry boards. */
static void indigo_r3000_plug(const HotplugHandler *hotplug_dev,
                              DeviceState *dev, Error **errp)
{
    ERRP_GUARD();
    IndigoR3000State *r = (IndigoR3000State *)hotplug_dev;

    indigo_plug(hotplug_dev, dev, errp);
    if (!*errp && r->parent.lg1[0] && r->parent.lg1[1]) {
        sgi_hpc1_set_slow_gio_clock(r->hpc1, true);
    }
}

static void indigo_r3000_init(MachineState *machine)
{
    IndigoR3000State *r = (IndigoR3000State *)machine;
    IndigoMachineState *s = &r->parent;
    const SGIModelNode *node = indigo_r3000_node();
    const SGIModelProcessor *processor = node->cpu_slots->value->assembly;
    DeviceState *cpu_dev;
    DeviceState *pic1;
    DeviceState *hpc1;
    DeviceState *int2;
    MIPSCPU *cpu;
    Clock *cpuclk;
    bool valid;

    indigo_check_launch(machine, "indigo-r3000", node);
    indigo_load_prom(s, node->flash->size);
    sgi_graphics_pipes_init(&s->pipes, MACHINE_GET_CLASS(s)->name,
                            sgi_model_find_topology("indigo-r3000"), 1, false,
                            &error_fatal);

    cpuclk = clock_new(OBJECT(machine), "cpu-refclk");
    clock_set_hz(cpuclk, processor->clock_hz);
    cpu_dev = qdev_new(machine->cpu_type);
    qdev_connect_clock_in(cpu_dev, "clk-in", cpuclk);
    object_property_set_bool(OBJECT(cpu_dev), "big-endian", true,
                             &error_fatal);
    qdev_realize(cpu_dev, NULL, &error_fatal);
    cpu = MIPS_CPU(cpu_dev);
    /* The R3000 has no Count or Compare, so no processor timer. */
    cpu_mips_irq_init_cpu(cpu);
    qemu_register_reset(indigo_cpu_reset, cpu);

    pic1 = indigo_r3000_create_pic1(machine, cpu);
    qdev_connect_gpio_out(pic1, SGI_PIC1_OUT_GFX_RESET,
                          qemu_allocate_irq(indigo_gfx_reset, s, 0));
    indigo_r3000_create_gio(r, pic1);
    hpc1 = indigo_create_hpc1(machine, "hpc1", INDIGO_HPC1_BASE, true);
    r->hpc1 = hpc1;
    indigo_bind_nvram(s, hpc1);
    valid = indigo_r3000_nvram_valid(hpc1);
    /* The endian register is absent: a store to it is an unanswered access. */
    sgi_hpc1_set_pre_1_5(hpc1);
    sysbus_connect_irq(SYS_BUS_DEVICE(hpc1), SGI_HPC1_OUT_ABSENT,
                       qdev_get_gpio_in(pic1, SGI_PIC1_IN_GIO_TIMEOUT));
    /* The board id word replaces the HPC1's inverted R4000 board word. */
    memory_region_init_io(&r->board_id, OBJECT(machine),
                          &indigo_r3000_id_ops,
                          (void *)(uintptr_t)INDIGO_R3000_BOARD_REV,
                          "indigo-r3000.board-id", 4);
    memory_region_add_subregion_overlap(get_system_memory(),
                                        INDIGO_R3000_ID_BASE, &r->board_id, 1);
    int2 = indigo_r3000_create_int2(machine, cpu);
    indigo_create_gio_irqs(machine, int2);
    indigo_create_scc(machine, int2);
    indigo_wire_dsp(machine, int2);
    indigo_r3000_create_audio(r);
    indigo_create_rtc(machine);
    indigo_create_scsi(machine, int2);
    indigo_create_enet(machine, int2, INDIGO_R3000_EADDR_OFFSET);
    /* The PROM reinitialises an image whose checksum is wrong. */
    if (valid) {
        uint16_t word = sgi_hpc1_nvram_word(hpc1, INDIGO_R3000_SUM_WORD);

        sgi_hpc1_set_nvram_word(hpc1, INDIGO_R3000_SUM_WORD,
                                (word & 0xff00) | indigo_r3000_nvram_sum(hpc1));
    }
}

static void indigo_r3000_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);
    HotplugHandlerClass *hc = HOTPLUG_HANDLER_CLASS(oc);

    indigo_class_init_common(oc, "indigo-r3000");
    mc->init = indigo_r3000_init;
    mc->get_hotplug_handler = indigo_get_hotplug_handler;
    hc->pre_plug = indigo_pre_plug;
    hc->plug = indigo_r3000_plug;
    /* Outside qtest, -device of a sysbus type needs the class to allow it. */
    machine_class_allow_dynamic_sysbus_dev(mc, TYPE_SGI_LG1);
    machine_class_allow_dynamic_sysbus_dev(mc, TYPE_SGI_GR2);
    object_class_property_add_bool(oc, "aud1", indigo_r3000_get_aud1,
                                   indigo_r3000_set_aud1);
    object_class_property_set_description(oc, "aud1",
        "Fit the AUD1 audio gate array, revision 10, in place of the HAL1, "
        "revision 3");
}

static const TypeInfo indigo_r3000_machine_types[] = {
    {
        .name = MACHINE_TYPE_NAME("indigo-r3000"),
        .parent = TYPE_MACHINE,
        .instance_size = sizeof(IndigoR3000State),
        .instance_finalize = indigo_instance_finalize,
        .class_init = indigo_r3000_class_init,
        .interfaces = (const InterfaceInfo[]) {
            { TYPE_HOTPLUG_HANDLER },
            { }
        },
    },
};

DEFINE_TYPES(indigo_r3000_machine_types)

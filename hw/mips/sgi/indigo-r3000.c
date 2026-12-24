/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/* The Indigo's IP12 board, described in docs/system/mips/sgi/ip12.rst. */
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

static uint64_t indigo_r3000_id_read(void *opaque, hwaddr addr, unsigned size)
{
    uint32_t word = INDIGO_R3000_ID_INDIGO |
                    (uint32_t)(uintptr_t)opaque << INDIGO_R3000_ID_REV_SHIFT;

    return word >> (8 * (4 - (addr & 3) - size));
}

static void indigo_r3000_id_write(void *opaque, hwaddr addr, uint64_t data,
                                  unsigned size)
{
    qemu_log_mask(LOG_GUEST_ERROR, "indigo: write to the read-only "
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
        qemu_log_mask(LOG_UNIMP, "indigo: %s of the %s at 0x%" HWADDR_PRIx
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
static void indigo_r3000_create_gio(IndigoMachineState *s, DeviceState *pic1)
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
        s->empty[i] = (IndigoEmptyGio) {
            .what = windows[i].what, .base = windows[i].base, .pic1 = pic1,
            .silent = windows[i].silent,
        };
        memory_region_init_io(&s->gio_empty[i], OBJECT(s),
                              &indigo_r3000_gio_ops, &s->empty[i],
                              "indigo.r3000-gio-empty", windows[i].size);
        memory_region_add_subregion_overlap(get_system_memory(),
                                            windows[i].base, &s->gio_empty[i],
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

/* The audio DSP always runs: the PROM's probe is its program's answer. */
static void indigo_r3000_create_audio(IndigoMachineState *s)
{
    MachineState *machine = MACHINE(s);
    DeviceState *audio = indigo_audio_new(machine);

    qdev_prop_set_bit(audio, "dsp-core", true);
    qdev_prop_set_uint8(audio, "audio-revision",
                        s->aud1 ? SGI_HAL1_REVISION_AUD1 :
                                  SGI_HAL1_REVISION_HAL1);
    indigo_audio_realize(machine, audio);
}

/* The HPC1's counter runs the GIO clock, 25 MHz with two Entry boards. */
void indigo_r3000_plugged(IndigoMachineState *s)
{
    if (s->lg1[0] && s->lg1[1]) {
        sgi_hpc1_set_slow_gio_clock(s->hpc1, true);
    }
}

void indigo_r3000_init(MachineState *machine)
{
    IndigoMachineState *s = (IndigoMachineState *)machine;
    const SGIModelTopology *t = sgi_model_find_topology("indigo-ip12");
    const SGIModelNode *node = t->nodes->value;
    const SGIModelProcessor *processor = node->cpu_slots->value->assembly;
    DeviceState *cpu_dev;
    DeviceState *pic1;
    DeviceState *hpc1;
    DeviceState *int2;
    MIPSCPU *cpu;
    Clock *cpuclk;
    bool valid;

    indigo_check_launch(machine, t);
    indigo_load_prom(s, node->flash->size);
    sgi_graphics_pipes_init(&s->pipes, MACHINE_GET_CLASS(s)->name, t, 1,
                            false, &error_fatal);

    cpuclk = clock_new(OBJECT(machine), "cpu-refclk");
    clock_set_hz(cpuclk, processor->clock_hz);
    cpu_dev = qdev_new(machine->cpu_type);
    qdev_connect_clock_in(cpu_dev, "clk-in", cpuclk);
    object_property_set_bool(OBJECT(cpu_dev), "big-endian", true,
                             &error_fatal);
    /* The R3000's branch and its delay slot, one cycle each. */
    qdev_prop_set_uint32(cpu_dev, "self-loop-cycles", 2);
    qdev_realize(cpu_dev, NULL, &error_fatal);
    cpu = MIPS_CPU(cpu_dev);
    /* The R3000 has no Count or Compare, so no processor timer. */
    cpu_mips_irq_init_cpu(cpu);
    qemu_register_reset(indigo_cpu_reset, cpu);

    pic1 = indigo_r3000_create_pic1(machine, cpu);
    qdev_connect_gpio_out(pic1, SGI_PIC1_OUT_GFX_RESET,
                          qemu_allocate_irq(indigo_gfx_reset, s, 0));
    indigo_r3000_create_gio(s, pic1);
    hpc1 = indigo_create_hpc1(machine, "hpc1", INDIGO_HPC1_BASE, true);
    s->hpc1 = hpc1;
    indigo_bind_nvram(s, hpc1);
    valid = indigo_r3000_nvram_valid(hpc1);
    /* The endian register is absent: a store to it is an unanswered access. */
    sgi_hpc1_set_pre_1_5(hpc1);
    sysbus_connect_irq(SYS_BUS_DEVICE(hpc1), SGI_HPC1_OUT_ABSENT,
                       qdev_get_gpio_in(pic1, SGI_PIC1_IN_GIO_TIMEOUT));
    /* The board id word replaces the HPC1's inverted R4000 board word. */
    memory_region_init_io(&s->board_id, OBJECT(machine),
                          &indigo_r3000_id_ops,
                          (void *)(uintptr_t)INDIGO_R3000_BOARD_REV,
                          "indigo.r3000-board-id", 4);
    memory_region_add_subregion_overlap(get_system_memory(),
                                        INDIGO_R3000_ID_BASE, &s->board_id, 1);
    int2 = indigo_r3000_create_int2(machine, cpu);
    indigo_create_gio_irqs(machine, int2);
    indigo_create_scc(machine, int2);
    indigo_wire_dsp(machine, int2);
    indigo_r3000_create_audio(s);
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

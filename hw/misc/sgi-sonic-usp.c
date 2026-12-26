/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Sonic Solutions USP PCI audio board: identity, memory window and control
 * block.
 *
 * The board carries four DSPs (hw/misc/sgi-sonic-usp-dsp.c), a SCSI
 * controller and an EPROM that the window reaches. The SCSI controller and
 * the EPROM are not modelled yet; a guest access to them is logged as
 * unimplemented and reads zero.
 *
 * Hardware reference: docs/system/mips/sgi/hardware/sonic-usp.rst.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qapi/error.h"
#include "qemu/units.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/core/resettable.h"
#include "hw/misc/sgi-sonic-usp.h"
#include "hw/core/irq.h"
#include "hw/pci/pci_device.h"
#include "hw/scsi/esp.h"
#include "migration/vmstate.h"
#include "qemu/audio.h"
#include "qemu/error-report.h"
#include "qemu/target-info.h"
#include "qom/object.h"

#define TYPE_SGI_SONIC_USP "sgi-sonic-usp"
OBJECT_DECLARE_TYPE(SonicUSPState, SonicUSPClass, SGI_SONIC_USP)

#define SONIC_VENDOR_ID     0x1263
#define SONIC_USP_DEVICE_ID 0x00c9

#define OUT_FRAMES          4096
#define OUT_HZ              48000

#define WINDOW_BAR          1
#define WINDOW_SIZE         (1 * MiB)

#define CSR_BASE            0x80000
#define CSR_SIZE            0x80
#define DSP_BASE            0xa0000
#define DSP_STRIDE          0x20
#define DSP_PORTS           SONIC_USP_DSPS
#define SCSI_BASE           0xa0080
#define SCSI_SIZE           0x40
#define EPROM_BASE          0xe0000

/* Control block offsets. */
#define CSR_FRAME0          0x00
#define CSR_FRAME1          0x04
#define CSR_INT_STATUS      0x08
#define CSR_EEPROM          0x40
#define CSR_CLOCK           0x48
#define CSR_SCSI_GLUE       0x4c
#define CSR_SCSI_STATUS     0x50
#define CSR_MISC            0x54
#define CSR_RESET           0x7c

#define MISC_IRQ_ENABLE     (1u << 0)
#define MISC_SCSI_DRAM      (1u << 1)
#define MISC_COMMAND_MODE   (1u << 3)
#define INT_SCSI            (1u << 4)

/* The EEPROM is bit-banged through the byte of the word at CSR_EEPROM. */
#define EE_DI               0x01    /* data to the part */
#define EE_DO               0x02    /* data from the part */
#define EE_CLK              0x04
#define EE_CS               0x10
#define EE_SIZE             0x200
#define EE_READY            0xa0

enum { EE_CMD, EE_ADDR_HI, EE_ADDR_LO, EE_DATA_IN, EE_OUT };

#define RESET_DSPS          (1u << 0)
#define RESET_SCSI          (1u << 2)

struct SonicUSPClass {
    PCIDeviceClass parent_class;
    ResettablePhases parent_phases;
};

struct SonicUSPState {
    PCIDevice parent_obj;

    MemoryRegion window;
    /* The byte of each stored register, by offset / 4. */
    uint8_t csr[CSR_SIZE / 4];
    SonicUspShared shared;
    SysBusESPState esp;
    bool scsi_irq;
    MemoryRegion dram;
    uint32_t dram_kwords;
    SonicUspDsp dsp[SONIC_USP_DSPS];

    uint8_t ee_mem[EE_SIZE];
    uint8_t ee_pins, ee_phase, ee_cmd, ee_shift, ee_bits, ee_out, ee_left;
    uint16_t ee_addr;
    bool ee_dout;
    uint32_t eeprom_serial;

    AudioBackend *audio_be;
    SWVoiceOut *voice;
    int32_t out[OUT_FRAMES * 2];
    uint32_t out_head, out_count;
    /* What DSP 2 has played, readable as properties for the tests. */
    uint64_t frames_out;
    uint32_t last_left;
};

static bool csr_stored(hwaddr off)
{
    switch (off) {
    case CSR_FRAME0:
    case CSR_FRAME1:
    case CSR_CLOCK:
    case CSR_SCSI_GLUE:
    case CSR_MISC:
    case CSR_RESET:
        return true;
    default:
        return false;
    }
}

static void ee_start(SonicUSPState *s)
{
    s->ee_phase = EE_CMD;
    s->ee_bits = 0;
    s->ee_dout = false;
}

static void ee_send(SonicUSPState *s, uint8_t val)
{
    s->ee_phase = EE_OUT;
    s->ee_out = val;
    s->ee_left = 8;
}

/* A byte the host has clocked in. */
static void ee_byte(SonicUSPState *s, uint8_t b)
{
    switch (s->ee_phase) {
    case EE_CMD:
        s->ee_cmd = b;
        switch (b) {
        case 0xc8:
            ee_send(s, EE_READY);
            break;
        case 0xc9:
        case 0xc1:
            s->ee_phase = EE_ADDR_HI;
            break;
        case 0x84:
        case 0x86:
            break;              /* taken, with no effect the model knows */
        default:
            qemu_log_mask(LOG_UNIMP, "sgi-sonic-usp: EEPROM command 0x%02x\n",
                          b);
            break;
        }
        break;
    case EE_ADDR_HI:
        s->ee_addr = b << 8;
        s->ee_phase = EE_ADDR_LO;
        break;
    case EE_ADDR_LO:
        s->ee_addr |= b;
        if (s->ee_cmd == 0xc9) {
            ee_send(s, s->ee_mem[s->ee_addr % EE_SIZE]);
        } else {
            s->ee_phase = EE_DATA_IN;
        }
        break;
    case EE_DATA_IN:
        s->ee_mem[s->ee_addr % EE_SIZE] = b;
        s->ee_phase = EE_CMD;
        break;
    }
}

/*
 * The part takes a bit on each rising clock edge while selected, and puts the
 * next output bit up after each falling edge, most significant bit first.
 */
static void ee_write(SonicUSPState *s, uint8_t pins)
{
    uint8_t old = s->ee_pins;

    s->ee_pins = pins;
    if (!(pins & EE_CS)) {
        ee_start(s);
        return;
    }
    if (!(old & EE_CS)) {
        ee_start(s);
    }
    if (!(old & EE_CLK) && (pins & EE_CLK)) {
        if (s->ee_phase != EE_OUT) {
            s->ee_shift = s->ee_shift << 1 | (pins & EE_DI);
            if (++s->ee_bits == 8) {
                s->ee_bits = 0;
                ee_byte(s, s->ee_shift);
            }
        }
    } else if ((old & EE_CLK) && !(pins & EE_CLK) && s->ee_phase == EE_OUT) {
        if (s->ee_left == 0) {
            ee_start(s);
        } else {
            s->ee_dout = s->ee_out & 0x80;
            s->ee_out <<= 1;
            s->ee_left--;
        }
    }
}

static void ee_reset(SonicUSPState *s)
{
    s->ee_pins = 0;
    ee_start(s);
}

static void log_unimp(const char *what, hwaddr addr, bool write)
{
    qemu_log_mask(LOG_UNIMP, "sgi-sonic-usp: %s of unmodelled %s, window "
                  "offset 0x%05" HWADDR_PRIx "\n",
                  write ? "write" : "read", what, addr);
}

static bool in_dsp_ports(hwaddr addr)
{
    return addr >= DSP_BASE && addr < DSP_BASE + DSP_PORTS * DSP_STRIDE;
}

/* The board interrupt line: enabled, and a DSP or the SCSI part asks. */
static void usp_update_irq(SonicUSPState *s)
{
    bool level = s->scsi_irq;

    for (unsigned int i = 0; i < DSP_PORTS; i++) {
        level |= sonic_usp_dsp_irq(&s->dsp[i]);
    }
    pci_set_irq(PCI_DEVICE(s), level && (s->csr[CSR_MISC / 4] &
                                         MISC_IRQ_ENABLE));
}

static void usp_pin_changed(void *opaque)
{
    usp_update_irq(opaque);
}

static void usp_scsi_irq(void *opaque, int n, int level)
{
    SonicUSPState *s = opaque;

    s->scsi_irq = level;
    usp_update_irq(s);
}

/* DMA request: the DSP takes it as IRQA, which is inferred from its program. */
static void usp_scsi_drq(void *opaque, int n, int level)
{
    SonicUSPState *s = opaque;

    s->shared.drq = level;
    sonic_usp_dsp_irqa(&s->dsp[0]);
}

static void usp_scsi_reset(SonicUSPState *s)
{
    esp_hard_reset(&s->esp.esp);
    qemu_irq_lower(s->esp.esp.irq);
    /* Nothing on the board gates the controller's DMA, so it is always on. */
    qemu_irq_raise(qdev_get_gpio_in(DEVICE(&s->esp), 1));
}

/*
 * A 16-bit move at the DSP's data port is two bytes of the pseudo-DMA port,
 * the first in the high half. The port's registers are in target byte order.
 */
static MemOp usp_pdma_op(void)
{
    return MO_16 | (target_big_endian() ? MO_BE : MO_LE);
}

static uint32_t usp_scsi_pdma_read(void *opaque)
{
    SonicUSPState *s = opaque;
    uint64_t val = 0;

    memory_region_dispatch_read(&s->esp.pdma, 0, &val, usp_pdma_op(),
                                MEMTXATTRS_UNSPECIFIED);
    return val & 0xffff;
}

static void usp_scsi_pdma_write(void *opaque, uint32_t val)
{
    SonicUSPState *s = opaque;

    memory_region_dispatch_write(&s->esp.pdma, 0, val, usp_pdma_op(),
                                 MEMTXATTRS_UNSPECIFIED);
}

/*
 * With miscellaneous control bit 1 set, a column read of the dynamic RAM
 * moves a word between the controller and that cell (inferred); the phase
 * says which way.
 */
static void usp_scsi_dram(void *opaque, uint32_t *cell)
{
    SonicUSPState *s = opaque;
    uint8_t phase = s->esp.esp.rregs[ESP_RSTAT] & 7;

    if (!(s->csr[CSR_MISC / 4] & MISC_SCSI_DRAM) || !s->shared.drq) {
        return;
    }
    if (phase == STAT_DI) {
        *cell = usp_scsi_pdma_read(s) << 8;
    } else if (phase == STAT_DO) {
        usp_scsi_pdma_write(s, *cell >> 8);
    }
}

static void usp_out_flush(SonicUSPState *s)
{
    while (s->voice && s->out_count) {
        uint32_t n = MIN(s->out_count, OUT_FRAMES - s->out_head);
        size_t took = audio_be_write(s->audio_be, s->voice,
                                     &s->out[2 * s->out_head], n * 8) / 8;

        s->out_head = (s->out_head + took) % OUT_FRAMES;
        s->out_count -= took;
        if (!took) {
            break;
        }
    }
}

static void usp_out_callback(void *opaque, int avail)
{
    usp_out_flush(opaque);
}

/* Output channels 1 and 2 are the host's left and right; a full queue drops. */
static void usp_audio_out(void *opaque, const int32_t *slots)
{
    SonicUSPState *s = opaque;
    uint32_t at = (s->out_head + s->out_count) % OUT_FRAMES;

    s->frames_out++;
    s->last_left = slots[0] & 0xffffff;
    if (!s->voice || s->out_count == OUT_FRAMES) {
        return;
    }
    s->out[2 * at] = slots[0] * 256;
    s->out[2 * at + 1] = slots[1] * 256;
    s->out_count++;
    usp_out_flush(s);
}

/* The test register and the two reserved ones are not described. */
static bool scsi_reg_known(unsigned int reg)
{
    return reg != 0xa && reg != 0xd && reg != 0xf;
}

static void usp_reset_control(SonicUSPState *s, uint8_t old, uint8_t val)
{
    if ((old ^ val) & RESET_DSPS) {
        for (unsigned int i = 0; i < DSP_PORTS; i++) {
            sonic_usp_dsp_set_reset(&s->dsp[i], val & RESET_DSPS);
        }
        usp_update_irq(s);
    }
    if ((val & ~old) & RESET_SCSI) {
        usp_scsi_reset(s);
        usp_update_irq(s);
    }
}

/* Name the unmodelled part of the window an access reaches. */
static const char *unmodelled_name(hwaddr addr)
{
    if (addr >= SCSI_BASE && addr < SCSI_BASE + SCSI_SIZE) {
        return "SCSI controller register";
    }
    if (addr >= EPROM_BASE) {
        return "EPROM window";
    }
    if (addr >= CSR_BASE && addr < CSR_BASE + CSR_SIZE) {
        return "control block register";
    }
    return "window region";
}

/*
 * A register is the byte at the first address of its word, which this
 * little-endian device sees as bits 7:0: with the window's swap bit set the
 * Bridge keeps bytes in address order and a store of value << 24 puts it there.
 */
static uint64_t usp_read(void *opaque, hwaddr addr, unsigned size)
{
    SonicUSPState *s = opaque;
    hwaddr csr = addr - CSR_BASE;

    if (in_dsp_ports(addr)) {
        hwaddr off = addr - DSP_BASE;

        return (uint32_t)sonic_usp_dsp_host_read(&s->dsp[off / DSP_STRIDE],
                                                (off % DSP_STRIDE) / 4);
    }

    if (addr >= SCSI_BASE && addr < SCSI_BASE + SCSI_SIZE &&
        scsi_reg_known((addr - SCSI_BASE) / 4)) {
        return (uint32_t)esp_reg_read(&s->esp.esp, (addr - SCSI_BASE) / 4);
    }
    if (addr >= CSR_BASE && addr < CSR_BASE + CSR_SIZE) {
        if (csr_stored(csr)) {
            return (uint32_t)s->csr[csr / 4];
        }
        /* The other bits are unknown and read zero. */
        if (csr == CSR_INT_STATUS) {
            return s->scsi_irq ? (uint32_t)INT_SCSI : 0;
        }
        if (csr == CSR_SCSI_STATUS) {
            return 0;           /* read after each SCSI write, never tested */
        }
        if (csr == CSR_EEPROM) {
            return (s->ee_pins & ~EE_DO) | (s->ee_dout ? EE_DO : 0);
        }
    }
    log_unimp(unmodelled_name(addr), addr, false);
    return 0;
}

static void usp_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    SonicUSPState *s = opaque;
    hwaddr csr = addr - CSR_BASE;

    if (in_dsp_ports(addr)) {
        hwaddr off = addr - DSP_BASE;

        if (val & 0xffffff00) {
            log_unimp("bits 31:8 of a DSP host port register", addr, true);
        }
        sonic_usp_dsp_host_write(&s->dsp[off / DSP_STRIDE],
                                 (off % DSP_STRIDE) / 4, val & 0xff);
        return;
    }
    if (addr >= SCSI_BASE && addr < SCSI_BASE + SCSI_SIZE &&
        scsi_reg_known((addr - SCSI_BASE) / 4)) {
        unsigned int reg = (addr - SCSI_BASE) / 4;

        if (val & 0xffffff00) {
            log_unimp("bits 31:8 of a SCSI controller register", addr, true);
        }
        esp_reg_write(&s->esp.esp, reg, val & 0xff);
        return;
    }
    if (addr >= CSR_BASE && addr < CSR_BASE + CSR_SIZE) {
        if (csr_stored(csr)) {
            uint8_t old = s->csr[csr / 4];

            if (val & 0xffffff00) {
                log_unimp("bits 31:8 of a control block register", addr, true);
            }
            s->csr[csr / 4] = val & 0xff;
            if (csr == CSR_RESET) {
                usp_reset_control(s, old, val & 0xff);
            }
            if (csr == CSR_MISC) {
                for (unsigned int i = 0; i < DSP_PORTS; i++) {
                    sonic_usp_dsp_set_command_mode(&s->dsp[i], val &
                                                   MISC_COMMAND_MODE);
                }
                usp_update_irq(s);
            }
            return;
        }
        if (csr == CSR_INT_STATUS) {
            qemu_log_mask(LOG_GUEST_ERROR, "sgi-sonic-usp: write to the "
                          "read-only interrupt status\n");
            return;
        }
        if (csr == CSR_EEPROM) {
            if (val & 0xffffff00) {
                log_unimp("bits 31:8 of the EEPROM word", addr, true);
            }
            ee_write(s, val & 0xff);
            return;
        }
    }
    log_unimp(unmodelled_name(addr), addr, true);
}

/*
 * The library and the driver access the window in 32-bit words only; the
 * behaviour of a narrower access is not known, so it is refused and logged.
 */
static const MemoryRegionOps usp_window_ops = {
    .read = usp_read,
    .write = usp_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void usp_realize(PCIDevice *dev, Error **errp)
{
    SonicUSPState *s = SGI_SONIC_USP(dev);
    Error *audio_err = NULL;
    uint64_t dim;

    /* K words of 24 bits: 512 x 512, 1024 x 1024, 2048 x 2048, 4096 x 4096. */
    switch (s->dram_kwords) {
    case 256:
    case 1024:
    case 4096:
    case 16384:
        break;
    default:
        error_setg(errp, "dram-kwords must be 256, 1024, 4096 or 16384");
        return;
    }
    dim = (s->dram_kwords == 256) ? 512 : (s->dram_kwords == 1024) ? 1024 :
          (s->dram_kwords == 4096) ? 2048 : 4096;
    if (!memory_region_init_ram(&s->dram, OBJECT(dev), "sgi-sonic-usp.dram",
                                dim * dim * sizeof(uint32_t), errp)) {
        return;
    }
    s->shared.dram = memory_region_get_ram_ptr(&s->dram);
    s->shared.dram_dim = dim;

    /* Erased, except what the library reads: the ID, revision and serial. */
    memset(s->ee_mem, 0xff, sizeof(s->ee_mem));
    memcpy(&s->ee_mem[0x1cc], "HDLA", 4);
    s->ee_mem[0x1d0] = 'A';
    s->ee_mem[0x1d1] = 3;
    stl_be_p(&s->ee_mem[0x1fc], s->eeprom_serial);

    if (!sysbus_realize(SYS_BUS_DEVICE(&s->esp), errp)) {
        return;
    }
    /* The page rates the controller's identity unknown, so none is given. */
    s->esp.esp.chip_id = 0;
    sysbus_connect_irq(SYS_BUS_DEVICE(&s->esp), 0,
                       qemu_allocate_irq(usp_scsi_irq, s, 0));
    sysbus_connect_irq(SYS_BUS_DEVICE(&s->esp), 1,
                       qemu_allocate_irq(usp_scsi_drq, s, 0));
    s->shared.scsi_read = usp_scsi_pdma_read;
    s->shared.scsi_write = usp_scsi_pdma_write;
    s->shared.scsi_dram = usp_scsi_dram;
    s->shared.scsi_opaque = s;
    s->shared.audio_out = usp_audio_out;
    s->shared.audio_opaque = s;
    qemu_irq_raise(qdev_get_gpio_in(DEVICE(&s->esp), 1));

    memory_region_init_io(&s->window, OBJECT(dev), &usp_window_ops, s,
                          "sgi-sonic-usp.window", WINDOW_SIZE);
    pci_register_bar(dev, WINDOW_BAR, PCI_BASE_ADDRESS_SPACE_MEMORY,
                     &s->window);
    /* The board's subsystem IDs are unknown; undo QEMU's default ones. */
    pci_set_word(dev->config + PCI_SUBSYSTEM_VENDOR_ID, 0);
    pci_set_word(dev->config + PCI_SUBSYSTEM_ID, 0);
    pci_config_set_interrupt_pin(dev->config, 1);
    for (unsigned int i = 0; i < DSP_PORTS; i++) {
        sonic_usp_dsp_init(&s->dsp[i], i, &s->shared, usp_pin_changed, s);
    }
    if (!audio_be_check(&s->audio_be, &audio_err)) {
        warn_report_err(audio_err);
        s->audio_be = NULL;
    } else {
        struct audsettings as = {
            .freq = OUT_HZ,
            .nchannels = 2,
            .fmt = AUDIO_FORMAT_S32,
            .big_endian = HOST_BIG_ENDIAN,
        };

        s->voice = audio_be_open_out(s->audio_be, s->voice,
                                     "Sonic USP audio output", s,
                                     usp_out_callback, &as);
        if (s->voice) {
            audio_be_set_active_out(s->audio_be, s->voice, true);
        }
    }
}

static void usp_exit(PCIDevice *dev)
{
    SonicUSPState *s = SGI_SONIC_USP(dev);

    for (unsigned int i = 0; i < DSP_PORTS; i++) {
        sonic_usp_dsp_finalize(&s->dsp[i]);
    }
    qdev_unrealize(DEVICE(&s->esp));
    if (s->voice) {
        audio_be_close_out(s->audio_be, s->voice);
        s->voice = NULL;
    }
}

static void usp_init(Object *obj)
{
    SonicUSPState *s = SGI_SONIC_USP(obj);

    object_initialize_child(obj, "esp", &s->esp, TYPE_SYSBUS_ESP);
    object_property_add_uint64_ptr(obj, "frames-out", &s->frames_out,
                                   OBJ_PROP_FLAG_READ);
    object_property_add_uint32_ptr(obj, "last-left", &s->last_left,
                                   OBJ_PROP_FLAG_READ);
}

static void usp_reset_hold(Object *obj, ResetType type)
{
    SonicUSPState *s = SGI_SONIC_USP(obj);
    SonicUSPClass *c = SGI_SONIC_USP_GET_CLASS(obj);

    if (c->parent_phases.hold) {
        c->parent_phases.hold(obj, type);
    }
    memset(s->csr, 0, sizeof(s->csr));
    s->shared.pb14 = true;
    ee_reset(s);
    usp_scsi_reset(s);
    for (unsigned int i = 0; i < DSP_PORTS; i++) {
        sonic_usp_dsp_set_reset(&s->dsp[i], false);
        sonic_usp_dsp_set_command_mode(&s->dsp[i], false);
    }
    usp_update_irq(s);
}

static const VMStateDescription vmstate_sonic_usp = {
    .name = "sgi-sonic-usp",
    .version_id = 2,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_PCI_DEVICE(parent_obj, SonicUSPState),
        VMSTATE_UINT8_ARRAY(csr, SonicUSPState, CSR_SIZE / 4),
        VMSTATE_UINT32_ARRAY_V(shared.ram, SonicUSPState, USP_SHARED_WORDS, 2),
        VMSTATE_BOOL(shared.pb14, SonicUSPState),
        VMSTATE_BOOL_V(scsi_irq, SonicUSPState, 2),
        VMSTATE_BOOL(shared.drq, SonicUSPState),
        VMSTATE_UINT32_ARRAY(shared.ssram, SonicUSPState, USP_SSRAM_WORDS),
        VMSTATE_UINT8_ARRAY(ee_mem, SonicUSPState, EE_SIZE),
        VMSTATE_UINT8(ee_pins, SonicUSPState),
        VMSTATE_UINT8(ee_phase, SonicUSPState),
        VMSTATE_UINT8(ee_cmd, SonicUSPState),
        VMSTATE_UINT8(ee_shift, SonicUSPState),
        VMSTATE_UINT8(ee_bits, SonicUSPState),
        VMSTATE_UINT8(ee_out, SonicUSPState),
        VMSTATE_UINT8(ee_left, SonicUSPState),
        VMSTATE_UINT16(ee_addr, SonicUSPState),
        VMSTATE_BOOL(ee_dout, SonicUSPState),
        VMSTATE_SONIC_USP_DSP_ARRAY(dsp, SonicUSPState, SONIC_USP_DSPS, 2),
        VMSTATE_END_OF_LIST()
    }
};

static const Property usp_properties[] = {
    DEFINE_PROP_UINT32("dram-kwords", SonicUSPState, dram_kwords, 256),
    DEFINE_PROP_UINT32("eeprom-serial", SonicUSPState, eeprom_serial, 2000),
    DEFINE_AUDIO_PROPERTIES(SonicUSPState, audio_be),
};

static void usp_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    PCIDeviceClass *k = PCI_DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);
    SonicUSPClass *c = SGI_SONIC_USP_CLASS(klass);

    k->realize = usp_realize;
    k->exit = usp_exit;
    k->vendor_id = SONIC_VENDOR_ID;
    k->device_id = SONIC_USP_DEVICE_ID;
    k->class_id = PCI_CLASS_MULTIMEDIA_OTHER;
    dc->desc = "Sonic Solutions USP audio board";
    dc->vmsd = &vmstate_sonic_usp;
    device_class_set_props(dc, usp_properties);
    set_bit(DEVICE_CATEGORY_SOUND, dc->categories);
    resettable_class_set_parent_phases(rc, NULL, usp_reset_hold, NULL,
                                       &c->parent_phases);
}

static const TypeInfo usp_info = {
    .name = TYPE_SGI_SONIC_USP,
    .parent = TYPE_PCI_DEVICE,
    .instance_size = sizeof(SonicUSPState),
    .instance_init = usp_init,
    .class_size = sizeof(SonicUSPClass),
    .class_init = usp_class_init,
    .interfaces = (const InterfaceInfo[]) {
        { INTERFACE_CONVENTIONAL_PCI_DEVICE },
        { },
    },
};

static void sonic_usp_register_types(void)
{
    type_register_static(&usp_info);
}

type_init(sonic_usp_register_types)

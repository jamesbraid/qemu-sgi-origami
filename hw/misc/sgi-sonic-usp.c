/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Sonic Solutions USP PCI audio board: identity, memory window and control
 * block.
 *
 * The board carries four DSPs (hw/misc/sgi-sonic-usp-dsp.c), a SCSI
 * controller with a FIFO to DSP 0, and an EPROM that is not modelled.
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
#include "migration/blocker.h"
#include "migration/vmstate.h"
#include "exec/icount.h"
#include "qemu/audio.h"
#include "qemu/error-report.h"
#include "qemu/main-loop.h"
#include "system/runstate.h"
#include "qemu/target-info.h"
#include "system/qtest.h"
#include "qom/object.h"

#define TYPE_SGI_SONIC_USP "sgi-sonic-usp"
OBJECT_DECLARE_TYPE(SonicUSPState, SonicUSPClass, SGI_SONIC_USP)

#define SONIC_VENDOR_ID     0x1263
#define SONIC_USP_DEVICE_ID 0x00c9

#define FIFO_BYTES          1024    /* between the SCSI controller and DSP 0 */
#define FIFO_HALF           (FIFO_BYTES / 2)
#define FIFO_IDLE           0xff    /* not a bus phase */
#define OUT_FRAMES          4096
#define OUT_BATCH           64      /* frames between two wakes of the main loop */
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
#define RESET_FIFO          (1u << 2)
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
    qemu_irq esp_irq, esp_drq;
    bool scsi_irq, scsi_drq;
    uint32_t write_left, read_left;     /* see scsi_look() */
    /* The FIFO, and the bus phase that uses it: STAT_DI, STAT_DO or idle. */
    uint8_t fifo[FIFO_BYTES];
    uint32_t fifo_head, fifo_count;
    uint8_t fifo_phase;
    bool fifo_busy;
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
    uint32_t last_left, last_right;
    char *dsp_engine;
    OnOffAuto dsp_thread;
    Error *migration_blocker;
    VMChangeStateEntry *vm_state;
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
    SonicUSPState *s = opaque;

    if (bql_locked()) {
        usp_update_irq(s);
    } else {
        qemu_bh_schedule(s->shared.bh);
    }
}

static void usp_scsi_irq(void *opaque, int n, int level)
{
    SonicUSPState *s = opaque;

    sonic_usp_lock(&s->shared);
    s->scsi_irq = level;
    usp_update_irq(s);
    sonic_usp_unlock(&s->shared);
}

/* The controller may be in the middle of a command, so serve it later. */
static void usp_scsi_drq(void *opaque, int n, int level)
{
    SonicUSPState *s = opaque;

    qatomic_set(&s->scsi_drq, level);
    if (level && s->shared.bh) {
        qemu_bh_schedule(s->shared.bh);
    }
}

static uint32_t scsi_count(SonicUSPState *s)
{
    const uint8_t *regs = s->esp.esp.rregs;

    return regs[ESP_TCLO] | regs[ESP_TCMID] << 8 | regs[ESP_TCHI] << 16;
}

/*
 * How much of a write the controller has still to take. Its model leaves the
 * request up after the last byte, and a byte it took then would be lost.
 */
static uint32_t scsi_write_left(SonicUSPState *s)
{
    uint32_t count = scsi_count(s);

    return count - MIN(count, fifo8_num_used(&s->esp.esp.fifo));
}

/* DSP 0's thread has no lock for the controller: keep what it looks at. */
static void scsi_look(SonicUSPState *s)
{
    qatomic_set(&s->write_left, scsi_write_left(s));
    qatomic_set(&s->read_left,
                scsi_count(s) + fifo8_num_used(&s->esp.esp.fifo));
}

static void usp_scsi_reset(SonicUSPState *s)
{
    esp_hard_reset(&s->esp.esp);
    qemu_irq_lower(s->esp.esp.irq);
    scsi_look(s);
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

static void fifo_push(SonicUSPState *s, uint32_t val)
{
    for (int shift = 8; shift >= 0; shift -= 8) {
        s->fifo[(s->fifo_head + s->fifo_count++) % FIFO_BYTES] = val >> shift;
    }
}

static uint32_t fifo_pop(SonicUSPState *s)
{
    uint32_t val = 0;

    for (unsigned int i = 0; i < 2; i++) {
        val = val << 8 | s->fifo[s->fifo_head];
        s->fifo_head = (s->fifo_head + 1) % FIFO_BYTES;
        s->fifo_count--;
    }
    return val;
}

static bool fifo_has_word(const SonicUSPState *s)
{
    return s->fifo_phase == STAT_DI && s->fifo_count >= 2;
}

static bool fifo_has_room(const SonicUSPState *s)
{
    return s->fifo_phase == STAT_DO && s->fifo_count <= FIFO_BYTES - 2;
}

/* The controller reports the end of a read once the FIFO has taken it all. */
static bool scsi_read_fits(SonicUSPState *s)
{
    return qatomic_read(&s->read_left) + s->fifo_count <= FIFO_BYTES;
}

/* DSP 0's IRQA: there is half a FIFO to read, or room for half to write. */
static void fifo_update_irqa(SonicUSPState *s)
{
    bool level = (s->fifo_phase == STAT_DI && s->fifo_count >= FIFO_HALF) ||
                 (s->fifo_phase == STAT_DO && s->fifo_count <= FIFO_HALF &&
                  qatomic_read(&s->write_left) > s->fifo_count);

    if (level != s->shared.irqa) {
        s->shared.irqa = level;
        sonic_usp_dsp_irqa(&s->dsp[0]);
    }
}

/* Move what the controller asks for, with the BQL and the board's lock. */
static void fifo_serve(SonicUSPState *s)
{
    if (s->fifo_busy) {
        return;
    }
    s->fifo_busy = true;
    while (s->scsi_drq) {
        uint8_t phase = s->esp.esp.rregs[ESP_RSTAT] & 7;

        if (phase == STAT_DO && !scsi_write_left(s)) {
            break;
        }
        if (phase == STAT_DI || phase == STAT_DO) {
            s->fifo_phase = phase;
        }
        if (phase == STAT_DI && s->fifo_count <= FIFO_BYTES - 2) {
            fifo_push(s, usp_scsi_pdma_read(s));
        } else if (phase == STAT_DO && s->fifo_count >= 2) {
            usp_scsi_pdma_write(s, fifo_pop(s));
        } else {
            break;
        }
    }
    s->fifo_busy = false;
    scsi_look(s);
    fifo_update_irqa(s);
}

/* DSP 0 has moved a word: the controller may go on. */
static void fifo_moved(SonicUSPState *s)
{
    fifo_update_irqa(s);
    if (qatomic_read(&s->scsi_drq)) {
        if (bql_locked()) {
            fifo_serve(s);
        } else if (s->fifo_phase == STAT_DO || s->fifo_count <= FIFO_HALF ||
                   scsi_read_fits(s)) {
            qemu_bh_schedule(s->shared.bh);
        }
    }
}

static uint32_t usp_scsi_read(void *opaque)
{
    SonicUSPState *s = opaque;
    uint32_t val;

    if (!fifo_has_word(s)) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-sonic-usp: read of an empty SCSI "
                      "FIFO\n");
        return 0;
    }
    val = fifo_pop(s);
    fifo_moved(s);
    return val;
}

static void usp_scsi_write(void *opaque, uint32_t val)
{
    SonicUSPState *s = opaque;

    if (!fifo_has_room(s)) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-sonic-usp: write to a SCSI FIFO "
                      "that takes none\n");
        return;
    }
    fifo_push(s, val);
    fifo_moved(s);
}

/*
 * With miscellaneous control bit 1 set, a read in the data port's window
 * moves a word between the FIFO and the dynamic RAM cell at that column.
 */
static bool usp_scsi_dram(void *opaque, uint32_t *cell)
{
    SonicUSPState *s = opaque;

    if (!(s->csr[CSR_MISC / 4] & MISC_SCSI_DRAM)) {
        return false;
    }
    if (fifo_has_word(s)) {
        *cell = fifo_pop(s) << 8;
        fifo_moved(s);
    } else if (fifo_has_room(s)) {
        fifo_push(s, *cell >> 8);
        fifo_moved(s);
    }
    return true;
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
    SonicUSPState *s = opaque;

    sonic_usp_lock(&s->shared);
    usp_out_flush(s);
    sonic_usp_unlock(&s->shared);
}

/* What the board's thread leaves for the main loop; locking serves a call. */
static void usp_bh(void *opaque)
{
    SonicUSPState *s = opaque;

    if (!runstate_is_running()) {
        return;                 /* usp_vm_state() schedules it again */
    }
    sonic_usp_lock(&s->shared);
    fifo_serve(s);
    usp_update_irq(s);
    usp_out_flush(s);
    sonic_usp_unlock(&s->shared);
}

/* Output channels 1 and 2 are the host's left and right; a full queue drops. */
static void usp_audio_out(void *opaque, const int32_t *slots)
{
    SonicUSPState *s = opaque;
    uint32_t at = (s->out_head + s->out_count) % OUT_FRAMES;

    s->frames_out++;
    s->last_left = slots[0] & 0xffffff;
    s->last_right = slots[1] & 0xffffff;
    if (!s->voice || s->out_count == OUT_FRAMES) {
        return;
    }
    s->out[2 * at] = slots[0] * 256;
    s->out[2 * at + 1] = slots[1] * 256;
    s->out_count++;
    if (bql_locked()) {
        usp_out_flush(s);
    } else if (s->out_count % OUT_BATCH == 0) {
        qemu_bh_schedule(s->shared.bh);
    }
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
    if (val & RESET_FIFO) {
        s->fifo_count = 0;
        s->fifo_phase = FIFO_IDLE;
        fifo_update_irqa(s);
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
        fifo_serve(s);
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

static uint64_t usp_synced_read(void *opaque, hwaddr addr, unsigned size)
{
    SonicUSPState *s = opaque;
    uint64_t val;

    if (in_dsp_ports(addr)) {
        SonicUspDsp *d = &s->dsp[(addr - DSP_BASE) / DSP_STRIDE];
        unsigned int reg = (addr - DSP_BASE) % DSP_STRIDE / 4;
        uint8_t byte;

        sonic_usp_dsp_host_wait(d, reg);
        if (sonic_usp_dsp_host_peek(d, reg, &byte)) {
            return byte;
        }
        if (sonic_usp_dsp_lock(d, reg)) {
            byte = sonic_usp_dsp_host_read(d, reg);
            sonic_usp_dsp_unlock(d);
            return byte;
        }
    }
    sonic_usp_lock(&s->shared);
    sonic_usp_sync(&s->shared);
    val = usp_read(s, addr, size);
    sonic_usp_arm(&s->shared);
    sonic_usp_unlock(&s->shared);
    return val;
}

static void usp_synced_write(void *opaque, hwaddr addr, uint64_t val,
                             unsigned size)
{
    SonicUSPState *s = opaque;

    if (in_dsp_ports(addr) && val <= 0xff) {
        SonicUspDsp *d = &s->dsp[(addr - DSP_BASE) / DSP_STRIDE];
        unsigned int reg = (addr - DSP_BASE) % DSP_STRIDE / 4;

        d->host_polled = false;
        if (sonic_usp_dsp_host_poke(d, reg, val)) {
            return;
        }
        if (sonic_usp_dsp_lock(d, reg)) {
            sonic_usp_dsp_host_write(d, reg, val);
            sonic_usp_dsp_unlock(d);
            return;
        }
    }
    sonic_usp_lock(&s->shared);
    sonic_usp_sync(&s->shared);
    usp_write(s, addr, val, size);
    sonic_usp_arm(&s->shared);
    sonic_usp_unlock(&s->shared);
}

/*
 * The library and the driver access the window in 32-bit words only; the
 * behaviour of a narrower access is not known, so it is refused and logged.
 */
static const MemoryRegionOps usp_window_ops = {
    .read = usp_synced_read,
    .write = usp_synced_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

/*
 * The DSPs write the dynamic RAM through a pointer: once they stand still,
 * have all of it sent again. A snapshot does not hold the bottom half.
 */
static void usp_vm_state(void *opaque, bool running, RunState state)
{
    SonicUSPState *s = opaque;

    sonic_usp_lock(&s->shared);
    sonic_usp_halt(&s->shared, !running);
    if (running) {
        scsi_look(s);
        sonic_usp_unlock(&s->shared);
        qemu_bh_schedule(s->shared.bh);
        return;
    }
    for (unsigned int i = 0; i < DSP_PORTS; i++) {
        sonic_usp_dsp_flush(&s->dsp[i]);
    }
    sonic_usp_unlock(&s->shared);
    memory_region_set_dirty(&s->dram, 0, memory_region_size(&s->dram));
}

static void usp_realize(PCIDevice *dev, Error **errp)
{
    SonicUSPState *s = SGI_SONIC_USP(dev);
    const char *engine = s->dsp_engine ?: "interp";
    bool jit = !strcmp(engine, "jit");
    Error *audio_err = NULL;
    uint64_t dim;

    if (!jit && strcmp(engine, "interp")) {
        error_setg(errp, "sgi-sonic-usp: dsp-engine must be interp or jit");
        return;
    }
#ifndef CONFIG_DSP56300_JIT
    if (jit) {
        error_setg(errp, "sgi-sonic-usp: this build has no DSP JIT");
        return;
    }
#endif
    if (s->dsp_thread == ON_OFF_AUTO_ON && (!jit || icount_enabled())) {
        error_setg(errp, "sgi-sonic-usp: dsp-thread needs the JIT and a clock "
                   "that is not counted in instructions");
        return;
    }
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
    if (jit) {
        /* The cores' registers live in the JIT, outside vmstate. */
        error_setg(&s->migration_blocker, "sgi-sonic-usp: dsp-engine=jit "
                   "does not support migration");
        if (migrate_add_blocker(&s->migration_blocker, errp) < 0) {
            return;
        }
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
        migrate_del_blocker(&s->migration_blocker);
        return;
    }
    /* The page rates the controller's identity unknown, so none is given. */
    s->esp.esp.chip_id = 0;
    s->esp_irq = qemu_allocate_irq(usp_scsi_irq, s, 0);
    s->esp_drq = qemu_allocate_irq(usp_scsi_drq, s, 0);
    sysbus_connect_irq(SYS_BUS_DEVICE(&s->esp), 0, s->esp_irq);
    sysbus_connect_irq(SYS_BUS_DEVICE(&s->esp), 1, s->esp_drq);
    s->shared.scsi_read = usp_scsi_read;
    s->shared.scsi_write = usp_scsi_write;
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
    sonic_usp_shared_init(&s->shared);
    for (unsigned int i = 0; i < DSP_PORTS; i++) {
        sonic_usp_dsp_init(&s->dsp[i], i, &s->shared, jit,
                           usp_pin_changed, s);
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
    s->shared.bh = qemu_bh_new_guarded(usp_bh, s,
                                       &DEVICE(s)->mem_reentrancy_guard);
    if (s->dsp_thread == ON_OFF_AUTO_ON ||
        (s->dsp_thread == ON_OFF_AUTO_AUTO && jit && !icount_enabled() &&
         !qtest_enabled())) {
        sonic_usp_thread_start(&s->shared);
    }
    s->vm_state = qemu_add_vm_change_state_handler(usp_vm_state, s);
}

static void usp_exit(PCIDevice *dev)
{
    SonicUSPState *s = SGI_SONIC_USP(dev);

    qemu_del_vm_change_state_handler(s->vm_state);
    sonic_usp_thread_stop(&s->shared);
    qemu_bh_delete(s->shared.bh);
    s->shared.bh = NULL;
    for (unsigned int i = 0; i < DSP_PORTS; i++) {
        sonic_usp_dsp_finalize(&s->dsp[i]);
    }
    qdev_unrealize(DEVICE(&s->esp));
    qemu_free_irq(s->esp_irq);
    qemu_free_irq(s->esp_drq);
    migrate_del_blocker(&s->migration_blocker);
    sonic_usp_shared_finalize(&s->shared);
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
    object_property_add_uint32_ptr(obj, "last-right", &s->last_right,
                                   OBJ_PROP_FLAG_READ);
}

static void usp_reset_hold(Object *obj, ResetType type)
{
    SonicUSPState *s = SGI_SONIC_USP(obj);
    SonicUSPClass *c = SGI_SONIC_USP_GET_CLASS(obj);

    if (c->parent_phases.hold) {
        c->parent_phases.hold(obj, type);
    }
    sonic_usp_lock(&s->shared);
    memset(s->csr, 0, sizeof(s->csr));
    s->shared.pb14 = true;
    ee_reset(s);
    usp_scsi_reset(s);
    s->fifo_count = 0;
    s->fifo_phase = FIFO_IDLE;
    fifo_update_irqa(s);
    for (unsigned int i = 0; i < DSP_PORTS; i++) {
        sonic_usp_dsp_set_reset(&s->dsp[i], false);
        sonic_usp_dsp_set_command_mode(&s->dsp[i], false);
    }
    usp_update_irq(s);
    sonic_usp_unlock(&s->shared);
}

static int usp_post_load(void *opaque, int version_id)
{
    SonicUSPState *s = opaque;

    if (s->fifo_head >= FIFO_BYTES || s->fifo_count > FIFO_BYTES) {
        return -EINVAL;
    }
    return 0;
}

static const VMStateDescription vmstate_sonic_usp = {
    .name = "sgi-sonic-usp",
    .post_load = usp_post_load,
    .version_id = 3,
    .minimum_version_id = 3,
    .fields = (const VMStateField[]) {
        VMSTATE_PCI_DEVICE(parent_obj, SonicUSPState),
        VMSTATE_UINT8_ARRAY(csr, SonicUSPState, CSR_SIZE / 4),
        VMSTATE_UINT32_ARRAY_V(shared.ram, SonicUSPState, USP_SHARED_WORDS, 2),
        VMSTATE_BOOL(shared.pb14, SonicUSPState),
        VMSTATE_BOOL_V(scsi_irq, SonicUSPState, 2),
        VMSTATE_BOOL(shared.irqa, SonicUSPState),
        VMSTATE_BOOL_V(scsi_drq, SonicUSPState, 3),
        VMSTATE_UINT8_ARRAY_V(fifo, SonicUSPState, FIFO_BYTES, 3),
        VMSTATE_UINT32_V(fifo_head, SonicUSPState, 3),
        VMSTATE_UINT32_V(fifo_count, SonicUSPState, 3),
        VMSTATE_UINT8_V(fifo_phase, SonicUSPState, 3),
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
    DEFINE_PROP_UINT32("dram-kwords", SonicUSPState, dram_kwords, 4096),
    DEFINE_PROP_UINT32("eeprom-serial", SonicUSPState, eeprom_serial, 2000),
    DEFINE_PROP_STRING("dsp-engine", SonicUSPState, dsp_engine),
    DEFINE_PROP_ON_OFF_AUTO("dsp-thread", SonicUSPState, dsp_thread,
                            ON_OFF_AUTO_AUTO),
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
    .instance_align = __alignof__(SonicUSPState),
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

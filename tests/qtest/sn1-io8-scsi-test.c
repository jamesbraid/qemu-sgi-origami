/*
 * The Origin 300 IO-8 and Fuel QLogic ISP12160, reached the way a guest
 * reaches it. Register cycles cross XIO into XBridge head F and out
 * of head F's programmed I/O window for slot 1; the adapter's own
 * transfers cross back through head F into Bedrock's memory.
 *
 * The part's own register contract belongs to sn0-isp12160-test.c and is
 * not repeated here. What this file pins is that the board carries the
 * adapter at the position the board puts it, and that both directions of
 * the fabric path between it and the processor's memory work.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

/*
 * Guest register cycles cross crosstalk and head F's slot-1 I/O window;
 * adapter transfers return through head F. sn0-isp12160-test.c covers the
 * adapter register contract. This test checks board placement and both
 * directions of the path between the adapter and processor memory.
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "libqos/libqos.h"
#include "qobject/qdict.h"
#include "sgi-scsi-cd-test.h"
#include "sgi-test.h"
#include "sgi-migrate.h"
#include "sgi-wait.h"

#define MACHINE_ARGS "-M origin300 -cpu R14000 -smp 2"

#define IO_WIDGET(w) (SPACE_IO + (uint64_t)(w) * UINT64_C(0x1000000))
#define IO_INBOUND_ACCESS 0x118

#define BEDROCK_NODE0 (SPACE_IO + UINT64_C(0x01800000))
#define BEDROCK_IO (BEDROCK_NODE0 + 0x400000)
#define MD_MEMORY_CONFIG UINT64_C(0x780008)
/*
 * Origin 300's installed memory occupies locational banks 2 and 3, not bank
 * 0: map software bank 0 onto them so the request and response rings, both
 * under 4 MiB, land in backed RAM instead of an I/O hole.
 */
#define MD_INSTALLED_PAIR0 (UINT64_C(0x33))

/* Head F carries the IO-8 board, and the adapter is device 1 on it. */
#define IO8_WIDGET 0xf
#define IO8_SCSI_SLOT 1
#define IO8_SCSI_PIN 1
#define IO8_SCSI_CFG (IO_WIDGET(IO8_WIDGET) + 0x20000 + \
                      IO8_SCSI_SLOT * 0x1000)

/*
 * The head's I/O region spans 0x200000..0xc00000: slots 0/1 get 2 MiB each
 * from 0x200000, slots 2..7 get 1 MiB each from 0x600000, and 0xc00000 holds
 * a 4 MiB section. Slot 1 is the second 2 MiB block. The same map puts IOC3
 * slot 4 at 0x800000 and OHCI slot 5 at 0x900000; sn1-address-map-test checks
 * those devices.
 */
#define IO8_SCSI_WINDOW (IO_WIDGET(IO8_WIDGET) + 0x400000)

/*
 * The device register gives the window target in MiB. A 2 MiB slot-0/1 window
 * ignores the low target bit and needs 2 MiB alignment. No other bus device
 * is enabled here, so this address is free.
 */
#define ADAPTER_MMIO 0x10000000

#define XBRIDGE_DEVICE(n) (0x200 + (n) * 8)
#define XBRIDGE_DEVICE_MEMORY (1U << 12)
#define XBRIDGE_INT_STATUS 0x100
#define XBRIDGE_INT_ENABLE 0x108
#define XBRIDGE_INT_UPPER 0x30
#define XBRIDGE_INT_LOWER 0x38
#define XBRIDGE_INT_HOST(n) (0x130 + (n) * 8)
#define XBRIDGE_HOST_PORT 0xa

/* Where an interrupt packet lands, and which pending bit it names. */
#define PI_REMOTE_WINDOW 0x1800000
#define PI_PENDING_MODIFY 0x90
#define PI_TEST_PENDING_BIT 17

#define PCI_VENDOR_ID 0x00
#define PCI_CLASS_REVISION 0x08
#define PCI_CACHE_LINE_SIZE 0x0c
#define PCI_SUBSYSTEM_VENDOR_ID 0x2c
#define PCI_INTERRUPT_LINE 0x3c
/* The power-management control word, inside the capability at 0x44. */
#define PCI_PM_CTRL 0x48

/* Class 0x01 mass storage, subclass 0x00 SCSI, programming interface 0. */
#define PCI_CLASS_SCSI 0x010000

#define ISP_VENDOR_ID 0x1077
#define ISP12160_DEVICE_ID 0x1216
#define ISP12160_REVISION 0x06

/* The two identity registers as one doubleword. */
#define ISP_ID_PAIR (((uint32_t)ISP12160_DEVICE_ID << 16) | ISP_VENDOR_ID)

/* Offsets in the adapter's own window: PCI space, so no plus-four here. */
#define ISP_REG_ID_LOW 0x00
#define ISP_REG_ID_HIGH 0x02
#define ISP_REG_BUS_CTRL 0x08
#define ISP_REG_SEMAPHORE 0x0c
#define ISP_REG_MAILBOX_BASE 0x70
#define ISP_MAILBOX(n) (ISP_REG_MAILBOX_BASE + (n) * 2)

/* The guest's halfword address: offset ^ (4 - width), low two bits only. */
#define GUEST_HALFWORD(natural) (((natural) & ~3u) | (((natural) & 3u) ^ 2u))

#define ISP_REG_HOST_CMD 0xc0
#define ISP_HOST_CMD_SHIFT 12
#define ISP_HOST_CMD_SET_HOST_INT 0x5
#define ISP_HOST_CMD_CLEAR_RISC_INT 0x7

#define ISP_BUS_CTRL_INT_ENABLE 0x0002
#define ISP_BUS_CTRL_RISC_INT_ENABLE 0x0004

/* The signature mailboxes 1-4 carry out of reset, and the not-ready code. */
#define ISP_MAILBOX1_SIGNATURE 0x4953
#define ISP_MAILBOX2_SIGNATURE 0x5020
#define ISP_MAILBOX3_SIGNATURE 0x2020
#define ISP_MAILBOX4_SIGNATURE 0x0001
#define ISP_MBOX_NOT_READY 0x0004

#define ISP_MBOX_CMD_MAILBOX_REG_TEST 0x0006
#define ISP_MBOX_CMD_ABORT_COMMAND 0x0015
#define ISP_MBOX_CMD_ABORT_DEVICE 0x0016
#define ISP_MBOX_CMD_ABORT_TARGET 0x0017
#define ISP_MBOX_CMD_BUS_RESET 0x0018
#define ISP_MBOX_CMD_INIT_REQ_QUEUE_A64 0x0052
#define ISP_MBOX_CMD_INIT_RSP_QUEUE_A64 0x0053
#define ISP_MBOX_COMPLETE 0x4000

/* Mailboxes 4 and 5 are the two ring cursors, and each has two roles. */
#define ISP_REG_REQUEST_QUEUE ISP_MAILBOX(4)
#define ISP_REG_RESPONSE_QUEUE ISP_MAILBOX(5)

#define ISP_QUEUE_ENTRY_SIZE 64
#define ISP_ENTRY_OFF_TYPE 0
#define ISP_ENTRY_OFF_COUNT 1
#define ISP_ENTRY_TYPE_STATUS 0x03
#define ISP_A64_ENTRY_TYPE_COMMAND 0x09

#define ISP_REQ_OFF_HANDLE 4
#define ISP_REQ_OFF_DEVICE 8
#define ISP_REQ_OFF_CDBLEN 10
#define ISP_REQ_OFF_CONTROL 12
#define ISP_REQ_OFF_SEGCOUNT 18
#define ISP_REQ_OFF_CDB 20
#define ISP_A64_REQ_OFF_SEGS 40

#define ISP_STATUS_OFF_HANDLE 4
#define ISP_STATUS_OFF_SCSI_STATUS 8
#define ISP_STATUS_OFF_COMPLETION 10
#define ISP_STATUS_OFF_STATE_FLAGS 12
#define ISP_STATUS_OFF_STATUS_FLAGS 14
#define ISP_STATUS_OFF_RESID 20

#define ISP_IOCB_COMPLETE 0x0000
#define ISP_IOCB_DATA_UNDERRUN 0x0015

/* One bit per SCSI phase the command reached. */
#define ISP_STATE_FLAG_GOT_BUS 0x0100
#define ISP_STATE_FLAG_GOT_TARGET 0x0200
#define ISP_STATE_FLAG_SENT_CDB 0x0400
#define ISP_STATE_FLAG_TRANSFERRED_DATA 0x0800
#define ISP_STATE_FLAG_GOT_STATUS 0x1000
#define ISP_STATE_FLAG_TRANSFER_COMPLETE 0x4000

/* Data from the target into host memory. */
#define ISP_REQ_CONTROL_DATA_IN 0x0020

/* Data from host memory out to the target. */
#define ISP_REQ_CONTROL_DATA_OUT 0x0040

/* Bit 15 is the channel; the target and LUN below it are local to it. */
#define ISP_DEVICE_WORD(channel, target, lun) \
    ((uint16_t)(((channel) << 15) | ((target) << 8) | (lun)))

#define SCSI_TEST_UNIT_READY 0x00
#define SCSI_READ_10 0x28
#define SCSI_WRITE_10 0x2a
#define SCSI_CDB6_LEN 6
#define SCSI_CDB10_LEN 10

/* A sector past the fixture's first, so the outbound test owns its medium. */
#define SCRATCH_LBA 5

/* Both disks sit at the same target number, one on each channel. */
#define DISK_TARGET 1
#define DISK_BYTES (1024 * 1024)
#define SECTOR_BYTES 512

/* Ring and buffer homes, in memory nothing else on this machine uses. */
#define RQST_PHYS 0x00200000u
#define RESP_PHYS 0x00300040u
#define BUF_PHYS 0x00400000u
#define RQST_SLOTS 4
#define RESP_SLOTS 8

/*
 * A constant fill, so a buffer left unwritten can never match either disk's
 * first sector: those walk their byte values and are constant nowhere.
 */
#define BUFFER_SENTINEL 0xcc

/*
 * A 64-bit transfer uses its top nibble for target widget and passes the low
 * 48 bits through. Bit 55 disables head byte-lane reversal, preserving the
 * adapter's stream; the fields read back as its little-endian words.
 */
#define DIRECT64(phys) (((uint64_t)XBRIDGE_HOST_PORT << 60) | \
                        (UINT64_C(1) << 55) | (uint64_t)(phys))

/*
 * A read held by the block layer waits on host time, not the guest clock, so
 * waits for it take the SGI tests' host-time bound.
 */
#define STATUS_STEP_NS (1000 * 1000)
#define STATUS_WAIT_US (SGI_WAIT_S * G_USEC_PER_SEC)

static char *prom_path;

typedef struct DiskPair {
    char *dir;
    char *path[2];
} DiskPair;

static QTestState *shared_origin300_disks_qts;
static DiskPair shared_origin300_disks;
static bool shared_origin300_disks_created;
static QTestState *shared_fuel_disks_qts;
static DiskPair shared_fuel_disks;
static bool shared_fuel_disks_created;
static QTestState *shared_origin300_heade_qts;
static QTestState *shared_fuel_heade_qts;
static QTestState *shared_fuel_read_retry_qts;
static DiskPair shared_fuel_read_retry_disks;
static bool shared_fuel_read_retry_created;
static char *shared_fuel_read_retry_config[2];

typedef struct MachineConfig {
    const char *args;
    uint64_t memory_config;
} MachineConfig;

static const MachineConfig origin300 = {
    MACHINE_ARGS, MD_INSTALLED_PAIR0,
};

/* Match sn1-fuel-test.c's explicit synthetic inputs, not factory records. */
static const MachineConfig fuel = {
    "-M fuel,board-id-word=0x4abc,ioc3-subsystem-id=0xc30a,"
    "l1-type-code=0x41,bedrock-revision=0x2 "
    "-cpu R14000 -smp 1 -m 512M",
    0x33,
};

/* The ring geometry the helpers work against; one test runs at a time. */
static struct {
    uint64_t rqst_iova;
    uint64_t resp_iova;
    uint16_t rqst_len;
    uint16_t resp_len;
    uint16_t rqst_next;    /* The slot the test will write next. */
    uint16_t resp_next;    /* The slot the test will read next. */
} ring;

/* One inline data descriptor, which is all a single-sector command needs. */
typedef struct RingSeg {
    uint64_t iova;
    uint32_t len;
} RingSeg;

static void put16le(uint8_t *b, uint16_t v)
{
    b[0] = v;
    b[1] = v >> 8;
}

static void put32le(uint8_t *b, uint32_t v)
{
    b[0] = v;
    b[1] = v >> 8;
    b[2] = v >> 16;
    b[3] = v >> 24;
}

static uint16_t get16le(const uint8_t *b)
{
    return b[0] | ((uint16_t)b[1] << 8);
}

static uint32_t get32le(const uint8_t *b)
{
    return b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) |
           ((uint32_t)b[3] << 24);
}

static char *create_prom(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    char *path = NULL;
    int fd;

    fd = g_file_open_tmp("sn1-io8-scsi-prom-XXXXXX.bin", &path, &error);
    g_assert_no_error(error);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(write(fd, image, PROM_SIZE), ==, (ssize_t)PROM_SIZE);
    g_assert_cmpint(close(fd), ==, 0);
    return path;
}

/*
 * Each disk's first sector uses a distinct byte stride: adjacent bytes never
 * repeat and the disks differ at every offset. Word reversal, a one-sector
 * offset, or the wrong channel cannot match; constant fill could.
 */
static uint8_t disk_byte(unsigned disk, unsigned offset)
{
    return disk == 0 ? (uint8_t)(offset * 7 + 1) : (uint8_t)(offset * 11 + 3);
}

static void disks_create(DiskPair *disks)
{
    GError *error = NULL;
    unsigned disk, i;

    disks->dir = g_dir_make_tmp("sn1-io8-scsi-XXXXXX", &error);
    g_assert_no_error(error);

    for (disk = 0; disk < 2; disk++) {
        g_autofree uint8_t *image = g_malloc0(DISK_BYTES);
        g_autofree char *name = g_strdup_printf("disk%u.raw", disk);

        for (i = 0; i < SECTOR_BYTES; i++) {
            image[i] = disk_byte(disk, i);
        }
        disks->path[disk] = g_build_filename(disks->dir, name, NULL);
        g_assert_true(g_file_set_contents(disks->path[disk],
                                          (const char *)image, DISK_BYTES,
                                          &error));
        g_assert_no_error(error);
    }
}

static void disks_remove(DiskPair *disks)
{
    unsigned disk;

    for (disk = 0; disk < 2; disk++) {
        g_assert_cmpint(unlink(disks->path[disk]), ==, 0);
        g_free(disks->path[disk]);
    }
    g_assert_cmpint(rmdir(disks->dir), ==, 0);
    g_free(disks->dir);
}

static uint32_t widget_reg_read(QTestState *qts, unsigned int widget,
                                uint64_t offset)
{
    return qtest_readl(qts, IO_WIDGET(widget) + offset + 4);
}

static void widget_reg_write(QTestState *qts, unsigned int widget,
                             uint64_t offset, uint32_t value)
{
    qtest_writel(qts, IO_WIDGET(widget) + offset + 4, value);
}

/*
 * With the device swap bit reset clear, 16-bit window accesses flip PCI
 * offset bits 1:0 but preserve the value. Full 32-bit accesses need no
 * byte-lane correction.
 */
static void isp_writew(QTestState *qts, unsigned offset, uint16_t value)
{
    qtest_writew(qts, IO8_SCSI_WINDOW + GUEST_HALFWORD(offset), value);
}

static uint16_t isp_readw(QTestState *qts, unsigned offset)
{
    return qtest_readw(qts, IO8_SCSI_WINDOW + GUEST_HALFWORD(offset));
}

/* The order Linux uses to release a completed mailbox command. */
static void isp_mbox_ack(QTestState *qts)
{
    isp_writew(qts, ISP_REG_SEMAPHORE, 0);
    isp_writew(qts, ISP_REG_HOST_CMD,
               ISP_HOST_CMD_CLEAR_RISC_INT << ISP_HOST_CMD_SHIFT);
}

/*
 * A whole submission: inputs into mailboxes 1 upwards, the opcode last, then
 * the host interrupt the protocol triggers on. The answer is read without
 * acknowledging, which is the caller's decision to make.
 */
static uint16_t isp_mbox(QTestState *qts, uint16_t cmd, const uint16_t *in,
                         int nin)
{
    int i;

    for (i = 0; i < nin; i++) {
        isp_writew(qts, ISP_MAILBOX(1 + i), in[i]);
    }
    isp_writew(qts, ISP_MAILBOX(0), cmd);
    isp_writew(qts, ISP_REG_HOST_CMD,
               ISP_HOST_CMD_SET_HOST_INT << ISP_HOST_CMD_SHIFT);
    return isp_readw(qts, ISP_MAILBOX(0));
}

/*
 * Use the adapter memory BAR: the head's memory window directly reaches a
 * 32-bit PCI address. The device swap bit stays reset clear, preserving word
 * placement as bus drivers expect.
 */
static void io8_scsi_attach(QTestState *qts)
{
    qtest_writel(qts, IO8_SCSI_CFG + PCI_BAR1, ADAPTER_MMIO);
    qtest_writel(qts, IO8_SCSI_CFG + PCI_COMMAND,
                 PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    widget_reg_write(qts, IO8_WIDGET, XBRIDGE_DEVICE(IO8_SCSI_SLOT),
                     XBRIDGE_DEVICE_MEMORY | (ADAPTER_MMIO >> 20));
}

static void io8_route_interrupt(QTestState *qts, unsigned int pin,
                                unsigned int pending_bit)
{
    widget_reg_write(qts, IO8_WIDGET, XBRIDGE_INT_UPPER,
                     XBRIDGE_HOST_PORT << 16);
    widget_reg_write(qts, IO8_WIDGET, XBRIDGE_INT_LOWER,
                     PI_REMOTE_WINDOW + PI_PENDING_MODIFY);
    widget_reg_write(qts, IO8_WIDGET, XBRIDGE_INT_HOST(pin),
                     (1U << 17) | pending_bit);
    widget_reg_write(qts, IO8_WIDGET, XBRIDGE_INT_ENABLE, 1U << pin);
}

/* The head's interrupt status carries one bit per physical pin. */
static unsigned head_f_pin(QTestState *qts, unsigned int pin)
{
    return (widget_reg_read(qts, IO8_WIDGET, XBRIDGE_INT_STATUS) >> pin) & 1;
}

static QTestState *machine_start_with_disks(DiskPair *disks,
                                          const MachineConfig *machine)
{
    g_autofree char *prom = NULL;
    g_autofree char *file0 = NULL;
    g_autofree char *file1 = NULL;
    QTestState *qts;

    if (!machine) {
        machine = &origin300;
    }
    disks_create(disks);
    prom = g_shell_quote(prom_path);
    file0 = g_shell_quote(disks->path[0]);
    file1 = g_shell_quote(disks->path[1]);
    qts = qtest_initf("%s -bios %s"
                      " -drive if=none,id=d0,format=raw,file=%s"
                      " -device scsi-hd,bus=scsi.0,scsi-id=%u,drive=d0"
                      " -drive if=none,id=d1,format=raw,file=%s"
                      " -device scsi-hd,bus=scsi.1,scsi-id=%u,drive=d1",
                      machine->args, prom, file0, DISK_TARGET,
                      file1, DISK_TARGET);
    qtest_writeq(qts, BEDROCK_NODE0 + MD_MEMORY_CONFIG,
                 machine->memory_config);
    io8_scsi_attach(qts);
    return qts;
}

static QTestState *origin300_shared(bool attach)
{
    if (!shared_origin300_disks_qts) {
        shared_origin300_disks_qts =
            machine_start_with_disks(&shared_origin300_disks, &origin300);
        shared_origin300_disks_created = true;
    } else {
        qtest_system_reset(shared_origin300_disks_qts);
        qtest_writeq(shared_origin300_disks_qts,
                     BEDROCK_NODE0 + MD_MEMORY_CONFIG,
                     origin300.memory_config);
        qtest_writeq(shared_origin300_disks_qts,
                     BEDROCK_IO + IO_INBOUND_ACCESS, UINT64_MAX);
        if (attach) {
            io8_scsi_attach(shared_origin300_disks_qts);
        }
    }
    return shared_origin300_disks_qts;
}

static QTestState *machine_shared_with_disks(const MachineConfig *machine)
{
    if (!machine || machine == &origin300) {
        return origin300_shared(true);
    }
    g_assert_true(machine == &fuel);
    if (!shared_fuel_disks_qts) {
        shared_fuel_disks_qts =
            machine_start_with_disks(&shared_fuel_disks, &fuel);
        shared_fuel_disks_created = true;
    } else {
        qtest_system_reset(shared_fuel_disks_qts);
        qtest_writeq(shared_fuel_disks_qts, BEDROCK_NODE0 + MD_MEMORY_CONFIG,
                     fuel.memory_config);
        qtest_writeq(shared_fuel_disks_qts, BEDROCK_IO + IO_INBOUND_ACCESS,
                     UINT64_MAX);
        io8_scsi_attach(shared_fuel_disks_qts);
    }
    return shared_fuel_disks_qts;
}

/* A direct 64-bit transfer passes the low bits through unchanged. */
static uint64_t ring_phys(uint64_t iova)
{
    return iova & 0xffffffffu;
}

/*
 * One queue initialisation. Mailbox 6 carries address bits 63:48 and mailbox
 * 7 bits 47:32, so a model that drops either upper word aims the ring
 * somewhere else. Mailboxes 4 and 5 carry the initial indices.
 */
static void init_one_queue(QTestState *qts, uint16_t cmd, uint16_t count,
                           uint64_t iova)
{
    const uint16_t in[] = {
        count,
        (uint16_t)(iova >> 16),
        (uint16_t)iova,
        0,
        0,
        (uint16_t)(iova >> 48),
        (uint16_t)(iova >> 32),
    };

    g_assert_cmphex(isp_mbox(qts, cmd, in, ARRAY_SIZE(in)), ==,
                    ISP_MBOX_COMPLETE);
    isp_mbox_ack(qts);
}

static void init_queues(QTestState *qts)
{
    qtest_memset(qts, RQST_PHYS, 0, ISP_QUEUE_ENTRY_SIZE * RQST_SLOTS);
    qtest_memset(qts, RESP_PHYS, 0, ISP_QUEUE_ENTRY_SIZE * RESP_SLOTS);
    init_one_queue(qts, ISP_MBOX_CMD_INIT_REQ_QUEUE_A64, RQST_SLOTS,
                   DIRECT64(RQST_PHYS));
    init_one_queue(qts, ISP_MBOX_CMD_INIT_RSP_QUEUE_A64, RESP_SLOTS,
                   DIRECT64(RESP_PHYS));

    ring.rqst_iova = DIRECT64(RQST_PHYS);
    ring.resp_iova = DIRECT64(RESP_PHYS);
    ring.rqst_len = RQST_SLOTS;
    ring.resp_len = RESP_SLOTS;
    ring.rqst_next = 0;
    ring.resp_next = 0;
}

/*
 * Publish one command in the next guest-memory request slot. Broken outbound
 * DMA leaves it unseen. One descriptor covers a sector; longer transfers
 * would need continuation entries.
 */
static void submit_command(QTestState *qts, uint32_t handle,
                           unsigned channel, unsigned target, unsigned lun,
                           const uint8_t *cdb, unsigned cdb_len,
                           uint16_t control, const RingSeg *seg)
{
    uint8_t entry[ISP_QUEUE_ENTRY_SIZE];
    uint16_t slot = ring.rqst_next;

    memset(entry, 0, sizeof(entry));
    entry[ISP_ENTRY_OFF_TYPE] = ISP_A64_ENTRY_TYPE_COMMAND;
    entry[ISP_ENTRY_OFF_COUNT] = 1;
    put32le(entry + ISP_REQ_OFF_HANDLE, handle);
    put16le(entry + ISP_REQ_OFF_DEVICE,
            ISP_DEVICE_WORD(channel, target, lun));
    put16le(entry + ISP_REQ_OFF_CDBLEN, cdb_len);
    put16le(entry + ISP_REQ_OFF_CONTROL, control);
    memcpy(entry + ISP_REQ_OFF_CDB, cdb, cdb_len);
    if (seg) {
        put16le(entry + ISP_REQ_OFF_SEGCOUNT, 1);
        put32le(entry + ISP_A64_REQ_OFF_SEGS, (uint32_t)seg->iova);
        put32le(entry + ISP_A64_REQ_OFF_SEGS + 4,
                (uint32_t)(seg->iova >> 32));
        put32le(entry + ISP_A64_REQ_OFF_SEGS + 8, seg->len);
    }
    qtest_memwrite(qts, ring_phys(ring.rqst_iova) +
                   slot * ISP_QUEUE_ENTRY_SIZE, entry, sizeof(entry));

    ring.rqst_next = (slot + 1) % ring.rqst_len;
    isp_writew(qts, ISP_REG_REQUEST_QUEUE, ring.rqst_next);
}

/*
 * Mailbox 5 reports the response producer index; a new completion moves it.
 * Use a host-time bound because a block-layer request waits on its timer, not
 * the guest clock.
 */
static void wait_for_completion(QTestState *qts)
{
    SgiWait w;

    sgi_wait_start(&w, "response producer to leave %u", ring.resp_next);
    while (isp_readw(qts, ISP_REG_RESPONSE_QUEUE) == ring.resp_next) {
        sgi_wait_pause(&w, 0);
        qtest_clock_step(qts, STATUS_STEP_NS);
    }
}

/*
 * The completion read out of guest memory and then released. Writing mailbox
 * 5 back frees the slot, and clearing the interrupt is what a driver does
 * once it has taken the entry.
 */
static void take_status(QTestState *qts, uint32_t handle, uint8_t *status)
{
    qtest_memread(qts, ring_phys(ring.resp_iova) +
                  ring.resp_next * ISP_QUEUE_ENTRY_SIZE, status,
                  ISP_QUEUE_ENTRY_SIZE);
    g_assert_cmphex(status[ISP_ENTRY_OFF_TYPE], ==, ISP_ENTRY_TYPE_STATUS);
    g_assert_cmphex(get32le(status + ISP_STATUS_OFF_HANDLE), ==, handle);

    ring.resp_next = (ring.resp_next + 1) % ring.resp_len;
    isp_writew(qts, ISP_REG_RESPONSE_QUEUE, ring.resp_next);
    isp_writew(qts, ISP_REG_HOST_CMD,
               ISP_HOST_CMD_CLEAR_RISC_INT << ISP_HOST_CMD_SHIFT);
}

/* A six-byte command that moves no data, run to its status entry. */
static void run_simple(QTestState *qts, uint32_t handle, unsigned channel,
                       unsigned target, unsigned lun, uint8_t op,
                       uint8_t *status)
{
    uint8_t cdb[SCSI_CDB6_LEN] = { op };

    submit_command(qts, handle, channel, target, lun, cdb, sizeof(cdb), 0,
                   NULL);
    wait_for_completion(qts);
    take_status(qts, handle, status);
}

/*
 * A power-on leaves each disk reporting a unit attention, which the first
 * command to it collects. Drivers absorb it the same way.
 */
static void absorb_unit_attention(QTestState *qts, unsigned channel,
                                  uint32_t handle)
{
    uint8_t status[ISP_QUEUE_ENTRY_SIZE];

    run_simple(qts, handle, channel, DISK_TARGET, 0, SCSI_TEST_UNIT_READY,
               status);
}

static void put_lba10(uint8_t *cdb, uint32_t lba, uint16_t blocks)
{
    cdb[2] = lba >> 24;
    cdb[3] = lba >> 16;
    cdb[4] = lba >> 8;
    cdb[5] = lba;
    cdb[7] = blocks >> 8;
    cdb[8] = blocks;
}

/*
 * READ(10) uses one sector and descriptor. Prefill its buffer with a sentinel
 * so absent DMA cannot resemble medium data.
 */
static void read_sector(QTestState *qts, uint32_t handle, unsigned channel,
                        uint32_t lba, uint8_t *out, uint8_t *status)
{
    uint8_t cdb[SCSI_CDB10_LEN] = { SCSI_READ_10 };
    const RingSeg seg = { DIRECT64(BUF_PHYS), SECTOR_BYTES };

    put_lba10(cdb, lba, 1);
    qtest_memset(qts, BUF_PHYS, BUFFER_SENTINEL, SECTOR_BYTES);
    submit_command(qts, handle, channel, DISK_TARGET, 0, cdb, sizeof(cdb),
                   ISP_REQ_CONTROL_DATA_IN, &seg);
    wait_for_completion(qts);
    take_status(qts, handle, status);
    qtest_memread(qts, BUF_PHYS, out, SECTOR_BYTES);
}

/*
 * WRITE(10) fetches a guest-memory sector through head DMA read, opposite to
 * READ(10)'s DMA write of medium bytes into memory. It uses one 64-bit direct
 * transfer.
 */
static void write_sector(QTestState *qts, uint32_t handle, unsigned channel,
                         uint32_t lba, const uint8_t *in, uint8_t *status)
{
    uint8_t cdb[SCSI_CDB10_LEN] = { SCSI_WRITE_10 };
    const RingSeg seg = { DIRECT64(BUF_PHYS), SECTOR_BYTES };

    put_lba10(cdb, lba, 1);
    qtest_memwrite(qts, BUF_PHYS, in, SECTOR_BYTES);
    submit_command(qts, handle, channel, DISK_TARGET, 0, cdb, sizeof(cdb),
                   ISP_REQ_CONTROL_DATA_OUT, &seg);
    wait_for_completion(qts);
    take_status(qts, handle, status);
}

/*
 * The CD-ROM block length contract (sgi-scsi-cd-test.h) through the
 * ISP12160's rings. The status entry carries the autosense bytes.
 */
#define ISP_STATUS_OFF_SENSE_DATA 32
#define CD_TARGET 2

static uint8_t cd_command(void *opaque, const uint8_t *cdb, size_t cdb_len,
                          uint8_t *data, uint32_t len, bool out,
                          uint8_t *sense)
{
    QTestState *qts = opaque;
    static uint32_t handle = 0xcd000000;
    const RingSeg seg = { DIRECT64(BUF_PHYS), len };
    uint8_t status[ISP_QUEUE_ENTRY_SIZE];
    uint8_t scsi_status;

    if (out) {
        qtest_memwrite(qts, BUF_PHYS, data, len);
    } else if (len) {
        qtest_memset(qts, BUF_PHYS, BUFFER_SENTINEL, len);
    }
    submit_command(qts, ++handle, 0, CD_TARGET, 0, cdb, cdb_len,
                   !len ? 0 : out ? ISP_REQ_CONTROL_DATA_OUT :
                   ISP_REQ_CONTROL_DATA_IN, len ? &seg : NULL);
    wait_for_completion(qts);
    take_status(qts, handle, status);
    scsi_status = get16le(status + ISP_STATUS_OFF_SCSI_STATUS) & 0xff;
    if (scsi_status == SGI_CD_CHECK_CONDITION) {
        memcpy(sense, status + ISP_STATUS_OFF_SENSE_DATA, 18);
    }
    if (!out && len) {
        qtest_memread(qts, BUF_PHYS, data, len);
    }
    return scsi_status;
}

/* Channel 0's bus reset, with no hold-off afterwards. */
static void cd_bus_reset(void *opaque)
{
    const uint16_t in[] = { 0, 0 };

    g_assert_cmphex(isp_mbox(opaque, ISP_MBOX_CMD_BUS_RESET, in,
                             ARRAY_SIZE(in)), ==, ISP_MBOX_COMPLETE);
    isp_mbox_ack(opaque);
}

/* A target reset for the CD-ROM's target, which only this part takes. */
static void cd_target_reset(void *opaque)
{
    const uint16_t in[] = { ISP_DEVICE_WORD(0, CD_TARGET, 0), 0, 0 };

    g_assert_cmphex(isp_mbox(opaque, ISP_MBOX_CMD_ABORT_TARGET, in,
                             ARRAY_SIZE(in)), ==, ISP_MBOX_COMPLETE);
    isp_mbox_ack(opaque);
}

static void test_cdrom_block_length(const void *data)
{
    g_autofree char *path = sgi_cd_medium_create();
    g_autofree char *prom = g_shell_quote(prom_path);
    g_autofree char *medium = g_shell_quote(path);
    QTestState *qts = qtest_initf(MACHINE_ARGS " -bios %s"
        " -drive if=none,id=cd,format=raw,readonly=on,file=%s"
        " -device scsi-cd,bus=scsi.0,scsi-id=%u,drive=cd",
        prom, medium, CD_TARGET);
    const SgiCdTransport t = { cd_command, cd_bus_reset, qts,
                               cd_target_reset };

    qtest_writeq(qts, BEDROCK_NODE0 + MD_MEMORY_CONFIG,
                 origin300.memory_config);
    io8_scsi_attach(qts);
    init_queues(qts);

    sgi_cd_check_power_on(&t);
    sgi_cd_check_select(&t, true);
    sgi_cd_check_reset(&t);
    sgi_cd_check_other_resets(&t);
    sgi_cd_check_select(&t, false);

    qtest_quit(qts);
    g_assert_cmpint(g_unlink(path), ==, 0);
}

/* The whole first sector of one disk, as the fixture wrote it. */
static void expect_first_sector(const uint8_t *got, unsigned disk)
{
    uint8_t want[SECTOR_BYTES];
    unsigned i;

    for (i = 0; i < SECTOR_BYTES; i++) {
        want[i] = disk_byte(disk, i);
    }
    g_assert_cmpmem(got, SECTOR_BYTES, want, sizeof(want));
}

/*
 * The board records the adapter in slot 1. Missing or misplaced hardware
 * reads as all ones; another family member has a different device ID and
 * revision.
 */
static void test_identity(const void *data)
{
    QTestState *qts = origin300_shared(false);
    uint32_t class_revision;

    g_assert_cmphex(qtest_readl(qts, IO8_SCSI_CFG + PCI_VENDOR_ID), ==,
                    ISP_ID_PAIR);
    class_revision = qtest_readl(qts, IO8_SCSI_CFG + PCI_CLASS_REVISION);
    g_assert_cmphex(class_revision >> 8, ==, PCI_CLASS_SCSI);
    g_assert_cmphex(class_revision & 0xff, ==, ISP12160_REVISION);
    g_assert_cmphex(qtest_readl(qts, IO8_SCSI_CFG + PCI_SUBSYSTEM_VENDOR_ID),
                    ==, 0xffffffff);
    /* The adapter presents one interrupt line, on INTA. */
    g_assert_cmphex((qtest_readl(qts, IO8_SCSI_CFG + PCI_INTERRUPT_LINE) >> 8)
                    & 0xff, ==, 1);
}

/*
 * io8bt sets Command SERR, parity response, memory-write-invalidate, bus
 * master, and memory-space bits; all five must read back. The PCI core
 * normally leaves two of them read-only.
 */
static void test_io8bt_command_register(const void *data)
{
    QTestState *qts = origin300_shared(false);

    qtest_writel(qts, IO8_SCSI_CFG + PCI_COMMAND, 0x156);
    g_assert_cmphex(qtest_readl(qts, IO8_SCSI_CFG + PCI_COMMAND) & 0xffff,
                    ==, 0x156);
}

/*
 * At config 0x0c, io8bt writes 0xf8ff across cache-line size, Latency Timer,
 * header type, and self-test. The Latency Timer must accept a write despite
 * the PCI core default. Its low three writable bits are unknown; the exact
 * diagnostic value avoids claiming them.
 */
static void test_io8bt_latency_timer(const void *data)
{
    QTestState *qts = origin300_shared(false);

    qtest_writel(qts, IO8_SCSI_CFG + PCI_CACHE_LINE_SIZE, 0xf8ff);
    g_assert_cmphex(qtest_readl(qts, IO8_SCSI_CFG + PCI_CACHE_LINE_SIZE),
                    ==, 0xf8ff);
}

/*
 * Power-management control is at 0x48 in the 0x44 capability. After zeroing
 * it, io8bt enables events and requires 0x100 readback. The PCI core makes
 * the capability read-only; power-state and data-select writability remain
 * unknown and are not tested.
 */
static void test_io8bt_power_management(const void *data)
{
    QTestState *qts = origin300_shared(false);

    qtest_writel(qts, IO8_SCSI_CFG + PCI_PM_CTRL, 0);
    g_assert_cmphex(qtest_readl(qts, IO8_SCSI_CFG + PCI_PM_CTRL), ==, 0);
    qtest_writel(qts, IO8_SCSI_CFG + PCI_PM_CTRL, 0x100);
    g_assert_cmphex(qtest_readl(qts, IO8_SCSI_CFG + PCI_PM_CTRL), ==, 0x100);
}

/*
 * The slot-1 window must expose identity and reset signature. Seven distinct
 * mailbox patterns then detect a 1 MiB misroute, unwanted offset correction,
 * or aliased registers as wrong words.
 */
static void test_registers_through_the_fabric(const void *data)
{
    static const uint16_t pattern[] = {
        0x1111, 0x2222, 0x3333, 0x4444, 0x5555, 0x6666, 0x7777
    };
    QTestState *qts = origin300_shared(true);
    unsigned i;

    g_assert_cmphex(isp_readw(qts, ISP_REG_ID_LOW), ==, ISP_VENDOR_ID);
    g_assert_cmphex(isp_readw(qts, ISP_REG_ID_HIGH), ==, ISP12160_DEVICE_ID);

    g_assert_cmphex(isp_readw(qts, ISP_MAILBOX(1)), ==,
                    ISP_MAILBOX1_SIGNATURE);
    g_assert_cmphex(isp_readw(qts, ISP_MAILBOX(2)), ==,
                    ISP_MAILBOX2_SIGNATURE);
    g_assert_cmphex(isp_readw(qts, ISP_MAILBOX(3)), ==,
                    ISP_MAILBOX3_SIGNATURE);
    g_assert_cmphex(isp_readw(qts, ISP_MAILBOX(4)), ==,
                    ISP_MAILBOX4_SIGNATURE);
    /* The initialisation both drivers run waits for this to go away. */
    g_assert_cmphex(isp_readw(qts, ISP_MAILBOX(0)), !=, ISP_MBOX_NOT_READY);

    g_assert_cmphex(isp_mbox(qts, ISP_MBOX_CMD_MAILBOX_REG_TEST, pattern,
                             ARRAY_SIZE(pattern)), ==, ISP_MBOX_COMPLETE);
    for (i = 0; i < ARRAY_SIZE(pattern); i++) {
        g_assert_cmphex(isp_readw(qts, ISP_MAILBOX(1 + i)), ==, pattern[i]);
    }
    isp_mbox_ack(qts);
}

/*
 * One command from end to end. Both rings live in the processor's memory
 * and the adapter reaches them over XIO, so an inbound path that
 * does not work leaves the response producer where it was and the wait
 * runs out. The handle and the completion code are asserted rather than
 * the entry merely having changed: a status entry written into the wrong
 * slot, or carrying another command's handle, is not this command
 * completing.
 */
static void test_command_reaches_memory(const void *data)
{
    QTestState *qts = machine_shared_with_disks(data);
    uint8_t status[ISP_QUEUE_ENTRY_SIZE];

    init_queues(qts);
    absorb_unit_attention(qts, 0, 0x81);

    run_simple(qts, 0x82, 0, DISK_TARGET, 0, SCSI_TEST_UNIT_READY, status);
    g_assert_cmphex(get16le(status + ISP_STATUS_OFF_COMPLETION), ==,
                    ISP_IOCB_COMPLETE);
    g_assert_cmphex(get16le(status + ISP_STATUS_OFF_SCSI_STATUS), ==, 0);
    g_assert_cmphex(get16le(status + ISP_STATUS_OFF_STATE_FLAGS), ==,
                    ISP_STATE_FLAG_GOT_BUS | ISP_STATE_FLAG_GOT_TARGET |
                    ISP_STATE_FLAG_SENT_CDB | ISP_STATE_FLAG_GOT_STATUS);
    g_assert_cmphex(get16le(status + ISP_STATUS_OFF_STATUS_FLAGS), ==, 0);
}

/*
 * TEST UNIT READY only checks rings. Here READ moves a fixture sector into
 * guest memory through a driver-format descriptor. Compare every byte and
 * require zero residual plus data-phase and completion flags; status alone
 * cannot prove transfer.
 */
static void test_data_transfer_reaches_memory(const void *data)
{
    QTestState *qts = machine_shared_with_disks(data);
    uint8_t status[ISP_QUEUE_ENTRY_SIZE];
    uint8_t sector[SECTOR_BYTES];

    init_queues(qts);
    absorb_unit_attention(qts, 0, 0xa1);

    read_sector(qts, 0xa2, 0, 0, sector, status);
    g_assert_cmphex(get16le(status + ISP_STATUS_OFF_COMPLETION), ==,
                    ISP_IOCB_COMPLETE);
    g_assert_cmphex(get16le(status + ISP_STATUS_OFF_SCSI_STATUS), ==, 0);
    g_assert_cmphex(get16le(status + ISP_STATUS_OFF_STATE_FLAGS), ==,
                    ISP_STATE_FLAG_GOT_BUS | ISP_STATE_FLAG_GOT_TARGET |
                    ISP_STATE_FLAG_SENT_CDB |
                    ISP_STATE_FLAG_TRANSFERRED_DATA |
                    ISP_STATE_FLAG_GOT_STATUS |
                    ISP_STATE_FLAG_TRANSFER_COMPLETE);
    g_assert_cmphex(get16le(status + ISP_STATUS_OFF_STATUS_FLAGS), ==, 0);
    g_assert_cmpuint(get32le(status + ISP_STATUS_OFF_RESID), ==, 0);
    expect_first_sector(sector, 0);
}

/*
 * On the base system the heads run in widget mode, so the sector's DMA
 * reaches the Bedrock's shared inbound window. It must arrive there as one
 * buffer, not as 64 accesses of eight bytes.
 */
static void test_data_transfer_is_one_buffer(const void *data)
{
    GError *error = NULL;
    g_autofree char *trace = NULL;
    g_autofree char *contents = NULL;
    g_autofree char *args = NULL;
    MachineConfig traced = origin300;
    DiskPair disks;
    QTestState *qts;
    uint8_t status[ISP_QUEUE_ENTRY_SIZE];
    uint8_t sector[SECTOR_BYTES];
    g_autofree char *needle = g_strdup_printf(
        "len %u write 1 moved %u", SECTOR_BYTES, SECTOR_BYTES);
    int fd = g_file_open_tmp("sn1-io8-buffer-XXXXXX", &trace, &error);

    g_assert_no_error(error);
    close(fd);
    args = g_strdup_printf("%s -trace enable=sgi_bedrock_io_inbound_buffer,"
                           "file=%s", origin300.args, trace);
    traced.args = args;
    qts = machine_start_with_disks(&disks, &traced);
    init_queues(qts);
    absorb_unit_attention(qts, 0, 0xa1);
    read_sector(qts, 0xa2, 0, 0, sector, status);
    g_assert_cmphex(get16le(status + ISP_STATUS_OFF_COMPLETION), ==,
                    ISP_IOCB_COMPLETE);
    expect_first_sector(sector, 0);
    qtest_quit(qts);
    disks_remove(&disks);

    g_assert_true(g_file_get_contents(trace, &contents, NULL, NULL));
    g_assert_cmpint(g_unlink(trace), ==, 0);
    g_assert_nonnull(strstr(contents, needle));
}

typedef struct InboundMaskCase {
    const MachineConfig *machine;
    uint64_t denied_widget;
    bool permitted;
} InboundMaskCase;

/* The shared inbound window lacks the DMA requester's widget number. */
static void test_scsi_dma_with_inbound_mask(const void *data)
{
    const InboundMaskCase *mask_case = data;
    const uint8_t cdb[SCSI_CDB10_LEN] = { SCSI_READ_10, 0, 0, 0, 0, 0,
                                         0, 0, 1, 0 };
    const RingSeg seg = { DIRECT64(BUF_PHYS), SECTOR_BYTES };
    QTestState *qts = machine_shared_with_disks(mask_case->machine);
    uint8_t status[ISP_QUEUE_ENTRY_SIZE];
    uint8_t sector[SECTOR_BYTES];
    uint8_t sentinel[SECTOR_BYTES];

    init_queues(qts);
    absorb_unit_attention(qts, 0, 0xd1);
    qtest_memset(qts, BUF_PHYS, BUFFER_SENTINEL, SECTOR_BYTES);
    memset(sentinel, BUFFER_SENTINEL, sizeof(sentinel));
    qtest_writeq(qts, BEDROCK_IO + IO_INBOUND_ACCESS,
                 UINT64_MAX & ~mask_case->denied_widget);

    submit_command(qts, 0xd2, 0, DISK_TARGET, 0, cdb, sizeof(cdb),
                   ISP_REQ_CONTROL_DATA_IN, &seg);
    if (mask_case->permitted) {
        wait_for_completion(qts);
        take_status(qts, 0xd2, status);
        g_assert_cmphex(get16le(status + ISP_STATUS_OFF_COMPLETION), ==,
                        ISP_IOCB_COMPLETE);
        qtest_memread(qts, BUF_PHYS, sector, sizeof(sector));
        expect_first_sector(sector, 0);
    } else {
        qtest_clock_step(qts, 100 * STATUS_STEP_NS);
        g_assert_cmpuint(isp_readw(qts, ISP_REG_RESPONSE_QUEUE), ==,
                         ring.resp_next);
        qtest_memread(qts, BUF_PHYS, sector, sizeof(sector));
        g_assert_cmpmem(sector, sizeof(sector), sentinel, sizeof(sentinel));
    }
}

/*
 * WRITE fetches a guest-memory sector by head DMA read, then READ returns it
 * by DMA write. The source stride differs from both fixture disks and from
 * its own word reverse. Since inbound DMA is known unreversed, byte-exact
 * round-trip detects outbound reversal or wrong fetch address. Bit 55 matches
 * IRIX's request and disables byte-lane reversal in both directions.
 */
static void test_write_transfer_from_memory(const void *data)
{
    QTestState *qts = machine_shared_with_disks(data);
    uint8_t status[ISP_QUEUE_ENTRY_SIZE];
    uint8_t sent[SECTOR_BYTES];
    uint8_t got[SECTOR_BYTES];
    unsigned i;

    for (i = 0; i < SECTOR_BYTES; i++) {
        sent[i] = (uint8_t)(i * 13 + 5);
    }

    init_queues(qts);
    absorb_unit_attention(qts, 0, 0xc1);

    write_sector(qts, 0xc2, 0, SCRATCH_LBA, sent, status);
    g_assert_cmphex(get16le(status + ISP_STATUS_OFF_COMPLETION), ==,
                    ISP_IOCB_COMPLETE);
    g_assert_cmphex(get16le(status + ISP_STATUS_OFF_SCSI_STATUS), ==, 0);
    g_assert_cmphex(get16le(status + ISP_STATUS_OFF_STATE_FLAGS), ==,
                    ISP_STATE_FLAG_GOT_BUS | ISP_STATE_FLAG_GOT_TARGET |
                    ISP_STATE_FLAG_SENT_CDB |
                    ISP_STATE_FLAG_TRANSFERRED_DATA |
                    ISP_STATE_FLAG_GOT_STATUS |
                    ISP_STATE_FLAG_TRANSFER_COMPLETE);
    g_assert_cmphex(get16le(status + ISP_STATUS_OFF_STATUS_FLAGS), ==, 0);
    g_assert_cmpuint(get32le(status + ISP_STATUS_OFF_RESID), ==, 0);

    read_sector(qts, 0xc3, 0, SCRATCH_LBA, got, status);
    g_assert_cmphex(get16le(status + ISP_STATUS_OFF_COMPLETION), ==,
                    ISP_IOCB_COMPLETE);
    g_assert_cmpmem(got, sizeof(got), sent, sizeof(sent));
}

/*
 * Each channel has a disk at the same target number; only the request's
 * channel bit selects it. Aliased buses or channel routing return one disk's
 * sector twice, while the sectors differ at every offset.
 */
static void test_channels_are_independent(const void *data)
{
    QTestState *qts = machine_shared_with_disks(data);
    uint8_t status[ISP_QUEUE_ENTRY_SIZE];
    uint8_t sector[SECTOR_BYTES];

    init_queues(qts);
    absorb_unit_attention(qts, 0, 0xb1);
    absorb_unit_attention(qts, 1, 0xb2);

    read_sector(qts, 0xb3, 0, 0, sector, status);
    g_assert_cmphex(get16le(status + ISP_STATUS_OFF_COMPLETION), ==,
                    ISP_IOCB_COMPLETE);
    expect_first_sector(sector, 0);

    read_sector(qts, 0xb4, 1, 0, sector, status);
    g_assert_cmphex(get16le(status + ISP_STATUS_OFF_COMPLETION), ==,
                    ISP_IOCB_COMPLETE);
    expect_first_sector(sector, 1);
}

/*
 * Check the board-wired completion pin before and after the command. Adapter
 * interrupts stay disabled during ring setup to avoid earlier mailbox IRQs;
 * the pre-check catches a pin stuck high.
 */
static void test_completion_raises_head_f_pin(const void *data)
{
    uint8_t cdb[SCSI_CDB6_LEN] = { SCSI_TEST_UNIT_READY };
    QTestState *qts = machine_shared_with_disks(data);
    uint8_t status[ISP_QUEUE_ENTRY_SIZE];

    init_queues(qts);
    absorb_unit_attention(qts, 0, 0x91);

    isp_writew(qts, ISP_REG_BUS_CTRL,
               ISP_BUS_CTRL_INT_ENABLE | ISP_BUS_CTRL_RISC_INT_ENABLE);
    io8_route_interrupt(qts, IO8_SCSI_PIN, PI_TEST_PENDING_BIT);
    g_assert_cmpuint(head_f_pin(qts, IO8_SCSI_PIN), ==, 0);

    submit_command(qts, 0x92, 0, DISK_TARGET, 0, cdb, sizeof(cdb), 0, NULL);
    wait_for_completion(qts);
    g_assert_cmpuint(head_f_pin(qts, IO8_SCSI_PIN), ==, 1);

    /* Taking the entry clears the adapter's interrupt, and the pin falls. */
    take_status(qts, 0x92, status);
    g_assert_cmphex(get16le(status + ISP_STATUS_OFF_COMPLETION), ==,
                    ISP_IOCB_COMPLETE);
    g_assert_cmpuint(head_f_pin(qts, IO8_SCSI_PIN), ==, 0);
}


/* Head E's option slots reach the Bedrock through the catalogue's INTx map. */
#define HEAD_E_WIDGET 0xe
#define HEAD_E_CFG(dev) (IO_WIDGET(HEAD_E_WIDGET) + 0x20000 + (dev) * 0x1000)
#define HEAD_E_WINDOW(dev) (IO_WIDGET(HEAD_E_WIDGET) + \
                            ((dev) == 1 ? 0x400000 : 0x600000))
#define NI_CARD_PIN_REG 32
#define IOC3_INT_ENABLE_SET 0x20
#define IOC3_INT_KEYBOARD (1U << 22)

/* Map the card's BAR and route head E input @pin to the Bedrock. */
static void head_e_route_card(QTestState *qts, unsigned device, unsigned bar,
                              unsigned pin)
{
    qtest_writel(qts, HEAD_E_CFG(device) + bar, ADAPTER_MMIO);
    qtest_writel(qts, HEAD_E_CFG(device) + PCI_COMMAND,
                 PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    widget_reg_write(qts, HEAD_E_WIDGET, XBRIDGE_DEVICE(device),
                     XBRIDGE_DEVICE_MEMORY | (ADAPTER_MMIO >> 20));
    widget_reg_write(qts, HEAD_E_WIDGET, XBRIDGE_INT_UPPER,
                     XBRIDGE_HOST_PORT << 16);
    widget_reg_write(qts, HEAD_E_WIDGET, XBRIDGE_INT_LOWER,
                     PI_REMOTE_WINDOW + PI_PENDING_MODIFY);
    widget_reg_write(qts, HEAD_E_WIDGET, XBRIDGE_INT_HOST(pin),
                     (1U << 17) | PI_TEST_PENDING_BIT);
    widget_reg_write(qts, HEAD_E_WIDGET, XBRIDGE_INT_ENABLE,
                     1U << pin);
}

static unsigned head_e_pin_status(QTestState *qts, unsigned pin)
{
    return (widget_reg_read(qts, HEAD_E_WIDGET, XBRIDGE_INT_STATUS) >> pin) & 1;
}

/* An ISP1040 at device 1 raises INTA, which reaches head E input 1. */
static void test_head_e_option_card_raises_its_pin(const void *data)
{
    g_autofree char *prom = g_shell_quote(prom_path);
    QTestState *qts = qtest_initf(MACHINE_ARGS " -bios %s"
                                  " -device qlogic-isp1040,bus=head-e.0,"
                                  "addr=1", prom);

    head_e_route_card(qts, 1, PCI_BAR1, 1);
    qtest_writew(qts, HEAD_E_WINDOW(1) + GUEST_HALFWORD(ISP_REG_BUS_CTRL),
                 ISP_BUS_CTRL_INT_ENABLE | ISP_BUS_CTRL_RISC_INT_ENABLE);
    g_assert_cmpuint(head_e_pin_status(qts, 1), ==, 0);

    qtest_writew(qts, HEAD_E_WINDOW(1) + GUEST_HALFWORD(ISP_MAILBOX(0)),
                 ISP_MBOX_CMD_MAILBOX_REG_TEST);
    qtest_writew(qts, HEAD_E_WINDOW(1) + GUEST_HALFWORD(ISP_REG_HOST_CMD),
                 ISP_HOST_CMD_SET_HOST_INT << ISP_HOST_CMD_SHIFT);
    g_assert_cmpuint(head_e_pin_status(qts, 1), ==, 1);

    qtest_writew(qts, HEAD_E_WINDOW(1) + GUEST_HALFWORD(ISP_REG_SEMAPHORE), 0);
    qtest_writew(qts, HEAD_E_WINDOW(1) + GUEST_HALFWORD(ISP_REG_HOST_CMD),
                 ISP_HOST_CMD_CLEAR_RISC_INT << ISP_HOST_CMD_SHIFT);
    g_assert_cmpuint(head_e_pin_status(qts, 1), ==, 0);

    qtest_quit(qts);
}

typedef struct HeadEIntxCase {
    const MachineConfig *machine;
    unsigned device;
    unsigned card_pin;      /* PCI_INTERRUPT_PIN: 1 is INTA, 2 is INTB */
    unsigned head_input;
} HeadEIntxCase;

static QTestState *head_e_ni_shared(const MachineConfig *machine)
{
    QTestState **slot = machine == &fuel ? &shared_fuel_heade_qts :
                                           &shared_origin300_heade_qts;

    if (!*slot) {
        g_autofree char *prom = g_shell_quote(prom_path);

        *slot = qtest_initf(
            "%s -bios %s"
            " -device sgi-pci-expansion-ni-card,bus=head-e.0,"
            "addr=2.0,multifunction=on,interrupt-pin=1"
            " -device sgi-pci-expansion-ni-card,bus=head-e.0,"
            "addr=2.1,interrupt-pin=3"
            " -device sgi-pci-expansion-ni-card,bus=head-e.0,"
            "addr=2.2,interrupt-pin=2",
            machine->args, prom);
    } else {
        qtest_system_reset(*slot);
    }
    return *slot;
}

/* A test card at device 2 on INTA and INTB reaches inputs 2 and 6. */
static void test_head_e_option_card_intx(const void *data)
{
    const HeadEIntxCase *c = data;
    unsigned fn = c->card_pin == 2 ? 2 : 0;
    uint64_t win = HEAD_E_WINDOW(c->device) + fn * 0x1000;
    QTestState *qts = head_e_ni_shared(c->machine);

    head_e_route_card(qts, c->device, PCI_BAR0, c->head_input);
    if (fn) {
        qtest_writel(qts, HEAD_E_CFG(c->device) + fn * 0x100 + PCI_BAR0,
                     ADAPTER_MMIO + fn * 0x1000);
        qtest_writel(qts, HEAD_E_CFG(c->device) + fn * 0x100 + PCI_COMMAND,
                     PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    }
    qtest_writel(qts, win + NI_CARD_PIN_REG, 1);
    g_assert_cmpuint(head_e_pin_status(qts, c->head_input), ==, 1);
    g_assert_cmpuint(widget_reg_read(qts, HEAD_E_WIDGET, XBRIDGE_INT_STATUS) &
                     0xff, ==, 1U << c->head_input);
    qtest_writel(qts, win + NI_CARD_PIN_REG, 0);
    g_assert_cmpuint(head_e_pin_status(qts, c->head_input), ==, 0);
}

/*
 * INTA of function 0 and INTC of function 1 of device 2 share head E
 * input 2, so the input holds until both let go.
 */
static void test_head_e_shared_input(const void *data)
{
    const MachineConfig *machine = data;
    QTestState *qts = head_e_ni_shared(machine);
    uint64_t second = HEAD_E_WINDOW(2) + 0x1000;

    head_e_route_card(qts, 2, PCI_BAR0, 2);
    qtest_writel(qts, HEAD_E_CFG(2) + 0x100 + PCI_BAR0, ADAPTER_MMIO + 0x1000);
    qtest_writel(qts, HEAD_E_CFG(2) + 0x100 + PCI_COMMAND, PCI_COMMAND_MEMORY);

    qtest_writel(qts, HEAD_E_WINDOW(2) + NI_CARD_PIN_REG, 1);
    qtest_writel(qts, second + NI_CARD_PIN_REG, 1);
    g_assert_cmpuint(head_e_pin_status(qts, 2), ==, 1);
    qtest_writel(qts, HEAD_E_WINDOW(2) + NI_CARD_PIN_REG, 0);
    g_assert_cmpuint(head_e_pin_status(qts, 2), ==, 1);
    qtest_writel(qts, second + NI_CARD_PIN_REG, 0);
    g_assert_cmpuint(head_e_pin_status(qts, 2), ==, 0);
}

/*
 * An IOC3 sends its SuperIO line out on INTB, so a key press with the
 * keyboard interrupt enabled reaches head E input device ^ 4 (5 or 6).
 */
static void test_head_e_ioc3_card_raises_intb(const void *data)
{
    unsigned device = GPOINTER_TO_UINT(data);
    unsigned pin = device ^ 4;
    g_autofree char *prom = g_shell_quote(prom_path);
    QTestState *qts = qtest_initf(MACHINE_ARGS " -bios %s -device sgi-ioc3,"
                                  "bus=head-e.0,addr=%u", prom, device);
    QDict *resp;

    head_e_route_card(qts, device, PCI_BAR0, pin);
    qtest_writel(qts, HEAD_E_WINDOW(device) + IOC3_INT_ENABLE_SET,
                 IOC3_INT_KEYBOARD);
    g_assert_cmpuint(head_e_pin_status(qts, pin), ==, 0);

    resp = qtest_qmp(qts, "{ 'execute': 'input-send-event', 'arguments': "
                     "{ 'events': [ { 'type': 'key', 'data': { 'down': true, "
                     "'key': { 'type': 'qcode', 'data': 'a' } } } ] } }");
    g_assert_true(qdict_haskey(resp, "return"));
    qobject_unref(resp);
    g_assert_cmpuint(head_e_pin_status(qts, pin), ==, 1);
    g_assert_cmpuint(widget_reg_read(qts, HEAD_E_WIDGET, XBRIDGE_INT_STATUS) &
                     0xff, ==, 1U << pin);

    qtest_quit(qts);
}

/* Backend errors have returned; these requests wait for VM resume to retry. */
typedef struct RetryEvents {
    bool error[2];
    bool stopped;
    const char *operation;
} RetryEvents;

static bool retry_event(QTestState *qts, const char *name, QDict *event,
                        void *opaque)
{
    RetryEvents *events = opaque;
    QDict *data;
    const char *device;
    unsigned channel;

    if (!strcmp(name, "STOP")) {
        events->stopped = true;
        return true;
    }
    if (strcmp(name, "BLOCK_IO_ERROR")) {
        return false;
    }
    data = qdict_get_qdict(event, "data");
    g_assert_cmpstr(qdict_get_str(data, "operation"), ==, events->operation);
    g_assert_cmpstr(qdict_get_str(data, "action"), ==, "stop");
    device = qdict_get_str(data, "device");
    if (!strcmp(device, "d0")) {
        channel = 0;
    } else {
        g_assert_cmpstr(device, ==, "d1");
        channel = 1;
    }
    g_assert_false(events->error[channel]);
    events->error[channel] = true;
    return true;
}

static void prepare_read_retry_blkdebug_script(const char *debug_fn)
{
    FILE *debug_file = fopen(debug_fn, "w");
    int ret;

    g_assert_nonnull(debug_file);
    g_assert_cmpint(fputs("[inject-error]\n"
                          "event = \"read_aio\"\n"
                          "errno = \"5\"\n"
                          "state = \"1\"\n"
                          "immediately = \"off\"\n"
                          "\n"
                          "[set-state]\n"
                          "event = \"read_aio\"\n"
                          "state = \"1\"\n"
                          "new_state = \"2\"\n"
                          "\n"
                          "[inject-error]\n"
                          "event = \"read_aio\"\n"
                          "errno = \"0\"\n"
                          "state = \"2\"\n"
                          "immediately = \"on\"\n"
                          "\n"
                          "[inject-error]\n"
                          "event = \"write_aio\"\n"
                          "errno = \"0\"\n"
                          "state = \"2\"\n"
                          "immediately = \"on\"\n"
                          "\n"
                          "[set-state]\n"
                          "event = \"write_aio\"\n"
                          "state = \"2\"\n"
                          "new_state = \"1\"\n", debug_file), >=, 0);
    fflush(debug_file);
    g_assert(!ferror(debug_file));
    ret = fclose(debug_file);
    g_assert_cmpint(ret, ==, 0);
}

static QTestState *fuel_start_with_retry_disks(DiskPair *disks,
                                              char **config, bool write,
                                              bool reusable)
{
    g_autofree char *prom = g_shell_quote(prom_path);
    char *file[2];
    QTestState *qts;
    unsigned i;

    disks_create(disks);
    for (i = 0; i < 2; i++) {
        g_autofree char *name = g_strdup_printf("error%u.conf", i);
        g_autofree char *uri = NULL;

        config[i] = g_build_filename(disks->dir, name, NULL);
        if (reusable) {
            prepare_read_retry_blkdebug_script(config[i]);
        } else {
            prepare_blkdebug_script(config[i], write ? "write_aio" : "read_aio");
        }
        if (write) {
            FILE *script = fopen(config[i], "a");

            /* Fail a second attempt before permitting the third to succeed. */
            g_assert_nonnull(script);
            g_assert_cmpint(fputs("[inject-error]\n"
                                  "event = \"write_aio\"\n"
                                  "errno = \"5\"\n"
                                  "state = \"2\"\n"
                                  "immediately = \"off\"\n"
                                  "once = \"on\"\n", script), >=, 0);
            g_assert_cmpint(fclose(script), ==, 0);
        }
        uri = g_strdup_printf("blkdebug:%s:%s", config[i], disks->path[i]);
        file[i] = g_shell_quote(uri);
    }
    /* Geometry probing reads sector zero and would consume the injection. */
    qts = qtest_initf("%s -bios %s"
                      " -drive if=none,id=d0,format=raw,file=%s"
                      " -device scsi-hd,bus=scsi.0,scsi-id=1,lun=0,"
                      "drive=d0,rerror=stop,werror=stop,cyls=4,heads=16,secs=32"
                      " -drive if=none,id=d1,format=raw,file=%s"
                      " -device scsi-hd,bus=scsi.1,scsi-id=1,lun=0,"
                      "drive=d1,rerror=stop,werror=stop,cyls=4,heads=16,secs=32",
                      fuel.args, prom, file[0], file[1]);
    g_free(file[0]);
    g_free(file[1]);
    qtest_writeq(qts, BEDROCK_NODE0 + MD_MEMORY_CONFIG, fuel.memory_config);
    io8_scsi_attach(qts);
    init_queues(qts);
    absorb_unit_attention(qts, 0, 0xd0);
    absorb_unit_attention(qts, 1, 0xd1);
    return qts;
}

static QTestState *fuel_shared_read_retry(void)
{
    if (!shared_fuel_read_retry_qts) {
        shared_fuel_read_retry_qts = fuel_start_with_retry_disks(
            &shared_fuel_read_retry_disks, shared_fuel_read_retry_config,
            false, true);
        shared_fuel_read_retry_created = true;
    } else {
        qtest_qmp_set_event_callback(shared_fuel_read_retry_qts, NULL, NULL);
        qtest_system_reset(shared_fuel_read_retry_qts);
        /* Writing the scratch sector resets blkdebug state without vm_stop flush firing it. */
        qtest_qemu_io(shared_fuel_read_retry_qts, "d0", "write -P 0 %u %u",
                      SCRATCH_LBA * SECTOR_BYTES, SECTOR_BYTES);
        qtest_qemu_io(shared_fuel_read_retry_qts, "d1", "write -P 0 %u %u",
                      SCRATCH_LBA * SECTOR_BYTES, SECTOR_BYTES);
        qtest_writeq(shared_fuel_read_retry_qts,
                     BEDROCK_NODE0 + MD_MEMORY_CONFIG, fuel.memory_config);
        io8_scsi_attach(shared_fuel_read_retry_qts);
        init_queues(shared_fuel_read_retry_qts);
        absorb_unit_attention(shared_fuel_read_retry_qts, 0, 0xd0);
        absorb_unit_attention(shared_fuel_read_retry_qts, 1, 0xd1);
    }
    return shared_fuel_read_retry_qts;
}

static void submit_retry_io(QTestState *qts, uint32_t handle,
                            unsigned channel, bool write, bool short_read)
{
    uint8_t cdb[SCSI_CDB10_LEN] = { write ? SCSI_WRITE_10 : SCSI_READ_10 };
    uint32_t buffer = BUF_PHYS + channel * SECTOR_BYTES;
    const RingSeg seg = { DIRECT64(buffer), SECTOR_BYTES };

    put_lba10(cdb, write ? SCRATCH_LBA : 0, short_read ? 2 : 1);
    if (write) {
        uint8_t sector[SECTOR_BYTES];
        unsigned i;

        for (i = 0; i < SECTOR_BYTES; i++) {
            sector[i] = disk_byte(channel, i);
        }
        qtest_memwrite(qts, buffer, sector, sizeof(sector));
    } else {
        qtest_memset(qts, buffer, BUFFER_SENTINEL, SECTOR_BYTES);
    }
    submit_command(qts, handle, channel, DISK_TARGET, 0, cdb, sizeof(cdb),
                   write ? ISP_REQ_CONTROL_DATA_OUT : ISP_REQ_CONTROL_DATA_IN,
                   &seg);
}

static void expect_no_status(QTestState *qts)
{
    g_assert_cmphex(isp_readw(qts, ISP_REG_RESPONSE_QUEUE), ==,
                    ring.resp_next);
}

/* QMP round trips preserve both error events even when STOP interleaves. */
static void wait_for_retry_stop(QTestState *qts, RetryEvents *events)
{
    gint64 deadline = g_get_monotonic_time() + STATUS_WAIT_US;

    for (;;) {
        QDict *reply = qtest_qmp(qts, "{ 'execute': 'query-status' }");
        QDict *status = qdict_get_qdict(reply, "return");
        bool stopped = !qdict_get_bool(status, "running") &&
                       !strcmp(qdict_get_str(status, "status"), "io-error");

        if (g_get_monotonic_time() >= deadline) {
            g_test_message("retry state: errors=%u,%u stop=%u running=%u "
                           "status=%s response=%u consumer=%u",
                           events->error[0], events->error[1],
                           events->stopped, qdict_get_bool(status, "running"),
                           qdict_get_str(status, "status"),
                           isp_readw(qts, ISP_REG_RESPONSE_QUEUE),
                           ring.resp_next);
        }
        qobject_unref(reply);
        if (events->error[0] && events->error[1] && events->stopped &&
            stopped) {
            break;
        }
        g_assert_cmpint(g_get_monotonic_time(), <, deadline);
    }
    /* This reply arrives after the backend error callbacks have returned. */
    expect_no_status(qts);
}

static void expect_retry_payload(QTestState *qts, unsigned channel)
{
    uint8_t sector[SECTOR_BYTES];

    qtest_memread(qts, BUF_PHYS + channel * SECTOR_BYTES, sector,
                  sizeof(sector));
    expect_first_sector(sector, channel);
}

static void expect_retry_complete(const uint8_t *status)
{
    if (get16le(status + ISP_STATUS_OFF_COMPLETION) != ISP_IOCB_COMPLETE) {
        g_test_message("retry completion: handle=%x completion=%x resid=%u",
                       get32le(status + ISP_STATUS_OFF_HANDLE),
                       get16le(status + ISP_STATUS_OFF_COMPLETION),
                       get32le(status + ISP_STATUS_OFF_RESID));
    }
    g_assert_cmphex(get16le(status + ISP_STATUS_OFF_COMPLETION), ==,
                    ISP_IOCB_COMPLETE);
    g_assert_cmphex(get16le(status + ISP_STATUS_OFF_SCSI_STATUS), ==, 0);
    g_assert_cmpuint(get32le(status + ISP_STATUS_OFF_RESID), ==, 0);
}

typedef enum PendingRetryCase {
    RETRY_READ_RESUME,
    RETRY_READ_ABORT,
    RETRY_ABORT_DEVICE,
    RETRY_TARGET_RESET,
    RETRY_BUS_RESET,
    RETRY_WRITE_RESUME,
    RETRY_SHORT_READ,
    RETRY_READ_MIGRATE,
    RETRY_WRITE_MIGRATE,
    RETRY_SHORT_READ_MIGRATE,
} PendingRetryCase;

static QTestState *migrate_pending_retry(QTestState *from, DiskPair *disks)
{
    g_autofree char *prom = g_shell_quote(prom_path);
    g_autofree char *file0 = NULL;
    g_autofree char *file1 = NULL;
    g_autofree char *uri = NULL;
    QTestState *to;

    /* Failed writes have not changed either source disk. */
    disks_create(disks);
    file0 = g_shell_quote(disks->path[0]);
    file1 = g_shell_quote(disks->path[1]);
    uri = g_strdup_printf("unix:%s/migrate.sock", disks->dir);
    to = qtest_initf("%s -bios %s -incoming defer"
                     " -drive if=none,id=d0,format=raw,file=%s"
                     " -device scsi-hd,bus=scsi.0,scsi-id=1,lun=0,"
                     "drive=d0,rerror=stop,werror=stop,cyls=4,heads=16,secs=32"
                     " -drive if=none,id=d1,format=raw,file=%s"
                     " -device scsi-hd,bus=scsi.1,scsi-id=1,lun=0,"
                     "drive=d1,rerror=stop,werror=stop,cyls=4,heads=16,secs=32",
                     fuel.args, prom, file0, file1);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    qtest_quit(from);
    return to;
}

static void test_pending_retry(const void *data)
{
    PendingRetryCase test_case = GPOINTER_TO_INT(data);
    bool recovery = test_case == RETRY_READ_ABORT ||
                    test_case == RETRY_ABORT_DEVICE ||
                    test_case == RETRY_TARGET_RESET ||
                    test_case == RETRY_BUS_RESET;
    bool write = test_case == RETRY_WRITE_RESUME ||
                 test_case == RETRY_WRITE_MIGRATE;
    bool short_read = test_case == RETRY_SHORT_READ ||
                      test_case == RETRY_SHORT_READ_MIGRATE;
    bool migrate = test_case == RETRY_READ_MIGRATE ||
                   test_case == RETRY_WRITE_MIGRATE ||
                   test_case == RETRY_SHORT_READ_MIGRATE;
    bool shared = !write && !migrate;
    const uint32_t handles[] = { 0x12345671, 0x89abcd72 };
    DiskPair disks, destination_disks;
    char *config[2];
    RetryEvents events = { .operation = write ? "write" : "read" };
    QTestState *qts = shared ? fuel_shared_read_retry() :
                      fuel_start_with_retry_disks(&disks, config, write, false);
    uint8_t status[ISP_QUEUE_ENTRY_SIZE];
    uint8_t victim[SECTOR_BYTES], after[SECTOR_BYTES];
    unsigned i;

    qtest_qmp_set_event_callback(qts, retry_event, &events);
    qtest_qmp_assert_success(qts, "{ 'execute': 'cont' }");
    {
        QDict *reply = qtest_qmp(qts, "{ 'execute': 'query-status' }");

        g_assert_true(qdict_get_bool(qdict_get_qdict(reply, "return"),
                                     "running"));
        qobject_unref(reply);
    }
    submit_retry_io(qts, handles[0], 0, write, short_read);
    submit_retry_io(qts, handles[1], 1, write, short_read);
    wait_for_retry_stop(qts, &events);
    if (write) {
        events.error[0] = events.error[1] = events.stopped = false;
        qtest_qmp_assert_success(qts, "{ 'execute': 'cont' }");
        wait_for_retry_stop(qts, &events);
    }

    if (migrate) {
        qts = migrate_pending_retry(qts, &destination_disks);
    }
    if (recovery) {
        uint16_t in[] = { ISP_DEVICE_WORD(1, DISK_TARGET, 0), 0, 0 };
        uint16_t command;
        unsigned count = ARRAY_SIZE(in);

        switch (test_case) {
        case RETRY_READ_ABORT:
            command = ISP_MBOX_CMD_ABORT_COMMAND;
            in[1] = handles[1] >> 16;
            in[2] = (uint16_t)handles[1];
            break;
        case RETRY_ABORT_DEVICE:
            command = ISP_MBOX_CMD_ABORT_DEVICE;
            break;
        case RETRY_TARGET_RESET:
            command = ISP_MBOX_CMD_ABORT_TARGET;
            in[1] = 1;
            count = 2;
            break;
        case RETRY_BUS_RESET:
            command = ISP_MBOX_CMD_BUS_RESET;
            in[0] = 1;
            in[1] = 1;
            count = 2;
            break;
        default:
            g_assert_not_reached();
        }
        g_assert_cmphex(isp_mbox(qts, command, in, count), ==,
                        ISP_MBOX_COMPLETE);
        isp_mbox_ack(qts);
        wait_for_completion(qts);
        take_status(qts, handles[1], status);
        expect_no_status(qts);
        qtest_memread(qts, BUF_PHYS + SECTOR_BYTES, victim, sizeof(victim));
    }
    qtest_qmp_assert_success(qts, "{ 'execute': 'cont' }");
    if (recovery) {
        wait_for_completion(qts);
        take_status(qts, handles[0], status);
        expect_retry_complete(status);
        expect_retry_payload(qts, 0);
    } else {
        unsigned seen = 0;

        for (i = 0; i < 2; i++) {
            uint32_t handle;
            unsigned channel;

            wait_for_completion(qts);
            qtest_memread(qts, RESP_PHYS + ring.resp_next *
                          ISP_QUEUE_ENTRY_SIZE, status, sizeof(status));
            handle = get32le(status + ISP_STATUS_OFF_HANDLE);
            channel = handle == handles[0] ? 0 : 1;
            g_assert_cmphex(handle, ==, handles[channel]);
            g_assert_false(seen & (1U << channel));
            seen |= 1U << channel;
            take_status(qts, handle, status);
            if (short_read) {
                g_assert_cmphex(get16le(status + ISP_STATUS_OFF_COMPLETION),
                                ==, ISP_IOCB_DATA_UNDERRUN);
                g_assert_cmphex(get16le(status + ISP_STATUS_OFF_SCSI_STATUS),
                                ==, 0);
                g_assert_cmpuint(get32le(status + ISP_STATUS_OFF_RESID), ==,
                                 SECTOR_BYTES);
            } else {
                expect_retry_complete(status);
            }
            expect_retry_payload(qts, channel);
        }
        g_assert_cmpuint(seen, ==, 3);
    }
    expect_no_status(qts);
    if (write) {
        for (i = 0; i < 2; i++) {
            read_sector(qts, 0xf0 + i, i, SCRATCH_LBA, after, status);
            expect_retry_complete(status);
            expect_first_sector(after, i);
        }
        expect_no_status(qts);
    }
    /* New work proves progress beyond the retried survivor. */
    read_sector(qts, 0xe0, 0, 0, after, status);
    expect_retry_complete(status);
    expect_first_sector(after, 0);
    expect_no_status(qts);
    if (recovery) {
        qtest_memread(qts, BUF_PHYS + SECTOR_BYTES, after, sizeof(after));
        g_assert_cmpmem(after, sizeof(after), victim, sizeof(victim));
    }
    qtest_qmp_set_event_callback(qts, NULL, NULL);
    if (!shared) {
        qtest_quit(qts);
        if (migrate) {
            disks_remove(&destination_disks);
        }
        for (i = 0; i < 2; i++) {
            g_assert_cmpint(unlink(config[i]), ==, 0);
            g_free(config[i]);
        }
        disks_remove(&disks);
    }
}

int main(int argc, char **argv)
{
    static const InboundMaskCase inbound_masks[] = {
        { &origin300, UINT64_C(1) << 15, false },
        { &origin300, UINT64_C(1) << 14, false },
        { &origin300, 0, true },
    };
    static const InboundMaskCase fuel_inbound_masks[] = {
        { &fuel, UINT64_C(1) << 15, false },
        { &fuel, UINT64_C(1) << 14, false },
        { &fuel, 0, true },
    };
    static const HeadEIntxCase head_e_inta = { &origin300, 2, 1, 2 };
    static const HeadEIntxCase head_e_intb = { &origin300, 2, 2, 6 };
    static const HeadEIntxCase fuel_head_e_inta = { &fuel, 2, 1, 2 };
    static const HeadEIntxCase fuel_head_e_intb = { &fuel, 2, 2, 6 };
    int result;

    g_test_init(&argc, &argv, NULL);
    prom_path = create_prom();

    qtest_add_data_func("origin300/io8-scsi/identity", NULL, test_identity);
    qtest_add_data_func("origin300/head-e/option-card-raises-its-pin", NULL,
                        test_head_e_option_card_raises_its_pin);
    if (qtest_has_device("sgi-pci-expansion-ni-card")) {
        qtest_add_data_func("origin300/head-e/device2-inta", &head_e_inta,
                            test_head_e_option_card_intx);
        qtest_add_data_func("origin300/head-e/device2-intb", &head_e_intb,
                            test_head_e_option_card_intx);
        qtest_add_data_func("origin300/head-e/shared-input", &origin300,
                            test_head_e_shared_input);
        qtest_add_data_func("fuel/head-e/device2-inta", &fuel_head_e_inta,
                            test_head_e_option_card_intx);
        qtest_add_data_func("fuel/head-e/device2-intb", &fuel_head_e_intb,
                            test_head_e_option_card_intx);
        qtest_add_data_func("fuel/head-e/shared-input", &fuel,
                            test_head_e_shared_input);
    }
    qtest_add_data_func("origin300/head-e/ioc3-card-device1-intb",
                        GUINT_TO_POINTER(1), test_head_e_ioc3_card_raises_intb);
    qtest_add_data_func("origin300/head-e/ioc3-card-device2-intb",
                        GUINT_TO_POINTER(2), test_head_e_ioc3_card_raises_intb);
    qtest_add_data_func("origin300/io8-scsi/io8bt-command-register", NULL,
                        test_io8bt_command_register);
    qtest_add_data_func("origin300/io8-scsi/io8bt-latency-timer", NULL,
                        test_io8bt_latency_timer);
    qtest_add_data_func("origin300/io8-scsi/io8bt-power-management", NULL,
                        test_io8bt_power_management);
    qtest_add_data_func("origin300/io8-scsi/registers-through-the-fabric",
                        NULL, test_registers_through_the_fabric);
    qtest_add_data_func("origin300/io8-scsi/command-reaches-memory", NULL,
                        test_command_reaches_memory);
    qtest_add_data_func("origin300/io8-scsi/data-transfer-reaches-memory",
                        NULL, test_data_transfer_reaches_memory);
    qtest_add_data_func("origin300/io8-scsi/data-transfer-is-one-buffer",
                        NULL, test_data_transfer_is_one_buffer);
    qtest_add_data_func("origin300/io8-scsi/inbound-deny-15-allow-14",
                        &inbound_masks[0], test_scsi_dma_with_inbound_mask);
    qtest_add_data_func("origin300/io8-scsi/inbound-allow-15-deny-14",
                        &inbound_masks[1], test_scsi_dma_with_inbound_mask);
    qtest_add_data_func("origin300/io8-scsi/inbound-allow-both",
                        &inbound_masks[2], test_scsi_dma_with_inbound_mask);
    qtest_add_data_func("origin300/io8-scsi/write-transfer-from-memory",
                        NULL, test_write_transfer_from_memory);
    qtest_add_data_func("origin300/io8-scsi/channels-are-independent", NULL,
                        test_channels_are_independent);
    qtest_add_data_func("origin300/io8-scsi/cdrom-block-length", NULL,
                        test_cdrom_block_length);
    qtest_add_data_func("origin300/io8-scsi/completion-raises-pin", NULL,
                        test_completion_raises_head_f_pin);

    qtest_add_data_func("fuel/scsi/data-transfer-reaches-memory", &fuel,
                        test_data_transfer_reaches_memory);
    qtest_add_data_func("fuel/scsi/inbound-deny-15-allow-14",
                        &fuel_inbound_masks[0],
                        test_scsi_dma_with_inbound_mask);
    qtest_add_data_func("fuel/scsi/inbound-allow-15-deny-14",
                        &fuel_inbound_masks[1],
                        test_scsi_dma_with_inbound_mask);
    qtest_add_data_func("fuel/scsi/inbound-allow-both",
                        &fuel_inbound_masks[2],
                        test_scsi_dma_with_inbound_mask);
    qtest_add_data_func("fuel/scsi/write-transfer-from-memory", &fuel,
                        test_write_transfer_from_memory);
    qtest_add_data_func("fuel/scsi/completion-raises-pin", &fuel,
                        test_completion_raises_head_f_pin);

    qtest_add_data_func("fuel/scsi/pending-retry-resume", NULL,
                        test_pending_retry);
    qtest_add_data_func("fuel/scsi/pending-retry-command-abort",
                        GINT_TO_POINTER(RETRY_READ_ABORT), test_pending_retry);
    qtest_add_data_func("fuel/scsi/pending-retry-abort-device",
                        GINT_TO_POINTER(RETRY_ABORT_DEVICE),
                        test_pending_retry);
    qtest_add_data_func("fuel/scsi/pending-retry-target-reset",
                        GINT_TO_POINTER(RETRY_TARGET_RESET),
                        test_pending_retry);
    qtest_add_data_func("fuel/scsi/pending-retry-bus-reset",
                        GINT_TO_POINTER(RETRY_BUS_RESET), test_pending_retry);
    qtest_add_data_func("fuel/scsi/pending-retry-write-resume",
                        GINT_TO_POINTER(RETRY_WRITE_RESUME),
                        test_pending_retry);
    qtest_add_data_func("fuel/scsi/pending-retry-short-read",
                        GINT_TO_POINTER(RETRY_SHORT_READ), test_pending_retry);

    qtest_add_data_func("fuel/scsi/pending-retry-read-migration",
                        GINT_TO_POINTER(RETRY_READ_MIGRATE),
                        test_pending_retry);
    qtest_add_data_func("fuel/scsi/pending-retry-write-migration",
                        GINT_TO_POINTER(RETRY_WRITE_MIGRATE),
                        test_pending_retry);
    qtest_add_data_func("fuel/scsi/pending-retry-short-read-migration",
                        GINT_TO_POINTER(RETRY_SHORT_READ_MIGRATE),
                        test_pending_retry);

    result = g_test_run();
    if (shared_origin300_disks_qts) {
        qtest_quit(shared_origin300_disks_qts);
    }
    if (shared_origin300_disks_created) {
        disks_remove(&shared_origin300_disks);
    }
    if (shared_fuel_disks_qts) {
        qtest_quit(shared_fuel_disks_qts);
    }
    if (shared_fuel_disks_created) {
        disks_remove(&shared_fuel_disks);
    }
    if (shared_origin300_heade_qts) {
        qtest_quit(shared_origin300_heade_qts);
    }
    if (shared_fuel_heade_qts) {
        qtest_quit(shared_fuel_heade_qts);
    }
    if (shared_fuel_read_retry_qts) {
        qtest_quit(shared_fuel_read_retry_qts);
    }
    if (shared_fuel_read_retry_created) {
        for (unsigned i = 0; i < 2; i++) {
            g_assert_cmpint(unlink(shared_fuel_read_retry_config[i]), ==, 0);
            g_free(shared_fuel_read_retry_config[i]);
        }
        disks_remove(&shared_fuel_read_retry_disks);
    }
    g_assert_cmpint(g_unlink(prom_path), ==, 0);
    g_free(prom_path);
    return result;
}

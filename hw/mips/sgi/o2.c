/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
/*
 * O2 and O2+ (IP32) functional products with QTest register fixtures.
 * The O2 has a 195 MHz R10000 and the O2+ a 400 MHz R12000, with 1 or
 * 2 MiB L2 respectively and 1 GiB RAM.
 * Coherent memory, reset geometry, boot-RAM routing and native PCI byte
 * mapping retain the documented functional approximations. Fitted reset
 * straps and DIMM mapping remain unknown. Firmware, flash protection,
 * platform identity and password-clear inputs are supplied by the caller.
 * QTest alone admits diagnostic populations and optional test devices.
 * Migration refusals are listed in ip32.rst.
 */
#include "qemu/osdep.h"
#include <glib/gstdio.h>
#include "qemu/cutils.h"
#include "qemu/bswap.h"
#include "qemu/datadir.h"
#include "qemu/log.h"
#include "qemu/main-loop.h"
#include "qemu/timer.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "qemu/error-report.h"
#include "hw/core/boards.h"
#include "hw/core/clock.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-clock.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/sysbus.h"
#include "hw/mips/mips.h"
#include "hw/mips/sgi/crime.h"
#include "hw/mips/sgi/mace.h"
#include "hw/mips/sgi/o2-rom.h"
#include "hw/mips/sgi/regs/crime.h"
#include "hw/mips/sgi/sgi-board-cdrom.h"
#include "hw/mips/sgi/sgi-board-mac.h"
#include "hw/mips/sgi/sgi-cpu.h"
#include "hw/mips/sgi/sgi-machines.h"
#include "hw/mips/sgi/sgi-graphics.h"
#include "hw/mips/sgi/sgi-selection.h"
#include "hw/mips/sgi/sgi-storage.h"
#include "hw/pci/pci.h"
#include "hw/pci/pci_device.h"
#include "hw/pci/pci_host.h"
#include "hw/scsi/scsi.h"
#include "hw/scsi/aic7880.h"
#include "migration/blocker.h"
#include "migration/vmstate.h"
#include "net/util.h"
#include "qemu/module.h"
#include "qemu/notify.h"
#include "system/address-spaces.h"
#include "system/block-backend.h"
#include "system/cpus.h"
#include "system/reset.h"
#include "system/system.h"
#include "system/qtest.h"
#include "system/runstate.h"
#include "system/tcg.h"
#include "accel/tcg/cpu-ops.h"
#include "target/mips/cpu.h"
#include "trace.h"

#define O2_RAM_SIZE (64 * MiB)
#define O2_RAM_OPTIONAL_SIZE (128 * MiB)
#define O2_RAM_BANKED_SIZE (1 * GiB)
#define O2_BANKED_RAM_MESSAGE \
    "RAM must fill at most eight banks of 128 or 32 MiB"
#define O2_CRIME_BASE 0x14000000ULL
#define O2_GBE_BASE 0x16000000ULL
#define O2_VICE_BASE 0x17000000ULL
#define O2_VICE_SIZE (1 * MiB)
/* The specification's Vice-C, "TRE", and the chip's one 15 ns clock. */
#define O2_VICE_PART_ID 0xe3
#define O2_VICE_CLOCK_HZ 66666666
#define O2_PCI_LOW_IO 0x18000000ULL
#define O2_AIC_PCI_VIEW 0x1a000000ULL
#define O2_PCI_HIGH_VIEW 0x280000000ULL
#define O2_PCI_IO 0x100000000ULL
#define O2_OPTION_SLOT 3
#define O2_MACE_BASE 0x1f000000ULL
#define O2_ROM_BASE 0x1fc00000ULL
#define O2_PRIVATE_SIZE 0x1008
#define TYPE_O2_PRIVATE_ROUTER "o2-private-router"
#define O2_RESET_ROM_VADDR 0xffffffffbfc00000ULL
#define O2_PRIVATE_POLL_NS (1 * SCALE_MS)
/* The identity chip's memory, DS2502 data bytes. */
#define O2_IDENTITY_SIZE 128
/*
 * The chip's status bytes, an approximation like the memory filler: seven
 * 0xff, the DS2502's unprogrammed state, then the fixed 0x00 the responder
 * adds itself.
 */
#define O2_IDENTITY_STATUS "ffffffffffffff"

typedef struct O2MachineState {
    MachineState parent;
    SGIIdleDetect idle_detect;
    char *rom_image;
    char *rom_at29_protection;
    char *rom_at29_lower_lock;
    char *rom_at29_upper_lock;
    char *storage_event_file;
    /* emu-id=: the number the clock serial carries, 0 by default. */
    SGIBoardIdentityInputs identity;
    char *mac;
    /* Catalogue storage item name -> the block node or drive it binds. */
    GHashTable *storage;
    char *identity_eprom_file;
    /* The identity chip the product machine built or replayed. */
    uint8_t identity_image[O2_IDENTITY_SIZE];
    bool identity_ready;
    char *password_clear_input;
    uint32_t rom_size;
    uint32_t rom_offset;
    uint16_t rom_pad_byte;
    MemoryRegion cpu_uncached;
    MemoryRegion cpu_physical;
    MemoryRegion cpu_cached;
    MemoryRegion cpu_cached_physical;
    MemoryRegion private_filter;
    IOMMUMemoryRegion private_router;
    MemoryRegion private_ram;
    AddressSpace private_as;
    MemoryListener private_memory_listener;
    MemoryRegion cpu_uncached_physical;
    MemoryRegion vice_window;
    MemoryRegion vice_dma;
    MemoryRegion vice_dma_ram[3];
    bool vice;
    Clock *cpuclk;
    PCIBus *pci_bus;
    PCIDevice *aic[2];
    GSList *storage_targets;
    PCIDevice *mace_dma_card;
    Notifier machine_done;
    Notifier storage_exit;
    Error *migration_blocker;
    Error *option_blocker;
    Error *storage_unplug_blocker;
    bool machine_done_registered;
    bool storage_exit_registered;
    bool vmstate_registered;
    bool rom_at29c040a;
    bool banked_ram;
    bool product;
    /* What the machine properties ask for, and the machine they give. */
    SGISelection selection;
    SGIMachineBuild *build;
    bool test_properties_set;
    bool reset_low_ram_approx;
    bool empty_renderer_status;
    bool functional_memory_transfer;
    bool legacy_crime_software;
    bool prom_private_window;
    bool prom_sb64_reset;
    bool gbe11_registers;
    uint64_t gbe_external_ttl_hz;
    bool gbe_one_tile_diagnostic;
    bool aic_pci_diagnostic;
    bool diagnostic_lower_pci_byte_identity;
    bool storage_event_failed;
    bool storage_event_short_write;
    bool storage_event_final_sync_fail;
    bool mace_bank_dma_fixture;
    bool identity_diagnostic;
    bool mace_misc_word_pio;
    bool mace_eth_low_dma_compat;
    bool prom_id_word;
    bool iris_renderer;
    bool phy_ics1890;
    uint8_t phy_address;
    bool private_armed;
    bool private_active;
    bool private_sample_queued;
    bool private_incomplete_reported;
    bool private_low_exec_reported;
    bool private_memory_changed;
    bool private_router_ready;
    bool private_release_at_stack;
    MIPSCPU *private_cpu;
    QEMUTimer *private_timer;
    uint8_t private_backing[O2_PRIVATE_SIZE];
    int storage_event_fd;
    uint64_t storage_attempts;
    uint64_t storage_records;
} O2MachineState;

static bool o2_storage_event_write(O2MachineState *s, const char *line,
                                   size_t length, bool final_record)
{
    ssize_t written;

    if (s->storage_event_short_write) {
        s->storage_event_short_write = false;
        written = write(s->storage_event_fd, line, length / 2);
        errno = EIO;
        return false;
    }
    do {
        written = write(s->storage_event_fd, line, length);
    } while (written < 0 && errno == EINTR);
    if (written >= 0 && written != (ssize_t)length) {
        errno = EIO;
        return false;
    }
    if (final_record && s->storage_event_final_sync_fail &&
        written == (ssize_t)length) {
        errno = EIO;
        return false;
    }
    return written == (ssize_t)length &&
           qemu_fdatasync(s->storage_event_fd) == 0;
}

static void o2_storage_event_fail(O2MachineState *s)
{
    if (s->storage_event_failed) {
        return;
    }
    s->storage_event_failed = true;
    error_report("o2 storage diagnostic event write failed: %s",
                 g_strerror(errno));
    qemu_system_vmstop_request_prepare();
    qemu_system_vmstop_request(RUN_STATE_INTERNAL_ERROR);
}

static bool o2_storage_report(void *opaque, PCIDevice *requester,
                              uint32_t pci_addr, bool to_memory,
                              uint32_t length, MemTxResult result)
{
    O2MachineState *s = opaque;
    char line[320];
    int n;

    s->storage_attempts++;
    if (s->storage_event_failed || s->storage_event_fd < 0) {
        return false;
    }
    n = snprintf(line, sizeof(line),
                 "{\"type\":\"dma\",\"sequence\":%" PRIu64
                 ",\"requester\":\"%02x:%02x.%u\","
                 "\"pci_address\":\"0x%08" PRIx32
                 "\",\"direction\":\"%s\",\"length\":%" PRIu32
                 ",\"result\":%u,\"policy\":\"diagnostic-byte-identity\"}\n",
                 s->storage_attempts,
                 (unsigned)pci_bus_num(pci_get_bus(requester)),
                 PCI_SLOT(requester->devfn), PCI_FUNC(requester->devfn),
                 pci_addr, to_memory ? "to-memory" : "from-memory",
                 length, (unsigned)result);
    if (n < 0 || (size_t)n >= sizeof(line)) {
        errno = EOVERFLOW;
        o2_storage_event_fail(s);
        return false;
    }
    if (!o2_storage_event_write(s, line, n, false)) {
        o2_storage_event_fail(s);
        return false;
    }
    s->storage_records++;
    return true;
}

static void o2_storage_exit(Notifier *notifier, void *data)
{
    O2MachineState *s = container_of(notifier, O2MachineState, storage_exit);
    char line[160];
    int n;
    int offset_errno;
    bool written = false;
    off_t complete_offset;

    if (s->storage_event_fd < 0) {
        return;
    }
    if (!s->storage_event_failed) {
        complete_offset = lseek(s->storage_event_fd, 0, SEEK_CUR);
        offset_errno = errno;
        n = snprintf(line, sizeof(line),
                     "{\"type\":\"complete\",\"attempts\":%" PRIu64
                     ",\"records\":%" PRIu64 ",\"complete\":true}\n",
                     s->storage_attempts, s->storage_records);
        if (complete_offset < 0) {
            errno = offset_errno;
        } else if (n < 0 || (size_t)n >= sizeof(line)) {
            errno = EOVERFLOW;
        } else {
            written = o2_storage_event_write(s, line, n, true);
        }
        if (!written) {
            int write_errno = errno;

            if (complete_offset >= 0 &&
                (ftruncate(s->storage_event_fd, complete_offset) < 0 ||
                 qemu_fdatasync(s->storage_event_fd) < 0)) {
                error_report("o2 cannot remove incomplete storage "
                             "completion record: %s", g_strerror(errno));
            }
            error_report("o2 storage diagnostic final event write "
                         "failed: %s", g_strerror(write_errno));
            close(s->storage_event_fd);
            s->storage_event_fd = -1;
            fflush(stderr);
            /* Exit notifiers run after QEMU has chosen its normal status. */
            _Exit(EXIT_FAILURE);
        }
    }
    close(s->storage_event_fd);
    s->storage_event_fd = -1;
}

static char *o2_get_bank_profile(Object *obj, Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    return g_strdup(s->banked_ram ? "8x128m-synthetic" : "");
}

static void o2_set_bank_profile(Object *obj, const char *value, Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    s->test_properties_set = true;
    if (phase_check(PHASE_MACHINE_INITIALIZED)) {
        error_setg(errp, "bank-profile cannot change once the machine "
                         "is built");
        return;
    }
    if (strcmp(value, "8x128m-synthetic")) {
        error_setg(errp, "o2 supports only bank-profile=8x128m-synthetic");
        return;
    }
    s->banked_ram = true;
}

static bool o2_get_reset_low_ram_approx(Object *obj, Error **errp)
{
    return ((O2MachineState *)obj)->reset_low_ram_approx;
}

static void o2_set_reset_low_ram_approx(Object *obj, bool value,
                                        Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    s->test_properties_set = true;
    if (phase_check(PHASE_MACHINE_INITIALIZED)) {
        error_setg(errp, "reset-low-ram-approx cannot change once the "
                         "machine is built");
        return;
    }
    s->reset_low_ram_approx = value;
}

static char *o2_get_crime_profile(Object *obj, Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    return g_strdup(s->legacy_crime_software ? "legacy-software" : "1.5");
}

static void o2_set_crime_profile(Object *obj, const char *value, Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    s->test_properties_set = true;
    if (phase_check(PHASE_MACHINE_INITIALIZED)) {
        error_setg(errp, "crime-profile cannot change once the machine "
                   "is built");
        return;
    }
    if (strcmp(value, "1.5") && strcmp(value, "legacy-software")) {
        error_setg(errp, "crime-profile must be 1.5 or legacy-software");
        return;
    }
    s->legacy_crime_software = !strcmp(value, "legacy-software");
}

static bool o2_get_functional_memory_transfer(Object *obj, Error **errp)
{
    return ((O2MachineState *)obj)->functional_memory_transfer;
}

static void o2_set_functional_memory_transfer(Object *obj, bool value,
                                             Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    s->test_properties_set = true;
    if (phase_check(PHASE_MACHINE_INITIALIZED)) {
        error_setg(errp, "functional-memory-transfer cannot change once the "
                   "machine is initialized");
        return;
    }
    s->functional_memory_transfer = value;
}

static bool o2_get_empty_renderer_status(Object *obj, Error **errp)
{
    return ((O2MachineState *)obj)->empty_renderer_status;
}

static void o2_set_empty_renderer_status(Object *obj, bool value,
                                         Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    s->test_properties_set = true;
    if (phase_check(PHASE_MACHINE_INITIALIZED)) {
        error_setg(errp, "empty-renderer-status cannot change once the "
                         "machine is built");
        return;
    }
    s->empty_renderer_status = value;
}

static bool o2_get_prom_private_window(Object *obj, Error **errp)
{
    return ((O2MachineState *)obj)->prom_private_window;
}

static void o2_set_prom_private_window(Object *obj, bool value, Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    s->test_properties_set = true;
    if (phase_check(PHASE_MACHINE_INITIALIZED)) {
        error_setg(errp, "prom-private-window cannot change once the "
                         "machine is built");
        return;
    }
    s->prom_private_window = value;
}

static bool o2_get_prom_sb64_reset(Object *obj, Error **errp)
{
    return ((O2MachineState *)obj)->prom_sb64_reset;
}

static void o2_set_prom_sb64_reset(Object *obj, bool value, Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    s->test_properties_set = true;
    if (phase_check(PHASE_MACHINE_INITIALIZED)) {
        error_setg(errp, "prom-sb64-reset cannot change once the "
                         "machine is built");
        return;
    }
    s->prom_sb64_reset = value;
}

static bool o2_get_gbe11_registers(Object *obj, Error **errp)
{
    return ((O2MachineState *)obj)->gbe11_registers;
}

static void o2_set_gbe11_registers(Object *obj, bool value, Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    s->test_properties_set = true;
    if (phase_check(PHASE_MACHINE_INITIALIZED)) {
        error_setg(errp, "gbe11-registers cannot change once the "
                         "machine is built");
        return;
    }
    s->gbe11_registers = value;
}

static void o2_get_gbe_external_ttl_hz(Object *obj, Visitor *v,
                                    const char *name, void *opaque,
                                    Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    visit_type_uint64(v, name, &s->gbe_external_ttl_hz, errp);
}

static void o2_set_gbe_external_ttl_hz(Object *obj, Visitor *v,
                                    const char *name, void *opaque,
                                    Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;
    uint64_t hz;

    s->test_properties_set = true;
    if (phase_check(PHASE_MACHINE_INITIALIZED)) {
        error_setg(errp, "gbe-external-ttl-hz cannot change once the "
                         "machine is built");
        return;
    }
    if (!visit_type_uint64(v, name, &hz, errp)) {
        return;
    }
    if (hz > 1000000000) {
        error_setg(errp, "gbe-external-ttl-hz must be from 0 through "
                         "1000000000");
        return;
    }
    s->gbe_external_ttl_hz = hz;
}

static bool o2_get_gbe_one_tile_diagnostic(Object *obj, Error **errp)
{
    return ((O2MachineState *)obj)->gbe_one_tile_diagnostic;
}

static void o2_set_gbe_one_tile_diagnostic(Object *obj, bool value,
                                           Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    s->test_properties_set = true;
    if (phase_check(PHASE_MACHINE_INITIALIZED)) {
        error_setg(errp, "gbe-one-tile-diagnostic cannot change once the "
                         "machine is built");
        return;
    }
    s->gbe_one_tile_diagnostic = value;
}

static bool o2_get_aic_pci_diagnostic(Object *obj, Error **errp)
{
    return ((O2MachineState *)obj)->aic_pci_diagnostic;
}

static void o2_set_aic_pci_diagnostic(Object *obj, bool value, Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    s->test_properties_set = true;
    if (phase_check(PHASE_MACHINE_INITIALIZED)) {
        error_setg(errp, "aic-pci-diagnostic cannot change once the "
                         "machine is built");
        return;
    }
    s->aic_pci_diagnostic = value;
}

static bool o2_get_diagnostic_lower_pci_byte_identity(Object *obj,
                                                       Error **errp)
{
    return ((O2MachineState *)obj)->diagnostic_lower_pci_byte_identity;
}

static void o2_set_diagnostic_lower_pci_byte_identity(Object *obj,
                                                       bool value,
                                                       Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    s->test_properties_set = true;
    if (phase_check(PHASE_MACHINE_INITIALIZED)) {
        error_setg(errp, "diagnostic-lower-pci-byte-identity cannot change "
                         "once the machine is built");
        return;
    }
    s->diagnostic_lower_pci_byte_identity = value;
}

static char *o2_get_storage_event_file(Object *obj, Error **errp)
{
    return g_strdup(((O2MachineState *)obj)->storage_event_file);
}

static void o2_set_storage_event_file(Object *obj, const char *value,
                                      Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    s->test_properties_set = true;
    if (phase_check(PHASE_MACHINE_INITIALIZED)) {
        error_setg(errp, "storage-diagnostic-event-file cannot change "
                         "once the machine is built");
        return;
    }
    g_free(s->storage_event_file);
    s->storage_event_file = g_strdup(value);
}

static bool o2_get_storage_event_short_write(Object *obj, Error **errp)
{
    return ((O2MachineState *)obj)->storage_event_short_write;
}

static void o2_set_storage_event_short_write(Object *obj, bool value,
                                             Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    s->test_properties_set = true;
    if (!qtest_enabled() || !s->diagnostic_lower_pci_byte_identity) {
        error_setg(errp, "storage event short-write injection requires "
                         "the QTest storage diagnostic");
        return;
    }
    s->storage_event_short_write = value;
}

static bool o2_get_storage_event_final_sync_fail(Object *obj, Error **errp)
{
    return ((O2MachineState *)obj)->storage_event_final_sync_fail;
}

static void o2_set_storage_event_final_sync_fail(Object *obj, bool value,
                                                 Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    s->test_properties_set = true;
    if (!qtest_enabled() || !s->diagnostic_lower_pci_byte_identity) {
        error_setg(errp, "storage final-sync injection requires "
                         "the QTest storage diagnostic");
        return;
    }
    s->storage_event_final_sync_fail = value;
}

static bool o2_get_mace_bank_dma_fixture(Object *obj, Error **errp)
{
    return ((O2MachineState *)obj)->mace_bank_dma_fixture;
}

static void o2_set_mace_bank_dma_fixture(Object *obj, bool value,
                                         Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    s->test_properties_set = true;
    if (phase_check(PHASE_MACHINE_INITIALIZED)) {
        error_setg(errp, "mace-bank-dma-fixture cannot change once the "
                         "machine is built");
        return;
    }
    s->mace_bank_dma_fixture = value;
}

static bool o2_get_identity_diagnostic(Object *obj, Error **errp)
{
    return ((O2MachineState *)obj)->identity_diagnostic;
}

static void o2_set_identity_diagnostic(Object *obj, bool value, Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    s->test_properties_set = true;
    if (phase_check(PHASE_MACHINE_INITIALIZED)) {
        error_setg(errp, "identity-diagnostic cannot change once the "
                         "machine is built");
        return;
    }
    s->identity_diagnostic = value;
}

static bool o2_get_mace_misc_word_pio(Object *obj, Error **errp)
{
    return ((O2MachineState *)obj)->mace_misc_word_pio;
}

static void o2_set_mace_misc_word_pio(Object *obj, bool value, Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    s->test_properties_set = true;
    if (phase_check(PHASE_MACHINE_INITIALIZED)) {
        error_setg(errp, "mace-misc-word-pio cannot change once the "
                         "machine is built");
        return;
    }
    s->mace_misc_word_pio = value;
}

static bool o2_get_mace_eth_low_dma_compat(Object *obj, Error **errp)
{
    return ((O2MachineState *)obj)->mace_eth_low_dma_compat;
}

static void o2_set_mace_eth_low_dma_compat(Object *obj, bool value,
                                            Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    s->test_properties_set = true;
    if (phase_check(PHASE_MACHINE_INITIALIZED)) {
        error_setg(errp, "mace-eth-low-dma-compat cannot change once the "
                         "machine is built");
        return;
    }
    s->mace_eth_low_dma_compat = value;
}

static char *o2_get_identity_eprom_file(Object *obj, Error **errp)
{
    return g_strdup(((O2MachineState *)obj)->identity_eprom_file);
}

static void o2_set_identity_eprom_file(Object *obj, const char *value,
                                       Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    if (phase_check(PHASE_MACHINE_INITIALIZED)) {
        error_setg(errp, "identity-eprom-file cannot change once the "
                         "machine is built");
        return;
    }
    g_free(s->identity_eprom_file);
    s->identity_eprom_file = g_strdup(value);
}

static char *o2_get_password_clear_input(Object *obj, Error **errp)
{
    return g_strdup(((O2MachineState *)obj)->password_clear_input);
}

static void o2_set_password_clear_input(Object *obj, const char *value,
                                        Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    if (phase_check(PHASE_MACHINE_INITIALIZED)) {
        error_setg(errp, "password-clear-input cannot change once the "
                         "machine is built");
        return;
    }
    if (strcmp(value, "0") && strcmp(value, "1")) {
        error_setg(errp, "password-clear-input must be 0 or 1");
        return;
    }
    g_free(s->password_clear_input);
    s->password_clear_input = g_strdup(value);
}

static bool o2_get_prom_id_word(Object *obj, Error **errp)
{
    return ((O2MachineState *)obj)->prom_id_word;
}

static void o2_set_prom_id_word(Object *obj, bool value, Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    s->test_properties_set = true;
    if (phase_check(PHASE_MACHINE_INITIALIZED)) {
        error_setg(errp, "prom-id-word cannot change once the "
                         "machine is built");
        return;
    }
    s->prom_id_word = value;
}

static bool o2_get_iris_renderer(Object *obj, Error **errp)
{
    return ((O2MachineState *)obj)->iris_renderer;
}

static void o2_set_iris_renderer(Object *obj, bool value, Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    if (phase_check(PHASE_MACHINE_INITIALIZED)) {
        error_setg(errp, "iris-renderer cannot change once the "
                         "machine is built");
        return;
    }
    s->iris_renderer = value;
}

static bool o2_get_vice(Object *obj, Error **errp)
{
    return ((O2MachineState *)obj)->vice;
}

static void o2_set_vice(Object *obj, bool value, Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    if (phase_check(PHASE_MACHINE_INITIALIZED)) {
        error_setg(errp, "vice cannot change once the machine is built");
        return;
    }
    s->vice = value;
}

enum {
    O2_PRIVATE_DECODED,
    O2_PRIVATE_RAM,
    O2_PRIVATE_INDEXES,
};

static int o2_private_attrs_to_index(IOMMUMemoryRegion *iommu,
                                    MemTxAttrs attrs)
{
    O2MachineState *s = container_of(iommu, O2MachineState, private_router);

    return current_cpu == CPU(s->private_cpu) && attrs.mips_cca == 3 ?
           O2_PRIVATE_RAM : O2_PRIVATE_DECODED;
}

static int o2_private_num_indexes(IOMMUMemoryRegion *iommu)
{
    return O2_PRIVATE_INDEXES;
}

static IOMMUTLBEntry o2_private_translate(IOMMUMemoryRegion *iommu,
                                        hwaddr addr, IOMMUAccessFlags flags,
                                        int index)
{
    O2MachineState *s = container_of(iommu, O2MachineState, private_router);

    return (IOMMUTLBEntry) {
        .target_as = index == O2_PRIVATE_RAM ?
                     &s->private_as : &address_space_memory,
        .iova = addr & ~UINT64_C(0xfff),
        .translated_addr = addr & ~UINT64_C(0xfff),
        .addr_mask = 0xfff,
        .perm = IOMMU_RW,
    };
}

static void o2_private_memory_changed(MemoryListener *listener,
                                      MemoryRegionSection *section)
{
    O2MachineState *s = container_of(listener, O2MachineState,
                                    private_memory_listener);

    s->private_memory_changed = true;
}

static void o2_private_memory_notify(CPUState *cpu, run_on_cpu_data data)
{
    O2MachineState *s = data.host_ptr;
    IOMMUTLBEvent event = {
        .type = IOMMU_NOTIFIER_UNMAP,
        .entry = {
            .target_as = &address_space_memory,
            .iova = 0,
            .addr_mask = UINT64_MAX,
            .perm = IOMMU_NONE,
        },
    };

    memory_region_notify_iommu(&s->private_router, O2_PRIVATE_DECODED, event);
}

static void o2_private_memory_commit(MemoryListener *listener)
{
    O2MachineState *s = container_of(listener, O2MachineState,
                                    private_memory_listener);
    CPUState *cpu = s->private_cpu ? CPU(s->private_cpu) : NULL;

    if (s->private_memory_changed) {
        s->private_memory_changed = false;
        /* The machine outlives its fixed CPU's queued work. */
        if (cpu && cpu->halt_cond) {
            async_run_on_cpu(cpu, o2_private_memory_notify,
                              RUN_ON_CPU_HOST_PTR(s));
        } else {
            o2_private_memory_notify(cpu, RUN_ON_CPU_HOST_PTR(s));
        }
    }
}

static void o2_private_update_mapping(O2MachineState *s)
{
    memory_region_transaction_begin();
    memory_region_set_enabled(&s->private_filter, s->private_armed);
    memory_region_set_enabled(MEMORY_REGION(&s->private_router),
                              s->private_active);
    memory_region_transaction_commit();
}

static void o2_private_router_class_init(ObjectClass *klass, const void *data)
{
    IOMMUMemoryRegionClass *imrc = IOMMU_MEMORY_REGION_CLASS(klass);

    imrc->attrs_to_index = o2_private_attrs_to_index;
    imrc->num_indexes = o2_private_num_indexes;
    imrc->translate = o2_private_translate;
}

static bool o2_private_pc_in_rom(const O2MachineState *s)
{
    uint64_t pc = s->private_cpu->env.active_tc.PC;

    return pc >= O2_RESET_ROM_VADDR &&
           pc < O2_RESET_ROM_VADDR + 4 * MiB;
}

static bool o2_private_selected(O2MachineState *s, MemTxAttrs attrs)
{
    MemTxResult result;

    if (current_cpu != CPU(s->private_cpu) || attrs.mips_cca != 3) {
        return false;
    }
    if (s->private_active) {
        return true;
    }
    if (!s->private_armed) {
        return false;
    }
    if (!o2_private_pc_in_rom(s)) {
        s->private_armed = false;
        o2_private_update_mapping(s);
        trace_o2_private_phase("missed", s->private_cpu->env.active_tc.PC,
                               s->private_cpu->env.active_tc.gpr[29],
                               attrs.unspecified);
        qemu_log_mask(LOG_UNIMP,
                      "o2 private window: missed reset-ROM trigger at "
                      "PC 0x%016" PRIx64 "\n",
                      s->private_cpu->env.active_tc.PC);
        return false;
    }
    if ((s->private_cpu->env.CP0_Config0 & 7) != 3) {
        return false;
    }
    if (address_space_read(&address_space_memory, 0,
                           MEMTXATTRS_UNSPECIFIED, s->private_backing,
                           O2_PRIVATE_SIZE) != MEMTX_OK) {
        s->private_armed = false;
        o2_private_update_mapping(s);
        trace_o2_private_phase("unavailable",
                               s->private_cpu->env.active_tc.PC,
                               s->private_cpu->env.active_tc.gpr[29],
                               attrs.unspecified);
        qemu_log_mask(LOG_UNIMP,
                      "o2 private window: decoded low RAM unavailable\n");
        return false;
    }
    result = address_space_write(&s->private_as, 0, MEMTXATTRS_UNSPECIFIED,
                                 s->private_backing, O2_PRIVATE_SIZE);

    assert(result == MEMTX_OK);
    s->private_active = true;
    s->private_armed = false;
    o2_private_update_mapping(s);
    trace_o2_private_phase("enter", s->private_cpu->env.active_tc.PC,
                           s->private_cpu->env.active_tc.gpr[29],
                           attrs.unspecified);
    return true;
}

static bool o2_private_pc_in_window(O2MachineState *s)
{
    TranslateForDebugResult r;
    uint64_t pc = s->private_cpu->env.active_tc.PC;
    bool cached;

    /* MIPS debug translation returns a PA, but discards the cache algorithm. */
    if (pc >= UINT64_C(0xffffffff80000000) &&
        pc < UINT64_C(0xffffffffa0000000)) {
        cached = (s->private_cpu->env.CP0_Config0 & 7) == 3;
    } else if (pc >= UINT64_C(0x8000000000000000) &&
               pc < UINT64_C(0xc000000000000000)) {
        cached = ((pc >> 59) & 7) == 3;
    } else {
        return false;
    }
    return cached && cpu_translate_for_debug(CPU(s->private_cpu), pc, &r) &&
           r.physaddr < O2_PRIVATE_SIZE;
}

static bool o2_private_sp_in_uncached_ram(O2MachineState *s)
{
    uint64_t sp = s->private_cpu->env.active_tc.gpr[29];

    return sp >= UINT64_C(0xffffffffa0000000) &&
           sp < UINT64_C(0xffffffffb0000000);
}

static void o2_private_poll_cpu(CPUState *cs, run_on_cpu_data data)
{
    O2MachineState *s = data.host_ptr;
    uint64_t pc, sp;

    BQL_LOCK_GUARD();
    s->private_sample_queued = false;
    pc = s->private_cpu->env.active_tc.PC;
    sp = s->private_cpu->env.active_tc.gpr[29];
    if (s->private_armed && !o2_private_pc_in_rom(s)) {
        s->private_armed = false;
        o2_private_update_mapping(s);
        trace_o2_private_phase("missed", pc, sp, false);
        qemu_log_mask(LOG_UNIMP,
                      "o2 private window: missed reset-ROM trigger at "
                      "PC 0x%016" PRIx64 "\n", pc);
    }
    if (!s->private_active) {
        return;
    }
    if (o2_private_pc_in_window(s)) {
        if (!s->private_low_exec_reported) {
            s->private_low_exec_reported = true;
            trace_o2_private_phase("low-exec", pc, sp, false);
            qemu_log_mask(LOG_UNIMP,
                          "o2 private window: unsupported execution at "
                          "PC 0x%016" PRIx64 "\n", pc);
        }
        return;
    }
    if (!o2_private_sp_in_uncached_ram(s)) {
        return;
    }
    /* The R5000-class stack reuses the low page, so the bytes never match. */
    if (!s->private_release_at_stack &&
        (address_space_read(&address_space_memory, 0,
                            MEMTXATTRS_UNSPECIFIED, s->private_backing,
                            O2_PRIVATE_SIZE) != MEMTX_OK ||
         memcmp(memory_region_get_ram_ptr(&s->private_ram),
                s->private_backing, O2_PRIVATE_SIZE))) {
        if (!s->private_incomplete_reported) {
            s->private_incomplete_reported = true;
            trace_o2_private_phase("incomplete", pc, sp, false);
            qemu_log_mask(LOG_UNIMP,
                          "o2 private window: KSEG1 stack switch before "
                          "private bytes reached decoded RAM\n");
        }
        return;
    }
    s->private_active = false;
    o2_private_update_mapping(s);
    trace_o2_private_phase("release", pc, sp, false);
}

static void o2_private_poll(void *opaque)
{
    O2MachineState *s = opaque;

    if (!s->private_armed && !s->private_active) {
        return;
    }
    if (!s->private_sample_queued) {
        s->private_sample_queued = true;
        async_run_on_cpu(CPU(s->private_cpu), o2_private_poll_cpu,
                         RUN_ON_CPU_HOST_PTR(s));
    }
    timer_mod(s->private_timer,
              qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + O2_PRIVATE_POLL_NS);
}

static int o2_private_post_load(void *opaque, int version_id)
{
    O2MachineState *s = opaque;

    if (s->private_armed && s->private_active) {
        return -EINVAL;
    }
    o2_private_update_mapping(s);
    if (s->private_armed || s->private_active) {
        timer_mod(s->private_timer,
                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + O2_PRIVATE_POLL_NS);
    } else {
        timer_del(s->private_timer);
    }
    return 0;
}

static const VMStateDescription vmstate_o2_private = {
    .name = "o2/prom-private-window",
    .version_id = 1,
    .minimum_version_id = 1,
    .post_load = o2_private_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_BOOL(private_armed, O2MachineState),
        VMSTATE_BOOL(private_active, O2MachineState),
        VMSTATE_BOOL(private_incomplete_reported, O2MachineState),
        VMSTATE_BOOL(private_low_exec_reported, O2MachineState),
        VMSTATE_END_OF_LIST()
    },
};

static void o2_private_reset(void *opaque)
{
    O2MachineState *s = opaque;
    MemTxResult result;

    s->private_armed = true;
    s->private_active = false;
    s->private_incomplete_reported = false;
    s->private_low_exec_reported = false;
    result = address_space_set(&s->private_as, 0, 0, O2_PRIVATE_SIZE,
                               MEMTXATTRS_UNSPECIFIED);

    assert(result == MEMTX_OK);
    o2_private_update_mapping(s);
    timer_mod(s->private_timer,
              qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + O2_PRIVATE_POLL_NS);
}

/*
 * A PROM restart resets no CPU and pulses ISA reset first. Only that CPU
 * store counts: machine reset and migration load drive the line too.
 */
static void o2_private_isa_reset(void *opaque, int n, int level)
{
    O2MachineState *s = opaque;

    if (level && current_cpu == CPU(s->private_cpu) &&
        !s->private_armed && !s->private_active && o2_private_pc_in_rom(s)) {
        trace_o2_private_phase("rearm", s->private_cpu->env.active_tc.PC,
                               s->private_cpu->env.active_tc.gpr[29], false);
        o2_private_reset(s);
    }
}

static MemTxResult o2_private_read(void *opaque, hwaddr addr, uint64_t *val,
                                    unsigned size, MemTxAttrs attrs)
{
    O2MachineState *s = opaque;
    uint8_t bytes[8] = { 0 };
    MemTxResult result;
    AddressSpace *as = o2_private_selected(s, attrs) ?
                       &s->private_as : &address_space_memory;

    result = address_space_read(as, addr, attrs, bytes, size);
    *val = ldn_be_p(bytes, size);
    return result;
}

static MemTxResult o2_private_write(void *opaque, hwaddr addr, uint64_t val,
                                     unsigned size, MemTxAttrs attrs)
{
    O2MachineState *s = opaque;
    uint8_t bytes[8];
    AddressSpace *as = o2_private_selected(s, attrs) ?
                       &s->private_as : &address_space_memory;

    stn_be_p(bytes, size, val);
    return address_space_write(as, addr, attrs, bytes, size);
}

static const MemoryRegionOps o2_private_ops = {
    .read_with_attrs = o2_private_read,
    .write_with_attrs = o2_private_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 8,
    .valid.unaligned = true,
    .impl.min_access_size = 1,
    .impl.max_access_size = 8,
    .impl.unaligned = true,
};

static MemTxResult o2_vice_read(void *opaque, hwaddr addr, uint64_t *val,
                                unsigned size, MemTxAttrs attrs)
{
    qemu_log_mask(LOG_UNIMP, "o2: read of the unfitted VICE window at "
                  "0x%" HWADDR_PRIx "\n", addr);
    return MEMTX_DECODE_ERROR;
}

static MemTxResult o2_vice_write(void *opaque, hwaddr addr, uint64_t val,
                                 unsigned size, MemTxAttrs attrs)
{
    qemu_log_mask(LOG_UNIMP, "o2: write to the unfitted VICE window at "
                  "0x%" HWADDR_PRIx " discarded\n", addr);
    return MEMTX_OK;
}

/* Writes are accepted, as CRIME does for any CPU write; reads still fail. */
static const MemoryRegionOps o2_vice_ops = {
    .read_with_attrs = o2_vice_read,
    .write_with_attrs = o2_vice_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 8,
    .valid.unaligned = true,
    .impl.min_access_size = 1,
    .impl.max_access_size = 8,
    .impl.unaligned = true,
};

static void o2_add_vice(O2MachineState *s, DeviceState *crime)
{
    static const uint64_t windows[] = {
        CRIME_PHYS_FULL_MEM_BASE, CRIME_PHYS_NOECC_MEM_BASE,
        CRIME_PHYS_LOW_ALIAS_BASE,
    };
    static const uint64_t sizes[] = { 1 * GiB, 1 * GiB,
                                      CRIME_PHYS_LOW_ALIAS_BYTES };
    static const char *const names[] = {
        "o2.vice-ram", "o2.vice-ram-no-ecc", "o2.vice-ram-low",
    };
    DeviceState *vice = qdev_new("sgi-vice");

    object_property_add_child(OBJECT(s), "vice-chip", OBJECT(vice));
    /*
     * The specification reserves low memory, but IRIX writes the CPU's low
     * page numbers into VICE's translation entries.
     */
    memory_region_init(&s->vice_dma, OBJECT(s), "o2.vice-dma", 4 * GiB);
    for (unsigned i = 0; i < ARRAY_SIZE(windows); i++) {
        memory_region_init_alias(&s->vice_dma_ram[i], OBJECT(s), names[i],
                                 get_system_memory(), windows[i], sizes[i]);
        memory_region_add_subregion(&s->vice_dma, windows[i],
                                    &s->vice_dma_ram[i]);
    }
    qdev_prop_set_uint8(vice, "part-id", O2_VICE_PART_ID);
    qdev_prop_set_uint32(vice, "device-clock-hz", O2_VICE_CLOCK_HZ);
    qdev_prop_set_uint32(vice, "msp-clock-hz", O2_VICE_CLOCK_HZ);
    qdev_prop_set_bit(vice, "stable-reference", true);
    object_property_set_link(OBJECT(vice), "dma-memory", OBJECT(&s->vice_dma),
                             &error_abort);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(vice), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(vice), 0, O2_VICE_BASE);
    sysbus_connect_irq(SYS_BUS_DEVICE(vice), 0,
                       qdev_get_gpio_in_named(crime, "vice", 0));
}

static void o2_get_cpu_clock_hz(Object *obj, Visitor *v, const char *name,
                                void *opaque, Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;
    uint64_t hz = s->cpuclk ? clock_get_hz(s->cpuclk) : 0;

    visit_type_uint64(v, name, &hz, errp);
}

typedef struct O2PCIPopulation {
    O2MachineState *machine;
    bool unexpected;
    bool lsi_card;
} O2PCIPopulation;

/* The one option card of the product's PCI slot: device 3, not a bridge. */
static bool o2_is_option_card(O2MachineState *s, PCIDevice *dev)
{
    return s->product && PCI_SLOT(dev->devfn) == O2_OPTION_SLOT &&
           pci_get_word(dev->config + PCI_CLASS_DEVICE) >> 8 !=
           PCI_BASE_CLASS_BRIDGE;
}

static void o2_note_pci_device(PCIBus *bus, PCIDevice *dev, void *opaque)
{
    O2PCIPopulation *population = opaque;
    O2MachineState *s = population->machine;

    if (dev == s->aic[0] || dev == s->aic[1] ||
        (s->mace_bank_dma_fixture && dev == s->mace_dma_card)) {
        return;
    }
    population->unexpected |= !o2_is_option_card(s, dev);
    /* The stock LSI model asserts in pre_save while it has work queued. */
    population->lsi_card |= o2_is_option_card(s, dev) &&
                            object_dynamic_cast(OBJECT(dev), "lsi53c895a");
}

static int o2_note_aic_child(DeviceState *dev, void *opaque)
{
    if (object_dynamic_cast(OBJECT(dev), TYPE_SCSI_DEVICE)) {
        (*(unsigned *)opaque)++;
    }
    return 0;
}

typedef struct O2StorageTargets {
    unsigned count;
    GSList *devices;
    /* The diagnostic fixture takes targets 0 to 6 on either bus. */
    bool diagnostic;
    /* The controller being walked. */
    unsigned bus;
    /* The first controller with a device the O2 does not take, or -1. */
    int refused_bus;
} O2StorageTargets;

/*
 * Target 0 is the controllers' own ID. The catalogue (model_emit.py) lists
 * the same ranges.
 */
#define O2_SCSI_FIRST_TARGET 1
static const int o2_scsi_last_target[2] = { 6, 15 };

static int o2_note_storage_target(DeviceState *dev, void *opaque)
{
    O2StorageTargets *targets = opaque;
    SCSIDevice *scsi;
    int first = targets->diagnostic ? 0 : O2_SCSI_FIRST_TARGET;
    int last = targets->diagnostic ? 6 : o2_scsi_last_target[targets->bus];

    if (!object_dynamic_cast(OBJECT(dev), TYPE_SCSI_DEVICE)) {
        return 0;
    }
    scsi = SCSI_DEVICE(dev);
    targets->count++;
    targets->devices = g_slist_prepend(targets->devices, dev);
    if (targets->refused_bus < 0 &&
        (scsi->channel != 0 || (targets->diagnostic && scsi->lun != 0) ||
         scsi->id < first || scsi->id > last ||
         (!object_dynamic_cast(OBJECT(dev), "scsi-cd") &&
          !object_dynamic_cast(OBJECT(dev), "scsi-hd")))) {
        targets->refused_bus = targets->bus;
    }
    return 0;
}

static void o2_block_storage_unplug(O2MachineState *s,
                                    O2StorageTargets *targets,
                                    const char *reason)
{
    if (!targets->devices) {
        return;
    }
    error_setg(&s->storage_unplug_blocker, "%s", reason);
    for (GSList *l = targets->devices; l; l = l->next) {
        object_ref(OBJECT(l->data));
        qdev_add_unplug_blocker(l->data, s->storage_unplug_blocker);
    }
    s->storage_targets = targets->devices;
    targets->devices = NULL;
}

static void o2_machine_init_done(Notifier *notifier, void *data)
{
    O2MachineState *s = container_of(notifier, O2MachineState, machine_done);
    O2PCIPopulation population = { .machine = s };
    unsigned targets = 0;
    O2StorageTargets storage_targets = { .refused_bus = -1 };

    pci_for_each_device_under_bus(s->pci_bus, o2_note_pci_device,
                                  &population);
    if (population.unexpected) {
        error_report(s->product ?
                     "o2 takes one PCI option card at device 3, not a "
                     "bridge" : "o2 does not support attached PCI devices");
        exit(1);
    }
    if (population.lsi_card) {
        Error *err = NULL;

        error_setg(&s->option_blocker,
                   "O2 option-slot LSI SCSI card does not support migration");
        if (migrate_add_blocker(&s->option_blocker, &err) < 0) {
            error_report_err(err);
            exit(1);
        }
    }
    if (s->aic_pci_diagnostic || s->mace_bank_dma_fixture) {
        for (unsigned i = 0; i < 2; i++) {
            qdev_walk_children(DEVICE(s->aic[i]), NULL, NULL,
                               o2_note_aic_child, NULL, &targets);
        }
        if (targets) {
            error_report(s->mace_bank_dma_fixture ?
                         "o2 MACE bank DMA fixture rejects SCSI targets" :
                         "o2 AIC PCI diagnostic rejects SCSI targets");
            exit(1);
        }
    } else if (s->diagnostic_lower_pci_byte_identity) {
        storage_targets.diagnostic = true;
        for (unsigned i = 0; i < 2; i++) {
            storage_targets.bus = i;
            qdev_walk_children(DEVICE(s->aic[i]), NULL, NULL,
                               o2_note_storage_target, NULL,
                               &storage_targets);
        }
        if (storage_targets.count > 1 || storage_targets.refused_bus >= 0) {
            error_report("o2 storage diagnostic accepts one SCSI "
                         "CD or disk at LUN 0, target 0-6");
            exit(1);
        }
        o2_block_storage_unplug(s, &storage_targets,
                                "o2 storage diagnostic target cannot be "
                                "unplugged");
        s->storage_exit.notify = o2_storage_exit;
        qemu_add_exit_notifier(&s->storage_exit);
        s->storage_exit_registered = true;
    } else {
        for (unsigned i = 0; i < 2; i++) {
            storage_targets.bus = i;
            qdev_walk_children(DEVICE(s->aic[i]), NULL, NULL,
                               o2_note_storage_target, NULL,
                               &storage_targets);
        }
        if (storage_targets.refused_bus >= 0) {
            unsigned bus = storage_targets.refused_bus;

            error_report("o2 aic%u.0 accepts SCSI CDs and disks at "
                         "targets %d to %d", bus,
                         O2_SCSI_FIRST_TARGET, o2_scsi_last_target[bus]);
            exit(1);
        }
        if (s->product) {
            o2_block_storage_unplug(s, &storage_targets,
                                    "o2 does not support SCSI target unplug");
        }
    }
    g_slist_free(storage_targets.devices);
}

static char *o2_get_rom_image(Object *obj, Error **errp)
{
    return g_strdup(((O2MachineState *)obj)->rom_image);
}

static bool o2_rom_settings_locked(O2MachineState *s, Error **errp)
{
    if (s->banked_ram && phase_check(PHASE_MACHINE_INITIALIZED)) {
        error_setg(errp, "o2 eight-bank ROM settings cannot change "
                         "once the machine is built");
        return true;
    }
    return false;
}

static void o2_set_rom_image(Object *obj, const char *value, Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    if (o2_rom_settings_locked(s, errp)) {
        return;
    }
    g_free(s->rom_image);
    s->rom_image = g_strdup(value);
}

static bool o2_get_rom_at29c040a(Object *obj, Error **errp)
{
    return ((O2MachineState *)obj)->rom_at29c040a;
}

static void o2_set_rom_at29c040a(Object *obj, bool value, Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    s->test_properties_set = true;
    if (phase_check(PHASE_MACHINE_INITIALIZED)) {
        error_setg(errp, "rom-at29c040a cannot change after O2 initialization");
        return;
    }
    s->rom_at29c040a = value;
}

static bool o2_at29_settings_locked(Error **errp)
{
    if (phase_check(PHASE_MACHINE_INITIALIZED)) {
        error_setg(errp, "O2 AT29C040A settings cannot change after "
                         "initialization");
        return true;
    }
    return false;
}

static char *o2_get_rom_at29_protection(Object *obj, Error **errp)
{
    return g_strdup(((O2MachineState *)obj)->rom_at29_protection);
}

static void o2_set_rom_at29_protection(Object *obj, const char *value,
                                       Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    if (o2_at29_settings_locked(errp)) {
        return;
    }
    g_free(s->rom_at29_protection);
    s->rom_at29_protection = g_strdup(value);
}

static char *o2_get_rom_at29_lower_lock(Object *obj, Error **errp)
{
    return g_strdup(((O2MachineState *)obj)->rom_at29_lower_lock);
}

static void o2_set_rom_at29_lower_lock(Object *obj, const char *value,
                                       Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    if (o2_at29_settings_locked(errp)) {
        return;
    }
    g_free(s->rom_at29_lower_lock);
    s->rom_at29_lower_lock = g_strdup(value);
}

static char *o2_get_rom_at29_upper_lock(Object *obj, Error **errp)
{
    return g_strdup(((O2MachineState *)obj)->rom_at29_upper_lock);
}

static void o2_set_rom_at29_upper_lock(Object *obj, const char *value,
                                       Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    if (o2_at29_settings_locked(errp)) {
        return;
    }
    g_free(s->rom_at29_upper_lock);
    s->rom_at29_upper_lock = g_strdup(value);
}

static uint32_t *o2_rom_uint32_field(O2MachineState *s, const char *name)
{
    if (!strcmp(name, "rom-size")) {
        return &s->rom_size;
    }
    g_assert(!strcmp(name, "rom-offset"));
    return &s->rom_offset;
}

static void o2_get_rom_uint32(Object *obj, Visitor *v, const char *name,
                              void *opaque, Error **errp)
{
    uint32_t value = *o2_rom_uint32_field((O2MachineState *)obj, name);

    visit_type_uint32(v, name, &value, errp);
}

static void o2_set_rom_uint32(Object *obj, Visitor *v, const char *name,
                              void *opaque, Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;
    uint32_t value;

    if (o2_rom_settings_locked(s, errp) ||
        !visit_type_uint32(v, name, &value, errp)) {
        return;
    }
    *o2_rom_uint32_field(s, name) = value;
}

static void o2_get_rom_pad_byte(Object *obj, Visitor *v, const char *name,
                                void *opaque, Error **errp)
{
    uint16_t value = ((O2MachineState *)obj)->rom_pad_byte;

    visit_type_uint16(v, name, &value, errp);
}

static void o2_set_rom_pad_byte(Object *obj, Visitor *v, const char *name,
                                void *opaque, Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;
    uint16_t value;

    if (o2_rom_settings_locked(s, errp) ||
        !visit_type_uint16(v, name, &value, errp)) {
        return;
    }
    s->rom_pad_byte = value;
}

static bool o2_get_phy_ics1890(Object *obj, Error **errp)
{
    return ((O2MachineState *)obj)->phy_ics1890;
}

static void o2_set_phy_ics1890(Object *obj, bool value, Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    s->test_properties_set = true;
    if (phase_check(PHASE_MACHINE_INITIALIZED)) {
        error_setg(errp, "phy-ics1890 cannot change after O2 initialization");
        return;
    }
    s->phy_ics1890 = value;
}

static void o2_get_phy_address(Object *obj, Visitor *v, const char *name,
                               void *opaque, Error **errp)
{
    uint8_t value = ((O2MachineState *)obj)->phy_address;

    visit_type_uint8(v, name, &value, errp);
}

static void o2_set_phy_address(Object *obj, Visitor *v, const char *name,
                               void *opaque, Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;
    uint8_t value;

    s->test_properties_set = true;
    if (phase_check(PHASE_MACHINE_INITIALIZED)) {
        error_setg(errp, "phy-address cannot change after O2 initialization");
        return;
    }
    if (!visit_type_uint8(v, name, &value, errp)) {
        return;
    }
    if (value > 31) {
        error_setg(errp, "phy-address must be 0 to 31");
        return;
    }
    s->phy_address = value;
}

static void o2_instance_init(Object *obj)
{
    O2MachineState *s = (O2MachineState *)obj;

    s->rom_offset = UINT32_MAX;
    s->rom_pad_byte = UINT16_MAX;
    s->phy_address = UINT8_MAX;
    s->storage_event_fd = -1;
    s->vice = true;
}

static void o2_add_test_properties(Object *obj);

static void o2_product_instance_init(Object *obj)
{
    O2MachineState *s = (O2MachineState *)obj;

    o2_instance_init(obj);
    s->product = true;
    o2_add_test_properties(obj);
}

/* The PROM sizes 32 MiB or 128 MiB banks; CRIME takes the count from this. */
static bool o2_banked_ram_valid(uint64_t size)
{
    uint64_t banks = size / (128 * MiB) + size % (128 * MiB) / (32 * MiB);

    return size && !(size % (32 * MiB)) && banks <= 8;
}

static void o2_apply_product_defaults(O2MachineState *s)
{
    s->banked_ram = true;
    s->reset_low_ram_approx = true;
    s->functional_memory_transfer = true;
    s->legacy_crime_software = true;
    s->prom_private_window = true;
    s->prom_sb64_reset = true;
    s->prom_id_word = true;
    s->gbe11_registers = true;
    s->gbe_external_ttl_hz = 20000000;
    s->rom_at29c040a = true;
    s->identity_diagnostic = true;
    s->mace_misc_word_pio = true;
    s->mace_eth_low_dma_compat = true;
    s->phy_ics1890 = true;
    s->phy_address = 8;
}

/*
 * IRIX takes the host id from the last four bytes of the station address,
 * which the PROM reads from the first six bytes of the identity chip's
 * memory in reverse order. The id is those bytes of the image the machine
 * built or was given, not of any adapter address.
 */
static bool o2_hostids(Object *obj, GArray *ids, Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;
    uint32_t id;

    if (!s->identity_ready) {
        error_setg(errp, "hostids is unknown: the register-test profile's "
                   "identity chip is not built from the identity inputs");
        return false;
    }
    id = ldl_le_p(s->identity_image);
    g_array_append_val(ids, id);
    return true;
}

/*
 * Fill s->identity_image: the file given as identity-eprom-file, or a
 * synthetic chip holding the station address reversed in bytes 0 to 5 and
 * 0xff, the DS2502's unprogrammed state, everywhere else. The filler is an
 * approximation: only the address and its byte order are measured, and the
 * contents of a fitted O2's chip are not known. Returns the address the
 * adapter takes ("xx:xx:xx:xx:xx:xx"),
 * or an empty string when a replayed image's first six bytes are not a
 * unicast address, and NULL with @errp set on failure.
 */
static char *o2_build_identity(O2MachineState *s, Error **errp)
{
    g_autofree char *text = NULL;
    uint8_t mac[6];

    if (s->identity_eprom_file) {
        g_autofree char *contents = NULL;
        g_autoptr(GError) io_error = NULL;
        GStatBuf info;
        gsize length;

        if (g_stat(s->identity_eprom_file, &info) < 0) {
            error_setg_errno(errp, errno,
                             "o2 cannot stat identity-eprom-file '%s'",
                             s->identity_eprom_file);
            return NULL;
        }
        if (!S_ISREG(info.st_mode) || info.st_size != O2_IDENTITY_SIZE) {
            error_setg(errp, "o2 identity-eprom-file needs exactly 128 bytes "
                             "in a regular file");
            return NULL;
        }
        if (!g_file_get_contents(s->identity_eprom_file, &contents, &length,
                                 &io_error) || length != O2_IDENTITY_SIZE) {
            error_setg(errp, "o2 cannot read identity-eprom-file: %s",
                       io_error ? io_error->message : "short read");
            return NULL;
        }
        memcpy(s->identity_image, contents, O2_IDENTITY_SIZE);
        for (unsigned i = 0; i < 6; i++) {
            mac[i] = s->identity_image[5 - i];
        }
        s->identity_ready = true;
        if (!memcmp(mac, "\0\0\0\0\0\0", 6) || (mac[0] & 1)) {
            return g_strdup("");
        }
        return g_strdup_printf("%02x:%02x:%02x:%02x:%02x:%02x", mac[0],
                               mac[1], mac[2], mac[3], mac[4], mac[5]);
    }
    text = sgi_board_mac(s->mac, &s->identity.id, 0, errp);
    if (!text || net_parse_macaddr(mac, text) < 0) {
        return NULL;
    }
    memset(s->identity_image, 0xff, O2_IDENTITY_SIZE);
    for (unsigned i = 0; i < 6; i++) {
        s->identity_image[i] = mac[5 - i];
    }
    s->identity_ready = true;
    return g_steal_pointer(&text);
}

/* Hand the built chip to MACE, which wires it to the identity line. */
static void o2_set_identity_inputs(DeviceState *mace, O2MachineState *s,
                                   const char *station)
{
    g_autoptr(GString) image = g_string_sized_new(2 * O2_IDENTITY_SIZE);
    g_autofree char *serial = NULL;

    for (unsigned i = 0; i < O2_IDENTITY_SIZE; i++) {
        g_string_append_printf(image, "%02x", s->identity_image[i]);
    }
    /*
     * A chip's ROM serial belongs to its die, not to the system, so it
     * carries the marker and no machine id: 45 4d 55, the kind, 00 00.
     */
    serial = g_strdup_printf("%012" PRIx64,
                             sgi_board_clock_serial(SGI_BOARD_KIND, 0));
    qdev_prop_set_string(mace, "identity-test-serial", serial);
    qdev_prop_set_string(mace, "identity-status", O2_IDENTITY_STATUS);
    qdev_prop_set_string(mace, "identity-eprom-hex", image->str);
    if (station[0]) {
        qdev_prop_set_string(mace, "board-mac", station);
    }
}

/*
 * The NVRAM, clock record and boot flash the machine keeps in files are the
 * catalogue's node0-flash, node0-flash-state, nvram0 and nvram0-clock items.
 * Each must be a block node or drive of the size the catalogue lists.
 */
static bool o2_check_storage(O2MachineState *s, Error **errp)
{
    s->build = sgi_selection_build(&s->selection, MACHINE(s), errp);
    if (!s->build ||
        !sgi_selection_check_cpu(s->build, MACHINE(s), errp)) {
        return false;
    }
    return sgi_storage_check(s->storage, MACHINE_GET_CLASS(s)->name,
                             s->build, errp);
}

static void o2_instance_finalize(Object *obj)
{
    O2MachineState *s = (O2MachineState *)obj;

    sgi_machine_build_free(s->build);
    sgi_selection_cleanup(&s->selection);
    if (s->private_timer) {
        timer_free(s->private_timer);
    }
    if (s->private_router_ready) {
        memory_listener_unregister(&s->private_memory_listener);
        memory_region_del_subregion(&s->cpu_cached,
                                    MEMORY_REGION(&s->private_router));
        address_space_destroy(&s->private_as);
    }
    if (s->machine_done_registered) {
        qemu_remove_machine_init_done_notifier(&s->machine_done);
    }
    if (s->storage_exit_registered) {
        qemu_remove_exit_notifier(&s->storage_exit);
    }
    if (s->storage_event_fd >= 0) {
        close(s->storage_event_fd);
    }
    for (GSList *l = s->storage_targets; l; l = l->next) {
        qdev_del_unplug_blocker(l->data, s->storage_unplug_blocker);
        object_unref(OBJECT(l->data));
    }
    g_slist_free(s->storage_targets);
    error_free(s->storage_unplug_blocker);
    if (s->vmstate_registered) {
        vmstate_unregister(NULL, &vmstate_o2_private, s);
    }
    migrate_del_blocker(&s->migration_blocker);
    migrate_del_blocker(&s->option_blocker);
    g_free(s->rom_image);
    g_free(s->rom_at29_protection);
    g_free(s->rom_at29_lower_lock);
    g_free(s->rom_at29_upper_lock);
    g_free(s->storage_event_file);
    g_free(s->mac);
    if (s->storage) {
        g_hash_table_destroy(s->storage);
    }
    g_free(s->identity_eprom_file);
    g_free(s->password_clear_input);
}

static void o2_test_device_reset(void *opaque, int n, int level)
{
    if (level) {
        device_cold_reset(DEVICE(opaque));
    }
}

/* Apply the module's PRId, FPU id and reset word; refuse a -cpu moving them. */
static void o2_apply_processor(O2MachineState *s, DeviceState *cpu_dev,
                               const SGIModelProcessor *processor)
{
    const char *product = MACHINE_GET_CLASS(s)->name;
    bool r12000 = object_property_find(OBJECT(cpu_dev), "r12000-prid");
    /* No source gives these modules' straps: see ip32-cpu-modules.rst. */
    static const struct {
        const char *kind;
        const char *property;
        uint32_t value;
    } straps[] = {
        { "R5000", "x-r5000-ec", 0 },
        { "R5000", "x-r5000-ep", 0 },
        { "RM5271", "x-r5000-ec", 1 },
        { "RM5271", "x-r5000-ep", 0 },
        { "RM7000A", "rm7000a-ep", 0 },
        { "RM7000A", "rm7000a-se", 0 },
        { "RM7000A", "rm7000a-te", 0 },
        { "RM7000A", "rm7000a-si", 1 },
    };
    const struct {
        const char *property;
        uint32_t value;
    } inputs[] = {
        { "r12000-prid", processor->prid },
        { "r12000-fpu-id", processor->fpu_prid },
        { "reset-mode", processor->mode_bits & 0x01ffffff },
    };

    /* The A-only CPU interface has no qualified O2+ module admission. */
    if (r12000 && mips_r12000a_enabled(MIPS_CPU(cpu_dev))) {
        error_report("%s requires r12000-variant=r12000", product);
        exit(1);
    }
    sgi_cpu_apply_processor(cpu_dev, processor, &error_fatal);
    if (!r12000) {
        for (unsigned i = 0; i < ARRAY_SIZE(straps); i++) {
            if (g_str_equal(straps[i].kind, processor->kind) &&
                object_property_get_uint(OBJECT(cpu_dev), straps[i].property,
                                         &error_fatal) == UINT32_MAX) {
                object_property_set_uint(OBJECT(cpu_dev), straps[i].property,
                                         straps[i].value, &error_fatal);
            }
        }
        return;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(inputs); i++) {
        if (object_property_get_uint(OBJECT(cpu_dev), inputs[i].property,
                                     &error_fatal) != inputs[i].value) {
            error_report("%s requires %s=0x%x", product,
                         inputs[i].property, inputs[i].value);
            exit(1);
        }
    }
    if (!object_property_get_bool(OBJECT(cpu_dev), "big-endian",
                                  &error_fatal)) {
        error_report("%s requires a big-endian CPU", product);
        exit(1);
    }
}

static bool o2_has_rom(O2MachineState *s)
{
    return s->rom_image || sgi_storage_node(s->storage, "node0-flash");
}

/*
 * The product's PROM comes from -bios, rom-image or a bound node0-flash. The
 * flash and board states it leaves open are the catalogue's defaults.
 */
static bool o2_apply_rom_defaults(O2MachineState *s, MachineState *machine,
                                  Error **errp)
{
    const char *product = MACHINE_GET_CLASS(s)->name;
    bool bound = sgi_storage_node(s->storage, "node0-flash");

    if (s->rom_image && machine->firmware) {
        error_setg(errp, "%s: -bios and rom-image both name the boot PROM",
                   product);
        return false;
    }
    if (!s->rom_image &&
        !sgi_storage_check_boot_prom(product, machine->firmware, bound, 1,
                                     false, errp)) {
        return false;
    }
    if (machine->firmware) {
        s->rom_image = qemu_find_file(QEMU_FILE_TYPE_BIOS, machine->firmware);
        if (!s->rom_image) {
            error_setg(errp, "%s: cannot find PROM image '%s'", product,
                       machine->firmware);
            return false;
        }
    }
    if (!s->rom_size) {
        s->rom_size = 512 * KiB;
    }
    if (s->rom_offset == UINT32_MAX) {
        s->rom_offset = 0;
    }
    if (s->rom_pad_byte == UINT16_MAX) {
        s->rom_pad_byte = UINT8_MAX;
    }
    if (!s->rom_at29_protection) {
        s->rom_at29_protection = g_strdup("disabled");
    }
    if (!s->rom_at29_lower_lock) {
        s->rom_at29_lower_lock = g_strdup("unlocked");
    }
    if (!s->rom_at29_upper_lock) {
        s->rom_at29_upper_lock = g_strdup("unlocked");
    }
    if (!s->password_clear_input) {
        s->password_clear_input = g_strdup("0");
    }
    return true;
}

/* The R10000's soft reset entry, taken on the processor's own thread. */
static void o2_cpu_soft_reset_work(CPUState *cs, run_on_cpu_data data)
{
    cs->exception_index = EXCP_SRESET;
    CPU_GET_CLASS(cs)->tcg_ops->do_interrupt(cs);
    cs->halted = 0;
}

static void o2_cpu_soft_reset(void *opaque, int n, int level)
{
    if (level) {
        async_run_on_cpu(CPU(opaque), o2_cpu_soft_reset_work,
                         RUN_ON_CPU_NULL);
    }
}

static void o2_init(MachineState *machine)
{
    O2MachineState *s = (O2MachineState *)machine;
    Clock *cpuclk;
    const SGIModelProcessor *processor;
    MIPSCPU *cpu;
    DeviceState *cpu_dev;
    DeviceState *crime;
    DeviceState *gbe;
    DeviceState *mace;
    DeviceState *rom;
    Error *err = NULL;
    GStatBuf image_stat;
    bool renderer_status;
    bool cpu_big_endian;

    if (s->product) {
        o2_apply_product_defaults(s);
    }
    renderer_status = s->empty_renderer_status || s->functional_memory_transfer;

    if (!s->product && !qtest_enabled() && !qtest_driver()) {
        error_report("register-test-profile requires QTest");
        exit(1);
    }
    if (s->product && s->test_properties_set) {
        error_report("o2 diagnostic properties require register-test-profile "
                     "and QTest");
        exit(1);
    }
    if (s->product) {
        static const char *const test_properties[] = {
            "rom-at29c040a",
            "bank-profile",
            "reset-low-ram-approx",
            "crime-profile",
            "functional-memory-transfer",
            "empty-renderer-status",
            "prom-private-window",
            "prom-sb64-reset",
            "gbe11-registers",
            "gbe-external-ttl-hz",
            "gbe-one-tile-diagnostic",
            "phy-ics1890",
            "phy-address",
            "aic-pci-diagnostic",
            "diagnostic-lower-pci-byte-identity",
            "storage-diagnostic-event-file",
            "x-test-storage-event-short-write",
            "x-test-storage-final-sync-fail",
            "mace-bank-dma-fixture",
            "identity-diagnostic",
            "mace-misc-word-pio",
            "mace-eth-low-dma-compat",
            "prom-id-word",
        };

        for (unsigned i = 0; i < ARRAY_SIZE(test_properties); i++) {
            object_property_del(OBJECT(machine), test_properties[i]);
        }
        if (!o2_banked_ram_valid(machine->ram_size)) {
            error_report("o2 " O2_BANKED_RAM_MESSAGE);
            exit(1);
        }
        if (!o2_apply_rom_defaults(s, machine, &err)) {
            error_report_err(err);
            exit(1);
        }
        if (s->rom_size != 512 * KiB || s->rom_offset != 0) {
            error_report("o2 requires a complete 512 KiB ROM at offset zero");
            exit(1);
        }
    }

    if (s->legacy_crime_software &&
        (!s->banked_ram || !o2_banked_ram_valid(machine->ram_size))) {
        error_report("o2 legacy-software requires the eight-bank "
                     "synthetic population and valid banked RAM");
        exit(1);
    }
    if (s->legacy_crime_software && s->mace_bank_dma_fixture) {
        error_report("o2 legacy-software does not admit an extra PCI "
                     "DMA fixture");
        exit(1);
    }
    if (s->legacy_crime_software && o2_has_rom(s) &&
        (!s->reset_low_ram_approx || !s->prom_private_window ||
         !s->prom_sb64_reset || !s->prom_id_word || !s->gbe11_registers ||
         !renderer_status || !s->rom_size || s->rom_offset == UINT32_MAX ||
         s->rom_pad_byte == UINT16_MAX)) {
        error_report("o2 legacy-software ROM requires the complete "
                     "explicit processor, renderer, display and ROM settings");
        exit(1);
    }
    if (s->mace_misc_word_pio && !s->identity_diagnostic) {
        error_report("o2 mace-misc-word-pio requires "
                     "identity-diagnostic=on");
        exit(1);
    }
    if (!s->product &&
        (s->mac || s->identity_eprom_file ||
         (s->identity.serial && s->identity.serial[0]) ||
         (s->identity.hostid && s->identity.hostid[0]))) {
        error_report("o2 mac, serial, hostid and identity-eprom-file need "
                     "the product machine: register-test-profile takes its "
                     "identity chip from sgi-mace-id properties");
        exit(1);
    }
    if (s->product) {
        sgi_board_identity_resolve(&s->identity, SGI_BOARD_FAMILY_ADDRESS,
                                   s->mac, &error_fatal);
    }
    if (s->diagnostic_lower_pci_byte_identity &&
        (!s->banked_ram || machine->ram_size != O2_RAM_BANKED_SIZE ||
         !s->reset_low_ram_approx || !renderer_status ||
         !s->prom_private_window || !s->prom_sb64_reset ||
         !s->gbe11_registers || !s->prom_id_word ||
         !o2_has_rom(s) || !s->rom_size ||
         s->rom_offset == UINT32_MAX ||
         s->rom_pad_byte == UINT16_MAX ||
         s->aic_pci_diagnostic || s->mace_bank_dma_fixture ||
         (!qtest_enabled() && !tcg_enabled()))) {
        error_report("o2 diagnostic-lower-pci-byte-identity requires "
                     "the complete 1 GiB eight-bank PROM diagnostic, TCG "
                     "or QTest, and no other PCI diagnostic");
        exit(1);
    }
    if (s->diagnostic_lower_pci_byte_identity) {
        if (!s->storage_event_file ||
            !g_path_is_absolute(s->storage_event_file)) {
            error_report("o2 storage diagnostic requires an absolute "
                         "storage-diagnostic-event-file path");
            exit(1);
        }
        if (g_str_has_prefix(s->storage_event_file, "/dev/fdset/")) {
            error_report("o2 storage diagnostic rejects "
                         "/dev/fdset/ paths");
            exit(1);
        }
        s->storage_event_fd = qemu_create(s->storage_event_file,
                                         O_WRONLY | O_EXCL | O_BINARY,
                                         0600, NULL);
        if (s->storage_event_fd < 0) {
            error_report("o2 cannot create storage diagnostic event "
                         "file '%s': %s", s->storage_event_file,
                         g_strerror(errno));
            exit(1);
        }
    } else if (s->storage_event_file) {
        error_report("o2 storage-diagnostic-event-file requires "
                     "diagnostic-lower-pci-byte-identity=on");
        exit(1);
    }

    if (s->mace_bank_dma_fixture &&
        (!qtest_enabled() || !s->banked_ram ||
         machine->ram_size != O2_RAM_BANKED_SIZE || s->rom_image ||
         s->aic_pci_diagnostic)) {
        error_report("o2 mace-bank-dma-fixture requires QTest, the "
                     "1 GiB eight-bank profile and no ROM or AIC diagnostic");
        exit(1);
    }

    if (s->mace_eth_low_dma_compat &&
        (!s->banked_ram || !o2_banked_ram_valid(machine->ram_size))) {
        error_report("o2 mace-eth-low-dma-compat requires the "
                     "eight-bank profile and valid banked RAM");
        exit(1);
    }

    if (s->aic_pci_diagnostic &&
        (!qtest_enabled() || machine->ram_size != O2_RAM_SIZE ||
         s->banked_ram || s->rom_image || s->rom_size ||
         s->rom_offset != UINT32_MAX ||
         s->rom_pad_byte != UINT16_MAX)) {
        error_report("o2 aic-pci-diagnostic requires QTest, 64 MiB "
                     "RAM and no ROM image");
        exit(1);
    }

    if (s->reset_low_ram_approx && !s->banked_ram) {
        error_report("o2 reset-low-ram-approx requires "
                     "bank-profile=8x128m-synthetic");
        exit(1);
    }
    if (s->empty_renderer_status && s->functional_memory_transfer) {
        error_report("o2 functional-memory-transfer conflicts with "
                     "empty-renderer-status");
        exit(1);
    }
    if (s->empty_renderer_status && !s->banked_ram) {
        error_report("o2 empty-renderer-status requires "
                     "bank-profile=8x128m-synthetic");
        exit(1);
    }
    if (s->empty_renderer_status && !s->reset_low_ram_approx) {
        error_report("o2 empty-renderer-status requires "
                     "reset-low-ram-approx=on");
        exit(1);
    }
    if (s->prom_private_window &&
        (!s->banked_ram || !s->reset_low_ram_approx ||
         !renderer_status)) {
        error_report("o2 prom-private-window requires the 1 GiB "
                     "eight-bank profile, reset-low-ram-approx=on and "
                     "either empty-renderer-status=on or "
                     "functional-memory-transfer=on");
        exit(1);
    }
    if (s->prom_id_word &&
        (!s->banked_ram || !o2_banked_ram_valid(machine->ram_size) ||
         !s->reset_low_ram_approx || !renderer_status ||
         !s->prom_private_window || !s->prom_sb64_reset ||
         !s->gbe11_registers || !o2_has_rom(s) || !s->rom_size ||
         s->rom_offset == UINT32_MAX ||
         s->rom_pad_byte == UINT16_MAX)) {
        error_report("o2 prom-id-word requires the 1 GiB "
                     "eight-bank PROM diagnostic with reset-low-ram-approx=on, "
                     "either empty-renderer-status=on or "
                     "functional-memory-transfer=on, prom-private-window=on, "
                     "prom-sb64-reset=on, gbe11-registers=on and complete "
                     "ROM settings");
        exit(1);
    }
    if (s->gbe_external_ttl_hz && !s->gbe11_registers) {
        error_report("o2 gbe-external-ttl-hz requires gbe11-registers=on");
        exit(1);
    }
    if (s->gbe11_registers &&
        (!s->banked_ram || !s->reset_low_ram_approx ||
         !renderer_status || !s->prom_private_window ||
         !s->prom_sb64_reset || !o2_has_rom(s) || !s->rom_size ||
         s->rom_offset == UINT32_MAX ||
         s->rom_pad_byte == UINT16_MAX)) {
        error_report("o2 gbe11-registers requires the 1 GiB "
                     "eight-bank PROM diagnostic with reset-low-ram-approx=on, "
                     "either empty-renderer-status=on or "
                     "functional-memory-transfer=on, prom-private-window=on, "
                     "prom-sb64-reset=on and complete ROM settings");
        exit(1);
    }
    if (s->gbe_one_tile_diagnostic) {
        error_report("o2 gbe-one-tile-diagnostic is superseded by "
                     "the programmed display selected by gbe11-registers");
        exit(1);
    }
    if (s->prom_sb64_reset &&
        (!s->banked_ram || !s->reset_low_ram_approx ||
         !renderer_status || !s->prom_private_window ||
         !o2_has_rom(s) || !s->rom_size ||
         s->rom_offset == UINT32_MAX ||
         s->rom_pad_byte == UINT16_MAX)) {
        error_report("o2 prom-sb64-reset requires the 1 GiB "
                     "eight-bank profile, reset-low-ram-approx=on, "
                     "either empty-renderer-status=on or "
                     "functional-memory-transfer=on, prom-private-window=on "
                     "and the ROM image/size/offset/pad settings");
        exit(1);
    }
    if (s->banked_ram) {
        if (!o2_banked_ram_valid(machine->ram_size)) {
            error_report("o2 eight-bank profile " O2_BANKED_RAM_MESSAGE);
            exit(1);
        }
    } else if (machine->ram_size != O2_RAM_SIZE &&
               machine->ram_size != O2_RAM_OPTIONAL_SIZE) {
        error_report("o2 requires 64 or 128 MiB of RAM");
        exit(1);
    }
    if (machine->ram_slots || machine->maxram_size != machine->ram_size) {
        error_report("o2 does not support memory slots or extra RAM");
        exit(1);
    }
    if (machine->smp.cpus != 1) {
        error_report("o2 requires one CPU");
        exit(1);
    }
    if (machine->usb) {
        error_report("o2 does not support USB devices");
        exit(1);
    }
    if (serial_hd(s->product ? 2 : 1)) {
        error_report("o2 supports only %s host serial backend%s",
                     s->product ? "two" : "one", s->product ? "s" : "");
        exit(1);
    }
    if (!s->product && machine->firmware) {
        error_report("o2 register-test-profile does not support -bios");
        exit(1);
    }
    if (machine->kernel_filename) {
        error_report("o2 does not support -kernel");
        exit(1);
    }
    if (machine->initrd_filename) {
        error_report("o2 does not support -initrd");
        exit(1);
    }
    if (machine->kernel_cmdline && machine->kernel_cmdline[0]) {
        error_report("o2 does not support -append");
        exit(1);
    }
    if (s->banked_ram && s->rom_image && !s->reset_low_ram_approx) {
        error_report("o2 eight-bank profile does not support ROM images");
        exit(1);
    }
    if (!o2_check_storage(s, &err)) {
        error_report_err(err);
        exit(1);
    }
    if ((sgi_storage_node(s->storage, "node0-flash") ||
         sgi_storage_node(s->storage, "node0-flash-state")) &&
        (!s->rom_at29c040a || !o2_has_rom(s))) {
        error_report("o2 flash backends require rom-at29c040a=on and "
                     "node0-flash or a rom-image");
        exit(1);
    }
    if (s->rom_at29c040a &&
        (!o2_has_rom(s) || s->rom_size != 512 * KiB || s->rom_offset != 0 ||
         !s->rom_at29_protection || !s->rom_at29_lower_lock ||
         !s->rom_at29_upper_lock)) {
        error_report("o2 rom-at29c040a requires a full 512 KiB ROM "
                     "image at offset zero and explicit protection and "
                     "boot-block lock states");
        exit(1);
    }
    if (!s->rom_at29c040a &&
        (s->rom_at29_protection || s->rom_at29_lower_lock ||
         s->rom_at29_upper_lock)) {
        error_report("o2 AT29C040A states require rom-at29c040a=on");
        exit(1);
    }
    if (!o2_has_rom(s) && (s->rom_size || s->rom_offset != UINT32_MAX ||
                           s->rom_pad_byte != UINT16_MAX)) {
        error_report("o2 ROM settings require rom-image");
        exit(1);
    }
    if (o2_has_rom(s) && (!s->rom_size || s->rom_offset == UINT32_MAX ||
                          s->rom_pad_byte == UINT16_MAX)) {
        error_report("o2 ROM requires rom-size, rom-offset and "
                     "rom-pad-byte");
        exit(1);
    }
    if (s->reset_low_ram_approx && s->rom_image &&
        g_stat(s->rom_image, &image_stat) == 0 &&
        !S_ISREG(image_stat.st_mode)) {
        error_report("o2 ROM image must be a regular file");
        exit(1);
    }
    if (s->prom_private_window) {
        if (vmstate_register_any(NULL, &vmstate_o2_private, s) < 0) {
            error_report("o2 cannot register PROM private window state");
            exit(1);
        }
        s->vmstate_registered = true;
    }
    if (s->aic_pci_diagnostic || s->diagnostic_lower_pci_byte_identity) {
        error_setg(&s->migration_blocker, "O2 %s does not support migration",
                   s->aic_pci_diagnostic ? "AIC PCI diagnostic" :
                                           "storage diagnostic");
        if (migrate_add_blocker(&s->migration_blocker, &err) < 0) {
            error_report_err(err);
            exit(1);
        }
    }

    processor = s->build->processor;
    if (!s->product && !g_str_equal(processor->kind, "R10000")) {
        error_report("o2 register-test-profile requires an R10000");
        exit(1);
    }
    /* Catalogued speed; external SysClk and reset straps are unknown. */
    cpuclk = clock_new(OBJECT(machine), "cpu-refclk");
    clock_set_hz(cpuclk, processor->clock_hz);
    s->cpuclk = cpuclk;
    memory_region_init(&s->cpu_uncached, OBJECT(machine),
                       "o2.cpu-uncached", UINT64_MAX);
    memory_region_init_alias(&s->cpu_physical, OBJECT(machine),
                             "o2.cpu-physical", get_system_memory(),
                             0, 1ULL << MIPS_UNCACHED_WINDOW_SHIFT);
    memory_region_add_subregion(&s->cpu_uncached, 0, &s->cpu_physical);
    memory_region_init_alias(&s->cpu_uncached_physical, OBJECT(machine),
                             "o2.cpu-uncached.physical", get_system_memory(),
                             0, 1ULL << MIPS_UNCACHED_WINDOW_SHIFT);
    memory_region_add_subregion(&s->cpu_uncached,
                                1ULL << MIPS_UNCACHED_WINDOW_SHIFT,
                                &s->cpu_uncached_physical);
    cpu_dev = qdev_new(machine->cpu_type);
    o2_apply_processor(s, cpu_dev, processor);
    qdev_connect_clock_in(cpu_dev, "clk-in", cpuclk);
    /* A host stall between IRIX's Count read and Compare write (r10000.rst). */
    object_property_set_bool(OBJECT(cpu_dev), "count-sample-window", true,
                             &error_fatal);
    /* IRIX times a loop of seven no-ops for its delays (ip32.rst, Time). */
    qdev_prop_set_uint32(cpu_dev, "self-loop-nops", 7);
    qdev_prop_set_uint32(cpu_dev, "self-loop-cycles",
                         MIPS_CPU(cpu_dev)->r10k_profile ? 3 : 9);
    cpu_big_endian = object_property_get_bool(OBJECT(cpu_dev), "big-endian",
                                              &error_fatal);
    if (s->prom_sb64_reset && g_str_equal(processor->kind, "R10000")) {
        if (MIPS_CPU(cpu_dev)->r10k_profile->reset_mode_set) {
            error_report("o2 prom-sb64-reset rejects CPU reset-mode");
            exit(1);
        }
        object_property_set_uint(OBJECT(cpu_dev), "reset-mode",
                                 processor->mode_bits, &error_fatal);
    }
    /* The PROM's cached stack on these three reuses the low page. */
    s->private_release_at_stack = g_str_equal(processor->kind, "R5000") ||
                                  g_str_equal(processor->kind, "RM5271") ||
                                  g_str_equal(processor->kind, "RM7000A");
    if (s->prom_private_window) {
        memory_region_init(&s->cpu_cached, OBJECT(machine),
                           "o2.cpu-cached", UINT64_MAX);
        memory_region_init_alias(&s->cpu_cached_physical, OBJECT(machine),
                                 "o2.cpu-cached.physical",
                                 get_system_memory(), 0, UINT64_MAX);
        memory_region_add_subregion(&s->cpu_cached, 0,
                                    &s->cpu_cached_physical);
        memory_region_init_io(&s->private_filter, OBJECT(machine),
                              &o2_private_ops, s,
                              "o2.prom-private-window", O2_PRIVATE_SIZE);
        memory_region_add_subregion_overlap(&s->cpu_cached, 0,
                                            &s->private_filter, 1);
        /* A machine is no DeviceState, so the migratable RAM has no owner. */
        memory_region_init_ram(&s->private_ram, NULL, "o2.private-ram",
                               O2_PRIVATE_SIZE, &error_fatal);
        address_space_init(&s->private_as, &s->private_ram, "o2.private-ram");
        memory_region_init_iommu(&s->private_router, sizeof(s->private_router),
                                 TYPE_O2_PRIVATE_ROUTER, OBJECT(machine),
                                 "o2.private-router", O2_PRIVATE_SIZE);
        memory_region_set_enabled(MEMORY_REGION(&s->private_router), false);
        /* Exact bounds leave the eight-byte tail to subpage dispatch. */
        memory_region_add_subregion_overlap(&s->cpu_cached, 0,
                                            MEMORY_REGION(&s->private_router),
                                            2);
        s->private_memory_listener = (MemoryListener) {
            .name = "o2.private-decoded",
            .region_add = o2_private_memory_changed,
            .region_del = o2_private_memory_changed,
            .commit = o2_private_memory_commit,
        };
        memory_listener_register(&s->private_memory_listener,
                                  &address_space_memory);
        s->private_router_ready = true;
        object_property_set_link(OBJECT(cpu_dev), "memory",
                                 OBJECT(&s->cpu_cached), &error_fatal);
        s->private_cpu = MIPS_CPU(cpu_dev);
        s->private_armed = true;
    }
    object_property_set_link(OBJECT(cpu_dev), "uncached-memory",
                             OBJECT(&s->cpu_uncached), &error_fatal);
    if (!qdev_realize_and_unref(cpu_dev, NULL, &err)) {
        error_report_err(err);
        exit(1);
    }
    cpu = MIPS_CPU(cpu_dev);
    cpu_mips_irq_init_cpu(cpu);
    cpu_mips_clock_init(cpu);
    if (s->prom_private_window) {
        s->private_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL,
                                        o2_private_poll, s);
        timer_mod(s->private_timer,
                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  O2_PRIVATE_POLL_NS);
    }

    crime = qdev_new(TYPE_SGI_CRIME);
    object_property_add_child(OBJECT(machine), "crime", OBJECT(crime));
    qdev_prop_set_uint8(crime, "interface-revision", 1);
    object_property_set_str(OBJECT(crime), "crime-profile",
                            s->legacy_crime_software ?
                            "legacy-software" : "1.5", &error_fatal);
    qdev_prop_set_bit(crime, "eight-128m-banks", s->banked_ram);
    qdev_prop_set_bit(crime, "reset-low-ram-approx",
                      s->reset_low_ram_approx);
    qdev_prop_set_bit(crime, "functional-memory-transfer",
                      s->functional_memory_transfer);
    qdev_prop_set_bit(crime, "empty-renderer-status",
                      s->empty_renderer_status);
    qdev_prop_set_bit(crime, "prom-id-word", s->prom_id_word);
    qdev_prop_set_bit(crime, "cpu-big-endian", cpu_big_endian);
    if (s->iris_renderer) {
        qdev_prop_set_string(crime, "x-engine", "iris");
    }
    object_property_set_link(OBJECT(crime), "ram", OBJECT(machine->ram),
                             &error_fatal);
    if (!sysbus_realize_and_unref(SYS_BUS_DEVICE(crime), &err)) {
        error_report_err(err);
        exit(1);
    }
    sysbus_mmio_map(SYS_BUS_DEVICE(crime), 0, O2_CRIME_BASE);
    for (unsigned ip = 0; ip < 5; ip++) {
        qdev_connect_gpio_out_named(crime, "cpu-ip", ip,
                                    cpu->env.irq[ip + 2]);
    }
    qdev_connect_gpio_out_named(crime, "cpu-soft-reset", 0,
                                qemu_allocate_irq(o2_cpu_soft_reset, cpu, 0));

    if (s->vice) {
        o2_add_vice(s, crime);
    } else {
        memory_region_init_io(&s->vice_window, OBJECT(machine), &o2_vice_ops,
                              s, "o2.vice-window", O2_VICE_SIZE);
        memory_region_add_subregion(get_system_memory(), O2_VICE_BASE,
                                    &s->vice_window);
    }

    if (s->gbe11_registers) {
        gbe = qdev_new("sgi-o2-gbe");
        object_property_add_child(OBJECT(machine), "gbe", OBJECT(gbe));
        qdev_prop_set_bit(gbe, "functional-display", true);
        object_property_set_str(OBJECT(gbe), "dma-view",
                                s->legacy_crime_software ?
                                "legacy-software" : "crime-1.5", &error_fatal);
        qdev_prop_set_uint64(gbe, "external-ttl-hz", s->gbe_external_ttl_hz);
        object_property_set_link(
            OBJECT(gbe), "ram",
            OBJECT(&SGI_CRIME(crime)->decoded_ram), &error_fatal);
        if (!sysbus_realize_and_unref(SYS_BUS_DEVICE(gbe), &err)) {
            error_report_err(err);
            exit(1);
        }
        sysbus_mmio_map(SYS_BUS_DEVICE(gbe), 0, O2_GBE_BASE);
        /* The board straps IO_3 to IO_6 to read 2, as real O2s report. */
        qemu_set_irq(qdev_get_gpio_in(gbe, 3), 0);
        qemu_set_irq(qdev_get_gpio_in(gbe, 5), 0);
        qemu_set_irq(qdev_get_gpio_in(gbe, 6), 0);
        for (unsigned i = 0; i < 4; i++) {
            sysbus_connect_irq(SYS_BUS_DEVICE(gbe), i,
                                qdev_get_gpio_in_named(crime, "external", i));
        }
    }

    if (o2_has_rom(s) && !s->password_clear_input) {
        error_report("o2 rom-image requires password-clear-input=0|1; "
                     "the fitted board input is unknown");
        exit(1);
    }
    mace = qdev_new("sgi-mace");
    if (s->legacy_crime_software) {
        sgi_mace_enable_serial_ring_offsets(mace, &error_fatal);
        sgi_mace_enable_rx_host_flow_control(mace, &error_fatal);
    }
    if (sgi_storage_node(s->storage, "nvram0")) {
        object_property_set_str(OBJECT(mace), "drive",
                                sgi_storage_node(s->storage, "nvram0"),
                                &error_fatal);
    }
    if (sgi_storage_node(s->storage, "nvram0-clock")) {
        object_property_set_str(OBJECT(mace), "clock-drive",
                                sgi_storage_node(s->storage, "nvram0-clock"),
                                &error_fatal);
    }
    object_property_set_link(OBJECT(mace), "crime-device", OBJECT(crime),
                             &error_fatal);
    qdev_prop_set_bit(mace, "password-clear-input",
                      s->password_clear_input &&
                      !strcmp(s->password_clear_input, "1"));
    qdev_prop_set_bit(mace, "cpu-big-endian", cpu_big_endian);
    qdev_prop_set_bit(mace, "phy-ics1890", s->phy_ics1890);
    qdev_prop_set_uint8(mace, "phy-address", s->phy_address);
    qdev_prop_set_bit(mace, "identity-diagnostic", s->identity_diagnostic);
    qdev_prop_set_bit(mace, "misc-word-pio", s->mace_misc_word_pio);
    qdev_prop_set_bit(mace, "mace-eth-low-dma-compat",
                     s->mace_eth_low_dma_compat);
    /*
     * MACE documents the clock's silicon serial as the system serial. Mark
     * it with the machine's kind and emu-id; see the system serial section
     * of docs/system/mips/sgi/ip32.rst.
     */
    qdev_prop_set_uint64(mace, "rtc-serial",
                         sgi_board_clock_serial(SGI_BOARD_KIND,
                                                s->identity.emu_id));
    if (s->product) {
        g_autofree char *station = o2_build_identity(s, &err);

        if (!station) {
            error_report_err(err);
            exit(1);
        }
        o2_set_identity_inputs(mace, s, station);
    }
    object_property_add_child(OBJECT(machine), "mace", OBJECT(mace));
    qdev_prop_set_bit(mace, "aic-pci-diagnostic", s->aic_pci_diagnostic);
    qdev_prop_set_bit(mace, "option-slot", s->product);
    qdev_prop_set_bit(mace, "pci-native-word-swap",
                     !s->aic_pci_diagnostic &&
                     !s->diagnostic_lower_pci_byte_identity);
    if (s->diagnostic_lower_pci_byte_identity) {
        sgi_mace_enable_storage_diagnostic(mace, &err);
        if (err) {
            error_report_err(err);
            exit(1);
        }
    }
    object_property_set_link(OBJECT(mace), "ram",
        s->banked_ram ? OBJECT(&SGI_CRIME(crime)->decoded_ram) :
                        OBJECT(machine->ram), &error_fatal);
    if (serial_hd(0)) {
        qdev_prop_set_chr(mace, "chardev-a", serial_hd(0));
    }
    if (s->product && serial_hd(1)) {
        qdev_prop_set_chr(mace, "chardev-b", serial_hd(1));
    }
    if (parallel_hds[0]) {
        qdev_prop_set_chr(mace, "chardev-parallel", parallel_hds[0]);
    }
    if (!sysbus_realize_and_unref(SYS_BUS_DEVICE(mace), &err)) {
        error_report_err(err);
        exit(1);
    }
    if (s->prom_private_window) {
        qdev_connect_gpio_out_named(mace, "isa-reset", 0,
                                    qemu_allocate_irq(o2_private_isa_reset,
                                                      s, 0));
    }
    if (qtest_enabled()) {
        DeviceState *eth = DEVICE(object_resolve_path_component(OBJECT(mace),
                                                                "eth"));

        qdev_init_gpio_in_named(eth, o2_test_device_reset, "x-test-reset", 1);
        qdev_init_gpio_in_named(crime, o2_test_device_reset, "x-test-reset", 1);
    }
    sysbus_mmio_map(SYS_BUS_DEVICE(mace), 0, O2_MACE_BASE);
    sysbus_mmio_map(SYS_BUS_DEVICE(mace), 1, O2_AIC_PCI_VIEW);
    sysbus_mmio_map(SYS_BUS_DEVICE(mace), 2, O2_PCI_HIGH_VIEW);
    sysbus_mmio_map(SYS_BUS_DEVICE(mace), 3, O2_PCI_LOW_IO);
    sysbus_mmio_map(SYS_BUS_DEVICE(mace), 4, O2_PCI_IO);
    s->pci_bus = PCI_HOST_BRIDGE(mace)->bus;
    if (s->mace_bank_dma_fixture) {
        s->mace_dma_card = pci_new(PCI_DEVFN(3, 0), "sgi-bridge-dma-test");
        object_property_add_child(OBJECT(machine), "mace-dma-fixture",
                                  OBJECT(s->mace_dma_card));
        qdev_prop_set_bit(DEVICE(s->mace_dma_card), "dma-r32", false);
        object_property_set_link(OBJECT(s->mace_dma_card), "dma-memory",
                                 NULL, &error_fatal);
        object_property_set_bool(OBJECT(s->mace_dma_card), "pci-only-latch",
                                 true, &error_fatal);
        if (!pci_realize_and_unref(s->mace_dma_card, s->pci_bus, &err)) {
            error_report_err(err);
            exit(1);
        }
    }
    for (unsigned i = 0; i < 2; i++) {
        s->aic[i] = pci_new(PCI_DEVFN(i + 1, 0), "aic7880");
        DEVICE(s->aic[i])->id = g_strdup_printf("aic%u", i);
        if (s->aic_pci_diagnostic) {
            qdev_prop_set_bit(DEVICE(s->aic[i]),
                              "o2-pci-diagnostic", true);
        }
        if (s->diagnostic_lower_pci_byte_identity) {
            qdev_prop_set_bit(DEVICE(s->aic[i]),
                              "o2-storage-diagnostic", true);
            aic7880_set_storage_diagnostic_reporter(s->aic[i],
                                                    o2_storage_report, s);
        }
        if (!pci_realize_and_unref(s->aic[i], s->pci_bus, &err)) {
            error_report_err(err);
            exit(1);
        }
    }
    s->machine_done.notify = o2_machine_init_done;
    qemu_add_machine_init_done_notifier(&s->machine_done);
    s->machine_done_registered = true;

    if (o2_has_rom(s)) {
        rom = qdev_new(TYPE_SGI_O2_ROM);
        object_property_add_child(OBJECT(machine), "rom", OBJECT(rom));
        qdev_prop_set_bit(rom, "mace-controlled", true);
        qdev_prop_set_bit(rom, "at29c040a-diagnostic", s->rom_at29c040a);
        if (s->rom_at29c040a) {
            qdev_prop_set_string(rom, "at29c040a-protection",
                                 s->rom_at29_protection);
            qdev_prop_set_string(rom, "at29c040a-lower-lock",
                                 s->rom_at29_lower_lock);
            qdev_prop_set_string(rom, "at29c040a-upper-lock",
                                 s->rom_at29_upper_lock);
        }
        if (sgi_storage_node(s->storage, "node0-flash") ||
            sgi_storage_node(s->storage, "node0-flash-state")) {
            if (sgi_storage_node(s->storage, "node0-flash")) {
                object_property_set_str(OBJECT(rom), "drive",
                    sgi_storage_node(s->storage, "node0-flash"),
                    &error_fatal);
            }
            if (sgi_storage_node(s->storage, "node0-flash-state")) {
                object_property_set_str(OBJECT(rom), "state-drive",
                    sgi_storage_node(s->storage, "node0-flash-state"),
                    &error_fatal);
            }
        } else {
            qdev_prop_set_string(rom, "image", s->rom_image);
        }
        qdev_prop_set_uint32(rom, "flash-size", s->rom_size);
        qdev_prop_set_uint32(rom, "image-offset", s->rom_offset);
        qdev_prop_set_uint16(rom, "pad-byte", s->rom_pad_byte);
        if (!sysbus_realize_and_unref(SYS_BUS_DEVICE(rom), &err)) {
            error_report_err(err);
            exit(1);
        }
        sysbus_mmio_map(SYS_BUS_DEVICE(rom), 0, O2_ROM_BASE);
        qdev_connect_gpio_out_named(mace, "flash-write-enable", 0,
            qdev_get_gpio_in_named(rom, "flash-write-enable", 0));
    }
}

static void o2_reset(MachineState *machine, ResetType type)
{
    O2MachineState *s = (O2MachineState *)machine;
    CPUState *cpu;

    /* The loader may select a RAM entry point in its device reset callback. */
    CPU_FOREACH(cpu) {
        cpu_reset(cpu);
    }
    qemu_devices_reset(type);
    if (s->prom_private_window) {
        o2_private_reset(s);
    }
}

static bool o2_hotplug_allowed(MachineState *machine, DeviceState *dev,
                               Error **errp)
{
    O2MachineState *s = (O2MachineState *)machine;

    if (s->product &&
        (object_dynamic_cast(OBJECT(dev), TYPE_PCI_DEVICE) ||
         object_dynamic_cast(OBJECT(dev), TYPE_SCSI_DEVICE))) {
        error_setg(errp, "o2 does not support PCI or SCSI hotplug");
        return false;
    }
    if (s->legacy_crime_software &&
        object_dynamic_cast(OBJECT(dev), TYPE_PCI_DEVICE)) {
        error_setg(errp, "o2 legacy-software rejects PCI hotplug");
        return false;
    }
    if (((s->aic_pci_diagnostic || s->mace_bank_dma_fixture ||
          s->diagnostic_lower_pci_byte_identity) &&
         object_dynamic_cast(OBJECT(dev), TYPE_PCI_DEVICE)) ||
        ((s->aic_pci_diagnostic || s->mace_bank_dma_fixture ||
          s->diagnostic_lower_pci_byte_identity) &&
         object_dynamic_cast(OBJECT(dev), TYPE_SCSI_DEVICE))) {
        error_setg(errp, "o2 %s rejects PCI and SCSI hotplug",
                   s->aic_pci_diagnostic ? "AIC PCI diagnostic" :
                   s->diagnostic_lower_pci_byte_identity ?
                   "storage diagnostic" : "MACE bank DMA fixture");
        return false;
    }
    return true;
}

static void o2_add_test_properties(Object *obj)
{
    object_property_add_bool(obj, "rom-at29c040a",
                             o2_get_rom_at29c040a,
                             o2_set_rom_at29c040a);
    object_property_add_str(obj, "bank-profile", o2_get_bank_profile,
                            o2_set_bank_profile);
    object_property_add_bool(obj, "reset-low-ram-approx",
                             o2_get_reset_low_ram_approx,
                             o2_set_reset_low_ram_approx);
    object_property_add_str(obj, "crime-profile", o2_get_crime_profile,
                            o2_set_crime_profile);
    object_property_add_bool(obj, "functional-memory-transfer",
                             o2_get_functional_memory_transfer,
                             o2_set_functional_memory_transfer);
    object_property_add_bool(obj, "empty-renderer-status",
                             o2_get_empty_renderer_status,
                             o2_set_empty_renderer_status);
    object_property_add_bool(obj, "prom-private-window",
                             o2_get_prom_private_window,
                             o2_set_prom_private_window);
    object_property_add_bool(obj, "prom-sb64-reset",
                             o2_get_prom_sb64_reset,
                             o2_set_prom_sb64_reset);
    object_property_add_bool(obj, "gbe11-registers",
                             o2_get_gbe11_registers,
                             o2_set_gbe11_registers);
    object_property_add(obj, "gbe-external-ttl-hz", "uint64", NULL,
                        o2_get_gbe_external_ttl_hz,
                        o2_set_gbe_external_ttl_hz, NULL, NULL);
    object_property_set_description(obj, "gbe-external-ttl-hz",
        "QTest-only TTL clock in Hz (0: absent)");
    object_property_add_bool(obj, "gbe-one-tile-diagnostic",
                             o2_get_gbe_one_tile_diagnostic,
                             o2_set_gbe_one_tile_diagnostic);
    object_property_add_bool(obj, "phy-ics1890",
                             o2_get_phy_ics1890, o2_set_phy_ics1890);
    object_property_add(obj, "phy-address", "uint8", NULL,
                        o2_get_phy_address, o2_set_phy_address,
                        NULL, NULL);
    object_property_add_bool(obj, "aic-pci-diagnostic",
                             o2_get_aic_pci_diagnostic,
                             o2_set_aic_pci_diagnostic);
    object_property_add_bool(
        obj, "diagnostic-lower-pci-byte-identity",
        o2_get_diagnostic_lower_pci_byte_identity,
        o2_set_diagnostic_lower_pci_byte_identity);
    object_property_add_str(obj, "storage-diagnostic-event-file",
                            o2_get_storage_event_file,
                            o2_set_storage_event_file);
    object_property_add_bool(obj, "x-test-storage-event-short-write",
                             o2_get_storage_event_short_write,
                             o2_set_storage_event_short_write);
    object_property_add_bool(obj, "x-test-storage-final-sync-fail",
                             o2_get_storage_event_final_sync_fail,
                             o2_set_storage_event_final_sync_fail);
    object_property_add_bool(obj, "mace-bank-dma-fixture",
                             o2_get_mace_bank_dma_fixture,
                             o2_set_mace_bank_dma_fixture);
    object_property_add_bool(obj, "identity-diagnostic",
                             o2_get_identity_diagnostic,
                             o2_set_identity_diagnostic);
    object_property_add_bool(obj, "mace-misc-word-pio",
                             o2_get_mace_misc_word_pio,
                             o2_set_mace_misc_word_pio);
    object_property_add_bool(obj, "mace-eth-low-dma-compat",
                             o2_get_mace_eth_low_dma_compat,
                             o2_set_mace_eth_low_dma_compat);
    object_property_add_bool(obj, "prom-id-word",
                             o2_get_prom_id_word,
                             o2_set_prom_id_word);
}

/* With no -cpu, the part of the module processor= names. */
static const char *o2_get_default_cpu_type(const MachineState *ms)
{
    return sgi_selection_cpu_type(&((O2MachineState *)ms)->selection,
                                  MACHINE_GET_CLASS(ms));
}

static bool o2_get_register_test_profile(Object *obj, Error **errp)
{
    return !((O2MachineState *)obj)->product;
}

static void o2_set_register_test_profile(Object *obj, bool value, Error **errp)
{
    O2MachineState *s = (O2MachineState *)obj;

    if (phase_check(PHASE_MACHINE_INITIALIZED) || !s->product || !value) {
        error_setg(errp, "register-test-profile can only be selected once "
                   "before the machine is built");
        return;
    }
    s->product = false;
}


/*
 * The front panel's volume buttons, down then up, held while the property is
 * true. MACE keeps the level, so a snapshot carries a held button.
 */
static void o2_press_volume(Object *obj, unsigned button, bool held,
                            Error **errp)
{
    Object *mace = object_resolve_path_component(obj, "mace");

    if (!mace) {
        if (held) {
            error_setg(errp, "volume-%s: press it with qom-set once the "
                       "machine exists", button ? "up" : "down");
        }
        return;
    }
    qemu_set_irq(qdev_get_gpio_in_named(DEVICE(mace), "volume", button), held);
}

static bool o2_volume_held(Object *obj, unsigned button)
{
    Object *mace = object_resolve_path_component(obj, "mace");

    return mace && sgi_mace_volume_held(DEVICE(mace), button);
}

static bool o2_get_volume_down(Object *obj, Error **errp)
{
    return o2_volume_held(obj, 0);
}

static void o2_set_volume_down(Object *obj, bool held, Error **errp)
{
    o2_press_volume(obj, 0, held, errp);
}

static bool o2_get_volume_up(Object *obj, Error **errp)
{
    return o2_volume_held(obj, 1);
}

static void o2_set_volume_up(Object *obj, bool held, Error **errp)
{
    o2_press_volume(obj, 1, held, errp);
}

/* Products of one system differ only in catalogue data: one class init. */
static void o2_class_init(ObjectClass *oc, const void *data)
{
    const char *product = data;
    MachineClass *mc = MACHINE_CLASS(oc);

    sgi_selection_class_init(oc, offsetof(O2MachineState, selection),
                             MIPS_CPU_TYPE_SUFFIX);
    /* The other products are presets of the base one, with no test profile. */
    if (g_str_equal(product, "o2")) {
        object_class_property_add_bool(oc, "register-test-profile",
                                       o2_get_register_test_profile,
                                       o2_set_register_test_profile);
    }
    object_class_property_add_str(oc, "rom-image", o2_get_rom_image,
                                  o2_set_rom_image);
    object_class_property_add_str(oc, "rom-at29c040a-protection",
                                  o2_get_rom_at29_protection,
                                  o2_set_rom_at29_protection);
    object_class_property_add_str(oc, "rom-at29c040a-lower-lock",
                                  o2_get_rom_at29_lower_lock,
                                  o2_set_rom_at29_lower_lock);
    object_class_property_add_str(oc, "rom-at29c040a-upper-lock",
                                  o2_get_rom_at29_upper_lock,
                                  o2_set_rom_at29_upper_lock);
    object_class_property_add_str(oc, "identity-eprom-file",
                                  o2_get_identity_eprom_file,
                                  o2_set_identity_eprom_file);
    object_class_property_set_description(oc, "identity-eprom-file",
        "Debug input: a file of exactly 128 bytes that replaces the identity "
        "chip's memory, for replaying a captured part. It wins over mac, "
        "serial, hostid and emu-id, and the host id is read from it");
    object_class_property_add_str(oc, "password-clear-input",
                                  o2_get_password_clear_input,
                                  o2_set_password_clear_input);
    object_class_property_set_description(oc, "password-clear-input",
        "Raw external password-clear input (0 or 1); defaults to 0");
    object_class_property_add_bool(oc, "volume-down", o2_get_volume_down,
                                   o2_set_volume_down);
    object_class_property_set_description(oc, "volume-down",
        "The front panel's volume-down button: qom-set true to press it, "
        "false to release it");
    object_class_property_add_bool(oc, "volume-up", o2_get_volume_up,
                                   o2_set_volume_up);
    object_class_property_set_description(oc, "volume-up",
        "The front panel's volume-up button: qom-set true to press it, "
        "false to release it");
    object_class_property_add(oc, "cpu-clock-hz", "uint64", NULL,
                              o2_get_cpu_clock_hz, NULL, NULL, NULL);
    object_class_property_add(oc, "rom-size", "uint32", NULL,
                              o2_get_rom_uint32, o2_set_rom_uint32,
                              NULL, NULL);
    object_class_property_add(oc, "rom-offset", "uint32", NULL,
                              o2_get_rom_uint32, o2_set_rom_uint32,
                              NULL, NULL);
    object_class_property_add(oc, "rom-pad-byte", "uint16", NULL,
                              o2_get_rom_pad_byte, o2_set_rom_pad_byte,
                              NULL, NULL);
    object_class_property_add_bool(oc, "iris-renderer",
                                   o2_get_iris_renderer,
                                   o2_set_iris_renderer);
    object_class_property_set_description(oc, "iris-renderer",
        "Not hardware: draw with the CRIME renderer that iris shares. "
        "Needs a little-endian host.");
    object_class_property_add_bool(oc, "vice", o2_get_vice, o2_set_vice);
    object_class_property_set_description(oc, "vice",
        "Fit the VICE imaging engine every O2 has.  On by default; off "
        "models a board without it.");
    sgi_machine_class_add_idle_detect(oc,
        offsetof(O2MachineState, idle_detect));
    mc->init = o2_init;
    mc->reset = o2_reset;
    mc->hotplug_allowed = o2_hotplug_allowed;
    mc->get_default_cpu_type = o2_get_default_cpu_type;
    mc->default_ram_size = O2_RAM_BANKED_SIZE;
    mc->default_ram_id = "o2.ram";
    mc->default_nic = "sgi-mace-eth";
    mc->default_display = "none";
    mc->no_serial = true;
    mc->no_parallel = true;
    mc->no_floppy = true;
    mc->no_cdrom = true;
    mc->auto_create_sdcard = false;
    sgi_board_cdrom_class_init(mc);
    sgi_storage_class_add_machine(oc, offsetof(O2MachineState, storage),
                                  product);
    sgi_board_mac_class_add_property(oc, offsetof(O2MachineState, mac),
        "Station address, held in the first six bytes of the identity "
        "chip's memory in reverse order, as IRIX reads it; it sets the host "
        "id and the Ethernet adapter's address. Must start 08:00:69 (default "
        "derived from the machine's identity inputs)");
    sgi_board_identity_class_add_properties(oc,
        offsetof(O2MachineState, identity), o2_hostids);
}

#define O2_MACHINE(product)                                         \
    {                                                               \
        .name = MACHINE_TYPE_NAME(product),                         \
        .parent = TYPE_MACHINE,                                     \
        .instance_size = sizeof(O2MachineState),                    \
        .instance_init = o2_product_instance_init,                  \
        .instance_finalize = o2_instance_finalize,                  \
        .class_init = o2_class_init,                                \
        .class_data = product,                                      \
    }

static const TypeInfo o2_types[] = {
    {
        .name = TYPE_O2_PRIVATE_ROUTER,
        .parent = TYPE_IOMMU_MEMORY_REGION,
        .instance_size = sizeof(IOMMUMemoryRegion),
        .class_init = o2_private_router_class_init,
    },
    O2_MACHINE("o2"),
    /* -M o2plus: remove next version. */
    O2_MACHINE("o2plus"),
};

DEFINE_TYPES(o2_types)

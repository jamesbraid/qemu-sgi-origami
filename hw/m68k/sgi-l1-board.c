/*
 * The ColdFire controller board of an Origin 3000 C-, I- or R-brick L1.
 *
 * A stand-alone board: an MCF5206e, a 1 MiB boot flash, a 2 KiB battery
 * backed clock RAM, external static RAM and a four-channel UART, with the
 * management USB controller, the two-wire bus and the other peripherals
 * of the board left as logged, unimplemented windows. It takes the boot
 * flash contents as -bios and has no node attached.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qemu/log.h"
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "qemu/datadir.h"
#include "target/m68k/cpu.h"
#include "chardev/char.h"
#include "hw/core/boards.h"
#include "hw/core/irq.h"
#include "hw/core/or-irq.h"
#include "monitor/qdev.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/misc/unimp.h"
#include "hw/m68k/mcf5206e.h"
#include "hw/m68k/sgi-l1-board-peers.h"
#include "hw/misc/sgi-l1-identity.h"
#include "hw/nvram/eeprom_at24c.h"
#include "hw/nvram/sgi-l1-settings-image.h"
#include "net/util.h"
#include "hw/mips/sgi/sgi-board-mac.h"
#include "hw/core/loader.h"
#include "migration/blocker.h"
#include "system/address-spaces.h"
#include "system/reset.h"
#include "system/system.h"

#define FLASH_SIZE          (1 * MiB)
#define CS_NVRAM            1
#define CS_RAM              2
#define CS_USB0             3
#define CS_QUART            4
#define CS_USB1             5

#define QUART_CHANNELS      4
#define QUART_EXT_IRQ       4

#define RAM_SIZE_FULL       (512 * KiB)
#define RAM_SIZE_ALIASED    (128 * KiB)

/*
 * The firmware calls each identity part with one address byte, so the model
 * answers a 256-byte window at each address the firmware's table names. The
 * table's configured length is 512; the part, and what lies above 256, is
 * unknown, and a call to the second page's address is not acknowledged.
 */
#define IDENTITY_EEPROM_SIZE    256
#define IDENTITY_NODE_ADDR7     0x52    /* wire address 0xa4 */
#define IDENTITY_LOGIC_ADDR7    0x54    /* wire address 0xa8 */

#define TYPE_L1_BOARD_MACHINE   MACHINE_TYPE_NAME("sgi-l1-board")
OBJECT_DECLARE_SIMPLE_TYPE(L1BoardMachine, L1_BOARD_MACHINE)

struct L1BoardMachine {
    MachineState parent_obj;

    /* Which brick's identity parts the two-wire bus carries; none if unset. */
    char *brick_type;
    char *node_board_name;
    char *node_board_part;
    char *node_board_revision;
    /* The shared identity inputs: emu-id, and mac as an override. */
    SGIBoardIdentityInputs identity;
    char *mac;
    /* The chardev id of the signal link to the machine, and its epoch. */
    char *signals;
    uint32_t signal_epoch;
    /* A settings window image to start the clock RAM with; none if unset. */
    char *settings;
    /* The system serial to write a default settings window with. */
    char *system_serial;
    /* The rack and slot (bay) of the default settings window; 0 is unset. */
    uint32_t rack, slot;

    struct L1Board *board;
    /* Fit the C-brick's polled devices; needs brick-type=cbrick. */
    bool board_peers;
    /* Numbers the brick's synthetic board serials. */
    uint8_t identity_index;
    /* Onboard Ethernets the machine numbers before this brick's. */
    uint8_t nic_index;
    /* The C-brick's processor module codes, 15 where none is fitted. */
    uint8_t pimm_psc[2];
};

typedef struct L1Board {
    M68kCPU *cpu;
    MCF5206ESIMState *sim;
    MemoryRegion flash;
    Error *migration_blocker;
} L1Board;

static uint64_t flash_read(void *opaque, hwaddr addr, unsigned size)
{
    L1Board *b = opaque;
    uint8_t *p = memory_region_get_ram_ptr(&b->flash);
    uint64_t val = 0;
    unsigned i;

    for (i = 0; i < size; i++) {
        val = (val << 8) | p[addr + i];
    }
    return val;
}

static void flash_write(void *opaque, hwaddr addr, uint64_t val,
                        unsigned size)
{
    qemu_log_mask(LOG_UNIMP, "sgi-l1-board flash: write%u at 0x%" HWADDR_PRIx
                  " = 0x%" PRIx64 ": the flash command set is not "
                  "modelled, ignored\n", size * 8, addr, val);
}

static const MemoryRegionOps flash_ops = {
    .read = flash_read,
    .write = flash_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
};

static void l1_board_load_flash(L1Board *b, const char *firmware,
                                Error **errp)
{
    g_autofree char *path = NULL;
    uint8_t *p;
    int size;

    memory_region_init_rom_device(&b->flash, NULL, &flash_ops, b,
                                  "sgi-l1-board.flash", FLASH_SIZE, errp);
    if (*errp) {
        return;
    }
    p = memory_region_get_ram_ptr(&b->flash);
    /* Without an image the flash is erased and the core has no vectors. */
    memset(p, 0xff, FLASH_SIZE);
    if (!firmware) {
        return;
    }
    path = qemu_find_file(QEMU_FILE_TYPE_BIOS, firmware);
    if (!path) {
        error_setg(errp, "could not find the boot flash image '%s'",
                   firmware);
        return;
    }
    size = load_image_size(path, p, FLASH_SIZE);
    if (size < 0) {
        error_setg(errp, "could not load '%s' (at most %d bytes)", path,
                   (int)FLASH_SIZE);
    }
}

static void l1_board_unimp_window(MemoryRegion *window, const char *name,
                                  uint64_t size)
{
    DeviceState *dev = qdev_new(TYPE_UNIMPLEMENTED_DEVICE);

    qdev_prop_set_string(dev, "name", name);
    qdev_prop_set_uint64(dev, "size", size);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    memory_region_add_subregion(window, 0,
                                sysbus_mmio_get_region(SYS_BUS_DEVICE(dev), 0));
}

static void l1_board_reset(MachineState *machine, ResetType type)
{
    L1Board *b = L1_BOARD_MACHINE(machine)->board;
    CPUState *cs = CPU(b->cpu);

    /*
     * Reset the SIM first: CS0 is then global again, so the vectors come
     * from flash even if the firmware had moved CS0 before a watchdog or
     * software reset. cpu_reset() then clears the core's pending interrupt
     * level, so a device whose line stayed asserted through its own reset
     * would go unheard until the line changed. None does here: the SIM
     * clears and masks its sources and the four-channel UART lowers its
     * line.
     */
    qemu_devices_reset(type);
    cpu_reset(cs);
    b->cpu->env.aregs[7] = ldl_phys(cs->as, 0);
    b->cpu->env.pc = ldl_phys(cs->as, 4);
}

#define L1_BOARD_STRING_PROPERTY(field)                                     \
    static char *l1_board_get_##field(Object *obj, Error **errp)            \
    {                                                                       \
        return g_strdup(L1_BOARD_MACHINE(obj)->field);                      \
    }                                                                       \
    static void l1_board_set_##field(Object *obj, const char *value,        \
                                     Error **errp)                          \
    {                                                                       \
        L1BoardMachine *m = L1_BOARD_MACHINE(obj);                          \
                                                                            \
        g_free(m->field);                                                   \
        m->field = g_strdup(value);                                         \
    }

L1_BOARD_STRING_PROPERTY(brick_type)
L1_BOARD_STRING_PROPERTY(node_board_name)
L1_BOARD_STRING_PROPERTY(node_board_part)
L1_BOARD_STRING_PROPERTY(node_board_revision)
L1_BOARD_STRING_PROPERTY(signals)
L1_BOARD_STRING_PROPERTY(settings)

static char *l1_board_get_system_serial(Object *obj, Error **errp)
{
    return g_strdup(L1_BOARD_MACHINE(obj)->system_serial);
}

static void l1_board_set_system_serial(Object *obj, const char *value,
                                       Error **errp)
{
    L1BoardMachine *m = L1_BOARD_MACHINE(obj);

    if (sgi_l1_system_serial_check(value, errp)) {
        g_free(m->system_serial);
        m->system_serial = g_strdup(value);
    }
}

static void l1_board_add_identity_eeprom(I2CBus *bus, uint8_t addr7,
                                         GByteArray *chassis,
                                         GByteArray *board)
{
    uint8_t *image = sgi_l1_identity_board_image(chassis, board,
                                                 IDENTITY_EEPROM_SIZE,
                                                 &error_fatal);

    at24c_eeprom_init_rom(bus, addr7, IDENTITY_EEPROM_SIZE, image,
                          IDENTITY_EEPROM_SIZE);
    g_free(image);
    g_byte_array_free(chassis, true);
    g_byte_array_free(board, true);
}

/*
 * The identity parts on bus segment 0, built by the behavioural L1's own
 * builder from the same inputs, so that both models present one identity:
 * a C-brick's node board, and an I-brick's power and logic boards. The
 * processor modules' and memory modules' records sit behind a bus segment
 * select that is not modelled.
 */
static void l1_board_identity(L1BoardMachine *m, I2CBus *bus, Error **errp)
{
    uint8_t mac[6];

    if (m->identity_index > 99) {
        error_setg(errp, "identity-index is 0 to 99");
        return;
    }
    for (int i = 0; i < 2; i++) {
        if (m->pimm_psc[i] != 15 &&
            (!sgi_l1_pimm_code_valid(m->pimm_psc[i]) ||
             !m->brick_type || strcmp(m->brick_type, "cbrick") ||
             !m->board_peers)) {
            error_setg(errp, "pimm%d-psc is a code the firmware takes (0 to "
                       "8, 10), for a C-brick with board-peers", i);
            return;
        }
    }
    if (!m->brick_type) {
        if (m->node_board_name || m->node_board_part ||
            m->node_board_revision || m->mac || m->identity.emu_id ||
            m->identity_index || m->nic_index) {
            error_setg(errp, "identity properties need a brick-type");
        }
        return;
    }
    if (!strcmp(m->brick_type, "cbrick")) {
        if (m->mac || m->identity.emu_id || m->nic_index) {
            error_setg(errp, "emu-id, mac and nic-index are for a brick with "
                       "a station address: the I-brick");
            return;
        }
        /* A name alone is a record with an empty part and revision. */
        if ((m->node_board_part || m->node_board_revision) &&
            !(m->node_board_name && m->node_board_part &&
              m->node_board_revision)) {
            error_setg(errp, "a node board identity needs a name, part and "
                       "revision, or a name alone");
            return;
        }
        if (m->node_board_name &&
            (strlen(m->node_board_name) > 0x3f ||
             (m->node_board_part && strlen(m->node_board_part) > 0x3f) ||
             (m->node_board_revision &&
              strlen(m->node_board_revision) > 0x3f))) {
            error_setg(errp, "a node board identity field is too long");
            return;
        }
        l1_board_add_identity_eeprom(bus, IDENTITY_NODE_ADDR7,
            sgi_l1_identity_chassis_area(),
            sgi_l1_identity_board_area(
                m->node_board_name ? m->node_board_name : "NODE",
                m->node_board_part ? m->node_board_part :
                    (m->node_board_name ? "" : "NOTOBSERVED0"),
                m->node_board_revision ? m->node_board_revision :
                    (m->node_board_name ? "" : "00"),
                NULL, 'N', m->identity_index, NULL, NULL));
    } else if (!strcmp(m->brick_type, "ibrick")) {
        g_autofree char *text = NULL;

        if (m->node_board_name || m->node_board_part ||
            m->node_board_revision) {
            error_setg(errp, "a node board identity is for the C-brick only");
            return;
        }
        /* The machine's address for this brick's NIC: same function, inputs. */
        text = sgi_board_mac(m->mac, &m->identity.id, m->nic_index, errp);
        if (!text) {
            return;
        }
        net_parse_macaddr(mac, text);
        l1_board_add_identity_eeprom(bus, IDENTITY_NODE_ADDR7,
            sgi_l1_identity_chassis_area(),
            sgi_l1_identity_board_area("POWER", "NOTOBSERVED0", "00", NULL,
                                       'S', m->identity_index, NULL, NULL));
        l1_board_add_identity_eeprom(bus, IDENTITY_LOGIC_ADDR7,
            sgi_l1_identity_chassis_area(),
            /* The firmware types the brick from the name IBRICK. */
            sgi_l1_identity_board_area(m->board_peers ? "IBRICK" : "LOGIC",
                                       "NOTOBSERVED0", "00",
                                       mac, 'I', m->identity_index, NULL,
                                       NULL));
    } else {
        error_setg(errp, "brick-type is cbrick or ibrick");
        return;
    }
}

static bool l1_board_get_board_peers(Object *obj, Error **errp)
{
    return L1_BOARD_MACHINE(obj)->board_peers;
}

static void l1_board_set_board_peers(Object *obj, bool value, Error **errp)
{
    L1_BOARD_MACHINE(obj)->board_peers = value;
}

/* Seed the settings window; the clock registers at its top keep the host's. */
static void l1_board_write_settings(DeviceState *rtc, const uint8_t *data)
{
    MemoryRegion *mr = sysbus_mmio_get_region(SYS_BUS_DEVICE(rtc), 0);
    unsigned i;

    for (i = 0; i < SGI_L1_SETTINGS_CLOCK_OFFSET; i++) {
        memory_region_dispatch_write(mr, i, data[i], MO_8,
                                     MEMTXATTRS_UNSPECIFIED);
    }
}

static void l1_board_load_settings(DeviceState *rtc, const char *path,
                                   Error **errp)
{
    g_autofree char *data = NULL;
    g_autoptr(GError) err = NULL;
    gsize len;

    if (!g_file_get_contents(path, &data, &len, &err)) {
        error_setg(errp, "could not read settings image '%s': %s", path,
                   err->message);
        return;
    }
    if (len != SGI_L1_SETTINGS_WINDOW_BYTES) {
        error_setg(errp, "settings image '%s' is %zu bytes, not %d", path,
                   (size_t)len, SGI_L1_SETTINGS_WINDOW_BYTES);
        return;
    }
    l1_board_write_settings(rtc, (uint8_t *)data);
}

/* The board end of the signal link, or NULL when no chardev is named. */
static DeviceState *l1_board_signal_link(L1BoardMachine *m)
{
    DeviceState *dev;
    Chardev *chr;

    if (!m->signals) {
        return NULL;
    }
    chr = qemu_chr_find(m->signals);
    if (!chr) {
        error_setg(&error_fatal, "chardev '%s' not found", m->signals);
    }
    dev = qdev_new("sgi-l1-signal-link-board");
    qdev_prop_set_chr(dev, "signals", chr);
    qdev_prop_set_uint32(dev, "epoch", m->signal_epoch);
    qdev_set_id(dev, g_strdup("l1-signals"), &error_abort);
    qdev_realize_and_unref(dev, NULL, &error_fatal);
    return dev;
}

static void l1_board_instance_init(Object *obj)
{
    L1BoardMachine *m = L1_BOARD_MACHINE(obj);

    object_property_add_uint8_ptr(obj, "identity-index", &m->identity_index,
                                  OBJ_PROP_FLAG_READWRITE);
    object_property_set_description(obj, "identity-index",
        "Number, 0 to 99, in the brick's board serials; each brick of a "
        "machine needs its own, as the PROM names a hub by the serial");
    object_property_add_uint8_ptr(obj, "nic-index", &m->nic_index,
                                  OBJ_PROP_FLAG_READWRITE);
    object_property_set_description(obj, "nic-index",
        "Onboard Ethernets the machine numbers before this I-brick's, which "
        "its station address adds to the base address; 0 by default");
    for (int i = 0; i < 2; i++) {
        g_autofree char *name = g_strdup_printf("pimm%d-psc", i);

        m->pimm_psc[i] = 15;
        object_property_add_uint8_ptr(obj, name, &m->pimm_psc[i],
                                      OBJ_PROP_FLAG_READWRITE);
        object_property_set_description(obj, name,
            "Code the C-brick's processor module reads, 15 (the default) "
            "when none is fitted; the firmware takes 0 to 8 and 10");
    }
    m->signal_epoch = 1;
    object_property_add_uint32_ptr(obj, "signal-epoch", &m->signal_epoch,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_set_description(obj, "signal-epoch",
        "Number the machine tells a restart of this process by; pass a new "
        "one for each restart");
    object_property_add_uint32_ptr(obj, "rack", &m->rack,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_set_description(obj, "rack",
        "Rack number, 0 to 1023, of the default settings window; excludes "
        "settings");
    object_property_add_uint32_ptr(obj, "slot", &m->slot,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_set_description(obj, "slot",
        "Slot (bay) number, 0 to 63, of the default settings window; "
        "excludes settings");
}

static void l1_board_init(MachineState *machine)
{
    L1BoardMachine *lm = L1_BOARD_MACHINE(machine);
    L1Board *b = lm->board = g_new0(L1Board, 1);
    DeviceState *sim_dev, *or_dev;
    MemoryRegion *quart_window;
    uint64_t ram_size = machine->ram_size;
    int i;

    if (ram_size != RAM_SIZE_FULL && ram_size != RAM_SIZE_ALIASED) {
        error_report("sgi-l1-board RAM is 512 KiB, or 128 KiB where the "
                     "size probe finds the part aliased; got %" PRIu64
                     " bytes", ram_size);
        exit(1);
    }

    b->cpu = M68K_CPU(cpu_create(machine->cpu_type));
    l1_board_load_flash(b, machine->firmware, &error_fatal);

    sim_dev = qdev_new(TYPE_MCF5206E_SIM);
    object_property_set_link(OBJECT(sim_dev), "m68k-cpu", OBJECT(b->cpu),
                             &error_abort);
    object_property_set_link(OBJECT(sim_dev), "boot-rom", OBJECT(&b->flash),
                             &error_abort);
    /* On-chip UART 1 is the power-bay link; serial ports 0 to 3 are below. */
    if (serial_hd(4)) {
        qdev_prop_set_chr(sim_dev, "uart1-chardev", serial_hd(4));
    }
    sysbus_realize_and_unref(SYS_BUS_DEVICE(sim_dev), &error_fatal);
    b->sim = MCF5206E_SIM(sim_dev);
    sgi_board_identity_resolve(&lm->identity, SGI_BOARD_FAMILY_TEXT, lm->mac,
                               &error_fatal);
    l1_board_identity(lm, mcf5206e_sim_mbus(b->sim), &error_fatal);
    if (lm->board_peers && lm->brick_type &&
        !strcmp(lm->brick_type, "ibrick")) {
        if (lm->signals) {
            error_setg(&error_fatal, "signals is for the C-brick only");
        }
        sgi_l1_ibrick_peers_fit(mcf5206e_sim_mbus(b->sim), sim_dev);
    } else if (lm->board_peers) {
        if (!lm->brick_type || strcmp(lm->brick_type, "cbrick")) {
            error_setg(&error_fatal,
                       "board-peers needs brick-type=cbrick or ibrick");
        }
        sgi_l1_cbrick_peers_fit(mcf5206e_sim_mbus(b->sim),
                                l1_board_signal_link(lm), sim_dev,
                                lm->pimm_psc[0], lm->pimm_psc[1],
                                lm->identity_index);
    } else if (lm->signals) {
        error_setg(&error_fatal, "signals needs board-peers");
    }

    /* CS1: clock RAM. */
    {
        DeviceState *rtc = qdev_new("sysbus-m48t02");

        sysbus_realize_and_unref(SYS_BUS_DEVICE(rtc), &error_fatal);
        if (lm->settings && lm->system_serial) {
            error_setg(&error_fatal, "system-serial and settings are "
                       "exclusive: write the serial into the settings file");
        }
        if (lm->settings && (lm->rack || lm->slot)) {
            error_setg(&error_fatal, "rack and slot and settings are "
                       "exclusive: write them into the settings file");
        }
        if (lm->settings) {
            l1_board_load_settings(rtc, lm->settings, &error_fatal);
        } else if (lm->system_serial || lm->rack || lm->slot) {
            uint8_t image[SGI_L1_SETTINGS_WINDOW_BYTES];
            SGIL1Settings s = {
                .system_serial = lm->system_serial,
                .rack = lm->rack, .bay = lm->slot,
            };

            sgi_l1_settings_image(image, &s, &error_fatal);
            l1_board_write_settings(rtc, image);
        }
        memory_region_add_subregion(mcf5206e_sim_cs_window(b->sim, CS_NVRAM), 0,
                                    sysbus_mmio_get_region(SYS_BUS_DEVICE(rtc),
                                                           0));
    }

    /* CS2: external RAM, repeated through the 512 KiB window if smaller. */
    {
        MemoryRegion *window = mcf5206e_sim_cs_window(b->sim, CS_RAM);

        memory_region_add_subregion(window, 0, machine->ram);
        for (i = 1; i * ram_size < RAM_SIZE_FULL; i++) {
            MemoryRegion *alias = g_new0(MemoryRegion, 1);

            memory_region_init_alias(alias, NULL, "sgi-l1-board.ram.alias",
                                     machine->ram, 0, ram_size);
            memory_region_add_subregion(window, i * ram_size, alias);
        }
    }

    /* CS3 and CS5: management USB controller slots. CS6 and CS7 are unused. */
    if (lm->board_peers && strcmp(lm->brick_type, "ibrick")) {
        DeviceState *usb = qdev_new(TYPE_SGI_L1_USB_WINDOW);

        sysbus_realize_and_unref(SYS_BUS_DEVICE(usb), &error_fatal);
        memory_region_add_subregion(mcf5206e_sim_cs_window(b->sim, CS_USB0), 0,
                                    sysbus_mmio_get_region(SYS_BUS_DEVICE(usb),
                                                           0));
    } else {
        l1_board_unimp_window(mcf5206e_sim_cs_window(b->sim, CS_USB0),
                              "usb-controller-slot0", 64 * KiB);
    }
    l1_board_unimp_window(mcf5206e_sim_cs_window(b->sim, CS_USB1),
                          "cs5-device", 64 * KiB);

    /*
     * CS4: the four-channel UART. One interrupt line serves all four
     * channels, which the board presents as external level 4. Serial port
     * 0 is channel 2, the operator console; 1 is channel 3 (the node link)
     * and 2 and 3 are channels 0 and 1 (the peer links).
     */
    quart_window = mcf5206e_sim_cs_window(b->sim, CS_QUART);
    or_dev = qdev_new(TYPE_OR_IRQ);
    object_property_set_int(OBJECT(or_dev), "num-lines", QUART_CHANNELS,
                            &error_abort);
    qdev_realize_and_unref(or_dev, NULL, &error_fatal);
    qdev_connect_gpio_out(or_dev, 0,
                          qdev_get_gpio_in_named(sim_dev, "ext-irq",
                                                 QUART_EXT_IRQ));
    {
        static const int channel_serial[QUART_CHANNELS] = { 2, 3, 0, 1 };

        for (i = 0; i < QUART_CHANNELS; i++) {
            DeviceState *quart = qdev_new("sgi-l1-quart");
            Chardev *chr = serial_hd(channel_serial[i]);

            if (chr) {
                qdev_prop_set_chr(quart, "chardev", chr);
            }
            sysbus_realize_and_unref(SYS_BUS_DEVICE(quart), &error_fatal);
            memory_region_add_subregion(quart_window, i * 8,
                sysbus_mmio_get_region(SYS_BUS_DEVICE(quart), 0));
            sysbus_connect_irq(SYS_BUS_DEVICE(quart), 0,
                               qdev_get_gpio_in(or_dev, i));
        }
    }

    error_setg(&b->migration_blocker, "sgi-l1-board does not support "
               "snapshots or migration");
    if (migrate_add_blocker(&b->migration_blocker, &error_fatal) < 0) {
        exit(1);
    }
}

static void l1_board_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "SGI L1 controller board, C-, I- and R-brick (ColdFire)";
    mc->init = l1_board_init;
    mc->reset = l1_board_reset;
    mc->default_cpu_type = M68K_CPU_TYPE_NAME("m5206");
    mc->default_ram_id = "sgi-l1-board.ram";
    mc->default_ram_size = RAM_SIZE_FULL;
    mc->no_parallel = 1;
    mc->no_floppy = 1;
    mc->no_cdrom = 1;

    object_class_property_add_str(oc, "brick-type", l1_board_get_brick_type,
                                  l1_board_set_brick_type);
    object_class_property_set_description(oc, "brick-type",
        "Brick whose identity EEPROMs the two-wire bus carries: cbrick or "
        "ibrick; none if unset");
    object_class_property_add_str(oc, "node-board-name",
                                  l1_board_get_node_board_name,
                                  l1_board_set_node_board_name);
    object_class_property_add_str(oc, "node-board-part",
                                  l1_board_get_node_board_part,
                                  l1_board_set_node_board_part);
    object_class_property_add_str(oc, "node-board-revision",
                                  l1_board_get_node_board_revision,
                                  l1_board_set_node_board_revision);
    object_class_property_set_description(oc, "node-board-name",
        "C-brick node board name, as the behavioural L1 takes it");
    object_class_property_set_description(oc, "node-board-part",
        "C-brick node board part number, as the behavioural L1 takes it");
    object_class_property_set_description(oc, "node-board-revision",
        "C-brick node board revision, as the behavioural L1 takes it");
    object_class_property_add_bool(oc, "board-peers",
                                   l1_board_get_board_peers,
                                   l1_board_set_board_peers);
    object_class_property_set_description(oc, "board-peers",
        "Fit the brick's expanders and monitors on the two-wire bus; for the "
        "C-brick also its bus select and the management USB controller's "
        "registers; needs brick-type=cbrick or ibrick");
    object_class_property_add_str(oc, "settings", l1_board_get_settings,
                                  l1_board_set_settings);
    object_class_property_set_description(oc, "settings",
        "File of 2048 bytes to start the clock RAM with, as "
        "sgi_l1_settings_image() writes it; the clock registers are not set");
    object_class_property_add_str(oc, "system-serial",
                                  l1_board_get_system_serial,
                                  l1_board_set_system_serial);
    object_class_property_set_description(oc, "system-serial",
        "System serial, a letter and seven digits, to start the clock RAM with a "
        "default settings window that carries it; excludes settings");
    object_class_property_add_str(oc, "signals", l1_board_get_signals,
                                  l1_board_set_signals);
    object_class_property_set_description(oc, "signals",
        "Id of a socket chardev that carries the node's power, reset hold, "
        "soft reset and NMI lines to the machine; needs board-peers");
    sgi_board_identity_class_add_properties(
        oc, offsetof(L1BoardMachine, identity), NULL);
    sgi_board_mac_class_add_property(
        oc, offsetof(L1BoardMachine, mac),
        "Station address, as the machines take it; an I-brick board's logic "
        "board carries the address the machine's NIC for it has, derived "
        "from the emu-id unless this gives it");
}

static const TypeInfo l1_board_machine_info = {
    .name          = TYPE_L1_BOARD_MACHINE,
    .parent        = TYPE_MACHINE,
    .instance_size = sizeof(L1BoardMachine),
    .instance_init = l1_board_instance_init,
    .class_init    = l1_board_class_init,
};

static void l1_board_register_types(void)
{
    type_register_static(&l1_board_machine_info);
}

type_init(l1_board_register_types)

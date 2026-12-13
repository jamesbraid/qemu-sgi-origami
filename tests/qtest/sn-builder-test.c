/*
 * The format-2 builder (sn-machine.c): the command-line contract every
 * product shares: -numa refused, an unsupported -smp or -m population
 * rejected, and a topology belonging to a different product refused;
 * checked against the real Origin 200, Origin 200 (dual), Origin 2000 and
 * Origin 2000 (one-node) machines, whose every accepted population is also
 * checked to build. The console field test drives
 * tests/qtest/sn-builder-fault-test.c's sn-builder-console-test machine, a
 * real two-node build.
 *
 * The one-memory-transaction cases count flat-view renders before the
 * first reset, so a builder that commits per device again fails here. The
 * reset-renders cases count them during a system reset, so a reset path
 * that commits per region again fails too.
 *
 * The named structural faults sgi_machine_validate_topology used to reject
 * here (a minimal two-node fixture topology fed straight to that validator)
 * are gone along with it: hw/mips/sgi/sn-machine.c now trusts the compiled
 * descriptor, and tests/unit/test-sn-model.c checks those invariants once
 * instead.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "qemu/osdep.h"
#include <poll.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include "qemu/bswap.h"
#include "qemu/units.h"
#include "qemu/timer.h"
#include "hw/core/clock.h"
#include "hw/pci/pci_regs.h"
#include "libqtest.h"
#include "memtx.h"
#include "qobject/qdict.h"
#include "qobject/qlist.h"
#include "qobject/qnum.h"
#include "qobject/qstring.h"
#include "sgi-test.h"
#include "sgi-migrate.h"
#include "sgi-l1-test.h"
#include "sgi-l1-l2-stub.h"
#include "sgi-launch.h"

static char *qom_get_str(QTestState *qts, const char *path, const char *prop)
{
    QDict *r = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                         "{'path': %s, 'property': %s}}", path, prop);
    char *value = g_strdup(qdict_get_str(r, "return"));

    qobject_unref(r);
    return value;
}

static uint64_t qom_get_uint(QTestState *qts, const char *path,
                             const char *prop)
{
    QDict *r = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                         "{'path': %s, 'property': %s}}", path, prop);
    uint64_t value = qdict_get_uint(r, "return");

    qobject_unref(r);
    return value;
}

static int64_t qom_get_int(QTestState *qts, const char *path,
                           const char *prop)
{
    QDict *r = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                         "{'path': %s, 'property': %s}}", path, prop);
    int64_t value = qdict_get_int(r, "return");

    qobject_unref(r);
    return value;
}

/* The firmware revision an L1 reports for request 0x0005; -1 for none. */
static void assert_l1_revision(QTestState *qts, const char *path,
                               int64_t major, int64_t minor, int64_t patch)
{
    g_assert_cmpint(qom_get_int(qts, path, "revision-major"), ==, major);
    g_assert_cmpint(qom_get_int(qts, path, "revision-minor"), ==, minor);
    g_assert_cmpint(qom_get_int(qts, path, "revision-patch"), ==, patch);
}

static bool qom_get_bool(QTestState *qts, const char *path,
                         const char *prop)
{
    QDict *r = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                         "{'path': %s, 'property': %s}}", path, prop);
    bool value = qdict_get_bool(r, "return");

    qobject_unref(r);
    return value;
}

/*
 * How long a refused launch may take to exit. A QEMU that wrongly accepts
 * the arguments runs the guest instead, so without a bound this would
 * wait for the whole test's timeout rather than fail by name.
 */
#define REJECT_TIMEOUT_US (60 * G_USEC_PER_SEC)

typedef struct {
    const char *const *args;
    const char *message;
    const char *label;
} RejectSpec;

#define REJECT_BATCH_MAX_JOBS 12

static void assert_qemu_rejects_batch(const RejectSpec *specs, size_t count)
{
    typedef struct {
        GPid pid;
        int err_fd;
        GString *err;
        gint64 deadline;
        const RejectSpec *spec;
    } RejectSlot;

    size_t max_jobs = CLAMP((size_t)g_get_num_processors(), 2,
                            REJECT_BATCH_MAX_JOBS);
    size_t slot_cap = MIN(count, max_jobs);
    g_autofree RejectSlot *slots = g_new0(RejectSlot, slot_cap);
    g_autofree struct pollfd *pfds = g_new0(struct pollfd, slot_cap);
    size_t next = 0;
    size_t active = 0;

    if (count == 0) {
        return;
    }

    while (next < count || active > 0) {
        while (next < count && active < slot_cap) {
            size_t s = 0;
            g_autoptr(GError) error = NULL;

            while (slots[s].spec != NULL) {
                s++;
            }
            g_assert_true(g_spawn_async_with_pipes(
                NULL, (char **)specs[next].args, NULL,
                G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_STDOUT_TO_DEV_NULL,
                SGI_NO_CORE, NULL, &slots[s].pid, NULL, NULL,
                &slots[s].err_fd, &error));
            g_assert_no_error(error);
            slots[s].err = g_string_new(NULL);
            slots[s].deadline = g_get_monotonic_time() + REJECT_TIMEOUT_US;
            slots[s].spec = &specs[next];
            next++;
            active++;
        }

        gint64 now = g_get_monotonic_time();
        gint64 min_left = REJECT_TIMEOUT_US;
        size_t nfds = 0;
        size_t slot_map[REJECT_BATCH_MAX_JOBS];

        for (size_t s = 0; s < slot_cap; s++) {
            gint64 left;

            if (!slots[s].spec) {
                continue;
            }
            left = slots[s].deadline - now;
            if (left <= 0) {
                for (size_t k = 0; k < slot_cap; k++) {
                    if (slots[k].spec) {
                        kill(slots[k].pid, SIGKILL);
                        waitpid(slots[k].pid, NULL, 0);
                        close(slots[k].err_fd);
                    }
                }
                g_test_message("QEMU accepted %s (%s); stderr so far: %s",
                               slots[s].spec->args[0],
                               slots[s].spec->label ? slots[s].spec->label : "",
                               slots[s].err->str);
                g_assert_not_reached();
            }
            if (left < min_left) {
                min_left = left;
            }
            pfds[nfds].fd = slots[s].err_fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            slot_map[nfds++] = s;
        }

        if (poll(pfds, nfds, (int)(min_left / 1000 + 1)) <= 0) {
            continue;
        }

        for (size_t p = 0; p < nfds; p++) {
            size_t s = slot_map[p];
            char buf[512];
            ssize_t n;

            if (!(pfds[p].revents & (POLLIN | POLLHUP | POLLERR))) {
                continue;
            }
            n = read(slots[s].err_fd, buf, sizeof(buf));
            if (n > 0) {
                g_string_append_len(slots[s].err, buf, n);
                continue;
            }

            int wait_status = 0;
            close(slots[s].err_fd);
            g_assert_cmpint(waitpid(slots[s].pid, &wait_status, 0), ==,
                            slots[s].pid);
            g_assert_false(g_spawn_check_exit_status(wait_status, NULL));
            /*
             * Require a reported error and normal failure exit, not SIGABRT or
             * SIGSEGV; WIFSIGNALED distinguishes signals from nonzero status.
             */
            g_assert_false(WIFSIGNALED(wait_status));
            if (!strstr(slots[s].err->str, slots[s].spec->message)) {
                g_autofree char *command =
                    g_strjoinv(" ", (char **)slots[s].spec->args);

                g_printerr("QEMU refusal mismatch%s%s\ncommand: %s\n"
                           "expected stderr substring: %s\nactual stderr: %s\n",
                           slots[s].spec->label ? " (" : "",
                           slots[s].spec->label ? slots[s].spec->label : "",
                           command, slots[s].spec->message, slots[s].err->str);
            }
            g_assert_nonnull(strstr(slots[s].err->str, slots[s].spec->message));
            g_string_free(slots[s].err, true);
            slots[s].spec = NULL;
            active--;
        }
    }
}

static void assert_qemu_rejects(const char *const args[], const char *message)
{
    RejectSpec spec = { .args = args, .message = message };

    assert_qemu_rejects_batch(&spec, 1);
}

static char *create_sized_temp_file(const char *template, off_t size)
{
    g_autoptr(GError) error = NULL;
    char *path = NULL;
    int fd = g_file_open_tmp(template, &path, &error);

    g_assert_no_error(error);
    g_assert_cmpint(ftruncate(fd, size), ==, 0);
    g_assert_cmpint(close(fd), ==, 0);
    return path;
}

#define SHARED_BLANK_CAP 8

typedef struct {
    off_t size;
    char *path;
} SharedBlankFile;

static SharedBlankFile shared_blank_files[SHARED_BLANK_CAP];
static size_t shared_blank_count;

/* Reuse one zeroed backing file per size so pooled argvs match across tests. */
static const char *shared_blank_file(off_t size)
{
    for (size_t i = 0; i < shared_blank_count; i++) {
        if (shared_blank_files[i].size == size) {
            return shared_blank_files[i].path;
        }
    }
    g_assert_cmpuint(shared_blank_count, <, SHARED_BLANK_CAP);
    shared_blank_files[shared_blank_count].size = size;
    shared_blank_files[shared_blank_count].path =
        create_sized_temp_file("sn-builder-shared-blank-XXXXXX.bin", size);
    return shared_blank_files[shared_blank_count++].path;
}

#define RO_POOL_CAP 12
#define RESET_POOL_CAP 4

typedef struct {
    char *args;
    QTestState *qts;
    uint64_t tick;
} QTestPoolEntry;

static QTestPoolEntry ro_pool[RO_POOL_CAP];
static QTestPoolEntry reset_pool[RESET_POOL_CAP];
static uint64_t pool_tick;

static QTestState *pool_acquire(QTestPoolEntry *pool, size_t cap,
                                bool reset_on_hit, const char *args)
{
    size_t victim = 0;

    for (size_t i = 0; i < cap; i++) {
        if (pool[i].args && g_str_equal(pool[i].args, args)) {
            pool[i].tick = ++pool_tick;
            if (reset_on_hit) {
                qtest_system_reset(pool[i].qts);
            }
            return pool[i].qts;
        }
        if (!pool[i].args) {
            victim = i;
        } else if (pool[victim].args && pool[i].tick < pool[victim].tick) {
            victim = i;
        }
    }
    if (pool[victim].qts) {
        qtest_quit(pool[victim].qts);
        g_free(pool[victim].args);
    }
    pool[victim].qts = qtest_init(args);
    pool[victim].args = g_strdup(args);
    pool[victim].tick = ++pool_tick;
    return pool[victim].qts;
}

static QTestState * G_GNUC_PRINTF(1, 2)
ro_pool_getf(const char *fmt, ...)
{
    va_list ap;
    g_autofree char *args = NULL;

    va_start(ap, fmt);
    args = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    return pool_acquire(ro_pool, RO_POOL_CAP, false, args);
}

static QTestState * G_GNUC_PRINTF(1, 2)
reset_pool_getf(const char *fmt, ...)
{
    va_list ap;
    g_autofree char *args = NULL;

    va_start(ap, fmt);
    args = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    return pool_acquire(reset_pool, RESET_POOL_CAP, true, args);
}

static void qtest_pools_cleanup(void)
{
    for (size_t i = 0; i < RO_POOL_CAP; i++) {
        if (ro_pool[i].qts) {
            qtest_quit(ro_pool[i].qts);
            g_free(ro_pool[i].args);
            ro_pool[i].qts = NULL;
            ro_pool[i].args = NULL;
        }
    }
    for (size_t i = 0; i < RESET_POOL_CAP; i++) {
        if (reset_pool[i].qts) {
            qtest_quit(reset_pool[i].qts);
            g_free(reset_pool[i].args);
            reset_pool[i].qts = NULL;
            reset_pool[i].args = NULL;
        }
    }
    for (size_t i = 0; i < shared_blank_count; i++) {
        g_unlink(shared_blank_files[i].path);
        g_free(shared_blank_files[i].path);
    }
    shared_blank_count = 0;
}

/*
 * Read a named QOM child's type, or NULL if absent, to distinguish
 * board classes even when their properties match.
 */
static char *qom_child_type(QTestState *qts, const char *parent,
                            const char *child)
{
    QDict *response = qtest_qmp(qts, "{ 'execute': 'qom-list',"
                                     " 'arguments': { 'path': %s } }",
                                     parent);
    QList *children;
    const QListEntry *entry;
    char *found = NULL;

    g_assert_true(qdict_haskey(response, "return"));
    children = qdict_get_qlist(response, "return");
    for (entry = qlist_first(children); entry; entry = qlist_next(entry)) {
        QDict *item = qobject_to(QDict, qlist_entry_obj(entry));
        const char *type = qdict_get_try_str(item, "type");

        if (type && g_str_has_prefix(type, "child<") &&
            g_str_equal(qdict_get_str(item, "name"), child)) {
            found = g_strndup(type + strlen("child<"),
                              strlen(type) - strlen("child<") - 1);
        }
    }

    qobject_unref(response);
    return found;
}

/*
 * An empty XIO slot's own Crossbow port, the fabric a board given one
 * outright names: the packet ingress of that slot's widget on its
 * Crossbow. Origin 2000 IO4 is Crossbow 0 widget 11, IO7 Crossbow 1
 * widget 14 and IO9 Crossbow 1 widget 15.
 */
#define SLOT_PORT(crossbow, widget) \
    "/machine/crossbow" #crossbow "/sgi-xbow.widget" #widget \
    ".ingress.packet[0]"

/*
 * A Crossbow's own uint property, the same way sn0-origin2000-xtalk-
 * owner-test.c's assert_crossbow() reads one: used here to confirm a late
 * `-device` board attaching through an empty slot's fabric proxy leaves the
 * Crossbow's own count of populated widgets untouched.
 */
static uint64_t crossbow_uint(QTestState *qts, const char *crossbow,
                              const char *property)
{
    g_autofree char *path = g_strdup_printf("/machine/%s", crossbow);
    g_autoptr(QDict) response = qtest_qmp(qts,
        "{'execute': 'qom-get', 'arguments': {'path': %s,"
        "'property': %s}}", path, property);

    g_assert_false(qdict_haskey(response, "error"));
    return qdict_get_int(response, "return");
}

/*
 * Whether typename's own class (device-list-properties always walks its
 * parents) declares a qdev property named prop, checked with no instance
 * of either class ever attached, to prove two board classes share a property
 * by name and not merely by coincidence at one particular attachment.
 */
static bool device_class_has_property(QTestState *qts, const char *typename,
                                      const char *prop)
{
    QDict *response = qtest_qmp(qts, "{ 'execute': 'device-list-properties',"
                                     " 'arguments': { 'typename': %s } }",
                                     typename);
    QList *properties;
    const QListEntry *entry;
    bool found = false;

    g_assert_true(qdict_haskey(response, "return"));
    properties = qdict_get_qlist(response, "return");
    for (entry = qlist_first(properties); entry; entry = qlist_next(entry)) {
        QDict *item = qobject_to(QDict, qlist_entry_obj(entry));

        if (g_str_equal(qdict_get_str(item, "name"), prop)) {
            found = true;
            break;
        }
    }
    qobject_unref(response);
    return found;
}

static void test_numa_refused(const void *data)
{
    const char *args[] = {
        qtest_qemu_binary(NULL), "-M", "origin200", "-m", "64M",
        "-object", "memory-backend-ram,id=ram0,size=64M",
        "-numa", "node,nodeid=0,memdev=ram0",
        "-display", "none", NULL
    };

    assert_qemu_rejects(args, "origin200: -numa is refused");
}

/*
 * sgi-pci-expansion (board-pci-expansion.c) is user-creatable: a `-device`
 * board placed by widget number, as here, names its own "fabric" (a
 * board placed by slot name gets its slot's from the machine, see
 * test_pci_expansion_attaches_at_a_named_slot) -- so a bare
 * `-device sgi-pci-expansion,module=1,slot=9`
 * reaches past qdev's pluggable-device check and refuses for a later,
 * different reason: the same missing-fabric error build_widget() reports
 * from the machine builder or the board-test fixture. -device is
 * processed after sgi_machine_init, so this still needs a -bios that
 * clears the stock-PROM requirement, the same blank flash
 * write_config_block_fixture's sibling in sn0-address-map-test.c uses for
 * the same reason.
 */
static void test_pci_expansion_requires_fabric(const void *data)
{
    const char *args[] = {
        qtest_qemu_binary(NULL), "-M", "origin2000", "-m", "256M",
        "-bios", shared_blank_file(0x100000),
        "-device", "sgi-pci-expansion,module=1,slot=9",
        "-display", "none", NULL
    };

    assert_qemu_rejects(args, "sgi-pci-expansion requires the fabric its "
                        "interrupt packets travel");
}

/*
 * sgi-pci-expansion and sgi-xio-baseio are the two -device-creatable XIO
 * board classes (board-pci-expansion.c, xio-baseio.c); sgi-xio-board
 * (xio-board.c) is their shared, non-instantiable base, which owns
 * "module" and "slot". Each subclass repeats "fabric" by name and type
 * itself -- its own internal Bridge needs the link typed on its own
 * class, not the base -- rather than one board's -device surface
 * differing from the other's for what is otherwise the same attach step.
 */
static void test_expansion_boards_share_the_attach_contract(const void *data)
{
    static const char * const shared_properties[] = {
        "module", "slot", "fabric",
    };
    static const char * const board_classes[] = {
        "sgi-pci-expansion", "sgi-xio-baseio",
    };
    QTestState *qts = ro_pool_getf("-M origin2000 -m 256M -display none");
    size_t i, j;

    for (i = 0; i < ARRAY_SIZE(board_classes); i++) {
        for (j = 0; j < ARRAY_SIZE(shared_properties); j++) {
            g_assert_true(device_class_has_property(qts, board_classes[i],
                                                     shared_properties[j]));
        }
    }
}

/*
 * A `-device` board names the empty XIO slot it plugs into, and the
 * machine hands it that slot's fabric proxy (TYPE_SGI_XIO_SLOTS,
 * xio-board.h): the board takes the slot's module and widget, and
 * sgi_xio_board_reparent() (xio-board.c) lands it under that module. On
 * the default origin2000 topology IO4 is crossbow0's widget 11.
 *
 * crossbow0's own startup-links-alive (sn0-origin2000-xtalk-owner-test.c:
 * 0x0700, its onboard BaseIO and two host nodes) stays exactly
 * that after this board attaches. sgi_machine_done() does bring the
 * slot's widget alive and register it as an inbound destination once a
 * board claims it (sgi_xbow_attach_endpoint_live() then
 * sgi_xbow_mark_widget_alive(), see board-pci-expansion.c's header
 * comment), but through the Crossbow's runtime link state, not by
 * rewriting its configured "startup-links-alive" -- the declared boot
 * health a reset restores.
 */
static void test_pci_expansion_attaches_at_a_named_slot(const void *data)
{
    QTestState *qts = ro_pool_getf(
        "-M origin2000 -m 256M -display none -device sgi-pci-expansion,slot=io4");
    g_autofree char *type = qom_child_type(qts, "/machine/module0", "io4");

    g_assert_cmpstr(type, ==, "sgi-pci-expansion");
    g_assert_cmphex(crossbow_uint(qts, "crossbow0", "startup-links-alive"), ==,
                    UINT64_C(0x0700));
}

/* Runs QEMU with one -device and checks it refuses with @message. */
static void assert_device_refused(const char *device, const char *message)
{
    const char *args[] = {
        qtest_qemu_binary(NULL), "-M", "origin2000", "-m", "256M",
        "-bios", shared_blank_file(0x100000),
        "-device", device, "-display", "none", NULL
    };

    assert_qemu_rejects(args, message);
}

static void assert_devices_refused_batch(const char *const *devices,
                                         const char *const *messages,
                                         size_t count)
{
    const char *bios = shared_blank_file(0x100000);
    g_autofree RejectSpec *specs = g_new0(RejectSpec, count);
    g_autofree const char ***argvs = g_new0(const char **, count);

    for (size_t i = 0; i < count; i++) {
        const char **argv = g_new0(const char *, 12);
        argv[0] = qtest_qemu_binary(NULL);
        argv[1] = "-M";
        argv[2] = "origin2000";
        argv[3] = "-m";
        argv[4] = "256M";
        argv[5] = "-bios";
        argv[6] = bios;
        argv[7] = "-device";
        argv[8] = devices[i];
        argv[9] = "-display";
        argv[10] = "none";
        argvs[i] = argv;
        specs[i].args = argv;
        specs[i].message = messages[i];
        specs[i].label = devices[i];
    }
    assert_qemu_rejects_batch(specs, count);
    for (size_t i = 0; i < count; i++) {
        g_free(argvs[i]);
    }
}

/*
 * A BaseIO sits in IO1. Fitted by slot name it takes no other slot, even
 * one whose widget, F, is IO1 on the Onyx2 deskside; placed by widget,
 * the plain BaseIO still refuses that widget, which only a BaseIO-G on a
 * deskside occupies.
 */
static void test_xio_baseio_fits_only_io1(const void *data)
{
    static const char *const devices[] = {
        "sgi-xio-baseio,preset=io6g,slot=io9",
        "sgi-xio-baseio,preset=io6,module=0,slot=15,fabric=" SLOT_PORT(1, 15),
    };
    static const char *const messages[] = {
        "sgi-xio-baseio preset 'io6g' fits only XIO slot io1, not io9",
        "sgi-xio-baseio preset 'io6' cannot sit at XIO widget 15",
    };

    assert_devices_refused_batch(devices, messages, ARRAY_SIZE(devices));
}

/*
 * A slot name the topology does not have, one its own board fills, a
 * module the slot is not in, and a second board in a claimed slot are
 * each refused by name, rather than landing the board somewhere else.
 */
static void test_named_slot_refusals(const void *data)
{
    static const char *const devices[] = {
        "sgi-pci-expansion,slot=io13",
        "sgi-pci-expansion,slot=io1",
        "sgi-pci-expansion,slot=io4,module=1",
    };
    static const char *const messages[] = {
        "topology 'origin2000-rack' has no empty XIO slot io13",
        "XIO slot io1 of topology 'origin2000-rack' already holds the "
        "topology's own board",
        "XIO slot io4 of topology 'origin2000-rack' is in module 0, not "
        "module 1",
    };

    assert_devices_refused_batch(devices, messages, ARRAY_SIZE(devices));
}

/* Two -device boards on a blank-PROM origin2000 are refused with @message. */
static void assert_device_pair_refused(const char *first, const char *second,
                                       const char *message)
{
    const char *args[] = {
        qtest_qemu_binary(NULL), "-M", "origin2000", "-m", "256M",
        "-bios", shared_blank_file(0x100000),
        "-device", first, "-device", second, "-display", "none", NULL
    };

    assert_qemu_rejects(args, message);
}

/*
 * A board's id names it and its PCI bus, so a second device may not take
 * one a board already holds, whether the board's own slot name or an id
 * given outright; qdev alone would not notice once the board has moved
 * under its module.
 */
static void test_board_ids_are_unique(const void *data)
{
    const char *bios = shared_blank_file(0x100000);
    const char *a0[] = {
        qtest_qemu_binary(NULL), "-M", "origin2000", "-m", "256M",
        "-bios", bios,
        "-device", "sgi-xio-baseio,preset=menet,slot=io5",
        "-device", "sgi-xio-baseio,preset=menet,slot=io4,id=io5",
        "-display", "none", NULL
    };
    const char *a1[] = {
        qtest_qemu_binary(NULL), "-M", "origin2000", "-m", "256M",
        "-bios", bios,
        "-device", "sgi-xio-baseio,preset=menet,slot=io4,id=io5",
        "-device", "sgi-xio-baseio,preset=menet,slot=io5",
        "-display", "none", NULL
    };
    const RejectSpec specs[] = {
        { a0, "a device with id 'io5' already exists", "io5-then-id" },
        { a1, "a device with id 'io5' already exists", "id-then-io5" },
    };

    assert_qemu_rejects_batch(specs, ARRAY_SIZE(specs));
}

/*
 * A module's two Crossbows number their widgets alike: IO5 is Crossbow 0
 * widget 14 and IO7 Crossbow 1 widget 14. Both take a board, each on its
 * own fabric, and the two read different one-wire serials; a second
 * board on either one's fabric is still refused.
 */
static void test_boards_on_two_crossbows(const void *data)
{
    QTestState *qts = qtest_init(
        "-M origin2000 -display none "
        "-device sgi-xio-baseio,preset=menet,slot=io5 "
        "-device sgi-xio-baseio,preset=menet,slot=io7");

    g_assert_cmphex(qom_get_uint(qts, "/machine/module0/io5",
                                 "onewire-serial"), !=,
                    qom_get_uint(qts, "/machine/module0/io7",
                                 "onewire-serial"));
    g_assert_cmphex(qom_get_uint(qts, "/machine/module0/io5",
                                 "ioc3-onewire-serial"), !=,
                    qom_get_uint(qts, "/machine/module0/io7",
                                 "ioc3-onewire-serial"));
    qtest_quit(qts);

    assert_device_pair_refused(
        "sgi-xio-baseio,preset=menet,slot=io7",
        "sgi-pci-expansion,module=0,slot=14,fabric=" SLOT_PORT(1, 14),
        "XIO slot io7 already holds a board");
}

/*
 * The same two positions reached by widget number, each board handed its
 * slot's fabric outright and given no id: both are widget 14 of module 0,
 * so each takes its name from the slot its fabric resolves to rather than
 * from the widget, which would name both slot14.
 */
static void test_widget_boards_on_two_crossbows(const void *data)
{
    QTestState *qts = qtest_init(
        "-M origin2000 -display none "
        "-device sgi-pci-expansion,module=0,slot=14,"
        "fabric=" SLOT_PORT(0, 14) " "
        "-device sgi-pci-expansion,module=0,slot=14,"
        "fabric=" SLOT_PORT(1, 14));
    g_autofree char *io5 = qom_child_type(qts, "/machine/module0", "io5");
    g_autofree char *io7 = qom_child_type(qts, "/machine/module0", "io7");

    g_assert_cmpstr(io5, ==, "sgi-pci-expansion");
    g_assert_cmpstr(io7, ==, "sgi-pci-expansion");
    qtest_quit(qts);

    /* A board that already took the slot's name as its id keeps it. */
    assert_device_pair_refused(
        "sgi-xio-baseio,preset=menet,slot=io5,id=io7",
        "sgi-pci-expansion,module=0,slot=14,fabric=" SLOT_PORT(1, 14),
        "module 0 already holds a device named 'io7'");
}

static void test_named_slot_takes_one_board(const void *data)
{
    const char *args[] = {
        qtest_qemu_binary(NULL), "-M", "origin2000", "-m", "256M",
        "-bios", shared_blank_file(0x100000),
        "-device", "sgi-pci-expansion,slot=io4",
        "-device", "sgi-pci-expansion,slot=io4,pci-bus-name=second",
        "-display", "none", NULL
    };

    assert_qemu_rejects(args, "XIO slot io4 already holds a board");
}

/*
 * A board given a slot's fabric outright, as a fixture does, must name
 * that slot's own module and widget: the board no longer lands on the
 * fabric's widget while claiming another. It is then known by that
 * slot's name.
 */
static void test_explicit_fabric_must_match_its_slot(const void *data)
{
    QTestState *qts;

    assert_device_refused("sgi-pci-expansion,module=0,slot=12,"
                          "fabric=" SLOT_PORT(0, 11),
                          "fabric of XIO slot io4 is module 0 widget 11, "
                          "not the module 0 widget 12 the board names");
    qts = qtest_init("-M origin2000 -display none -device "
                     "sgi-pci-expansion,module=0,slot=11,"
                     "fabric=" SLOT_PORT(0, 11));
    g_assert_cmpstr(qom_child_type(qts, "/machine/module0", "io4"), ==,
                    "sgi-pci-expansion");
    qtest_quit(qts);
}

/*
 * The Hub's own real XIO decode, confirmed against a real widget by
 * sn0-origin2000-xtalk-owner-test.c's assert_owner(): a physical read at
 * SPACE_IO plus a widget's small-window stride plus a register's own
 * offset reaches that widget's real chip registers through the real
 * Crossbow. Reused here read-only, on the machine's own onboard BaseIO
 * (XIO widget 8, the io6 preset's own xio_widgets), to observe whatever
 * the board fitted at IO4 below actually delivers to it.
 */
#define SMALL_WINDOW_SIZE       UINT64_C(0x1000000)
#define SMALL_WINDOW(widget)    (SPACE_IO + \
                                 (uint64_t)(widget) * SMALL_WINDOW_SIZE)
#define REG_DATA                4
#define BASEIO_WIDGET           8

/*
 * The spare board's own Bridge, driven the same way sn0-bridge-widget-
 * test.c's card_start()/card_transfer() drive a bare one. The board is now
 * addressable through crossbow0's own small window for its widget (see
 * test_pci_expansion_is_inbound_addressable below), but this outbound test
 * keeps to a scratch physical base of its own via qtest_sysbus_mmio_map(),
 * exercising the board's outbound path without leaning on the inbound one;
 * the base sits well clear of every address a real origin2000 topology ever
 * composes.
 */
#define SPARE_BASE              UINT64_C(0xf0000000000)
#define SPARE_REG(offset)       (SPARE_BASE + (offset) + REG_DATA)
#define SPARE_BRIDGE            "/machine/module0/io4/bridge"
#define SENTINEL                0xa5

/*
 * BaseIO's own read response buffer registers (hw/pci-host/sgi-bridge.c,
 * BRIDGE_RRB_EVEN): plain 32-bit storage with a full writable mask and no
 * side effect, unlike an interrupt-host address register, whose writable
 * bits cover only part of the word and would silently drop the rest of
 * whatever pattern a transfer carries.
 */
#define BASEIO_RRB_EVEN         0x280

/*
 * The card this board's own Bridge masters, driven exactly the way
 * sn0-bridge-widget-test.c's card_start()/card_transfer() drive one against
 * a bare Bridge: its config space and window 0 sit at their bare offsets,
 * neither being a chip register with the +REG_DATA skew.
 */
#define SPARE_CFG0(slot)        (SPARE_BASE + 0x020000 + (slot) * 0x1000)
#define SPARE_WINDOW0           (SPARE_BASE + 0x200000)
#define SPARE_DEVICE(n)         (0x200 + 8 * (n))
#define DEV_SWAP_TRANSLATED     (1u << 20)
#define DEV_SWAP_DIRECT         (1u << 19)
#define CARD_SLOT               0
#define CARD_MMIO               0x01000000u
#define PCI_COMMAND_MEMORY_MASTER 0x0006
#define DMA_REG_ADDRESS         0x00
#define DMA_REG_LENGTH          0x04
#define DMA_REG_SEED            0x08
#define DMA_REG_GO              0x0c
#define DMA_REG_ADDRESS_HI      0x18

/*
 * The 64-bit-direct route's own destination: bits 63:60 of a bus-mastered
 * PCI address name a widget (sgi_bridge_translate_common(),
 * hw/pci-host/sgi-bridge.c) and the low 48 bits pass straight through to
 * sgi_bridge_compose_xio() -- the same composer sgi_bridge_send_
 * interrupt() uses, so a widget's own decode of the result cannot tell
 * the two delivery mechanisms apart. A Bridge maps its widget registers at
 * offset 0 and again at bit 47 of that low half (the packet_io and
 * packet_io_view aliases of sgi_bridge_realize()), and REG_DATA is
 * the same +4 skew every read in this file adds at the point of access; here
 * it has to be baked into the destination address itself, since a DMA
 * transfer has no separate access-time step once under way.
 */
#define DEST_WIDGET_SHIFT       60
#define DEST_PACKET_IO          (UINT64_C(1) << 47)
#define DEST_OFFSET             (BASEIO_RRB_EVEN + REG_DATA)
#define DEST_PCI_ADDRESS        (((uint64_t)BASEIO_WIDGET << \
                                DEST_WIDGET_SHIFT) | DEST_PACKET_IO | \
                                DEST_OFFSET)
#define DEST_SEED               0x10

/*
 * Give the card its registers and let it master the bus, the same way
 * sn0-bridge-widget-test.c's card_start() does for a bare Bridge. Both
 * byte-lane bits are set so a transfer carries the bytes it was given: what
 * this test reads is the address, not the order.
 */
static void spare_card_start(QTestState *qts)
{
    qtest_writel(qts, SPARE_CFG0(CARD_SLOT) + PCI_BAR0, CARD_MMIO);
    qtest_writel(qts, SPARE_CFG0(CARD_SLOT) + PCI_COMMAND,
                PCI_COMMAND_MEMORY_MASTER);
    qtest_writel(qts, SPARE_REG(SPARE_DEVICE(CARD_SLOT)),
                DEV_SWAP_TRANSLATED | DEV_SWAP_DIRECT | DEV_MEMORY_SPACE |
                (CARD_MMIO >> 20));
}

static void spare_card_transfer(QTestState *qts, uint64_t pci_addr,
                                uint32_t length, uint32_t seed)
{
    qtest_writel(qts, SPARE_WINDOW0 + DMA_REG_ADDRESS, (uint32_t)pci_addr);
    qtest_writel(qts, SPARE_WINDOW0 + DMA_REG_ADDRESS_HI, pci_addr >> 32);
    qtest_writel(qts, SPARE_WINDOW0 + DMA_REG_LENGTH, length);
    qtest_writel(qts, SPARE_WINDOW0 + DMA_REG_SEED, seed);
    qtest_writel(qts, SPARE_WINDOW0 + DMA_REG_GO, 1);
}

static void assert_spare_landed(QTestState *qts, uint64_t at, uint32_t seed)
{
    uint8_t seen[sizeof(uint32_t)];
    unsigned int i;

    qtest_memread(qts, at, seen, sizeof(seen));
    for (i = 0; i < sizeof(seen); i++) {
        g_assert_cmpuint(seen[i], ==, (uint8_t)(seed + i));
    }
}

/*
 * The through-fabric half of the same attach: a spare board's own Bridge
 * masters a real PCI DMA transfer from its own attached card, through the
 * proxy sgi_machine_done() finishes, to BaseIO. BaseIO is alive at boot
 * and shares the fabric. The board's header comment
 * (board-pci-expansion.c) says outbound transfers can reach it. The
 * transfer takes the 64-bit-direct
 * route sn0-bridge-widget-test.c's own WIDE_WIDGET route exercises against a
 * bare fixture; here the widget field names the real BaseIO widget and the
 * destination is one of its own chip registers. BASEIO_RRB_EVEN has no side
 * effect of its own, so a value observed there can only have arrived as the
 * transfer spare_card_transfer() below sends; nothing else in this test or
 * in either board's own realize ever touches it.
 *
 * sgi_xbow_sync_routes() disables a port's entire ingress/packet_ingress
 * region whenever that port's own sgi_xbow_alive() is false, always true
 * for the empty slot's widget this board claims (IO4, crossbow0's widget
 * 11, outside its startup-links-alive of 0x0700) -- this board's own
 * outbound transfers have nowhere live to
 * originate from until something marks that widget alive without also
 * counting it as one of the Crossbow's own onboard links.
 */
static void test_pci_expansion_delivers_through_spare_fabric(const void *data)
{
    QTestState *qts = qtest_init(
        "-M origin2000 -display none -device sgi-pci-expansion,"
        "slot=io4 "
        "-device sgi-bridge-dma-test,bus=io4.0,addr=0");
    uint64_t dest = SMALL_WINDOW(BASEIO_WIDGET) + BASEIO_RRB_EVEN;

    qtest_sysbus_mmio_map(qts, SPARE_BRIDGE, 0, SPARE_BASE);

    /* A known value proves the read/write path itself, not just a zero. */
    qtest_writel(qts, dest + REG_DATA, SENTINEL);
    g_assert_cmphex(qtest_readl(qts, dest + REG_DATA), ==, SENTINEL);

    spare_card_start(qts);

    /* Nothing has been sent yet: still the sentinel, not the transfer. */
    g_assert_cmphex(qtest_readl(qts, dest + REG_DATA), ==, SENTINEL);

    spare_card_transfer(qts, DEST_PCI_ADDRESS, sizeof(uint32_t), DEST_SEED);
    assert_spare_landed(qts, dest + REG_DATA, DEST_SEED);

    /* A Bridge ignores XIO bit 47: the same register answers without it. */
    spare_card_transfer(qts, DEST_PCI_ADDRESS & ~DEST_PACKET_IO,
                        sizeof(uint32_t), DEST_SEED + 0x40);
    assert_spare_landed(qts, dest + REG_DATA, DEST_SEED + 0x40);

    qtest_quit(qts);
}

/*
 * A transfer the Crossbow drops has no response, so the spare board's
 * Bridge hears of a dropped read only from its own request timer:
 * interrupt status bit 9, with the PCI address and the requesting device
 * in the response buffer error registers (Bridge ASIC specification rev
 * 4.0, table 58; tables 18 and 19). A read naming widget 2 is an
 * illegal destination, which the Crossbow also records on the port the
 * transfer arrived by, IO4's widget 11; one naming widget 12, legal but
 * empty, is dropped with nothing recorded at the Crossbow.
 */
#define DMA_REG_SOURCE          0x14
#define DMA_REG_SOURCE_HI       0x1c
#define DMA_GO_COPY             2
#define BRIDGE_RESP_ERR_UPPER   0x060
#define BRIDGE_RESP_ERR_LOWER   0x068
#define BRIDGE_INT_STATUS       0x100
#define BRIDGE_INT_ENABLE_REG   0x108
#define BRIDGE_XREAD_TIMEOUT    (1u << 9)
#define XBOW_LINK_STATUS(w)     (SMALL_WINDOW(0) + 0x100 + ((w) - 8) * 0x40 + \
                                 0x10 + REG_DATA)
#define XBOW_ILLEGAL_DEST       (1u << 17)
#define SPARE_XBOW_WIDGET       11

static uint64_t dropped_read_source(unsigned int widget)
{
    return ((uint64_t)widget << DEST_WIDGET_SHIFT) | 0x1000;
}

static QTestState *spare_card_read_from(uint64_t source)
{
    QTestState *qts = qtest_init(
        "-M origin2000 -display none -device sgi-pci-expansion,"
        "slot=io4 "
        "-device sgi-bridge-dma-test,bus=io4.0,addr=0");

    qtest_sysbus_mmio_map(qts, SPARE_BRIDGE, 0, SPARE_BASE);
    spare_card_start(qts);
    qtest_writel(qts, SPARE_REG(BRIDGE_INT_ENABLE_REG), BRIDGE_XREAD_TIMEOUT);
    qtest_writel(qts, SPARE_WINDOW0 + DMA_REG_SOURCE, (uint32_t)source);
    qtest_writel(qts, SPARE_WINDOW0 + DMA_REG_SOURCE_HI, source >> 32);
    qtest_writel(qts, SPARE_WINDOW0 + DMA_REG_ADDRESS,
                 (uint32_t)DEST_PCI_ADDRESS);
    qtest_writel(qts, SPARE_WINDOW0 + DMA_REG_ADDRESS_HI,
                 DEST_PCI_ADDRESS >> 32);
    qtest_writel(qts, SPARE_WINDOW0 + DMA_REG_LENGTH, sizeof(uint32_t));
    qtest_writel(qts, SPARE_WINDOW0 + DMA_REG_GO, DMA_GO_COPY);
    return qts;
}

static void assert_spare_read_timed_out(QTestState *qts, uint64_t source)
{
    g_assert_cmphex(qtest_readl(qts, SPARE_REG(BRIDGE_INT_STATUS)) &
                    BRIDGE_XREAD_TIMEOUT, ==, BRIDGE_XREAD_TIMEOUT);
    g_assert_cmphex(qtest_readl(qts, SPARE_REG(BRIDGE_RESP_ERR_UPPER)), ==,
                    (CARD_SLOT << 20) | ((source >> 32) & 0xffff));
    g_assert_cmphex(qtest_readl(qts, SPARE_REG(BRIDGE_RESP_ERR_LOWER)), ==,
                    (uint32_t)source);
}

static void test_dropped_read_to_illegal_widget_times_out(const void *data)
{
    uint64_t source = dropped_read_source(2);
    QTestState *qts = spare_card_read_from(source);

    assert_spare_read_timed_out(qts, source);
    g_assert_cmphex(qtest_readl(qts, XBOW_LINK_STATUS(SPARE_XBOW_WIDGET)) &
                    XBOW_ILLEGAL_DEST, ==, XBOW_ILLEGAL_DEST);
    qtest_quit(qts);
}

static void test_dropped_read_to_empty_widget_times_out(const void *data)
{
    uint64_t source = dropped_read_source(12);
    QTestState *qts = spare_card_read_from(source);

    assert_spare_read_timed_out(qts, source);
    g_assert_cmphex(qtest_readl(qts, XBOW_LINK_STATUS(SPARE_XBOW_WIDGET)) &
                    XBOW_ILLEGAL_DEST, ==, 0);
    qtest_quit(qts);
}

/* A dropped write has no response to wait for, so nothing is recorded. */
static void test_dropped_write_records_nothing(const void *data)
{
    QTestState *qts = qtest_init(
        "-M origin2000 -display none -device sgi-pci-expansion,"
        "slot=io4 "
        "-device sgi-bridge-dma-test,bus=io4.0,addr=0");

    qtest_sysbus_mmio_map(qts, SPARE_BRIDGE, 0, SPARE_BASE);
    spare_card_start(qts);
    qtest_writel(qts, SPARE_REG(BRIDGE_INT_ENABLE_REG), BRIDGE_XREAD_TIMEOUT);
    spare_card_transfer(qts, dropped_read_source(12), sizeof(uint32_t),
                        DEST_SEED);
    g_assert_cmphex(qtest_readl(qts, SPARE_REG(BRIDGE_INT_STATUS)) &
                    BRIDGE_XREAD_TIMEOUT, ==, 0);
    qtest_quit(qts);
}

/*
 * ---- Inbound addressability and interrupt delivery ----
 *
 * These tests fit a `-device` board at IO4, an empty slot whose widget is
 * crossbow0's 11, outside its startup-links-alive (0x0700 -- BaseIO at
 * widget 8 and the two host nodes at 9 and 10). A board that
 * takes the slot's proxy is addressable at that widget, so its own Bridge
 * answers a processor through crossbow0's real small window for widget
 * 11. The same XIO decode SMALL_WINDOW(BASEIO_WIDGET) reaches the
 * onboard BaseIO. Neither path needs a scratch sysbus map.
 */
#define SPARE_WIDGET            11
#define SPARE_IN                SMALL_WINDOW(SPARE_WIDGET)
#define SPARE_IN_REG(offset)    (SPARE_IN + (offset) + REG_DATA)
#define SPARE_IN_CFG0(slot)     (SPARE_IN + 0x020000 + (slot) * 0x1000)
#define SPARE_IN_WINDOW0        (SPARE_IN + 0x200000)
#define INBOUND_SENTINEL        0x5a5aa5a5u

/* The bus-mastering card's interrupt register (sgi-bridge-dma-test.c). */
#define DMA_REG_INTERRUPT       0x10

/*
 * The expansion Bridge's own interrupt registers (hw/pci-host/sgi-bridge.c).
 * With interrupt-pin INTA the card in slot S maps to Bridge pin S
 * (sgi_bridge_map_irq()), so the card in slot 0 uses pin 0.
 */
#define BRIDGE_INT_DEST_UPPER   0x030
#define BRIDGE_INT_DEST_LOWER   0x038
#define BRIDGE_INT_ENABLE       0x108
#define BRIDGE_INT_HOST(n)      (0x130 + 8 * (n))
#define BRIDGE_DEVICE_REG(n)    (0x200 + 8 * (n))

/*
 * A host node's Hub sits at widget 9 on crossbow0. The Bridge
 * composes a packet address carrying the destination widget
 * in bits 51:48, bit 47 marking packet I/O, the nasid in bits 45:38, and the
 * Hub's own interrupt-modify offset (0x01800000 + 0x90) below. An INT_HOST
 * address field of 0x200 sets bit 47 with nasid 0, so node 0's own Hub,
 * read at HUB_LOCAL, whichever host-node widget the packet enters by, since
 * the Hub's claim layer routes by programmed node number, latches it.
 */
#define HUB_WIDGET_ON_XBOW      9
#define HUB_INT_MODIFY_OFFSET   0x01800090
#define INT_HOST_PACKET_IO_NASID0 0x200
#define SPARE_INT_NUMBER        42

/*
 * A board that takes the spare fabric proxy is addressable at its own
 * widget: crossbow0's real small window for widget 11 reaches the board's
 * own Bridge registers with no scratch sysbus map. BRIDGE_RRB_EVEN (0x280,
 * the same benign fully-writable storage register sn0-bridge-widget-test.c
 * and the through-fabric test above use) round-trips a sentinel only once
 * the spare widget is an inbound destination; before that it reads back the
 * zero an unrouted XIO hole returns.
 */
static void test_pci_expansion_is_inbound_addressable(const void *data)
{
    QTestState *qts = qtest_init(
        "-M origin2000 -display none -device sgi-pci-expansion,"
        "slot=io4");

    qtest_writel(qts, SPARE_IN_REG(BASEIO_RRB_EVEN), INBOUND_SENTINEL);
    g_assert_cmphex(qtest_readl(qts, SPARE_IN_REG(BASEIO_RRB_EVEN)), ==,
                    INBOUND_SENTINEL);
    qtest_quit(qts);
}

/*
 * A real interrupt-capable card behind the expansion Bridge delivers to the
 * guest: the processor programs the board's Bridge through the same inbound
 * small window, aims its interrupt pin at node 0's Hub interrupt-modify
 * register, enables the pin, and the card raises INTx. The packet travels
 * out through the expansion Bridge, up through crossbow0 to the host node's
 * Hub, and node 0's Hub PI_INT_PEND0 latches the programmed interrupt
 * number. Without inbound addressability the processor cannot program the
 * Bridge at all, so nothing arms and nothing latches.
 */
static void test_pci_expansion_delivers_card_interrupt_to_hub(const void *data)
{
    QTestState *qts = qtest_init(
        "-M origin2000 -display none -device sgi-pci-expansion,"
        "slot=io4,pci-bus-name=xpci "
        "-device sgi-bridge-dma-test,bus=xpci,addr=0");

    /* Nothing has fired yet. */
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_INT_PEND0) &
                    (1ULL << SPARE_INT_NUMBER), ==, 0);

    /* Give the card its register window and let it master the bus. */
    qtest_writel(qts, SPARE_IN_CFG0(CARD_SLOT) + PCI_BAR0, CARD_MMIO);
    qtest_writel(qts, SPARE_IN_CFG0(CARD_SLOT) + PCI_COMMAND,
                 PCI_COMMAND_MEMORY_MASTER);
    qtest_writel(qts, SPARE_IN_REG(BRIDGE_DEVICE_REG(CARD_SLOT)),
                 DEV_MEMORY_SPACE | (CARD_MMIO >> 20));

    /* Aim pin 0 at node 0's Hub interrupt-modify register and enable it. */
    qtest_writel(qts, SPARE_IN_REG(BRIDGE_INT_DEST_UPPER),
                 HUB_WIDGET_ON_XBOW << 16);
    qtest_writel(qts, SPARE_IN_REG(BRIDGE_INT_DEST_LOWER),
                 HUB_INT_MODIFY_OFFSET);
    qtest_writel(qts, SPARE_IN_REG(BRIDGE_INT_HOST(CARD_SLOT)),
                 (INT_HOST_PACKET_IO_NASID0 << 8) | SPARE_INT_NUMBER);
    qtest_writel(qts, SPARE_IN_REG(BRIDGE_INT_ENABLE), 1u << CARD_SLOT);

    /* The card raises INTx; the packet must reach node 0's Hub. */
    qtest_writel(qts, SPARE_IN_WINDOW0 + DMA_REG_INTERRUPT, 1);
    g_assert_cmphex(qtest_readq(qts, HUB_LOCAL + PI_INT_PEND0) &
                    (1ULL << SPARE_INT_NUMBER), ==, 1ULL << SPARE_INT_NUMBER);

    qtest_quit(qts);
}

/*
 * A real modeled interrupt-capable card, the dual-channel QLogic ISP12160
 * SCSI host adapter (hw/scsi/qlogic-isp.c), plugged into the expansion
 * board's own PCI bus is enumerable behind the expansion widget: its PCI
 * configuration space answers its own vendor/device identity (0x1077/0x1216)
 * through crossbow0's small window for the spare widget, the very config
 * accesses a driver's own probe issues. On trunk the spare widget is no
 * inbound destination, so the identity reads back the zero an unrouted
 * XIO hole returns.
 */
#define ISP12160_ID_PAIR        0x12161077u
static void test_expansion_card_enumerates_inbound(const void *data)
{
    QTestState *qts = qtest_init(
        "-M origin2000 -display none -device sgi-pci-expansion,"
        "slot=io4,pci-bus-name=xpci "
        "-device qlogic-isp12160,bus=xpci,addr=3");

    g_assert_cmphex(qtest_readl(qts, SPARE_IN_CFG0(3)), ==, ISP12160_ID_PAIR);
    qtest_quit(qts);
}

/*
 * IO4's widget is an empty XIO slot until a board claims it: its
 * Crossbow port reports no widget and the failed-initialization state, so
 * firmware passes over it. A board taking the proxy is a widget physically
 * attached to that port, which then reads present and alive (link auxiliary
 * status bit 5 and link status bit 31). Crossbow 0's own registers are
 * widget 0 of its small windows.
 */
#define SPARE_LINK_STATUS       (SMALL_WINDOW(0) + 0x110 + \
                                (SPARE_WIDGET - 8) * 0x40 + REG_DATA)
#define SPARE_LINK_AUX          (SMALL_WINDOW(0) + 0x138 + \
                                (SPARE_WIDGET - 8) * 0x40 + REG_DATA)
#define LINK_ALIVE              (1u << 31)
#define LINK_MAX_RETRY          (1u << 5)
#define AUX_FAILURE_MODE        (1u << 6)
#define AUX_PRESENT             (1u << 5)

static void test_spare_widget_present_only_when_claimed(const void *data)
{
    QTestState *qts = ro_pool_getf("-M origin2000 -m 256M -display none");

    g_assert_cmphex(qtest_readl(qts, SPARE_LINK_AUX), ==, AUX_FAILURE_MODE);
    g_assert_cmphex(qtest_readl(qts, SPARE_LINK_STATUS), ==, LINK_MAX_RETRY);

    qts = ro_pool_getf(
        "-M origin2000 -m 256M -display none -device sgi-pci-expansion,"
        "slot=io4");
    g_assert_cmphex(qtest_readl(qts, SPARE_LINK_AUX), ==, AUX_PRESENT);
    g_assert_cmphex(qtest_readl(qts, SPARE_LINK_STATUS), ==, LINK_ALIVE);
}

/*
 * The stock PROM resets every link it finds attached and expects one that
 * was alive before the reset to come back after the pulse; the machine gives
 * every topology link that restore. A board claimed at an empty slot is
 * attached the same way, so a link reset of its port must bring it back
 * present and alive rather than leave it initializing.
 */
#define SPARE_LINK_RESET        (SMALL_WINDOW(0) + 0x130 + \
                                (SPARE_WIDGET - 8) * 0x40 + REG_DATA)
#define LINK_RESET_NS           20

static void test_claimed_spare_widget_survives_link_reset(const void *data)
{
    QTestState *qts = qtest_init(
        "-M origin2000 -display none -device sgi-pci-expansion,"
        "slot=io4");

    qtest_writel(qts, SPARE_LINK_RESET, 0);
    g_assert_cmphex(qtest_readl(qts, SPARE_LINK_STATUS), ==, 0);
    qtest_clock_step(qts, LINK_RESET_NS);
    g_assert_cmphex(qtest_readl(qts, SPARE_LINK_AUX), ==, AUX_PRESENT);
    g_assert_cmphex(qtest_readl(qts, SPARE_LINK_STATUS), ==, LINK_ALIVE);
    qtest_quit(qts);
}

static void test_board_selection_refusals(const void *data)
{
    g_autofree char *data_path = create_sized_temp_file(
        "sn-builder-board-refusal-data-XXXXXX", 0x800);
    g_autofree char *clock_path = create_sized_temp_file(
        "sn-builder-board-refusal-clock-XXXXXX", 16);
    g_autofree char *data_drive = NULL;
    g_autofree char *clock_drive = NULL;
    /* Existing CPU identities only let the fixtures reach selector checks. */
    const char *ip53[] = {
        qtest_qemu_binary(NULL), "-M",
        "sn-builder-bedrock-test,construction-fault=ip53",
        "-m", "128M", "-smp", "2", "-cpu", "R14000",
        "-bios", "/dev/null", "-drive", NULL, "-drive", NULL,
        "-display", "none", NULL
    };
    const char *non_bedrock[] = {
        qtest_qemu_binary(NULL), "-M",
        "sn-builder-console-test,construction-fault="
        "board-selector-on-non-bedrock",
        "-m", "128M", "-smp", "4", "-cpu", "R10000",
        "-bios", "/dev/null", "-display", "none", NULL
    };
    const char *direct_ip53[] = {
        qtest_qemu_binary(NULL), "-M",
        "sn-builder-bedrock-nasid-test,construction-fault=ip53",
        "-smp", "2", "-cpu", "R14000", "-display", "none", NULL
    };

    data_drive = g_strdup_printf(
        "if=none,id=sgi-ds1742-data-fixture-io9,file=%s,format=raw",
        data_path);
    clock_drive = g_strdup_printf(
        "if=none,id=sgi-ds1742-clock-fixture-io9,file=%s,format=raw",
        clock_path);
    ip53[12] = data_drive;
    ip53[14] = clock_drive;
    {
        const RejectSpec specs[] = {
            { ip53, "IP53 construction requires an IP53 runtime "
              "profile or a qtest fixture", "ip53" },
            { non_bedrock,
              "topology 'sn-builder-console-test' node 'node0-hub' "
              "has board-kind on a non-Bedrock node", "non-bedrock" },
            { direct_ip53,
              "sgi-sn1-node cannot realize board kind 'ip53'", "direct-ip53" },
        };
        assert_qemu_rejects_batch(specs, ARRAY_SIZE(specs));
    }
    g_unlink(data_path);
    g_unlink(clock_path);
}

static void test_pic_io9_descriptor_refusals(const void *data)
{
    static const struct {
        const char *fault;
        const char *message;
    } cases[] = {
        { "pic-io9", "has unsupported PIC/IO9 descriptors" },
        { "pic-host-only", "has unsupported PIC/IO9 descriptors" },
        { "io9-with-xio-reference", "has inconsistent XIO and PCI references" },
        { "io9-missing-pci-head", "has inconsistent XIO and PCI references" },
        { "io9-no-pci-host", "has inconsistent XIO and PCI references" },
        { "io9-bad-pci-host",
          "gives I/O board 'fixture-io9' a PCI host index out of range" },
        { "io9-bad-pci-head", "has out-of-range PCI head 2" },
        { "io9-duplicate-host-head",
          "assigns PCI host/head pair 0/0 to multiple IO9 boards" },
        { "pic-duplicate-xio",
          "topology 'sn-builder-console-test' assigns XIO attachment 2 to "
          "more than one PCI host" },
        { "pic-xio-out-of-range",
          "topology 'sn-builder-console-test' gives PCI host 'fixture-pic' "
          "an XIO attachment index out of range" },
        { "io9-empty-host-array",
          "topology 'sn-builder-console-test' gives I/O board 'fixture-io9' "
          "a PCI host index out of range" },
        { "legacy-without-attachment",
          "has inconsistent XIO and PCI references" },
    };
    char *machines[ARRAY_SIZE(cases)];
    const char *argvs[ARRAY_SIZE(cases)][14];
    RejectSpec specs[ARRAY_SIZE(cases)];

    for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
        machines[i] = g_strdup_printf(
            "sn-builder-console-test,construction-fault=%s", cases[i].fault);
        argvs[i][0] = qtest_qemu_binary(NULL);
        argvs[i][1] = "-M";
        argvs[i][2] = machines[i];
        argvs[i][3] = "-m";
        argvs[i][4] = "128M";
        argvs[i][5] = "-smp";
        argvs[i][6] = "4";
        argvs[i][7] = "-cpu";
        argvs[i][8] = "R10000";
        argvs[i][9] = "-bios";
        argvs[i][10] = "/dev/null";
        argvs[i][11] = "-display";
        argvs[i][12] = "none";
        argvs[i][13] = NULL;
        specs[i].args = argvs[i];
        specs[i].message = cases[i].message;
        specs[i].label = cases[i].fault;
    }
    assert_qemu_rejects_batch(specs, ARRAY_SIZE(specs));
    for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
        g_free(machines[i]);
    }
}

static void test_unsupported_smp_population_rejected(const void *data)
{
    const char *args[] = {
        qtest_qemu_binary(NULL), "-M", "origin200", "-smp", "3",
        "-display", "none", NULL
    };

    assert_qemu_rejects(args,
                        "topology 'origin200' accepts 1 or 2 CPUs, not 3");
}

static void test_topology_from_another_product_refused(const void *data)
{
    /*
 * The compiled catalogue holds every product's topologies in one list;
 * topology= names one by string alone, so sgi_machine_topology() also checks
 * the resolved entry against this machine's own product
 * (sgi_machine_topology_matches_product) before handing it back. Origin
 * 2000's "origin2000-rack" descriptor exists and resolves by name just as
 * well for Origin 200's product class, so without that check Origin 200
 * would build Origin 2000's four-node wiring under its own product. The
 * product mismatch is refused the way any other unknown name is:
 * sgi_machine_topology() returns NULL either way.
 */
    const char *args[] = {
        qtest_qemu_binary(NULL), "-M", "origin200,topology=origin2000-rack",
        "-display", "none", NULL
    };

    assert_qemu_rejects(args, "unknown topology 'origin2000-rack'");
}

/*
 * Every accepted -smp/-m population actually builds, for every topology that
 * ships today. These are the accepted counterparts to the rejection tests.
 * qtest_enabled() waives the stock-PROM/-bios requirement, so a bare
 * qtest_init() that returns at all, without QEMU exiting first, is the pass:
 * sgi_machine_init ran its validation and built every node.
 */
static void test_origin200_accepts_its_cpu_populations(const void *data)
{
    static const unsigned int cpus[] = { 1, 2 };
    unsigned int i;

    for (i = 0; i < ARRAY_SIZE(cpus); i++) {
        g_autofree char *args = g_strdup_printf(
            "-M origin200 -smp %u -display none", cpus[i]);
        QTestState *qts = qtest_init(args);

        qtest_quit(qts);
    }
}

static void test_origin200_accepts_its_memory_populations(const void *data)
{
    static const unsigned int mib[] = { 1664, 512, 256, 192, 128, 64 };
    unsigned int i;

    for (i = 0; i < ARRAY_SIZE(mib); i++) {
        g_autofree char *args = NULL;
        QTestState *qts;

        /* The quick setup builds the largest and smallest only. */
        if (i != 0 && i != ARRAY_SIZE(mib) - 1 && !g_test_slow()) {
            continue;
        }
        args = g_strdup_printf("-M origin200 -m %uM -display none", mib[i]);
        qts = qtest_init(args);

        qtest_quit(qts);
    }
}

static void test_origin200_dual_accepts_its_populations(const void *data)
{
    /*
     * -m names the total to divide over this topology's two nodes, so each
     * per-node size under test is chosen here. Left out, the machine fits
     * the topology's own default per node.
     */
    static const unsigned int mib_per_node[] = { 1664, 512, 256, 192, 128, 64 };
    unsigned int i;

    for (i = 0; i < ARRAY_SIZE(mib_per_node); i++) {
        g_autofree char *args = NULL;
        QTestState *qts;

        /* The quick setup builds the largest and smallest only. */
        if (i != 0 && i != ARRAY_SIZE(mib_per_node) - 1 && !g_test_slow()) {
            continue;
        }
        args = g_strdup_printf("-M origin200,topology=origin200-dual -smp 4 "
                               "-m %uM -display none", mib_per_node[i] * 2);
        qts = qtest_init(args);

        qtest_quit(qts);
    }
}

/* Processors per node, from query-cpus-fast's node-id properties. */
static void count_cpus_per_node(QTestState *qts, unsigned int *counts,
                                unsigned int nodes)
{
    g_autoptr(QDict) response = qtest_qmp(qts,
                                          "{'execute':'query-cpus-fast'}");
    QList *cpus = qdict_get_qlist(response, "return");
    const QListEntry *entry;

    memset(counts, 0, nodes * sizeof(*counts));
    QLIST_FOREACH_ENTRY(cpus, entry) {
        QDict *cpu = qobject_to(QDict, qlist_entry_obj(entry));
        int64_t node = qdict_get_int(qdict_get_qdict(cpu, "props"), "node-id");

        g_assert_cmpint(node, <, nodes);
        counts[node]++;
    }
}

/*
 * A two-chassis Origin 300 fits six processors as 4:2 or 2:4, so -smp 6
 * alone is refused and population= names the one wanted; -smp 4 and 8 have
 * one population each and need no name.
 */
static void test_origin300_two_chassis_population(const void *data)
{
    g_autoptr(GError) error = NULL;
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    g_autofree char *path = NULL;
    g_autofree char *bios = NULL;
    unsigned int counts[2];
    QTestState *qts;
    int fd;

    fd = g_file_open_tmp("sn-builder-o300-prom-XXXXXX.bin", &path, &error);
    g_assert_no_error(error);
    g_assert_cmpint(write(fd, image, PROM_SIZE), ==, (ssize_t)PROM_SIZE);
    g_assert_cmpint(close(fd), ==, 0);
    bios = g_strdup_printf("-bios %s", path);

    {
        const char *args[] = {
            qtest_qemu_binary(NULL), "-M",
            "origin300,topology=origin300-two-chassis", "-cpu", "R14000",
            "-smp", "6", "-m", "1024", "-bios", path, "-display", "none",
            NULL
        };

        assert_qemu_rejects(args, "name one with population=");
    }
    qts = qtest_initf("-M origin300,topology=origin300-two-chassis,"
                      "population=4:2 -cpu R14000 -smp 6 -m 1024 %s "
                      "-display none", bios);
    count_cpus_per_node(qts, counts, 2);
    g_assert_cmpuint(counts[0], ==, 4);
    g_assert_cmpuint(counts[1], ==, 2);
    qtest_quit(qts);
    if (g_test_slow()) {
        qts = qtest_initf("-M origin300,topology=origin300-two-chassis,"
                          "population=2:4 -cpu R14000 -smp 6 -m 1024 %s "
                          "-display none", bios);
        count_cpus_per_node(qts, counts, 2);
        g_assert_cmpuint(counts[0], ==, 2);
        g_assert_cmpuint(counts[1], ==, 4);
        qtest_quit(qts);
        qts = qtest_initf("-M origin300,topology=origin300-two-chassis "
                          "-cpu R14000 -smp 8 -m 1024 %s -display none", bios);
        count_cpus_per_node(qts, counts, 2);
        g_assert_cmpuint(counts[0], ==, 4);
        g_assert_cmpuint(counts[1], ==, 4);
        qtest_quit(qts);
    }
    g_unlink(path);
}

static void test_origin2000_rack_accepts_its_populations(const void *data)
{
    QTestState *qts = qtest_init("-M origin2000 -smp 8 -display none");

    qtest_quit(qts);
    qts = qtest_init("-M origin2000 -smp 8 -m 256M -display none");
    qtest_quit(qts);
}

static void test_origin2000_one_node_accepts_its_populations(const void *data)
{
    /*
     * -m names the one node's memory: the 64 MiB DIMM pair under test. Left
     * out, the machine fits this topology's own 256 MiB per node.
     */
    QTestState *qts = qtest_init(
        "-M origin2000,topology=origin2000-deskside,nodes=1 -smp 2 -m 64M "
        "-display none");

    qtest_quit(qts);
}

/*
 * SGI shipped no Origin 2000 or Onyx2 node board with less than 256 MB
 * (the remanufactured Origin 2000 product guide 1068, printed page 7, and
 * Onyx2 product guide 1073, printed page 3), so a chassis left without -m
 * fits 256 MiB on every node. The 64 MiB DIMM pair from the memory
 * specification (007-3439-002, printed page 35) stays selectable. The
 * default total follows the topology and nodes= selected, not the
 * product's four-node rack, and an explicit -m is never replaced, even by
 * the rack's own total.
 */
static void test_ip27_chassis_default_to_256_mib_per_node(const void *data)
{
    static const struct {
        const char *machine;
        unsigned int nodes;
        bool quick;
    } cases[] = {
        { "-M origin2000,topology=origin2000-rack -smp 8", 4, false },
        { "-M origin2000,topology=origin2000-deskside -smp 8", 4, false },
        { "-M onyx2,topology=onyx2-rack -smp 8", 4, true },
        { "-M onyx2,topology=onyx2-deskside -smp 4", 2, false },
        { "-M onyx2,topology=onyx2-deskside,nodes=1 -smp 2", 1, false },
        { "-M origin2000,topology=origin2000-rack,nodes=2 -smp 4", 2, true },
    };
    size_t i;

    for (i = 0; i < G_N_ELEMENTS(cases); i++) {
        if (!cases[i].quick && !g_test_slow()) {
            continue;
        }
        QTestState *qts = qtest_initf("%s -display none", cases[i].machine);
        g_autoptr(QDict) memory = qtest_qmp(qts,
            "{'execute':'query-memory-size-summary'}");

        g_assert_cmpuint(qdict_get_uint(qdict_get_qdict(memory, "return"),
                                        "base-memory"), ==,
                         (UINT64_C(256) << 20) * cases[i].nodes);
        qtest_quit(qts);

        if (g_test_slow()) {
            qts = qtest_initf("%s -m %uM -display none", cases[i].machine,
                              64 * cases[i].nodes);
            qtest_quit(qts);
        }
    }

    /* 1 GiB is the rack's default total, and here two nodes' 512 MiB each. */
    if (g_test_slow()) {
        QTestState *qts = qtest_init("-M onyx2,topology=onyx2-deskside "
                                     "-smp 4 -m 1G -display none");
        g_autoptr(QDict) memory = qtest_qmp(qts,
            "{'execute':'query-memory-size-summary'}");

        g_assert_cmpuint(qdict_get_uint(qdict_get_qdict(memory, "return"),
                                        "base-memory"), ==, UINT64_C(1) << 30);
        qtest_quit(qts);
    }
}

/*
 * The boards have no memory hotplug, so maxmem and slots are refused by
 * name when a size accompanies them. With no size, QEMU's own maxmem check
 * runs first, against the machine's absent-size marker, so only the refusal
 * is asserted. A size the machine refuses, 16 GiB here, is still refused
 * and is never read as an absent -m. A memory backend without -m is not
 * maxmem and must still boot.
 */
static void test_ip27_memory_has_no_hotplug(const void *data)
{
    const char *with_size[] = {
        qtest_qemu_binary(NULL), "-M", "onyx2,topology=onyx2-deskside",
        "-smp", "4", "-m", "512M,maxmem=2G,slots=1", "-display", "none", NULL
    };
    const char *without_size[] = {
        qtest_qemu_binary(NULL), "-M", "onyx2,topology=onyx2-deskside",
        "-smp", "4", "-m", "maxmem=2G,slots=1", "-display", "none", NULL
    };
    /*
     * A plain -m 16G is refused by the kernel before the machine sees it on
     * a builder with less than 16 GiB of RAM and swap ("cannot set up guest
     * memory"), so the size reaches the machine in an unreserved backend.
     */
    const char *huge[] = {
        qtest_qemu_binary(NULL), "-M",
        "onyx2,topology=onyx2-deskside,memory-backend=sgi-ram",
        "-smp", "4", "-object",
        "memory-backend-ram,id=sgi-ram,size=16384M,reserve=off",
        "-display", "none", NULL
    };

    {
        const RejectSpec specs[] = {
            { with_size, "the memory has no hotplug", "with-size" },
            { without_size, "invalid value of maxmem", "without-size" },
            { huge, "does not accept 8192 MiB per node", "huge" },
        };
        assert_qemu_rejects_batch(specs, ARRAY_SIZE(specs));
    }
    qtest_quit(qtest_init("-M onyx2,topology=onyx2-deskside,memory-backend=m0 "
                          "-smp 4 -object memory-backend-ram,id=m0,size=512M "
                          "-display none"));
}

/*
 * The Onyx2's node board is the Origin 2000's. Its 16-Mb DIMM pairs make
 * 64 or 128 MB banks (SGI 007-3439-002, printed page 35), so both Onyx2
 * chassis take 256 MiB per node, laid out as two 128 MB banks.
 */
static void test_onyx2_accepts_256_mib_per_node(const void *data)
{
    static const struct {
        const char *machine;
        unsigned int nodes;
    } cases[] = {
        { "-M onyx2,topology=onyx2-deskside,nodes=1 -smp 2 -m 256M", 1 },
        { "-M onyx2,topology=onyx2-deskside,nodes=2 -smp 4 -m 512M", 2 },
        { "-M onyx2,nodes=1 -smp 2 -m 256M", 1 },
        { "-M onyx2,nodes=4 -smp 8 -m 1G", 4 },
    };
    size_t i;
    unsigned int node;

    for (i = 0; i < G_N_ELEMENTS(cases); i++) {
        QTestState *qts = qtest_initf("%s -display none", cases[i].machine);

        for (node = 0; node < cases[i].nodes; node++) {
            g_autofree char *path = g_strdup_printf("/machine/node%u", node);
            QDict *r = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                                 "{'path': %s, 'property': 'banks-mb'}}",
                                 path);
            QList *banks = qdict_get_qlist(r, "return");
            QListEntry *entry;
            unsigned int count = 0;

            g_assert_nonnull(banks);
            QLIST_FOREACH_ENTRY(banks, entry) {
                g_assert_cmpuint(qnum_get_uint(
                                     qobject_to(QNum, qlist_entry_obj(entry))),
                                 ==, 128);
                count++;
            }
            g_assert_cmpuint(count, ==, 2);
            qobject_unref(r);
        }
        qtest_quit(qts);
    }
}

/* Every node's banks-mb, as QOM reports them, against @expected. */
static void assert_node_banks(QTestState *qts, unsigned int nodes,
                              const unsigned int *expected,
                              unsigned int count)
{
    unsigned int node;

    for (node = 0; node < nodes; node++) {
        g_autofree char *path = g_strdup_printf("/machine/node%u", node);
        QDict *r = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                             "{'path': %s, 'property': 'banks-mb'}}", path);
        QList *banks = qdict_get_qlist(r, "return");
        QListEntry *entry;
        unsigned int bank = 0;

        g_assert_nonnull(banks);
        QLIST_FOREACH_ENTRY(banks, entry) {
            g_assert_cmpuint(bank, <, count);
            g_assert_cmpuint(qnum_get_uint(
                                 qobject_to(QNum, qlist_entry_obj(entry))),
                             ==, expected[bank]);
            bank++;
        }
        g_assert_cmpuint(bank, ==, count);
        qobject_unref(r);
    }
}

/*
 * An IP27 node board takes up to eight banks of 64, 128 or 512 MB, 4 GB in
 * all, mixed freely in DIMM pairs (SGI 007-3439-002, printed page 35).
 * 1 GiB fits on one node with a 128 MiB bank 0; 3, 3.5 and
 * 4 GiB need a 512 MiB bank 0. Every Origin 2000 and Onyx2 chassis takes
 * the same sizes.
 */
static void test_ip27_nodes_take_up_to_4_gib(const void *data)
{
    static const unsigned int one_gib[] = { 128, 512, 128, 128, 128 };
    static const unsigned int three_gib[] = { 512, 512, 512, 512, 512, 512 };
    static const unsigned int four_gib[] = {
        512, 512, 512, 512, 512, 512, 512, 512
    };
    static const struct {
        const char *machine;
        unsigned int nodes;
        const unsigned int *banks;
        unsigned int count;
    } cases[] = {
        { "-M origin2000,topology=origin2000-deskside,nodes=1 -smp 2 -m 1G",
          1, one_gib, G_N_ELEMENTS(one_gib) },
        { "-M origin2000,nodes=1 -smp 2 -m 3G",
          1, three_gib, G_N_ELEMENTS(three_gib) },
        { "-M onyx2,topology=onyx2-deskside,nodes=1 -smp 2 -m 1G",
          1, one_gib, G_N_ELEMENTS(one_gib) },
        { "-M onyx2,topology=onyx2-deskside,nodes=1 -smp 2 -m 4G",
          1, four_gib, G_N_ELEMENTS(four_gib) },
        { "-M onyx2,nodes=2 -smp 4 -m 8G",
          2, four_gib, G_N_ELEMENTS(four_gib) },
    };
    const char *beyond[] = {
        qtest_qemu_binary(NULL), "-M",
        "origin2000,topology=origin2000-deskside,nodes=1", "-smp", "2",
        "-m", "4160M", "-display", "none", NULL
    };
    size_t i;

    for (i = 0; i < G_N_ELEMENTS(cases); i++) {
        QTestState *qts = qtest_initf("%s -display none", cases[i].machine);

        assert_node_banks(qts, cases[i].nodes, cases[i].banks,
                          cases[i].count);
        qtest_quit(qts);
    }
    assert_qemu_rejects(beyond, "topology 'origin2000-deskside' does not "
                        "accept 4160 MiB per node");
}

/*
 * origin2000-deskside's own node/CPU-count contract: the topology builds
 * exactly the one node and two CPUs its own supported-cpu-populations entry
 * names. No node1 QOM child exists, and query-cpus-fast reports both
 * sockets on node 0. sn0-origin2000-test.c's assert_cpu_inventory checks the
 * same shape for the four-node module's own eight CPUs; this is that check
 * scaled down to this topology's own population.
 */
static void test_origin2000_one_node_has_two_cpus_on_node_zero(
    const void *data)
{
    QTestState *qts = ro_pool_getf(
        "-M origin2000,topology=origin2000-deskside,nodes=1 -smp 2 -m 64M "
        "-display none");
    g_autoptr(QDict) response = qtest_qmp(qts,
        "{'execute': 'query-cpus-fast'}");
    QList *cpus = qdict_get_qlist(response, "return");
    const QListEntry *entry;
    g_autofree char *node1 = qom_child_type(qts, "/machine", "node1");
    unsigned int seen = 0;

    g_assert_null(node1);
    g_assert_cmpuint(qlist_size(cpus), ==, 2);
    QLIST_FOREACH_ENTRY(cpus, entry) {
        QDict *cpu = qobject_to(QDict, qlist_entry_obj(entry));
        QDict *props = qdict_get_qdict(cpu, "props");
        unsigned int index = qdict_get_int(cpu, "cpu-index");

        g_assert_cmpuint(index, <, 2);
        g_assert_false(seen & (1U << index));
        seen |= 1U << index;
        g_assert_cmpint(qdict_get_int(props, "node-id"), ==, 0);
        /* Every processor is its own single-core socket. */
        g_assert_cmpint(qdict_get_int(props, "socket-id"), ==, index);
    }
    g_assert_cmphex(seen, ==, 0x3);
}

/*
 * sn-builder-console-test (sn-builder-fault-test.c) is a two-node topology
 * with console=1: node 1's IOC3 port A, not node 0's, must land on serial
 * line 0. Give the machine exactly one backend, at line 0, and read it back
 * off each node's own onboard sgi-baseio's own IOC3 "chardev-a" property
 * (sn0.c creates the Bridge and the sgi-baseio behind it directly, as QOM
 * children of the node object, since neither is a removable board). A
 * chardev property reports the backend's own id once bound
 * (qdev-properties-system.c's get_chr), empty string unbound, so this fails
 * the way the removed boot-and-quit version could not: node 0 answering
 * "probe" instead of node 1 would still exit 0.
 */
static void test_console_field_puts_its_node_on_serial_line_zero(
    const void *data)
{
    QTestState *qts = qtest_init(
        "-M sn-builder-console-test,activate=on -m 128M "
        "-smp 4 -cpu R10000 "
        "-chardev null,id=probe -serial chardev:probe -display none");
    g_autofree char *node0_chardev_a =
        qom_get_str(qts, "/machine/node0/baseio/ioc3", "chardev-a");
    g_autofree char *node1_chardev_a =
        qom_get_str(qts, "/machine/node1/baseio/ioc3", "chardev-a");

    g_assert_cmpstr(node1_chardev_a, ==, "probe");
    g_assert_cmpstr(node0_chardev_a, ==, "");

    qtest_quit(qts);
}

/*
 * tests/unit/test-sn-model.c checks xio_attachments/io_boards against
 * node_count once, for the compiled descriptor; this fixture corrupts a copy
 * at runtime instead, so a node missing its own XIO attachment only
 * fails once sgi_machine_index_xio_attachments looks it up during real
 * construction. This must surface as sgi_machine_ init's own reported error
 * and a clean exit, not an aborting assertion or a memory-region collision
 * reaching the guest as a signal.
 */
static void test_node_without_xio_attachment_rejected(const void *data)
{
    const char *args[] = {
        qtest_qemu_binary(NULL), "-M",
        "sn-builder-console-test,"
        "construction-fault=node-without-xio-attachment",
        "-m", "128M", "-smp", "4",
        "-cpu", "R10000",
        /*
 * The fault is reported before flash content is ever read, so this only
 * needs to clear the "-bios or pflash" precondition, not name a real image.
 */
        "-bios", "/dev/null", "-display", "none", NULL
    };

    assert_qemu_rejects(args, "node 1 names no direct-attach I/O board or "
                        "XIO attachment");
}

/*
 * The builder dispatches io_boards[] entries on the descriptor's own
 * board_kind alone (sgi_machine_instantiate_io_board), not on how the board
 * attaches: Origin 200's onboard I/O and Origin 2000's BaseIO card both,
 * historically, attached at widget 8 on their own module, and both happen to
 * also differ by attachment kind (direct vs. Crossbow), which is exactly
 * what let a board_kind data defect go unnoticed before. Checking what each
 * carrier actually builds, not merely that something builds, is what a
 * heuristic that happened to agree on both shipped products could not catch:
 * Origin 200's onboard sgi-baseio must carry the "ip29" preset, and Origin
 * 2000's onboard board must be the sgi-xio-baseio card class, not merely
 * something at widget 8.
 */
static void test_origin200_onboard_board_is_ip29_preset(const void *data)
{
    QTestState *qts = ro_pool_getf("-M origin200 -m 64M -display none");
    g_autofree char *preset =
        qom_get_str(qts, "/machine/node0/baseio", "preset");

    g_assert_cmpstr(preset, ==, "ip29");
}

/*
 * The default four-node module keeps the plain BaseIO: only the one-node
 * topology below declares BaseIO-G, so without baseio-preset= the default
 * must still build io6.
 */
static void test_origin2000_onboard_board_is_xio_baseio(const void *data)
{
    QTestState *qts = ro_pool_getf("-M origin2000 -m 256M -display none");
    g_autofree char *type = qom_child_type(qts, "/machine/module0", "io1");
    g_autofree char *preset = NULL;

    g_assert_cmpstr(type, ==, "sgi-xio-baseio");
    preset = qom_get_str(qts, "/machine/module0/io1", "preset");
    g_assert_cmpstr(preset, ==, "io6");
}

/*
 * Every XIO slot a deskside's Crossbows reach takes a board. The one-node
 * deskside's lone node controls the whole first bank, IO1 to IO6
 * (007-3453-002 Table 2-2), including IO4, which the four-node module
 * gives to node 3. On the two-node deskside node 2 sits on Crossbow 1, as
 * in the four-node module, and brings IO7 to IO12 with it, IO8 included,
 * a node-4 position there; IO4 stays with node 1, as the two-node Origin
 * 2200 inventory from a real system shows an MSCSI working in it.
 */
static void test_origin2000_deskside_slots(const void *data)
{
    static const struct {
        const char *args;
        const char *slot;
        const char *crossbow;
    } cases[] = {
        { "-M origin2000,topology=origin2000-deskside,nodes=1 -smp 2 -m 64M "
          "-display none -device sgi-xio-baseio,preset=mscsi,slot=io4",
          "io4", "crossbow0" },
        { "-M origin2000,topology=origin2000-deskside,nodes=2 -smp 4 "
          "-m 128M -display none "
          "-device sgi-xio-baseio,preset=mscsi,slot=io4",
          "io4", "crossbow0" },
        { "-M origin2000,topology=origin2000-deskside,nodes=2 -smp 4 "
          "-m 128M -display none "
          "-device sgi-xio-baseio,preset=menet,slot=io8",
          "io8", "crossbow1" },
    };
    size_t i;

    for (i = 0; i < G_N_ELEMENTS(cases); i++) {
        QTestState *qts = qtest_init(cases[i].args);
        g_autofree char *type = qom_child_type(qts, "/machine/module0",
                                               cases[i].slot);
        g_autofree char *crossbow = qom_child_type(qts, "/machine",
                                                   cases[i].crossbow);

        g_assert_cmpstr(type, ==, "sgi-xio-baseio");
        g_assert_nonnull(crossbow);
        qtest_quit(qts);
    }
}

/*
 * The stock deskside fits a plain BaseIO in IO1 and nothing in IO3; the
 * machine's baseio-preset=io6g asks for the BaseIO-G instead, whose
 * MediaIO daughtercard fits the second IOC3 with the keyboard and mouse.
 */
static void test_origin2000_deskside_baseio_follows_the_preset(
    const void *data)
{
    static const struct {
        const char *args;
        const char *preset;
    } cases[] = {
        { "-M origin2000,topology=origin2000-deskside,nodes=1 -smp 2 -m 64M "
          "-display none", "io6" },
        { "-M origin2000,topology=origin2000-deskside,nodes=1,"
          "baseio-preset=io6g -smp 2 -m 64M -display none", "io6g" },
    };
    size_t i;

    for (i = 0; i < G_N_ELEMENTS(cases); i++) {
        QTestState *qts = ro_pool_getf("%s", cases[i].args);
        g_autofree char *type = qom_child_type(qts, "/machine/module0",
                                               "io1");
        g_autofree char *preset = NULL;
        g_autofree char *head = qom_child_type(qts, "/machine/module0",
                                               "io3");

        g_assert_cmpstr(type, ==, "sgi-xio-baseio");
        preset = qom_get_str(qts, "/machine/module0/io1", "preset");
        g_assert_cmpstr(preset, ==, cases[i].preset);
        g_assert_null(head);
    }
}

/*
 * MGRAS is an ordinary XIO board: no shipped topology fits one, and a
 * board fitted at launch at an empty slot answers there. The GIGAchannel
 * cabinet is a second product whose slots a board reaches the same way.
 */
#define MGRAS_WIDGET 15
#define IO_SPACE UINT64_C(0x20000000000)
#define XIO_WIDGET_SIZE UINT64_C(0x1000000)
#define WIDGET_ID_DATA 4
#define MGRAS_WIDGET_ID ((0xc003u << 12) | (0x2aau << 1) | 1)

/*
 * An MGRAS is an XIO board named by its slot, under its module: io3 on an
 * Origin 2000, io6 in a GIGAchannel cabinet.
 */
static void assert_mgras_at_widget(QTestState *qts, const char *module,
                                   const char *slot, unsigned int widget)
{
    g_autofree char *head = qom_child_type(qts, module, slot);
    uint64_t bit = 1u << widget;
    uint8_t bytes[4];

    g_assert_cmpstr(head, ==, "sgi-mgras");
    /* A board fitted at launch is attached live, not at startup. */
    g_assert_cmphex(crossbow_uint(qts, "crossbow0",
                                  "startup-links-alive") & bit, ==, 0);
    /* The widget identity register, read through CPU 0's Hub. */
    g_assert_true(qtest_memread_cpu(qts, 0, IO_SPACE +
                                    widget * XIO_WIDGET_SIZE +
                                    WIDGET_ID_DATA, bytes, sizeof(bytes)));
    g_assert_cmphex(ldl_be_p(bytes), ==, MGRAS_WIDGET_ID);
}

static void test_mgras_fitted_in_io3(const void *data)
{
    QTestState *qts = qtest_init(
        "-M origin2000 -display none -device sgi-mgras,slot=io3");

    assert_mgras_at_widget(qts, "/machine/module0", "io3", MGRAS_WIDGET);
    qtest_quit(qts);
}

/*
 * An SI board fitted at launch at an empty slot, as a -device: it lands
 * under its module by slot name and answers its widget identity through
 * the Crossbow, IO5 being crossbow0's widget 14.
 */
static void test_mgras_fitted_at_a_named_slot(const void *data)
{
    QTestState *qts = qtest_init(
        "-M origin2000 -display none -device sgi-mgras,slot=io5");
    g_autofree char *head = qom_child_type(qts, "/machine/module0", "io5");
    uint8_t bytes[4];

    g_assert_cmpstr(head, ==, "sgi-mgras");
    g_assert_true(qtest_memread_cpu(qts, 0, IO_SPACE +
                                    14 * XIO_WIDGET_SIZE + WIDGET_ID_DATA,
                                    bytes, sizeof(bytes)));
    g_assert_cmphex(ldl_be_p(bytes), ==, MGRAS_WIDGET_ID);
    qtest_quit(qts);
}

/*
 * Two boards fitted at launch never share a one-wire identity: each
 * part's ROM serial is unique, and a board left at its class's shared
 * placeholder takes one offset by its slot.
 */
static void test_fitted_boards_have_distinct_serials(const void *data)
{
    QTestState *qts = qtest_init(
        "-M origin2000 -display none "
        "-device sgi-xio-baseio,preset=menet,slot=io4 "
        "-device sgi-xio-baseio,preset=menet,slot=io5");
    uint64_t io4_board, io5_board, io4_ioc3, io5_ioc3;

    io4_board = qom_get_uint(qts, "/machine/module0/io4", "onewire-serial");
    io5_board = qom_get_uint(qts, "/machine/module0/io5", "onewire-serial");
    io4_ioc3 = qom_get_uint(qts, "/machine/module0/io4",
                            "ioc3-onewire-serial");
    io5_ioc3 = qom_get_uint(qts, "/machine/module0/io5",
                            "ioc3-onewire-serial");
    g_assert_cmphex(io4_board, !=, io5_board);
    g_assert_cmphex(io4_ioc3, !=, io5_ioc3);
    qtest_quit(qts);
}

/*
 * Whether any object anywhere in the machine's QOM tree is of type
 * @type: info qom-tree lists every object under /machine, one per line
 * as "/name (type)", at any depth, the root's own children included. The
 * closing parenthesis keeps a longer type name from matching.
 */
static bool machine_has_object_of_type(QTestState *qts, const char *type)
{
    g_autofree char *tree = qtest_hmp(qts, "info qom-tree");
    g_autofree char *wanted = g_strdup_printf(" (%s)", type);

    g_assert_nonnull(strstr(tree, "/machine ("));
    return strstr(tree, wanted) != NULL;
}

/*
 * A stock configuration fits no MGRAS anywhere: not in a module's slot,
 * and not at /machine/mgras, where the builder used to put one.
 */
static void test_no_mgras_without_a_catalogue_record(const void *data)
{
    static const char *const machines[] = {
        "-M origin2000 -display none",
        "-M origin2000,topology=origin2000-deskside,nodes=1 -smp 2 -m 64M "
        "-display none",
        "-M onyx2 -display none",
        "-M onyx2,topology=onyx2-deskside -smp 4 -m 128M -display none",
        "-M origin200,topology=origin200-gigachannel -display none",
    };
    size_t i;

    for (i = 0; i < G_N_ELEMENTS(machines); i++) {
        QTestState *qts = qtest_init(machines[i]);

        g_assert_false(machine_has_object_of_type(qts, "sgi-mgras"));
        qtest_quit(qts);
    }
}

static void test_mgras_in_a_gigachannel_cabinet(const void *data)
{
    QTestState *qts = qtest_init(
        "-M origin200,topology=origin200-gigachannel -display none "
        "-device sgi-mgras,slot=io6");

    assert_mgras_at_widget(qts, "/machine/module1", "io6",
                           MGRAS_WIDGET);
    /* The search the stock configurations pass finds a fitted one. */
    g_assert_true(machine_has_object_of_type(qts, "sgi-mgras"));
    qtest_quit(qts);
}

/*
 * Odyssey is an ordinary XIO board too. Named-slot placement resolves
 * "fabric" itself inside the parent realize (sgi_xio_board_place_by_name()),
 * so an Odyssey realize that checked "fabric" before calling its parent
 * could never be placed this way; io5 is the same widget 14 MGRAS answers
 * at above, a topology fact that does not depend on which board claims it.
 */
#define ODSY_WIDGET_ID 0xac013047

static void test_odyssey_fitted_at_a_named_slot(const void *data)
{
    QTestState *qts = qtest_init(
        "-M origin2000,x-uncatalogued-graphics=on -display none "
        "-device sgi-odyssey,slot=io5");
    g_autofree char *head = qom_child_type(qts, "/machine/module0", "io5");
    uint8_t bytes[4];

    g_assert_cmpstr(head, ==, "sgi-odyssey");
    g_assert_true(qtest_memread_cpu(qts, 0, IO_SPACE +
                                    14 * XIO_WIDGET_SIZE + WIDGET_ID_DATA,
                                    bytes, sizeof(bytes)));
    g_assert_cmphex((uint32_t)ldl_be_p(bytes), ==, ODSY_WIDGET_ID);
    qtest_quit(qts);
}

/*
 * sgi-odyssey realizes onto the plain system bus like every sgi-xio-board
 * (sgi_xio_board_reparent(), hw/mips/sgi/xio-board.c), which has no hotplug
 * handler; tests/qtest/sn0-origin2000-kona-test.c's own
 * test_onewire_other_identity_parts_empty() documents that QMP device_add
 * cannot substitute for a command-line "-device" here, for exactly that
 * reason. A board whose realize fails takes the whole process down as a
 * fatal command-line error (sgi-board-test.c's test_slot_taken_twice() is
 * the same pattern for a plain test board), so there is no way to keep the
 * process alive afterward to show a later memory transaction is unaffected.
 * This test is therefore narrower than the dangling-AddressSpace failure
 * mode itself: it pins that the specific guest-reachable failure (an
 * out-of-range "nic-serial") still fails with its own documented message
 * and plain exit, rather than the wrong signal a broken unwind -- say, a
 * bad address_space_destroy() call -- would produce instead.
 *
 * Placed by name, like test_odyssey_fitted_at_a_named_slot() above: io5's
 * slot link hands the board its "fabric" during oc->parent_realize(), so
 * this needs no standalone MemoryRegion of its own (and, unlike the
 * module+slot form, must not set "fabric" itself -- the board rejects a
 * pre-supplied link once it resolves one from the slot). "nic-serial" is
 * read after "fabric" already has its address space (address_space_init()
 * runs unconditionally once the parent board has claimed the slot), so this
 * exercises the exact ordering finding 2 describes: odyssey_attach_nic()
 * rejects the value, and the fix this test accompanies destroys that
 * address space before returning instead of leaving it registered.
 */
static void test_odyssey_bad_nic_serial_does_not_leak_fabric(void)
{
    QTestState *s;

    if (!g_test_subprocess()) {
        g_test_trap_subprocess(NULL, 0, 0);
        g_test_trap_assert_failed();
        g_test_trap_assert_stderr(
            "*the sgi-odyssey one-wire serial*is wider than 48 bits*");
        return;
    }
    s = qtest_init(
        "-M origin2000,x-uncatalogued-graphics=on -display none "
        "-device sgi-odyssey,slot=io5,"
        "nic-serial=0x1000000000000 -S");
    qtest_quit(s);
}

/*
 * The builder builds a Bedrock topology of more than one node. This drives
 * it over sn-builder-fault-test.c's own synthetic two-node fixture: two
 * Bedrock nodes, each with its own populated IO-8 board at its own
 * attachment, no controllers and no cable. Population and memory validation,
 * the node loop's per-node board and widget selection, and each node's
 * realize all run for two nodes, and the machine comes up with both nodes as
 * devices. With no cable each node reaches only itself; sn1-cross-node-test
 * covers the cabled pair.
 */
static void test_bedrock_topology_accepts_two_nodes(const void *data)
{
    g_autoptr(GError) error = NULL;
    g_autofree uint8_t *image = g_malloc0(0x100000);
    g_autofree char *path = NULL;
    g_autofree char *node1 = NULL;
    QTestState *qts;
    int fd;

    fd = g_file_open_tmp("sn-builder-bedrock-prom-XXXXXX.bin", &path, &error);
    g_assert_no_error(error);
    g_assert_cmpint(write(fd, image, 0x100000), ==, 0x100000);
    g_assert_cmpint(close(fd), ==, 0);
    qts = qtest_initf("-M sn-builder-bedrock-test,activate=on -m 128M "
                      "-smp 2,sockets=2,cores=1,threads=1 -bios %s "
                      "-display none", path);
    node1 = qom_child_type(qts, "/machine", "node1");
    g_assert_cmpstr(node1, ==, "sgi-sn1-node");
    qtest_quit(qts);
    g_unlink(path);
}

static bool nasid_test_cpu_readq(QTestState *qts, unsigned int cpu,
                                 uint64_t address, uint64_t *value);
static bool nasid_test_cpu_readl(QTestState *qts, unsigned int cpu,
                                 uint64_t address, uint32_t *value);

static void ip53_memory_writeq_cpu(QTestState *qts, unsigned int cpu,
                                   uint64_t address, uint64_t value)
{
    uint8_t bytes[8];

    stq_be_p(bytes, value);
    g_assert_true(qtest_memwrite_cpu(qts, cpu, address, bytes, sizeof(bytes)));
}

static uint64_t ip53_memory_readq_cpu(QTestState *qts, unsigned int cpu,
                                      uint64_t address)
{
    uint8_t bytes[8];

    g_assert_true(qtest_memread_cpu(qts, cpu, address, bytes, sizeof(bytes)));
    return ldq_be_p(bytes);
}

#define IP53_IO_SPACE UINT64_C(0x20000000000)
#define IP53_BOARD_ID_LOCAL UINT64_C(0x10014000000)
#define IP53_BOARD_ID_REMOTE UINT64_C(0x10034000000)
#define IP53_TEST_PROM_SIZE 1476264
#define IP53_BTE0 (IP53_IO_SPACE + UINT64_C(0x1000000) + UINT64_C(0x410000))
#define IP53_BTE_LENGTH_BUSY (UINT64_C(1) << 20)
#define IP53_BTE_NOTIFY_ENABLE (UINT64_C(1) << 4)
#define IP53_BTE_SOURCE UINT64_C(0x1eca8000)
#define IP53_BTE_DESTINATION UINT64_C(0x1fd10000)
#define IP53_BTE_NOTIFICATION UINT64_C(0x30000)
#define IP53_RESET_PROM UINT64_C(0x1fc00000)
#define IP53_PIC_HEAD0 (IP53_IO_SPACE + UINT64_C(9) * UINT64_C(0x1000000))
#define IP53_PI_PENDING (IP53_IO_SPACE + UINT64_C(0x1800098))
#define IP53_PI_LEVEL 0x34
#define IP53_PI_PENDING_BIT (UINT64_C(1) << IP53_PI_LEVEL)
#define IP53_PI_INTERRUPT_ADDRESS UINT64_C(0x800001800090)

#define IP53_BCM_RUNTIME_PIC_HEAD0 \
    (IP53_IO_SPACE + UINT64_C(15) * UINT64_C(0x1000000))
#define IP53_BCM_CFG (IP53_BCM_RUNTIME_PIC_HEAD0 + UINT64_C(0x24000))
#define IP53_BCM_BAR (IP53_IO_SPACE + UINT64_C(0x20000000) + \
                      UINT64_C(0x01000000))
#define IP53_BCM_DMA_BASE UINT64_C(0x80000000)
#define IP53_BCM_TX_RING_RAM UINT64_C(0x02200000)
#define IP53_BCM_TX_BUFFER_RAM UINT64_C(0x02210000)
#define IP53_BCM_STATUS_RAM UINT64_C(0x02220000)
#define IP53_BCM_RX_RING_RAM UINT64_C(0x02230000)
#define IP53_BCM_RX_RETURN_RAM UINT64_C(0x02240000)
#define IP53_BCM_RX_BUFFER_RAM UINT64_C(0x02250000)
#define IP53_BCM_TX_RING (IP53_BCM_DMA_BASE + IP53_BCM_TX_RING_RAM)
#define IP53_BCM_TX_BUFFER (IP53_BCM_DMA_BASE + IP53_BCM_TX_BUFFER_RAM)
#define IP53_BCM_STATUS (IP53_BCM_DMA_BASE + IP53_BCM_STATUS_RAM)
#define IP53_BCM_RX_RING (IP53_BCM_DMA_BASE + IP53_BCM_RX_RING_RAM)
#define IP53_BCM_RX_RETURN (IP53_BCM_DMA_BASE + IP53_BCM_RX_RETURN_RAM)
#define IP53_BCM_RX_BUFFER (IP53_BCM_DMA_BASE + IP53_BCM_RX_BUFFER_RAM)
#define IP53_BCM_FRAME_SIZE 60
#define IP53_BCM_DMA_MODE (0x20000 | 0x36)

/* Byte stream for the BCM5701 at slot 4 (Device register 3): bit 19 set. */
static void ip53_bcm_dma_stream(QTestState *qts)
{
    qtest_writeq(qts, IP53_BCM_RUNTIME_PIC_HEAD0 + 0x218,
                 qtest_readq(qts, IP53_BCM_RUNTIME_PIC_HEAD0 + 0x218) |
                 (UINT64_C(1) << 19));
}

static void ip53_bcm_put32(uint8_t *buffer, uint32_t value)
{
    stl_be_p(buffer, value);
}

static void ip53_bcm_put16(uint8_t *buffer, unsigned int offset,
                            uint16_t value)
{
    stw_be_p(buffer + (offset ^ 2), value);
}

static uint32_t ip53_bcm_get32(const uint8_t *buffer)
{
    return ldl_be_p(buffer);
}

static void ip53_bcm_sram_write(QTestState *qts, uint32_t offset,
                                uint32_t value)
{
    qtest_writel(qts, IP53_BCM_CFG + 0x7c, offset);
    qtest_writel(qts, IP53_BCM_CFG + 0x84, value);
}

static bool ip53_bcm_sram_read_cpu(QTestState *qts, uint32_t offset,
                                   uint32_t *value)
{
    qtest_writel(qts, IP53_BCM_CFG + 0x7c, offset);
    return nasid_test_cpu_readl(qts, 0, IP53_BCM_CFG + 0x84, value);
}

static uint16_t ip53_bcm_get16(const uint8_t *buffer)
{
    return lduw_be_p((const uint8_t *)((uintptr_t)buffer ^ 2));
}

static void ip53_bcm_send_frame(int fd, const uint8_t *frame, size_t length)
{
    uint32_t header = htonl(length);

    g_assert_cmpint(send(fd, &header, sizeof(header), 0), ==, sizeof(header));
    g_assert_cmpint(send(fd, frame, length, 0), ==, length);
}

static size_t ip53_bcm_receive_frame(int fd, uint8_t *frame, size_t capacity)
{
    uint32_t header;
    uint32_t length;

    g_assert_cmpint(recv(fd, &header, sizeof(header), MSG_WAITALL), ==,
                    sizeof(header));
    length = ntohl(header);
    g_assert_cmpuint(length, <=, capacity);
    g_assert_cmpint(recv(fd, frame, length, MSG_WAITALL), ==, length);
    return length;
}

static void ip53_bcm_assert_static_device(QTestState *qts)
{
    g_autofree char *type = qom_child_type(
        qts, "/machine", "io9-io9-d4-f0");
    g_autofree char *model = qom_get_str(
        qts, "/machine/io9-io9-d4-f0", "model");
    unsigned int bcm5701_count = 0;
    unsigned int device;
    uint32_t identity;

    g_assert_cmpstr(type, ==, "bcm570x");
    g_assert_cmpstr(model, ==, "bcm5701");
    g_assert_true(nasid_test_cpu_readl(qts, 0, IP53_BCM_CFG, &identity));
    g_assert_cmphex(identity, ==, 0x164514e4);
    for (device = 0; device < 32; device++) {
        uint64_t config = IP53_BCM_RUNTIME_PIC_HEAD0 + 0x20000 +
                          device * 0x1000;

        /* An empty window fails the read; only the card answers. */
        if (!nasid_test_cpu_readl(qts, 0, config, &identity)) {
            continue;
        }
        if ((identity & 0xffff) == 0x14e4 &&
            (identity >> 16) == 0x1645) {
            bcm5701_count++;
            g_assert_cmpuint(device, ==, 4);
        }
    }
    g_assert_cmpuint(bcm5701_count, ==, 1);
}

/* No function of the fixture's IO9 reaches input 7. */
#define IP53_TEST_FREE_INPUT 7

static void ip53_set_interrupt(QTestState *qts, unsigned head, bool asserted)
{
    g_autofree char *path = g_strdup_printf(
        "/machine/pic-fixture-pic/head-%u", head);

    qtest_set_irq_in(qts, path, NULL, IP53_TEST_FREE_INPUT, asserted);
}

static void ip53_route_interrupt_to_input(QTestState *qts,
                                          unsigned head, unsigned input)
{
    uint64_t pic_head = IP53_PIC_HEAD0 + head * UINT64_C(0x800000);
    uint64_t destination = ((uint64_t)IP53_PI_LEVEL << 48) |
                          IP53_PI_INTERRUPT_ADDRESS;
    uint64_t input_bit = UINT64_C(1) << input;

    g_assert_cmpuint(input, <, 8);
    /* Widget 9 is the synthetic PIC source qualifier. */
    qtest_writeq(qts, pic_head + 0x20, 9);
    qtest_writeq(qts, pic_head + 0x130 + input * sizeof(uint64_t),
                 destination);
    qtest_writeq(qts, pic_head + 0x108, input_bit);
    qtest_writeq(qts, pic_head + 0x118, input_bit);
}

static void ip53_route_interrupt(QTestState *qts, unsigned head)
{
    ip53_route_interrupt_to_input(qts, head, IP53_TEST_FREE_INPUT);
}

static void test_ip53_two_pic_hosts_keep_widget_state_and_reset(void)
{
    const uint64_t widget_b = IP53_IO_SPACE + UINT64_C(11) * 0x1000000;
    const uint64_t widget_f = IP53_IO_SPACE + UINT64_C(15) * 0x1000000;
    const uint64_t head_b0 = widget_b;
    const uint64_t head_f1 = widget_f + UINT64_C(0x800000);
    g_autoptr(GError) error = NULL;
    g_autofree uint8_t *image = g_malloc0(0x100000);
    g_autofree char *bios = NULL;
    QTestState *qts;
    g_autofree char *pic_b = NULL;
    g_autofree char *pic_f = NULL;
    g_autofree char *io9_ioc4 = NULL;
    uint32_t config;
    uint64_t value;
    int fd;

    fd = g_file_open_tmp("sn-builder-two-pic-prom-XXXXXX.bin", &bios, &error);
    g_assert_no_error(error);
    g_assert_cmpint(write(fd, image, 0x100000), ==, 0x100000);
    g_assert_cmpint(close(fd), ==, 0);
    qts = qtest_initf(
        "-M sn-builder-bedrock-test,construction-fault=ip53-two-pic-hosts "
        "-m 64M -smp 1 -cpu R14000 -bios %s -nodefaults -display none -S",
        bios);
    pic_b = qom_child_type(qts, "/machine", "pic-pic-xio-b");
    pic_f = qom_child_type(qts, "/machine", "pic-pic-xio-f");
    io9_ioc4 = qom_child_type(qts, "/machine", "io9-fixture-io9-d1-f0");

    g_assert_cmpstr(pic_b, ==, "sgi-pic");
    g_assert_cmpstr(pic_f, ==, "sgi-pic");
    g_assert_cmpstr(io9_ioc4, ==, "sgi-ioc4");
    g_assert_cmphex(qtest_readl(qts, widget_f + 0x21000), ==,
                    UINT32_C(0x100a10a9));
    /* The second PIC has no device in window 1: the read fails. */
    g_assert_false(nasid_test_cpu_readl(qts, 0, widget_b + 0x21000,
                                        &config));
    g_assert_true(nasid_test_cpu_readq(qts, 0, widget_b, &value));
    g_assert_cmphex((value >> 12) & 0xffff, ==, 0xd102);
    g_assert_true(nasid_test_cpu_readq(qts, 0, head_f1, &value));
    g_assert_cmphex((value >> 12) & 0xffff, ==, 0xd112);

    qtest_writeq(qts, head_b0 + 0x20, 0x3);
    qtest_writeq(qts, head_f1 + 0x20, 0xc);
    g_assert_cmphex(qtest_readq(qts, head_b0 + 0x20), ==, 0x3);
    g_assert_cmphex(qtest_readq(qts, head_f1 + 0x20), ==, 0xc);
    g_assert_cmphex(qtest_readq(qts, head_b0 + 0x100), ==, 0);
    g_assert_cmphex(qtest_readq(qts, head_f1 + 0x100), ==, 0);

    qtest_set_irq_in(qts, "/machine/pic-pic-xio-b/head-0", NULL, 1, true);
    g_assert_cmphex(qtest_readq(qts, head_b0 + 0x100), ==, 1U << 1);
    g_assert_cmphex(qtest_readq(qts, head_f1 + 0x100), ==, 0);
    qtest_set_irq_in(qts, "/machine/pic-pic-xio-f/head-1", NULL, 2, true);
    g_assert_cmphex(qtest_readq(qts, head_b0 + 0x100), ==, 1U << 1);
    g_assert_cmphex(qtest_readq(qts, head_f1 + 0x100), ==, 1U << 2);

    qtest_qmp_assert_success(qts, "{'execute':'system_reset'}");
    g_assert_cmphex(qtest_readq(qts, head_b0 + 0x20), ==, 0);
    g_assert_cmphex(qtest_readq(qts, head_f1 + 0x20), ==, 0);
    g_assert_cmphex(qtest_readq(qts, head_b0 + 0x100), ==, 0);
    g_assert_cmphex(qtest_readq(qts, head_f1 + 0x100), ==, 0);
    qtest_quit(qts);
    g_unlink(bios);
}

static void test_ip53_two_pic_hosts_migrate_independent_state(void)
{
    const uint64_t widget_b = IP53_IO_SPACE + UINT64_C(11) * 0x1000000;
    const uint64_t widget_f = IP53_IO_SPACE + UINT64_C(15) * 0x1000000;
    const uint64_t head_b0 = widget_b;
    const uint64_t head_f1 = widget_f + UINT64_C(0x800000);
    g_autoptr(GError) error = NULL;
    g_autofree uint8_t *image = g_malloc0(0x100000);
    g_autofree char *bios = NULL;
    g_autofree char *dir = g_dir_make_tmp(
        "sn-builder-two-pic-migrate-XXXXXX", &error);
    g_autofree char *socket = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    QTestState *from, *to;
    int fd;

    g_assert_no_error(error);
    fd = g_file_open_tmp("sn-builder-two-pic-migration-prom-XXXXXX.bin",
                         &bios, &error);
    g_assert_no_error(error);
    g_assert_cmpint(write(fd, image, 0x100000), ==, 0x100000);
    g_assert_cmpint(close(fd), ==, 0);
    from = qtest_initf("-M sn-builder-bedrock-test,"
                      "construction-fault=ip53-two-pic-hosts "
                      "-m 64M -smp 1 -cpu R14000 -bios %s "
                      "-nodefaults -display none -S", bios);
    to = qtest_initf("-M sn-builder-bedrock-test,"
                    "construction-fault=ip53-two-pic-hosts "
                    "-m 64M -smp 1 -cpu R14000 -bios %s "
                    "-nodefaults -display none -S -incoming defer", bios);

    qtest_writeq(from, head_b0 + 0x20, 0x3);
    qtest_writeq(from, head_f1 + 0x20, 0xc);
    qtest_set_irq_in(from, "/machine/pic-pic-xio-b/head-0", NULL, 1, true);
    qtest_set_irq_in(from, "/machine/pic-pic-xio-f/head-1", NULL, 2, true);
    g_assert_cmphex(qtest_readq(from, head_b0 + 0x100), ==, 1U << 1);
    g_assert_cmphex(qtest_readq(from, head_f1 + 0x100), ==, 1U << 2);

    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    sgi_wait_migration_status(from, "completed", 30);
    sgi_wait_migration_status(to, "completed", 30);

    g_assert_cmphex(qtest_readq(to, head_b0 + 0x20), ==, 0x3);
    g_assert_cmphex(qtest_readq(to, head_f1 + 0x20), ==, 0xc);
    g_assert_cmphex(qtest_readq(to, head_b0 + 0x100), ==, 1U << 1);
    g_assert_cmphex(qtest_readq(to, head_f1 + 0x100), ==, 1U << 2);
    qtest_qmp_assert_success(to, "{'execute':'system_reset'}");
    g_assert_cmphex(qtest_readq(to, head_b0 + 0x20), ==, 0);
    g_assert_cmphex(qtest_readq(to, head_f1 + 0x20), ==, 0);
    g_assert_cmphex(qtest_readq(to, head_b0 + 0x100), ==, 0);
    g_assert_cmphex(qtest_readq(to, head_f1 + 0x100), ==, 0);

    qtest_quit(to);
    qtest_quit(from);
    g_unlink(socket);
    g_unlink(bios);
    g_rmdir(dir);
}

static void test_ip53_builds_linked_pic_and_io9(const void *data)
{
    const char *fault = data;
    unsigned int head = strstr(fault, "-h1") ? 1 : 0;
    unsigned int device = strstr(fault, "-d4-") ? 4 : 1;
    /* INTA of device d reaches input d - 1. */
    unsigned int input = device - 1;
    g_autoptr(GError) error = NULL;
    g_autofree uint8_t *image = g_malloc0(0x100000);
    g_autofree char *path = NULL;
    g_autofree char *bedrock = NULL;
    g_autofree char *pic = NULL;
    g_autofree char *ioc4 = NULL;
    g_autofree char *isp12160 = NULL;
    g_autofree char *bcm5701 = NULL;
    g_autofree char *rtc = NULL;
    g_autofree char *data_path = NULL;
    g_autofree char *clock_path = NULL;
    g_autofree char *construction = NULL;
    g_autofree char *child_name = NULL;
    const uint64_t io_space = UINT64_C(0x20000000000);
    const uint64_t io_registers = io_space + UINT64_C(0x1000000) +
                                  UINT64_C(0x400000);
    const uint64_t pic_widget = io_space + 9 * UINT64_C(0x1000000);
    const uint64_t dma_ram = UINT64_C(0x80000000);
    QTestState *qts;
    g_autofree char *data_image = NULL;
    gsize data_image_size;
    uint64_t value = 0;
    uint32_t config = 0;
    uint64_t pic_head;
    uint64_t ioc4_memory;
    uint64_t ioc4_config;
    uint64_t itte;
    uint8_t tx_entry[8] = { 0x52, 0, 0, 0, 0x40, 0, 0, 0 };
    uint8_t tx_byte = 0;
    struct pollfd serial_poll = { .events = POLLIN };
    int serial_fds[2];
    int fd, data_fd, clock_fd;

    fd = g_file_open_tmp("sn-builder-ip53-prom-XXXXXX.bin", &path, &error);
    g_assert_no_error(error);
    g_assert_cmpint(write(fd, image, 0x100000), ==, 0x100000);
    g_assert_cmpint(close(fd), ==, 0);
    data_fd = g_file_open_tmp("sn-builder-ip53-data-XXXXXX", &data_path,
                              &error);
    g_assert_no_error(error);
    g_assert_cmpint(ftruncate(data_fd, 0x800), ==, 0);
    g_assert_cmpint(close(data_fd), ==, 0);
    clock_fd = g_file_open_tmp("sn-builder-ip53-clock-XXXXXX", &clock_path,
                               &error);
    g_assert_no_error(error);
    g_assert_cmpint(ftruncate(clock_fd, 16), ==, 0);
    g_assert_cmpint(close(clock_fd), ==, 0);
    construction = g_strdup_printf("construction-fault=%s", fault);
    g_assert_cmpint(socketpair(AF_UNIX, SOCK_STREAM, 0, serial_fds), ==, 0);
    qts = qtest_initf("-M sn-builder-bedrock-test,%s -m 64M -smp 1 "
                      "-chardev socket,id=ip53-serial,fd=%d "
                      "-serial null -serial chardev:ip53-serial "
                      "-cpu R14000 -d guest_errors,unimp -bios %s "
                      "-drive if=none,id=sgi-ds1742-data-fixture-io9,"
                      "file=%s,format=raw "
                      "-drive if=none,id=sgi-ds1742-clock-fixture-io9,"
                      "file=%s,format=raw -display none -S", construction,
                      serial_fds[1], path, data_path, clock_path);
    close(serial_fds[1]);
    child_name = g_strdup_printf("io9-fixture-io9-d%u-f0", device);
    bedrock = qom_child_type(qts, "/machine/node0", "bedrock");
    pic = qom_child_type(qts, "/machine", "pic-fixture-pic");
    ioc4 = qom_child_type(qts, "/machine", child_name);
    isp12160 = qom_child_type(qts, "/machine",
                              "io9-fixture-io9-d2-f0");
    bcm5701 = qom_child_type(qts, "/machine",
                             "io9-fixture-io9-d3-f0");
    g_assert_cmpstr(bedrock, ==, "sgi-bedrock");
    g_assert_cmpstr(pic, ==, "sgi-pic");
    g_assert_cmpstr(ioc4, ==, "sgi-ioc4");
    g_assert_cmpstr(isp12160, ==, "qlogic-isp12160");
    g_assert_cmpstr(bcm5701, ==, "bcm570x");
    rtc = qom_child_type(qts, "/machine", "ds1742-fixture-io9");
    g_assert_cmpstr(rtc, ==, "ds1742");
    g_assert_null(qom_child_type(qts, "/machine/node0", "xbridge"));
    g_assert_true(nasid_test_cpu_readq(qts, 0, pic_widget, &value));
    g_assert_cmphex((value >> 28) & 0xf, ==, 3);
    g_assert_cmphex((value >> 12) & 0xffff, ==, 0xd102);
    g_assert_cmphex((value & 0xffe) >> 1, ==, 0x24);
    g_assert_true(nasid_test_cpu_readq(qts, 0, pic_widget + 0x800000,
                                       &value));
    g_assert_cmphex((value >> 28) & 0xf, ==, 3);
    g_assert_cmphex((value >> 12) & 0xffff, ==, 0xd112);
    g_assert_cmphex((value & 0xffe) >> 1, ==, 0x24);
    ioc4_config = pic_widget + head * 0x800000 + 0x20000 +
                  device * 0x1000;
    pic_head = pic_widget + head * 0x800000;
    qtest_writeq(qts, pic_head + 0x20, 9);
    g_assert_cmphex(qtest_readq(qts, pic_head + 0x20), ==, 9);
    qtest_writeq(qts, pic_head + 0x80, (UINT64_C(15) << 20) | 1);
    g_assert_cmphex(qtest_readq(qts, pic_head + 0x80), ==,
                    (UINT64_C(15) << 20) | 1);
    itte = (UINT64_C(9) << 8) | (head ? 6 : 2);
    qtest_writeq(qts, io_registers + 0x160, itte);
    g_assert_true(nasid_test_cpu_readq(qts, 0, io_registers + 0x160,
                                       &value));
    g_assert_cmphex(value, ==, itte);
    ioc4_memory = io_space + 0x20000000 + 0x01000000;
    g_assert_true(nasid_test_cpu_readl(qts, 0, ioc4_config, &config));
    g_assert_cmphex(config, ==, 0x100a10a9);

    qtest_writel(qts, ioc4_config + 4,
                 PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    qtest_writel(qts, ioc4_config + 0x10, 0x01000000);
    qtest_writel(qts, ioc4_memory + 0x10, bswap32(0x40));
    g_assert_cmphex(bswap32(qtest_readl(qts, ioc4_memory + 0x10)), ==,
                    0x40);
    qtest_writeb(qts, ioc4_memory + 0x87ff8, 0x80);
    qtest_writeb(qts, ioc4_memory + 0x87ff9, 0x92);
    qtest_writeb(qts, ioc4_memory + 0x87ffa, 0x23);
    qtest_writeb(qts, ioc4_memory + 0x87ffb, 0x10);
    qtest_writeb(qts, ioc4_memory + 0x87ffc, 0x02);
    qtest_writeb(qts, ioc4_memory + 0x87ffd, 0x25);
    qtest_writeb(qts, ioc4_memory + 0x87ffe, 0x09);
    qtest_writeb(qts, ioc4_memory + 0x87fff, 0x26);
    qtest_writeb(qts, ioc4_memory + 0x87ff8, 0x20);
    g_assert_cmphex(qtest_readb(qts, ioc4_memory + 0x87ff9), ==, 0x92);
    qtest_writeb(qts, ioc4_memory + 0x380 + 3, 3);
    qtest_writeb(qts, ioc4_memory + 0x380 + 2, 1);
    qtest_writeb(qts, ioc4_memory + 0x380 + 4, 3);
    qtest_writeb(qts, ioc4_memory + 0x380 + 1, 2);
    qtest_writeb(qts, ioc4_memory + 0x380, 0x40);
    serial_poll.fd = serial_fds[0];
    g_assert_cmpint(poll(&serial_poll, 1, 1000), ==, 1);
    g_assert_cmpint(read(serial_fds[0], &tx_byte, 1), ==, 1);
    g_assert_cmphex(tx_byte, ==, 0x40);
    qtest_writeq(qts, UINT64_C(0x20001000000) + 0x780008,
                 0x1100);
    qtest_memwrite(qts, dma_ram, tx_entry, sizeof(tx_entry));
    {
        uint8_t observed[sizeof(tx_entry)];

        qtest_memread(qts, dma_ram, observed, sizeof(observed));
        g_assert_cmpmem(observed, sizeof(observed), tx_entry,
                        sizeof(tx_entry));
    }
    qtest_writel(qts, ioc4_memory + 0x304, 0);
    qtest_writel(qts, ioc4_memory + 0x300, bswap32(0x80000000));
    qtest_writel(qts, ioc4_memory + 0x310, bswap32(1U << 28));
    qtest_writel(qts, ioc4_memory + 0x314, bswap32(8));
    {
        int ready = poll(&serial_poll, 1, 1000);

        if (ready != 1) {
            g_test_message("IOC4 DMA TX stalled: base=%08x:%08x control=%08x "
                           "produce=%08x consume=%08x",
                           bswap32(qtest_readl(qts, ioc4_memory + 0x304)),
                           bswap32(qtest_readl(qts, ioc4_memory + 0x300)),
                           bswap32(qtest_readl(qts, ioc4_memory + 0x310)),
                           bswap32(qtest_readl(qts, ioc4_memory + 0x314)),
                           bswap32(qtest_readl(qts, ioc4_memory + 0x318)));
        }
        g_assert_cmpint(ready, ==, 1);
    }
    g_assert_cmpint(read(serial_fds[0], &tx_byte, 1), ==, 1);
    g_assert_cmphex(tx_byte, ==, 0x52);
    g_assert_true(nasid_test_cpu_readq(qts, 0, pic_head + 0x100, &value));
    g_assert_cmphex(value & (1U << input), !=, 0);
    qtest_writeq(qts, pic_head + 0x110, 1U << input);
    g_assert_true(nasid_test_cpu_readq(qts, 0, pic_head + 0x100, &value));
    g_assert_cmphex(value & (1U << input), !=, 0);
    ip53_route_interrupt(qts, head);
    /* Match the public PIC helper's direct-map target widget. */
    qtest_writeq(qts, pic_head + 0x80, (UINT64_C(15) << 20) | 1);
    g_assert_cmphex(qtest_readq(qts, IP53_PI_PENDING) &
                    IP53_PI_PENDING_BIT, ==, 0);
    ip53_set_interrupt(qts, head, true);
    g_assert_cmphex(qtest_readq(qts, IP53_PI_PENDING) &
                    IP53_PI_PENDING_BIT, ==, IP53_PI_PENDING_BIT);
    ip53_set_interrupt(qts, head, false);
    g_assert_cmphex(qtest_readq(qts, IP53_PI_PENDING) &
                    IP53_PI_PENDING_BIT, ==, 0);
    qtest_writeb(qts, ioc4_memory + 0x380 + 1, 0);
    qtest_writel(qts, ioc4_memory + 0x08, bswap32(0x40));
    g_assert_true(nasid_test_cpu_readq(qts, 0, pic_head + 0x100, &value));
    g_assert_cmphex(value & (1U << input), !=, 0);
    qtest_writeq(qts, pic_head + 0x110, 1U << input);
    g_assert_true(nasid_test_cpu_readq(qts, 0, pic_head + 0x100, &value));
    g_assert_cmphex(value & (1U << input), ==, 0);
    qtest_writeb(qts, ioc4_memory + 0x380 + 3, 3);
    qtest_writeb(qts, ioc4_memory + 0x380 + 2, 1);
    qtest_writeb(qts, ioc4_memory + 0x380 + 4, 3);
    ip53_route_interrupt_to_input(qts, head, input);
    qtest_writeb(qts, ioc4_memory + 0x380 + 1, 2);
    g_assert_true(nasid_test_cpu_readq(qts, 0, pic_head + 0x100, &value));
    g_assert_cmphex(value & (1U << input), !=, 0);
    g_assert_cmphex(qtest_readq(qts, IP53_PI_PENDING) &
                    IP53_PI_PENDING_BIT, ==, IP53_PI_PENDING_BIT);
    qtest_qmp_assert_success(qts, "{'execute':'system_reset'}");
    g_assert_true(nasid_test_cpu_readq(qts, 0, pic_head + 0x100, &value));
    g_assert_cmphex(value & (1U << input), ==, 0);
    g_assert_cmphex(qtest_readq(qts, IP53_PI_PENDING) &
                    IP53_PI_PENDING_BIT, ==, 0);
    qtest_quit(qts);
    close(serial_fds[0]);
    g_assert_true(g_file_get_contents(data_path, &data_image,
                                      &data_image_size, &error));
    g_assert_no_error(error);
    g_assert_cmpuint(data_image_size, ==, 0x800);
    g_assert_cmphex((uint8_t)data_image[0x7f8], ==, 0x20);
    g_assert_cmphex((uint8_t)data_image[0x7f9], ==, 0x92);
    g_assert_cmphex((uint8_t)data_image[0x7fa], ==, 0x23);
    g_assert_cmphex((uint8_t)data_image[0x7fb], ==, 0x10);
    qts = qtest_initf("-M sn-builder-bedrock-test,%s -m 64M -smp 1 "
                      "-cpu R14000 -bios %s "
                      "-drive if=none,id=sgi-ds1742-data-fixture-io9,"
                      "file=%s,format=raw "
                      "-drive if=none,id=sgi-ds1742-clock-fixture-io9,"
                      "file=%s,format=raw -display none -S", construction,
                      path, data_path, clock_path);
    rtc = qom_child_type(qts, "/machine", "ds1742-fixture-io9");
    g_assert_cmpstr(rtc, ==, "ds1742");
    qtest_writeq(qts, pic_head + 0x80, (UINT64_C(15) << 20) | 1);
    g_assert_cmphex(qtest_readq(qts, pic_head + 0x80), ==,
                    (UINT64_C(15) << 20) | 1);
    qtest_writeq(qts, io_registers + 0x160, itte);
    g_assert_true(nasid_test_cpu_readq(qts, 0, io_registers + 0x160,
                                       &value));
    g_assert_cmphex(value, ==, itte);
    g_assert_true(nasid_test_cpu_readl(qts, 0, ioc4_config, &config));
    qtest_writel(qts, ioc4_config + 4,
                 PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    qtest_writel(qts, ioc4_config + 0x10, 0x01000000);
    g_assert_cmphex(qtest_readb(qts, ioc4_memory + 0x87ff9), ==, 0x92);
    qtest_quit(qts);
    g_unlink(path);
    g_unlink(data_path);
    g_unlink(clock_path);
}

/*
 * The USB card with its OHCIs listed before the EHCI: built EHCI first,
 * multifunction set, INTA and INTC OR-ed on input 3 and no other gate.
 */
static void test_ip53_usb_card_is_built(void)
{
    g_autofree char *prom = create_sized_temp_file(
        "sn-builder-ip53-usb-prom-XXXXXX", 0x100000);
    g_autofree char *data_path = create_sized_temp_file(
        "sn-builder-ip53-usb-data-XXXXXX", 0x800);
    g_autofree char *clock_path = create_sized_temp_file(
        "sn-builder-ip53-usb-clock-XXXXXX", 16);
    const uint64_t config = IP53_PIC_HEAD0 + UINT64_C(0x20000);
    static const struct {
        const char *name, *type;
        uint32_t id;
    } functions[] = {
        { "io9-fixture-io9-d4-f0", "nec-ohci", 0x00351033 },
        { "io9-fixture-io9-d4-f1", "nec-ohci", 0x00351033 },
        { "io9-fixture-io9-d4-f2", "nec-ehci", 0x00e01033 },
    };
    QTestState *qts;
    uint32_t word;

    qts = qtest_initf("-M sn-builder-bedrock-test,"
                      "construction-fault=ip53-usb-wired -m 64M -smp 1 "
                      "-cpu R14000 -bios %s "
                      "-drive if=none,id=sgi-ds1742-data-fixture-io9,"
                      "file=%s,format=raw "
                      "-drive if=none,id=sgi-ds1742-clock-fixture-io9,"
                      "file=%s,format=raw -nodefaults -display none -S",
                      prom, data_path, clock_path);
    for (unsigned int f = 0; f < ARRAY_SIZE(functions); f++) {
        g_autofree char *type = qom_child_type(qts, "/machine",
                                               functions[f].name);

        g_assert_cmpstr(type, ==, functions[f].type);
        g_assert_true(nasid_test_cpu_readl(qts, 0,
                                           config + 4 * 0x1000 + f * 0x100,
                                           &word));
        g_assert_cmphex(word, ==, functions[f].id);
    }
    /* Header type: function 0 of the card is multifunction, the IOC4 not. */
    g_assert_true(nasid_test_cpu_readl(qts, 0, config + 4 * 0x1000 + 0x0c,
                                       &word));
    g_assert_cmphex((word >> 16) & 0x80, ==, 0x80);
    g_assert_true(nasid_test_cpu_readl(qts, 0, config + 1 * 0x1000 + 0x0c,
                                       &word));
    g_assert_cmphex((word >> 16) & 0x80, ==, 0);

    /* The EHCI is the first USB bus; the OHCIs name it and take ports. */
    for (unsigned int f = 0; f < 2; f++) {
        g_autofree char *path = g_strdup_printf("/machine/%s",
                                                functions[f].name);
        g_autofree char *master = qom_get_str(qts, path, "masterbus");

        g_assert_cmpstr(master, ==, "usb-bus.0");
        g_assert_cmpuint(qom_get_uint(qts, path, "firstport"), ==, 2 * f);
    }

    g_autofree char *gate = qom_child_type(qts, "/machine",
                                           "io9-fixture-io9-or3");
    g_assert_cmpstr(gate, ==, "or-irq");
    g_assert_null(qom_child_type(qts, "/machine", "io9-fixture-io9-or0"));
    g_assert_null(qom_child_type(qts, "/machine", "io9-fixture-io9-or7"));
    qtest_quit(qts);
    g_unlink(prom);
    g_unlink(data_path);
    g_unlink(clock_path);
}

static void test_ip53_fingerprint_migration(const void *opaque)
{
    const char *destination_fault = opaque;
    bool asymmetric = g_str_equal(destination_fault,
                                  "ip53-asymmetric-swapped");
    bool mismatch = strcmp(destination_fault, "ip53-pic-io9") != 0;
    const char *source_fault = asymmetric ? "ip53-asymmetric" :
        "ip53-pic-io9";
    const char *memory = asymmetric ? "48M" : "64M";
    const char *cpus = asymmetric ? "2" : "1";
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("sn-builder-ip53-migrate-XXXXXX",
                                           &error);
    g_autofree char *prom = g_build_filename(dir, "prom.bin", NULL);
    g_autofree char *from_data = g_build_filename(dir, "from-data.bin", NULL);
    g_autofree char *from_clock = g_build_filename(dir, "from-clock.bin", NULL);
    g_autofree char *to_data = g_build_filename(dir, "to-data.bin", NULL);
    g_autofree char *to_clock = g_build_filename(dir, "to-clock.bin", NULL);
    g_autofree char *from_ram = NULL;
    g_autofree char *to_ram = NULL;
    g_autofree char *stream = g_build_filename(dir, "migration", NULL);
    g_autofree char *uri = g_strdup_printf("file:%s", stream);
    g_autofree char *blank_prom = g_malloc0(0x100000);
    g_autofree char *blank_data = g_malloc0(0x800);
    g_autofree char *blank_clock = g_malloc0(16);
    QTestState *from, *to;
    uint64_t io_registers = IP53_IO_SPACE + UINT64_C(0x1400000);
    uint64_t ioc4_config = IP53_PIC_HEAD0 + UINT64_C(0x21000);
    uint64_t ioc4_memory = IP53_IO_SPACE + UINT64_C(0x21000000);
    uint64_t itte = (UINT64_C(9) << 8) | 2;
    uint64_t value;
    uint8_t ram_byte;
    g_autofree char *from_data_image = NULL;
    g_autofree char *to_data_image = NULL;
    gsize from_data_size, to_data_size;
    uint8_t ram_sentinels[] = { 0xa1, 0xa2 };

    if (mismatch && !g_test_subprocess()) {
        g_test_trap_subprocess(NULL, 30 * G_USEC_PER_SEC, 0);
        g_test_trap_assert_passed();
        g_test_trap_assert_stderr("*IP53 assembly fingerprint mismatch*");
        return;
    }

    g_assert_no_error(error);
    g_assert_true(g_file_set_contents(prom, blank_prom, 0x100000, &error));
    g_assert_no_error(error);
    g_assert_true(g_file_set_contents(from_data, blank_data, 0x800, &error));
    g_assert_no_error(error);
    g_assert_true(g_file_set_contents(to_data, blank_data, 0x800, &error));
    g_assert_no_error(error);
    g_assert_true(g_file_set_contents(from_clock, blank_clock, 16, &error));
    g_assert_no_error(error);
    g_assert_true(g_file_set_contents(to_clock, blank_clock, 16, &error));
    g_assert_no_error(error);
    if (asymmetric) {
        from_ram = create_sized_temp_file("sn-builder-ip53-source-ram-XXXXXX",
                                          48 * MiB);
        from = qtest_initf(
            "-object memory-backend-file,id=memory,mem-path=%s,size=48M,share=on "
            "-M sn-builder-bedrock-test,construction-fault=%s,memory-backend=memory "
            "-m %s -smp %s -cpu R14000 -bios %s "
            "-drive if=none,id=sgi-ds1742-data-fixture-io9,file=%s,format=raw "
            "-drive if=none,id=sgi-ds1742-clock-fixture-io9,file=%s,format=raw "
            "-nodefaults -display none -S", from_ram, source_fault, memory,
            cpus, prom, from_data, from_clock);
    } else {
        from = qtest_initf(
            "-M sn-builder-bedrock-test,construction-fault=%s "
            "-m %s -smp %s -cpu R14000 -bios %s "
            "-drive if=none,id=sgi-ds1742-data-fixture-io9,file=%s,format=raw "
            "-drive if=none,id=sgi-ds1742-clock-fixture-io9,file=%s,format=raw "
            "-nodefaults -display none -S",
            source_fault, memory, cpus, prom, from_data, from_clock);
    }
    if (g_str_equal(destination_fault, "ip53-alt-clock")) {
        g_printerr("IP53 fingerprint descriptor clocks: source="
                   "200000000 Hz destination=150000000 Hz\n");
    }
    if (!mismatch) {
        qtest_writeq(from, io_registers + 0x160, itte);
        g_assert_true(nasid_test_cpu_readq(from, 0, io_registers + 0x160,
                                           &value));
        g_assert_cmphex(value, ==, itte);
        ip53_route_interrupt_to_input(from, 0, 0);
        qtest_writel(from, ioc4_config + 4,
                     PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
        qtest_writel(from, ioc4_config + 0x10, 0x01000000);
        qtest_writel(from, ioc4_memory + 0x10, bswap32(0x40));
        qtest_writel(from, ioc4_memory + 0x300, bswap32(0x80000000));
        qtest_writel(from, ioc4_memory + 0x304, 0);
        qtest_writeb(from, ioc4_memory + 0x87ff8, 0x80);
        qtest_writeb(from, ioc4_memory + 0x87ff9, 0x92);
        qtest_writeb(from, ioc4_memory + 0x87ffa, 0x23);
        qtest_writeb(from, ioc4_memory + 0x87ffb, 0x10);
        qtest_writeb(from, ioc4_memory + 0x87ffc, 0x02);
        qtest_writeb(from, ioc4_memory + 0x87ffd, 0x25);
        qtest_writeb(from, ioc4_memory + 0x87ffe, 0x09);
        qtest_writeb(from, ioc4_memory + 0x87fff, 0x26);
        qtest_writeb(from, ioc4_memory + 0x87ff8, 0x20);
        qtest_writeb(from, ioc4_memory + 0x380 + 3, 3);
        qtest_writeb(from, ioc4_memory + 0x381, 0x02);
        g_assert_cmphex(bswap32(qtest_readl(from, ioc4_memory + 0x008)) &
                        0x40, ==, 0x40);
        g_assert_cmphex(qtest_readq(from, IP53_PI_PENDING) &
                        IP53_PI_PENDING_BIT, ==, IP53_PI_PENDING_BIT);
        g_assert_cmphex(qtest_readb(from, ioc4_memory + 0x87ff9), ==, 0x92);
        g_assert_cmphex(qtest_readl(from, ioc4_memory + 0x300), ==,
                        bswap32(0x80000000));
        g_assert_cmphex(qtest_readb(from, ioc4_memory + 0x380 + 3), ==, 3);
    }
    if (asymmetric) {
        uint8_t source_sentinels[] = { 0x31, 0x32 };
        uint64_t md_config = IP53_IO_SPACE + UINT64_C(0x1000000) +
                             UINT64_C(0x780008);
        uint64_t bank2 = UINT64_C(2) << 30;

        to_ram = create_sized_temp_file("sn-builder-ip53-ram-XXXXXX",
                                        48 * MiB);
        {
            int ram_fd = open(to_ram, O_WRONLY);

            g_assert_cmpint(ram_fd, >=, 0);
            g_assert_cmpint(pwrite(ram_fd, ram_sentinels, 1, 0), ==, 1);
            g_assert_cmpint(pwrite(ram_fd, &ram_sentinels[1], 1,
                                   32 * MiB), ==, 1);
            g_assert_cmpint(close(ram_fd), ==, 0);
        }
        ip53_memory_writeq_cpu(from, 0, md_config, 0x1300);
        ip53_memory_writeq_cpu(from, 1, md_config, 0x1100);
        g_assert_true(qtest_memwrite_cpu(from, 0, bank2,
                                         &source_sentinels[0], 1));
        g_assert_true(qtest_memwrite_cpu(from, 1, bank2,
                                         &source_sentinels[1], 1));
        g_assert_true(qtest_memread_cpu(from, 0, bank2, &ram_byte, 1));
        g_assert_cmphex(ram_byte, ==, source_sentinels[0]);
        g_assert_true(qtest_memread_cpu(from, 1, bank2, &ram_byte, 1));
        g_assert_cmphex(ram_byte, ==, source_sentinels[1]);
    }
    qtest_qmp_assert_success(from,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    sgi_wait_migration_status(from, "completed", 30);
    if (asymmetric) {
        to = qtest_initf(
            "-object memory-backend-file,id=memory,mem-path=%s,size=48M,share=on "
            "-M sn-builder-bedrock-test,construction-fault=%s,memory-backend=memory "
            "-m %s -smp %s -cpu R14000 -bios %s "
            "-drive if=none,id=sgi-ds1742-data-fixture-io9,file=%s,format=raw "
            "-drive if=none,id=sgi-ds1742-clock-fixture-io9,file=%s,format=raw "
            "-nodefaults -display none -S -incoming defer", to_ram,
            destination_fault, memory, cpus, prom, to_data, to_clock);
        {
            uint64_t md_config = IP53_IO_SPACE + UINT64_C(0x1000000) +
                                 UINT64_C(0x780008);
            uint64_t bank2 = UINT64_C(2) << 30;
            uint64_t bank3 = UINT64_C(3) << 30;

            ip53_memory_writeq_cpu(to, 0, md_config, 0x1100);
            ip53_memory_writeq_cpu(to, 1, md_config, 0x1300);
            g_assert_true(qtest_memread_cpu(to, 0, bank2, &ram_byte, 1));
            g_assert_cmphex(ram_byte, ==, ram_sentinels[0]);
            g_assert_true(qtest_memread_cpu(to, 1, bank3, &ram_byte, 1));
        }
        g_assert_cmphex(ram_byte, ==, ram_sentinels[1]);
    } else {
        to = qtest_initf(
            "-M sn-builder-bedrock-test,construction-fault=%s "
            "-m %s -smp %s -cpu R14000 -bios %s "
            "-drive if=none,id=sgi-ds1742-data-fixture-io9,file=%s,format=raw "
            "-drive if=none,id=sgi-ds1742-clock-fixture-io9,file=%s,format=raw "
            "-nodefaults -display none -S "
            "-incoming defer", destination_fault, memory, cpus, prom,
            to_data, to_clock);
    }
    if (mismatch) {
        qtest_set_expected_status(to, EXIT_FAILURE);
    }
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    if (mismatch) {
        qtest_wait_qemu(to);
        if (asymmetric) {
            uint8_t observed[2];
            int ram_fd = open(to_ram, O_RDONLY);

            g_assert_cmpint(ram_fd, >=, 0);
            g_assert_cmpint(pread(ram_fd, &observed[0], 1, 0), ==, 1);
            g_assert_cmpint(pread(ram_fd, &observed[1], 1, 32 * MiB), ==, 1);
            g_assert_cmpint(close(ram_fd), ==, 0);
            g_assert_cmphex(observed[0], ==, ram_sentinels[0]);
            g_assert_cmphex(observed[1], ==, ram_sentinels[1]);
        }
        qtest_qmp_assert_success(from, "{'execute':'quit'}");
        qtest_wait_qemu(from);
    } else {
        sgi_wait_migration_status(to, "completed", 30);
        g_assert_cmphex(qtest_readq(to, IP53_PI_PENDING) &
                        IP53_PI_PENDING_BIT, ==, IP53_PI_PENDING_BIT);
        g_assert_cmphex(bswap32(qtest_readl(to, ioc4_memory + 0x008)) &
                        0x40, ==, 0x40);
        g_assert_true(nasid_test_cpu_readq(to, 0, io_registers + 0x160,
                                           &value));
        g_assert_cmphex(value, ==, itte);
        g_assert_cmphex(qtest_readb(to, ioc4_memory + 0x87ff9), ==, 0x92);
        g_assert_cmphex(qtest_readl(to, ioc4_memory + 0x300), ==,
                        bswap32(0x80000000));
        g_assert_cmphex(qtest_readb(to, ioc4_memory + 0x380 + 3), ==, 3);
        g_assert_cmphex(qtest_readb(to, ioc4_memory + 0x382) & 0x0f,
                        ==, 0x02);
        qtest_writel(to, ioc4_memory + 0x008, bswap32(0x40));
        g_assert_cmphex(bswap32(qtest_readl(to, ioc4_memory + 0x008)) &
                        0x40, ==, 0);
        g_assert_cmphex(qtest_readq(to, IP53_PI_PENDING) &
                        IP53_PI_PENDING_BIT, ==, 0);
        {
            g_autoptr(QDict) status = qtest_qmp_assert_success_ref(to,
                "{'execute':'query-status'}");

            g_test_message("destination state before activation: %s",
                           qdict_get_str(status, "status"));
            g_assert_false(qdict_get_bool(status, "running"));
        }
        qtest_qmp_assert_success(to, "{'execute':'cont'}");
        {
            g_autoptr(QDict) status = qtest_qmp_assert_success_ref(to,
                "{'execute':'query-status'}");

            g_assert_true(qdict_get_bool(status, "running"));
            g_assert_cmpstr(qdict_get_str(status, "status"), ==, "running");
        }
        qtest_qmp_assert_success(to, "{'execute':'quit'}");
        qtest_wait_qemu(to);
        qtest_qmp_assert_success(from, "{'execute':'quit'}");
        qtest_wait_qemu(from);
        g_assert_true(g_file_get_contents(from_data, &from_data_image,
                                          &from_data_size, &error));
        g_assert_no_error(error);
        g_assert_cmpuint(from_data_size, ==, 0x800);
        g_assert_cmphex((uint8_t)from_data_image[0x7f9], ==, 0x92);
        g_assert_cmphex((uint8_t)from_data_image[0x7fa], ==, 0x23);
        g_assert_true(g_file_get_contents(to_data, &to_data_image,
                                          &to_data_size, &error));
        g_assert_no_error(error);
        g_assert_cmpuint(to_data_size, ==, 0x800);
        g_assert_cmphex((uint8_t)to_data_image[0x7f9], ==, 0x92);
        g_assert_cmphex((uint8_t)to_data_image[0x7fa], ==, 0x23);
    }
    qtest_quit(to);
    qtest_quit(from);
    g_unlink(stream);
    g_unlink(to_clock);
    g_unlink(to_data);
    if (to_ram) {
        g_unlink(to_ram);
    }
    if (from_ram) {
        g_unlink(from_ram);
    }
    g_unlink(from_clock);
    g_unlink(from_data);
    g_unlink(prom);
    g_rmdir(dir);
}

static void test_ip53_descriptor_memory_layout(void)
{
    g_autofree char *ram = create_sized_temp_file(
        "sn-builder-ip53-memory-ram-XXXXXX", 48 * MiB);
    g_autofree char *prom = create_sized_temp_file(
        "sn-builder-ip53-memory-prom-XXXXXX", 0x100000);
    g_autofree char *data = create_sized_temp_file(
        "sn-builder-ip53-memory-data-XXXXXX", 0x800);
    g_autofree char *clock = create_sized_temp_file(
        "sn-builder-ip53-memory-clock-XXXXXX", 16);
    QTestState *qts = qtest_initf(
        "-object memory-backend-file,id=memory,mem-path=%s,size=48M,share=on "
        "-M sn-builder-bedrock-test,construction-fault=ip53-asymmetric,"
        "memory-backend=memory "
        "-m 48M -smp 2 -cpu R14000 -bios %s "
        "-drive if=none,id=sgi-ds1742-data-fixture-io9,file=%s,format=raw "
        "-drive if=none,id=sgi-ds1742-clock-fixture-io9,file=%s,format=raw "
        "-nodefaults -display none -S", ram, prom, data, clock);
    const uint64_t node0_size = UINT64_C(32) * MiB;
    const uint64_t node1_size = UINT64_C(16) * MiB;
    const uint64_t node0_md = IP53_IO_SPACE + UINT64_C(0x1000000) +
                              UINT64_C(0x780008);
    const uint64_t node0_bank2 = UINT64_C(2) << 30;
    const uint64_t node0_bank3 = UINT64_C(3) << 30;
    const uint64_t node1_bank2 = node0_bank2;
    const uint64_t bank_windows[] = {
        node0_bank2, node0_bank2 + node0_size / 2 - 1,
        node0_bank3, node0_bank3 + node0_size / 2 - 1,
        node1_bank2, node1_bank2 + node1_size - 1,
    };
    const uint64_t backing_offsets[] = {
        0, node0_size / 2 - 1, node0_size / 2, node0_size - 1,
        node0_size, node0_size + node1_size - 1,
    };
    const unsigned int bank_cpus[] = { 0, 0, 0, 0, 1, 1 };
    const uint8_t sentinels[] = { 0xa0, 0xa1, 0xa2, 0xa3, 0xb0, 0xb1 };
    uint8_t readback[ARRAY_SIZE(sentinels)];
    g_assert_cmpuint(qom_get_uint(qts, "/machine/node0/sn1.node.ram[0]",
                                  "size"), ==, node0_size);
    g_assert_cmpuint(qom_get_uint(qts, "/machine/node1/sn1.node.ram[0]",
                                  "size"), ==, node1_size);
    g_assert_cmpuint(qom_get_uint(qts, "/machine/node0/bedrock",
                                  "installed-bank2-mib"), ==, 16);
    g_assert_cmpuint(qom_get_uint(qts, "/machine/node0/bedrock",
                                  "installed-bank3-mib"), ==, 16);
    g_assert_cmpuint(qom_get_uint(qts, "/machine/node1/bedrock",
                                  "installed-bank2-mib"), ==, 16);
    g_assert_cmpuint(qom_get_uint(qts, "/machine/node1/bedrock",
                                  "installed-bank3-mib"), ==, 0);

    /*
     * Bank bits retain descriptor locations, capacities bound each window,
     * and each CPU accesses its own node through the same local addresses.
     */
    ip53_memory_writeq_cpu(qts, 0, node0_md, 0x1300);
    g_assert_cmphex(ip53_memory_readq_cpu(qts, 0, node0_md), ==, 0x1300);
    ip53_memory_writeq_cpu(qts, 1, node0_md, 0x1100);
    g_assert_cmphex(ip53_memory_readq_cpu(qts, 1, node0_md), ==, 0x1100);
    for (unsigned int i = 0; i < ARRAY_SIZE(sentinels); i++) {
        g_assert_true(qtest_memwrite_cpu(qts, bank_cpus[i], bank_windows[i],
                                         &sentinels[i], 1));
        g_assert_true(qtest_memread_cpu(qts, bank_cpus[i], bank_windows[i],
                                        &readback[i], 1));
        g_assert_cmphex(readback[i], ==, sentinels[i]);
    }
    qtest_quit(qts);
    {
        uint8_t backing[ARRAY_SIZE(sentinels)];
        int ram_fd = open(ram, O_RDONLY);

        g_assert_cmpint(ram_fd, >=, 0);
        for (unsigned int i = 0; i < ARRAY_SIZE(backing_offsets); i++) {
            g_assert_cmpint(pread(ram_fd, &backing[i], 1,
                                  backing_offsets[i]), ==, 1);
            g_assert_cmphex(backing[i], ==, sentinels[i]);
        }
        g_assert_cmpint(close(ram_fd), ==, 0);
    }
    g_unlink(ram);
    g_unlink(prom);
    g_unlink(data);
    g_unlink(clock);
}

static void test_ip53_descriptor_memory_refusals(void)
{
    g_autofree char *data = create_sized_temp_file(
        "sn-builder-ip53-memory-refusal-data-XXXXXX", 0x800);
    g_autofree char *clock = create_sized_temp_file(
        "sn-builder-ip53-memory-refusal-clock-XXXXXX", 16);
    g_autofree char *data_drive = g_strdup_printf(
        "if=none,id=sgi-ds1742-data-fixture-io9,file=%s,format=raw", data);
    g_autofree char *clock_drive = g_strdup_printf(
        "if=none,id=sgi-ds1742-clock-fixture-io9,file=%s,format=raw", clock);
    static const struct {
        const char *fault;
        const char *memory;
        const char *cpus;
        const char *message;
    } cases[] = {
        { "ip53-asymmetric", "47M", "2",
          "descriptor bank total does not match -m" },
        { "ip53-asymmetric-overflow", "48M", "2", "bank total overflows" },
        { "ip53-asymmetric-mixed", "48M", "2",
          "board-kind on a non-Bedrock node" },
        { "ip53-asymmetric-accepted-mismatch", "48M", "2",
          "node 1 has unsupported descriptor memory size of 16 MiB" },
        { "ip53-asymmetric", "48M", "1", "accepts 2 CPUs, not 1" },
    };

    char *machines[G_N_ELEMENTS(cases)];
    const char *argvs[G_N_ELEMENTS(cases)][24];
    RejectSpec specs[G_N_ELEMENTS(cases)];

    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        machines[i] = g_strdup_printf(
            "sn-builder-bedrock-test,construction-fault=%s", cases[i].fault);
        argvs[i][0] = qtest_qemu_binary(NULL);
        argvs[i][1] = "-M";
        argvs[i][2] = machines[i];
        argvs[i][3] = "-m";
        argvs[i][4] = cases[i].memory;
        argvs[i][5] = "-smp";
        argvs[i][6] = cases[i].cpus;
        argvs[i][7] = "-cpu";
        argvs[i][8] = "R14000";
        argvs[i][9] = "-bios";
        argvs[i][10] = "/dev/null";
        argvs[i][11] = "-drive";
        argvs[i][12] = data_drive;
        argvs[i][13] = "-drive";
        argvs[i][14] = clock_drive;
        argvs[i][15] = "-nodefaults";
        argvs[i][16] = "-qtest";
        argvs[i][17] = "stdio";
        argvs[i][18] = "-accel";
        argvs[i][19] = "qtest";
        argvs[i][20] = "-display";
        argvs[i][21] = "none";
        argvs[i][22] = "-S";
        argvs[i][23] = NULL;
        specs[i].args = argvs[i];
        specs[i].message = cases[i].message;
        specs[i].label = cases[i].fault;
    }
    assert_qemu_rejects_batch(specs, G_N_ELEMENTS(cases));
    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_free(machines[i]);
    }
    g_unlink(data);
    g_unlink(clock);
}

static void test_heterogeneous_memory_without_ip53_refused(void)
{
    static const struct {
        const char *machine;
        const char *memory;
        const char *cpus;
        const char *cpu;
    } cases[] = {
        { "sn-builder-bedrock-test,construction-fault=asymmetric-no-ip53",
          "96M", "2", "R14000" },
        { "sn-builder-console-test,construction-fault=heterogeneous-memory",
          "96M", "4", "R10000" },
    };
    const char *argvs[G_N_ELEMENTS(cases)][15];
    RejectSpec specs[G_N_ELEMENTS(cases)];

    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        argvs[i][0] = qtest_qemu_binary(NULL);
        argvs[i][1] = "-M";
        argvs[i][2] = cases[i].machine;
        argvs[i][3] = "-m";
        argvs[i][4] = cases[i].memory;
        argvs[i][5] = "-smp";
        argvs[i][6] = cases[i].cpus;
        argvs[i][7] = "-cpu";
        argvs[i][8] = cases[i].cpu;
        argvs[i][9] = "-bios";
        argvs[i][10] = "/dev/null";
        argvs[i][11] = "-nodefaults";
        argvs[i][12] = "-display";
        argvs[i][13] = "none";
        argvs[i][14] = NULL;
        specs[i].args = argvs[i];
        specs[i].message = "unsupported heterogeneous node memory";
        specs[i].label = cases[i].machine;
    }
    assert_qemu_rejects_batch(specs, G_N_ELEMENTS(cases));
}

static void test_ip53_runtime_permission_refusals(void)
{
    static const struct {
        const char *machine;
        const char *memory;
        const char *cpus;
        const char *cpu;
        const char *message;
        bool qtest;
    } cases[] = {
        { "onyx350", "8G", "4", "R16000",
          "Onyx 350 runtime profile requires explicit "
          "topology selection", false },
        { "tezro", "4G", "4", "R16000",
          "Tezro runtime profile requires explicit topology selection",
          false },
        /* The runtime profile applies by itself; there is no option. */
        { "origin350,ip53-experimental=on", "2G", "4", "R16000",
          "ip53-experimental' not found", false },
        { "onyx4,topology=onyx4-g2n", "8G", "4", "R16000",
          "unknown topology", false },
        { "origin350,topology=origin300-pci-expansion", "2G", "4", "R16000",
          "unknown topology", false },
        { "sn-builder-bedrock-test,construction-fault=ip53-extra-attachment",
          "64M", "1", "R14000",
          "IP53 construction has unowned XIO attachment", true },
        { "sn-builder-bedrock-test,construction-fault=ip53-extra-crossbar",
          "64M", "1", "R14000",
          "IP53 construction does not support XIO crossbars", true },
    };

    const char *bios = shared_blank_file(0x100000);
    const char *data_path = shared_blank_file(0x800);
    const char *clock_path = shared_blank_file(16);
    g_autofree char *data_drive = g_strdup_printf(
        "if=none,id=sgi-ds1742-data-fixture-io9,file=%s,format=raw,"
        "file.locking=off", data_path);
    g_autofree char *clock_drive = g_strdup_printf(
        "if=none,id=sgi-ds1742-clock-fixture-io9,file=%s,format=raw,"
        "file.locking=off", clock_path);
    const char *argvs[G_N_ELEMENTS(cases)][22];
    RejectSpec specs[G_N_ELEMENTS(cases)];

    for (unsigned i = 0; i < G_N_ELEMENTS(cases); i++) {
        unsigned n = 0;

        argvs[i][n++] = qtest_qemu_binary(NULL);
        argvs[i][n++] = "-M";
        argvs[i][n++] = cases[i].machine;
        argvs[i][n++] = "-m";
        argvs[i][n++] = cases[i].memory;
        argvs[i][n++] = "-smp";
        argvs[i][n++] = cases[i].cpus;
        argvs[i][n++] = "-cpu";
        argvs[i][n++] = cases[i].cpu;
        if (cases[i].qtest) {
            argvs[i][n++] = "-bios";
            argvs[i][n++] = bios;
            argvs[i][n++] = "-drive";
            argvs[i][n++] = data_drive;
            argvs[i][n++] = "-drive";
            argvs[i][n++] = clock_drive;
            argvs[i][n++] = "-qtest";
            argvs[i][n++] = "stdio";
            argvs[i][n++] = "-accel";
            argvs[i][n++] = "qtest";
        }
        argvs[i][n++] = "-display";
        argvs[i][n++] = "none";
        argvs[i][n++] = NULL;
        specs[i].args = argvs[i];
        specs[i].message = cases[i].message;
        specs[i].label = cases[i].machine;
    }
    assert_qemu_rejects_batch(specs, G_N_ELEMENTS(cases));
}

static void test_sgi_catalogue_references(void)
{
    static const char *const names[] = {
        "onyx350-base", "onyx350-observed-module",
        "onyx4-g2n", "origin350-reference",
        "tezro-rack-two-enclosure", "tezro-reference",
    };
    QTestState *qts = qtest_init("-M none");
    QDict *resp = qtest_qmp(qts,
        "{ 'execute': 'query-sgi-machines' }");
    QDict *catalogue = qdict_get_qdict(resp, "return");
    QList *references, *topologies, *offerings;
    QListEntry *entry;
    bool found[G_N_ELEMENTS(names)] = { false };

    g_assert_nonnull(catalogue);
    references = qdict_get_qlist(catalogue, "references");
    topologies = qdict_get_qlist(catalogue, "topologies");
    offerings = qdict_get_qlist(catalogue, "offerings");
    g_assert_nonnull(references);
    g_assert_cmpuint(qlist_size(references), >=, G_N_ELEMENTS(names));
    QLIST_FOREACH_ENTRY(references, entry) {
        QDict *reference = qobject_to(QDict, qlist_entry_obj(entry));
        const char *name = qdict_get_str(reference, "name");

        for (size_t i = 0; i < G_N_ELEMENTS(names); i++) {
            if (g_str_equal(name, names[i])) {
                found[i] = true;
                break;
            }
        }
        g_assert_cmpstr(qdict_get_str(reference, "display-name"), !=, "");
        g_assert_cmpstr(qdict_get_str(reference, "description"), !=, "");
    }
    for (size_t i = 0; i < G_N_ELEMENTS(names); i++) {
        g_assert_true(found[i]);
        QLIST_FOREACH_ENTRY(topologies, entry) {
            QDict *topology = qobject_to(QDict, qlist_entry_obj(entry));
            g_assert_cmpstr(qdict_get_str(topology, "name"), !=, names[i]);
        }
        QLIST_FOREACH_ENTRY(offerings, entry) {
            QDict *offering = qobject_to(QDict, qlist_entry_obj(entry));
            g_assert_cmpstr(qdict_get_str(offering, "topology"), !=, names[i]);
        }
    }
    qobject_unref(resp);
    qtest_quit(qts);
}

/* A product without an IP53 runtime profile has no option to ask for one. */
static void test_ip53_runtime_option_is_gone(void)
{
    static const uint8_t debug_probe[] = {
        0x31, 0x42, 0x53, 0x64, 0x75, 0x86, 0x97, 0xa8,
    };
    g_autoptr(GError) err = NULL;
    g_autofree uint8_t *blank = g_malloc0(IP53_TEST_PROM_SIZE);
    g_autofree char *bios = NULL;
    uint8_t debug_bytes[sizeof(debug_probe)];
    QTestState *qts;
    int fd;
    QDict *error;

    memcpy(blank + 0x100000, debug_probe, sizeof(debug_probe));
    fd = g_file_open_tmp("sn-builder-ip53-permission-prom-XXXXXX.bin",
                         &bios, &err);
    g_assert_no_error(err);
    g_assert_cmpint(write(fd, blank, IP53_TEST_PROM_SIZE), ==,
                    IP53_TEST_PROM_SIZE);
    g_assert_cmpint(close(fd), ==, 0);
    qts = qtest_initf("-M origin300 -m 512M -smp 2 -cpu R14000 "
                      "-bios %s -display none", bios);

    g_assert_true(qtest_memread_cpu_debug(
        qts, 0, UINT64_C(0xffffffffbfd00000), debug_bytes,
        sizeof(debug_bytes)));
    g_assert_cmpmem(debug_bytes, sizeof(debug_bytes), debug_probe,
                    sizeof(debug_probe));
    error = qtest_qmp_assert_failure_ref(qts,
        "{'execute':'qom-get','arguments':{'path':'/machine',"
        "'property':'ip53-experimental'}}");
    g_assert_nonnull(strstr(qdict_get_str(error, "desc"), "not found"));
    qobject_unref(error);
    qtest_quit(qts);
    g_unlink(bios);
}


static void test_ip53_runtime_construction(void)
{
    g_autoptr(GError) err = NULL;
    g_autofree char *flash_path = NULL;
    g_autofree char *bedrock = NULL;
    g_autofree char *boot_flash = NULL;
    g_autofree char *pic = NULL;
    g_autofree char *ioc4 = NULL;
    g_autofree char *scsi = NULL;
    g_autofree char *ethernet = NULL;
    g_autofree char *rtc = NULL;
    g_autofree char *data_path = NULL;
    g_autofree char *clock_path = NULL;
    int flash_fd, data_fd, clock_fd;
    QTestState *qts;
    QDict *response;
    QList *cpus;
    const QListEntry *entry;
    unsigned int cpu_count = 0;
    uint64_t board_id;

    flash_fd = g_file_open_tmp("sn-builder-origin350-ip53-flash-XXXXXX",
                               &flash_path, &err);
    g_assert_no_error(err);
    g_assert_cmpint(ftruncate(flash_fd, 16 * 1024 * 1024), ==, 0);
    g_assert_cmpint(close(flash_fd), ==, 0);
    data_fd = g_file_open_tmp("sn-builder-origin350-ip53-data-XXXXXX",
                              &data_path, &err);
    g_assert_no_error(err);
    g_assert_cmpint(ftruncate(data_fd, 0x8000), ==, 0);
    g_assert_cmpint(close(data_fd), ==, 0);
    clock_fd = g_file_open_tmp("sn-builder-origin350-ip53-clock-XXXXXX",
                               &clock_path, &err);
    g_assert_no_error(err);
    g_assert_cmpint(ftruncate(clock_fd, 16), ==, 0);
    g_assert_cmpint(close(clock_fd), ==, 0);
    qts = qtest_initf(
        "-M origin350,topology=origin350-ip53,"
        "nvram0=sgi-ds1742-data-io9,"
        "nvram0-clock=sgi-ds1742-clock-io9 -m 2G -smp 4 "
        "-cpu R16000,"
        "reset-mode=0x009bad85 "
        "-drive if=pflash,index=0,file=%s,format=raw "
        "-drive if=none,id=sgi-ds1742-data-io9,file=%s,format=raw "
        "-drive if=none,id=sgi-ds1742-clock-io9,file=%s,format=raw "
        "-display none -S", flash_path, data_path, clock_path);

    /* A source-field assertion alone would miss a stale runtime projection. */
    g_assert_true(nasid_test_cpu_readq(qts, 0, IP53_BOARD_ID_LOCAL,
                                       &board_id));
    g_assert_cmphex(board_id, ==, 0x2001);
    g_assert_cmphex((board_id >> 12) & 0xf, ==, 2);
    g_assert_cmphex(board_id & 0xfff, ==, 1);
    g_assert_true(nasid_test_cpu_readq(qts, 0, IP53_BOARD_ID_REMOTE,
                                       &board_id));
    g_assert_cmphex(board_id, ==, 0x2001);

    bedrock = qom_child_type(qts, "/machine/node0", "bedrock");
    boot_flash = qom_child_type(qts, "/machine/node0", "boot-flash");
    pic = qom_child_type(qts, "/machine", "pic-pic");
    ioc4 = qom_child_type(qts, "/machine", "io9-io9-d1-f0");
    scsi = qom_child_type(qts, "/machine", "io9-io9-d3-f0");
    ethernet = qom_child_type(qts, "/machine", "io9-io9-d4-f0");
    rtc = qom_child_type(qts, "/machine", "ds1744-io9");
    g_assert_cmpstr(bedrock, ==, "sgi-bedrock");
    g_assert_cmpstr(boot_flash, ==, "sgi-bedrock-flash");
    g_assert_cmpstr(pic, ==, "sgi-pic");
    g_assert_cmpstr(ioc4, ==, "sgi-ioc4");
    g_assert_cmpstr(scsi, ==, "qlogic-isp12160");
    g_assert_cmpstr(ethernet, ==, "bcm570x");
    ip53_bcm_assert_static_device(qts);
    g_assert_cmpstr(rtc, ==, "ds1744");
    g_assert_null(qom_child_type(qts, "/machine/node0", "xbridge"));
    /* Posted error-address completion is established for this crossbar. */
    g_assert_true(qtest_qom_get_bool(qts, "/machine/pic-pic/pxbow",
                                     "complete-posted-error-address-writes"));

    response = qtest_qmp(qts, "{'execute':'query-cpus-fast'}");
    cpus = qdict_get_qlist(response, "return");
    for (entry = qlist_first(cpus); entry; entry = qlist_next(entry)) {
        QDict *cpu = qobject_to(QDict, qlist_entry_obj(entry));
        const char *path = qdict_get_str(cpu, "qom-path");

        g_assert_cmphex(qom_get_uint(qts, path, "reset-mode"), ==,
                        0x009bad85);
        cpu_count++;
    }
    qobject_unref(response);
    g_assert_cmpuint(cpu_count, ==, 4);
    qtest_quit(qts);
    g_unlink(flash_path);
    g_unlink(data_path);
    g_unlink(clock_path);
}

typedef struct IP53RuntimeTestFixture {
    QTestState *qts;
    char *flash_path;
    char *data_path;
    char *clock_path;
} IP53RuntimeTestFixture;

static IP53RuntimeTestFixture *ip53_runtime_test_start_with_binary_profile(
    const char *binary_var, const char *machine, const char *extra,
    const char *cpus, const char *memory, const char *reset_mode);
static IP53RuntimeTestFixture *ip53_runtime_test_start_without_cpu_properties(
    const char *machine, const char *extra, const char *cpus,
    const char *memory);
static IP53RuntimeTestFixture *ip53_runtime_test_start_options(
    const char *binary_var, const char *machine, const char *extra,
    const char *cpus, const char *memory, const char *reset_mode,
    bool explicit_cpu_properties);

static IP53RuntimeTestFixture *ip53_runtime_test_start_with_binary(
    const char *binary_var, const char *machine, const char *extra)
{
    return ip53_runtime_test_start_with_binary_profile(
        binary_var, machine, extra, "4", "2G", "0x009bad85");
}

static IP53RuntimeTestFixture *ip53_runtime_test_start_with_binary_profile(
    const char *binary_var, const char *machine, const char *extra,
    const char *cpus, const char *memory, const char *reset_mode)
{
    return ip53_runtime_test_start_options(
        binary_var, machine, extra, cpus, memory, reset_mode, true);
}

static IP53RuntimeTestFixture *ip53_runtime_test_start_without_cpu_properties(
    const char *machine, const char *extra, const char *cpus,
    const char *memory)
{
    return ip53_runtime_test_start_options(
        NULL, machine, extra, cpus, memory, NULL, false);
}

static IP53RuntimeTestFixture *ip53_runtime_test_start_options(
    const char *binary_var, const char *machine, const char *extra,
    const char *cpus, const char *memory, const char *reset_mode,
    bool explicit_cpu_properties)
{
    g_autoptr(GError) err = NULL;
    g_autofree char *arguments = NULL;
    g_autofree char *cpu = NULL;
    IP53RuntimeTestFixture *fixture = g_new0(IP53RuntimeTestFixture, 1);
    int flash_fd, data_fd, clock_fd;

    flash_fd = g_file_open_tmp("sn-builder-origin350-ip53-test-flash-XXXXXX",
                               &fixture->flash_path, &err);
    g_assert_no_error(err);
    g_assert_cmpint(ftruncate(flash_fd, 16 * 1024 * 1024), ==, 0);
    g_assert_cmpint(close(flash_fd), ==, 0);
    data_fd = g_file_open_tmp("sn-builder-origin350-ip53-test-data-XXXXXX",
                              &fixture->data_path, &err);
    g_assert_no_error(err);
    g_assert_cmpint(ftruncate(data_fd, 0x8000), ==, 0);
    g_assert_cmpint(close(data_fd), ==, 0);
    clock_fd = g_file_open_tmp("sn-builder-origin350-ip53-test-clock-XXXXXX",
                               &fixture->clock_path, &err);
    g_assert_no_error(err);
    g_assert_cmpint(ftruncate(clock_fd, 16), ==, 0);
    g_assert_cmpint(close(clock_fd), ==, 0);
    cpu = explicit_cpu_properties ?
        g_strdup_printf("R16000,reset-mode=%s", reset_mode) :
        g_strdup("R16000");
    arguments = g_strdup_printf(
        "-M %s%s -m %s -smp %s -cpu %s "
        "-drive if=pflash,index=0,file=%s,format=raw "
        "-drive if=none,id=sgi-ds1742-data-io9,file=%s,format=raw "
        "-drive if=none,id=sgi-ds1742-clock-io9,file=%s,format=raw "
        "-display none -S %s", machine,
        ",nvram0=sgi-ds1742-data-io9,nvram0-clock=sgi-ds1742-clock-io9",
        memory, cpus, cpu,
        fixture->flash_path, fixture->data_path,
        fixture->clock_path,
        extra ? extra : "");
    fixture->qts = qtest_init_ext(binary_var, arguments, NULL, true);

    return fixture;
}

static QTestState *ip53_ro_pool_get(const char *machine, const char *extra,
                                    const char *cpus, const char *memory,
                                    const char *reset_mode,
                                    bool explicit_cpu_properties)
{
    g_autofree char *cpu = explicit_cpu_properties ?
        g_strdup_printf("R16000,reset-mode=%s", reset_mode) :
        g_strdup("R16000");

    return ro_pool_getf(
        "-M %s,nvram0=sgi-ds1742-data-io9,nvram0-clock=sgi-ds1742-clock-io9 "
        "-object memory-backend-ram,id=sgi-ram,size=%s,reserve=off "
        "-machine memory-backend=sgi-ram -smp %s -cpu %s "
        "-drive if=pflash,index=0,file=%s,format=raw,file.locking=off "
        "-drive if=none,id=sgi-ds1742-data-io9,file=%s,format=raw,"
        "file.locking=off "
        "-drive if=none,id=sgi-ds1742-clock-io9,file=%s,format=raw,"
        "file.locking=off "
        "-display none -S %s",
        machine, memory, cpus, cpu,
        shared_blank_file(16 * 1024 * 1024),
        shared_blank_file(0x8000),
        shared_blank_file(16),
        extra ? extra : "");
}

static IP53RuntimeTestFixture *ip53_runtime_test_start(const char *machine,
                                                       const char *extra)
{
    return ip53_runtime_test_start_with_binary(NULL, machine, extra);
}

static void ip53_runtime_test_stop(IP53RuntimeTestFixture *fixture);

static void test_onyx4_ip53_compatibility_construction(void)
{
    IP53RuntimeTestFixture *fixture = ip53_runtime_test_start_with_binary_profile(
        NULL, "onyx4", NULL, "4", "8G",
        "0x00edb385");
    QTestState *qts = fixture->qts;
    g_autofree char *pic = qom_child_type(qts, "/machine", "pic-pic");
    g_autofree char *ioc4 = qom_child_type(
        qts, "/machine", "io9-io9-d1-f0");
    g_autofree char *scsi = qom_child_type(
        qts, "/machine", "io9-io9-d3-f0");
    g_autofree char *ethernet = qom_child_type(
        qts, "/machine", "io9-io9-d4-f0");
    g_autofree char *rtc = qom_child_type(qts, "/machine", "ds1744-io9");
    g_autofree char *tree = NULL;
    g_autoptr(QDict) response = NULL;
    g_autoptr(QDict) memory = NULL;
    g_autoptr(QDict) children_response = NULL;
    QList *cpus;
    QList *children;
    const QListEntry *entry;
    unsigned int cpu_count = 0;
    unsigned int io9_endpoint_count = 0;

    children_response = qtest_qmp(qts,
        "{'execute':'qom-list','arguments':{'path':'/machine'}}");
    children = qdict_get_qlist(children_response, "return");
    for (entry = qlist_first(children); entry; entry = qlist_next(entry)) {
        const char *name = qdict_get_str(
            qobject_to(QDict, qlist_entry_obj(entry)), "name");

        if (g_str_has_prefix(name, "io9-")) {
            g_assert_true(g_str_has_prefix(name, "io9-io9-d"));
            io9_endpoint_count++;
        }
    }
    g_assert_cmpuint(io9_endpoint_count, ==, 3);
    memory = qtest_qmp(qts, "{'execute':'query-memory-size-summary'}");
    g_assert_cmpuint(qdict_get_uint(qdict_get_qdict(memory, "return"),
                                    "base-memory"), ==, UINT64_C(8) << 30);
    g_assert_cmphex(qom_get_uint(qts, "/machine/node0", "board-id-word"),
                    ==, 0x2001);
    g_assert_cmpstr(pic, ==, "sgi-pic");
    g_assert_cmpstr(ioc4, ==, "sgi-ioc4");
    g_assert_cmpuint(qom_get_uint(qts, "/machine/pic-pic",
                                  "pxbow-host-widget"), ==, 11);
    g_assert_cmpuint(qom_get_uint(qts, "/machine/node0/bedrock",
                                  "host-widget"), ==, 0xb);
    g_assert_cmpuint(qom_get_uint(qts, "/machine/node0/l1",
                                  "port-speed-first"), ==, 1);
    g_assert_cmpstr(scsi, ==, "qlogic-isp12160");
    g_assert_cmpstr(ethernet, ==, "bcm570x");
    g_assert_cmpstr(rtc, ==, "ds1744");
    g_assert_null(qom_child_type(qts, "/machine", "node1"));
    g_assert_null(qom_child_type(qts, "/machine", "router0"));
    g_assert_null(qom_child_type(qts, "/machine", "pic-g2"));
    tree = qtest_hmp(qts, "info qtree");
    g_assert_null(strstr(tree, "sgi-mgras"));
    g_assert_null(strstr(tree, "sgi-odyssey"));
    g_assert_null(strstr(tree, "sgi-kona"));
    g_assert_null(strstr(tree, "ati-vga"));
    g_assert_cmpuint(qom_get_uint(qts, "/machine/cpu-refclk",
                                  "qtest-clock-period"), ==,
                     CLOCK_PERIOD_FROM_HZ(1000000000));

    response = qtest_qmp(qts, "{'execute':'query-cpus-fast'}");
    cpus = qdict_get_qlist(response, "return");
    for (entry = qlist_first(cpus); entry; entry = qlist_next(entry)) {
        QDict *cpu = qobject_to(QDict, qlist_entry_obj(entry));
        const char *path = qdict_get_str(cpu, "qom-path");

        g_assert_cmphex(qom_get_uint(qts, path, "reset-mode"), ==,
                        0x00edb385);
        cpu_count++;
    }
    g_assert_cmpuint(cpu_count, ==, 4);
    ip53_runtime_test_stop(fixture);
}

/* The G2 PIC is at widget 10, so the host's own port is 11. */
static void test_onyx4_g2_pipes(void)
{
    IP53RuntimeTestFixture *fixture =
        ip53_runtime_test_start_with_binary_profile(
        NULL, "onyx4,topology=onyx4-g2",
        "-device ati-r300,bus=pic-g2-head-0.0,addr=1,product=x1 "
        "-device ati-r300,bus=pic-g2-head-1.0,addr=1,product=x2",
        "4", "8G", "0x00edb385");
    QTestState *qts = fixture->qts;
    g_autofree char *g2 = qom_child_type(qts, "/machine", "pic-g2");
    g_autofree char *io9 = qom_child_type(qts, "/machine", "pic-pic");
    g_autofree char *tree = qtest_hmp(qts, "info qtree");
    const char *pipe;

    g_assert_cmpstr(g2, ==, "sgi-pic");
    g_assert_cmpstr(io9, ==, "sgi-pic");
    g_assert_cmpuint(qom_get_uint(qts, "/machine/pic-g2", "pxbow-pic-widget"),
                     ==, 10);
    g_assert_cmpuint(qom_get_uint(qts, "/machine/pic-g2",
                                  "pxbow-host-widget"), ==, 11);
    g_assert_cmpuint(qom_get_uint(qts, "/machine/pic-pic",
                                  "pxbow-host-widget"), ==, 11);
    g_assert_cmpuint(qom_get_uint(qts, "/machine/node0/bedrock",
                                  "host-widget"), ==, 0xb);
    pipe = strstr(tree, "bus: pic-g2-head-0.0");
    g_assert_nonnull(pipe);
    g_assert_nonnull(strstr(pipe, "dev: ati-r300, id \"\""));
    g_assert_nonnull(strstr(tree, "bus: pic-g2-head-1.0"));
    g_assert_nonnull(strstr(tree, "dev: ati-r300"));
    ip53_runtime_test_stop(fixture);
}

static void test_tezro_two_four_processor_board_builds_two_pic_hosts(void)
{
    IP53RuntimeTestFixture *fixture =
        ip53_runtime_test_start_with_binary_profile(
        NULL, "tezro,topology=tezro-ip53", NULL,
        "4", "4G", "0x009bad85");
    g_autofree char *pic_b = qom_child_type(fixture->qts, "/machine",
                                           "pic-pic-xio-b");
    g_autofree char *pic_f = qom_child_type(fixture->qts, "/machine",
                                           "pic-pic-xio-f");
    QTestState *qts = fixture->qts;
    g_autoptr(QDict) response = NULL;
    QList *cpus;
    const QListEntry *entry;
    uint64_t widget_b = IP53_IO_SPACE + UINT64_C(11) * UINT64_C(0x1000000);
    uint64_t widget_f = IP53_IO_SPACE + UINT64_C(15) * UINT64_C(0x1000000);
    uint64_t pic_b_route = widget_b + UINT64_C(0x130);
    uint64_t pic_f_route = widget_f + UINT64_C(0x130);
    uint32_t aux;
    unsigned int cpu_count = 0;
    static const uint16_t bank_mib[] = { 1024, 1024, 512, 512, 512, 512, 0, 0 };

    g_assert_cmpstr(pic_b, ==, "sgi-pic");
    g_assert_cmpstr(pic_f, ==, "sgi-pic");
    g_assert_cmphex(qom_get_uint(qts, "/machine/node0", "board-id-word"),
                    ==, 0x2001);
    g_assert_cmphex(qom_get_uint(qts, "/machine/node0", "l1-type-code"),
                    ==, 0x39);
    for (unsigned int bank = 0; bank < G_N_ELEMENTS(bank_mib); bank++) {
        g_autofree char *property = g_strdup_printf("installed-bank%u-mib",
                                                     bank);
        g_assert_cmpuint(qom_get_uint(qts, "/machine/node0/bedrock", property),
                         ==, bank_mib[bank]);
    }

    response = qtest_qmp(qts, "{'execute':'query-cpus-fast'}");
    cpus = qdict_get_qlist(response, "return");
    for (entry = qlist_first(cpus); entry; entry = qlist_next(entry)) {
        QDict *cpu = qobject_to(QDict, qlist_entry_obj(entry));
        const char *path = qdict_get_str(cpu, "qom-path");

        g_assert_cmphex(qom_get_uint(qts, path, "reset-mode"), ==,
                        0x009bad85);
        cpu_count++;
    }
    g_assert_cmpuint(cpu_count, ==, 4);
    g_assert_cmpuint(qom_get_uint(qts, "/machine/cpu-refclk",
                                  "qtest-clock-period"), ==,
                     CLOCK_PERIOD_FROM_HZ(700000000));

    /* Widget zero shows both PICs present: the second PIC is link 11. */
    g_assert_true(nasid_test_cpu_readl(qts, 0, IP53_IO_SPACE + 0x2fc, &aux));
    g_assert_cmphex(aux & (1U << 5), ==, 1U << 5);
    g_assert_true(nasid_test_cpu_readl(qts, 0, IP53_IO_SPACE + 0x1fc, &aux));
    g_assert_cmphex(aux & (1U << 5), ==, 1U << 5);
    g_assert_cmphex(qtest_readl(qts, widget_f + 0x21000), ==,
                    UINT32_C(0x100a10a9));
    g_assert_cmphex(qtest_readl(qts, widget_f + 0x21008) & 0xff, ==, 0x53);
    g_assert_cmphex(qtest_readl(qts, widget_f + 0x23000), ==,
                    UINT32_C(0x12161077));
    g_assert_cmphex(qtest_readl(qts, widget_f + 0x23008) & 0xff, ==, 0x06);
    g_assert_cmphex(qtest_readl(qts, widget_f + 0x24000), ==,
                    UINT32_C(0x164514e4));
    g_assert_cmphex(qtest_readl(qts, widget_f + 0x24008) & 0xff, ==, 0x00);
    /* The second PIC has no device in window 1: the read fails. */
    g_assert_false(nasid_test_cpu_readl(qts, 0, widget_b + 0x21000, &aux));

    /* Separate PICs retain and reset their own interrupt-route registers. */
    qtest_writeq(qts, pic_b_route, UINT64_C(0x1122334455667788));
    qtest_writeq(qts, pic_f_route, UINT64_C(0xfedcba9876543210));
    g_assert_cmphex(qtest_readq(qts, pic_b_route), ==,
                    UINT64_C(0x1122334455667788));
    g_assert_cmphex(qtest_readq(qts, pic_f_route), ==,
                    UINT64_C(0xfedcba9876543210));
    qtest_qmp_assert_success(qts, "{'execute':'system_reset'}");
    g_assert_cmphex(qtest_readq(qts, pic_b_route), ==, 0);
    g_assert_cmphex(qtest_readq(qts, pic_f_route), ==, 0);
    ip53_runtime_test_stop(fixture);
}

/*
 * The second PIC of a two- or four-processor Tezro board on widget 0's
 * crossbar (docs/system/mips/sgi/hardware/pic.rst, "Widget 0"). Link n's
 * registers start at 0x100 + (n - 8) * 0x40 in widget 0, and the PROM
 * reads the low word of each doubleword, so a register's address here is
 * its word address.
 */
#define TEZRO_WIDGET(n) (IP53_IO_SPACE + (uint64_t)(n) * UINT64_C(0x1000000))
#define TEZRO_LINK(n, offset) (0x100 + ((n) - 8) * 0x40 + (offset))
#define TEZRO_LINK_CONTROL 0x0c
#define TEZRO_LINK_STATUS 0x14
#define TEZRO_LINK_ARB_UPPER 0x1c
#define TEZRO_LINK_ARB_LOWER 0x24
#define TEZRO_LINK_STATUS_CLEAR 0x2c
#define TEZRO_LINK_RESET 0x34
#define TEZRO_LINK_AUX 0x3c
#define TEZRO_MULTI_MACHINE "tezro,topology=tezro-ip53"

static IP53RuntimeTestFixture *tezro_multi_start(void)
{
    return ip53_runtime_test_start_with_binary_profile(
        NULL, TEZRO_MULTI_MACHINE, NULL, "4", "4G", "0x009bad85");
}

static uint32_t tezro_widget_zero(QTestState *qts, uint64_t offset)
{
    uint32_t value = 0;

    g_assert_true(nasid_test_cpu_readl(qts, 0, IP53_IO_SPACE + offset,
                                       &value));
    return value;
}

static bool tezro_link_alive(QTestState *qts, unsigned int link)
{
    return tezro_widget_zero(qts, TEZRO_LINK(link, TEZRO_LINK_STATUS)) &
           (1U << 31);
}

static bool tezro_link_present(QTestState *qts, unsigned int link)
{
    return tezro_widget_zero(qts, TEZRO_LINK(link, TEZRO_LINK_AUX)) &
           (1U << 5);
}

/* Links 8 to 15 that read both alive and present. */
static unsigned int tezro_live_links(QTestState *qts)
{
    unsigned int live = 0;

    for (unsigned int link = 8; link < 16; link++) {
        if (tezro_link_alive(qts, link) && tezro_link_present(qts, link)) {
            live |= 1U << link;
        }
    }
    return live;
}

static void tezro_assert_two_pic_links(QTestState *qts)
{
    uint32_t identity = tezro_widget_zero(qts, 4);

    /* Widget 0: bit 0, manufacturer 0, part 0xd100 (inferred for Tezro). */
    g_assert_cmphex(identity & 1, ==, 1);
    g_assert_cmphex((identity >> 1) & 0x7ff, ==, 0);
    g_assert_cmphex((identity >> 12) & 0xffff, ==, 0xd100);
    /* The hub, the second PIC and the IO9 PIC; nothing else is fitted. */
    g_assert_cmphex(tezro_live_links(qts), ==,
                    (1U << 10) | (1U << 11) | (1U << 15));
    for (unsigned int link = 10; link < 16; link++) {
        uint32_t aux = tezro_widget_zero(qts, TEZRO_LINK(link, TEZRO_LINK_AUX));

        if (link != 10 && link != 11 && link != 15) {
            continue;
        }
        g_assert_cmphex(aux & (1U << 5), ==, 1U << 5);
        g_assert_cmphex(aux & (1U << 6), ==, 0);
    }
    /* Bit 0 set would make the PROM skip the link; bit 2 is unknown. */
    g_assert_cmphex(tezro_widget_zero(qts,
        TEZRO_LINK(11, TEZRO_LINK_ARB_UPPER)) & 5, ==, 0);
    g_assert_cmphex(tezro_widget_zero(qts,
        TEZRO_LINK(15, TEZRO_LINK_ARB_UPPER)) & 5, ==, 0);
}

/* Links 10, 11 and 15 are live from reset and the others are empty. */
static void test_tezro_second_pic_link_is_live_from_reset(void)
{
    IP53RuntimeTestFixture *fixture = tezro_multi_start();
    QTestState *qts = fixture->qts;
    g_autoptr(QDict) failure = NULL;

    tezro_assert_two_pic_links(qts);
    g_assert_cmphex(qom_get_uint(qts, "/machine/pic-pic-xio-f/pxbow",
                                 "links-alive"), ==, 0x8c00);

    /* The second PIC is a link of the IO9 PIC's crossbar, not a crossbar. */
    failure = qtest_qmp_assert_failure_ref(qts,
        "{'execute':'qom-get','arguments':{'path':"
        "'/machine/pic-pic-xio-b/pxbow','property':'links-present'}}");
    g_assert_nonnull(failure);

    qtest_qmp_assert_success(qts, "{'execute':'system_reset'}");
    tezro_assert_two_pic_links(qts);
    ip53_runtime_test_stop(fixture);
}

/* The PROM's bring-up of a link: clear word, control, then arbitration. */
static void test_tezro_second_pic_link_bringup(void)
{
    IP53RuntimeTestFixture *fixture = tezro_multi_start();
    QTestState *qts = fixture->qts;

    (void)tezro_widget_zero(qts, TEZRO_LINK(11, TEZRO_LINK_STATUS_CLEAR));
    qtest_writel(qts, IP53_IO_SPACE + TEZRO_LINK(11, TEZRO_LINK_CONTROL),
                 0x00080000);
    qtest_writel(qts, IP53_IO_SPACE + TEZRO_LINK(11, TEZRO_LINK_ARB_UPPER), 0);
    qtest_writel(qts, IP53_IO_SPACE + TEZRO_LINK(11, TEZRO_LINK_ARB_LOWER), 0);
    g_assert_true(tezro_link_alive(qts, 11));
    g_assert_true(tezro_link_present(qts, 11));
    g_assert_cmphex((tezro_widget_zero(qts,
        TEZRO_LINK(11, TEZRO_LINK_CONTROL)) >> 18) & 0x1f, ==, 2);

    qtest_writel(qts, IP53_IO_SPACE + TEZRO_LINK(11, TEZRO_LINK_CONTROL),
                 3U << 18);
    g_assert_cmphex((tezro_widget_zero(qts,
        TEZRO_LINK(11, TEZRO_LINK_CONTROL)) >> 18) & 0x1f, ==, 3);
    g_assert_true(tezro_link_alive(qts, 11));
    g_assert_true(tezro_link_present(qts, 11));
    ip53_runtime_test_stop(fixture);
}

static void tezro_assert_pic_identity(QTestState *qts, uint64_t widget,
                                      uint32_t head0_part)
{
    for (unsigned int head = 0; head < 2; head++) {
        uint32_t identity = 0;

        g_assert_true(nasid_test_cpu_readl(qts, 0,
            widget + head * UINT64_C(0x800000) + 4, &identity));
        g_assert_cmphex(identity & 1, ==, 1);
        g_assert_cmphex((identity >> 1) & 0x7ff, ==, 0x24);
        g_assert_cmphex((identity >> 12) & 0xffff, ==,
                        head0_part + head * 0x10);
        /* ASIC BRIDGE revision 3, as the PROM inventory prints it. */
        g_assert_cmphex(identity >> 28, ==, 3);
    }
}

/* Widget 11 answers as a PIC of its own; widget 15 keeps its identity. */
static void test_tezro_second_pic_identity_and_control(void)
{
    IP53RuntimeTestFixture *fixture = tezro_multi_start();
    QTestState *qts = fixture->qts;
    static const uint64_t widgets[] = { 11, 15 };

    /* Which of the two parts widget 11 is stays unknown; 0xd102 is chosen. */
    tezro_assert_pic_identity(qts, TEZRO_WIDGET(11), 0xd102);
    tezro_assert_pic_identity(qts, TEZRO_WIDGET(15), 0xd102);

    /* Both heads of both PICs take the PROM's 32-bit control-word write. */
    for (unsigned int w = 0; w < G_N_ELEMENTS(widgets); w++) {
        for (unsigned int head = 0; head < 2; head++) {
            uint64_t control = TEZRO_WIDGET(widgets[w]) +
                               head * UINT64_C(0x800000) + 0x24;
            uint32_t value = 0;

            g_assert_true(nasid_test_cpu_readl(qts, 0, control, &value));
            value = (value & ~0xf000U) | 0x4000;
            qtest_writel(qts, control, value);
            g_assert_true(nasid_test_cpu_readl(qts, 0, control, &value));
            g_assert_cmphex(value & 0xf000, ==, 0x4000);
        }
    }
    ip53_runtime_test_stop(fixture);
}

/* The second PIC has no devices, and the IO9 PIC has an empty window 2. */
static void test_tezro_empty_windows_fail(void)
{
    IP53RuntimeTestFixture *fixture = tezro_multi_start();
    QTestState *qts = fixture->qts;
    uint64_t widget_b = TEZRO_WIDGET(11);
    uint64_t widget_f = TEZRO_WIDGET(15);
    uint32_t word = 0;
    uint64_t view = 0;

    /* Four-processor Tezro: widget 11 head 0, windows 1 to 4 are empty. */
    for (unsigned int window = 1; window <= 4; window++) {
        qtest_writel(qts, widget_b + 0x114, 0x41);
        g_assert_false(nasid_test_cpu_readl(qts, 0,
            widget_b + 0x20000 + window * 0x1000, &word));
        g_assert_true(nasid_test_cpu_readq(qts, 0, widget_b + 0x170, &view));
        g_assert_cmphex(view & (1U << 11), ==, 1U << 11);
        g_assert_true(nasid_test_cpu_readl(qts, 0, widget_b + 0x174, &word));
        g_assert_cmphex(word & (1U << 11), ==, 1U << 11);
        /* The PROM probes with every enable clear: status stays clear. */
        g_assert_true(nasid_test_cpu_readl(qts, 0, widget_b + 0x104, &word));
        g_assert_cmphex(word & (1U << 11), ==, 0);
    }

    /* A write to an empty window goes nowhere and records nothing. */
    qtest_writel(qts, widget_b + 0x114, 0x41);
    qtest_writel(qts, widget_b + 0x22004, 0x6);
    g_assert_true(nasid_test_cpu_readq(qts, 0, widget_b + 0x170, &view));
    g_assert_cmphex(view, ==, 0);

    /* The IO9 PIC: its four devices answer, device 2 as the TI bridge. */
    g_assert_true(nasid_test_cpu_readl(qts, 0, widget_f + 0x21000, &word));
    g_assert_cmphex(word, ==, UINT32_C(0x100a10a9));
    g_assert_true(nasid_test_cpu_readl(qts, 0, widget_f + 0x23000, &word));
    g_assert_cmphex(word, ==, UINT32_C(0x12161077));
    g_assert_true(nasid_test_cpu_readl(qts, 0, widget_f + 0x24000, &word));
    g_assert_cmphex(word, ==, UINT32_C(0x164514e4));
    g_assert_true(nasid_test_cpu_readl(qts, 0, widget_f + 0x22000, &word));
    g_assert_cmphex(word, ==, UINT32_C(0xac28104c));
    g_assert_false(nasid_test_cpu_readl(qts, 0, widget_f + 0x25000, &word));
    g_assert_true(nasid_test_cpu_readq(qts, 0, widget_f + 0x170, &view));
    g_assert_cmphex(view & (1U << 11), ==, 1U << 11);
    ip53_runtime_test_stop(fixture);
}

static void tezro_pulse(QTestState *qts, unsigned int link)
{
    qtest_writel(qts, IP53_IO_SPACE + TEZRO_LINK(link, TEZRO_LINK_RESET), 0);
}

static void tezro_finish_pulse(QTestState *qts)
{
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    qtest_clock_step(qts, 20);
    qtest_qmp_assert_success(qts, "{'execute':'stop'}");
}

/*
 * A link reset shows that link not alive for the pulse and leaves every other
 * link alive; the widget's registers survive it. The crossbar model keeps a
 * link that restores alive carrying traffic through the pulse (see
 * sgi_xbow_carries()), so only the status shows it and a read of the widget
 * still completes. That completed read goes beyond the manual, which states no
 * rule for a read during the pulse: it is the crossbar model's behaviour,
 * pinned here, not a hardware fact. A model that failed the read would need a
 * crossbar change this suite does not make. The 20 ns pulse is the crossbar
 * model's too, not a Tezro measurement.
 */
static void test_tezro_link_reset_isolates_widgets(void)
{
    /* The second PIC, the IO9 PIC and the hub, in turn. */
    static const unsigned int links[] = { 11, 15, 10 };
    IP53RuntimeTestFixture *fixture = tezro_multi_start();
    QTestState *qts = fixture->qts;
    uint64_t pattern = UINT64_C(0x1122334455667788);
    uint64_t value = 0;

    for (unsigned int i = 0; i < G_N_ELEMENTS(links); i++) {
        unsigned int link = links[i];
        uint64_t widget_b_register = TEZRO_WIDGET(11) + 0x130;

        qtest_writeq(qts, widget_b_register, pattern + i);
        tezro_pulse(qts, link);
        g_assert_false(tezro_link_alive(qts, link));
        for (unsigned int other = 10; other < 16; other++) {
            if (other != link && (other == 10 || other == 11 || other == 15)) {
                g_assert_true(tezro_link_alive(qts, other));
                g_assert_true(tezro_link_present(qts, other));
            }
        }
        g_assert_true(nasid_test_cpu_readq(qts, 0, widget_b_register, &value));
        g_assert_cmphex(value, ==, pattern + i);
        if (link == 11) {
            /* The IO9 PIC on link 15 stays up while link 11 resets. */
            g_assert_true(nasid_test_cpu_readq(qts, 0,
                                               TEZRO_WIDGET(15) + 0x20,
                                               &value));
        }
        tezro_finish_pulse(qts);
        g_assert_true(nasid_test_cpu_readq(qts, 0, widget_b_register, &value));
        g_assert_cmphex(value, ==, pattern + i);
        g_assert_cmphex(tezro_live_links(qts), ==,
                        (1U << 10) | (1U << 11) | (1U << 15));
    }
    ip53_runtime_test_stop(fixture);
}

/* One PIC on a one-processor board: no link 11, and widget 11 faults. */
static void test_tezro_one_processor_board_has_one_pic(void)
{
    IP53RuntimeTestFixture *fixture =
        ip53_runtime_test_start_with_binary_profile(
        NULL, "tezro,topology=tezro-one-processor", NULL,
        "1", "4G", "0x009bad85");
    QTestState *qts = fixture->qts;
    uint32_t word = 0;

    g_assert_cmphex(tezro_live_links(qts), ==, (1U << 10) | (1U << 15));
    g_assert_false(tezro_link_alive(qts, 11));
    g_assert_false(tezro_link_present(qts, 11));
    g_assert_false(nasid_test_cpu_readl(qts, 0, TEZRO_WIDGET(11) + 4, &word));
    g_assert_true(nasid_test_cpu_readl(qts, 0, TEZRO_WIDGET(15) + 4, &word));
    ip53_runtime_test_stop(fixture);
}

/*
 * PCI interrupt routing on the heads that carry no IO9: the second PIC's two
 * heads and the IO9 PIC's other head. This pins the model's wiring, the
 * software convention of the PIC manual page's Interrupts section, not board
 * traces.
 *
 * Each (head, input) pair is programmed to its own Bedrock level, so the
 * processor-interface pending word names exactly which inputs delivered a
 * packet. Every test device calls pci_set_irq() through its "test-irq"
 * input, as an adapter's own interrupt line does.
 */
#define TEZRO_INTX_LEVEL_BASE 0x20
#define TEZRO_INTX_LEVELS_MASK (UINT64_C(0xffffff) << TEZRO_INTX_LEVEL_BASE)

typedef struct TezroIntxHead {
    const char *bus;
    uint64_t base;
} TezroIntxHead;

static const TezroIntxHead tezro_intx_heads[] = {
    { "pic-pic-xio-b-head-0.0", TEZRO_WIDGET(11) },
    { "pic-pic-xio-b-head-1.0", TEZRO_WIDGET(11) + UINT64_C(0x800000) },
    { "pic-pic-xio-f-head-1.0", TEZRO_WIDGET(15) + UINT64_C(0x800000) },
};

#define TEZRO_INTX_IO9_HEAD (TEZRO_WIDGET(15))

static unsigned int tezro_intx_level(unsigned int head, unsigned int input)
{
    return TEZRO_INTX_LEVEL_BASE + head * 8 + input;
}

static char *tezro_intx_devices(unsigned int pin)
{
    GString *args = g_string_new(NULL);

    for (unsigned int head = 0; head < G_N_ELEMENTS(tezro_intx_heads);
         head++) {
        for (unsigned int device = 1; device <= 4; device++) {
            g_string_append_printf(args,
                "-device sgi-bridge-dma-test,id=intx-h%u-d%u,bus=%s,"
                "addr=%u,interrupt-pin=%u ", head, device,
                tezro_intx_heads[head].bus, device, pin);
        }
    }
    return g_string_free(args, FALSE);
}

static void tezro_intx_program(QTestState *qts, unsigned int head,
                               uint64_t enable)
{
    uint64_t base = tezro_intx_heads[head].base;

    for (unsigned int input = 0; input < 8; input++) {
        qtest_writeq(qts, base + 0x130 + input * sizeof(uint64_t),
                     ((uint64_t)tezro_intx_level(head, input) << 48) |
                     IP53_PI_INTERRUPT_ADDRESS);
    }
    qtest_writeq(qts, base + 0x108, enable);
    qtest_writeq(qts, base + 0x118, enable);
}

static void tezro_intx_set(QTestState *qts, unsigned int head,
                           unsigned int device, bool level)
{
    g_autofree char *path = g_strdup_printf(
        "/machine/peripheral/intx-h%u-d%u", head, device);

    qtest_set_irq_in(qts, path, "test-irq", 0, level);
}

static uint64_t tezro_intx_pending(QTestState *qts)
{
    return qtest_readq(qts, IP53_PI_PENDING) & TEZRO_INTX_LEVELS_MASK;
}

static void tezro_intx_assert_quiet(QTestState *qts)
{
    g_assert_cmphex(tezro_intx_pending(qts), ==, 0);
    for (unsigned int head = 0; head < G_N_ELEMENTS(tezro_intx_heads);
         head++) {
        g_assert_cmphex(qtest_readq(qts, tezro_intx_heads[head].base + 0x100),
                        ==, 0);
    }
}

/* pin is the PCI pin, 1 to 4 for INTA to INTD. */
static void test_tezro_free_head_intx(const void *data)
{
    unsigned int pin = GPOINTER_TO_UINT(data);
    g_autofree char *devices = tezro_intx_devices(pin);
    IP53RuntimeTestFixture *fixture =
        ip53_runtime_test_start_with_binary_profile(
        NULL, TEZRO_MULTI_MACHINE, devices, "4", "4G", "0x009bad85");
    QTestState *qts = fixture->qts;
    uint64_t io9_status = qtest_readq(qts, TEZRO_INTX_IO9_HEAD + 0x100);

    for (unsigned int head = 0; head < G_N_ELEMENTS(tezro_intx_heads);
         head++) {
        tezro_intx_program(qts, head, 0xff);
    }
    tezro_intx_assert_quiet(qts);

    for (unsigned int head = 0; head < G_N_ELEMENTS(tezro_intx_heads);
         head++) {
        for (unsigned int device = 1; device <= 4; device++) {
            /* INTA and INTC take d - 1, INTB and INTD (d - 1) XOR 4. */
            unsigned int input = (device - 1) ^ (pin % 2 == 0 ? 4 : 0);
            uint64_t base = tezro_intx_heads[head].base;

            tezro_intx_set(qts, head, device, true);
            g_assert_cmphex(qtest_readq(qts, base + 0x100), ==,
                            UINT64_C(1) << input);
            g_assert_cmphex(tezro_intx_pending(qts), ==,
                            UINT64_C(1) << tezro_intx_level(head, input));
            for (unsigned int other = 0;
                 other < G_N_ELEMENTS(tezro_intx_heads); other++) {
                if (other != head) {
                    g_assert_cmphex(qtest_readq(qts,
                        tezro_intx_heads[other].base + 0x100), ==, 0);
                }
            }
            g_assert_cmphex(qtest_readq(qts, TEZRO_INTX_IO9_HEAD + 0x100),
                            ==, io9_status);

            /* Status latches until cleared; lowering drops only the level. */
            tezro_intx_set(qts, head, device, false);
            g_assert_cmphex(tezro_intx_pending(qts), ==, 0);
            g_assert_cmphex(qtest_readq(qts, base + 0x100), ==,
                            UINT64_C(1) << input);
            qtest_writeq(qts, base + 0x110, UINT64_C(1) << input);
            tezro_intx_assert_quiet(qts);
        }
    }
    ip53_runtime_test_stop(fixture);
}

/* A masked input sets status when its line rises but sends no packet. */
static void test_tezro_free_head_intx_masked(void)
{
    g_autofree char *devices = tezro_intx_devices(1);
    IP53RuntimeTestFixture *fixture =
        ip53_runtime_test_start_with_binary_profile(
        NULL, TEZRO_MULTI_MACHINE, devices, "4", "4G", "0x009bad85");
    QTestState *qts = fixture->qts;

    for (unsigned int head = 0; head < G_N_ELEMENTS(tezro_intx_heads);
         head++) {
        uint64_t base = tezro_intx_heads[head].base;

        tezro_intx_program(qts, head, 0);
        tezro_intx_set(qts, head, 2, true);
        g_assert_cmphex(qtest_readq(qts, base + 0x100), ==, 1U << 1);
        g_assert_cmphex(tezro_intx_pending(qts), ==, 0);
        tezro_intx_set(qts, head, 2, false);
        qtest_writeq(qts, base + 0x110, 1U << 1);
        g_assert_cmphex(qtest_readq(qts, base + 0x100), ==, 0);
        g_assert_cmphex(tezro_intx_pending(qts), ==, 0);
    }
    ip53_runtime_test_stop(fixture);
}

/*
 * Each Tezro interface board is a topology of its own: the one-processor
 * board has one PIC, the two/four-processor board two.
 */
static void test_tezro_board_follows_topology(void)
{
    static const struct {
        const char *topology;
        const char *cpus;
        bool second_pic;
    } boards[] = {
        { "tezro-one-processor", "1", false },
        { "tezro-ip53", "2", true },
        { "tezro-ip53", "4", true },
    };

    for (size_t i = 0; i < G_N_ELEMENTS(boards); i++) {
        g_autofree char *machine = g_strdup_printf(
            "tezro,topology=%s", boards[i].topology);
        QTestState *qts = ip53_ro_pool_get(machine, NULL, boards[i].cpus,
                                           "4G", "0x009bad85", true);
        g_autofree char *pic_b = qom_child_type(qts, "/machine",
                                               "pic-pic-xio-b");
        g_autofree char *pic_f = qom_child_type(qts, "/machine",
                                               "pic-pic-xio-f");

        g_assert_cmpstr(pic_f, ==, "sgi-pic");
        g_assert_cmpstr(pic_b, ==, boards[i].second_pic ? "sgi-pic" : NULL);
    }
}

/*
 * Both Tezro interface boards take the optional V12 by -device: the guide
 * gives each a VPro XIO connector, and the slot is widget 12 on both.
 */
static void test_tezro_v12_on_both_boards(void)
{
    static const struct {
        const char *machine;
        const char *cpus;
    } boards[] = {
        { "tezro,topology=tezro-one-processor", "1" },
        { "tezro,topology=tezro-ip53", "4" },
    };

    for (size_t i = 0; i < G_N_ELEMENTS(boards); i++) {
        IP53RuntimeTestFixture *fixture =
            ip53_runtime_test_start_with_binary_profile(
                NULL, boards[i].machine,
                "-device sgi-odyssey,slot=widget-12,product=v12",
                boards[i].cpus, "4G", "0x009bad85");
        g_autofree char *product = qom_get_str(
            fixture->qts, "/machine/module0/widget-12", "product");

        g_assert_cmpstr(product, ==, "v12");
        ip53_runtime_test_stop(fixture);
    }
}

static void test_tezro_named_serial_profiles_build(void)
{
    static const struct {
        const char *topology;
        const char *cpus;
    } profiles[] = {
        { "tezro-one-processor", "1" },
        { "tezro-ip53", "4" },
        { "tezro-rack-ip53", "1" },
    };

    for (size_t i = 0; i < G_N_ELEMENTS(profiles); i++) {
        g_autofree char *machine = g_strdup_printf(
            "tezro,topology=%s", profiles[i].topology);
        QTestState *qts = ip53_ro_pool_get(machine, NULL, profiles[i].cpus,
                                           "4G", "0x009bad85", true);
        g_autofree char *pic = qom_child_type(
            qts, "/machine", "pic-pic-xio-f");

        g_assert_cmpstr(pic, ==, "sgi-pic");
    }
}

/* The IO9 BCM5701's station address, through the config-space window. */
static uint64_t ip53_bcm_station_address(QTestState *qts)
{
    uint32_t hi, lo;

    qtest_writel(qts, IP53_BCM_CFG + 0x78, 0x0410);
    hi = qtest_readl(qts, IP53_BCM_CFG + 0x80);
    qtest_writel(qts, IP53_BCM_CFG + 0x78, 0x0414);
    lo = qtest_readl(qts, IP53_BCM_CFG + 0x80);
    return (uint64_t)(hi & 0xffff) << 32 | lo;
}

/*
 * Every IP53 product's IO9 BCM5701 answers with the machine's mac=, and
 * with 08:00:69:E1 plus the serial's bytes when mac= is not given
 * (sgi-board-identity.h), so the PROM finds an address in SGI's OUI on its
 * Ethernet: 08:00:69:E1:00:00 with no emu-id=. The expected values are
 * worked out by hand.
 */
static void test_ip53_bcm5701_takes_machine_mac(void)
{
    static const struct {
        const char *machine;
        const char *memory;
        const char *reset_mode;
        uint64_t default_mac;
    } products[] = {
        { "origin350", "2G", "0x009bad85", UINT64_C(0x080069e10000) },
        { "onyx350,topology=onyx350-ip53", "8G",
          "0x009caf85", UINT64_C(0x080069e10000) },
        { "tezro,topology=tezro-ip53", "4G",
          "0x009bad85", UINT64_C(0x080069e10000) },
    };

    for (size_t i = 0; i < G_N_ELEMENTS(products); i++) {
        g_autofree char *with_mac = g_strdup_printf(
            "%s,mac=08:00:69:aa:bb:cc", products[i].machine);
        IP53RuntimeTestFixture *fixture =
            ip53_runtime_test_start_with_binary_profile(
                NULL, products[i].machine, NULL, "4", products[i].memory,
                products[i].reset_mode);
        char *netdev;

        g_assert_cmphex(ip53_bcm_station_address(fixture->qts), ==,
                        products[i].default_mac);
        ip53_runtime_test_stop(fixture);

        fixture = ip53_runtime_test_start_with_binary_profile(
            NULL, with_mac, "-nic user,mac=08:00:69:aa:bb:cc", "4",
            products[i].memory, products[i].reset_mode);
        g_assert_cmphex(ip53_bcm_station_address(fixture->qts), ==,
                        UINT64_C(0x080069aabbcc));
        /* A -nic naming no model binds the IO9's Ethernet. */
        netdev = qom_get_str(fixture->qts, "/machine/io9-io9-d4-f0",
                             "netdev");
        g_assert_cmpstr(netdev, !=, "");
        g_free(netdev);
        ip53_runtime_test_stop(fixture);
    }
}

/*
 * Every population an IP53 topology accepts runs its runtime profile, and
 * the machine fits the R16000 properties itself: no machine option or
 * explicit CPU property is needed for any of them.
 */
static void test_ip53_populations_fit_their_r16000s(void)
{
    static const struct {
        const char *machine;
        const char *cpus;
        const char *memory;
        uint32_t mode;
        uint64_t cache_bytes;
        uint64_t clock_hz;
        unsigned int cpu_count;
        bool quick;
    } profiles[] = {
        { "origin350,topology=origin350-ip53", "4", "2G", 0x009bad85,
          4 * MiB, 700000000, 4, false },
        { "onyx350,topology=onyx350-ip53", "4", "8G", 0x009caf85,
          8 * MiB, 800000000, 4, false },
        { "tezro,topology=tezro-one-processor", "1", "4G", 0x009bad85,
          4 * MiB, 700000000, 1, false },
        { "tezro,topology=tezro-ip53", "4", "4G", 0x009bad85,
          4 * MiB, 700000000, 4, false },
        { "tezro,topology=tezro-ip53", "2", "4G", 0x009bad85,
          4 * MiB, 700000000, 2, false },
        { "tezro,topology=tezro-rack-ip53", "1", "4G", 0x009bad85,
          4 * MiB, 700000000, 1, true },
        { "tezro,topology=tezro-rack-ip53", "2", "4G", 0x009bad85,
          4 * MiB, 700000000, 2, false },
        { "tezro,topology=tezro-rack-ip53", "4", "4G", 0x009bad85,
          4 * MiB, 700000000, 4, false },
        /* The IP59 node boards: 1 GHz R16000 with a 16 MiB cache. */
        { "origin350,topology=origin350-ip59", "4", "2G", 0x00edb385,
          16 * MiB, 1000000000, 4, true },
        { "onyx350,topology=onyx350-ip59", "4", "8G", 0x00edb385,
          16 * MiB, 1000000000, 4, false },
        { "tezro,topology=tezro-ip59", "4", "4G", 0x00edb385,
          16 * MiB, 1000000000, 4, false },
        { "tezro,topology=tezro-ip59", "2", "4G", 0x00edb385,
          16 * MiB, 1000000000, 2, false },
        { "tezro,topology=tezro-rack-ip59", "2", "4G", 0x00edb385,
          16 * MiB, 1000000000, 2, false },
        { "onyx4,topology=onyx4", "4", "8G", 0x00edb385,
          16 * MiB, 1000000000, 4, false },
    };

    for (size_t i = 0; i < G_N_ELEMENTS(profiles); i++) {
        if (!profiles[i].quick && !g_test_slow()) {
            continue;
        }
        IP53RuntimeTestFixture *fixture =
            ip53_runtime_test_start_without_cpu_properties(
                profiles[i].machine, NULL, profiles[i].cpus,
                profiles[i].memory);
        QTestState *qts = fixture->qts;
        g_autoptr(QDict) response = qtest_qmp(
            qts, "{'execute':'query-cpus-fast'}");
        QList *cpus = qdict_get_qlist(response, "return");
        const QListEntry *entry;
        unsigned int cpu_count = 0;

        g_assert_cmpuint(qom_get_uint(qts, "/machine/cpu-refclk",
                                      "qtest-clock-period"), ==,
                         CLOCK_PERIOD_FROM_HZ(profiles[i].clock_hz));
        for (entry = qlist_first(cpus); entry; entry = qlist_next(entry)) {
            QDict *cpu = qobject_to(QDict, qlist_entry_obj(entry));
            const char *path = qdict_get_str(cpu, "qom-path");

            g_assert_cmphex(qom_get_uint(qts, path, "reset-mode"), ==,
                            profiles[i].mode);
            cpu_count++;
        }
        g_assert_cmpuint(cpu_count, ==, profiles[i].cpu_count);
        ip53_runtime_test_stop(fixture);
    }
}

static IP53RuntimeTestFixture *ip53_onyx350_runtime_test_start(
    const char *extra)
{
    return ip53_runtime_test_start_with_binary_profile(
        NULL, "onyx350,topology=onyx350-ip53",
        extra, "4", "8G", "0x009caf85");
}

static void ip53_runtime_test_stop(IP53RuntimeTestFixture *fixture)
{
    qtest_quit(fixture->qts);
    g_unlink(fixture->flash_path);
    g_unlink(fixture->data_path);
    g_unlink(fixture->clock_path);
    g_free(fixture->flash_path);
    g_free(fixture->data_path);
    g_free(fixture->clock_path);
    g_free(fixture);
}

static void test_ip53_origin_to_onyx_machine_type_migration_refused(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp(
        "sn-builder-ip53-product-migrate-XXXXXX", &error);
    g_autofree char *socket = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    g_autofree char *dest_err = NULL;
    g_autofree char *dest_extra = NULL;
    g_autofree char *dest_text = NULL;
    IP53RuntimeTestFixture *from, *to;

    if (!g_test_subprocess()) {
        g_test_trap_subprocess(NULL, 30 * G_USEC_PER_SEC,
                               G_TEST_SUBPROCESS_INHERIT_STDERR);
        g_test_trap_assert_passed();
        return;
    }

    g_assert_no_error(error);
    /*
     * The destination's refusal goes to its own file.  Both QEMUs would
     * otherwise share this process's stderr, and the source's "failed to
     * save ... ram" report can land in the middle of the destination's
     * message and break a pattern match.
     */
    dest_err = g_build_filename(dir, "destination.stderr", NULL);
    dest_extra = g_strdup_printf("-incoming defer 2>%s", dest_err);
    from = ip53_runtime_test_start(
        "origin350", NULL);
    to = ip53_onyx350_runtime_test_start(dest_extra);
    qtest_set_expected_status(to->qts, EXIT_FAILURE);
    qtest_qmp_assert_success(to->qts,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from->qts,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    {
        int64_t deadline = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;

        while (qtest_probe_child(to->qts)) {
            g_assert_cmpint(g_get_monotonic_time(), <, deadline);
            g_usleep(1000);
        }
        g_assert_false(qtest_probe_child(to->qts));
    }
    g_assert_true(g_file_get_contents(dest_err, &dest_text, NULL, NULL));
    g_assert_true(g_pattern_match_simple(
        "*Machine type received is 'origin350' and local is 'onyx350'*",
        dest_text));
    if (qtest_probe_child(from->qts)) {
        qtest_qmp_assert_success(from->qts, "{'execute':'quit'}");
        qtest_wait_qemu(from->qts);
    }
    ip53_runtime_test_stop(to);
    ip53_runtime_test_stop(from);
    g_unlink(dest_err);
    g_unlink(socket);
    g_rmdir(dir);
}

static void test_ip53_onyx350_compat_composition(void)
{
    IP53RuntimeTestFixture *fixture = ip53_onyx350_runtime_test_start(NULL);
    QTestState *qts = fixture->qts;
    g_autofree char *bedrock = NULL;
    g_autofree char *l1 = NULL;
    g_autofree char *pic = NULL;
    g_autofree char *ioc4 = NULL;
    g_autofree char *rtc = NULL;
    g_autofree char *tree = NULL;
    g_autoptr(QDict) response = NULL;
    QList *cpus;
    const QListEntry *entry;
    uint64_t board_id;
    uint32_t device_id;
    unsigned int cpu_count = 0;
    uint64_t pic_widget = IP53_IO_SPACE + UINT64_C(15) * UINT64_C(0x1000000);

    g_assert_true(nasid_test_cpu_readq(qts, 0, IP53_BOARD_ID_LOCAL,
                                       &board_id));
    g_assert_cmphex(board_id, ==, 0x2001);
    bedrock = qom_child_type(qts, "/machine/node0", "bedrock");
    l1 = qom_child_type(qts, "/machine/node0", "l1");
    pic = qom_child_type(qts, "/machine", "pic-pic");
    ioc4 = qom_child_type(qts, "/machine", "io9-io9-d1-f0");
    rtc = qom_child_type(qts, "/machine", "ds1744-io9");
    g_assert_cmpstr(bedrock, ==, "sgi-bedrock");
    g_assert_cmpstr(l1, ==, "sgi-l1");
    g_assert_cmpstr(pic, ==, "sgi-pic");
    g_assert_cmpstr(ioc4, ==, "sgi-ioc4");
    g_assert_cmpstr(rtc, ==, "ds1744");
    device_id = qtest_readl(qts, pic_widget + UINT64_C(0x21000));
    g_assert_cmphex(device_id, ==, UINT32_C(0x100a10a9));

    response = qtest_qmp(qts, "{'execute':'query-cpus-fast'}");
    cpus = qdict_get_qlist(response, "return");
    for (entry = qlist_first(cpus); entry; entry = qlist_next(entry)) {
        cpu_count++;
    }
    g_assert_cmpuint(cpu_count, ==, 4);

    tree = qtest_hmp(qts, "info qtree");
    g_assert_null(strstr(tree, "sgi-mgras"));
    g_assert_null(strstr(tree, "sgi-vpro"));
    ip53_runtime_test_stop(fixture);
}

static void test_ip53_integrated_bte_reset_overlap(void)
{
    uint8_t source[128];
    uint8_t source_readback[sizeof(source)];
    uint8_t destination[sizeof(source)];
    uint64_t status;
    uint64_t notification = UINT64_C(0xfeedfacecafef00d);
    IP53RuntimeTestFixture *fixture =
        ip53_runtime_test_start("origin350", NULL);
    QTestState *qts = fixture->qts;

    for (size_t i = 0; i < sizeof(source); i++) {
        source[i] = (i * 37 + 11) & 0xff;
    }
    memset(destination, 0xa5, sizeof(destination));
    qtest_writeq(qts, IP53_IO_SPACE + UINT64_C(0x1000000) + 0x780008,
                 UINT64_C(0x53));
    g_assert_cmphex(qtest_readq(
                        qts, IP53_IO_SPACE + UINT64_C(0x1000000) + 0x780008),
                    ==, UINT64_C(0x53));
    qtest_memwrite(qts, IP53_BTE_SOURCE, source, sizeof(source));
    qtest_memread(qts, IP53_BTE_SOURCE, source_readback,
                  sizeof(source_readback));
    g_assert_cmpmem(source_readback, sizeof(source_readback), source,
                    sizeof(source));
    qtest_memwrite(qts, IP53_BTE_DESTINATION, destination,
                   sizeof(destination));
    qtest_writeq(qts, IP53_BTE_NOTIFICATION, notification);

    /* BTE0 copies one 128-byte line into RAM under the reset carrier range. */
    qtest_writeq(qts, IP53_BTE0 + 0x08, IP53_BTE_SOURCE);
    qtest_writeq(qts, IP53_BTE0 + 0x10, IP53_BTE_DESTINATION);
    qtest_writeq(qts, IP53_BTE0 + 0x20, IP53_BTE_NOTIFICATION);
    qtest_writeq(qts, IP53_BTE0, IP53_BTE_LENGTH_BUSY | 1);
    g_assert_cmphex(qtest_readq(qts, IP53_BTE0 + 0x08), ==,
                    IP53_BTE_SOURCE);
    g_assert_cmphex(qtest_readq(qts, IP53_BTE0 + 0x10), ==,
                    IP53_BTE_DESTINATION);
    g_assert_cmphex(qtest_readq(qts, IP53_BTE0 + 0x20), ==,
                    IP53_BTE_NOTIFICATION);
    g_assert_cmphex(qtest_readq(qts, IP53_BTE0), ==,
                    IP53_BTE_LENGTH_BUSY | 1);
    qtest_writeq(qts, IP53_BTE0 + 0x18, IP53_BTE_NOTIFY_ENABLE);

    status = qtest_readq(qts, IP53_BTE0);
    g_assert_cmphex(status, ==, 0);
    g_assert_cmphex(qtest_readq(qts, IP53_BTE0 + 0x08), ==,
                    IP53_BTE_SOURCE + sizeof(source));
    g_assert_cmphex(qtest_readq(qts, IP53_BTE0 + 0x10), ==,
                    IP53_BTE_DESTINATION + sizeof(destination));
    g_assert_cmphex(qtest_readq(qts, IP53_BTE0 + 0x20), ==,
                    IP53_BTE_NOTIFICATION);
    qtest_memread(qts, IP53_BTE_DESTINATION, destination,
                  sizeof(destination));
    g_assert_cmpmem(destination, sizeof(destination), source, sizeof(source));
    g_assert_cmphex(qtest_readq(qts, IP53_BTE_NOTIFICATION), ==, 0);

    /*
     * The global map exposes copied RAM beneath the CPU-only reset view;
     * KSEG1 debug reads still select the unchanged synthetic PROM bytes.
     */
    g_assert_true(qtest_memread_cpu_debug(
        qts, 0,
        UINT64_C(0xffffffffbfc00000) +
        (IP53_BTE_DESTINATION - IP53_RESET_PROM),
        destination, sizeof(destination)));
    for (size_t i = 0; i < sizeof(destination); i++) {
        g_assert_cmphex(destination[i], ==, 0);
    }

    ip53_runtime_test_stop(fixture);
}


static void test_ip53_static_bcm5701_nic_none(void)
{
    IP53RuntimeTestFixture *fixture = ip53_runtime_test_start(
        "origin350,topology=origin350-ip53",
        "-nic none");

    ip53_bcm_assert_static_device(fixture->qts);
    ip53_runtime_test_stop(fixture);
}

static void test_ip53_static_bcm5701_network_backend(void)
{
    static const uint8_t mac[6] = { 0x52, 0x54, 0x00, 0xbc, 0x57, 0x01 };
    uint8_t tx_frame[IP53_BCM_FRAME_SIZE];
    uint8_t rx_frame[IP53_BCM_FRAME_SIZE] = { 0 };
    uint8_t received[IP53_BCM_FRAME_SIZE];
    uint8_t tx_descriptor[16] = { 0 };
    uint8_t rx_descriptor[32] = { 0 };
    uint8_t completed[32];
    struct timeval timeout = { .tv_sec = 5 };
    IP53RuntimeTestFixture *fixture;
    g_autofree char *nic = NULL;
    int sockets[2];
    uint32_t value;
    unsigned int i;
    size_t received_length;

    g_assert_cmpint(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets), ==, 0);
    g_assert_cmpint(setsockopt(sockets[0], SOL_SOCKET, SO_RCVTIMEO,
                               &timeout, sizeof(timeout)), ==, 0);
    nic = g_strdup_printf("-nic socket,fd=%d,mac=52:54:00:bc:57:01",
                          sockets[1]);
    /* The machine's mac= is the board identity the -nic must match. */
    fixture = ip53_runtime_test_start(
        "origin350,topology=origin350-ip53,"
        "mac=52:54:00:bc:57:01", nic);
    close(sockets[1]);
    ip53_bcm_assert_static_device(fixture->qts);
    {
        g_autoptr(QDict) response = qtest_qmp(fixture->qts,
            "{ 'execute': 'query-status' }");
        QDict *status = qdict_get_qdict(response, "return");

        g_assert_cmpstr(qdict_get_str(status, "status"), ==, "prelaunch");
        g_assert_false(qdict_get_bool(status, "running"));
    }
    qtest_qmp_assert_success(fixture->qts, "{ 'execute': 'cont' }");
    {
        g_autoptr(QDict) response = qtest_qmp(fixture->qts,
            "{ 'execute': 'query-status' }");
        QDict *status = qdict_get_qdict(response, "return");

        g_test_message("IP53 QMP status after cont: %s running=%u",
                       qdict_get_str(status, "status"),
                       qdict_get_bool(status, "running"));
        g_assert_true(qdict_get_bool(status, "running"));
    }
    {
        g_autofree char *network = qtest_hmp(fixture->qts, "info network");

        g_test_message("IP53 network clients:\n%s", network);
    }
    {
        g_autoptr(QDict) response = qtest_qmp(fixture->qts,
            "{ 'execute': 'human-monitor-command', 'arguments': "
            "{ 'command-line': 'info mtree' } }");
        const char *mtree = qdict_get_str(response, "return");
        g_auto(GStrv) lines = g_strsplit(mtree, "\n", -1);
        g_autoptr(GString) ram_map = g_string_new(NULL);
        unsigned int count = 0;

        for (unsigned int line = 0; lines[line] && count < 12; line++) {
            if (strstr(lines[line], "ram") || strstr(lines[line], "RAM")) {
                g_string_append_printf(ram_map, "%s\n", lines[line]);
                count++;
            }
        }
        g_test_message("IP53 RAM map:\n%s", ram_map->str);
    }

    qtest_writeq(fixture->qts, IP53_BCM_RUNTIME_PIC_HEAD0 + 0x20, 0x209);
    qtest_writeq(fixture->qts, IP53_BCM_RUNTIME_PIC_HEAD0 + 0x80,
                 UINT64_C(15) << 20);
    qtest_writeq(fixture->qts, IP53_IO_SPACE + 0x1400000 + 0x160,
                 (UINT64_C(15) << 8) | 2);
    qtest_writeq(fixture->qts, IP53_IO_SPACE + 0x1000000 + 0x780008,
                 UINT64_C(0x53));
    {
        uint64_t pic_widget = 0, pic_dir_map = 0, pic_route = 0;
        uint64_t md_memory_config = 0;
        bool pic_widget_readable, pic_dir_map_readable;
        bool pic_route_readable, md_memory_config_readable;

        pic_widget_readable = nasid_test_cpu_readq(
            fixture->qts, 0, IP53_BCM_RUNTIME_PIC_HEAD0 + 0x20,
            &pic_widget);
        pic_dir_map_readable = nasid_test_cpu_readq(
            fixture->qts, 0, IP53_BCM_RUNTIME_PIC_HEAD0 + 0x80,
            &pic_dir_map);
        pic_route_readable = nasid_test_cpu_readq(
            fixture->qts, 0, IP53_IO_SPACE + 0x1400000 + 0x160,
            &pic_route);
        md_memory_config_readable = nasid_test_cpu_readq(
            fixture->qts, 0, IP53_IO_SPACE + 0x1000000 + 0x780008,
            &md_memory_config);
        g_test_message("BCM setup registers: PIC widget=%u/%016" PRIx64
                       " dir-map=%u/%016" PRIx64
                       " route=%u/%016" PRIx64
                       " MD config=%u/%016" PRIx64,
                       pic_widget_readable, pic_widget,
                       pic_dir_map_readable, pic_dir_map,
                       pic_route_readable, pic_route,
                       md_memory_config_readable, md_memory_config);
    }
    {
        static const uint8_t sentinel[4] = { 0x78, 0x56, 0x34, 0x12 };
        uint8_t readback[sizeof(sentinel)];
        bool cpu_visible;

        qtest_memwrite(fixture->qts, IP53_BCM_TX_RING_RAM, sentinel,
                       sizeof(sentinel));
        qtest_memread(fixture->qts, IP53_BCM_TX_RING_RAM, readback,
                      sizeof(readback));
        cpu_visible = nasid_test_cpu_readl(fixture->qts, 0,
                                           IP53_BCM_TX_RING_RAM, &value);
        g_test_message("BCM RAM sentinel: write=%02x%02x%02x%02x "
                       "qtest=%02x%02x%02x%02x cpu-visible=%u cpu=%08x",
                       sentinel[0], sentinel[1], sentinel[2], sentinel[3],
                       readback[0], readback[1], readback[2], readback[3],
                       cpu_visible, value);
        g_assert_cmpmem(readback, sizeof(readback), sentinel,
                        sizeof(sentinel));
        g_assert_true(cpu_visible);
        g_assert_cmphex(value, ==, 0x78563412);
    }
    qtest_writel(fixture->qts, IP53_BCM_CFG + 4,
                 PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    qtest_writel(fixture->qts, IP53_BCM_CFG + 0x10, 0x01000000);
    ip53_bcm_dma_stream(fixture->qts);
    qtest_writel(fixture->qts, IP53_BCM_BAR + 0x6800,
                 IP53_BCM_DMA_MODE);
    g_assert_true(nasid_test_cpu_readl(fixture->qts, 0,
                                       IP53_BCM_CFG + 0x10, &value));
    g_assert_cmphex(value, ==, 0x01000000);
    g_assert_true(nasid_test_cpu_readl(fixture->qts, 0,
                                       IP53_BCM_BAR + 0x0410, &value));
    g_assert_cmphex(value, ==, 0x00005254);
    g_assert_true(nasid_test_cpu_readl(fixture->qts, 0,
                                       IP53_BCM_BAR + 0x0414, &value));
    g_assert_cmphex(value, ==, 0x00bc5701);

    for (i = 0; i < sizeof(tx_frame); i++) {
        tx_frame[i] = i * 7 + 1;
    }
    ip53_bcm_put32(tx_descriptor, 0);
    ip53_bcm_put32(tx_descriptor + 4, IP53_BCM_TX_BUFFER);
    ip53_bcm_put16(tx_descriptor, 8, 4);
    ip53_bcm_put16(tx_descriptor, 10, sizeof(tx_frame));
    qtest_memwrite(fixture->qts, IP53_BCM_TX_RING_RAM, tx_descriptor,
                   sizeof(tx_descriptor));
    qtest_memwrite(fixture->qts, IP53_BCM_TX_BUFFER_RAM, tx_frame,
                   sizeof(tx_frame));
    {
        uint8_t descriptor[sizeof(tx_descriptor)];
        uint32_t address_word;
        bool cpu_visible;

        qtest_memread(fixture->qts, IP53_BCM_TX_RING_RAM, descriptor,
                      sizeof(descriptor));
        cpu_visible = nasid_test_cpu_readl(fixture->qts, 0,
                                           IP53_BCM_TX_RING_RAM + 4,
                                           &address_word);
        g_test_message("BCM TX before kick: descriptor=%08x:%08x "
                       "CPU visible=%u address word=%08x",
                       ip53_bcm_get32(descriptor),
                       ip53_bcm_get32(descriptor + 4), cpu_visible,
                       address_word);
    }
    qtest_memset(fixture->qts, IP53_BCM_STATUS_RAM, 0, 0x50);
    ip53_bcm_sram_write(fixture->qts, 0x100, IP53_BCM_TX_RING >> 32);
    ip53_bcm_sram_write(fixture->qts, 0x104,
                        IP53_BCM_TX_RING & 0xffffffff);
    ip53_bcm_sram_write(fixture->qts, 0x108, 4 << 16);
    qtest_writel(fixture->qts, IP53_BCM_BAR + 0x3c38,
                 IP53_BCM_STATUS >> 32);
    qtest_writel(fixture->qts, IP53_BCM_BAR + 0x3c3c,
                 IP53_BCM_STATUS & 0xffffffff);
    qtest_writel(fixture->qts, IP53_BCM_BAR + 0x3c14, 1);
    qtest_writel(fixture->qts, IP53_BCM_BAR + 0x3c00, 2);
    qtest_writel(fixture->qts, IP53_BCM_BAR + 0x0304, 1);
    {
        uint32_t rcb_hi, rcb_lo, rcb_len, producer;
        uint8_t descriptor[sizeof(tx_descriptor)];
        uint8_t status[4];

        g_assert_true(ip53_bcm_sram_read_cpu(fixture->qts, 0x100, &rcb_hi));
        g_assert_true(ip53_bcm_sram_read_cpu(fixture->qts, 0x104, &rcb_lo));
        g_assert_true(ip53_bcm_sram_read_cpu(fixture->qts, 0x108, &rcb_len));
        g_assert_true(nasid_test_cpu_readl(fixture->qts, 0,
                                           IP53_BCM_BAR + 0x0304, &producer));
        qtest_memread(fixture->qts, IP53_BCM_TX_RING_RAM, descriptor,
                      sizeof(descriptor));
        qtest_memread(fixture->qts, IP53_BCM_STATUS_RAM + 16, status,
                      sizeof(status));
        g_test_message("BCM TX: RCB=%08x:%08x len=%08x producer=%08x "
                       "descriptor=%08x:%08x flags=%04x length=%u "
                       "status=%02x%02x%02x%02x",
                       rcb_hi, rcb_lo, rcb_len, producer,
                       ip53_bcm_get32(descriptor),
                       ip53_bcm_get32(descriptor + 4),
                       ip53_bcm_get16(descriptor + 8),
                       ip53_bcm_get16(descriptor + 10), status[0],
                       status[1], status[2], status[3]);
    }
    received_length = ip53_bcm_receive_frame(sockets[0], received,
                                             sizeof(received));
    g_assert_cmpuint(received_length, ==, sizeof(tx_frame));
    g_assert_cmpmem(received, received_length, tx_frame, sizeof(tx_frame));

    memcpy(rx_frame, mac, sizeof(mac));
    rx_frame[6] = 0x52;
    rx_frame[7] = 0x54;
    rx_frame[12] = 0x08;
    rx_frame[13] = 0x00;
    for (i = 14; i < sizeof(rx_frame); i++) {
        rx_frame[i] = i;
    }
    ip53_bcm_put32(rx_descriptor, 0);
    ip53_bcm_put32(rx_descriptor + 4, IP53_BCM_RX_BUFFER);
    qtest_memwrite(fixture->qts, IP53_BCM_RX_RING_RAM, rx_descriptor,
                   sizeof(rx_descriptor));
    qtest_memset(fixture->qts, IP53_BCM_RX_RETURN_RAM, 0,
                 sizeof(completed));
    qtest_memset(fixture->qts, IP53_BCM_RX_BUFFER_RAM, 0, sizeof(rx_frame));
    qtest_writel(fixture->qts, IP53_BCM_BAR + 0x2450,
                 IP53_BCM_RX_RING >> 32);
    qtest_writel(fixture->qts, IP53_BCM_BAR + 0x2454,
                 IP53_BCM_RX_RING & 0xffffffff);
    qtest_writel(fixture->qts, IP53_BCM_BAR + 0x2458, 1536 << 16);
    ip53_bcm_sram_write(fixture->qts, 0x200, IP53_BCM_RX_RETURN >> 32);
    ip53_bcm_sram_write(fixture->qts, 0x204,
                        IP53_BCM_RX_RETURN & 0xffffffff);
    ip53_bcm_sram_write(fixture->qts, 0x208, 4 << 16);
    qtest_writel(fixture->qts, IP53_BCM_BAR + 0x026c, 1);
    qtest_writel(fixture->qts, IP53_BCM_BAR + 0x3c10, 1);
    qtest_writel(fixture->qts, IP53_BCM_BAR + 0x0468, 2);

    ip53_bcm_send_frame(sockets[0], rx_frame, sizeof(rx_frame));
    for (i = 0; i < 200; i++) {
        qtest_clock_step(fixture->qts, 1000000);
        qtest_memread(fixture->qts, IP53_BCM_RX_RETURN_RAM, completed,
                      sizeof(completed));
        value = ip53_bcm_get32(completed + 8);
        if (value) {
            break;
        }
        g_usleep(1000);
    }
    g_assert_cmphex(value, !=, 0);
    qtest_memread(fixture->qts, IP53_BCM_RX_BUFFER_RAM, received,
                  sizeof(received));
    g_assert_cmpmem(received, sizeof(received), rx_frame, sizeof(rx_frame));

    ip53_runtime_test_stop(fixture);
    close(sockets[0]);
}

static void test_ip53_bcm5701_direct64_tx(const void *opaque)
{
    const uint32_t mode = *(const uint32_t *)opaque;
    static const uint64_t direct64 = UINT64_C(0xb000000000000000);
    uint8_t tx_frame[IP53_BCM_FRAME_SIZE];
    uint8_t tx_descriptor[16] = { 0 };
    uint8_t status[4];
    uint8_t received[IP53_BCM_FRAME_SIZE];
    struct timeval timeout = { .tv_usec = 100000 };
    IP53RuntimeTestFixture *fixture;
    g_autofree char *nic = NULL;
    int sockets[2];
    unsigned int i;
    size_t received_length;

    g_assert_cmpint(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets), ==, 0);
    g_assert_cmpint(setsockopt(sockets[0], SOL_SOCKET, SO_RCVTIMEO,
                               &timeout, sizeof(timeout)), ==, 0);
    nic = g_strdup_printf("-nic socket,fd=%d,mac=52:54:00:bc:57:01",
                          sockets[1]);
    fixture = ip53_runtime_test_start(
        "origin350,topology=origin350-ip53,"
        "mac=52:54:00:bc:57:01", nic);
    close(sockets[1]);
    qtest_system_reset(fixture->qts);
    g_assert_cmphex(qtest_readl(fixture->qts, IP53_BCM_CFG + 0x70) & 0x10,
                    ==, 0);
    qtest_qmp_assert_success(fixture->qts, "{ 'execute': 'cont' }");
    qtest_writeq(fixture->qts, IP53_BCM_RUNTIME_PIC_HEAD0 + 0x20, 0x209);
    qtest_writeq(fixture->qts, IP53_BCM_RUNTIME_PIC_HEAD0 + 0x80,
                 UINT64_C(15) << 20);
    qtest_writeq(fixture->qts, IP53_IO_SPACE + 0x1400000 + 0x160,
                 (UINT64_C(15) << 8) | 2);
    qtest_writeq(fixture->qts, IP53_IO_SPACE + 0x1000000 + 0x780008,
                 UINT64_C(0x53));
    qtest_writel(fixture->qts, IP53_BCM_CFG + 4,
                 PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    qtest_writel(fixture->qts, IP53_BCM_CFG + 0x10, 0x01000000);
    qtest_writel(fixture->qts, IP53_BCM_BAR + 0x6800, 0x20000 | mode);

    for (i = 0; i < sizeof(tx_frame); i++) {
        tx_frame[i] = i * 7 + 1;
    }
    stq_be_p(tx_descriptor, direct64 | IP53_BCM_TX_BUFFER_RAM);
    ip53_bcm_put16(tx_descriptor, 8, 4);
    ip53_bcm_put16(tx_descriptor, 10, sizeof(tx_frame));
    qtest_memwrite(fixture->qts, IP53_BCM_TX_RING_RAM, tx_descriptor,
                   sizeof(tx_descriptor));
    qtest_memwrite(fixture->qts, IP53_BCM_TX_BUFFER_RAM, tx_frame,
                   sizeof(tx_frame));
    qtest_memset(fixture->qts, IP53_BCM_STATUS_RAM, 0, 0x50);
    ip53_bcm_sram_write(fixture->qts, 0x100,
                        (direct64 | IP53_BCM_TX_RING_RAM) >> 32);
    ip53_bcm_sram_write(fixture->qts, 0x104,
                        (direct64 | IP53_BCM_TX_RING_RAM) & 0xffffffff);
    ip53_bcm_sram_write(fixture->qts, 0x108, 4 << 16);
    qtest_writel(fixture->qts, IP53_BCM_BAR + 0x3c38,
                 (direct64 | IP53_BCM_STATUS_RAM) >> 32);
    qtest_writel(fixture->qts, IP53_BCM_BAR + 0x3c3c,
                 (direct64 | IP53_BCM_STATUS_RAM) & 0xffffffff);
    qtest_writel(fixture->qts, IP53_BCM_BAR + 0x3c14, 1);
    qtest_writel(fixture->qts, IP53_BCM_BAR + 0x3c00, 2);
    qtest_writel(fixture->qts, IP53_BCM_BAR + 0x0304, 1);

    qtest_memread(fixture->qts, IP53_BCM_STATUS_RAM + 16, status,
                  sizeof(status));
    g_assert_cmphex(ip53_bcm_get16(status + 2), ==, mode ? 0 : 1);
    if (!mode) {
        received_length = ip53_bcm_receive_frame(sockets[0], received,
                                                 sizeof(received));
        g_assert_cmpuint(received_length, ==, sizeof(tx_frame));
        g_assert_cmpmem(received, received_length, tx_frame,
                        sizeof(tx_frame));
    }

    ip53_runtime_test_stop(fixture);
    close(sockets[0]);
}

#define IP53_RUNTIME_PI_LEVEL_IOC4 0x34
#define IP53_RUNTIME_PI_LEVEL_ISP  0x35
#define IP53_RUNTIME_PI_LEVEL_BCM  0x36
#define IP53_RUNTIME_PIC_STATUS    (IP53_BCM_RUNTIME_PIC_HEAD0 + 0x100)
#define IP53_RUNTIME_PIC_ENABLE    (IP53_BCM_RUNTIME_PIC_HEAD0 + 0x108)
#define IP53_RUNTIME_PIC_CLEAR     (IP53_BCM_RUNTIME_PIC_HEAD0 + 0x110)
#define IP53_RUNTIME_PIC_MODE      (IP53_BCM_RUNTIME_PIC_HEAD0 + 0x118)
#define IP53_RUNTIME_PIC_DEST(pin) \
    (IP53_BCM_RUNTIME_PIC_HEAD0 + 0x130 + (pin) * sizeof(uint64_t))
#define IP53_RUNTIME_ISP_CONFIG \
    (IP53_BCM_RUNTIME_PIC_HEAD0 + 0x23000)
#define IP53_RUNTIME_ISP_CPU_VIEW \
    (IP53_BCM_RUNTIME_PIC_HEAD0 + UINT64_C(0x200000))
#define IP53_RUNTIME_BCM_CPU_VIEW \
    (IP53_BCM_RUNTIME_PIC_HEAD0 + UINT64_C(0x400000))
#define IP53_RUNTIME_IOC4_CPU_VIEW \
    (IP53_BCM_RUNTIME_PIC_HEAD0 + UINT64_C(0x600000))
#define IP53_RUNTIME_IOC4_BAR \
    (IP53_IO_SPACE + UINT64_C(0x21000000))
#define IP53_RUNTIME_BCM_BAR \
    (IP53_IO_SPACE + UINT64_C(0x22000000))

static void ip53_runtime_program_interrupt_routes(QTestState *qts,
                                                  uint64_t enabled)
{
    const unsigned int pins[] = { 0, 2, 3 };
    const unsigned int levels[] = {
        IP53_RUNTIME_PI_LEVEL_IOC4,
        IP53_RUNTIME_PI_LEVEL_ISP,
        IP53_RUNTIME_PI_LEVEL_BCM,
    };
    unsigned int i;

    for (i = 0; i < G_N_ELEMENTS(pins); i++) {
        uint64_t destination = ((uint64_t)levels[i] << 48) |
                               IP53_PI_INTERRUPT_ADDRESS;

        qtest_writeq(qts, IP53_RUNTIME_PIC_DEST(pins[i]), destination);
        g_assert_cmphex(qtest_readq(qts, IP53_RUNTIME_PIC_DEST(pins[i])), ==,
                        destination);
    }
    qtest_writeq(qts, IP53_RUNTIME_PIC_MODE, (1U << 0) | (1U << 2) |
                 (1U << 3));
    qtest_writeq(qts, IP53_RUNTIME_PIC_ENABLE, enabled);
}

static uint64_t ip53_runtime_pi_bit(unsigned int level)
{
    return UINT64_C(1) << level;
}

static void ip53_runtime_assert_pic_input(QTestState *qts, unsigned int pin,
                                          unsigned int level)
{
    uint64_t status = qtest_readq(qts, IP53_RUNTIME_PIC_STATUS);
    uint64_t pending = qtest_readq(qts, IP53_PI_PENDING);

    g_printerr("IO9 interrupt input %u: status=%016" PRIx64
               " PI pending=%016" PRIx64 "\n", pin, status, pending);
    g_assert_cmphex(status & (UINT64_C(1) << pin), !=, 0);
    g_assert_cmphex(pending & ip53_runtime_pi_bit(level), !=, 0);
}

static void ip53_runtime_clear_pic_status(QTestState *qts,
                                          unsigned int pin)
{
    qtest_writeq(qts, IP53_RUNTIME_PIC_CLEAR, UINT64_C(1) << pin);
    g_assert_cmphex(qtest_readq(qts, IP53_RUNTIME_PIC_STATUS) &
                    (UINT64_C(1) << pin), ==, 0);
}

static void ip53_runtime_configure_ioc4(QTestState *qts)
{
    uint64_t config = IP53_BCM_RUNTIME_PIC_HEAD0 + 0x21000;
    uint64_t io_route = (UINT64_C(15) << 8) | 2;

    qtest_writel(qts, config + 4, PCI_COMMAND_MEMORY);
    qtest_writel(qts, config + 0x10, 0x01000000);
    g_assert_cmphex(qtest_readl(qts, config + 4) & 0xffff, ==,
                    PCI_COMMAND_MEMORY);
    g_assert_cmphex(qtest_readl(qts, config + 0x10), ==, 0x01000000);
    qtest_writeq(qts, IP53_IO_SPACE + UINT64_C(0x1400000) + 0x160,
                 io_route);
    g_assert_cmphex(qtest_readq(qts,
                    IP53_IO_SPACE + UINT64_C(0x1400000) + 0x160), ==,
                    io_route);
    qtest_writeq(qts, IP53_IO_SPACE + UINT64_C(0x1000000) + 0x780008,
                 0x53);
    qtest_writeq(qts, IP53_BCM_RUNTIME_PIC_HEAD0 + 0x210,
                 0x1010);
    g_assert_cmphex(qtest_readq(qts,
                    IP53_BCM_RUNTIME_PIC_HEAD0 + 0x210), ==, 0x1010);
    qtest_writel(qts, IP53_RUNTIME_IOC4_CPU_VIEW + 0x08, UINT32_MAX);
    qtest_writel(qts, IP53_RUNTIME_IOC4_CPU_VIEW + 0x0c, UINT32_MAX);
    qtest_writel(qts, IP53_RUNTIME_IOC4_CPU_VIEW + 0x10, 0x40);
    g_assert_cmphex(qtest_readl(qts,
                    IP53_RUNTIME_IOC4_CPU_VIEW + 0x10), ==, 0x40);
}

static void ip53_runtime_raise_ioc4_irq(QTestState *qts)
{
    qtest_writeb(qts, IP53_RUNTIME_IOC4_CPU_VIEW + 0x381, 2);
    g_assert_cmphex(qtest_readl(qts,
                    IP53_RUNTIME_IOC4_CPU_VIEW + 0x08) & 0x40, !=, 0);
}

static void ip53_runtime_clear_ioc4_irq(QTestState *qts)
{
    qtest_writeb(qts, IP53_RUNTIME_IOC4_CPU_VIEW + 0x381, 0);
    g_assert_cmphex(qtest_readb(qts,
                    IP53_RUNTIME_IOC4_CPU_VIEW + 0x381), ==, 0);
    qtest_writel(qts, IP53_RUNTIME_IOC4_CPU_VIEW + 0x08, 0x40);
    g_assert_cmphex(qtest_readl(qts,
                    IP53_RUNTIME_IOC4_CPU_VIEW + 0x08) & 0x40, ==, 0);
}

static void ip53_runtime_configure_isp(QTestState *qts)
{
    qtest_writel(qts, IP53_RUNTIME_ISP_CONFIG + 4, PCI_COMMAND_MEMORY);
    qtest_writel(qts, IP53_RUNTIME_ISP_CONFIG + 0x14, 0x05000000);
    g_assert_cmphex(qtest_readl(qts, IP53_RUNTIME_ISP_CONFIG + 4) & 0xffff,
                    ==, PCI_COMMAND_MEMORY);
    g_assert_cmphex(qtest_readl(qts, IP53_RUNTIME_ISP_CONFIG + 0x14), ==,
                    0x05000000);
    qtest_writeq(qts, IP53_BCM_RUNTIME_PIC_HEAD0 + 0x200, 0x1050);
    g_assert_cmphex(qtest_readq(qts,
                    IP53_BCM_RUNTIME_PIC_HEAD0 + 0x200), ==, 0x1050);
    g_assert_cmphex(qtest_readw(qts, IP53_RUNTIME_ISP_CPU_VIEW + 0x70),
                    ==, 0x4953);
    qtest_writew(qts, IP53_RUNTIME_ISP_CPU_VIEW + 0x0a, 0x0006);
    g_assert_cmphex(qtest_readw(qts,
                    IP53_RUNTIME_ISP_CPU_VIEW + 0x0a), ==, 0x0006);
}

static void ip53_runtime_raise_isp_irq(QTestState *qts)
{
    qtest_writew(qts, IP53_RUNTIME_ISP_CPU_VIEW + 0x72, 0);
    qtest_writew(qts, IP53_RUNTIME_ISP_CPU_VIEW + 0xc2, 0x5000);
    g_assert_cmphex(qtest_readw(qts,
                    IP53_RUNTIME_ISP_CPU_VIEW + 0x08) & 0x0006, ==, 0x0006);
}

static void ip53_runtime_clear_isp_irq(QTestState *qts)
{
    qtest_writew(qts, IP53_RUNTIME_ISP_CPU_VIEW + 0xc2, 0x7000);
    qtest_writew(qts, IP53_RUNTIME_ISP_CPU_VIEW + 0x0e, 0);
}

static void ip53_runtime_configure_bcm(QTestState *qts)
{
    qtest_writel(qts, IP53_BCM_CFG + 4,
                 PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    qtest_writel(qts, IP53_BCM_CFG + 0x10, 0x02000000);
    ip53_bcm_dma_stream(qts);
    g_assert_cmphex(qtest_readl(qts, IP53_BCM_CFG + 4) & 0xffff, ==,
                    PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    g_assert_cmphex(qtest_readl(qts, IP53_BCM_CFG + 0x10), ==, 0x02000000);
    qtest_writel(qts, IP53_RUNTIME_BCM_BAR + 0x6800,
                 IP53_BCM_DMA_MODE);
    qtest_writeq(qts, IP53_BCM_RUNTIME_PIC_HEAD0 + 0x208, 0x1020);
    g_assert_cmphex(qtest_readq(qts,
                    IP53_BCM_RUNTIME_PIC_HEAD0 + 0x208), ==, 0x1020);
    ip53_bcm_sram_write(qts, 0x100, IP53_BCM_TX_RING >> 32);
    ip53_bcm_sram_write(qts, 0x104, IP53_BCM_TX_RING & 0xffffffff);
    ip53_bcm_sram_write(qts, 0x108, 8U << 16);
    qtest_writel(qts, IP53_RUNTIME_BCM_BAR + 0x3c38,
                 IP53_BCM_STATUS >> 32);
    qtest_writel(qts, IP53_RUNTIME_BCM_BAR + 0x3c3c,
                 IP53_BCM_STATUS & 0xffffffff);
    qtest_memset(qts, IP53_BCM_STATUS_RAM, 0, 0x50);
    qtest_writel(qts, IP53_RUNTIME_BCM_BAR + 0x3c14, 1);
    qtest_writel(qts, IP53_RUNTIME_BCM_BAR + 0x3c00, 2);
    g_assert_cmphex(qtest_readl(qts,
                    IP53_RUNTIME_BCM_BAR + 0x3c00) & 2, ==, 2);
    qtest_writel(qts, IP53_RUNTIME_BCM_BAR + 0x0204, 0);
}

static void ip53_runtime_raise_bcm_irq(QTestState *qts, uint32_t producer)
{
    uint8_t descriptor[16] = { 0 };
    uint8_t descriptor_readback[sizeof(descriptor)];
    uint8_t frame[IP53_BCM_FRAME_SIZE];
    uint8_t status[0x50];
    size_t ring_offset;
    uint32_t pcistate, cpu_pcistate;
    uint64_t pic_status, pi_pending;
    unsigned int i;

    g_assert_cmpuint(producer, >, 0);
    ring_offset = ((producer - 1) % 8) * sizeof(descriptor);
    for (i = 0; i < sizeof(frame); i++) {
        frame[i] = i * 7 + 1;
    }
    ip53_bcm_put32(descriptor + 4, IP53_BCM_TX_BUFFER);
    ip53_bcm_put16(descriptor, 8, 4);
    ip53_bcm_put16(descriptor, 10, sizeof(frame));
    qtest_memwrite(qts, IP53_BCM_TX_RING_RAM + ring_offset, descriptor,
                   sizeof(descriptor));
    qtest_memread(qts, IP53_BCM_TX_RING_RAM + ring_offset,
                  descriptor_readback, sizeof(descriptor_readback));
    g_assert_cmpmem(descriptor_readback, sizeof(descriptor_readback),
                    descriptor, sizeof(descriptor));
    qtest_memwrite(qts, IP53_BCM_TX_BUFFER_RAM, frame, sizeof(frame));

    /* A prior write-one acknowledgement also leaves the mailbox masked. */
    qtest_writel(qts, IP53_RUNTIME_BCM_BAR + 0x0204, 0);
    pcistate = qtest_readl(qts, IP53_BCM_CFG + 0x70);
    g_assert_true(nasid_test_cpu_readl(qts, 0, IP53_BCM_CFG + 0x70,
                                       &cpu_pcistate));
    pic_status = qtest_readq(qts, IP53_RUNTIME_PIC_STATUS);
    pi_pending = qtest_readq(qts, IP53_PI_PENDING);
    g_test_message("BCM before producer=%u PCISTATE=%08x CPU=%08x "
                   "PIC status=%016" PRIx64 " PI pending=%016" PRIx64,
                   producer, pcistate, cpu_pcistate, pic_status,
                   pi_pending);
    g_assert_cmphex(pcistate & 2, !=, 0);
    g_assert_cmphex(cpu_pcistate & 2, !=, 0);
    qtest_writel(qts, IP53_RUNTIME_BCM_BAR + 0x0304, producer);
    g_assert_cmphex(qtest_readl(qts, IP53_RUNTIME_BCM_BAR + 0x0304), ==,
                    producer);
    qtest_memread(qts, IP53_BCM_STATUS_RAM, status, sizeof(status));
    g_assert_cmphex(ip53_bcm_get32(status), ==, 1);
    g_assert_cmphex(ip53_bcm_get32(status + 4), !=, 0);
    g_assert_cmphex(ip53_bcm_get16(status + 18), ==, producer);
    pcistate = qtest_readl(qts, IP53_BCM_CFG + 0x70);
    g_assert_true(nasid_test_cpu_readl(qts, 0, IP53_BCM_CFG + 0x70,
                                       &cpu_pcistate));
    pic_status = qtest_readq(qts, IP53_RUNTIME_PIC_STATUS);
    pi_pending = qtest_readq(qts, IP53_PI_PENDING);
    g_test_message("BCM TX producer=%u PCISTATE=%08x CPU=%08x "
                   "PIC status=%016" PRIx64 " PI pending=%016" PRIx64,
                   producer, pcistate, cpu_pcistate, pic_status,
                   pi_pending);
    g_assert_cmphex(pcistate & 2, ==, 0);
    g_assert_cmphex(cpu_pcistate & 2, ==, 0);
}

static void ip53_runtime_clear_bcm_irq(QTestState *qts)
{
    qtest_writel(qts, IP53_RUNTIME_BCM_BAR + 0x0204, 1);
    g_assert_cmphex(qtest_readl(qts, IP53_BCM_CFG + 0x70) & 2, !=, 0);
}

static void test_ip53_io9_endpoint_interrupt_routes(void)
{
    const uint64_t enabled = (UINT64_C(1) << 0) |
                             (UINT64_C(1) << 2) |
                             (UINT64_C(1) << 3);
    IP53RuntimeTestFixture *fixture = ip53_runtime_test_start(
        "origin350", "-nic none");
    QTestState *qts = fixture->qts;
    g_autofree char *ioc4 = qom_child_type(qts, "/machine",
                                            "io9-io9-d1-f0");
    g_autofree char *isp = qom_child_type(qts, "/machine",
                                          "io9-io9-d3-f0");
    g_autofree char *bcm = qom_child_type(qts, "/machine",
                                          "io9-io9-d4-f0");
    uint64_t pending;

    g_assert_cmpstr(ioc4, ==, "sgi-ioc4");
    g_assert_cmpstr(isp, ==, "qlogic-isp12160");
    g_assert_cmpstr(bcm, ==, "bcm570x");

    qtest_writeq(qts, IP53_BCM_RUNTIME_PIC_HEAD0 + 0x20, 0x209);
    qtest_writeq(qts, IP53_BCM_RUNTIME_PIC_HEAD0 + 0x80,
                 UINT64_C(15) << 20);
    ip53_runtime_program_interrupt_routes(qts, enabled);
    ip53_runtime_configure_ioc4(qts);
    ip53_runtime_configure_isp(qts);
    ip53_runtime_configure_bcm(qts);

    ip53_runtime_raise_ioc4_irq(qts);
    ip53_runtime_assert_pic_input(qts, 0, IP53_RUNTIME_PI_LEVEL_IOC4);
    g_assert_cmphex(qtest_readq(qts, IP53_PI_PENDING) &
                    (ip53_runtime_pi_bit(IP53_RUNTIME_PI_LEVEL_ISP) |
                     ip53_runtime_pi_bit(IP53_RUNTIME_PI_LEVEL_BCM)), ==, 0);
    ip53_runtime_clear_ioc4_irq(qts);
    ip53_runtime_clear_pic_status(qts, 0);
    g_assert_cmphex(qtest_readq(qts, IP53_PI_PENDING) &
                    ip53_runtime_pi_bit(IP53_RUNTIME_PI_LEVEL_IOC4), ==, 0);

    ip53_runtime_raise_isp_irq(qts);
    ip53_runtime_assert_pic_input(qts, 2, IP53_RUNTIME_PI_LEVEL_ISP);
    g_assert_cmphex(qtest_readq(qts, IP53_PI_PENDING) &
                    (ip53_runtime_pi_bit(IP53_RUNTIME_PI_LEVEL_IOC4) |
                     ip53_runtime_pi_bit(IP53_RUNTIME_PI_LEVEL_BCM)), ==, 0);
    ip53_runtime_clear_isp_irq(qts);
    ip53_runtime_clear_pic_status(qts, 2);
    g_assert_cmphex(qtest_readq(qts, IP53_PI_PENDING) &
                    ip53_runtime_pi_bit(IP53_RUNTIME_PI_LEVEL_ISP), ==, 0);

    ip53_runtime_raise_bcm_irq(qts, 1);
    ip53_runtime_assert_pic_input(qts, 3, IP53_RUNTIME_PI_LEVEL_BCM);
    g_assert_cmphex(qtest_readq(qts, IP53_PI_PENDING) &
                    (ip53_runtime_pi_bit(IP53_RUNTIME_PI_LEVEL_IOC4) |
                     ip53_runtime_pi_bit(IP53_RUNTIME_PI_LEVEL_ISP)), ==, 0);
    ip53_runtime_clear_bcm_irq(qts);
    ip53_runtime_clear_pic_status(qts, 3);
    g_assert_cmphex(qtest_readq(qts, IP53_PI_PENDING) &
                    ip53_runtime_pi_bit(IP53_RUNTIME_PI_LEVEL_BCM), ==, 0);

    /* A disabled level input retains its source and delivers on re-enable. */
    qtest_writeq(qts, IP53_RUNTIME_PIC_ENABLE,
                 (UINT64_C(1) << 0) | (UINT64_C(1) << 3));
    ip53_runtime_raise_isp_irq(qts);
    g_assert_cmphex(qtest_readq(qts, IP53_RUNTIME_PIC_STATUS) &
                    (UINT64_C(1) << 2), !=, 0);
    g_assert_cmphex(qtest_readq(qts, IP53_PI_PENDING) &
                    ip53_runtime_pi_bit(IP53_RUNTIME_PI_LEVEL_ISP), ==, 0);
    qtest_writeq(qts, IP53_RUNTIME_PIC_ENABLE, enabled);
    g_assert_cmphex(qtest_readq(qts, IP53_PI_PENDING) &
                    ip53_runtime_pi_bit(IP53_RUNTIME_PI_LEVEL_ISP), !=, 0);
    ip53_runtime_clear_isp_irq(qts);
    ip53_runtime_clear_pic_status(qts, 2);
    g_assert_cmphex(qtest_readq(qts, IP53_PI_PENDING) &
                    ip53_runtime_pi_bit(IP53_RUNTIME_PI_LEVEL_ISP), ==, 0);

    /* Reset with a real endpoint asserted, then prove the routes still work. */
    ip53_runtime_raise_ioc4_irq(qts);
    ip53_runtime_raise_isp_irq(qts);
    ip53_runtime_raise_bcm_irq(qts, 2);
    pending = (ip53_runtime_pi_bit(IP53_RUNTIME_PI_LEVEL_IOC4) |
               ip53_runtime_pi_bit(IP53_RUNTIME_PI_LEVEL_ISP) |
               ip53_runtime_pi_bit(IP53_RUNTIME_PI_LEVEL_BCM));
    g_assert_cmphex(qtest_readq(qts, IP53_PI_PENDING) & pending, ==, pending);
    qtest_qmp_assert_success(qts, "{'execute':'system_reset'}");
    g_assert_cmphex(qtest_readq(qts, IP53_RUNTIME_PIC_STATUS), ==, 0);
    g_assert_cmphex(qtest_readq(qts, IP53_PI_PENDING) & pending, ==, 0);
    g_assert_cmphex(qtest_readw(qts, IP53_RUNTIME_ISP_CPU_VIEW + 0x08) &
                    0x000c, ==, 0);
    g_assert_cmphex(qtest_readl(qts, IP53_BCM_CFG + 0x70) & 0x2, !=, 0);

    ip53_runtime_program_interrupt_routes(qts, enabled);
    ip53_runtime_configure_ioc4(qts);
    ip53_runtime_configure_isp(qts);
    ip53_runtime_configure_bcm(qts);
    ip53_runtime_raise_ioc4_irq(qts);
    ip53_runtime_raise_isp_irq(qts);
    ip53_runtime_raise_bcm_irq(qts, 1);
    g_assert_cmphex(qtest_readq(qts, IP53_RUNTIME_PIC_STATUS) & enabled, ==,
                    enabled);
    g_assert_cmphex(qtest_readq(qts, IP53_PI_PENDING) & pending, ==, pending);
    ip53_runtime_clear_ioc4_irq(qts);
    ip53_runtime_clear_isp_irq(qts);
    ip53_runtime_clear_bcm_irq(qts);
    ip53_runtime_clear_pic_status(qts, 0);
    ip53_runtime_clear_pic_status(qts, 2);
    ip53_runtime_clear_pic_status(qts, 3);
    ip53_runtime_test_stop(fixture);
}

/*
 * The Onyx 350's 4-port USB card: three functions at device 2 of the IO9
 * head, INTA and INTC OR-ed onto input 1 and INTB on input 5.
 */
#define ONYX350_USB_CFG(function) \
    (IP53_BCM_RUNTIME_PIC_HEAD0 + 0x22000 + (function) * 0x100)
#define ONYX350_USB_BAR(function) \
    (IP53_IO_SPACE + UINT64_C(0x20000000) + 0x03000000 + (function) * 0x100000)
#define ONYX350_USB_OHCI_CONTROL      0x04
#define ONYX350_USB_OHCI_STATUS       0x0c
#define ONYX350_USB_OHCI_ENABLE       0x10
#define ONYX350_USB_OHCI_PORT1        0x54
#define ONYX350_USB_EHCI_STATUS       0x24
#define ONYX350_USB_EHCI_INTERRUPT    0x28
#define ONYX350_USB_EHCI_PORT0        0x64
#define ONYX350_USB_EHCI_OWNER        0x2000
#define ONYX350_USB_EHCI_PCD          0x04
/* The OHCI operational state, and MIE with the frame and error interrupts. */
#define ONYX350_USB_OHCI_OPERATIONAL  0x80
#define ONYX350_USB_OHCI_INTERRUPTS   0x80000014

/* The PIC's PCI memory window already swaps the little-endian registers. */
static uint32_t onyx350_usb_read(QTestState *qts, unsigned function,
                                 unsigned offset)
{
    return qtest_readl(qts, ONYX350_USB_BAR(function) + offset);
}

static void onyx350_usb_write(QTestState *qts, unsigned function,
                              unsigned offset, uint32_t value)
{
    qtest_writel(qts, ONYX350_USB_BAR(function) + offset, value);
}

/* Number the card's functions, map their BARs and route inputs 1 and 5. */
static void onyx350_usb_setup(QTestState *qts)
{
    const uint64_t io_route = (UINT64_C(15) << 8) | 2;
    const unsigned pins[] = { 1, 5 };
    const unsigned levels[] = { IP53_RUNTIME_PI_LEVEL_ISP,
                                IP53_RUNTIME_PI_LEVEL_BCM };

    qtest_writeq(qts, IP53_BCM_RUNTIME_PIC_HEAD0 + 0x20, 0x209);
    qtest_writeq(qts, IP53_BCM_RUNTIME_PIC_HEAD0 + 0x80, UINT64_C(15) << 20);
    qtest_writeq(qts, IP53_IO_SPACE + UINT64_C(0x1400000) + 0x160, io_route);
    for (unsigned f = 0; f < 3; f++) {
        qtest_writel(qts, ONYX350_USB_CFG(f) + 4, PCI_COMMAND_MEMORY);
        qtest_writel(qts, ONYX350_USB_CFG(f) + 0x10,
                     ONYX350_USB_BAR(f) - IP53_IO_SPACE - 0x20000000);
    }
    for (unsigned i = 0; i < ARRAY_SIZE(pins); i++) {
        qtest_writeq(qts, IP53_RUNTIME_PIC_DEST(pins[i]),
                     ((uint64_t)levels[i] << 48) | IP53_PI_INTERRUPT_ADDRESS);
    }
    qtest_writeq(qts, IP53_RUNTIME_PIC_MODE, (1U << 1) | (1U << 5));
    qtest_writeq(qts, IP53_RUNTIME_PIC_ENABLE, (1U << 1) | (1U << 5));
}

static bool onyx350_usb_pending(QTestState *qts, unsigned level)
{
    return qtest_readq(qts, IP53_PI_PENDING) &
           ip53_runtime_pi_bit(level);
}

/* OHCI function @function raises its line: operational, then a frame ends. */
static void onyx350_usb_raise_ohci(QTestState *qts, unsigned function)
{
    onyx350_usb_write(qts, function, ONYX350_USB_OHCI_CONTROL,
                      ONYX350_USB_OHCI_OPERATIONAL);
    onyx350_usb_write(qts, function, ONYX350_USB_OHCI_ENABLE,
                      ONYX350_USB_OHCI_INTERRUPTS);
    qtest_clock_step(qts, 3000000);
    g_assert_cmphex(onyx350_usb_read(qts, function,
                                     ONYX350_USB_OHCI_STATUS) & 0x14, !=, 0);
}

static void onyx350_usb_clear_ohci(QTestState *qts, unsigned function)
{
    onyx350_usb_write(qts, function, ONYX350_USB_OHCI_ENABLE, 0x80000000);
    onyx350_usb_write(qts, function, ONYX350_USB_OHCI_STATUS, 0xffffffff);
}

/* The EHCI raises INTC: its port goes to the EHCI and a device attaches. */
static void onyx350_usb_raise_ehci(QTestState *qts)
{
    uint32_t port = onyx350_usb_read(qts, 2, ONYX350_USB_EHCI_PORT0);

    onyx350_usb_write(qts, 2, ONYX350_USB_EHCI_PORT0,
                      port & ~ONYX350_USB_EHCI_OWNER);
    onyx350_usb_write(qts, 2, ONYX350_USB_EHCI_INTERRUPT,
                      ONYX350_USB_EHCI_PCD);
    qtest_qmp_assert_success(qts, "{'execute': 'device_add', 'arguments': "
        "{'driver': 'usb-kbd', 'bus': 'usb-bus.0', 'id': 'kbd'}}");
    g_assert_cmphex(onyx350_usb_read(qts, 2, ONYX350_USB_EHCI_STATUS) &
                    ONYX350_USB_EHCI_PCD, !=, 0);
}

static void onyx350_usb_clear_ehci(QTestState *qts)
{
    onyx350_usb_write(qts, 2, ONYX350_USB_EHCI_STATUS,
                      ONYX350_USB_EHCI_PCD);
}

static void test_onyx350_usb_card_functions(void)
{
    static const struct {
        uint32_t id, class_revision, subsystem, pin;
    } fn[3] = {
        { 0x00351033, 0x0c031043, 0x00351033, 1 },
        { 0x00351033, 0x0c031043, 0x00351033, 2 },
        { 0x00e01033, 0x0c032004, 0x00e01033, 3 },
    };
    IP53RuntimeTestFixture *fixture = ip53_onyx350_runtime_test_start(NULL);
    QTestState *qts = fixture->qts;
    uint32_t word;

    for (unsigned f = 0; f < 3; f++) {
        g_assert_true(nasid_test_cpu_readl(qts, 0, ONYX350_USB_CFG(f),
                                           &word));
        g_assert_cmphex(word, ==, fn[f].id);
        g_assert_true(nasid_test_cpu_readl(qts, 0, ONYX350_USB_CFG(f) + 8,
                                           &word));
        g_assert_cmphex(word, ==, fn[f].class_revision);
        g_assert_true(nasid_test_cpu_readl(qts, 0, ONYX350_USB_CFG(f) + 0x2c,
                                           &word));
        g_assert_cmphex(word, ==, fn[f].subsystem);
        g_assert_true(nasid_test_cpu_readl(qts, 0, ONYX350_USB_CFG(f) + 0x3c,
                                           &word));
        g_assert_cmphex((word >> 8) & 0xff, ==, fn[f].pin);
    }
    ip53_runtime_test_stop(fixture);
}

static void test_onyx350_usb_intb_reaches_input_5(void)
{
    IP53RuntimeTestFixture *fixture = ip53_onyx350_runtime_test_start(NULL);
    QTestState *qts = fixture->qts;

    onyx350_usb_setup(qts);
    onyx350_usb_raise_ohci(qts, 1);
    g_assert_cmphex(qtest_readq(qts, IP53_RUNTIME_PIC_STATUS) & 0x22, ==,
                    1U << 5);
    g_assert_true(onyx350_usb_pending(qts, IP53_RUNTIME_PI_LEVEL_BCM));
    g_assert_false(onyx350_usb_pending(qts, IP53_RUNTIME_PI_LEVEL_ISP));
    ip53_runtime_test_stop(fixture);
}

/* INTA and INTC share input 1: it stays high until both lines are down. */
static void test_onyx350_usb_inta_and_intc_share_input_1(void)
{
    IP53RuntimeTestFixture *fixture = ip53_onyx350_runtime_test_start(NULL);
    QTestState *qts = fixture->qts;

    onyx350_usb_setup(qts);
    onyx350_usb_raise_ohci(qts, 0);
    g_assert_cmphex(qtest_readq(qts, IP53_RUNTIME_PIC_STATUS) & 0x22, ==,
                    1U << 1);
    onyx350_usb_raise_ehci(qts);
    g_assert_true(onyx350_usb_pending(qts, IP53_RUNTIME_PI_LEVEL_ISP));

    onyx350_usb_clear_ohci(qts, 0);
    g_assert_true(onyx350_usb_pending(qts, IP53_RUNTIME_PI_LEVEL_ISP));
    onyx350_usb_clear_ehci(qts);
    g_assert_false(onyx350_usb_pending(qts, IP53_RUNTIME_PI_LEVEL_ISP));

    /* A reset with INTC up leaves no stale level behind the gate. */
    qtest_qmp_assert_success(qts, "{'execute': 'device_del', 'arguments': "
                             "{'id': 'kbd'}}");
    onyx350_usb_raise_ehci(qts);
    g_assert_true(onyx350_usb_pending(qts, IP53_RUNTIME_PI_LEVEL_ISP));
    qtest_qmp_assert_success(qts, "{'execute': 'system_reset'}");
    g_assert_cmphex(qtest_readq(qts, IP53_RUNTIME_PIC_STATUS), ==, 0);
    onyx350_usb_setup(qts);
    onyx350_usb_raise_ohci(qts, 0);
    g_assert_true(onyx350_usb_pending(qts, IP53_RUNTIME_PI_LEVEL_ISP));
    onyx350_usb_clear_ohci(qts, 0);
    g_assert_false(onyx350_usb_pending(qts, IP53_RUNTIME_PI_LEVEL_ISP));
    ip53_runtime_test_stop(fixture);
}

/*
 * The launcher puts a keyboard on usb-bus.0. That is the EHCI's bus, and a
 * full-speed device on it lands on the OHCI companion that owns port 0.
 */
static void test_onyx350_usb_keyboard_on_usb_bus_0(void)
{
    IP53RuntimeTestFixture *fixture = ip53_onyx350_runtime_test_start(
        "-device usb-kbd,bus=usb-bus.0,id=kbd");
    QTestState *qts = fixture->qts;
    g_autofree char *bus = qom_child_type(qts, "/machine/io9-io9-d2-f2",
                                          "usb-bus.0");

    g_assert_cmpstr(bus, ==, "usb-bus");
    onyx350_usb_setup(qts);
    /* CurrentConnectStatus of the first OHCI's first port. */
    g_assert_cmphex(onyx350_usb_read(qts, 0, ONYX350_USB_OHCI_PORT1) & 1, ==,
                    1);
    ip53_runtime_test_stop(fixture);
}

/* Audio card: its INTA reaches PIC input 1 as INTC of device 2. */
#define TEZRO_AUDIO_PIC   TEZRO_WIDGET(15)
#define TEZRO_AUDIO_CFG   (TEZRO_AUDIO_PIC + 0x28000)
#define TEZRO_AUDIO_CCS   (TEZRO_AUDIO_PIC + 0x200000 + 0x1000)
#define TEZRO_AUDIO_MT    (TEZRO_AUDIO_CCS + 0x80)

static void test_tezro_audio_card(void)
{
    IP53RuntimeTestFixture *fixture = tezro_multi_start();
    QTestState *qts = fixture->qts;
    g_autofree char *bridge = qom_child_type(qts, "/machine",
                                             "io9-io9-d2-f0");
    g_autofree char *audio = qom_child_type(qts, "/machine",
                                            "io9-io9-d2-d2-f0");
    const uint64_t pic = TEZRO_AUDIO_PIC;
    const uint64_t pi_level = ip53_runtime_pi_bit(IP53_RUNTIME_PI_LEVEL_ISP);
    uint64_t value = 0;
    uint32_t word = 0;

    g_assert_cmpstr(bridge, ==, "ti-pci2050");
    g_assert_cmpstr(audio, ==, "sgi-dm8");

    /* The card answers only once the bridge has numbered its bus. */
    qtest_writeq(qts, pic + 0xc8, (UINT64_C(2) << 16) | (2 << 11));
    g_assert_false(nasid_test_cpu_readl(qts, 0, TEZRO_AUDIO_CFG, &word));
    qtest_writel(qts, pic + 0x22018, 0x00020200);
    g_assert_true(nasid_test_cpu_readl(qts, 0, TEZRO_AUDIO_CFG, &word));
    g_assert_cmphex(word, ==, 0x17241412);
    g_assert_true(nasid_test_cpu_readl(qts, 0, TEZRO_AUDIO_CFG + 0x2c, &word));
    g_assert_cmphex(word, ==, 0x17241412);

    /* A driver's setup: the bridge's I/O window, then the card's BARs. */
    qtest_writel(qts, pic + 0x22004, PCI_COMMAND_IO);
    qtest_writel(qts, pic + 0x2201c, 0x00001111);
    qtest_writel(qts, TEZRO_AUDIO_CFG + 0x10, 0x1001);
    qtest_writel(qts, TEZRO_AUDIO_CFG + 0x14, 0x1081);
    qtest_writel(qts, TEZRO_AUDIO_CFG + 4, PCI_COMMAND_IO);
    qtest_writeq(qts, pic + 0x200, 0);

    /* INTA reaches PIC input 1 of head 0, and nothing else moves. */
    qtest_writeq(qts, pic + 0x130 + 8, ((uint64_t)IP53_RUNTIME_PI_LEVEL_ISP
                                        << 48) | IP53_PI_INTERRUPT_ADDRESS);
    qtest_writeq(qts, pic + 0x118, 1U << 1);
    qtest_writeq(qts, pic + 0x108, 1U << 1);
    /* Mask CCS01 and MT03 to let the error source through, then start. */
    qtest_writel(qts, TEZRO_AUDIO_CCS, 0x0000ef00);
    qtest_writel(qts, TEZRO_AUDIO_MT, 0xf7000000);
    qtest_writel(qts, TEZRO_AUDIO_MT + 0x10, 0x80001000);
    qtest_writel(qts, TEZRO_AUDIO_MT + 0x14, 959);
    qtest_writel(qts, TEZRO_AUDIO_MT + 0x18, 0x0301);
    qtest_clock_step(qts, 1000000);
    /* The card catches its engine up on an access: the failed transfer. */
    g_assert_true(nasid_test_cpu_readl(qts, 0, TEZRO_AUDIO_MT, &word));
    g_assert_cmphex(word & 0xff, ==, 0x08);
    g_assert_true(nasid_test_cpu_readq(qts, 0, pic + 0x100, &value));
    g_assert_cmphex(value, ==, 1U << 1);
    g_assert_cmphex(qtest_readq(qts, IP53_PI_PENDING) & pi_level, ==,
                    pi_level);
    g_assert_cmphex(qtest_readq(qts, IP53_PI_PENDING) &
                    (ip53_runtime_pi_bit(IP53_RUNTIME_PI_LEVEL_IOC4) |
                     ip53_runtime_pi_bit(IP53_RUNTIME_PI_LEVEL_BCM)), ==, 0);
    g_assert_true(nasid_test_cpu_readq(qts, 0, pic + 0x800000 + 0x100,
                                       &value));
    g_assert_cmphex(value, ==, 0);
    g_assert_true(nasid_test_cpu_readq(qts, 0, TEZRO_WIDGET(11) + 0x100,
                                       &value));
    g_assert_cmphex(value, ==, 0);
    g_assert_true(nasid_test_cpu_readq(qts, 0, TEZRO_WIDGET(11) + 0x800000 +
                                       0x100, &value));
    g_assert_cmphex(value, ==, 0);
    ip53_runtime_test_stop(fixture);
}

/* Only the two/four-processor tower with an IP53 has the audio card. */
static void test_tezro_other_topologies_have_no_audio_card(void)
{
    static const struct {
        const char *machine;
        const char *cpus;
        const char *reset_word;
    } others[] = {
        { "tezro,topology=tezro-ip59", "4", "0x00edb385" },
        { "tezro,topology=tezro-one-processor", "1", "0x009bad85" },
        { "tezro,topology=tezro-rack-ip53", "2", "0x009bad85" },
    };

    for (size_t i = 0; i < G_N_ELEMENTS(others); i++) {
        QTestState *qts = ip53_ro_pool_get(others[i].machine, NULL,
                                           others[i].cpus, "4G",
                                           others[i].reset_word, true);
        uint32_t word = 0;

        g_assert_false(nasid_test_cpu_readl(qts, 0,
                                            TEZRO_AUDIO_PIC + 0x22000, &word));
        g_assert_null(qom_child_type(qts, "/machine", "io9-io9-d2-f0"));
    }
}

static void test_ip53_runtime_pxbow_migration(const void *opaque)
{
    bool mismatch = g_str_equal(opaque, "revision4");
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp(
        "sn-builder-ip53-pxbow-migrate-XXXXXX", &error);
    g_autofree char *socket = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    g_autofree char *extra = g_strdup(mismatch ?
        "-global sgi-pic.pxbow-revision=4 -incoming defer" :
        "-incoming defer");
    IP53RuntimeTestFixture *from, *to;
    const char *pxbow = "/machine/pic-pic/pxbow";
    const uint64_t pic_widget = IP53_IO_SPACE +
                                UINT64_C(15) * UINT64_C(0x1000000);
    static const uint8_t reset_ram_seed[] = {
        0x9a, 0x8b, 0x7c, 0x6d, 0x5e, 0x4f, 0x30, 0x21,
    };
    uint8_t reset_ram[sizeof(reset_ram_seed)];
    uint8_t reset_carrier[sizeof(reset_ram_seed)];
    uint8_t restored_ram[sizeof(reset_ram_seed)];
    uint8_t restored_carrier[sizeof(reset_ram_seed)];

    if (mismatch && !g_test_subprocess()) {
        g_test_trap_subprocess(NULL, 120 * G_USEC_PER_SEC, 0);
        g_test_trap_assert_passed();
        g_test_trap_assert_stderr("*IP53 assembly fingerprint mismatch*");
        return;
    }

    g_assert_no_error(error);
    from = ip53_runtime_test_start("origin350", NULL);
    to = ip53_runtime_test_start("origin350", extra);
    g_assert_cmpuint(qom_get_uint(from->qts, pxbow, "revision"), ==, 5);
    g_assert_cmpuint(qom_get_uint(to->qts, pxbow, "revision"), ==,
                     mismatch ? 4 : 5);

    if (!mismatch) {
        qtest_writeq(from->qts,
                     IP53_IO_SPACE + UINT64_C(0x1000000) + 0x780008,
                     UINT64_C(0x53));
        g_assert_cmphex(qtest_readq(
            from->qts, IP53_IO_SPACE + UINT64_C(0x1000000) + 0x780008), ==,
            UINT64_C(0x53));
        qtest_memwrite(from->qts, IP53_RESET_PROM, reset_ram_seed,
                       sizeof(reset_ram_seed));
        qtest_memread(from->qts, IP53_RESET_PROM, reset_ram,
                      sizeof(reset_ram));
        g_assert_cmpmem(reset_ram, sizeof(reset_ram), reset_ram_seed,
                        sizeof(reset_ram_seed));
        g_assert_true(qtest_memread_cpu_debug(
            from->qts, 0, UINT64_C(0xffffffffbfc00000), reset_carrier,
            sizeof(reset_carrier)));
        for (unsigned head = 0; head < 2; head++) {
            uint64_t pic_head = pic_widget + head * UINT64_C(0x800000);
            uint64_t destination = UINT64_C(0x1020304000000000) |
                                  ((uint64_t)head << 32) | 0x55667788;

            qtest_writeq(from->qts, pic_head + 0x130, destination);
            qtest_writel(from->qts, pic_head + 0x134, 0xc0ffee00 + head);
            qtest_writel(from->qts, pic_head + 0x214, 0x1010 + head);
        }
    }
    qtest_writel(from->qts, IP53_IO_SPACE + 0x7c, 0x5a);
    qtest_writel(from->qts, IP53_IO_SPACE + 0x94, 0xa5);
    qtest_writel(from->qts, IP53_IO_SPACE + 0xbc, 0x3c);
    g_assert_cmphex(qtest_readl(from->qts, IP53_IO_SPACE + 0x94), ==,
                    0xa5);
    g_assert_cmphex(qtest_readl(from->qts, IP53_IO_SPACE + 0xbc), ==,
                    0x3c);
    qtest_writel(from->qts, IP53_IO_SPACE + 0x1f4, 0);
    g_assert_cmpuint(qom_get_uint(from->qts, pxbow, "links-alive"), ==,
                     0x8000);

    if (mismatch) {
        qtest_set_expected_status(to->qts, EXIT_FAILURE);
    }
    qtest_qmp_assert_success(to->qts,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from->qts,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    if (mismatch) {
        int64_t deadline = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;

        while (qtest_probe_child(to->qts)) {
            g_assert_cmpint(g_get_monotonic_time(), <, deadline);
            g_usleep(1000);
        }
        g_assert_false(qtest_probe_child(to->qts));
    } else {
        sgi_wait_migration_status(to->qts, "completed", 60);
        g_assert_cmphex(qtest_readq(
            to->qts, IP53_IO_SPACE + UINT64_C(0x1000000) + 0x780008), ==,
            UINT64_C(0x53));
        g_assert_cmphex(qtest_readl(to->qts, IP53_IO_SPACE + 0x7c), ==,
                        0x5a);
        qtest_memread(to->qts, IP53_RESET_PROM, restored_ram,
                      sizeof(restored_ram));
        g_assert_cmpmem(restored_ram, sizeof(restored_ram), reset_ram_seed,
                        sizeof(reset_ram_seed));
        g_assert_true(qtest_memread_cpu_debug(
            to->qts, 0, UINT64_C(0xffffffffbfc00000), restored_carrier,
            sizeof(restored_carrier)));
        g_assert_cmpmem(restored_carrier, sizeof(restored_carrier),
                        reset_carrier, sizeof(reset_carrier));
        g_assert_cmphex(qtest_readl(to->qts, IP53_IO_SPACE + 0x94), ==,
                        0xa5);
        g_assert_cmphex(qtest_readl(to->qts, IP53_IO_SPACE + 0xbc), ==,
                        0x3c);
        g_assert_cmpuint(qom_get_uint(to->qts, pxbow, "links-alive"), ==,
                         0x8000);
        qtest_qmp_assert_success(to->qts, "{'execute':'cont'}");
        qtest_clock_step(to->qts, 20);
        qtest_qmp_assert_success(to->qts, "{'execute':'stop'}");
        g_assert_cmpuint(qom_get_uint(to->qts, pxbow, "links-alive"), ==,
                         0x8800);
        for (unsigned head = 0; head < 2; head++) {
            uint64_t pic_head = pic_widget + head * UINT64_C(0x800000);
            uint64_t destination = 0;
            uint32_t device = 0;

            g_assert_true(nasid_test_cpu_readl(to->qts, 0,
                                                pic_head + 0x214, &device));
            g_assert_cmphex(device, ==, 0x1010 + head);
            g_assert_true(nasid_test_cpu_readq(to->qts, 0,
                                                pic_head + 0x130,
                                                &destination));
            g_assert_cmphex(destination, ==,
                            (UINT64_C(0x10203040) + head) << 32 |
                            (0xc0ffee00 + head));
        }
    }
    g_unlink(socket);
    g_rmdir(dir);
    ip53_runtime_test_stop(to);
    ip53_runtime_test_stop(from);
}

#define NASID_TEST_SPACE_HUB UINT64_C(0x10000000000)
#define NASID_TEST_HUB_LOCAL_REGISTERS \
    (NASID_TEST_SPACE_HUB + UINT64_C(0x10000000))

static void test_ip53_l1_reported_type(void)
{
    IP53RuntimeTestFixture *fixture = ip53_runtime_test_start(
        "origin350,topology=origin350-ip53",
        NULL);
    const uint64_t uart = NASID_TEST_HUB_LOCAL_REGISTERS + 0x80;
    const uint8_t request[] = { 0x10, 0, 4, 0x10, 6, 0, 3, 0 };
    const uint8_t expected[] = {
        0x30, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0x41, 0, 0, 0, 0, 0x37,
    };
    uint8_t reply[32];

    sgi_l1_test_send(fixture->qts, uart, request, sizeof(request), false);
    g_assert_cmpuint(sgi_l1_test_receive(fixture->qts, uart, reply,
                                         sizeof(reply)), ==, sizeof(expected));
    g_assert_cmpmem(reply, sizeof(expected), expected, sizeof(expected));
    ip53_runtime_test_stop(fixture);
}

static void test_ip53_legacy_composition_migration(void)
{
    const char *legacy_binary = g_getenv("QTEST_QEMU_BINARY_SRC");
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp(
        "sn-builder-ip53-legacy-migrate-XXXXXX", &error);
    g_autofree char *socket = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    IP53RuntimeTestFixture *from, *to;

    if (!legacy_binary) {
        g_test_skip("QTEST_QEMU_BINARY_SRC is needed for the legacy stream");
        return;
    }
    if (!g_test_subprocess()) {
        g_test_trap_subprocess(NULL, 30 * G_USEC_PER_SEC, 0);
        g_test_trap_assert_passed();
        g_test_trap_assert_stderr("*IP53 assembly fingerprint mismatch*");
        return;
    }

    g_assert_no_error(error);
    from = ip53_runtime_test_start_with_binary(
        "QTEST_QEMU_BINARY_SRC", "origin350", NULL);
    to = ip53_runtime_test_start("origin350",
                                 "-incoming defer");
    {
        uint32_t status;

        g_assert_true(nasid_test_cpu_readl(from->qts, 0,
                                           IP53_IO_SPACE + 0x0c, &status));
        g_assert_cmphex((status >> 6) & 0xf, ==, 0);
    }
    qtest_writel(from->qts, IP53_IO_SPACE + 0x7c, 0x5a);
    qtest_writel(from->qts, IP53_IO_SPACE + 0x94, 0xa5);
    qtest_writel(from->qts, IP53_IO_SPACE + 0xbc, 0x3c);
    qtest_set_expected_status(to->qts, EXIT_FAILURE);
    qtest_qmp_assert_success(to->qts,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from->qts,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    {
        int64_t deadline = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;

        while (qtest_probe_child(to->qts)) {
            g_assert_cmpint(g_get_monotonic_time(), <, deadline);
            g_usleep(1000);
        }
        g_assert_false(qtest_probe_child(to->qts));
    }
    if (qtest_probe_child(from->qts)) {
        qtest_qmp_assert_success(from->qts, "{'execute':'quit'}");
    }
    ip53_runtime_test_stop(to);
    ip53_runtime_test_stop(from);
    g_unlink(socket);
    g_rmdir(dir);
}

static void test_ip53_reset_policy_migration_peer(const void *opaque)
{
    bool prior_is_sender = g_str_equal(opaque, "prior-to-current");
    const char *prior_binary = g_getenv("QTEST_QEMU_BINARY_SRC");
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp(
        "sn-builder-ip53-reset-policy-migrate-XXXXXX", &error);
    g_autofree char *socket = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    IP53RuntimeTestFixture *from;
    IP53RuntimeTestFixture *to;

    if (!prior_binary || !g_file_test(prior_binary, G_FILE_TEST_IS_EXECUTABLE)) {
        g_test_skip("QTEST_QEMU_BINARY_SRC must name the retained pre-reset "
                    "policy executable");
        return;
    }
    if (!g_test_subprocess()) {
        g_test_trap_subprocess(NULL, 30 * G_USEC_PER_SEC, 0);
        g_test_trap_assert_passed();
        g_test_trap_assert_stderr("*IP53 assembly fingerprint mismatch*");
        return;
    }

    g_assert_no_error(error);
    if (prior_is_sender) {
        from = ip53_runtime_test_start_with_binary(
            "QTEST_QEMU_BINARY_SRC", "origin350", NULL);
        to = ip53_runtime_test_start(
            "origin350", "-incoming defer");
    } else {
        from = ip53_runtime_test_start(
            "origin350", NULL);
        to = ip53_runtime_test_start_with_binary(
            "QTEST_QEMU_BINARY_SRC", "origin350",
            "-incoming defer");
    }
    qtest_set_expected_status(to->qts, EXIT_FAILURE);
    qtest_qmp_assert_success(to->qts,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from->qts,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    {
        int64_t deadline = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;

        while (qtest_probe_child(to->qts)) {
            g_assert_cmpint(g_get_monotonic_time(), <, deadline);
            g_usleep(1000);
        }
        g_assert_false(qtest_probe_child(to->qts));
    }
    if (qtest_probe_child(from->qts)) {
        qtest_qmp_assert_success(from->qts, "{'execute':'quit'}");
    }
    ip53_runtime_test_stop(to);
    ip53_runtime_test_stop(from);
    g_unlink(socket);
    g_rmdir(dir);
}

static void test_ip53_previous_cpu_pio_migration(void)
{
    const char *legacy_binary = g_getenv("QTEST_QEMU_BINARY_SRC");
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp(
        "sn-builder-ip53-previous-pio-XXXXXX", &error);
    g_autofree char *socket = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    IP53RuntimeTestFixture *from, *to;
    uint64_t pic_head = IP53_IO_SPACE + UINT64_C(15) * UINT64_C(0x1000000);
    uint64_t io_registers = IP53_IO_SPACE + UINT64_C(0x1400000);
    uint64_t ioc4_config = pic_head + UINT64_C(0x21000);
    uint64_t ioc4_memory = IP53_IO_SPACE + UINT64_C(0x21000000);
    uint64_t ioc4_short = pic_head + UINT64_C(0x600000);
    uint64_t itte = (UINT64_C(15) << 8) | 2;
    uint32_t pio_value;
    uint32_t raw_value;

    if (!legacy_binary) {
        g_test_skip("QTEST_QEMU_BINARY_SRC is needed for the previous binary");
        return;
    }
    if (!g_test_subprocess()) {
        g_test_trap_subprocess(NULL, 30 * G_USEC_PER_SEC, 0);
        g_test_trap_assert_passed();
        g_test_trap_assert_stderr("*IP53 assembly fingerprint mismatch*");
        return;
    }

    g_assert_no_error(error);
    from = ip53_runtime_test_start_with_binary(
        "QTEST_QEMU_BINARY_SRC", "origin350", NULL);
    to = ip53_runtime_test_start("origin350",
                                 "-incoming defer");

    /* Establish the previous binary's CPU-visible IOC4 PIO placement. */
    qtest_writel(from->qts, ioc4_config + 4, PCI_COMMAND_MEMORY);
    qtest_writel(from->qts, ioc4_config + 0x10, 0x01000000);
    g_assert_cmphex(qtest_readl(from->qts, ioc4_config + 4) & 0xffff, ==,
                    PCI_COMMAND_MEMORY);
    g_assert_cmphex(qtest_readl(from->qts, ioc4_config + 0x10), ==,
                    0x01000000);
    qtest_writeq(from->qts, pic_head + 0x210, 0x1010);
    g_assert_cmphex(qtest_readq(from->qts, pic_head + 0x210), ==, 0x1010);
    qtest_writeq(from->qts, io_registers + 0x160, itte);
    g_assert_cmphex(qtest_readq(from->qts, io_registers + 0x160), ==, itte);
    qtest_writel(from->qts, ioc4_memory + 0x10, bswap32(0x40));
    raw_value = qtest_readl(from->qts, ioc4_memory + 0x10);
    g_assert_cmphex(raw_value, ==, bswap32(0x40));
    g_assert_true(nasid_test_cpu_readl(from->qts, 0,
                                       ioc4_short + 0x10, &pio_value));
    g_assert_cmphex(pio_value, ==, bswap32(0x40));
    g_assert_cmphex(pio_value, ==, raw_value);

    qtest_set_expected_status(to->qts, EXIT_FAILURE);
    qtest_qmp_assert_success(to->qts,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from->qts,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    {
        int64_t deadline = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;

        while (qtest_probe_child(to->qts)) {
            g_assert_cmpint(g_get_monotonic_time(), <, deadline);
            g_usleep(1000);
        }
        g_assert_false(qtest_probe_child(to->qts));
    }
    if (qtest_probe_child(from->qts)) {
        qtest_qmp_assert_success(from->qts, "{'execute':'quit'}");
    }
    ip53_runtime_test_stop(to);
    ip53_runtime_test_stop(from);
    g_unlink(socket);
    g_rmdir(dir);
}

static void test_ip53_previous_direct64_migration(void)
{
    const char *legacy_binary = g_getenv("QTEST_QEMU_BINARY_SRC");
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp(
        "sn-builder-ip53-previous-direct64-XXXXXX", &error);
    g_autofree char *socket = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    IP53RuntimeTestFixture *from, *to;

    if (!legacy_binary) {
        g_test_skip("QTEST_QEMU_BINARY_SRC is needed for the "
                    "pre-direct64 binary");
        return;
    }
    if (!g_test_subprocess()) {
        g_test_trap_subprocess(NULL, 30 * G_USEC_PER_SEC, 0);
        g_test_trap_assert_passed();
        g_test_trap_assert_stderr("*IP53 assembly fingerprint mismatch*");
        return;
    }

    g_assert_no_error(error);
    from = ip53_runtime_test_start_with_binary(
        "QTEST_QEMU_BINARY_SRC", "origin350",
        NULL);
    to = ip53_runtime_test_start("origin350",
                                 "-incoming defer");
    qtest_set_expected_status(to->qts, EXIT_FAILURE);
    qtest_qmp_assert_success(to->qts,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from->qts,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    {
        int64_t deadline = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;

        while (qtest_probe_child(to->qts)) {
            g_assert_cmpint(g_get_monotonic_time(), <, deadline);
            g_usleep(1000);
        }
        g_assert_false(qtest_probe_child(to->qts));
    }
    if (qtest_probe_child(from->qts)) {
        qtest_qmp_assert_success(from->qts, "{'execute':'quit'}");
    }
    ip53_runtime_test_stop(to);
    ip53_runtime_test_stop(from);
    g_unlink(socket);
    g_rmdir(dir);
}

/*
 * The Bedrock's crossbar entry port, read from its widget control, and the
 * port the PICs' crossbars name as the host. Published PROM traces print 0xb
 * for an Onyx 350 graphics blade and 0xa for a Tezro deskside. The Origin
 * 350's 0xb is an approximation and the Onyx 4's an inference; this pins
 * the model's value, not the hardware's.
 */
static void ip53_check_host_widget(QTestState *qts, uint64_t expect,
                                   const char *pic, const char *pic2)
{
    uint64_t control = 0;
    const char *pics[] = { pic, pic2 };

    for (int i = 0; i < 2; i++) {
        if (pics[i]) {
            g_assert_cmpuint(qom_get_uint(qts, pics[i],
                                          "pxbow-host-widget"), ==, expect);
        }
    }
    g_assert_true(nasid_test_cpu_readq(qts, 0,
                                       IP53_IO_SPACE + UINT64_C(0x1400020),
                                       &control));
    g_assert_cmphex(control & 0xf, ==, expect);
}

static void test_ip53_onyx350_host_widget(void)
{
    ip53_check_host_widget(
        ip53_ro_pool_get("onyx350,topology=onyx350-ip53", NULL,
                         "4", "8G", "0x009caf85", true),
        0xb, "/machine/pic-pic", NULL);
    ip53_check_host_widget(
        ip53_ro_pool_get("onyx350,topology=onyx350-ip59", NULL,
                         "4", "8G", "0x00edb385", true),
        0xb, "/machine/pic-pic", NULL);
}

static void test_ip53_other_products_host_widget(void)
{
    ip53_check_host_widget(
        ip53_ro_pool_get("origin350", NULL, "4", "2G", "0x009bad85", true),
        0xb, "/machine/pic-pic", NULL);
    ip53_check_host_widget(
        ip53_ro_pool_get("origin350,topology=origin350-ip59", NULL,
                         "4", "2G", "0x00edb385", true),
        0xb, "/machine/pic-pic", NULL);
    ip53_check_host_widget(
        ip53_ro_pool_get("tezro,topology=tezro-ip53", NULL,
                         "4", "4G", "0x009bad85", true),
        0xa, "/machine/pic-pic-xio-f", "/machine/pic-pic-xio-b");
}

static void test_ip53_widget_zero_pxbow_identity(void)
{
    IP53RuntimeTestFixture *fixture = ip53_runtime_test_start(
        "origin350", NULL);
    const char *pxbow = "/machine/pic-pic/pxbow";
    uint64_t pic_widget = IP53_IO_SPACE + UINT64_C(15) * UINT64_C(0x1000000);
    uint32_t identity = 0;
    uint64_t pic_head0 = 0;
    uint64_t pic_head1 = 0;
    uint64_t pic_control = 0;

    g_assert_true(nasid_test_cpu_readl(fixture->qts, 0, IP53_IO_SPACE + 4,
                                       &identity));
    g_assert_cmphex((identity >> 12) & 0xffff, ==, 0xd100);
    g_assert_cmphex((identity >> 1) & 0x7ff, ==, 0);
    g_assert_cmphex(identity & 1, ==, 1);
    /* The word says revision 3; the behaviour input stays revision 5. */
    g_assert_cmphex(identity, ==, 0x3d100001);
    g_assert_cmpuint(qom_get_uint(fixture->qts, pxbow, "revision"), ==, 5);
    g_assert_cmpuint(qom_get_uint(fixture->qts, pxbow, "part"), ==, 0xd100);
    g_assert_cmpuint(qom_get_uint(fixture->qts, pxbow, "manufacturer"), ==,
                     0);
    g_assert_cmpuint(qom_get_uint(fixture->qts, pxbow, "links-present"), ==,
                     0x8800);
    g_assert_cmpuint(qom_get_uint(fixture->qts, pxbow,
                                 "startup-links-alive"), ==, 0x8800);
    g_assert_cmpuint(qom_get_uint(fixture->qts, pxbow,
                                 "link-reset-restore-alive"), ==, 0x8800);
    g_assert_cmpuint(qom_get_uint(fixture->qts, pxbow, "links-alive"), ==,
                     0x8800);
    /*
     * The empty ports report failure mode alone. The 8-bit width bit an
     * empty port of the Octane2's standalone revision 5 Crossbow reads is
     * unmeasured on this crossbar.
     */
    for (unsigned int widget = 8; widget < 15; widget++) {
        uint32_t aux = 0;

        if (widget == 11) {
            continue;
        }
        g_assert_true(nasid_test_cpu_readl(fixture->qts, 0,
                                           IP53_IO_SPACE + 0x13c +
                                           (widget - 8) * 0x40, &aux));
        g_assert_cmphex(aux, ==, 0x40);
    }
    g_assert_true(nasid_test_cpu_readq(fixture->qts, 0, pic_widget,
                                       &pic_head0));
    g_assert_true(nasid_test_cpu_readq(fixture->qts, 0,
                                       pic_widget + UINT64_C(0x800000),
                                       &pic_head1));
    g_assert_cmphex((pic_head0 >> 28) & 0xf, ==, 3);
    g_assert_cmphex((pic_head0 >> 12) & 0xffff, ==, 0xd102);
    g_assert_cmphex((pic_head0 & 0xffe) >> 1, ==, 0x24);
    g_assert_cmphex((pic_head1 >> 28) & 0xf, ==, 3);
    g_assert_cmphex((pic_head1 >> 12) & 0xffff, ==, 0xd112);
    g_assert_cmphex((pic_head1 & 0xffe) >> 1, ==, 0x24);

    qtest_writeq(fixture->qts, pic_widget + 0x20, 0x20a);
    qtest_writeq(fixture->qts, pic_widget + UINT64_C(0x800000) + 0x20, 0x205);
    g_assert_true(nasid_test_cpu_readq(fixture->qts, 0, pic_widget + 0x20,
                                       &pic_control));
    g_assert_cmphex(pic_control, ==, 0x20a);
    g_assert_true(nasid_test_cpu_readq(fixture->qts, 0,
                                       pic_widget + UINT64_C(0x800000) + 0x20,
                                       &pic_control));
    g_assert_cmphex(pic_control, ==, 0x205);

    {
        static const struct {
            const char *property;
            uint64_t value;
            uint64_t attempted;
        } properties[] = {
            { "pxbow-host-widget", 11, 10 },
            { "pxbow-pic-widget", 15, 14 },
            { "pxbow-revision", 5, 4 },
        };
        size_t i;

        for (i = 0; i < G_N_ELEMENTS(properties); i++) {
            g_autoptr(QDict) failure = qtest_qmp_assert_failure_ref(
                fixture->qts,
                "{'execute':'qom-set','arguments':{'path':'/machine/pic-pic',"
                "'property':%s,'value':%" PRIu64 "}}",
                properties[i].property, properties[i].attempted);

            g_assert_nonnull(failure);
            g_assert_cmpuint(qom_get_uint(fixture->qts, "/machine/pic-pic",
                                           properties[i].property), ==,
                             properties[i].value);
        }
    }

    ip53_runtime_test_stop(fixture);
}

/*
 * Widget zero reports revision 3 on every IP53-family composition, as real
 * machines print, while the Crossbow behaviour input keeps its revision 5
 * (docs/system/mips/sgi/hardware/pic.rst, "Widget 0").
 *
 * The word is checked with the 32-bit read the PROM issues. The model refuses
 * an aligned 64-bit read of widget zero's identity, which a strict reading of
 * the manual would ask for. That refusal is the Crossbow model's own access
 * rule and goes beyond it, so this test does not assert it.
 */
static void test_ip53_widget_zero_reports_revision_three(void)
{
    static const struct {
        const char *machine;
        const char *cpus;
        const char *memory;
        const char *mode;
    } compositions[] = {
        { "origin350,topology=origin350-ip53", "4", "2G", "0x009bad85" },
        { "onyx350,topology=onyx350-ip53", "4", "8G", "0x009caf85" },
        { "tezro,topology=tezro-one-processor", "1", "4G", "0x009bad85" },
        { "tezro,topology=tezro-ip53", "4", "4G", "0x009bad85" },
        { "tezro,topology=tezro-rack-ip53", "1", "4G", "0x009bad85" },
        { "onyx4,topology=onyx4", "4", "8G", "0x00edb385" },
    };

    for (size_t i = 0; i < G_N_ELEMENTS(compositions); i++) {
        IP53RuntimeTestFixture *fixture =
            ip53_runtime_test_start_with_binary_profile(
                NULL, compositions[i].machine, NULL, compositions[i].cpus,
                compositions[i].memory, compositions[i].mode);
        QTestState *qts = fixture->qts;
        uint32_t identity = 0;

        for (unsigned int pass = 0; pass < 2; pass++) {
            g_assert_true(nasid_test_cpu_readl(qts, 0, IP53_IO_SPACE + 4,
                                               &identity));
            g_assert_cmphex(identity, ==, 0x3d100001);
            qtest_qmp_assert_success(qts, "{'execute':'system_reset'}");
        }
        ip53_runtime_test_stop(fixture);
    }
}

/* The reported identity revision is configuration and survives migration. */
static void test_ip53_widget_zero_revision_survives_migration(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("sn-builder-ip53-id-migrate-XXXXXX",
                                          &error);
    g_autofree char *socket = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    IP53RuntimeTestFixture *from, *to;
    uint32_t identity = 0;

    g_assert_no_error(error);
    from = ip53_runtime_test_start("origin350", NULL);
    to = ip53_runtime_test_start("origin350", "-incoming defer");
    qtest_qmp_assert_success(to->qts,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from->qts,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    sgi_wait_migration_status(from->qts, "completed", 30);
    sgi_wait_migration_status(to->qts, "completed", 30);
    g_assert_true(nasid_test_cpu_readl(to->qts, 0, IP53_IO_SPACE + 4,
                                       &identity));
    g_assert_cmphex(identity, ==, 0x3d100001);
    ip53_runtime_test_stop(to);
    ip53_runtime_test_stop(from);
    g_unlink(socket);
    g_rmdir(dir);
}

/* A 32-bit store from the first processor; the result is the bus status. */
static MemTxResult ip53_write32(QTestState *qts, uint64_t address,
                                uint32_t value)
{
    return memtx_store(qts, address, value, 4);
}

static void ip53_store_ok(QTestState *qts, uint64_t address, uint32_t value)
{
    g_assert_cmpint(ip53_write32(qts, address, value), ==, MEMTX_OK);
}

/*
 * The stock PROM's crossbar check stores to the two read-only error
 * address registers on purpose and expects the stores to complete, status
 * bit 5 to set, status bits 9:6 to hold the requester's widget, and with
 * the access-error interrupt enabled a vector 0x10 write to the processor
 * interface's interrupt-modify register. It also locks the crossbar with
 * bit 1 of link 0xf's arbitration-upper register. A real deskside Tezro
 * passes it. It holds with either value of the revision input (see
 * docs/system/mips/sgi/hardware/xbow.rst).
 */
static void ip53_assert_crossbar_register_check(const char *extra)
{
    IP53RuntimeTestFixture *fixture = ip53_runtime_test_start("origin350",
                                                              extra);
    QTestState *qts = fixture->qts;
    uint64_t destination = IP53_PI_INTERRUPT_ADDRESS;
    uint32_t value = 0;
    uint64_t pending = 0;

    /* Control 0: a store to either register completes and sets bit 5. */
    ip53_store_ok(qts, IP53_IO_SPACE + 0x1c, 0xdeadbeef);
    g_assert_true(nasid_test_cpu_readl(qts, 0, IP53_IO_SPACE + 0x54, &value));
    g_assert_cmphex(value & (1U << 5), ==, 1U << 5);
    /* The clearing read acknowledged it; the requester's widget stays. */
    g_assert_true(nasid_test_cpu_readl(qts, 0, IP53_IO_SPACE + 0x0c, &value));
    g_assert_cmphex(value, ==, 0xb << 6);
    ip53_store_ok(qts, IP53_IO_SPACE + 0x14, 0);
    g_assert_true(nasid_test_cpu_readl(qts, 0, IP53_IO_SPACE + 0x54, &value));
    g_assert_cmphex(value & (1U << 5), ==, 1U << 5);

    /* Enabled and routed to the processor interface as vector 0x10. */
    ip53_store_ok(qts, IP53_IO_SPACE + 0x34,
                  (UINT32_C(0x10) << 24) | (11 << 16) |
                  (uint32_t)((destination >> 32) & 0xffff));
    ip53_store_ok(qts, IP53_IO_SPACE + 0x3c, (uint32_t)destination);
    ip53_store_ok(qts, IP53_IO_SPACE + 0x24, 1U << 5);
    g_assert_true(nasid_test_cpu_readq(qts, 0, IP53_PI_PENDING, &pending));
    g_assert_cmphex(pending & (UINT64_C(1) << 16), ==, 0);
    ip53_store_ok(qts, IP53_IO_SPACE + 0x14, 0);
    g_assert_true(nasid_test_cpu_readl(qts, 0, IP53_IO_SPACE + 0x0c, &value));
    g_assert_cmphex(value & (1U << 5), ==, 1U << 5);
    g_assert_true(nasid_test_cpu_readq(qts, 0, IP53_PI_PENDING, &pending));
    g_assert_cmphex(pending & (UINT64_C(1) << 16), ==, UINT64_C(1) << 16);

    /* Link 0xf's arbitration-upper bit 1 is the PROM's crossbar lock. */
    ip53_store_ok(qts, IP53_IO_SPACE + 0x2dc, 2);
    g_assert_true(nasid_test_cpu_readl(qts, 0, IP53_IO_SPACE + 0x2dc, &value));
    g_assert_cmphex(value & 2, ==, 2);
    ip53_store_ok(qts, IP53_IO_SPACE + 0x2dc, 0);
    g_assert_true(nasid_test_cpu_readl(qts, 0, IP53_IO_SPACE + 0x2dc, &value));
    g_assert_cmphex(value & 2, ==, 0);
    ip53_runtime_test_stop(fixture);
}

static void test_ip53_crossbar_accepts_error_address_writes(void)
{
    ip53_assert_crossbar_register_check(MEMTX_TEST_DEVICE);
    ip53_assert_crossbar_register_check(
        MEMTX_TEST_DEVICE "-global sgi-pic.pxbow-revision=3");
}

static void test_ip53_widget_zero_status_source(void)
{
    IP53RuntimeTestFixture *fixture = ip53_runtime_test_start(
        "origin350", NULL);
    uint32_t status = 0;

    /* Seed widget-zero status, then read it through host ingress 11. */
    (void)qtest_readl(fixture->qts, IP53_IO_SPACE + 0x1004);
    g_assert_true(nasid_test_cpu_readl(fixture->qts, 0,
                                       IP53_IO_SPACE + 0x0c, &status));
    g_assert_cmphex((status >> 6) & 0xf, ==, 11);

    g_assert_true(nasid_test_cpu_readl(fixture->qts, 0,
                                       IP53_IO_SPACE + 0x54, &status));
    g_assert_cmphex((status >> 6) & 0xf, ==, 11);
    ip53_runtime_test_stop(fixture);
}

static void test_ip53_pxbow_route_fences_and_interrupt(void)
{
    IP53RuntimeTestFixture *fixture = ip53_runtime_test_start(
        "origin350", NULL);
    const char *pxbow = "/machine/pic-pic/pxbow";
    uint64_t pic_widget = IP53_IO_SPACE + UINT64_C(15) * UINT64_C(0x1000000);
    uint64_t packet_widget = IP53_IO_SPACE + UINT64_C(11) * UINT64_C(0x1000000);
    uint64_t value = 0;
    uint64_t destination_value = 0;
    uint32_t device_value = 0;
    uint32_t status;
    uint32_t upper = (UINT32_C(0x34) << 24) | (11 << 16) |
                     (uint32_t)((IP53_PI_INTERRUPT_ADDRESS >> 32) & 0xffff);
    uint32_t lower = (uint32_t)IP53_PI_INTERRUPT_ADDRESS;

    /*
     * Non-identity word writes must reach the PIC CPU face on both heads.
     * Widget identity also answers on the packet face, so it cannot prove
     * that this processor route reached the selected endpoint.
     */
    for (unsigned head = 0; head < 2; head++) {
        uint64_t pic_head = pic_widget + head * UINT64_C(0x800000);
        uint64_t destination = UINT64_C(0x1234567800000000) |
                              ((uint64_t)head << 32) | 0x55667788;
        uint64_t observed_destination = 0;
        uint32_t device = 0x1010 + head;
        uint32_t observed_device = 0;

        qtest_writeq(fixture->qts, pic_head + 0x130, destination);
        qtest_writel(fixture->qts, pic_head + 0x134, 0xaabbcc00 + head);
        qtest_writel(fixture->qts, pic_head + 0x214, device);
        g_assert_true(nasid_test_cpu_readl(fixture->qts, 0,
                                            pic_head + 0x214,
                                            &observed_device));
        g_assert_cmphex(observed_device, ==, device);
        g_assert_true(nasid_test_cpu_readq(fixture->qts, 0,
                                            pic_head + 0x130,
                                            &observed_destination));
        g_assert_cmphex(observed_destination, ==,
                        (destination & UINT64_C(0xffffffff00000000)) |
                        (0xaabbcc00 + head));
    }

    /* The experiment exposes revision-5 fences through the CPU widget-zero view. */
    qtest_writel(fixture->qts, IP53_IO_SPACE + 0x7c, 0x5a);
    qtest_writel(fixture->qts, IP53_IO_SPACE + 0x94, 0xa5);
    qtest_writel(fixture->qts, IP53_IO_SPACE + 0xbc, 0x3c);
    g_assert_cmphex(qtest_readl(fixture->qts, IP53_IO_SPACE + 0x7c), ==,
                    0x5a);
    g_assert_cmphex(qtest_readl(fixture->qts, IP53_IO_SPACE + 0x94), ==,
                    0xa5);
    g_assert_cmphex(qtest_readl(fixture->qts, IP53_IO_SPACE + 0xbc), ==,
                    0x3c);

    /* Widget-zero access errors raise a routed packet to Bedrock's PI bank. */
    qtest_writel(fixture->qts, IP53_IO_SPACE + 0x34, upper);
    qtest_writel(fixture->qts, IP53_IO_SPACE + 0x3c, lower);
    qtest_writel(fixture->qts, IP53_IO_SPACE + 0x24, 1 << 5);
    g_assert_cmphex(qtest_readq(fixture->qts, IP53_PI_PENDING) &
                    IP53_PI_PENDING_BIT, ==, 0);
    (void)qtest_readl(fixture->qts, IP53_IO_SPACE + 0x1004);
    status = qtest_readl(fixture->qts, IP53_IO_SPACE + 0x0c);
    g_assert_cmphex(status & (1 << 23), ==, 1 << 23);
    g_assert_cmphex(qtest_readq(fixture->qts, IP53_PI_PENDING) &
                    IP53_PI_PENDING_BIT, ==, IP53_PI_PENDING_BIT);
    (void)qtest_readl(fixture->qts, IP53_IO_SPACE + 0x54);
    g_assert_cmphex(qtest_readq(fixture->qts, IP53_PI_PENDING) &
                    IP53_PI_PENDING_BIT, ==, 0);

    /* Widget 11 is the packet face; the CPU PIO window must refuse it. */
    g_assert_false(nasid_test_cpu_readq(fixture->qts, 0,
                                        packet_widget + 0x20, &value));

    /* The PXBOW pulse changes link state while PIC keeps its widget control. */
    g_assert_true(nasid_test_cpu_readq(fixture->qts, 0, pic_widget + 0x20,
                                       &value));
    g_assert_cmphex(value, ==, 0x0f00320f);
    qtest_writel(fixture->qts, IP53_IO_SPACE + 0x1f4, 0);
    g_assert_cmpuint(qom_get_uint(fixture->qts, pxbow, "links-alive"), ==,
                     0x8000);
    g_assert_true(nasid_test_cpu_readq(fixture->qts, 0, pic_widget + 0x20,
                                       &value));
    qtest_qmp_assert_success(fixture->qts, "{'execute':'cont'}");
    qtest_clock_step(fixture->qts, 20);
    qtest_qmp_assert_success(fixture->qts, "{'execute':'stop'}");
    g_assert_true(nasid_test_cpu_readq(fixture->qts, 0, pic_widget + 0x20,
                                       &value));
    g_assert_cmphex(value, ==, 0x0f00320f);
    g_assert_cmpuint(qom_get_uint(fixture->qts, pxbow, "links-alive"), ==,
                     0x8800);

    qtest_qmp_assert_success(fixture->qts,
        "{'execute':'qom-set','arguments':{'path':%s,"
        "'property':'links-alive','value':%u}}", pxbow, 0x8000);
    qtest_writel(fixture->qts, pic_widget + 0x214, 0x101f);
    qtest_writel(fixture->qts, pic_widget + 0x134, 0xdeadbeef);
    g_assert_false(nasid_test_cpu_readl(fixture->qts, 0,
                                        pic_widget + 0x214, &device_value));
    g_assert_false(nasid_test_cpu_readq(fixture->qts, 0,
                                        pic_widget + 0x130,
                                        &destination_value));
    g_assert_false(nasid_test_cpu_readq(fixture->qts, 0, pic_widget + 0x20,
                                        &value));
    qtest_qmp_assert_success(fixture->qts,
        "{'execute':'qom-set','arguments':{'path':%s,"
        "'property':'links-alive','value':%u}}", pxbow, 0x8800);
    g_assert_true(nasid_test_cpu_readq(fixture->qts, 0, pic_widget + 0x20,
                                       &value));
    for (unsigned head = 0; head < 2; head++) {
        uint64_t pic_head = pic_widget + head * UINT64_C(0x800000);

        g_assert_true(nasid_test_cpu_readl(fixture->qts, 0,
                                            pic_head + 0x214, &device_value));
        g_assert_cmphex(device_value, ==, 0x1010 + head);
        g_assert_true(nasid_test_cpu_readq(fixture->qts, 0,
                                            pic_head + 0x130,
                                            &destination_value));
        g_assert_cmphex(destination_value, ==,
                        (UINT64_C(0x12345678) + head) << 32 |
                        (0xaabbcc00 + head));
    }

    qtest_writel(fixture->qts, IP53_IO_SPACE + 0x2f4, 0);
    g_assert_cmpuint(qom_get_uint(fixture->qts, pxbow, "links-alive"), ==,
                     0x800);
    g_assert_true(nasid_test_cpu_readq(fixture->qts, 0, pic_widget + 0x20,
                                       &value));
    qtest_qmp_assert_success(fixture->qts, "{'execute':'cont'}");
    qtest_clock_step(fixture->qts, 20);
    qtest_qmp_assert_success(fixture->qts, "{'execute':'stop'}");
    g_assert_true(nasid_test_cpu_readq(fixture->qts, 0, pic_widget + 0x20,
                                       &value));
    g_assert_cmphex(value, ==, 0x0f00320f);
    g_assert_cmpuint(qom_get_uint(fixture->qts, pxbow, "links-alive"), ==,
                     0x8800);
    qtest_qmp_assert_success(fixture->qts,
        "{'execute':'qom-set','arguments':{'path':%s,"
        "'property':'links-alive','value':%u}}", pxbow, 0x800);
    qtest_writel(fixture->qts, pic_widget + 0x214, 0x101f);
    qtest_writel(fixture->qts, pic_widget + 0x134, 0xdeadbeef);
    g_assert_false(nasid_test_cpu_readl(fixture->qts, 0,
                                        pic_widget + 0x214, &device_value));
    g_assert_false(nasid_test_cpu_readq(fixture->qts, 0,
                                        pic_widget + 0x130,
                                        &destination_value));
    g_assert_false(nasid_test_cpu_readq(fixture->qts, 0, pic_widget + 0x20,
                                        &value));
    qtest_qmp_assert_success(fixture->qts,
        "{'execute':'qom-set','arguments':{'path':%s,"
        "'property':'links-alive','value':%u}}", pxbow, 0x8800);
    g_assert_true(nasid_test_cpu_readq(fixture->qts, 0, pic_widget + 0x20,
                                       &value));
    for (unsigned head = 0; head < 2; head++) {
        uint64_t pic_head = pic_widget + head * UINT64_C(0x800000);

        g_assert_true(nasid_test_cpu_readl(fixture->qts, 0,
                                            pic_head + 0x214, &device_value));
        g_assert_cmphex(device_value, ==, 0x1010 + head);
        g_assert_true(nasid_test_cpu_readq(fixture->qts, 0,
                                            pic_head + 0x130,
                                            &destination_value));
        g_assert_cmphex(destination_value, ==,
                        (UINT64_C(0x12345678) + head) << 32 |
                        (0xaabbcc00 + head));
    }

    qtest_qmp_assert_success(fixture->qts, "{'execute':'system_reset'}");
    g_assert_cmpuint(qom_get_uint(fixture->qts, pxbow, "links-alive"), ==,
                     0x8800);
    g_assert_cmpuint(qom_get_uint(fixture->qts, "/machine/pic-pic",
                                  "pxbow-host-widget"), ==, 11);
    g_assert_cmpuint(qom_get_uint(fixture->qts, "/machine/pic-pic",
                                  "pxbow-pic-widget"), ==, 15);
    for (unsigned head = 0; head < 2; head++) {
        uint64_t pic_head = pic_widget + head * UINT64_C(0x800000);

        g_assert_true(nasid_test_cpu_readl(fixture->qts, 0,
                                            pic_head + 0x214, &device_value));
        g_assert_cmphex(device_value, ==, 0x18001004);
        g_assert_true(nasid_test_cpu_readq(fixture->qts, 0,
                                            pic_head + 0x130,
                                            &destination_value));
        g_assert_cmphex(destination_value, ==, 0);
        qtest_writel(fixture->qts, pic_head + 0x214, 0x1010 + head);
        qtest_writeq(fixture->qts, pic_head + 0x130,
                     UINT64_C(0xabcddcba00000000));
        qtest_writel(fixture->qts, pic_head + 0x134, 0x55667700 + head);
        g_assert_true(nasid_test_cpu_readl(fixture->qts, 0,
                                            pic_head + 0x214, &device_value));
        g_assert_cmphex(device_value, ==, 0x1010 + head);
        g_assert_true(nasid_test_cpu_readq(fixture->qts, 0,
                                            pic_head + 0x130,
                                            &destination_value));
        g_assert_cmphex(destination_value, ==,
                        UINT64_C(0xabcddcba00000000) |
                        (0x55667700 + head));
    }
    ip53_runtime_test_stop(fixture);
}

static void test_ip53_pxbow_pic_memory_windows(void)
{
    IP53RuntimeTestFixture *fixture = ip53_runtime_test_start(
        "origin350",
        "-device sgi-bridge-dma-test,bus=pic-pic-head-0.0,addr=2 "
        "-device sgi-bridge-dma-test,bus=pic-pic-head-1.0,addr=1");
    uint64_t pic_widget = IP53_IO_SPACE + UINT64_C(15) * UINT64_C(0x1000000);
    uint64_t io_registers = IP53_IO_SPACE + UINT64_C(0x1400000);
    const uint64_t pci_offset = UINT64_C(0x01000000);
    const uint32_t pattern[] = { 0xa1b2c3d4, 0x5e6f7081 };
    const uint32_t cfg[] = { 0x22000, 0x21000 };
    const uint64_t window[] = { UINT64_C(0x40000000),
                                UINT64_C(0xc0000000) };

    for (unsigned head = 0; head < G_N_ELEMENTS(pattern); head++) {
        uint64_t pic_head = pic_widget + head * UINT64_C(0x800000);
        uint64_t pci_config = pic_head + cfg[head];
        uint64_t pci_register = IP53_IO_SPACE + UINT64_C(0x20000000) +
                                pci_offset + 0x24;
        uint64_t short_register = pic_head + 0x600000 + 0x24;
        uint64_t itte = (UINT64_C(15) << 8) | (window[head] >> 29);
        uint32_t value = 0;
        uint32_t short_device = 0x1010;
        uint32_t direct_pattern = pattern[head] ^ UINT32_C(0x0f0f00ff);

        qtest_writel(fixture->qts, pci_config + 4, PCI_COMMAND_MEMORY);
        qtest_writel(fixture->qts, pci_config + 0x10, pci_offset);
        qtest_writel(fixture->qts, pic_head + 0x214, short_device);
        g_assert_true(nasid_test_cpu_readl(fixture->qts, 0,
                                            pic_head + 0x214, &value));
        g_assert_cmphex(value, ==, short_device);
        qtest_writeq(fixture->qts, io_registers + 0x160, itte);

        /* BAR0 +0x24 is lane scratch; cross-reads tie both routes to it. */
        qtest_writel(fixture->qts, short_register, pattern[head]);
        g_assert_true(nasid_test_cpu_readl(fixture->qts, 0, pci_register,
                                           &value));
        g_assert_cmphex(value, ==, pattern[head]);
        qtest_writel(fixture->qts, pci_register, direct_pattern);
        g_assert_true(nasid_test_cpu_readl(fixture->qts, 0, short_register,
                                           &value));
        g_assert_cmphex(value, ==, direct_pattern);
    }
    ip53_runtime_test_stop(fixture);
}

static void test_ip53_runtime_cpu_property_refusals(void)
{
    static const struct {
        const char *cpu;
        const char *message;
    } cases[] = {
        { "R16000,reset-mode=0x009bad84",
          "CPU reset-mode 0x9bad84 conflicts with the "
          "board's 0x9bad85" },
        /* The opt-in and cache size are gone: the board sets the part. */
        { "R16000,r16000-experimental=on", "r16000-experimental" },
        { "R16000,r16000-scache-bytes=0x800000", "r16000-scache-bytes" },
    };
    const char *bios = shared_blank_file(IP53_TEST_PROM_SIZE);
    g_autofree char *data_drive = g_strdup_printf(
        "if=none,id=sgi-ds1742-data-io9,file=%s,format=raw,file.locking=off",
        shared_blank_file(0x8000));
    g_autofree char *clock_drive = g_strdup_printf(
        "if=none,id=sgi-ds1742-clock-io9,file=%s,format=raw,file.locking=off",
        shared_blank_file(16));
    static const char *const globals[] = {
        "R16000-mips64-cpu.reset-mode=0x009bad84",
    };
    static const char *const messages[] = {
        "CPU reset-mode 0x9bad84 conflicts with the board's 0x9bad85",
    };
    static const struct {
        const char *machine;
        const char *memory;
        const char *smp;
        const char *message;
    } fitted_cases[] = {
        { "origin350", "2G", "4,maxcpus=8",
          "Invalid SMP CPUs 8. The max CPUs supported by machine "
          "'origin350' is 4" },
        /* maxcpus would fit sockets the runtime profile never checked. */
        { "tezro,topology=tezro-one-processor", "4G", "1,maxcpus=4",
          "fits only the -smp 1 processors; maxcpus=4" },
        { "tezro,topology=tezro-ip53", "4G", "2,maxcpus=4",
          "fits only the -smp 2 processors; maxcpus=4" },
        /* A count the topology does not accept lists the ones it does. */
        { "tezro,topology=tezro-ip53", "4G", "3",
          "topology 'tezro-ip53' accepts 2 or 4 CPUs, not 3" },
        /* The topology name fixes the board, so board= is gone. */
        { "tezro,topology=tezro-ip53,board=ip35", "4G", "4",
          "Property 'tezro-machine.board' not found" },
        /* No source gives the Onyx 4 host an IP53 processor tuple. */
        { "onyx4,board=ip53", "8G", "4",
          "Property 'onyx4-machine.board' not found" },
        /* No one-processor IP59 board identity is known. */
        { "tezro,topology=tezro-ip59", "4G", "1",
          "topology 'tezro-ip59' accepts 2 or 4 CPUs, not 1" },
        { "tezro,topology=tezro-rack-ip59", "4G", "1",
          "topology 'tezro-rack-ip59' accepts 2 or 4 CPUs, not 1" },
        /* An unknown name lists every topology of the product. */
        { "tezro,topology=tezro-none", "4G", "1",
          "known topologies: tezro-rack-ip53, tezro-rack-ip59, "
          "tezro-one-processor, tezro-ip53, tezro-ip59\n" },
    };
    enum {
        TOTAL = G_N_ELEMENTS(cases) + G_N_ELEMENTS(globals) +
                G_N_ELEMENTS(fitted_cases)
    };
    const char *argvs[TOTAL][20];
    RejectSpec specs[TOTAL];
    size_t idx = 0;

    for (unsigned int i = 0; i < G_N_ELEMENTS(cases); i++, idx++) {
        argvs[idx][0] = qtest_qemu_binary(NULL);
        argvs[idx][1] = "-M";
        argvs[idx][2] = "origin350,nvram0=sgi-ds1742-data-io9,"
                        "nvram0-clock=sgi-ds1742-clock-io9";
        argvs[idx][3] = "-m";
        argvs[idx][4] = "2G";
        argvs[idx][5] = "-smp";
        argvs[idx][6] = "4";
        argvs[idx][7] = "-cpu";
        argvs[idx][8] = cases[i].cpu;
        argvs[idx][9] = "-bios";
        argvs[idx][10] = bios;
        argvs[idx][11] = "-drive";
        argvs[idx][12] = data_drive;
        argvs[idx][13] = "-drive";
        argvs[idx][14] = clock_drive;
        argvs[idx][15] = "-display";
        argvs[idx][16] = "none";
        argvs[idx][17] = NULL;
        specs[idx].args = argvs[idx];
        specs[idx].message = cases[i].message;
        specs[idx].label = cases[i].cpu;
    }
    for (unsigned int i = 0; i < G_N_ELEMENTS(globals); i++, idx++) {
        argvs[idx][0] = qtest_qemu_binary(NULL);
        argvs[idx][1] = "-M";
        argvs[idx][2] = "origin350";
        argvs[idx][3] = "-m";
        argvs[idx][4] = "2G";
        argvs[idx][5] = "-smp";
        argvs[idx][6] = "4";
        argvs[idx][7] = "-cpu";
        argvs[idx][8] = "R16000";
        argvs[idx][9] = "-global";
        argvs[idx][10] = globals[i];
        argvs[idx][11] = "-bios";
        argvs[idx][12] = bios;
        argvs[idx][13] = "-drive";
        argvs[idx][14] = data_drive;
        argvs[idx][15] = "-drive";
        argvs[idx][16] = clock_drive;
        argvs[idx][17] = "-display";
        argvs[idx][18] = "none";
        argvs[idx][19] = NULL;
        specs[idx].args = argvs[idx];
        specs[idx].message = messages[i];
        specs[idx].label = globals[i];
    }
    for (unsigned int i = 0; i < G_N_ELEMENTS(fitted_cases); i++, idx++) {
        argvs[idx][0] = qtest_qemu_binary(NULL);
        argvs[idx][1] = "-M";
        argvs[idx][2] = fitted_cases[i].machine;
        argvs[idx][3] = "-m";
        argvs[idx][4] = fitted_cases[i].memory;
        argvs[idx][5] = "-smp";
        argvs[idx][6] = fitted_cases[i].smp;
        argvs[idx][7] = "-cpu";
        argvs[idx][8] = "R16000";
        argvs[idx][9] = "-bios";
        argvs[idx][10] = bios;
        argvs[idx][11] = "-drive";
        argvs[idx][12] = data_drive;
        argvs[idx][13] = "-drive";
        argvs[idx][14] = clock_drive;
        argvs[idx][15] = "-display";
        argvs[idx][16] = "none";
        argvs[idx][17] = NULL;
        specs[idx].args = argvs[idx];
        specs[idx].message = fitted_cases[i].message;
        specs[idx].label = fitted_cases[i].machine;
    }
    assert_qemu_rejects_batch(specs, idx);
}

static void test_ip53_fixture_refused_without_qtest(void)
{
    g_autofree char *data_path = create_sized_temp_file(
        "sn-builder-fixture-refusal-data-XXXXXX", 0x800);
    g_autofree char *clock_path = create_sized_temp_file(
        "sn-builder-fixture-refusal-clock-XXXXXX", 16);
    g_autofree char *data_drive = NULL;
    g_autofree char *clock_drive = NULL;
    const char *args[] = {
        qtest_qemu_binary(NULL), "-M",
        "sn-builder-bedrock-test,construction-fault=ip53-pic-io9",
        "-m", "64M", "-smp", "1", "-cpu", "R14000", "-nodefaults",
        "-drive", NULL, "-drive", NULL, "-display", "none", "-S", NULL,
    };

    data_drive = g_strdup_printf(
        "if=none,id=sgi-ds1742-data-fixture-io9,file=%s,format=raw",
        data_path);
    clock_drive = g_strdup_printf(
        "if=none,id=sgi-ds1742-clock-fixture-io9,file=%s,format=raw",
        clock_path);
    args[11] = data_drive;
    args[13] = clock_drive;
    assert_qemu_rejects(args, "IP53 construction requires an IP53 runtime "
                              "profile or a qtest fixture");
    g_unlink(data_path);
    g_unlink(clock_path);
}

static void test_ip53_missing_profile_refused_in_qtest(void)
{
    g_autofree char *data_path = create_sized_temp_file(
        "sn-builder-missing-profile-data-XXXXXX", 0x800);
    g_autofree char *clock_path = create_sized_temp_file(
        "sn-builder-missing-profile-clock-XXXXXX", 16);
    g_autofree char *data_drive = g_strdup_printf(
        "if=none,id=sgi-ds1742-data-fixture-io9,file=%s,format=raw",
        data_path);
    g_autofree char *clock_drive = g_strdup_printf(
        "if=none,id=sgi-ds1742-clock-fixture-io9,file=%s,format=raw",
        clock_path);
    const char *args[] = {
        qtest_qemu_binary(NULL), "-M",
        "sn-builder-bedrock-test,construction-fault=ip53-missing-profile",
        "-m", "64M", "-smp", "1", "-cpu", "R14000", "-nodefaults",
        "-drive", NULL, "-drive", NULL, "-qtest", "stdio", "-accel",
        "qtest", "-display", "none", "-S", NULL,
    };

    args[11] = data_drive;
    args[13] = clock_drive;
    assert_qemu_rejects(args, "PCI host 'fixture-pic' has no compatibility "
                              "profile");
    g_unlink(data_path);
    g_unlink(clock_path);
}

/* The check each IO9 fixture trips; any other is a position or route fault. */
static const char *ip53_refusal(const char *fault)
{
    static const struct {
        const char *fault, *message;
    } refusals[] = {
        { "ip53-usb-wrong-input", "has a PCI function whose interrupt input "
          "disagrees with the route rule" },
        { "ip53-behind-wrong-input", "has a PCI function whose interrupt "
          "input disagrees with the route rule" },
        { "ip53-usb-no-master", "has an nec-ohci with no nec-ehci at its "
          "device" },
        { "ip53-usb-wrong-pin", "has a PCI function on a pin its part does "
          "not raise" },
        { "ip53-intxb", "has a PCI function on a pin its part does not "
          "raise" },
        { "ip53-ioc4-intb", "has a PCI function on a pin its part does not "
          "raise" },
        { "ip53-usb-duplicate-route", "has a duplicate interrupt route" },
        { "ip53-behind-duplicate", "has a duplicate interrupt route" },
        { "ip53-usb-duplicate-position", "has a duplicate PCI position" },
    };

    for (size_t i = 0; i < ARRAY_SIZE(refusals); i++) {
        if (!strcmp(fault, refusals[i].fault)) {
            return refusals[i].message;
        }
    }
    return "has incomplete PCI position or route";
}

static void test_ip53_invalid_position_refused_in_qtest(const void *data)
{
    const char *fault = data;
    g_autofree char *machine = g_strdup_printf(
        "sn-builder-bedrock-test,construction-fault=%s", fault);
    g_autofree char *data_path = create_sized_temp_file(
        "sn-builder-invalid-position-data-XXXXXX", 0x800);
    g_autofree char *clock_path = create_sized_temp_file(
        "sn-builder-invalid-position-clock-XXXXXX", 16);
    g_autofree char *data_drive = g_strdup_printf(
        "if=none,id=sgi-ds1742-data-fixture-io9,file=%s,format=raw",
        data_path);
    g_autofree char *clock_drive = g_strdup_printf(
        "if=none,id=sgi-ds1742-clock-fixture-io9,file=%s,format=raw",
        clock_path);
    g_autofree char *message = NULL;
    const char *args[] = {
        qtest_qemu_binary(NULL), "-M", machine, "-m", "64M", "-smp", "1",
        "-cpu", "R14000", "-nodefaults", "-drive", NULL, "-drive", NULL,
        "-qtest", "stdio", "-accel", "qtest", "-display", "none", "-S",
        NULL,
    };

    args[11] = data_drive;
    args[13] = clock_drive;
    message = g_strdup_printf("IO9 board 'fixture-io9' %s",
                              ip53_refusal(fault));
    assert_qemu_rejects(args, message);
    g_unlink(data_path);
    g_unlink(clock_path);
}

/*
 * sn-builder-bedrock-nasid-test (sn-builder-fault-test.c) builds two
 * sgi-sn1-node devices directly, at placements 0 and 1, the way
 * sn-machine.c's own per-node loop would, with no cable. Each node's own
 * processor must read its own board-identification register through the Hub
 * special local window, one of the reader-relative forms, and node 0's
 * processor must reach nothing at node field 1: node 1 carries number 0 from
 * reset and is not cabled. Collided placements would abort realize, and a
 * local form shared between the nodes would answer only one of them.
 */
#define NASID_TEST_BOARD_ID_LOCAL \
    (NASID_TEST_HUB_LOCAL_REGISTERS + UINT64_C(0x4000000))
#define NASID_TEST_BOARD_ID_VALUE UINT64_C(0x8001)
/* M mode's node field starts at physical address bit 33. */
#define NASID_TEST_NODE_ADDRESS_SHIFT 33

static bool nasid_test_cpu_readl(QTestState *qts, unsigned int cpu,
                                 uint64_t address, uint32_t *value)
{
    g_autofree char *command = g_strdup_printf("xp/1wx 0x%" PRIx64, address);
    g_autoptr(QDict) response = qtest_qmp(qts,
        "{ 'execute': 'human-monitor-command',"
        "  'arguments': { 'command-line': %s, 'cpu-index': %u } }",
        command, cpu);
    const char *text = qdict_get_str(response, "return");
    const char *colon = strchr(text, ':');
    unsigned int parsed;

    if (strstr(text, "Cannot access memory") || !colon ||
        sscanf(colon + 1, "%x", &parsed) != 1) {
        return false;
    }
    *value = parsed;
    return true;
}

static bool nasid_test_cpu_readq(QTestState *qts, unsigned int cpu,
                                 uint64_t address, uint64_t *value)
{
    g_autofree char *command = g_strdup_printf("xp/1gx 0x%" PRIx64, address);
    g_autoptr(QDict) response = qtest_qmp(qts,
        "{ 'execute': 'human-monitor-command',"
        "  'arguments': { 'command-line': %s, 'cpu-index': %u } }",
        command, cpu);
    const char *text = qdict_get_str(response, "return");
    const char *colon = strchr(text, ':');

    if (strstr(text, "Cannot access memory") || !colon) {
        return false;
    }
    return sscanf(colon + 1, "%" SCNx64, value) == 1;
}

static void test_bedrock_nodes_answer_at_their_own_nasid_window(
    const void *data)
{
    /* -nodefaults: no L1 console backend is needed for addressing alone. */
    QTestState *qts = qtest_init(
        "-M sn-builder-bedrock-nasid-test,activate=on -cpu R14000 "
        "-smp 2 -nodefaults -display none");
    uint64_t node1_offset = UINT64_C(1) << NASID_TEST_NODE_ADDRESS_SHIFT;
    uint64_t value = 0;
    unsigned int cpu;

    for (cpu = 0; cpu < 2; cpu++) {
        g_assert_true(nasid_test_cpu_readq(qts, cpu,
                                           NASID_TEST_BOARD_ID_LOCAL,
                                           &value));
        g_assert_cmphex(value, ==, NASID_TEST_BOARD_ID_VALUE);
    }
    g_assert_false(nasid_test_cpu_readq(qts, 0,
                                        NASID_TEST_BOARD_ID_LOCAL +
                                        node1_offset, &value));

    qtest_quit(qts);
}

static void test_bedrock_node_realize_propagates_error(const void *data)
{
    QTestState *qts = qtest_init(
        "-M sn-builder-bedrock-nasid-test,"
        "construction-fault=bedrock-revision -cpu R14000 -smp 2 "
        "-nodefaults -display none");
    g_autoptr(QDict) response = qtest_qmp(qts,
        "{'execute':'qom-get','arguments':{'path':'/machine',"
        "'property':'realize-error'}}");

    g_assert_cmpstr(qdict_get_str(response, "return"), ==,
                    "revision must fit four bits");
    qtest_quit(qts);
}

/*
 * Each chassis's L1 takes an even share of every identity-record list, in
 * node order; a list that does not divide evenly names no one chassis's
 * parts, so the builder refuses it rather than giving it whole to both.
 */
static void test_origin300_two_chassis_refuses_an_uneven_record_list(
    const void *data)
{
    const char *args[] = {
        qtest_qemu_binary(NULL), "-M",
        "origin300,topology=origin300-two-chassis,"
        "chassis-eeprom.0=/nonexistent/a,chassis-eeprom.1=/nonexistent/b,"
        "chassis-eeprom.2=/nonexistent/c",
        "-cpu", "R14000", "-smp", "4", "-m", "1024",
        "-nodefaults", "-display", "none", NULL
    };

    assert_qemu_rejects(args, "chassis-eeprom lists 3 files, which do not "
                        "divide evenly across the 2 chassis L1s");
}

/*
 * Explicit controller links describe the peer relationship separately from
 * the NUMAlink cable. Electrical transport remains unspecified.
 */
#define EXPANSION_LB_LOCAL (SPACE_IO + UINT64_C(0x01000000))
#define EXPANSION_LB_REVISION UINT64_C(0x600000)

static uint64_t expansion_vector(QTestState *qts, uint64_t offset,
                                 bool write, uint64_t value)
{
    uint64_t status;

    qtest_readq(qts, EXPANSION_LB_LOCAL + 0x60c038);
    qtest_writeq(qts, EXPANSION_LB_LOCAL + 0x60c008, 0);
    qtest_writeq(qts, EXPANSION_LB_LOCAL + 0x60c010, value);
    qtest_writeq(qts, EXPANSION_LB_LOCAL + 0x60c000,
                 (offset & UINT64_C(0xfffff8)) | (UINT64_C(0x1c8) << 40) |
                 write);
    status = qtest_readq(qts, EXPANSION_LB_LOCAL + 0x60c020);
    g_assert_cmphex(status & (UINT64_C(1) << 63), ==, UINT64_C(1) << 63);
    g_assert_cmphex(status & 7, ==, write);
    return qtest_readq(qts, EXPANSION_LB_LOCAL + 0x60c030);
}

static char *expansion_prom(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    char *path = NULL;
    int fd = g_file_open_tmp("sn-builder-expansion-prom-XXXXXX.bin", &path,
                             &error);

    g_assert_no_error(error);
    g_assert_cmpint(write(fd, image, PROM_SIZE), ==, PROM_SIZE);
    g_assert_cmpint(close(fd), ==, 0);
    return path;
}

static void test_expansion_storage_binding_required(void)
{
    const char *args[] = {
        qtest_qemu_binary(NULL), "-M",
        "origin300,topology=origin300-pci-expansion",
        "-cpu", "R14000", "-smp", "2", "-m", "512M", "-S",
        "-nodefaults", "-display", "none", NULL
    };

    assert_qemu_rejects(args,
        "configuration storage selection requires one image binding");
}

#define STORAGE_TOPOLOGY \
    "origin300,topology=origin300-pci-expansion"
#define STORAGE_BINDING "expansion-storage.0=expansion-enclosure=cfg"

static char *expansion_storage_image(off_t size)
{
    GError *error = NULL;
    char *path = NULL;
    int fd = g_file_open_tmp("expansion-storage-XXXXXX", &path, &error);

    g_assert_no_error(error);
    g_assert_cmpint(ftruncate(fd, size), ==, 0);
    g_assert_cmpint(close(fd), ==, 0);
    return path;
}

static void expansion_storage_unlink(gpointer path)
{
    g_unlink(path);
    g_free(path);
}

/*
 * Every origin300-pci-expansion launch binds one configuration-storage
 * image: a fresh 16 MiB image and the -drive that names it "cfg" for
 * STORAGE_BINDING. The image is removed when the test case ends.
 */
static char *expansion_storage_drive(char **image)
{
    *image = expansion_storage_image(16 * 1024 * 1024);
    g_test_queue_destroy(expansion_storage_unlink, g_strdup(*image));
    return g_strdup_printf(
        "-drive if=none,id=cfg,file=%s,format=raw,readonly=off", *image);
}

#define EXPANSION_MACHINE "-M " STORAGE_TOPOLOGY "," STORAGE_BINDING

typedef struct RoutedPopulationCase {
    const char *population;
    unsigned cpus;
    unsigned origins;
    unsigned node0;
    unsigned node1;
} RoutedPopulationCase;

static const RoutedPopulationCase routed_populations[] = {
    { "2:2", 4, 2, 2, 2 },
    { "4:2", 6, 4, 4, 2 },
    { "2:4", 6, 4, 2, 4 },
    { "4:4", 8, 4, 4, 4 },
};

static void test_routed_expansion_population(const void *opaque)
{
    const RoutedPopulationCase *c = opaque;
    g_autofree char *image = expansion_storage_image(16 * 1024 * 1024);
    g_autofree char *prom = expansion_prom();
    unsigned counts[2];
    QTestState *qts = qtest_initf(
        "-M origin300,topology="
        "origin300-numalink-pci-expansion,"
        "population=%s," STORAGE_BINDING " "
        "-cpu R14000 -smp %u -m 1024M -bios %s "
        "-drive if=none,id=cfg,file=%s,format=raw "
        "-nodefaults -display none -S",
        c->population, c->cpus, prom, image);

    count_cpus_per_node(qts, counts, 2);
    g_assert_cmpuint(counts[0], ==, c->node0);
    g_assert_cmpuint(counts[1], ==, c->node1);
    g_assert_cmpuint(qom_get_uint(qts, "/machine/module2/assembly",
                                  "uart-origin-count"), ==, c->origins);
    {
        uint8_t bytes[8];

        stq_be_p(bytes, UINT64_C(2) << 32);
        g_assert_true(qtest_memwrite_cpu(qts, c->node0,
            EXPANSION_LB_LOCAL + EXPANSION_LB_REVISION,
            bytes, sizeof(bytes)));
        for (unsigned cpu = 0; cpu < c->cpus; cpu++) {
            g_assert_true(qtest_memread_cpu(qts, cpu,
                EXPANSION_LB_LOCAL + EXPANSION_LB_REVISION,
                bytes, sizeof(bytes)));
            g_assert_cmphex((ldq_be_p(bytes) >> 32) & 0xff, ==,
                            cpu < c->node0 ? 0 : 2);
        }
    }
    qtest_quit(qts);
    g_unlink(prom);
    g_unlink(image);
}

static void test_expansion_storage_input_refusals(void)
{
    static const struct {
        const char *machine;
        const char *message;
    } cases[] = {
        { "origin300,topology=origin300," STORAGE_BINDING,
          "binding requires selection" },
        { STORAGE_TOPOLOGY ",expansion-storage.0=unknown=cfg",
          "names an unselected module" },
        { STORAGE_TOPOLOGY ",expansion-storage.0=compute-module=cfg",
          "names an unselected module" },
        { STORAGE_TOPOLOGY "," STORAGE_BINDING ","
          "expansion-storage.1=expansion-enclosure=cfg",
          "accepts one image binding" },
        { STORAGE_TOPOLOGY ",expansion-storage.0==cfg",
          "expected module-id=backend-id" },
        { STORAGE_TOPOLOGY ",expansion-storage.0=expansion-enclosure=",
          "expected module-id=backend-id" },
        { STORAGE_TOPOLOGY ",expansion-storage.0=expansion-enclosure=cfg=extra",
          "expected module-id=backend-id" },
        { STORAGE_TOPOLOGY "," STORAGE_BINDING,
          "backend 'cfg' does not exist" },
    };

    const char *argvs[G_N_ELEMENTS(cases)][14];
    RejectSpec specs[G_N_ELEMENTS(cases)];

    for (unsigned i = 0; i < G_N_ELEMENTS(cases); i++) {
        argvs[i][0] = qtest_qemu_binary(NULL);
        argvs[i][1] = "-M";
        argvs[i][2] = cases[i].machine;
        argvs[i][3] = "-cpu";
        argvs[i][4] = "R14000";
        argvs[i][5] = "-smp";
        argvs[i][6] = "2";
        argvs[i][7] = "-m";
        argvs[i][8] = "512M";
        argvs[i][9] = "-S";
        argvs[i][10] = "-nodefaults";
        argvs[i][11] = "-display";
        argvs[i][12] = "none";
        argvs[i][13] = NULL;
        specs[i].args = argvs[i];
        specs[i].message = cases[i].message;
        specs[i].label = cases[i].machine;
    }
    assert_qemu_rejects_batch(specs, G_N_ELEMENTS(cases));
}

static void test_expansion_storage_backend_refusals(void)
{
    g_autofree char *small = expansion_storage_image(16 * 1024 * 1024 - 1);
    g_autofree char *large = expansion_storage_image(16 * 1024 * 1024 + 1);
    g_autofree char *raw = expansion_storage_image(16 * 1024 * 1024);
    g_autofree char *qcow = expansion_storage_image(0);
    g_autofree char *prom = expansion_prom();
    const struct {
        const char *path;
        const char *format;
        const char *interface;
        bool readonly;
        const char *message;
    } cases[] = {
        { small, "raw", "none", false, "image of exactly 16 MiB" },
        { large, "raw", "none", false, "image of exactly 16 MiB" },
        { raw, "raw", "none", true, "image of exactly 16 MiB" },
        { qcow, "qcow2", "none", false, "image of exactly 16 MiB" },
        { raw, "raw", "pflash", false, "already in use" },
    };
    char *drives[G_N_ELEMENTS(cases)];
    const char *argvs[G_N_ELEMENTS(cases)][18];
    RejectSpec specs[G_N_ELEMENTS(cases)];

    g_assert_true(mkimg(qcow, "qcow2", 16));
    for (unsigned i = 0; i < G_N_ELEMENTS(cases); i++) {
        const char *readonly = cases[i].readonly ? "on" : "off";
        /* A pflash drive is node 0's boot flash, which then takes no -bios. */
        bool pflash = g_str_equal(cases[i].interface, "pflash");

        drives[i] = g_strdup_printf(
            "if=%s,id=cfg,file=%s,format=%s,readonly=%s", cases[i].interface,
            cases[i].path, cases[i].format, readonly);
        argvs[i][0] = qtest_qemu_binary(NULL);
        argvs[i][1] = "-M";
        argvs[i][2] = STORAGE_TOPOLOGY "," STORAGE_BINDING;
        argvs[i][3] = "-cpu";
        argvs[i][4] = "R14000";
        argvs[i][5] = "-smp";
        argvs[i][6] = "2";
        argvs[i][7] = "-m";
        argvs[i][8] = "512M";
        argvs[i][9] = "-S";
        argvs[i][10] = "-drive";
        argvs[i][11] = drives[i];
        argvs[i][12] = "-nodefaults";
        argvs[i][13] = "-display";
        argvs[i][14] = "none";
        argvs[i][15] = pflash ? NULL : "-bios";
        argvs[i][16] = prom;
        argvs[i][17] = NULL;
        specs[i].args = argvs[i];
        specs[i].message = cases[i].message;
        specs[i].label = cases[i].format;
    }
    assert_qemu_rejects_batch(specs, G_N_ELEMENTS(cases));
    for (unsigned i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_free(drives[i]);
    }
    g_assert_cmpint(unlink(small), ==, 0);
    g_assert_cmpint(unlink(large), ==, 0);
    g_assert_cmpint(unlink(raw), ==, 0);
    g_assert_cmpint(unlink(qcow), ==, 0);
    g_assert_cmpint(unlink(prom), ==, 0);
}

static void test_expansion_storage_provider_refusals(void)
{
    g_autofree char *image = expansion_storage_image(16 * 1024 * 1024);
    g_autofree char *prom = expansion_prom();
    const char *options[] = {
        "driver=raw,file.driver=file,file.filename=%s,offset=0",
        "driver=raw,file.driver=file,file.filename=%s,offset=512",
        "driver=raw,file.driver=file,file.filename=%s,size=16777216",
        "driver=raw,file.driver=blkdebug,file.image.driver=file,"
        "file.image.filename=%s",
        "driver=raw,file.driver=null-co,file.size=16777216",
        "format=raw,file=%s,snapshot=on",
    };
    char *drives[G_N_ELEMENTS(options)];
    const char *argvs[G_N_ELEMENTS(options)][18];
    RejectSpec specs[G_N_ELEMENTS(options)];

    for (unsigned i = 0; i < G_N_ELEMENTS(options); i++) {
        g_autofree char *provider = g_strdup_printf(options[i], image);

        drives[i] = g_strdup_printf("if=none,id=cfg,%s", provider);
        argvs[i][0] = qtest_qemu_binary(NULL);
        argvs[i][1] = "-M";
        argvs[i][2] = STORAGE_TOPOLOGY "," STORAGE_BINDING;
        argvs[i][3] = "-cpu";
        argvs[i][4] = "R14000";
        argvs[i][5] = "-smp";
        argvs[i][6] = "2";
        argvs[i][7] = "-m";
        argvs[i][8] = "512M";
        argvs[i][9] = "-S";
        argvs[i][10] = "-drive";
        argvs[i][11] = drives[i];
        argvs[i][12] = "-bios";
        argvs[i][13] = prom;
        argvs[i][14] = "-nodefaults";
        argvs[i][15] = "-display";
        argvs[i][16] = "none";
        argvs[i][17] = NULL;
        specs[i].args = argvs[i];
        specs[i].message = "full regular raw-to-file image";
        specs[i].label = options[i];
    }
    assert_qemu_rejects_batch(specs, G_N_ELEMENTS(options));
    for (unsigned i = 0; i < G_N_ELEMENTS(options); i++) {
        g_free(drives[i]);
    }
    g_assert_cmpint(unlink(image), ==, 0);
    g_assert_cmpint(unlink(prom), ==, 0);
}

static void test_expansion_compute_board_identity(void)
{
    static const uint64_t addresses[] = {
        UINT64_C(0x10014000000), UINT64_C(0x10034000000),
    };
    g_autofree char *prom = expansion_prom();
    g_autofree char *log = NULL;
    g_autofree char *contents = NULL;
    g_autoptr(GError) error = NULL;
    uint8_t bytes[8];
    int fd = g_file_open_tmp("compute-board-identity-XXXXXX", &log, &error);
    g_autofree char *storage = NULL;
    g_autofree char *storage_drive = expansion_storage_drive(&storage);
    QTestState *qts;

    g_assert_no_error(error);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(close(fd), ==, 0);
    qts = qtest_initf(
        EXPANSION_MACHINE " %s "
        "-cpu R14000 -smp 2 -m 512M -S -bios %s -nodefaults -display none "
        "-d guest_errors -D %s", storage_drive, prom, log);
    expansion_vector(qts, EXPANSION_LB_REVISION, true, UINT64_C(1) << 32);
    for (unsigned cpu = 0; cpu < 2; cpu++) {
        for (unsigned form = 0; form < G_N_ELEMENTS(addresses); form++) {
            uint64_t address = addresses[form];

            g_assert_true(qtest_memread_cpu(qts, cpu, address,
                                           bytes, sizeof(bytes)));
            g_assert_cmphex(ldq_be_p(bytes), ==, 0x8001);
            stq_be_p(bytes, UINT64_MAX);
            g_assert_true(qtest_memwrite_cpu(qts, cpu, address,
                                            bytes, sizeof(bytes)));
            g_assert_true(qtest_memread_cpu(qts, cpu, address,
                                           bytes, sizeof(bytes)));
            g_assert_cmphex(ldq_be_p(bytes), ==, 0x8001);
            for (unsigned width = 1; width <= 4; width *= 2) {
                g_assert_true(qtest_memread_cpu(qts, cpu, address,
                                               bytes, width));
                for (unsigned i = 0; i < width; i++) {
                    g_assert_cmpuint(bytes[i], ==, 0);
                }
                memset(bytes, 0xff, width);
                g_assert_true(qtest_memwrite_cpu(qts, cpu, address,
                                                bytes, width));
            }
            g_assert_true(qtest_memread_cpu(qts, cpu, address + 4, bytes, 4));
            g_assert_cmphex(ldl_be_p(bytes), ==, 0);
            g_assert_true(qtest_memread_cpu(qts, cpu, address + 1,
                                           bytes, sizeof(bytes)));
            g_assert_cmphex(ldq_be_p(bytes), ==, 0);
            g_assert_true(qtest_memread_cpu(qts, cpu, address + 8,
                                           bytes, sizeof(bytes)));
            g_assert_cmphex(ldq_be_p(bytes), ==, 0);
        }
        g_assert_true(qtest_memread_cpu(qts, cpu, UINT64_C(0x10035000000),
                                       bytes, sizeof(bytes)));
        g_assert_cmphex(ldq_be_p(bytes), ==, 0);
        g_assert_true(qtest_memread_cpu(qts, cpu, UINT64_C(0x10634000000),
                                       bytes, sizeof(bytes)));
        g_assert_cmphex(ldq_be_p(bytes), ==, 0);
    }
    qtest_qmp_assert_success(qts, "{'execute':'system_reset'}");
    expansion_vector(qts, EXPANSION_LB_REVISION, true, UINT64_C(1) << 32);
    for (unsigned cpu = 0; cpu < 2; cpu++) {
        for (unsigned form = 0; form < G_N_ELEMENTS(addresses); form++) {
            g_assert_true(qtest_memread_cpu(qts, cpu, addresses[form],
                                           bytes, sizeof(bytes)));
            g_assert_cmphex(ldq_be_p(bytes), ==, 0x8001);
        }
    }
    qtest_writeq(qts, EXPANSION_LB_LOCAL + EXPANSION_LB_REVISION,
                 UINT64_C(2) << 32);
    for (unsigned cpu = 0; cpu < 2; cpu++) {
        g_assert_true(qtest_memread_cpu(qts, cpu, addresses[1],
                                       bytes, sizeof(bytes)));
        g_assert_cmphex(ldq_be_p(bytes), ==, 0);
        g_assert_true(qtest_memread_cpu(qts, cpu, UINT64_C(0x10434000000),
                                       bytes, sizeof(bytes)));
        g_assert_cmphex(ldq_be_p(bytes), ==, 0x8001);
        g_assert_true(qtest_memread_cpu(qts, cpu, addresses[0],
                                       bytes, sizeof(bytes)));
        g_assert_cmphex(ldq_be_p(bytes), ==, 0x8001);
    }
    qtest_qmp_assert_success(qts,
        "{'execute':'qom-set','arguments':{'path':'/machine/expansion-cable',"
        "'property':'down','value':true}}");
    for (unsigned cpu = 0; cpu < 2; cpu++) {
        g_assert_true(qtest_memread_cpu(qts, cpu, UINT64_C(0x10234000000),
                                       bytes, sizeof(bytes)));
        g_assert_cmphex(ldq_be_p(bytes), ==, 0);
        g_assert_true(qtest_memread_cpu(qts, cpu, UINT64_C(0x10434000000),
                                       bytes, sizeof(bytes)));
        g_assert_cmphex(ldq_be_p(bytes), ==, 0x8001);
    }
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(log, &contents, NULL, &error));
    g_assert_no_error(error);
    g_assert_nonnull(strstr(contents, "refusing a 8-byte write"));
    g_assert_nonnull(strstr(contents, "refusing 4 bytes at offset 0x4"));
    g_assert_nonnull(strstr(contents,
        "remote board identification refuses 4-byte read at 0x10034000004"));
    g_assert_nonnull(strstr(contents,
        "remote board identification refuses 1-byte read at 0x10034000001"));
    g_assert_nonnull(strstr(contents,
        "unmapped remote Hub register 8-byte read at 0x10034000008"));
    g_assert_nonnull(strstr(contents,
        "unmapped remote Hub register 8-byte read at 0x10035000000"));
    g_assert_cmpint(unlink(log), ==, 0);
    g_assert_cmpint(unlink(prom), ==, 0);
}

static void test_expansion_compute_board_identity_migration(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *prom = expansion_prom();
    g_autofree char *dir =
        g_dir_make_tmp("compute-board-migrate-XXXXXX", &error);
    g_autofree char *socket = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    g_autofree char *storage = NULL;
    g_autofree char *storage_drive = expansion_storage_drive(&storage);
    g_autofree char *to_storage = NULL;
    g_autofree char *to_storage_drive = expansion_storage_drive(&to_storage);
    QTestState *from, *to;
    uint8_t bytes[8];

    g_assert_no_error(error);
    from = qtest_initf(
        EXPANSION_MACHINE " %s "
        "-cpu R14000 -smp 2 -m 512M -S -bios %s -nodefaults -display none",
        storage_drive, prom);
    to = qtest_initf(
        EXPANSION_MACHINE " %s "
        "-cpu R14000 -smp 2 -m 512M -S -bios %s -nodefaults -display none "
        "-incoming defer", to_storage_drive, prom);
    expansion_vector(from, EXPANSION_LB_REVISION, true, UINT64_C(1) << 32);
    qtest_writeq(from, EXPANSION_LB_LOCAL + EXPANSION_LB_REVISION,
                 UINT64_C(2) << 32);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration_status(to, "completed", 30);
    for (unsigned cpu = 0; cpu < 2; cpu++) {
        const uint64_t addresses[] = {
            UINT64_C(0x10014000000), UINT64_C(0x10434000000),
        };

        for (unsigned i = 0; i < G_N_ELEMENTS(addresses); i++) {
            g_assert_true(qtest_memread_cpu(to, cpu, addresses[i],
                                           bytes, sizeof(bytes)));
            g_assert_cmphex(ldq_be_p(bytes), ==, 0x8001);
        }
        g_assert_true(qtest_memread_cpu(to, cpu, UINT64_C(0x10034000000),
                                       bytes, sizeof(bytes)));
        g_assert_cmphex(ldq_be_p(bytes), ==, 0);
    }
    qtest_quit(from);
    qtest_quit(to);
    /* QEMU may remove the listener when incoming migration completes. */
    if (unlink(socket) < 0) {
        g_assert_cmpint(errno, ==, ENOENT);
    }
    g_assert_cmpint(rmdir(dir), ==, 0);
    g_assert_cmpint(unlink(prom), ==, 0);
}

static void test_expansion_compute_remote_boot(const void *data)
{
    const bool pflash = data != NULL;
    const uint64_t value = UINT64_C(0x123456789abcdef0);
    const uint64_t remote = UINT64_C(0x10038000078);
    g_autofree char *prom = expansion_prom();
    g_autofree char *flash = pflash ?
        expansion_storage_image(16 * 1024 * 1024) : NULL;
    g_autofree char *drive = pflash ? g_strdup_printf(
        "-drive if=pflash,file=%s,format=raw,readonly=off", flash) :
        g_strdup("");
    g_autoptr(GError) error = NULL;
    g_autofree char *dir =
        g_dir_make_tmp("compute-boot-migrate-XXXXXX", &error);
    g_autofree char *destination_flash = pflash ?
        expansion_storage_image(16 * 1024 * 1024) : NULL;
    g_autofree char *destination_drive = pflash ? g_strdup_printf(
        "-drive if=pflash,file=%s,format=raw,readonly=off", destination_flash) :
        g_strdup("");
    g_autofree char *socket = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    uint8_t bytes[8];
    int fd = open(pflash ? flash : prom, O_WRONLY);
    g_autofree char *storage = NULL;
    g_autofree char *storage_drive = expansion_storage_drive(&storage);
    g_autofree char *to_storage = NULL;
    g_autofree char *to_storage_drive = expansion_storage_drive(&to_storage);
    QTestState *qts, *to;

    g_assert_no_error(error);
    g_assert_cmpint(fd, >=, 0);
    stq_be_p(bytes, value);
    g_assert_cmpint(pwrite(fd, bytes, sizeof(bytes), 0x78), ==, sizeof(bytes));
    if (pflash) {
        stq_be_p(bytes, ~value);
        g_assert_cmpint(pwrite(fd, bytes, sizeof(bytes), 0x800078),
                        ==, sizeof(bytes));
    }
    g_assert_cmpint(close(fd), ==, 0);
    /* A bound flash holds the PROM itself, so it takes no -bios. */
    qts = qtest_initf(
        EXPANSION_MACHINE " %s "
        "-cpu R14000 -smp 2 -m 512M -S %s%s %s "
        "-nodefaults -display none", storage_drive, pflash ? "" : "-bios ",
        pflash ? "" : prom, drive);
    /* Before peer activation, the CPU claim reaches the global boot alias. */
    g_assert_cmphex(qtest_readq(qts, remote), ==, value);
    expansion_vector(qts, EXPANSION_LB_REVISION, true, UINT64_C(1) << 32);
    for (unsigned cpu = 0; cpu < 2; cpu++) {
        g_assert_true(qtest_memread_cpu(qts, cpu, remote,
                                       bytes, sizeof(bytes)));
        g_assert_cmphex(ldq_be_p(bytes), ==, value);
        for (unsigned width = 1; width <= 8; width *= 2) {
            g_assert_true(qtest_memread_cpu(qts, cpu, remote, bytes, width));
            for (unsigned i = 0; i < width; i++) {
                g_assert_cmpuint(bytes[i], ==, value >> (56 - i * 8) & 0xff);
            }
        }
        g_assert_true(qtest_memread_cpu(qts, cpu, remote + 0x2000000,
                                       bytes, sizeof(bytes)));
        g_assert_cmphex(ldq_be_p(bytes), ==, pflash ? ~value : UINT64_MAX);
        g_assert_true(qtest_memread_cpu(qts, cpu, remote + 0x1000000,
                                       bytes, sizeof(bytes)));
        g_assert_cmphex(ldq_be_p(bytes), ==, 0);
        memset(bytes, 0xff, sizeof(bytes));
        g_assert_true(qtest_memwrite_cpu(qts, cpu, remote,
                                        bytes, sizeof(bytes)));
        g_assert_true(qtest_memread_cpu(qts, cpu, remote,
                                       bytes, sizeof(bytes)));
        g_assert_cmphex(ldq_be_p(bytes), ==, value);
    }
    qtest_qmp_assert_success(qts, "{'execute':'system_reset'}");
    expansion_vector(qts, EXPANSION_LB_REVISION, true, UINT64_C(1) << 32);
    qtest_writeq(qts, EXPANSION_LB_LOCAL + EXPANSION_LB_REVISION,
                 UINT64_C(2) << 32);
    for (unsigned cpu = 0; cpu < 2; cpu++) {
        g_assert_true(qtest_memread_cpu(qts, cpu, remote,
                                       bytes, sizeof(bytes)));
        g_assert_cmphex(ldq_be_p(bytes), ==, 0);
        g_assert_true(qtest_memread_cpu(qts, cpu, remote + (UINT64_C(2) << 33),
                                       bytes, sizeof(bytes)));
        g_assert_cmphex(ldq_be_p(bytes), ==, value);
        g_assert_true(qtest_memread_cpu(qts, cpu, remote + (UINT64_C(1) << 33),
                                       bytes, sizeof(bytes)));
        g_assert_cmphex(ldq_be_p(bytes), ==, 0);
        g_assert_true(qtest_memread_cpu(qts, cpu, remote + (UINT64_C(3) << 33),
                                       bytes, sizeof(bytes)));
        g_assert_cmphex(ldq_be_p(bytes), ==, 0);
    }
    /* The private boot views are constructed again, not migrated as state. */
    if (pflash) {
        /* Existing flash command decode: a 64-bit store enters query mode. */
        qtest_writeq(qts, UINT64_C(0x104380002a8), 0x98);
        g_assert_cmphex(qtest_readw(qts, UINT64_C(0x10438000020)), ==, 'Q');
    }
    to = qtest_initf(
        EXPANSION_MACHINE " %s "
        "-cpu R14000 -smp 2 -m 512M -S %s%s %s "
        "-nodefaults -display none -incoming defer", to_storage_drive,
        pflash ? "" : "-bios ", pflash ? "" : prom, destination_drive);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(qts, uri);
    sgi_wait_migration_status(to, "completed", 30);
    if (pflash) {
        g_assert_cmphex(qtest_readw(to, UINT64_C(0x10438000020)), ==, 'Q');
        qtest_writeq(to, UINT64_C(0x10438002aa8), 0xf0);
    }
    for (unsigned cpu = 0; cpu < 2; cpu++) {
        g_assert_true(qtest_memread_cpu(to, cpu,
            remote + (UINT64_C(2) << 33), bytes, sizeof(bytes)));
        g_assert_cmphex(ldq_be_p(bytes), ==, value);
        g_assert_true(qtest_memread_cpu(to, cpu, remote, bytes, sizeof(bytes)));
        g_assert_cmphex(ldq_be_p(bytes), ==, 0);
    }
    qtest_quit(qts);
    qtest_quit(to);
    if (unlink(socket) < 0) {
        g_assert_cmpint(errno, ==, ENOENT);
    }
    g_assert_cmpint(rmdir(dir), ==, 0);
    g_assert_cmpint(unlink(prom), ==, 0);
    if (pflash) {
        g_assert_cmpint(unlink(flash), ==, 0);
        g_assert_cmpint(unlink(destination_flash), ==, 0);
    }
}

static void test_expansion_processor_absence(void)
{
    static const uint64_t offsets[] = { 0x40, 0x48, 0x200040, 0x200048 };
    g_autofree char *prom = expansion_prom();
    g_autofree char *log = NULL;
    g_autofree char *contents = NULL;
    g_autoptr(GError) error = NULL;
    uint8_t bytes[8];
    int fd = g_file_open_tmp("expansion-presence-XXXXXX", &log, &error);
    g_autofree char *storage = NULL;
    g_autofree char *storage_drive = expansion_storage_drive(&storage);
    QTestState *qts;

    g_assert_no_error(error);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(close(fd), ==, 0);
    qts = qtest_initf(
        EXPANSION_MACHINE " %s "
        "-cpu R14000 -smp 2 -m 512M -S -bios %s -nodefaults -display none "
        "-d unimp -D %s", storage_drive, prom, log);
    expansion_vector(qts, EXPANSION_LB_REVISION, true, UINT64_C(1) << 32);
    for (unsigned cpu = 0; cpu < 2; cpu++) {
        for (unsigned word = 0; word < G_N_ELEMENTS(offsets); word++) {
            uint64_t address = UINT64_C(0x20201800000) + offsets[word];

            g_assert_true(qtest_memread_cpu(qts, cpu, address,
                                           bytes, sizeof(bytes)));
            g_assert_cmphex(ldq_be_p(bytes), ==, 0);
            stq_be_p(bytes, 0xfeed0000 + cpu * 4 + word);
            g_assert_true(qtest_memwrite_cpu(qts, cpu, address,
                                            bytes, sizeof(bytes)));
            g_assert_true(qtest_memread_cpu(qts, cpu, address,
                                           bytes, sizeof(bytes)));
            g_assert_cmphex(ldq_be_p(bytes), ==, 0);
            g_assert_true(qtest_memread_cpu(qts, cpu,
                UINT64_C(0x20001800000) + offsets[word], bytes, sizeof(bytes)));
            /* The product populates slots 0 and 2 before slots 1 and 3. */
            g_assert_cmphex(ldq_be_p(bytes), ==, !(word & 1));
        }
    }
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(log, &contents, NULL, &error));
    g_assert_no_error(error);
    /* Zero reads alone cannot distinguish qtest's discarded decode result. */
    for (unsigned cpu = 0; cpu < 2; cpu++) {
        for (unsigned word = 0; word < G_N_ELEMENTS(offsets); word++) {
            g_autofree char *expected = g_strdup_printf(
                "sgi-bedrock-pi: write of 0x%x to hardware-set register "
                "0x%" PRIx64 " ignored", 0xfeed0000 + cpu * 4 + word,
                offsets[word] & 0x1fffff);

            g_assert_nonnull(strstr(contents, expected));
        }
    }
    g_assert_cmpint(unlink(log), ==, 0);
    g_assert_cmpint(unlink(prom), ==, 0);
}

static void test_expansion_six_head_pio(void)
{
    static const unsigned widgets[] = { 8, 9, 0xc, 0xd, 0xe, 0xf };
    const uint64_t remote = SPACE_IO + (UINT64_C(1) << 33);
    g_autofree char *image = expansion_storage_image(16 * 1024 * 1024);
    g_autofree char *prom = expansion_prom();
    g_autofree char *log = NULL;
    g_autofree char *contents = NULL;
    g_autoptr(GError) error = NULL;
    uint8_t bytes[4];
    int fd = g_file_open_tmp("expansion-six-heads-XXXXXX", &log, &error);
    QTestState *qts;

    g_assert_no_error(error);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(close(fd), ==, 0);
    qts = qtest_initf(
        "-M origin300,topology="
        "origin300-pci-expansion,%s "
        "-cpu R14000 -smp 2 -m 512M -S "
        "-drive if=none,id=cfg,file=%s,format=raw,readonly=off "
        "-bios %s -nodefaults -display none -d guest_errors -D %s",
        STORAGE_BINDING, image, prom, log);
    expansion_vector(qts, EXPANSION_LB_REVISION, true, UINT64_C(1) << 32);
    for (unsigned head = 0; head < G_N_ELEMENTS(widgets); head++) {
        uint64_t base = remote + ((uint64_t)widgets[head] << 24);

        stl_be_p(bytes, 0x123450 + head);
        g_assert_true(qtest_memwrite_cpu(qts, 0, base + 0x124,
                                        bytes, sizeof(bytes)));
    }
    /* Distinct maps distinguish six owners from aliases of one head. */
    for (unsigned cpu = 0; cpu < 2; cpu++) {
        for (unsigned head = 0; head < G_N_ELEMENTS(widgets); head++) {
            uint64_t base = remote + ((uint64_t)widgets[head] << 24);

            g_assert_true(qtest_memread_cpu(qts, cpu, base + 4,
                                           bytes, sizeof(bytes)));
            g_assert_cmphex(ldl_be_p(bytes), ==, 0x2d002049);
            g_assert_true(qtest_memread_cpu(qts, cpu, base + 0x124,
                                           bytes, sizeof(bytes)));
            g_assert_cmphex(ldl_be_p(bytes), ==, 0x123450 + head);
            g_assert_true(qtest_memread_cpu(qts, cpu, base + 0x104,
                                           bytes, sizeof(bytes)));
            g_assert_cmphex(ldl_be_p(bytes) & (1U << 24), ==, 0);
        }
    }
    /* An absent U0 widget must not reach another PCI head. */
    g_assert_true(qtest_memread_cpu(qts, 0, remote + (UINT64_C(0xb) << 24) + 4,
                                   bytes, sizeof(bytes)));
    g_assert_cmphex(ldl_be_p(bytes), ==, 0);
    for (unsigned head = 0; head < G_N_ELEMENTS(widgets); head++) {
        uint64_t base = remote + ((uint64_t)widgets[head] << 24);

        g_assert_true(qtest_memread_cpu(qts, 1, base + 0x104,
                                       bytes, sizeof(bytes)));
        g_assert_cmphex(ldl_be_p(bytes) & (1U << 24), ==, 0);
    }
    /* This undefined register is a head error, not a widget-route refusal. */
    g_assert_true(qtest_memread_cpu(qts, 0,
        remote + (UINT64_C(0xc) << 24) + 0x98, bytes, sizeof(bytes)));
    g_assert_cmphex(ldl_be_p(bytes), ==, 0);
    for (unsigned head = 0; head < G_N_ELEMENTS(widgets); head++) {
        uint64_t base = remote + ((uint64_t)widgets[head] << 24);

        g_assert_true(qtest_memread_cpu(qts, 1, base + 0x104,
                                       bytes, sizeof(bytes)));
        g_assert_cmphex(ldl_be_p(bytes) & (1U << 24), ==,
                        widgets[head] == 0xc ? 1U << 24 : 0);
        g_assert_true(qtest_memread_cpu(qts, 1, base + 0x124,
                                       bytes, sizeof(bytes)));
        g_assert_cmphex(ldl_be_p(bytes), ==, 0x123450 + head);
    }
    g_assert_true(qtest_memread_cpu(qts, 1,
        remote + (UINT64_C(0xc) << 24) + 0x1c, bytes, sizeof(bytes)));
    g_assert_cmphex(ldl_be_p(bytes), ==, 0x98);
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(log, &contents, NULL, &error));
    g_assert_no_error(error);
    g_assert_nonnull(strstr(contents, "sgi-xbridge: invalid access at 0x98"));
    g_assert_cmpint(unlink(log), ==, 0);
    g_assert_cmpint(unlink(prom), ==, 0);
    g_assert_cmpint(unlink(image), ==, 0);
}

static void expansion_card_write(QTestState *qts, uint64_t address,
                                  uint64_t value, unsigned size)
{
    uint8_t bytes[8];

    stq_be_p(bytes, value);
    g_assert_true(qtest_memwrite_cpu(qts, 0, address, bytes + 8 - size, size));
}

static uint64_t expansion_card_read(QTestState *qts, uint64_t address,
                                   unsigned size)
{
    uint8_t bytes[8] = { 0 };

    g_assert_true(qtest_memread_cpu(qts, 1, address, bytes + 8 - size, size));
    return ldq_be_p(bytes);
}

static void test_expansion_composed_adapters(void)
{
    static const unsigned widgets[] = { 0xe, 0xf, 8, 9, 0xc, 0xd };
    const uint64_t remote = SPACE_IO + (UINT64_C(1) << 33);
    const uint64_t pending = SPACE_IO + 0x1800098;
    g_autofree char *image = expansion_storage_image(16 * 1024 * 1024);
    g_autofree char *prom = expansion_prom();
    g_autoptr(GString) cards = g_string_new(NULL);
    g_autofree char *log = NULL;
    g_autofree char *contents = NULL;
    g_autoptr(GError) error = NULL;
    int fd = g_file_open_tmp("expansion-adapter-errors-XXXXXX", &log, &error);
    QTestState *qts;
    uint8_t bytes[8], copied[8];
    uint8_t source_expected[6][2][8];

    g_assert_no_error(error);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(close(fd), ==, 0);
    memset(source_expected, 0xcc, sizeof(source_expected));
    /* Device numbers are synthetic positions, not physical slot labels. */
    for (unsigned head = 0; head < G_N_ELEMENTS(widgets); head++) {
        for (unsigned device = 1; device <= 2; device++) {
            g_string_append_printf(cards,
                " -device sgi-bridge-dma-test,bus=expansion0-u%u-head-%c.0,"
                "addr=%u,device-id=%u", head / 2, head % 2 ? 'f' : 'e',
                device, 0xc000 + head * 2 + device);
        }
    }
    qts = qtest_initf(
        "-M origin300,topology="
        "origin300-pci-expansion,%s "
        "-cpu R14000 -smp 2 -m 512M -S "
        "-drive if=none,id=cfg,file=%s,format=raw,readonly=off "
        "-bios %s -nodefaults -display none -d guest_errors,unimp -D %s %s",
        STORAGE_BINDING, image, prom, log, cards->str);
    expansion_vector(qts, EXPANSION_LB_REVISION, true, UINT64_C(1) << 32);
    /* CPU memory follows the configured MD bank map, as on one chassis. */
    qtest_writeq(qts, UINT64_C(0x20001000000) + 0x780008,
                 0x33);
    for (unsigned head = 0; head < G_N_ELEMENTS(widgets); head++) {
        uint64_t base = remote + ((uint64_t)widgets[head] << 24);
        uint64_t target = 0x8000 + head * 0x1000;

        expansion_card_write(qts, base + 0x24,
            (expansion_card_read(qts, base + 0x24, 4) & ~15U) |
            widgets[head], 4);
        expansion_card_write(qts, base + 0x10000,
                             target | 0x21 | (0xa << 8), 8);
        for (unsigned device = 1; device <= 2; device++) {
            uint64_t config = base + 0x20000 + device * 0x1000;
            uint64_t bar = base + (device == 1 ? 0x400000 : 0x600000);
            unsigned identity = 0xc000 + head * 2 + device;

            g_assert_cmphex(expansion_card_read(qts, config, 4) >> 16,
                            ==, identity);
            expansion_card_write(qts, config + PCI_BAR0,
                                 CARD_MMIO + device * 0x200000, 4);
            expansion_card_write(qts, config + PCI_COMMAND,
                                 PCI_COMMAND_MEMORY_MASTER, 4);
            expansion_card_write(qts, base + 0x204 + device * 8,
                                 0x81000 | (0x10 + device * 2), 4);
            expansion_card_write(qts, bar + 0x24, identity, 4);
            qtest_memwrite(qts, target + (device - 1) * 0x100,
                           source_expected[head][device - 1], sizeof(bytes));
        }
    }
    for (unsigned head = 0; head < G_N_ELEMENTS(widgets); head++) {
        uint64_t base = remote + ((uint64_t)widgets[head] << 24);
        uint64_t target = 0x8000 + head * 0x1000;

        for (unsigned device = 1; device <= 2; device++) {
            uint64_t bar = base + (device == 1 ? 0x400000 : 0x600000);
            uint64_t offset = (device - 1) * 0x100;
            unsigned seed = 0x20 + head * 16 + device;
            unsigned pin = device;
            unsigned number = 16 + head * 2 + device;

            g_test_message("composed head %u widget %x device %u", head,
                           widgets[head], device);
            expansion_card_write(qts, bar + DMA_REG_ADDRESS,
                                 0x40000000 + offset, 4);
            expansion_card_write(qts, bar + DMA_REG_LENGTH, sizeof(bytes), 4);
            expansion_card_write(qts, bar + DMA_REG_SEED, seed, 4);
            expansion_card_write(qts, bar + DMA_REG_GO, 1, 4);
            /* U0 head E exchanges marked page writes into ordinary RAM. */
            for (unsigned i = 0; i < sizeof(bytes); i++) {
                copied[i] = seed + i;
                source_expected[head][device - 1][i] =
                    head == 0 ? seed + (i ^ 4) : copied[i];
            }
            for (unsigned other = 0; other < G_N_ELEMENTS(widgets); other++) {
                for (unsigned slot = 0; slot < 2; slot++) {
                    qtest_memread(qts, 0x8000 + other * 0x1000 + slot * 0x100,
                                  bytes, sizeof(bytes));
                    g_assert_cmpmem(bytes, sizeof(bytes),
                                    source_expected[other][slot], sizeof(bytes));
                }
            }
            /* A read then write must use this head's same translation. */
            expansion_card_write(qts, bar + DMA_REG_SOURCE,
                                 0x40000000 + offset, 4);
            expansion_card_write(qts, bar + DMA_REG_ADDRESS,
                                 0x40000200 + offset, 4);
            expansion_card_write(qts, bar + DMA_REG_GO, 2, 4);
            qtest_memread(qts, target + 0x200 + offset, bytes, sizeof(bytes));
            g_assert_cmpmem(bytes, sizeof(bytes), copied,
                            sizeof(bytes));
            /* A RAM-less BIC destination cannot fall back to compute RAM. */
            expansion_card_write(qts, base + 0x10000,
                (UINT64_C(1) << 33) | target | 0x21 | (0xa << 8), 8);
            expansion_card_write(qts, bar + DMA_REG_SEED, seed + 1, 4);
            expansion_card_write(qts, bar + DMA_REG_GO, 1, 4);
            qtest_memread(qts, target + 0x200 + offset, bytes, sizeof(bytes));
            g_assert_cmpmem(bytes, sizeof(bytes), copied,
                            sizeof(bytes));
            expansion_card_write(qts, base + 0x10000,
                                 target | 0x21 | (0xa << 8), 8);

            expansion_card_write(qts, base + 0x34, (0xa << 16) | 0x8000, 4);
            expansion_card_write(qts, base + 0x3c, HUB_INT_MODIFY_OFFSET, 4);
            expansion_card_write(qts, base + 0x134 + pin * 8,
                                 (INT_HOST_PACKET_IO_NASID0 << 8) | number, 4);
            expansion_card_write(qts, base + 0x10c, 1U << pin, 4);
            expansion_card_write(qts, base + 0x11c, 1U << pin, 4);
            g_assert_cmphex(expansion_card_read(qts, pending, 8), ==, 0);
            expansion_card_write(qts, bar + DMA_REG_INTERRUPT, 1, 4);
            g_test_message("IRQ raw=%" PRIx64 " held=%" PRIx64
                           " pending=%" PRIx64,
                expansion_card_read(qts, base + 0x104, 4),
                expansion_card_read(qts, bar + DMA_REG_INTERRUPT, 4),
                expansion_card_read(qts, pending, 8));
            g_assert_cmphex(expansion_card_read(qts, pending, 8), ==,
                            UINT64_C(1) << number);
            for (unsigned other = 0; other < G_N_ELEMENTS(widgets); other++) {
                uint64_t owner = remote + ((uint64_t)widgets[other] << 24);

                g_assert_cmphex(expansion_card_read(qts, owner + 0x104, 4) &
                                0xff, ==, other == head ? 1U << pin : 0);
                g_assert_cmphex(expansion_card_read(qts, owner + 0x12004, 4),
                                ==, (0x8000 + other * 0x1000) | 0xa21);
                for (unsigned slot = 1; slot <= 2; slot++) {
                    uint64_t card = owner +
                        (slot == 1 ? 0x400000 : 0x600000);

                    g_assert_cmphex(expansion_card_read(qts, card + 0x24, 4),
                                    ==, 0xc000 + other * 2 + slot);
                }
            }
            expansion_card_write(qts, bar + DMA_REG_INTERRUPT, 0, 4);
            g_assert_cmphex(expansion_card_read(qts, pending, 8), ==, 0);
            g_assert_cmphex(expansion_card_read(qts, base + 0x104, 4) & 0xff,
                            ==, 0);
        }
    }
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(log, &contents, NULL, &error));
    g_assert_no_error(error);
    for (unsigned head = 0; head < G_N_ELEMENTS(widgets); head++) {
        for (unsigned device = 1; device <= 2; device++) {
            uint64_t address = (UINT64_C(1) << 33) | (0x8200 + head * 0x1000 +
                                                       (device - 1) * 0x100);
            g_autofree char *refusal = g_strdup_printf(
                "sn1: NI packet at 0x%" PRIx64 " has no destination for node 1 "
                "(source widget %u)", address, widgets[head]);

            g_assert_nonnull(strstr(contents, refusal));
        }
    }
    g_assert_cmpint(unlink(log), ==, 0);
    g_assert_cmpint(unlink(image), ==, 0);
    g_assert_cmpint(unlink(prom), ==, 0);
}

static void test_expansion_dma_memory_decode(void)
{
    const uint64_t base = SPACE_IO + (UINT64_C(1) << 33) + (0xeULL << 24);
    const uint64_t bar = base + 0x400000;
    const uint64_t target = 0x40008000;
    const uint64_t copy = 0x40008200;
    g_autofree char *image = expansion_storage_image(16 * 1024 * 1024);
    g_autofree char *prom = expansion_prom();
    g_autofree char *log = NULL;
    g_autofree char *contents = NULL;
    g_autoptr(GError) error = NULL;
    uint8_t bytes[8], expected[8], written[8];
    int fd = g_file_open_tmp("expansion-md-dma-XXXXXX", &log, &error);
    QTestState *qts;

    g_assert_no_error(error);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(close(fd), ==, 0);
    qts = qtest_initf(
        "-M origin300,topology="
        "origin300-pci-expansion,%s "
        "-cpu R14000 -smp 2 -m 512M -S "
        "-drive if=none,id=cfg,file=%s,format=raw,readonly=off "
        "-bios %s -nodefaults -display none -d guest_errors -D %s "
        "-device sgi-bridge-dma-test,bus=expansion0-u0-head-e.0,addr=1",
        STORAGE_BINDING, image, prom, log);
    expansion_vector(qts, EXPANSION_LB_REVISION, true, UINT64_C(1) << 32);
    /* Software bank 1 uses dense backing at 256 MiB, not physical 1 GiB. */
    qtest_writeq(qts, UINT64_C(0x20001000000) + 0x780008, 0x33);
    expansion_card_write(qts, base + 0x24,
                         (expansion_card_read(qts, base + 0x24, 4) & ~15U) |
                         0xe, 4);
    expansion_card_write(qts, base + 0x21010, CARD_MMIO + 0x200000, 4);
    expansion_card_write(qts, base + 0x21004, PCI_COMMAND_MEMORY_MASTER, 4);
    expansion_card_write(qts, base + 0x20c, 0x81012, 4);
    expansion_card_write(qts, base + 0x10000, target | 0x21 | (0xa << 8), 8);
    memset(bytes, 0xcc, sizeof(bytes));
    g_assert_true(qtest_memwrite_cpu(qts, 0, target, bytes, sizeof(bytes)));
    expansion_card_write(qts, bar + DMA_REG_ADDRESS, 0x40000000, 4);
    expansion_card_write(qts, bar + DMA_REG_LENGTH, sizeof(bytes), 4);
    expansion_card_write(qts, bar + DMA_REG_SEED, 0x51, 4);
    expansion_card_write(qts, bar + DMA_REG_GO, 1, 4);
    for (unsigned i = 0; i < sizeof(expected); i++) {
        expected[i] = 0x51 + i;
    }
    /* The marked page write exchanges its two four-byte halves in RAM. */
    for (unsigned i = 0; i < sizeof(written); i++) {
        written[i] = expected[i ^ 4];
    }
    g_assert_true(qtest_memread_cpu(qts, 1, target, bytes, sizeof(bytes)));
    g_assert_cmpmem(bytes, sizeof(bytes), written, sizeof(written));
    /* Exercise incoming reads as well as writes through the relocated bank. */
    expansion_card_write(qts, bar + DMA_REG_SOURCE, 0x40000000, 4);
    expansion_card_write(qts, bar + DMA_REG_ADDRESS, 0x40000200, 4);
    expansion_card_write(qts, bar + DMA_REG_GO, 2, 4);
    g_assert_true(qtest_memread_cpu(qts, 0, copy, bytes, sizeof(bytes)));
    g_assert_cmpmem(bytes, sizeof(bytes), expected, sizeof(expected));
    /* The first byte beyond this bank is a hole, not dense backing. */
    expansion_card_write(qts, base + 0x10000,
                         UINT64_C(0x50000000) | 0x21 | (0xa << 8), 8);
    expansion_card_write(qts, bar + DMA_REG_ADDRESS, 0x40000000, 4);
    expansion_card_write(qts, bar + DMA_REG_SEED, 0x81, 4);
    expansion_card_write(qts, bar + DMA_REG_GO, 1, 4);
    /* A disabled installed bank also refuses a formerly valid address. */
    expansion_card_write(qts, base + 0x10000, target | 0x21 | (0xa << 8), 8);
    qtest_writeq(qts, UINT64_C(0x20001000000) + 0x780008, 0x03);
    expansion_card_write(qts, bar + DMA_REG_GO, 1, 4);
    qtest_writeq(qts, UINT64_C(0x20001000000) + 0x780008, 0x33);
    g_assert_true(qtest_memread_cpu(qts, 1, target, bytes, sizeof(bytes)));
    g_assert_cmpmem(bytes, sizeof(bytes), written, sizeof(written));
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(log, &contents, NULL, &error));
    g_assert_no_error(error);
    g_assert_nonnull(strstr(contents, "refused NI packet at 0x50000000"));
    g_assert_nonnull(strstr(contents, "refused NI packet at 0x40008000"));
    g_assert_cmpint(unlink(log), ==, 0);
    g_assert_cmpint(unlink(prom), ==, 0);
    g_assert_cmpint(unlink(image), ==, 0);
}

static void assert_compute_memory_projection(QTestState *qts, unsigned cpu,
                                             uint64_t address,
                                             const char *kind)
{
    g_autoptr(QDict) response = qtest_qmp(qts,
        "{'execute':'human-monitor-command','arguments':"
        "{'command-line':'info mtree -f'}}");
    const char *text = qdict_get_str(response, "return");
    g_autofree char *root = g_strdup_printf(
        "root: sn1.node0.cpu%u.memory", cpu);
    const char *view = strstr(text, root);
    const char *end;

    g_assert_nonnull(view);
    end = strstr(view, "\nFlatView #");
    for (const char *line = strchr(view, '\n'); line && (!end || line < end);
         line = strchr(line + 1, '\n')) {
        uint64_t first, last;

        if (sscanf(line, " %" SCNx64 "-%" SCNx64, &first, &last) == 2 &&
            address >= first && address <= last) {
            const char *next = strchr(line + 1, '\n');
            g_autofree char *range = g_strndup(line, next ? next - line :
                                                         strlen(line));

            g_test_message("CPU %u address 0x%" PRIx64 "%s", cpu, address,
                           range);
            g_autofree char *type = g_strdup_printf(", %s):", kind);

            g_assert_nonnull(strstr(range, type));
            return;
        }
    }
    g_error("CPU %u address 0x%" PRIx64 " is absent from its flat view",
            cpu, address);
}

static void assert_compute_direct_aliases(QTestState *qts, unsigned cpus,
                                          bool enabled)
{
    g_autoptr(QDict) response = qtest_qmp(qts,
        "{'execute':'human-monitor-command','arguments':"
        "{'command-line':'info mtree -D'}}");
    const char *text = qdict_get_str(response, "return");

    for (unsigned cpu = 0; cpu < cpus; cpu++) {
        for (unsigned memory = 0; memory < 2; memory++) {
            g_autofree char *name = g_strdup_printf(
                "sn1.node0.cpu%u.direct-%s @", cpu,
                memory ? "boot" : "memory");
            const char *alias = strstr(text, name);
            const char *end;
            g_autofree char *line = NULL;

            g_assert_nonnull(alias);
            end = strchr(alias, '\n');
            line = g_strndup(alias, end ? end - alias : strlen(alias));
            g_assert_cmpint(strstr(line, "[disabled]") == NULL, ==, enabled);
        }
    }
}

static void test_compute_memory_projection(gconstpointer opaque)
{
    unsigned selection = GPOINTER_TO_UINT(opaque);
    bool expansion = selection & 1;
    unsigned cpus = selection & 2 ? 4 : 2;
    g_autofree char *image = expansion ?
        expansion_storage_image(16 * 1024 * 1024) : NULL;
    g_autofree char *prom = expansion_prom();
    g_autofree char *drive = expansion ? g_strdup_printf(
        "-drive if=none,id=cfg,file=%s,format=raw,readonly=off", image) :
        g_strdup("");
    QTestState *qts = qtest_initf(
        "-M origin300%s -cpu R14000 -smp %u -m 512M -S %s -bios %s "
        "-nodefaults -display none", expansion ? ",topology="
        "origin300-pci-expansion," STORAGE_BINDING :
        "", cpus, drive, prom);

    if (expansion) {
        expansion_vector(qts, EXPANSION_LB_REVISION, true, UINT64_C(1) << 32);
    }
    for (unsigned remap = 0; remap < 2; remap++) {
        unsigned nasid = remap ? 9 : 0;
        uint64_t node = (uint64_t)nasid << NASID_TEST_NODE_ADDRESS_SHIFT;

        if (remap) {
            uint64_t revision = qtest_readq(qts, EXPANSION_LB_LOCAL +
                                           EXPANSION_LB_REVISION);

            qtest_writeq(qts, EXPANSION_LB_LOCAL + EXPANSION_LB_REVISION,
                (revision & ~(UINT64_C(0xff) << 32)) |
                ((uint64_t)nasid << 32));
        }
        for (unsigned mapping = 0; mapping < 2; mapping++) {
            /* Installed locational banks 0 and 1 have 256 MiB each. */
            unsigned swap = mapping ? 0 : 2;
            uint64_t first = node + ((uint64_t)(0 ^ swap) << 30);
            uint64_t second = node + ((uint64_t)(1 ^ swap) << 30);
            uint8_t bytes[8];
            uint64_t values[] = { UINT64_C(0x1122334455667788),
                                  UINT64_C(0x8877665544332211) };
            uint64_t addresses[] = { first + 0x40000, second + 0x40000 };

            qtest_writeq(qts, UINT64_C(0x20001000000) + 0x780008,
                         ((uint64_t)swap << 32) | 0x33);
            for (unsigned bank = 0; bank < G_N_ELEMENTS(addresses); bank++) {
                stq_be_p(bytes, values[bank]);
                g_assert_true(qtest_memwrite_cpu(qts, 0, addresses[bank],
                                                bytes, sizeof(bytes)));
            }
            for (unsigned cpu = 0; cpu < cpus; cpu++) {
                for (unsigned bank = 0;
                     bank < G_N_ELEMENTS(addresses); bank++) {
                    /* Bank memory shows the memory unit's router. */
                    assert_compute_memory_projection(qts, cpu,
                                                      addresses[bank],
                                                      "container");
                    g_assert_true(qtest_memread_cpu(qts, cpu, addresses[bank],
                                                   bytes, sizeof(bytes)));
                    g_assert_cmphex(ldq_be_p(bytes), ==, values[bank]);
                    assert_compute_memory_projection(qts, cpu,
                        addresses[bank] - 0x40000 + 0xffffff8, "container");
                }
                /* The uncached attribute-2 window retains fetch-and-op I/O. */
                assert_compute_memory_projection(qts, cpu,
                    UINT64_C(0x30000000000) + node + 0x40000, "i/o");
                assert_compute_memory_projection(qts, cpu,
                    NASID_TEST_SPACE_HUB + node + 0x38000000, "rom");
                /* FlatView reports the reset IOMMU, not its PROM target. */
                assert_compute_memory_projection(qts, cpu, 0x1fc00000,
                                                  "i/o");
            }
        }
    }
    if (expansion) {
        uint64_t revision = qtest_readq(qts, EXPANSION_LB_LOCAL +
                                       EXPANSION_LB_REVISION);
        uint64_t peer = expansion_vector(qts, EXPANSION_LB_REVISION, false, 0);
        const uint64_t named = UINT64_C(9) << NASID_TEST_NODE_ADDRESS_SHIFT;

        assert_compute_direct_aliases(qts, cpus, true);
        /* Duplicate numbers retain ordinary self-only claims, not aliases. */
        expansion_vector(qts, EXPANSION_LB_REVISION, true,
            (peer & ~(UINT64_C(0xff) << 32)) | (UINT64_C(9) << 32));
        assert_compute_direct_aliases(qts, cpus, false);
        expansion_vector(qts, EXPANSION_LB_REVISION, true, peer);
        assert_compute_direct_aliases(qts, cpus, true);
        qtest_writeq(qts, EXPANSION_LB_LOCAL + EXPANSION_LB_REVISION,
                     revision | (UINT64_C(0x80) << 32));
        assert_compute_direct_aliases(qts, cpus, false);
        for (unsigned cpu = 0; cpu < cpus; cpu++) {
            assert_compute_memory_projection(qts, cpu,
                                              named + 0x40000, "i/o");
        }
        qtest_writeq(qts, EXPANSION_LB_LOCAL + EXPANSION_LB_REVISION, revision);
        assert_compute_direct_aliases(qts, cpus, true);
        expansion_vector(qts, EXPANSION_LB_REVISION, true,
                         peer | (UINT64_C(0x80) << 32));
        assert_compute_direct_aliases(qts, cpus, false);
        expansion_vector(qts, EXPANSION_LB_REVISION, true, peer);
        assert_compute_direct_aliases(qts, cpus, true);
        for (unsigned cpu = 0; cpu < cpus; cpu++) {
            assert_compute_memory_projection(qts, cpu,
                                              named + 0x40000, "container");
        }
    }
    qtest_quit(qts);
    if (image) {
        g_assert_cmpint(unlink(image), ==, 0);
    }
    g_assert_cmpint(unlink(prom), ==, 0);
}

static void test_compute_uart_with_expansion(gconstpointer opaque)
{
    unsigned selection = GPOINTER_TO_UINT(opaque);
    bool expansion = selection & 1;
    unsigned cpus = selection & 2 ? 4 : 2;
    const uint64_t local = NASID_TEST_HUB_LOCAL_REGISTERS + 0x80;
    const uint64_t named = NASID_TEST_SPACE_HUB + 0x30000080;
    static const struct {
        unsigned offset;
        uint8_t value;
    } setup[] = {
        { 0x18, 0x83 }, { 0x00, 13 }, { 0x08, 0 }, { 0x18, 3 },
        { 0x08, 0 }, { 0x10, 7 }, { 0x20, 0x22 }, { 0x38, 0x5a },
    };
    static const struct {
        unsigned offset;
        uint8_t value;
    } state[] = {
        { 0x08, 0 }, { 0x10, 1 }, { 0x18, 3 }, { 0x20, 0x22 },
        { 0x28, 0x60 }, { 0x30, 0x10 }, { 0x38, 0x5a },
    };
    g_autofree char *image = expansion ?
        expansion_storage_image(16 * 1024 * 1024) : NULL;
    g_autofree char *prom = expansion_prom();
    g_autofree char *machine = expansion ? g_strdup_printf(
        "origin300,topology="
        "origin300-pci-expansion,%s",
        STORAGE_BINDING) : g_strdup("origin300");
    g_autofree char *drive = expansion ? g_strdup_printf(
        "-drive if=none,id=cfg,file=%s,format=raw,readonly=off", image) :
        g_strdup("");
    QTestState *qts = qtest_initf(
        "-M %s -cpu R14000 -smp %u -m 512M -S %s -bios %s "
        "-nodefaults -display none", machine, cpus, drive, prom);
    uint8_t bytes[8];

    if (expansion) {
        expansion_vector(qts, EXPANSION_LB_REVISION, true, UINT64_C(1) << 32);
    }
    for (unsigned i = 0; i < G_N_ELEMENTS(setup); i++) {
        stq_be_p(bytes, UINT64_C(0x1234567800000000) | setup[i].value);
        g_assert_true(qtest_memwrite_cpu(qts, 0, local + setup[i].offset,
                                        bytes, sizeof(bytes)));
    }
    for (unsigned number = 0; number < 2; number++) {
        unsigned nasid = number ? 9 : 0;
        uint64_t views[] = {
            local, named + ((uint64_t)nasid << NASID_TEST_NODE_ADDRESS_SHIFT),
        };

        if (number) {
            uint64_t revision = qtest_readq(qts, EXPANSION_LB_LOCAL +
                                           EXPANSION_LB_REVISION);

            qtest_writeq(qts, EXPANSION_LB_LOCAL + EXPANSION_LB_REVISION,
                (revision & ~(UINT64_C(0xff) << 32)) |
                ((uint64_t)nasid << 32));
        }
        for (unsigned cpu = 0; cpu < cpus; cpu++) {
            for (unsigned view = 0; view < G_N_ELEMENTS(views); view++) {
                for (unsigned i = 0; i < G_N_ELEMENTS(state); i++) {
                    g_test_message("compute UART nasid %u CPU %u view %u "
                                   "register 0x%x", nasid, cpu, view,
                                   state[i].offset);
                    g_assert_true(qtest_memread_cpu(qts, cpu,
                        views[view] + state[i].offset, bytes, sizeof(bytes)));
                    g_assert_cmphex(ldq_be_p(bytes), ==, state[i].value);
                }
            }
        }
    }
    /* Named writes and reader-local reads reach the same owned latch. */
    stq_be_p(bytes, 0xa5);
    g_assert_true(qtest_memwrite_cpu(qts, cpus - 1,
        named + (UINT64_C(9) << NASID_TEST_NODE_ADDRESS_SHIFT) + 0x38,
        bytes, sizeof(bytes)));
    for (unsigned cpu = 0; cpu < cpus; cpu++) {
        g_assert_true(qtest_memread_cpu(qts, cpu, local + 0x38,
                                       bytes, sizeof(bytes)));
        g_assert_cmphex(ldq_be_p(bytes), ==, 0xa5);
    }
    /* An incomplete frame exercises transmit readiness without a reply. */
    stq_be_p(bytes, 0x7e);
    g_assert_true(qtest_memwrite_cpu(qts, 0, local, bytes, sizeof(bytes)));
    g_assert_true(qtest_memread_cpu(qts, cpus - 1,
        named + (UINT64_C(9) << NASID_TEST_NODE_ADDRESS_SHIFT) + 0x28,
        bytes, sizeof(bytes)));
    g_assert_cmphex(ldq_be_p(bytes), ==, 0x60);
    qtest_quit(qts);
    if (image) {
        g_assert_cmpint(unlink(image), ==, 0);
    }
    g_assert_cmpint(unlink(prom), ==, 0);
}

static void test_expansion_pending_registers(gconstpointer opaque)
{
    unsigned cpus = GPOINTER_TO_UINT(opaque);
    g_autofree char *image = expansion_storage_image(16 * 1024 * 1024);
    g_autofree char *prom = expansion_prom();
    uint8_t bytes[8];
    QTestState *qts = qtest_initf(
        "-M origin300,topology="
        "origin300-pci-expansion,%s "
        "-cpu R14000 -smp %u -m 512M -S "
        "-drive if=none,id=cfg,file=%s,format=raw,readonly=off "
        "-bios %s -nodefaults -display none",
        STORAGE_BINDING, cpus, image, prom);

    expansion_vector(qts, EXPANSION_LB_REVISION, true, UINT64_C(1) << 32);
    for (unsigned pi = 0; pi < 2; pi++) {
        for (unsigned bank = 0; bank < 2; bank++) {
            uint64_t base = UINT64_C(0x20201800000) + pi * 0x200000;
            unsigned bit = 16 + pi + bank * 2;

            stq_be_p(bytes, 0x100 | bank * 64 | bit);
            g_assert_true(qtest_memwrite_cpu(qts, 0, base + 0x90,
                                            bytes, sizeof(bytes)));
            for (unsigned cpu = 0; cpu < cpus; cpu++) {
                g_assert_true(qtest_memread_cpu(qts, cpu, base + 0x98 +
                                               bank * 8, bytes, sizeof(bytes)));
                g_assert_cmphex(ldq_be_p(bytes), ==, UINT64_C(1) << bit);
                g_assert_true(qtest_memread_cpu(qts, cpu, base + 0x40,
                                               bytes, sizeof(bytes)));
                g_assert_cmphex(ldq_be_p(bytes), ==, 0);
            }
        }
    }
    qtest_quit(qts);
    g_assert_cmpint(unlink(image), ==, 0);
    g_assert_cmpint(unlink(prom), ==, 0);
}

static void test_expansion_unconnected_uart(gconstpointer opaque)
{
    unsigned cpus = GPOINTER_TO_UINT(opaque);
    g_autofree char *image = expansion_storage_image(16 * 1024 * 1024);
    g_autofree char *prom = expansion_prom();
    const uint64_t uart = UINT64_C(0x10230000080);
    uint8_t bytes[8];
    QTestState *qts = qtest_initf(
        "-M origin300,topology="
        "origin300-pci-expansion,%s "
        "-cpu R14000 -smp %u -m 512M -S "
        "-drive if=none,id=cfg,file=%s,format=raw,readonly=off "
        "-bios %s -nodefaults -display none",
        STORAGE_BINDING, cpus, image, prom);

    expansion_vector(qts, EXPANSION_LB_REVISION, true, UINT64_C(1) << 32);
    stq_be_p(bytes, UINT64_C(0x1122334455667788));
    g_assert_true(qtest_memwrite_cpu(qts, 0, uart + 7 * 8,
                                    bytes, sizeof(bytes)));
    for (unsigned cpu = 0; cpu < cpus; cpu++) {
        g_assert_true(qtest_memread_cpu(qts, cpu, uart + 7 * 8,
                                       bytes, sizeof(bytes)));
        g_assert_cmphex(ldq_be_p(bytes), ==, 0x88);
        g_assert_true(qtest_memread_cpu(qts, cpu, uart + 6 * 8,
                                       bytes, sizeof(bytes)));
        g_assert_cmphex(ldq_be_p(bytes), ==, 0xb0);
        g_assert_true(qtest_memread_cpu(qts, cpu,
                                       UINT64_C(0x102100000b8),
                                       bytes, sizeof(bytes)));
        g_assert_cmphex(ldq_be_p(bytes), ==, 0);
    }
    qtest_quit(qts);
    g_assert_cmpint(unlink(image), ==, 0);
    g_assert_cmpint(unlink(prom), ==, 0);
}

static void test_expansion_storage_composed_read(void)
{
    g_autofree char *image = expansion_storage_image(16 * 1024 * 1024);
    g_autofree char *prom = expansion_prom();
    g_autofree char *compute = expansion_storage_image(16 * 1024 * 1024);
    uint8_t bytes[8];
    int fd = open(image, O_WRONLY);
    QTestState *qts;

    stq_be_p(bytes, UINT64_C(0xfedcba9876543210));
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(pwrite(fd, bytes, sizeof(bytes), 0x9e0000),
                    ==, sizeof(bytes));
    g_assert_cmpint(close(fd), ==, 0);
    fd = open(compute, O_WRONLY);
    g_assert_cmpint(fd, >=, 0);
    stq_be_p(bytes, UINT64_C(0x0123456789abcdef));
    g_assert_cmpint(pwrite(fd, bytes, sizeof(bytes), 0x9e0000),
                    ==, sizeof(bytes));
    g_assert_cmpint(close(fd), ==, 0);
    fd = open(image, O_WRONLY);
    g_assert_cmpint(fd, >=, 0);
    memset(bytes, 0xff, sizeof(bytes));
    g_assert_cmpint(pwrite(fd, bytes, sizeof(bytes), 0x820000),
                    ==, sizeof(bytes));
    g_assert_cmpint(close(fd), ==, 0);
    qts = qtest_initf("-M %s,%s -cpu R14000 -smp 2 -m 512M -S "
        "-drive if=none,id=cfg,file=%s,format=raw,readonly=off "
        "-drive if=pflash,file=%s,format=raw,readonly=off "
        "-nodefaults -display none", STORAGE_TOPOLOGY,
        STORAGE_BINDING, image, compute);
    expansion_vector(qts, EXPANSION_LB_REVISION, true, UINT64_C(1) << 32);
    g_assert_cmphex(qtest_readq(qts, UINT64_C(0x23a1e0000)), ==,
                    UINT64_C(0xfedcba9876543210));
    for (unsigned cpu = 0; cpu < 2; cpu++) {
        g_assert_true(qtest_memread_cpu(qts, cpu, UINT64_C(0x1023a1e0000),
                                       bytes, sizeof(bytes)));
        g_assert_cmphex(ldq_be_p(bytes), ==, UINT64_C(0xfedcba9876543210));
        g_assert_true(qtest_memread_cpu(qts, cpu, UINT64_C(0x1043a1e0000),
                                       bytes, sizeof(bytes)));
        g_assert_cmphex(ldq_be_p(bytes), ==, 0);
    }
    g_assert_cmphex(qtest_readq(qts, UINT64_C(0x1001a1e0000)), ==,
                    UINT64_C(0x0123456789abcdef));
    qtest_writeq(qts, UINT64_C(0x23a002aa8), 0xaa);
    qtest_writeq(qts, UINT64_C(0x23a001550), 0x55);
    qtest_writeq(qts, UINT64_C(0x23a002aa8), 0xa0);
    qtest_writeq(qts, UINT64_C(0x23a080000), 0x1234);
    g_assert_cmphex(qtest_readw(qts, UINT64_C(0x23a020000)), ==, 0x1234);
    g_assert_true(qtest_memread_cpu(qts, 0, UINT64_C(0x1023a020000),
                                   bytes, 2));
    g_assert_cmphex(lduw_be_p(bytes), ==, 0x1234);
    g_assert_cmphex(qtest_readq(qts, UINT64_C(0x1001a1e0000)), ==,
                    UINT64_C(0x0123456789abcdef));
    expansion_vector(qts, EXPANSION_LB_REVISION, true, UINT64_C(7) << 32);
    g_assert_true(qtest_memread_cpu(qts, 0, UINT64_C(0x1023a1e0000),
                                   bytes, sizeof(bytes)));
    g_assert_cmphex(ldq_be_p(bytes), ==, 0);
    g_assert_true(qtest_memread_cpu(qts, 0, UINT64_C(0x10e3a1e0000),
                                   bytes, sizeof(bytes)));
    g_assert_cmphex(ldq_be_p(bytes), ==, UINT64_C(0xfedcba9876543210));
    qtest_quit(qts);
    g_assert_cmpint(unlink(image), ==, 0);
    g_assert_cmpint(unlink(prom), ==, 0);
    g_assert_cmpint(unlink(compute), ==, 0);
}

static void test_expansion_controller_inputs(const void *data)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *prom = expansion_prom();
    g_autofree char *record = NULL;
    uint8_t bytes[32] = { 1, 2, 0, 0, 0, 0, 0, 0xfd };
    int fd = g_file_open_tmp("expansion-record-XXXXXX.bin", &record, &error);
    QTestState *qts;
    QDict *reply;
    QList *files;
    const QListEntry *entry;
    g_autofree char *backend = NULL;

    g_assert_no_error(error);
    bytes[18] = 4;
    bytes[31] = 0xfc;
    g_assert_cmpint(write(fd, bytes, sizeof(bytes)), ==, sizeof(bytes));
    g_assert_cmpint(close(fd), ==, 0);
    qts = qtest_initf("-M sn-builder-expansion-test,activate=true,"
        "controller-board-eeprom.0=1/2=%s,controller-chardev.0=1=expansion "
        "-chardev null,id=expansion -cpu R14000 -bios %s "
        "-nodefaults -display none", record, prom);
    reply = qtest_qmp(qts,
        "{'execute':'qom-get','arguments':{'path':'/machine/module1/l1',"
        "'property':'board-record-eeprom'}}");
    files = qdict_get_qlist(reply, "return");
    g_assert_cmpuint(qlist_size(files), ==, 4);
    entry = qlist_first(files);
    for (unsigned i = 0; i < 4; i++, entry = qlist_next(entry)) {
        const char *value = qstring_get_str(qobject_to(QString,
                                                      qlist_entry_obj(entry)));
        g_assert_cmpstr(value, ==, i == 2 ? record : "");
    }
    qobject_unref(reply);
    backend = qom_get_str(qts, "/machine/module1/l1", "chardev");
    g_assert_cmpstr(backend, ==, "expansion");
    qtest_quit(qts);
    g_unlink(record);
    g_unlink(prom);
}

#define SERIAL_UART_BASE UINT64_C(0x40000000)

static void expansion_serial_send(QTestState *qts, unsigned issuer,
                                  uint32_t destination, uint16_t command,
                                  uint8_t channel, const char *text)
{
    uint8_t request[128] = { channel };
    size_t length = 8;

    stl_be_p(request + 1, destination);
    stw_be_p(request + 5, command);
    if (text) {
        request[7] = 1;
        request[8] = 1;
        memcpy(request + 9, text, strlen(text) + 1);
        length += strlen(text) + 2;
    }
    sgi_l1_test_send(qts, SERIAL_UART_BASE + issuer * 0x1000,
                     request, length, false);
}

static void expansion_serial_expect(QTestState *qts, unsigned issuer,
                                    unsigned serving, uint8_t channel,
                                    const char *serial)
{
    uint8_t reply[131], expected[64] = { 0x20 | channel };
    size_t length = 6;

    expansion_serial_send(qts, issuer,
                          (1u << 18) | ((serving + 1) << 12) | 6,
                          4, channel, NULL);
    if (serial) {
        expected[5] = 1;
        expected[6] = 1;
        memcpy(expected + 7, serial, strlen(serial) + 1);
        length = strlen(serial) + 8;
    } else {
        stl_be_p(expected + 1, -104);
    }
    g_assert_cmpuint(sgi_l1_test_receive(qts,
        SERIAL_UART_BASE + issuer * 0x1000, reply, sizeof(reply)), ==, length);
    g_assert_cmpmem(reply, length, expected, length);
    g_assert_cmphex(qtest_readq(qts,
        SERIAL_UART_BASE + (issuer ^ 1) * 0x1000 + 0x28), ==, 0x60);
}

static void expansion_lifecycle_command(QTestState *qts, const char *text)
{
    uint8_t reply[256];

    expansion_serial_send(qts, 1, 0x0ffff003, 0, 16, text);
    g_assert_cmpuint(sgi_l1_test_receive(qts, SERIAL_UART_BASE + 0x1000,
                                        reply, sizeof(reply)), >=, 6);
    g_assert_cmphex(ldl_be_p(reply + 1), ==, 0);
}

static QTestState *expansion_lifecycle_start(const char *prom,
                                             const char *storage,
                                             const char *compute,
                                             const char *extra)
{
    QTestState *qts = qtest_initf(
        "-M origin300,topology="
        "origin300-pci-expansion," STORAGE_BINDING
        ",controller-brick-serial.0=1=EXP-LIFECYCLE "
        "-device sgi-l1-uart,id=serial-expansion,controller=/machine/module1/l1 "
        "-device sgi-bridge-dma-test,bus=expansion0-u0-head-e.0,addr=1 "
        "-cpu R14000 -smp 2 -m 512M -S "
        "-drive if=none,id=cfg,file=%s,format=raw,readonly=off "
        "-drive if=pflash,file=%s,format=raw,readonly=off "
        "-nodefaults -display none %s", storage, compute, extra);

    qtest_sysbus_mmio_map(qts, "/machine/node0/l1-uart", 0,
                          SERIAL_UART_BASE);
    qtest_sysbus_mmio_map(qts, "/machine/peripheral/serial-expansion", 0,
                          SERIAL_UART_BASE + 0x1000);
    return qts;
}

static void expansion_lifecycle_seed(const char *path)
{
    const uint8_t erased[] = { 0xff, 0xff };
    int fd = open(path, O_WRONLY);

    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(pwrite(fd, erased, sizeof(erased), 0x800400),
                    ==, sizeof(erased));
    g_assert_cmpint(close(fd), ==, 0);
}

static void expansion_lifecycle_program(QTestState *qts, uint64_t base,
                                         uint16_t value)
{
    qtest_writeq(qts, base + 0x2aa8, 0xaa);
    qtest_writeq(qts, base + 0x1550, 0x55);
    qtest_writeq(qts, base + 0x2aa8, 0xa0);
    qtest_writeq(qts, base + 0x1000, value);
    g_assert_cmphex(qtest_readw(qts, base + 0x400), ==, value);
}

static unsigned expansion_lifecycle_log_count(const char *path,
                                              const char *message)
{
    g_autofree char *contents = NULL;
    const char *cursor;
    unsigned count = 0;

    g_assert_true(g_file_get_contents(path, &contents, NULL, NULL));
    cursor = contents;
    while ((cursor = strstr(cursor, message))) {
        count++;
        cursor += strlen(message);
    }
    return count;
}

static void test_expansion_composed_lifecycle(gconstpointer opaque)
{
    bool migrate = GPOINTER_TO_UINT(opaque);
    g_autofree char *prom = expansion_prom();
    g_autofree char *storage = expansion_storage_image(16 * 1024 * 1024);
    g_autofree char *compute = expansion_storage_image(16 * 1024 * 1024);
    g_autofree char *target_storage = expansion_storage_image(16 * 1024 * 1024);
    g_autofree char *target_compute = expansion_storage_image(16 * 1024 * 1024);
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("expansion-lifecycle-XXXXXX", &error);
    g_autofree char *socket = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    g_autofree char *source_log = g_build_filename(dir, "source.txt", NULL);
    g_autofree char *target_log = g_build_filename(dir, "target.txt", NULL);
    g_autofree char *source_options = g_strdup_printf(
        "-trace enable=sgi_l1_bic_startup_operation "
        "-trace enable=sgi_xbridge_irq_packet -d guest_errors -D %s",
        source_log);
    g_autofree char *target_options = g_strdup_printf(
        "-incoming defer -trace enable=sgi_l1_bic_startup_operation "
        "-trace enable=sgi_xbridge_irq_packet "
        "-d guest_errors -D %s", target_log);
    const uint64_t expansion = UINT64_C(0xe3a000000);
    const uint64_t local = UINT64_C(0x1001a000000);
    const uint64_t head = SPACE_IO + (UINT64_C(7) << 33) +
                          (UINT64_C(0xe) << 24);
    const uint64_t pending = SPACE_IO + 0x1800098;
    QTestState *from;
    QTestState *qts;

    expansion_lifecycle_seed(storage);
    expansion_lifecycle_seed(compute);
    from = expansion_lifecycle_start(prom, storage, compute, source_options);
    qts = from;

    g_assert_no_error(error);
    expansion_vector(from, EXPANSION_LB_REVISION, true, UINT64_C(7) << 32);
    expansion_lifecycle_program(from, expansion, 0x3456);
    expansion_lifecycle_program(from, local, 0x789a);
    qtest_writeq(from, expansion + 0x2a8, 0x98);
    qtest_writeq(from, local + 0x2a8, 0x98);
    g_assert_cmphex(qtest_readw(from, expansion + 0x20), ==, 'Q');
    g_assert_cmphex(qtest_readw(from, local + 0x20), ==, 'Q');
    expansion_lifecycle_command(from, "brick slot 3");
    g_assert_cmpuint(qom_get_uint(from, "/machine/module1/l1", "bay"), ==, 2);
    g_assert_cmphex(qtest_readw(from, UINT64_C(0xe35000000)), ==, 0x42);
    /* Retain one asserted PCI input across power-down and migration. */
    expansion_card_write(from, head + 0x24,
        (expansion_card_read(from, head + 0x24, 4) & ~15U) | 0xe, 4);
    expansion_card_write(from, head + 0x21010, CARD_MMIO + 0x200000, 4);
    expansion_card_write(from, head + 0x21004, PCI_COMMAND_MEMORY_MASTER, 4);
    expansion_card_write(from, head + 0x20c, 0x81012, 4);
    expansion_card_write(from, head + 0x34, (0xa << 16) | 0x8000, 4);
    expansion_card_write(from, head + 0x3c, HUB_INT_MODIFY_OFFSET, 4);
    expansion_card_write(from, head + 0x13c,
                         (INT_HOST_PACKET_IO_NASID0 << 8) | 16, 4);
    expansion_card_write(from, head + 0x10c, 1U << 1, 4);
    expansion_card_write(from, head + 0x11c, 1U << 1, 4);
    expansion_card_write(from, head + 0x400000 + DMA_REG_INTERRUPT, 1, 4);
    g_assert_cmphex(expansion_card_read(from, pending, 8), ==, 1U << 16);
    g_assert_cmpuint(expansion_lifecycle_log_count(source_log,
        "sgi_xbridge_irq_packet"), ==, 1);
    expansion_lifecycle_command(from, "pwr d");
    expansion_serial_expect(from, 1, 1, 21, "EXP-LIFECYCLE");

    if (migrate) {
        unsigned startup_count, refused_count, irq_count;

        qts = expansion_lifecycle_start(prom, target_storage, target_compute,
                                        target_options);
        startup_count = expansion_lifecycle_log_count(target_log,
                                            "sgi_l1_bic_startup_operation");
        g_assert_cmpuint(startup_count, >=, 2);
        irq_count = expansion_lifecycle_log_count(target_log,
                                                 "sgi_xbridge_irq_packet");
        g_assert_cmpuint(irq_count, ==, 0);
        qtest_qmp_assert_success(qts,
            "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
        sgi_migrate_stopped(from, uri);
        sgi_wait_migration_status(qts, "completed", 30);
        g_assert_cmpuint(expansion_lifecycle_log_count(target_log,
            "sgi_l1_bic_startup_operation"), ==, startup_count);
        g_assert_cmpuint(expansion_lifecycle_log_count(target_log,
            "sgi_xbridge_irq_packet"), ==, irq_count);
        g_assert_cmphex(expansion_card_read(qts, pending, 8), ==, 1U << 16);
        expansion_lifecycle_command(qts, "pwr d");
        g_assert_cmpuint(expansion_lifecycle_log_count(target_log,
            "sgi_xbridge_irq_packet"), ==, irq_count);
        refused_count = expansion_lifecycle_log_count(target_log,
                                                     "main power off");
        expansion_serial_expect(qts, 1, 1, 21, "EXP-LIFECYCLE");
        g_assert_cmpuint(qom_get_uint(qts, "/machine/module1/l1", "bay"),
                         ==, 2);
        /* Off access cannot reset the retained query state. */
        g_assert_cmphex(qtest_readw(qts, expansion + 0x20), ==, 0);
        qtest_writeq(qts, expansion + 0x2aa8, 0xf0);
        g_assert_cmphex(qtest_readw(qts, UINT64_C(0xe35000000)), ==, 0);
        g_assert_cmphex(qtest_readl(qts, SPACE_IO + (UINT64_C(7) << 33) +
                                    UINT64_C(0x08000004)), ==, 0);
        g_assert_cmpuint(expansion_lifecycle_log_count(target_log,
            "main power off"), >=, refused_count + 4);
        g_assert_cmphex(qtest_readw(qts, local + 0x20), ==, 'Q');
        expansion_lifecycle_command(qts, "pwr u");
        g_assert_cmpuint(expansion_lifecycle_log_count(target_log,
            "sgi_xbridge_irq_packet"), ==, irq_count + 1);
        expansion_lifecycle_command(qts, "pwr u");
        g_assert_cmpuint(expansion_lifecycle_log_count(target_log,
            "sgi_xbridge_irq_packet"), ==, irq_count + 1);
        g_assert_cmphex(expansion_card_read(qts, pending, 8), ==, 1U << 16);
        g_assert_cmpuint(expansion_lifecycle_log_count(target_log,
            "sgi_l1_bic_startup_operation"), ==, startup_count);
        g_assert_cmphex((expansion_vector(qts, EXPANSION_LB_REVISION,
                                          false, 0) >> 32) & 0xff, ==, 7);
        g_assert_cmphex(qtest_readw(qts, UINT64_C(0xe35000000)), ==, 0x42);
        g_assert_cmphex(qtest_readw(qts, expansion + 0x20), ==, 'Q');
        qtest_writeq(qts, expansion + 0x2aa8, 0xf0);
        g_assert_cmphex(qtest_readw(qts, expansion + 0x400), ==, 0x3456);
        g_assert_cmphex(qtest_readw(qts, local + 0x20), ==, 'Q');
        /* Controller reboot applies pending settings while flash stays off. */
        expansion_lifecycle_command(qts, "pwr d");
        expansion_lifecycle_command(qts, "reboot_l1");
        g_assert_cmphex(qtest_readw(qts, expansion + 0x400), ==, 0);
        expansion_lifecycle_command(qts, "pwr u");
        g_assert_cmphex(qtest_readw(qts, UINT64_C(0xe35000000)), ==, 0x43);
        g_assert_cmphex(qtest_readw(qts, expansion + 0x400), ==, 0x3456);
    }
    qtest_system_reset(qts);
    expansion_vector(qts, EXPANSION_LB_REVISION, true, UINT64_C(1) << 32);
    g_assert_cmphex(qtest_readw(qts, UINT64_C(0x235000000)), ==, 0x43);
    g_assert_cmphex(qtest_readw(qts, UINT64_C(0x23a000400)), ==, 0x3456);
    g_assert_cmphex(qtest_readw(qts, UINT64_C(0x23a000020)), ==, 0);
    g_assert_cmphex(qtest_readw(qts, local + 0x400), ==, 0x789a);
    g_assert_cmphex(qtest_readw(qts, local + 0x20), ==, 0);
    qtest_quit(qts);
    if (migrate) {
        qtest_quit(from);
    }
    g_unlink(socket);
    g_unlink(source_log);
    g_unlink(target_log);
    g_rmdir(dir);
    g_unlink(prom);
    g_unlink(storage);
    g_unlink(compute);
    g_unlink(target_storage);
    g_unlink(target_compute);
}

#define ROUTED_TOPOLOGY \
    "origin300,topology=origin300-numalink-pci-expansion"

static uint64_t routed_uart_read(void *opaque, uint64_t offset);
static void routed_uart_write(void *opaque, uint64_t offset, uint64_t value);

static void routed_diagnostic_l1_query(QTestState *qts, uint8_t reply[16])
{
    SGIL1TestIO io = { qts, routed_uart_read, routed_uart_write };
    uint8_t request[8] = { 0x13 };
    uint8_t frame[32];

    stl_be_p(request + 1, (0x54u << 12) | 6);
    stw_be_p(request + 5, 3);
    sgi_l1_test_send_io(&io, request, sizeof(request), false);
    g_assert_cmpuint(sgi_l1_test_receive_io(&io, frame, sizeof(frame)), ==, 16);
    memcpy(reply, frame, 16);
    g_assert_cmphex(reply[0], ==, 0x33);
    g_assert_cmphex(ldl_be_p(reply + 1), ==, 0);
    g_assert_cmphex(reply[15], ==, 0x52);
}

static void routed_diagnostic_vector_route(QTestState *qts, uint64_t address,
                                           bool write, uint64_t data,
                                           uint64_t route, unsigned failure,
                                           uint64_t result)
{
    const uint64_t lb = EXPANSION_LB_LOCAL + 0x60c000;
    const uint64_t sentinel = UINT64_C(0xdeadbeefdeadbeef);
    const uint64_t params = address | (UINT64_C(0x1c8) << 40);

    qtest_readq(qts, lb + 0x38);
    qtest_writeq(qts, lb + 0x28, sentinel);
    qtest_writeq(qts, lb + 0x30, sentinel);
    qtest_writeq(qts, lb + 0x08, route);
    qtest_writeq(qts, lb + 0x10, data);
    qtest_writeq(qts, lb, params | write);
    if (failure) {
        /* A router refusal has no Bedrock reply. */
        g_assert_cmphex(qtest_readq(qts, lb + 0x20), ==, 0);
        g_assert_cmphex(qtest_readq(qts, lb + 0x28), ==, sentinel);
    } else {
        g_assert_cmphex(qtest_readq(qts, lb + 0x20), ==,
                        (UINT64_C(1) << 63) | params | write);
        g_assert_cmphex(qtest_readq(qts, lb + 0x28), ==, 0);
    }
    g_assert_cmphex(qtest_readq(qts, lb + 0x30), ==,
                    failure || write ? sentinel : result);
}

static void routed_diagnostic_vector(QTestState *qts, uint64_t address,
                                     bool write, uint64_t data,
                                     unsigned failure, uint64_t result)
{
    routed_diagnostic_vector_route(qts, address, write, data, 0,
                                   failure, result);
}

static void test_routed_synthetic_diagnostics(void)
{
    static const uint64_t addresses[] = { 0x30, 0x38, 0x40, 0x48 };
    static const uint64_t initial[] = { 0, 0x3fffc00, 0, 0 };
    static const uint64_t masks[] = { 0, 0x3ff, UINT64_C(0x1ffffffff),
                                      UINT64_C(0x3ffffffff) };
    static const uint64_t observed[] = {
        0, 0x8, 0x10, 0x18, 0x20, 0x28, 0x50,
        0x100, 0x10000, 0x10008, 0x10100, 0x10200,
        0x20800, 0x20808, 0x30800, 0x30808,
    };
    uint64_t before[G_N_ELEMENTS(observed)];
    uint64_t route_before;
    uint8_t l1_before[16], l1_after[16];
    g_autofree char *prom = expansion_prom();
    g_autofree char *image = expansion_storage_image(16 * 1024 * 1024);
    g_autofree char *log = NULL;
    g_autofree char *contents = NULL;
    g_autoptr(GError) error = NULL;
    int fd = g_file_open_tmp("routed-router-refusals-XXXXXX", &log, &error);
    QTestState *qts;

    g_assert_no_error(error);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(close(fd), ==, 0);
    qts = qtest_initf(
        "-M " ROUTED_TOPOLOGY "," STORAGE_BINDING " "
        "-cpu R14000 -smp 4 -m 1G -S -bios %s "
        "-drive if=none,id=cfg,file=%s,format=raw "
        "-device sgi-sn1-router-test,id=router-test,"
        "router=/machine/module3/router "
        "-nodefaults -display none -d guest_errors -D %s",
        prom, image, log);
    const uint64_t patterns[] = { UINT64_MAX, UINT64_C(0x123456789abcdef0),
                                  UINT64_C(0xaaaaaaaaaaaaaaaa) };

    for (unsigned i = 0; i < G_N_ELEMENTS(addresses); i++) {
        routed_diagnostic_vector(qts, addresses[i], false, 0, 0, initial[i]);
    }
    expansion_vector(qts, 0x10000, true, 0x12345);
    expansion_vector(qts, 0x10200, true, 3);
    expansion_vector(qts, 0x10100, true, 5);
    expansion_vector(qts, 0x100, true, 0x98765);
    for (unsigned i = 0; i < G_N_ELEMENTS(observed); i++) {
        before[i] = expansion_vector(qts, observed[i], false, 0);
    }
    g_assert_cmphex(before[0] & ((UINT64_C(1) << 37) |
                                   (UINT64_C(1) << 43) |
                                   (UINT64_C(1) << 47)), ==,
                    (UINT64_C(1) << 37) | (UINT64_C(1) << 43) |
                    (UINT64_C(1) << 47));
    route_before = qom_get_uint(qts, "/machine/peripheral/router-test",
                                "route");
    g_assert_cmphex(route_before, ==, 1 | (3 << 8));
    routed_diagnostic_l1_query(qts, l1_before);
    for (unsigned i = 1; i < G_N_ELEMENTS(addresses); i++) {
        for (unsigned j = 0; j < G_N_ELEMENTS(patterns); j++) {
            uint64_t expected = (patterns[j] & masks[i]) |
                                (i == 1 ? initial[i] : 0);

            routed_diagnostic_vector(qts, addresses[i], true, patterns[j],
                                     0, 0);
            routed_diagnostic_vector(qts, addresses[i], false, 0, 0,
                                     expected);
        }
    }
    routed_diagnostic_vector(qts, 0x30, true, 0, 5, 0);
    routed_diagnostic_vector(qts, 0x30, true, 1, 5, 0);
    routed_diagnostic_vector(qts, 0x30, false, 0, 0, 0);
    routed_diagnostic_vector(qts, 0x10030, false, 0, 4, 0);
    routed_diagnostic_vector(qts, 0x10030, true, 0, 4, 0);
    routed_diagnostic_vector(qts, 0x10038, false, 0, 4, 0);
    routed_diagnostic_vector(qts, 0x10038, true, 0, 4, 0);
    routed_diagnostic_vector(qts, 0x58, false, 0, 4, 0);
    routed_diagnostic_vector_route(qts, 0x38, false, 0, 9, 4, 0);
    /* The adapter rejects partial width before it reaches the router. */
    qtest_readl(qts, 0x10000000 + 0x38);
    g_assert_cmpuint(qom_get_uint(qts, "/machine/peripheral/router-test",
                                  "result"), ==, 1);
    g_assert_cmpuint(qom_get_uint(qts, "/machine/peripheral/router-test",
                                  "failure"), ==, 4);
    for (unsigned i = 0; i < G_N_ELEMENTS(observed); i++) {
        g_assert_cmphex(expansion_vector(qts, observed[i], false, 0), ==,
                        before[i]);
    }
    g_assert_cmphex(qom_get_uint(qts, "/machine/peripheral/router-test",
                                   "route"), ==, route_before);
    routed_diagnostic_l1_query(qts, l1_after);
    g_assert_cmpmem(l1_after, sizeof(l1_after), l1_before,
                    sizeof(l1_before));
    qtest_system_reset(qts);
    for (unsigned i = 0; i < G_N_ELEMENTS(addresses); i++) {
        routed_diagnostic_vector(qts, addresses[i], false, 0, 0, initial[i]);
    }
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(log, &contents, NULL, &error));
    g_assert_no_error(error);
    g_assert_nonnull(strstr(contents,
        "vector write of 0x30 on route 0x0 refused (error 5)"));
    g_assert_nonnull(strstr(contents,
        "vector read of 0x10030 on route 0x0 refused (error 4)"));
    g_assert_nonnull(strstr(contents,
        "vector read of 0x38 on route 0x9 refused (error 4)"));
    g_assert_cmpint(unlink(log), ==, 0);
    g_unlink(image);
    g_unlink(prom);
}

static void test_routed_synthetic_port_storage(void)
{
    static const uint64_t banks[] = {
        0x10000, 0x10800, 0x20000, 0x20800,
        0x30000, 0x30800, 0x40000, 0x40800,
    };
    static const uint64_t offsets[] = { 0x10, 0x18 };
    static const uint64_t masks[] = {
        UINT64_C(0x004000000fffffff), 0xff,
    };
    static const uint64_t patterns[] = {
        0, UINT64_MAX, UINT64_C(0x0040000000000001),
        ~UINT64_C(0x0040000000000001),
    };
    static const uint64_t observed[] = {
        0, 0x8, 0x20, 0x28, 0x10000, 0x10008, 0x10800, 0x10808,
        0x20800, 0x20808, 0x30800, 0x30808, 0x40800,
        0x40808, 0x100, 0x10100, 0x10200,
    };
    uint64_t before[G_N_ELEMENTS(observed)];
    uint64_t route_before;
    uint8_t l1_before[16], l1_after[16];
    g_autofree char *prom = expansion_prom();
    g_autofree char *image = expansion_storage_image(16 * 1024 * 1024);
    g_autofree char *log = NULL;
    g_autofree char *contents = NULL;
    g_autoptr(GError) error = NULL;
    int fd = g_file_open_tmp("routed-router-refusals-XXXXXX", &log, &error);
    QTestState *qts;

    g_assert_no_error(error);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(close(fd), ==, 0);
    qts = qtest_initf(
        "-M " ROUTED_TOPOLOGY "," STORAGE_BINDING " "
        "-cpu R14000 -smp 4 -m 1G -S -bios %s "
        "-drive if=none,id=cfg,file=%s,format=raw "
        "-device sgi-sn1-router-test,id=router-test,"
        "router=/machine/module3/router "
        "-nodefaults -display none -d guest_errors -D %s",
        prom, image, log);

    for (unsigned p = 0; p < G_N_ELEMENTS(banks); p++) {
        for (unsigned r = 0; r < G_N_ELEMENTS(offsets); r++) {
            routed_diagnostic_vector(qts, banks[p] + offsets[r], false,
                                     0, 0, 0);
        }
    }
    expansion_vector(qts, 0x10000, true, 0x12345);
    expansion_vector(qts, 0x10200, true, 3);
    expansion_vector(qts, 0x10100, true, 5);
    expansion_vector(qts, 0x100, true, 0x98765);
    for (unsigned i = 0; i < G_N_ELEMENTS(observed); i++) {
        before[i] = expansion_vector(qts, observed[i], false, 0);
    }
    /* Port 8 has no cable in this topology. */
    g_assert_cmphex(before[0] & (UINT64_C(1) << 51), ==, 0);
    route_before = qom_get_uint(qts, "/machine/peripheral/router-test",
                                "route");
    g_assert_cmphex(route_before, ==, 1 | (3 << 8));
    routed_diagnostic_l1_query(qts, l1_before);
    for (unsigned p = 0; p < G_N_ELEMENTS(banks); p++) {
        for (unsigned r = 0; r < G_N_ELEMENTS(offsets); r++) {
            uint64_t address = banks[p] + offsets[r];
            uint64_t saved = (p + 1) * (r + 1);

            routed_diagnostic_vector(qts, address, true, saved, 0, 0);
            routed_diagnostic_vector(qts, address, false, 0, 0, saved);
            for (unsigned i = 0; i < G_N_ELEMENTS(patterns); i++) {
                routed_diagnostic_vector(qts, address, true, patterns[i],
                                         0, 0);
                routed_diagnostic_vector(qts, address, false, 0, 0,
                                         patterns[i] & masks[r]);
            }
            routed_diagnostic_vector(qts, address, true, saved, 0, 0);
            routed_diagnostic_vector(qts, address, false, 0, 0, saved);
        }
    }
    for (unsigned p = 0; p < G_N_ELEMENTS(banks); p++) {
        routed_diagnostic_vector(qts, banks[p] + 0x10, false, 0, 0, p + 1);
        routed_diagnostic_vector(qts, banks[p] + 0x18, false, 0, 0,
                                 2 * (p + 1));
    }
    routed_diagnostic_vector(qts, 0x10020, false, 0, 4, 0);
    routed_diagnostic_vector(qts, 0x10020, true, 1, 4, 0);
    routed_diagnostic_vector(qts, 0x10008, false, 0, 0, 0);
    routed_diagnostic_vector(qts, 0x10008, true, 1, 4, 0);
    routed_diagnostic_vector(qts, 0x10088, false, 0, 0, 0);
    routed_diagnostic_vector(qts, 0x10088, true, 1, 4, 0);
    routed_diagnostic_vector_route(qts, 0x10010, false, 0, 9, 4, 0);
    qtest_readl(qts, 0x10000000 + 0x10010);
    g_assert_cmpuint(qom_get_uint(qts, "/machine/peripheral/router-test",
                                  "result"), ==, 1);
    g_assert_cmpuint(qom_get_uint(qts, "/machine/peripheral/router-test",
                                  "failure"), ==, 4);
    for (unsigned i = 0; i < G_N_ELEMENTS(observed); i++) {
        g_assert_cmphex(expansion_vector(qts, observed[i], false, 0), ==,
                        before[i]);
    }
    g_assert_cmphex(qom_get_uint(qts, "/machine/peripheral/router-test",
                                   "route"), ==, route_before);
    routed_diagnostic_l1_query(qts, l1_after);
    g_assert_cmpmem(l1_after, sizeof(l1_after), l1_before,
                    sizeof(l1_before));
    qtest_system_reset(qts);
    for (unsigned p = 0; p < G_N_ELEMENTS(banks); p++) {
        for (unsigned r = 0; r < G_N_ELEMENTS(offsets); r++) {
            routed_diagnostic_vector(qts, banks[p] + offsets[r], false,
                                     0, 0, 0);
        }
    }
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(log, &contents, NULL, &error));
    g_assert_no_error(error);
    g_assert_nonnull(strstr(contents,
        "vector read of 0x10020 on route 0x0 refused (error 4)"));
    g_assert_nonnull(strstr(contents,
        "vector write of 0x10008 on route 0x0 refused (error 4)"));
    g_assert_nonnull(strstr(contents,
        "vector write of 0x10088 on route 0x0 refused (error 4)"));
    g_assert_nonnull(strstr(contents,
        "vector read of 0x10010 on route 0x9 refused (error 4)"));
    g_assert_cmpint(unlink(log), ==, 0);
    g_unlink(image);
    g_unlink(prom);
}

static void test_routed_ordinary_port_refusals(void)
{
    static const uint64_t banks[] = {
        0x10000, 0x10800, 0x20000, 0x20800,
        0x30000, 0x30800, 0x40000, 0x40800,
    };
    static const uint64_t offsets[] = { 0x10 };
    const char *adapter = "/machine/peripheral/router-test";
    QTestState *qts = qtest_init(
        "-M none -cpu R10000 -device sgi-sn1-router,id=router "
        "-device sgi-sn1-router-test,id=router-test,router=router");

    for (unsigned p = 0; p < G_N_ELEMENTS(banks); p++) {
        for (unsigned r = 0; r < G_N_ELEMENTS(offsets); r++) {
            uint64_t address = 0x10000000 + banks[p] + offsets[r];

            qtest_readq(qts, address);
            g_assert_cmpuint(qom_get_uint(qts, adapter, "result"), ==, 1);
            g_assert_cmpuint(qom_get_uint(qts, adapter, "failure"), ==, 4);
            qtest_writeq(qts, address, UINT64_MAX);
            g_assert_cmpuint(qom_get_uint(qts, adapter, "result"), ==, 1);
            g_assert_cmpuint(qom_get_uint(qts, adapter, "failure"), ==, 4);
        }
    }
    qtest_quit(qts);
}

static void test_routed_synthetic_diagnostics_migration(void)
{
    static const uint64_t banks[] = {
        0x10000, 0x10800, 0x20000, 0x20800,
        0x30000, 0x30800, 0x40000, 0x40800,
    };
    g_autoptr(GError) error = NULL;
    g_autofree char *prom = expansion_prom();
    g_autofree char *image = expansion_storage_image(16 * 1024 * 1024);
    g_autofree char *dir = g_dir_make_tmp("router-diag-migrate-XXXXXX",
                                         &error);
    g_autofree char *socket = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    QTestState *from, *to;

    g_assert_no_error(error);
    from = qtest_initf(
        "-M " ROUTED_TOPOLOGY "," STORAGE_BINDING " "
        "-cpu R14000 -smp 4 -m 1G -S -bios %s "
        "-drive if=none,id=cfg,file=%s,format=raw "
        "-nodefaults -display none", prom, image);
    to = qtest_initf(
        "-M " ROUTED_TOPOLOGY "," STORAGE_BINDING " "
        "-cpu R14000 -smp 4 -m 1G -S -bios %s "
        "-drive if=none,id=cfg,file=%s,format=raw "
        "-nodefaults -display none -incoming defer", prom, image);
    routed_diagnostic_vector(from, 0x38, true, 0x2a5, 0, 0);
    routed_diagnostic_vector(from, 0x40, true, UINT64_C(0x112345678), 0, 0);
    routed_diagnostic_vector(from, 0x48, true, UINT64_C(0x312345678), 0, 0);
    for (unsigned p = 0; p < G_N_ELEMENTS(banks); p++) {
        routed_diagnostic_vector(from, banks[p] + 0x10, true,
                                 UINT64_C(0x0040000000000000) | (p + 1),
                                 0, 0);
        routed_diagnostic_vector(from, banks[p] + 0x18, true,
                                 0x80 | (p + 1), 0, 0);
    }
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration(to, "completed");
    routed_diagnostic_vector(to, 0x38, false, 0, 0, 0x3fffc00 | 0x2a5);
    routed_diagnostic_vector(to, 0x40, false, 0, 0,
                             UINT64_C(0x112345678));
    routed_diagnostic_vector(to, 0x48, false, 0, 0,
                             UINT64_C(0x312345678));
    for (unsigned p = 0; p < G_N_ELEMENTS(banks); p++) {
        routed_diagnostic_vector(to, banks[p] + 0x10, false, 0, 0,
                                 UINT64_C(0x0040000000000000) | (p + 1));
        routed_diagnostic_vector(to, banks[p] + 0x18, false, 0, 0,
                                 0x80 | (p + 1));
    }
    qtest_quit(from);
    qtest_quit(to);
    if (unlink(socket) < 0) {
        g_assert_cmpint(errno, ==, ENOENT);
    }
    g_rmdir(dir);
    g_unlink(image);
    g_unlink(prom);
}

static void routed_set_bool(QTestState *qts, const char *path,
                            const char *property, bool value)
{
    qtest_qmp_assert_success(qts,
        "{'execute':'qom-set','arguments':{'path':%s,'property':%s,"
        "'value':%i}}", path, property, value);
}

static void routed_set_link(QTestState *qts, const char *path,
                            const char *property, const char *value,
                            bool reject)
{
    g_autoptr(QDict) response = qtest_qmp(qts,
        "{'execute':'qom-set','arguments':{'path':%s,'property':%s,"
        "'value':%s}}", path, property, value);

    if (reject) {
        g_assert_true(qdict_haskey(response, "error"));
        g_assert_nonnull(strstr(qdict_get_str(qdict_get_qdict(response,
            "error"), "desc"), "machine network attachments are fixed"));
    } else {
        g_assert_true(qdict_haskey(response, "return"));
    }
}

static void routed_memory_seed(QTestState *qts)
{
    uint8_t bytes[8];

    stq_be_p(bytes, UINT64_C(2) << 32);
    g_assert_true(qtest_memwrite_cpu(qts, 2,
        EXPANSION_LB_LOCAL + 0x600000, bytes, 8));
    for (unsigned cpu = 0; cpu < 4; cpu += 2) {
        stq_be_p(bytes, 0x33);
        g_assert_true(qtest_memwrite_cpu(qts, cpu,
            EXPANSION_LB_LOCAL + 0x780008, bytes, 8));
    }
    stq_be_p(bytes, 5);
    g_assert_true(qtest_memwrite_cpu(qts, 0,
        EXPANSION_LB_LOCAL + 0x681008, bytes, 8));
    stq_be_p(bytes, 3);
    g_assert_true(qtest_memwrite_cpu(qts, 2,
        EXPANSION_LB_LOCAL + 0x681000, bytes, 8));
    stq_be_p(bytes, UINT64_C(0x1122334455667788));
    g_assert_true(qtest_memwrite_cpu(qts, 0, 0x400000, bytes, 8));
}

static void routed_memory_check(QTestState *qts, bool reachable)
{
    uint8_t bytes[8];

    g_assert_true(qtest_memread_cpu(qts, 2, 0x400000, bytes, 8));
    g_assert_cmphex(ldq_be_p(bytes), ==,
                    reachable ? UINT64_C(0x1122334455667788) : 0);
}

static void test_routed_attachment_lock(void)
{
    static const struct {
        const char *path;
        const char *property;
    } links[] = {
        { "/machine/node0/bedrock", "net-cable" },
        { "/machine/node1/bedrock", "net-cable" },
        { "/machine/module3/router", "port1-cable" },
        { "/machine/module3/router", "port8-cable" },
    };
    g_autofree char *prom = expansion_prom();
    g_autofree char *image = expansion_storage_image(16 * 1024 * 1024);
    QTestState *qts = qtest_initf(
        "-M " ROUTED_TOPOLOGY "," STORAGE_BINDING " "
        "-cpu R14000 -smp 4 -m 1G -S -bios %s "
        "-drive if=none,id=cfg,file=%s,format=raw "
        "-nodefaults -display none", prom, image);

    routed_memory_seed(qts);
    routed_memory_check(qts, true);
    for (unsigned i = 0; i < G_N_ELEMENTS(links); i++) {
        g_autofree char *before = qom_get_str(qts, links[i].path,
                                             links[i].property);
        const char *other = g_str_equal(before, "/machine/master-route") ?
            "/machine/slave-route" : "/machine/master-route";
        g_autofree char *after = NULL;

        routed_set_link(qts, links[i].path, links[i].property, before, false);
        routed_set_link(qts, links[i].path, links[i].property, other, true);
        routed_set_link(qts, links[i].path, links[i].property, "",
                        before[0] != '\0');
        after = qom_get_str(qts, links[i].path, links[i].property);
        g_assert_cmpstr(after, ==, before);
    }
    /* Rejected replacement must preserve the original cable notification. */
    for (unsigned i = 0; i < 2; i++) {
        routed_set_bool(qts, "/machine/master-route", "down", true);
        routed_memory_check(qts, false);
        routed_set_bool(qts, "/machine/master-route", "down", false);
        routed_memory_check(qts, true);
    }
    qtest_quit(qts);
    g_unlink(image);
    g_unlink(prom);
}

static void test_routed_standalone_attachment(void)
{
    QTestState *qts = qtest_init(
        "-M none -cpu R10000 -m 256M "
        "-object memory-backend-ram,id=dma,size=2M "
        "-device sgi-bedrock,id=a,revision=2,dma-memory=/objects/dma/dma[0] "
        "-device sgi-sn1-router,id=r "
        "-device sgi-net-cable,id=c,end0=/machine/peripheral/a,"
        "end1=/machine/peripheral/r,end1-index=8 -S");
    static const char *paths[] = {
        "/machine/peripheral/a", "/machine/peripheral/r",
    };
    static const char *properties[] = { "net-cable", "port8-cable" };

    for (unsigned i = 0; i < G_N_ELEMENTS(paths); i++) {
        g_autofree char *value = NULL;

        routed_set_link(qts, paths[i], properties[i],
                        "/machine/peripheral/c", false);
        value = qom_get_str(qts, paths[i], properties[i]);
        g_assert_cmpstr(value, ==, "/machine/peripheral/c");
        routed_set_link(qts, paths[i], properties[i], "", false);
        g_clear_pointer(&value, g_free);
        value = qom_get_str(qts, paths[i], properties[i]);
        g_assert_cmpstr(value, ==, "");
        routed_set_link(qts, paths[i], properties[i],
                        "/machine/peripheral/c", false);
    }
    qtest_quit(qts);
}

static void test_routed_memory_cleanup(const void *data)
{
    unsigned mode = GPOINTER_TO_UINT(data);
    bool tcg = mode & 1;
    bool release_children = mode & 2;
    g_autofree char *prom = expansion_prom();
    g_autofree char *image = expansion_storage_image(16 * 1024 * 1024);
    QTestState *qts;

    if (tcg && !qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        g_unlink(image);
        g_unlink(prom);
        return;
    }
    if (tcg) {
        const uint32_t code[] = {
            0x400a6000, 0x354a0080, 0x408a6000, 0x000000c0,
            0x3c089800, 0x0008403c, 0x3c090040, 0x01094025,
            0x01000008, 0x00000000,
        };
        uint8_t bytes[sizeof(code)];
        int fd = open(prom, O_WRONLY);

        g_assert_cmpint(fd, >=, 0);
        for (unsigned i = 0; i < G_N_ELEMENTS(code); i++) {
            stl_be_p(bytes + 4 * i, code[i]);
        }
        g_assert_cmpint(write(fd, bytes, sizeof(bytes)), ==, sizeof(bytes));
        g_assert_cmpint(close(fd), ==, 0);
    }
    qts = qtest_initf(
        "-M sn-builder-routed-cleanup-test,activate=on,"
        "topology=origin300-numalink-pci-expansion,"
        STORAGE_BINDING " -cpu R14000 -smp 4 -m 1G -S -bios %s "
        "-drive if=none,id=cfg,file=%s,format=raw "
        "-nodefaults -display none %s", prom, image,
        tcg ? "-accel tcg,thread=multi" : "");
    routed_memory_seed(qts);
    routed_memory_check(qts, true);
    if (tcg) {
        const uint32_t loop[] = { 0x3415cafe, 0x1000ffff, 0x00000000 };
        uint8_t bytes[sizeof(loop)];
        gint64 deadline = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;
        uint64_t value = 0;

        for (unsigned i = 0; i < G_N_ELEMENTS(loop); i++) {
            stl_be_p(bytes + 4 * i, loop[i]);
        }
        g_assert_true(qtest_memwrite_cpu(qts, 0, 0x400000, bytes,
                                        sizeof(bytes)));
        qtest_qmp_assert_success(qts, "{'execute':'cont'}");
        do {
            g_autofree char *registers = qtest_hmp(qts, "info registers 2");
            const char *field = strstr(registers, "s5 ");

            g_assert_nonnull(field);
            g_assert_cmpint(sscanf(field + 3, "%" SCNx64, &value), ==, 1);
            if (value == 0xcafe) {
                break;
            }
            g_usleep(1000);
        } while (g_get_monotonic_time() < deadline);
        g_assert_cmphex(value, ==, 0xcafe);
    }
    if (release_children) {
        static const char *children[] = {
            "master-route", "slave-route", "expansion-cable", "router",
        };

        for (unsigned i = 0; i < G_N_ELEMENTS(children); i++) {
            g_autofree char *type = NULL;

            qtest_qmp_assert_success(qts,
                "{'execute':'qom-set','arguments':{'path':'/machine',"
                "'property':'release-child','value':%s}}", children[i]);
            type = qom_child_type(qts, i == 3 ?
                                  "/machine/module3" : "/machine", children[i]);
            g_assert_null(type);
        }
    }
    /* Let node unrealize stop live threads rather than issuing QMP stop. */
    routed_set_bool(qts, "/machine/node0", "realized", false);
    routed_set_bool(qts, "/machine/node0", "realized", false);
    routed_set_bool(qts, "/machine/node1", "realized", false);
    qtest_qmp_assert_success(qts, "{'execute':'query-status'}");
    qtest_quit(qts);
    g_unlink(image);
    g_unlink(prom);
}

static void test_routed_partial_memory_cleanup(void)
{
    QTestState *qts = qtest_init(
        "-M sn-builder-bedrock-nasid-test,activate=on -cpu R14000 "
        "-smp 2 -nodefaults -display none");
    uint64_t value;

    routed_set_bool(qts, "/machine", "stop-partial-mappings", true);
    g_assert_true(nasid_test_cpu_readq(qts, 0, NASID_TEST_BOARD_ID_LOCAL,
                                      &value));
    g_assert_cmphex(value, ==, NASID_TEST_BOARD_ID_VALUE);
    routed_set_bool(qts, "/machine/node0", "realized", false);
    routed_set_bool(qts, "/machine/node1", "realized", false);
    qtest_quit(qts);
}

static uint64_t routed_uart_read(void *opaque, uint64_t offset)
{
    return expansion_vector(opaque, 0x240 + offset, false, 0);
}

static void routed_uart_write(void *opaque, uint64_t offset, uint64_t value)
{
    expansion_vector(opaque, 0x240 + offset, true, value);
}

static bool routed_reject_lifecycle_event(QTestState *qts, const char *name,
                                         QDict *event, void *opaque)
{
    g_assert_cmpstr(name, !=, "RESET");
    g_assert_cmpstr(name, !=, "SHUTDOWN");
    g_assert_cmpstr(name, !=, "STOP");
    g_assert_cmpstr(name, !=, "RESUME");
    return false;
}

static void routed_compute_sentinels(QTestState *qts, bool seed)
{
    const uint64_t address = EXPANSION_LB_LOCAL + 0x6813f8;

    for (unsigned node = 0; node < 2; node++) {
        uint8_t bytes[8];
        const uint64_t value = 3 + node;
        g_autofree char *path = g_strdup_printf("/machine/node%u/l1", node);
        g_autofree char *display = qom_get_str(qts, path, "display-line-2");

        if (seed) {
            stq_be_p(bytes, value);
            g_assert_true(qtest_memwrite_cpu(qts, node * 2, address,
                                             bytes, sizeof(bytes)));
        }
        g_assert_true(qtest_memread_cpu(qts, node * 2, address,
                                        bytes, sizeof(bytes)));
        g_assert_cmphex(ldq_be_p(bytes), ==, value);
        g_assert_cmpuint(qom_get_uint(qts, path, "debug-switches"), ==, 0x123);
        g_assert_cmpstr(display, ==, "Powered Up");
    }
}

static void routed_lifecycle_refusals(QTestState *qts, const SGIL1TestIO *io)
{
    static const uint16_t commands[] = {
        0x1002, 0x1003, 0x100b, 0x100c, 0x2001,
        0x2005, 0x2006, 0x2007, 0x2008,
    };
    uint8_t registration[13] = { 0x13 }, reply[32];
    const uint64_t scratch = UINT64_C(0x123456789abcdef0);

    qtest_qmp_set_event_callback(qts, routed_reject_lifecycle_event, NULL);
    expansion_vector(qts, 0x100, true, scratch);
    routed_compute_sentinels(qts, true);
    stl_be_p(registration + 1, (0x54u << 12) | 6);
    stw_be_p(registration + 5, 0x1007);
    registration[7] = 1;
    registration[8] = 0;
    stl_be_p(registration + 9, 8);
    sgi_l1_test_send_io(io, registration, sizeof(registration), false);
    g_assert_cmpuint(sgi_l1_test_receive_io(io, reply, sizeof(reply)),
                         ==, 6);
    g_assert_cmphex(ldl_be_p(reply + 1), ==, 0);
    for (unsigned i = 0; i < G_N_ELEMENTS(commands); i++) {
        uint8_t request[8] = { 0x13 };
        const uint8_t expected[] = { 0x33, 0xff, 0xff, 0xff, 0x9b, 0 };
        g_autoptr(QDict) status = NULL;

        stl_be_p(request + 1, (0x54u << 12) | 6);
        stw_be_p(request + 5, commands[i]);
        sgi_l1_test_send_io(io, request, sizeof(request), false);
        g_assert_cmpuint(sgi_l1_test_receive_io(io, reply, sizeof(reply)),
                         ==, 6);
        g_assert_cmpmem(reply, 6, expected, sizeof(expected));
        g_assert_cmpuint(qom_get_uint(qts, "/machine/module3/l1",
                                      "event-subchannel"), ==, 8);
        g_assert_cmphex(expansion_vector(qts, 0x100, false, 0), ==, scratch);
        routed_compute_sentinels(qts, false);
        stw_be_p(request + 5, 0x000e);
        sgi_l1_test_send_io(io, request, sizeof(request), false);
        g_assert_cmpuint(sgi_l1_test_receive_io(io, reply, sizeof(reply)),
                         ==, 11);
        g_assert_cmphex(reply[10], ==, 0);
        status = qtest_qmp(qts, "{'execute':'query-status'}");
        g_assert_true(qdict_haskey(status, "return"));
        g_assert_false(qdict_get_bool(qdict_get_qdict(status, "return"),
                                      "running"));
    }
    /* Reboot only the router L1 through the same vector UART. */
    stw_be_p(registration + 5, 0x4002);
    registration[7] = 0;
    sgi_l1_test_send_io(io, registration, 8, false);
    g_assert_cmpuint(sgi_l1_test_receive_io(io, reply, sizeof(reply)), ==, 6);
    g_assert_cmphex(ldl_be_p(reply + 1), ==, 0);
    g_assert_cmphex(expansion_vector(qts, 0x100, false, 0), ==, scratch);
    routed_compute_sentinels(qts, false);
}

static void test_routed_composer(const void *data)
{
    static const char *paths[] = {
        "/machine/module2/l1", "/machine/node0/l1",
        "/machine/module3/l1", "/machine/node1/l1",
    };
    static const unsigned bays[] = { 3, 1, 20, 2 };
    static const char *serials[] = { "EXP", "BASE-A", "ROUTER", "BASE-B" };
    bool targeted = GPOINTER_TO_INT(data);
    g_autofree char *prom = expansion_prom();
    g_autofree char *image = expansion_storage_image(16 * 1024 * 1024);
    const char *options = targeted ?
        ",controller-brick-serial.0=0=EXP,controller-brick-serial.1=1=BASE-A,"
        "controller-brick-serial.2=2=ROUTER,"
        "controller-brick-serial.3=3=BASE-B" :
        "";
    QTestState *qts = qtest_initf(
        "-M " ROUTED_TOPOLOGY "," STORAGE_BINDING "%s "
        "-cpu R14000 -smp 4 -m 1G -S -bios %s "
        "-global sgi-l1.debug-switches=0x123 "
        "-drive if=none,id=cfg,file=%s,format=raw "
        "-device sgi-bridge-dma-test,id=routed-pci,"
        "bus=expansion0-u1-head-e.0,addr=1 "
        "-nodefaults -display none %s", options, prom, image,
        targeted ? "-global sgi-l1.brick-serial=GLOBAL" : "");
    SGIL1TestIO io = { qts, routed_uart_read, routed_uart_write };
    uint8_t request[8] = { 0x13 }, reply[32];
    g_autofree char *type = qom_child_type(qts, "/machine/module3", "router");
    g_autofree char *peer = qom_get_str(qts, "/machine/module3/l1", "peer");
    uint32_t coordinate, raw;
    g_autofree char *name = NULL;

    g_assert_cmpstr(type, ==, "sgi-sn1-router");
    g_assert_cmpstr(peer, ==, "");
    for (unsigned i = 0; i < G_N_ELEMENTS(paths); i++) {
        g_autofree char *serial = qom_get_str(qts, paths[i], "brick-serial");
        g_autofree char *synthetic = g_strdup_printf("EMUM%02u", i);
        g_assert_cmpstr(serial, ==, targeted ? serials[i] : synthetic);
        g_assert_cmpuint(qom_get_uint(qts, paths[i], "bay"), ==, bays[i]);
    }
    stl_be_p(request + 1, (0x54u << 12) | 6);
    stw_be_p(request + 5, 3);
    sgi_l1_test_send_io(&io, request, sizeof(request), false);
    g_assert_cmpuint(sgi_l1_test_receive_io(&io, reply, sizeof(reply)), ==, 16);
    g_assert_cmphex(reply[0], ==, 0x33);
    g_assert_cmphex(ldl_be_p(reply + 1), ==, 0);
    coordinate = ldl_be_p(reply + 7);
    raw = ldl_be_p(reply + 12);
    g_assert_cmphex(coordinate, ==, 0x54);
    g_assert_cmphex(raw, ==, 0x52);
    name = g_strdup_printf("%03u%c%02u", coordinate >> 6,
                           g_ascii_tolower(raw), coordinate & 0x3f);
    g_assert_cmpstr(name, ==, "001r20");
    /* The same display letter cannot substitute for the selected raw type. */
    g_assert_cmpint(g_ascii_tolower(0x72), ==, g_ascii_tolower(raw));
    g_assert_cmphex(0x72, !=, raw);
    routed_lifecycle_refusals(qts, &io);
    qtest_quit(qts);
    g_unlink(image);
    g_unlink(prom);
}

static void test_routed_compute_dma(void)
{
    const uint64_t base = SPACE_IO + (UINT64_C(2) << 33) + (0xfULL << 24);
    const uint64_t bar = base + 0x600000;
    const uint64_t target = 0x8000;
    g_autofree char *prom = expansion_prom();
    g_autofree char *image = expansion_storage_image(16 * 1024 * 1024);
    QTestState *qts = qtest_initf(
        "-M " ROUTED_TOPOLOGY "," STORAGE_BINDING " "
        "-cpu R14000 -smp 4 -m 1G -S -bios %s "
        "-drive if=none,id=cfg,file=%s,format=raw "
        "-device sgi-bridge-dma-test,bus=node1-head-f.0,addr=2 "
        "-global sgi-bedrock.device-mask-reset=0xf9ffffffffffffff "
        "-nodefaults -display none", prom, image);
    uint8_t bytes[8], expected[8], untouched[8];

    for (unsigned cpu = 0; cpu <= 2; cpu += 2) {
        stq_be_p(bytes, 0x33);
        g_assert_true(qtest_memwrite_cpu(qts, cpu,
            EXPANSION_LB_LOCAL + 0x780008, bytes, sizeof(bytes)));
    }
    /* Static placement one becomes NASID two; DMA still names node zero. */
    stq_be_p(bytes, UINT64_C(2) << 32);
    g_assert_true(qtest_memwrite_cpu(qts, 2,
        EXPANSION_LB_LOCAL + EXPANSION_LB_REVISION, bytes, sizeof(bytes)));
    qtest_writeq(qts, EXPANSION_LB_LOCAL + 0x681010, 5);
    stq_be_p(bytes, 3);
    g_assert_true(qtest_memwrite_cpu(qts, 2,
        EXPANSION_LB_LOCAL + 0x681000, bytes, sizeof(bytes)));
    expansion_card_write(qts, base + 0x24,
        (expansion_card_read(qts, base + 0x24, 4) & ~15U) | 0xf, 4);
    expansion_card_write(qts, base + 0x22010, CARD_MMIO + 0x200000, 4);
    expansion_card_write(qts, base + 0x22004, PCI_COMMAND_MEMORY_MASTER, 4);
    expansion_card_write(qts, base + 0x214, 0x81012, 4);
    expansion_card_write(qts, base + 0x84, 0xa00000, 4);
    memset(untouched, 0xcc, sizeof(untouched));
    for (unsigned cpu = 0; cpu <= 2; cpu += 2) {
        g_assert_true(qtest_memwrite_cpu(qts, cpu,
            ((uint64_t)cpu << 33) + target, untouched, sizeof(untouched)));
        g_assert_true(qtest_memwrite_cpu(qts, cpu,
            ((uint64_t)cpu << 33) + target + 0x200,
            untouched, sizeof(untouched)));
    }
    expansion_card_write(qts, bar + DMA_REG_ADDRESS, 0x80008000, 4);
    expansion_card_write(qts, bar + DMA_REG_LENGTH, sizeof(bytes), 4);
    expansion_card_write(qts, bar + DMA_REG_SEED, 0x51, 4);
    g_assert_cmphex(expansion_card_read(qts, bar + DMA_REG_ADDRESS, 4),
                    ==, 0x80008000);
    g_assert_cmpuint(expansion_card_read(qts, bar + DMA_REG_LENGTH, 4),
                     ==, sizeof(bytes));
    expansion_card_write(qts, bar + DMA_REG_GO, 1, 4);
    g_assert_true(qtest_memread_cpu(qts, 0, target, bytes, sizeof(bytes)));
    g_assert_cmpmem(bytes, sizeof(bytes), untouched, sizeof(untouched));
    /* Source permission alone must not bypass the destination device mask. */
    stq_be_p(bytes, UINT64_C(1) << 58);
    g_assert_true(qtest_memwrite_cpu(qts, 2,
        EXPANSION_LB_LOCAL + 0x400120, bytes, sizeof(bytes)));
    expansion_card_write(qts, bar + DMA_REG_GO, 1, 4);
    g_assert_true(qtest_memread_cpu(qts, 0, target, bytes, sizeof(bytes)));
    g_assert_cmpmem(bytes, sizeof(bytes), untouched, sizeof(untouched));
    /* Permit requester two while the other PCI requester stays denied. */
    stq_be_p(bytes, UINT64_C(1) << 58);
    g_assert_true(qtest_memwrite_cpu(qts, 0,
        EXPANSION_LB_LOCAL + 0x400120, bytes, sizeof(bytes)));
    expansion_card_write(qts, bar + DMA_REG_GO, 1, 4);
    for (unsigned i = 0; i < sizeof(expected); i++) {
        expected[i] = 0x51 + i;
    }
    g_assert_true(qtest_memread_cpu(qts, 0, target, bytes, sizeof(bytes)));
    g_test_message("DMA destination first byte 0x%02x, expected 0x%02x",
                   bytes[0], expected[0]);
    g_assert_cmpmem(bytes, sizeof(bytes), expected, sizeof(expected));
    expansion_card_write(qts, bar + DMA_REG_SOURCE, 0x80008000, 4);
    expansion_card_write(qts, bar + DMA_REG_ADDRESS, 0x80008200, 4);
    expansion_card_write(qts, bar + DMA_REG_GO, 2, 4);
    g_assert_true(qtest_memread_cpu(qts, 0, target + 0x200,
                                   bytes, sizeof(bytes)));
    g_assert_cmpmem(bytes, sizeof(bytes), expected, sizeof(expected));
    for (unsigned offset = 0; offset <= 0x200; offset += 0x200) {
        g_assert_true(qtest_memread_cpu(qts, 2,
            (UINT64_C(2) << 33) + target + offset, bytes, sizeof(bytes)));
        g_assert_cmpmem(bytes, sizeof(bytes), untouched, sizeof(untouched));
    }
    g_assert_true(qtest_memwrite_cpu(qts, 0, target + 0x400,
                                    untouched, sizeof(untouched)));
    expansion_card_write(qts, bar + DMA_REG_ADDRESS, 0x80008400, 4);
    /* Deny the launching widget at each II, then allow it without widget E. */
    for (unsigned cpu = 0; cpu <= 2; cpu += 2) {
        stq_be_p(bytes, UINT64_MAX & ~(UINT64_C(1) << 15));
        g_assert_true(qtest_memwrite_cpu(qts, cpu,
            EXPANSION_LB_LOCAL + 0x400118, bytes, sizeof(bytes)));
        expansion_card_write(qts, bar + DMA_REG_GO, 1, 4);
        expansion_card_write(qts, bar + DMA_REG_GO, 2, 4);
        g_assert_true(qtest_memread_cpu(qts, 0, target + 0x400,
                                       bytes, sizeof(bytes)));
        g_assert_cmpmem(bytes, sizeof(bytes), untouched, sizeof(untouched));
        stq_be_p(bytes, UINT64_MAX & ~(UINT64_C(1) << 14));
        g_assert_true(qtest_memwrite_cpu(qts, cpu,
            EXPANSION_LB_LOCAL + 0x400118, bytes, sizeof(bytes)));
    }
    expansion_card_write(qts, bar + DMA_REG_GO, 2, 4);
    g_assert_true(qtest_memread_cpu(qts, 0, target + 0x400,
                                   bytes, sizeof(bytes)));
    g_assert_cmpmem(bytes, sizeof(bytes), expected, sizeof(expected));
    g_assert_true(qtest_memwrite_cpu(qts, 0, target + 0x400,
                                    untouched, sizeof(untouched)));
    /* A wrong turn must refuse both directions rather than use placement. */
    stq_be_p(bytes, 0);
    g_assert_true(qtest_memwrite_cpu(qts, 2,
        EXPANSION_LB_LOCAL + 0x681000, bytes, sizeof(bytes)));
    expansion_card_write(qts, bar + DMA_REG_SEED, 0x81, 4);
    expansion_card_write(qts, bar + DMA_REG_GO, 1, 4);
    expansion_card_write(qts, bar + DMA_REG_GO, 2, 4);
    g_assert_true(qtest_memread_cpu(qts, 0, target + 0x400,
                                   bytes, sizeof(bytes)));
    g_assert_cmpmem(bytes, sizeof(bytes), untouched, sizeof(untouched));
    qtest_quit(qts);
    g_unlink(image);
    g_unlink(prom);
}

static void test_compute_md_special_windows(const void *data)
{
    bool routed = GPOINTER_TO_INT(data);
    g_autofree char *prom = expansion_prom();
    g_autofree char *image = routed ?
        expansion_storage_image(16 * 1024 * 1024) : NULL;
    g_autofree char *drive = routed ? g_strdup_printf(
        "-drive if=none,id=cfg,file=%s,format=raw", image) : g_strdup("");
    QTestState *qts = qtest_initf(
        "-M %s -cpu R14000 -smp %u -m %s -S -bios %s %s "
        "-nodefaults -display none", routed ?
        ROUTED_TOPOLOGY "," STORAGE_BINDING : "origin300",
        routed ? 4 : 2, routed ? "1G" : "512M", prom, drive);
    uint8_t bytes[8];
    const uint64_t directory = UINT64_C(0x101c7800408);
    const uint64_t ecc = UINT64_C(0x10140000006);
    const uint64_t scrub = UINT64_C(0x10100000006);
    const uint64_t fetchop = UINT64_C(0x30000040000);
    uint64_t value;

    /* The density-probe carrier must reach the existing directory decoder. */
    stq_be_p(bytes, UINT64_C(0x599a599a599a599a));
    g_assert_true(qtest_memwrite_cpu(qts, 0, directory, bytes, sizeof(bytes)));
    g_assert_true(nasid_test_cpu_readq(qts, 0, directory, &value));
    qtest_writeq(qts, EXPANSION_LB_LOCAL + 0x780008,
                 0x33);
    stw_be_p(bytes, 0xa55a);
    g_assert_true(qtest_memwrite_cpu(qts, 0, ecc, bytes, 2));
    g_assert_true(qtest_memread_cpu(qts, 0, ecc, bytes, 2));
    g_assert_cmphex(lduw_be_p(bytes), ==, 0xa55a);
    g_assert_true(qtest_memread_cpu(qts, 0, scrub, bytes, 2));
    g_assert_cmphex(lduw_be_p(bytes), ==, 0xa55a);

    stq_be_p(bytes, 3);
    g_assert_true(qtest_memwrite_cpu(qts, 0, 0x40000, bytes, 8));
    g_assert_true(qtest_memread_cpu(qts, 0, fetchop + 8, bytes, 8));
    g_assert_cmphex(ldq_be_p(bytes), ==, 3);
    g_assert_true(qtest_memread_cpu(qts, 0, fetchop, bytes, 8));
    g_assert_cmphex(ldq_be_p(bytes), ==, 4);
    g_assert_false(nasid_test_cpu_readq(qts, 0, fetchop + 0x20, &value));
    qtest_quit(qts);
    if (image) {
        g_unlink(image);
    }
    g_unlink(prom);
}

static void test_routed_cpu_ecc_store(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    g_autofree char *prom = NULL;
    g_autofree char *storage = expansion_storage_image(16 * 1024 * 1024);
    QTestState *qts;
    int fd;
    int64_t deadline;
    const uint32_t code[] = {
        0x400c6000, /* mfc0 t4, Status */
        0x358c0080, /* ori t4, t4, KX */
        0x240dfffb, /* addiu t5, zero, ~ERL */
        0x018d6024, /* and t4, t4, t5 */
        0x408c6000, /* mtc0 t4, Status */
        0x000000c0,
        0x3c089000, /* t0 = XKPHYS ECC carrier */
        0x0008403c,
        0x34090001,
        0x0009483c,
        0x3c0a4000,
        0x012a4825,
        0x01094025,
        0x34091111, /* t1 = full source register 0x1111222233334444 */
        0x00094c38,
        0x35292222,
        0x00094c38,
        0x35293333,
        0x00094c38,
        0x35294444,
        0xa5090006, /* sh t1, 6(t0) */
        0xa5090004, /* sh t1, 4(t0) */
        0xa5090002, /* sh t1, 2(t0) */
        0xa5090000, /* sh t1, 0(t0) */
        0x3c089600, /* t0 = uncached memory completion flag */
        0x0008403c,
        0x34090001,
        0xfd090108, /* sd t1, 0x108(t0) */
        0x1000ffff,
        0x00000000,
    };

    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }
    stl_be_p(image, 0x100000ff);
    for (unsigned offset = 0x200; offset <= 0x380; offset += 0x80) {
        stl_be_p(image + offset, 0x1000ffff);
    }
    for (unsigned i = 0; i < G_N_ELEMENTS(code); i++) {
        stl_be_p(image + 0x400 + i * 4, code[i]);
    }
    fd = g_file_open_tmp("sn-builder-routed-ecc-XXXXXX.bin", &prom, &error);
    g_assert_no_error(error);
    g_assert_cmpint(write(fd, image, PROM_SIZE), ==, PROM_SIZE);
    g_assert_cmpint(close(fd), ==, 0);
    qts = qtest_initf("-M " ROUTED_TOPOLOGY "," STORAGE_BINDING " "
        "-cpu R14000 -smp 4 -m 1G -bios %s -S "
        "-drive if=none,id=cfg,file=%s,format=raw "
        "-accel tcg,thread=single -nodefaults -display none", prom, storage);
    for (unsigned cpu = 0; cpu < 4; cpu += 2) {
        uint8_t config[8];
        uint64_t value;

        stq_be_p(config, 0x33);
        g_assert_true(qtest_memwrite_cpu(qts, cpu,
            EXPANSION_LB_LOCAL + 0x780008, config, sizeof(config)));
        g_assert_true(nasid_test_cpu_readq(qts, cpu,
            EXPANSION_LB_LOCAL + 0x780008, &value));
        g_assert_cmphex(value, ==, 0x33);
    }
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    deadline = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;
    while (!qtest_readq(qts, 0x108) &&
           g_get_monotonic_time() < deadline) {
        g_usleep(1000);
    }
    qtest_qmp_assert_success(qts, "{'execute':'stop'}");
    if (qtest_readq(qts, 0x108) != 1) {
        g_autofree char *registers = qtest_hmp(qts, "info registers");

        g_test_message("Synthetic ECC CPU registers: %s", registers);
    }
    g_assert_cmphex(qtest_readq(qts, 0x108), ==, 1);
    g_assert_cmphex(qtest_readw(qts, UINT64_C(0x10140000000)), ==, 0x3333);
    g_assert_cmphex(qtest_readw(qts, UINT64_C(0x10140000002)), ==, 0x2222);
    g_assert_cmphex(qtest_readw(qts, UINT64_C(0x10140000004)), ==, 0x1111);
    g_assert_cmphex(qtest_readw(qts, UINT64_C(0x10140000006)), ==, 0x4444);
    qtest_quit(qts);
    g_unlink(storage);
    g_unlink(prom);
}

/*
 * A compute node's own I/O must reach its own memory, cabled expansion or
 * not. A card behind node 0's XBridge head F writes through the direct
 * window to RAM. Once the expansion carries its own NASID the node's I/O
 * requests take the numbered fabric view, which is not a processor and so
 * is not bounded by the node's processor count.
 */
static void test_expansion_compute_dma(const void *data)
{
    bool expansion = GPOINTER_TO_INT(data);
    const uint64_t base = SPACE_IO + (0xfULL << 24);
    const uint64_t bar = base + 0x600000;
    const uint64_t target = 0x8000;
    g_autofree char *prom = expansion_prom();
    g_autofree char *image = expansion ?
        expansion_storage_image(16 * 1024 * 1024) : NULL;
    g_autofree char *drive = expansion ? g_strdup_printf(
        "-drive if=none,id=cfg,file=%s,format=raw,readonly=off", image) :
        g_strdup("");
    QTestState *qts = qtest_initf(
        "-M origin300%s -cpu R14000 -smp 2 -m 512M -S %s -bios %s "
        "-device sgi-bridge-dma-test,bus=head-f.0,addr=2 "
        "-nodefaults -display none", expansion ? ",topology="
        "origin300-pci-expansion," STORAGE_BINDING :
        "", drive, prom);
    uint8_t bytes[8], expected[8], untouched[8];

    if (expansion) {
        expansion_vector(qts, EXPANSION_LB_REVISION, true, UINT64_C(1) << 32);
    }
    stq_be_p(bytes, 0x33);
    g_assert_true(qtest_memwrite_cpu(qts, 0, EXPANSION_LB_LOCAL + 0x780008,
                                     bytes, sizeof(bytes)));
    expansion_card_write(qts, base + 0x24,
        (expansion_card_read(qts, base + 0x24, 4) & ~15U) | 0xf, 4);
    expansion_card_write(qts, base + 0x22010, CARD_MMIO + 0x200000, 4);
    expansion_card_write(qts, base + 0x22004, PCI_COMMAND_MEMORY_MASTER, 4);
    expansion_card_write(qts, base + 0x214, 0x81012, 4);
    /* The direct window lands at node 0's Hub, on the XBridge host port. */
    expansion_card_write(qts, base + 0x84, 0xa00000, 4);
    memset(untouched, 0xcc, sizeof(untouched));
    g_assert_true(qtest_memwrite_cpu(qts, 0, target, untouched,
                                     sizeof(untouched)));
    expansion_card_write(qts, bar + DMA_REG_ADDRESS, 0x80008000, 4);
    expansion_card_write(qts, bar + DMA_REG_LENGTH, sizeof(bytes), 4);
    expansion_card_write(qts, bar + DMA_REG_SEED, 0x51, 4);
    expansion_card_write(qts, bar + DMA_REG_GO, 1, 4);
    for (unsigned i = 0; i < sizeof(expected); i++) {
        expected[i] = 0x51 + i;
    }
    g_assert_true(qtest_memread_cpu(qts, 0, target, bytes, sizeof(bytes)));
    g_assert_cmpmem(bytes, sizeof(bytes), expected, sizeof(expected));
    /* And back: the card reads what it wrote into a second line. */
    g_assert_true(qtest_memwrite_cpu(qts, 0, target + 0x200, untouched,
                                     sizeof(untouched)));
    expansion_card_write(qts, bar + DMA_REG_SOURCE, 0x80008000, 4);
    expansion_card_write(qts, bar + DMA_REG_ADDRESS, 0x80008200, 4);
    expansion_card_write(qts, bar + DMA_REG_GO, 2, 4);
    g_assert_true(qtest_memread_cpu(qts, 0, target + 0x200, bytes,
                                    sizeof(bytes)));
    g_assert_cmpmem(bytes, sizeof(bytes), expected, sizeof(expected));
    qtest_quit(qts);
    if (image) {
        g_unlink(image);
    }
    g_unlink(prom);
}

static void test_routed_serial_refusals(void)
{
    static const char *options[] = {
        ",controller-brick-serial.0=0=SAME,controller-brick-serial.1=2=SAME",
        "",
    };
    g_autofree char *prom = expansion_prom();
    g_autofree char *image = expansion_storage_image(16 * 1024 * 1024);
    g_autofree char *drive = g_strdup_printf(
        "if=none,id=cfg,file=%s,format=raw", image);

    for (unsigned i = 0; i < G_N_ELEMENTS(options); i++) {
        g_autofree char *machine = g_strdup_printf(
            ROUTED_TOPOLOGY "," STORAGE_BINDING "%s", options[i]);
        const char *args[] = {
            qtest_qemu_binary(NULL), "-M", machine, "-cpu", "R14000",
            "-smp", "4", "-m", "1G", "-bios", prom, "-drive", drive,
            "-global", i ? "sgi-l1.brick-serial=SAME" :
                           "sgi-l1.brick-serial=UNUSED",
            "-nodefaults", "-display", "none", NULL,
        };
        assert_qemu_rejects(args, "share brick serial");
    }
    g_unlink(image);
    g_unlink(prom);
}

static void test_expansion_controller_serial(const void *data)
{
    static const struct {
        const char *options;
        const char *compute;
        const char *expansion;
    } cases[] = {
        { EXPANSION_MACHINE ","
          "controller-brick-serial.0=1=EXP-A~} "
          "-global sgi-l1.brick-serial=COMPUTE-A", "COMPUTE-A", "EXP-A~}" },
        { EXPANSION_MACHINE,
          NULL, NULL },
        { EXPANSION_MACHINE " "
          "-global sgi-l1.brick-serial=SHARED", "SHARED", "SHARED" },
        { EXPANSION_MACHINE ","
          "controller-brick-serial.0=1=SHARED "
          "-global sgi-l1.brick-serial=SHARED", "SHARED", "SHARED" },
        { EXPANSION_MACHINE ","
          "controller-brick-serial.0=1=12345678901234567890123456789012",
          NULL, "12345678901234567890123456789012" },
        { EXPANSION_MACHINE ","
          "controller-brick-serial.0=1=part=serial", NULL, "part=serial" },
    };

    for (unsigned i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_autofree char *prom = expansion_prom();
        g_autofree char *storage = NULL;
        g_autofree char *storage_drive = expansion_storage_drive(&storage);
        QTestState *qts = qtest_initf(
            "%s %s -device sgi-l1-uart,id=serial-expansion,"
            "controller=/machine/module1/l1 -cpu R14000 -smp 2 -m 512M "
            "-bios %s -nodefaults -display none", cases[i].options,
            storage_drive, prom);
        uint8_t reply[131];

        if (cases[i].compute) {
            g_autofree char *serial = qom_get_str(qts, "/machine/node0/l1",
                                                 "brick-serial");

            g_assert_cmpstr(serial, ==, cases[i].compute);
        }
        if (cases[i].expansion) {
            g_autofree char *serial = qom_get_str(qts, "/machine/module1/l1",
                                                 "brick-serial");

            g_assert_cmpstr(serial, ==, cases[i].expansion);
        }
        qtest_sysbus_mmio_map(qts, "/machine/node0/l1-uart", 0,
                              SERIAL_UART_BASE);
        qtest_sysbus_mmio_map(qts, "/machine/peripheral/serial-expansion", 0,
                              SERIAL_UART_BASE + 0x1000);
        expansion_serial_send(qts, 1, 0x0ffff003, 0, 16, "brick slot 2");
        g_assert_cmpuint(sgi_l1_test_receive(qts, SERIAL_UART_BASE + 0x1000,
            reply, sizeof(reply)), >=, 6);
        g_assert_cmphex(ldl_be_p(reply + 1), ==, 0);
        expansion_serial_send(qts, 1, 0x0ffff003, 0, 16, "reboot_l1");
        g_assert_cmpuint(sgi_l1_test_receive(qts, SERIAL_UART_BASE + 0x1000,
            reply, sizeof(reply)), >=, 6);
        g_assert_cmphex(ldl_be_p(reply + 1), ==, 0);
        g_assert_cmpuint(qom_get_uint(qts, "/machine/module1/l1", "bay"),
                         ==, 2);
        for (unsigned issuer = 0; issuer < 2; issuer++) {
            expansion_serial_expect(qts, issuer, 0, 5, cases[i].compute);
            expansion_serial_expect(qts, issuer, 1, 21, cases[i].expansion);
        }
        if (i == 0) {
            QDict *response = qtest_qmp(qts,
                "{'execute':'qom-set','arguments':{'path':'/machine',"
                "'property':'l1-association0-reachable','value':false}}");
            uint8_t expected[] = { 0x25, 0xff, 0xff, 0xff, 0xff,
                                   0, 0, 0, 8 };

            g_assert_true(qdict_haskey(response, "return"));
            qobject_unref(response);
            expansion_serial_send(qts, 0, (1u << 18) | (2u << 12) | 6,
                                  4, 5, NULL);
            g_assert_cmpuint(sgi_l1_test_receive(qts, SERIAL_UART_BASE,
                reply, sizeof(reply)), ==, sizeof(expected));
            g_assert_cmpmem(reply, sizeof(expected),
                            expected, sizeof(expected));
            response = qtest_qmp(qts,
                "{'execute':'qom-set','arguments':{'path':'/machine',"
                "'property':'l1-association0-reachable','value':true}}");
            g_assert_true(qdict_haskey(response, "return"));
            qobject_unref(response);
            expansion_serial_expect(qts, 0, 1, 21, cases[i].expansion);
        }
        qtest_quit(qts);
        g_unlink(prom);
    }
}

static void test_expansion_serial_refusals(const void *data)
{
    static const struct {
        const char *input;
        const char *message;
    } cases[] = {
        { "bad=SER", "expected owner=serial" },
        { "-1=SER", "expected owner=serial" },
        { "4294967296=SER", "expected owner=serial" },
        { "1/0=SER", "expected owner=serial" },
        { "1=", "expected owner=serial" },
        { "2=SER", "not an expansion L1 owner" },
        { "0=SER", "not an expansion L1 owner" },
        { "1=SER,controller-brick-serial.1=01=OTHER",
          "duplicate controller input" },
        { "1=SER,controller-brick-serial.1=1=SER",
          "duplicate controller input" },
        { "1=123456789012345678901234567890123", "exceeds 32 bytes" },
    };

    char *machines[G_N_ELEMENTS(cases)];
    g_autofree char *drive = g_strdup_printf(
        "if=none,id=cfg,file=%s,format=raw,file.locking=off",
        shared_blank_file(16 * 1024 * 1024));
    const char *argvs[G_N_ELEMENTS(cases) + 1][14];
    RejectSpec specs[G_N_ELEMENTS(cases) + 1];

    for (unsigned i = 0; i < G_N_ELEMENTS(cases); i++) {
        machines[i] = g_strdup_printf(
            STORAGE_TOPOLOGY "," STORAGE_BINDING
            ",controller-brick-serial.0=%s", cases[i].input);
        argvs[i][0] = qtest_qemu_binary(NULL);
        argvs[i][1] = "-M";
        argvs[i][2] = machines[i];
        argvs[i][3] = "-drive";
        argvs[i][4] = drive;
        argvs[i][5] = "-cpu";
        argvs[i][6] = "R14000";
        argvs[i][7] = "-smp";
        argvs[i][8] = "2";
        argvs[i][9] = "-m";
        argvs[i][10] = "512M";
        argvs[i][11] = "-display";
        argvs[i][12] = "none";
        argvs[i][13] = NULL;
        specs[i].args = argvs[i];
        specs[i].message = cases[i].message;
        specs[i].label = cases[i].input;
    }
    argvs[G_N_ELEMENTS(cases)][0] = qtest_qemu_binary(NULL);
    argvs[G_N_ELEMENTS(cases)][1] = "-M";
    argvs[G_N_ELEMENTS(cases)][2] = "origin300,controller-brick-serial.0=1=SER";
    argvs[G_N_ELEMENTS(cases)][3] = "-cpu";
    argvs[G_N_ELEMENTS(cases)][4] = "R14000";
    argvs[G_N_ELEMENTS(cases)][5] = "-smp";
    argvs[G_N_ELEMENTS(cases)][6] = "2";
    argvs[G_N_ELEMENTS(cases)][7] = "-m";
    argvs[G_N_ELEMENTS(cases)][8] = "512M";
    argvs[G_N_ELEMENTS(cases)][9] = "-display";
    argvs[G_N_ELEMENTS(cases)][10] = "none";
    argvs[G_N_ELEMENTS(cases)][11] = NULL;
    specs[G_N_ELEMENTS(cases)].args = argvs[G_N_ELEMENTS(cases)];
    specs[G_N_ELEMENTS(cases)].message = "not an expansion L1 owner";
    specs[G_N_ELEMENTS(cases)].label = "origin300";
    assert_qemu_rejects_batch(specs, G_N_ELEMENTS(cases) + 1);
    for (unsigned i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_free(machines[i]);
    }
}

static void test_expansion_controller_refusals(const void *data)
{
    static const struct {
        const char *input;
        const char *message;
    } cases[] = {
        { "controller-board-eeprom.0=0/0=/unused",
          "controller 0 is not an expansion L1 owner" },
        { "controller-board-eeprom.0=1/4=/unused",
          "invalid controller input" },
        { "controller-board-eeprom.0=1/0=", "invalid controller input" },
        { "controller-board-eeprom.0=1/0=/unused,"
          "controller-board-eeprom.1=1/0=/other",
          "duplicate controller input" },
        { "controller-board-eeprom.0=1/0=/unused,"
          "controller-board-eeprom.1=1/1=/unused", "controller inputs reuse" },
        { "controller-board-eeprom.0=1/0=/unused,board-eeprom.0=/unused",
          "expansion record reuses compute input" },
        { "controller-chardev.0=1=missing", "does not exist" },
        { "controller-chardev.0=1/0=missing", "invalid controller input" },
    };
    char *machines[G_N_ELEMENTS(cases)];
    const char *argvs[G_N_ELEMENTS(cases)][8];
    RejectSpec specs[G_N_ELEMENTS(cases)];

    for (unsigned i = 0; i < G_N_ELEMENTS(cases); i++) {
        machines[i] = g_strdup_printf(
            "sn-builder-expansion-test,activate=true,%s", cases[i].input);
        argvs[i][0] = qtest_qemu_binary(NULL);
        argvs[i][1] = "-M";
        argvs[i][2] = machines[i];
        argvs[i][3] = "-cpu";
        argvs[i][4] = "R14000";
        argvs[i][5] = "-display";
        argvs[i][6] = "none";
        argvs[i][7] = NULL;
        specs[i].args = argvs[i];
        specs[i].message = cases[i].message;
        specs[i].label = cases[i].input;
    }
    assert_qemu_rejects_batch(specs, G_N_ELEMENTS(cases));
    for (unsigned i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_free(machines[i]);
    }
}

static void test_expansion_management_migration(const void *data)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *prom = expansion_prom();
    g_autofree char *dir =
        g_dir_make_tmp("expansion-management-XXXXXX", &error);
    g_autofree char *socket = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    QTestState *from = qtest_initf("-M sn-builder-expansion-test,activate=true "
        "-cpu R14000 -bios %s -nodefaults -display none", prom);
    QTestState *to = qtest_initf("-M sn-builder-expansion-test,activate=true "
        "-cpu R14000 -bios %s -nodefaults -display none -incoming defer", prom);
    QDict *reply;

    g_assert_no_error(error);
    qtest_qmp_assert_success(from,
        "{'execute':'qom-set','arguments':{'path':'/machine',"
        "'property':'l1-association0-reachable','value':false}}");
    expansion_vector(from, EXPANSION_LB_REVISION, true, UINT64_C(7) << 32);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    sgi_migrate_stopped(from, uri);
    sgi_wait_migration_status(to, "completed", 30);
    reply = qtest_qmp(to,
        "{'execute':'qom-get','arguments':{'path':'/machine',"
        "'property':'l1-association0-reachable'}}");
    g_assert_false(qdict_get_bool(reply, "return"));
    qobject_unref(reply);
    g_assert_cmphex((expansion_vector(to, EXPANSION_LB_REVISION,
                                     false, 0) >> 32) & 0xff, ==, 7);
    qtest_quit(from);
    qtest_quit(to);
    g_unlink(socket);
    g_rmdir(dir);
    g_unlink(prom);
}

static void expansion_cpu_readq(QTestState *qts, unsigned cpu, uint64_t address,
                                 uint64_t expected)
{
    g_autofree char *command = g_strdup_printf("xp/1gx 0x%" PRIx64, address);
    g_autoptr(QDict) response = qtest_qmp(qts,
        "{'execute':'human-monitor-command','arguments':"
        "{'command-line':%s,'cpu-index':%u}}", command, cpu);
    const char *text = qdict_get_str(response, "return");
    const char *colon = strchr(text, ':');
    uint64_t value;

    g_assert_null(strstr(text, "Cannot access memory"));
    g_assert_nonnull(colon);
    g_assert_cmpint(sscanf(colon + 1, "%" SCNx64, &value), ==, 1);
    g_assert_cmphex(value, ==, expected);
}

static void test_expansion_cpu_board_load(const void *data)
{
    g_autoptr(GError) error = NULL;
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    g_autofree char *path = NULL;
    g_autofree char *storage = NULL;
    g_autofree char *storage_drive = NULL;
    QTestState *qts;
    uint64_t result = 0;
    int fd;
    uint32_t code[] = {
        0x400c6000, /* mfc0 t4, Status */
        0x358c0080, /* ori t4, t4, KX */
        0x408c6000, /* mtc0 t4, Status */
        0x00000000,
        0x3c089000, /* lui t0, 0x9000 */
        0x0008403c, /* dsll32 t0, t0, 0 */
        0x34090002, /* ori t1, zero, 2 */
        0x00094c38, /* dsll t1, t1, 16 */
        0x35293400, /* ori t1, t1, 0x3400 */
        0x00094c38, /* dsll t1, t1, 16 */
        0x01094025, /* or t0, t0, t1 */
        0xdd0a0000, /* ld t2, 0(t0) */
        0x3c089200, /* lui t0, 0x9200 */
        0x0008403c, /* dsll32 t0, t0, 0 */
        0x3c090100, /* lui t1, 0x0100 */
        0x01094025, /* or t0, t0, t1 */
        0xfd0a0108, /* sd t2, PI_RT_COMPARE_A(t0) */
        0x1000ffff, /* beq zero, zero, self */
        0x00000000,
    };

    /* The controller latch reads the expansion controller's synthetic bay 2. */
    uint64_t expected = data ? 0x42 : 0xc000;

    if (data) {
        code[8] = 0x35293500; /* ori t1, t1, 0x3500 */
        code[11] = 0x950a0000; /* lhu t2, 0(t0) */
    }
    if (!qtest_has_accel("tcg")) {
        g_test_skip("TCG is unavailable");
        return;
    }
    stl_be_p(image, 0x100000ff);
    for (unsigned offset = 0x200; offset <= 0x380; offset += 0x80) {
        stl_be_p(image + offset, 0x1000ffff);
    }
    for (unsigned i = 0; i < G_N_ELEMENTS(code); i++) {
        stl_be_p(image + 0x400 + i * 4, code[i]);
    }
    fd = g_file_open_tmp("expansion-cpu-load-XXXXXX.bin", &path, &error);
    g_assert_no_error(error);
    g_assert_cmpint(write(fd, image, PROM_SIZE), ==, PROM_SIZE);
    g_assert_cmpint(close(fd), ==, 0);
    storage_drive = expansion_storage_drive(&storage);
    qts = qtest_initf(
        EXPANSION_MACHINE " %s "
        "-cpu R14000 -bios %s -accel tcg,thread=multi -no-shutdown -S",
        storage_drive, path);
    expansion_vector(qts, EXPANSION_LB_REVISION, true, UINT64_C(1) << 32);
    qtest_qmp_assert_success(qts, "{'execute':'cont'}");
    for (unsigned tries = 0; tries < 1000; tries++) {
        result = qtest_readq(qts, EXPANSION_LB_LOCAL + 0x108);
        if (result) {
            break;
        }
        g_usleep(1000);
    }
    qtest_qmp_assert_success(qts, "{'execute':'stop'}");
    if (result != expected) {
        g_autofree char *registers = qtest_hmp(qts, "info registers");

        g_test_message("CPU registers: %s", registers);
    }
    g_assert_cmphex(result, ==, expected);
    qtest_quit(qts);
    g_unlink(path);
}

static void test_expansion_physical_board_lookup(const void *data)
{
    g_autofree char *prom = expansion_prom();

    for (unsigned compute_number = 0; compute_number < 2; compute_number++) {
        unsigned peer_number = compute_number ^ 1;
        g_autofree char *storage = NULL;
        g_autofree char *storage_drive = expansion_storage_drive(&storage);
        QTestState *qts = qtest_initf(
            EXPANSION_MACHINE " %s "
            "-cpu R14000 -bios %s -nodefaults -display none", storage_drive,
            prom);
        uint64_t compute_identity = qtest_readq(qts, UINT64_C(0x10014000000));
        uint64_t compute_revision = qtest_readq(qts, EXPANSION_LB_LOCAL +
                                               EXPANSION_LB_REVISION);
        uint64_t peer_revision = expansion_vector(qts, EXPANSION_LB_REVISION,
                                                  false, 0);
        uint64_t physical = ((uint64_t)peer_number << 33) + 0x34000000;

        g_assert_cmphex((compute_revision >> 32) & 0xff, ==, 0);
        g_assert_cmphex((peer_revision >> 32) & 0xff, ==, 0);
        g_assert_cmphex(compute_identity, !=, 0);
        if (compute_number) {
            qtest_writeq(qts, EXPANSION_LB_LOCAL + EXPANSION_LB_REVISION,
                         compute_revision | (UINT64_C(1) << 32));
        } else {
            expansion_vector(qts, EXPANSION_LB_REVISION, true,
                             peer_revision | (UINT64_C(1) << 32));
        }
        g_assert_cmphex((qtest_readq(qts, EXPANSION_LB_LOCAL +
                                    EXPANSION_LB_REVISION) >> 32) & 0xff,
                        ==, compute_number);
        g_assert_cmphex((expansion_vector(qts, EXPANSION_LB_REVISION,
                                         false, 0) >> 32) & 0xff,
                        ==, peer_number);
        g_assert_cmphex(qtest_readq(qts, UINT64_C(0x10014000000)),
                        ==, compute_identity);
        g_assert_cmphex(qtest_readq(qts, physical), ==, 0xc000);
        expansion_cpu_readq(qts, 0, physical, 0xc000);
        expansion_cpu_readq(qts, 1, physical, 0xc000);
        expansion_cpu_readq(qts, 0, UINT64_C(0x10000000000) + physical,
                             0xc000);
        {
            g_autofree char *command = g_strdup_printf(
                "xp/1hx 0x%" PRIx64,
                UINT64_C(0x10000000000) + physical + 0x1000000);
            g_autofree char *reply = qtest_hmp(qts, "%s", command);

            g_assert_null(strstr(reply, "Cannot access memory"));
            /* The expansion controller has synthetic bay 2 here. */
            g_assert_nonnull(strstr(reply, "0x0042"));
            g_free(command);
            command = g_strdup_printf("xp/1wx 0x%" PRIx64,
                                       UINT64_C(0x10000000000) + physical);
            g_free(reply);
            reply = qtest_hmp(qts, "%s", command);
            g_assert_nonnull(strstr(reply, "Cannot access memory"));
        }
        qtest_quit(qts);
    }
    g_unlink(prom);
}

/* The explicitly selected controller assigns its own board on startup. */
static void test_expansion_controller_startup(const void *data)
{
    g_autofree char *prom = expansion_prom();
    g_autofree char *storage = NULL;
    g_autofree char *storage_drive = expansion_storage_drive(&storage);
    QTestState *qts = qtest_initf(
        EXPANSION_MACHINE " %s "
        "-cpu R14000 -bios %s -nodefaults -display none", storage_drive,
        prom);
    uint64_t peer_revision = expansion_vector(qts, EXPANSION_LB_REVISION,
                                              false, 0);

    /* The completed bytes carry the expansion controller's bay, 2. */
    expansion_vector(qts, EXPANSION_LB_REVISION, true,
                     peer_revision | (UINT64_C(1) << 32));
    g_assert_cmphex(qtest_readw(qts, UINT64_C(0x235000000)), ==, 0x42);
    qtest_qmp_assert_success(qts, "{ 'execute': 'system_reset' }");
    expansion_vector(qts, EXPANSION_LB_REVISION, true,
                     peer_revision | (UINT64_C(1) << 32));
    g_assert_cmphex(qtest_readw(qts, UINT64_C(0x235000000)), ==, 0x42);
    qtest_quit(qts);
    g_unlink(prom);
}

/* The attached identity must name the same owner through concrete routing. */
static void test_expansion_controller_locations(void)
{
    g_autofree char *prom = expansion_prom();
    g_autofree char *image = expansion_storage_image(16 * 1024 * 1024);
    const uint64_t uart = NASID_TEST_HUB_LOCAL_REGISTERS + 0x80;
    const uint32_t destinations[] = { 0x00041006, 0x4ffff006, 0x00042006 };
    const uint32_t coordinates[] = { 0x41, 0x42, 0x42 };
    const uint32_t types[] = { 0x34, 0x25, 0x25 };
    QTestState *qts = qtest_initf(
        "-M origin300,topology="
        "origin300-pci-expansion," STORAGE_BINDING
        " -cpu R14000 -bios %s -nodefaults -display none "
        "-drive if=none,id=cfg,file=%s,format=raw,readonly=off", prom, image);

    for (unsigned i = 0; i < G_N_ELEMENTS(destinations); i++) {
        uint8_t request[8] = { 0x10 }, reply[32];
        uint8_t expected[16] = { 0x30, 0, 0, 0, 0, 2 };

        stl_be_p(request + 1, destinations[i]);
        stw_be_p(request + 5, 3);
        stl_be_p(expected + 7, coordinates[i]);
        stl_be_p(expected + 12, types[i]);
        sgi_l1_test_send(qts, uart, request, sizeof(request), false);
        g_assert_cmpuint(sgi_l1_test_receive(qts, uart, reply, sizeof(reply)),
                         ==, sizeof(expected));
        g_test_message("destination 0x%08x: coordinates 0x%x, type 0x%x",
                       destinations[i], ldl_be_p(reply + 7),
                       ldl_be_p(reply + 12));
        g_assert_cmpmem(reply, sizeof(expected), expected, sizeof(expected));
    }
    expansion_vector(qts, EXPANSION_LB_REVISION, true, UINT64_C(1) << 32);
    g_assert_cmphex(qtest_readw(qts, UINT64_C(0x235000000)), ==, 0x42);
    qtest_qmp_assert_success(qts, "{ 'execute': 'system_reset' }");
    expansion_vector(qts, EXPANSION_LB_REVISION, true, UINT64_C(1) << 32);
    g_assert_cmphex(qtest_readw(qts, UINT64_C(0x235000000)), ==, 0x42);
    qtest_quit(qts);
    qts = qtest_initf("-M origin300 -cpu R14000 -bios %s "
                      "-nodefaults -display none", prom);
    {
        uint8_t request[] = { 0x10, 0, 4, 0x10, 6, 0, 3, 0 };
        uint8_t expected[] = { 0x30, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0x41,
                               0, 0, 0, 0, 0x34 };
        uint8_t reply[32];

        sgi_l1_test_send(qts, uart, request, sizeof(request), false);
        g_assert_cmpuint(sgi_l1_test_receive(qts, uart, reply, sizeof(reply)),
                         ==, sizeof(expected));
        g_assert_cmpmem(reply, sizeof(expected), expected, sizeof(expected));
    }
    qtest_quit(qts);
    g_unlink(image);
    g_unlink(prom);
}

static void test_expansion_management_mismatch(const void *data)
{
    const char *option = data;
    g_autoptr(GError) error = NULL;
    g_autofree char *prom = expansion_prom();
    g_autofree char *dir =
        g_dir_make_tmp("expansion-mismatch-XXXXXX", &error);
    g_autofree char *socket = g_build_filename(dir, "migration.sock", NULL);
    g_autofree char *uri = g_strdup_printf("unix:%s", socket);
    QTestState *from = qtest_initf("-M sn-builder-expansion-test,activate=true "
        "-cpu R14000 -bios %s -nodefaults -display none", prom);
    QTestState *to = qtest_initf(
        "-M sn-builder-expansion-test,activate=true,%s "
        "-cpu R14000 -bios %s -nodefaults -display none -incoming defer",
        option, prom);

    g_assert_no_error(error);
    qtest_set_expected_status(to, EXIT_FAILURE);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    qtest_wait_qemu(to);
    qtest_quit(to);
    qtest_quit(from);
    g_unlink(socket);
    g_rmdir(dir);
    g_unlink(prom);
}

static void test_expansion_builder(const void *data)
{
    g_autoptr(GError) error = NULL;
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    g_autofree char *path = NULL;
    g_autofree char *storage = NULL;
    g_autofree char *storage_drive = data ?
        expansion_storage_drive(&storage) : g_strdup("");
    QTestState *qts;
    int fd = g_file_open_tmp("sn-builder-expansion-prom-XXXXXX.bin", &path,
                             &error);

    g_assert_no_error(error);
    g_assert_cmpint(write(fd, image, PROM_SIZE), ==, PROM_SIZE);
    g_assert_cmpint(close(fd), ==, 0);
    qts = qtest_initf("-M %s %s -cpu R14000 -bios %s "
                      "-nodefaults -display none", data ? (const char *)data :
                      "sn-builder-expansion-test,activate=true", storage_drive,
                      path);
    g_assert_cmpuint(qom_get_uint(qts, "/machine/module1/assembly",
                                 "placement"), ==, 1);
    g_assert_cmpuint(qom_get_uint(qts, "/machine/module1/assembly/bic/lb",
                                 "node-number"), ==, 0);
    {
        uint64_t compute = qtest_readq(qts, EXPANSION_LB_LOCAL +
                                      EXPANSION_LB_REVISION);
        uint64_t peer = expansion_vector(qts, EXPANSION_LB_REVISION, false, 0);
        uint64_t assigned = (peer & ~(UINT64_C(0xff) << 32)) |
                            (UINT64_C(7) << 32);

        g_assert_cmphex((compute >> 32) & 0xff, ==, 0);
        g_assert_cmphex((peer >> 32) & 0xff, ==, 0);
        expansion_vector(qts, EXPANSION_LB_REVISION, true, assigned);
        g_assert_cmphex((expansion_vector(qts, EXPANSION_LB_REVISION,
                                         false, 0) >> 32) & 0xff, ==, 7);
        g_assert_cmphex(qtest_readq(qts, EXPANSION_LB_LOCAL +
                                   EXPANSION_LB_REVISION), ==, compute);
        g_assert_cmphex(qtest_readq(qts, SPACE_IO + (UINT64_C(7) << 33) +
                                   0x01800000 + EXPANSION_LB_REVISION),
                        ==, assigned);
        g_assert_cmphex(qtest_readq(qts, UINT64_C(0x30034000000) +
                                   (UINT64_C(7) << 33)),
                        ==, data ? 0xc000 : UINT64_C(0x123400000000c000));
    }
    qtest_qmp_assert_success(qts,
        "{'execute':'qom-set','arguments':{'path':'/machine',"
        "'property':'l1-association0-reachable','value':false}}");
    qtest_qmp_assert_success(qts, "{'execute':'system_reset'}");
    qtest_qmp_eventwait(qts, "RESET");
    {
        QDict *reply = qtest_qmp(qts,
            "{'execute':'qom-get','arguments':{'path':'/machine',"
            "'property':'l1-association0-reachable'}}");

        g_assert_true(qdict_get_bool(reply, "return"));
        qobject_unref(reply);
    }
    g_assert_cmphex((expansion_vector(qts, EXPANSION_LB_REVISION,
                                     false, 0) >> 32) & 0xff, ==, 0);
    qtest_quit(qts);
    g_unlink(path);
}

static void test_explicit_l1_peers(const void *data)
{
    const char *fault = data;
    g_autoptr(GError) error = NULL;
    g_autofree uint8_t *image = g_malloc0(0x100000);
    g_autofree char *path = NULL;
    int fd = g_file_open_tmp("sn-builder-peer-prom-XXXXXX", &path, &error);

    g_assert_no_error(error);
    g_assert_cmpint(write(fd, image, 0x100000), ==, 0x100000);
    g_assert_cmpint(close(fd), ==, 0);
    QTestState *qts = qtest_initf(
        "-M sn-builder-bedrock-test,activate=on,construction-fault=%s "
        "-cpu R14000 -smp 2,sockets=2,cores=1,threads=1 -m 128 -bios %s -nodefaults -display none",
        fault, path);
    g_autofree char *peer = qom_get_str(qts, "/machine/node0/l1", "peer");

    g_assert_cmpstr(peer, ==, !strcmp(fault, "l1-peer-cable-only") ?
                   "" : "/machine/node1/l1");
    qtest_quit(qts);
    g_unlink(path);
}

static void test_invalid_l1_peers(const void *data)
{
    const char *fault = data;
    g_autofree char *machine = g_strdup_printf(
        "sn-builder-bedrock-test,activate=on,construction-fault=%s", fault);
    const char *args[] = {
        qtest_qemu_binary(NULL), "-M", machine,
        "-cpu", "R14000", "-smp", "2,sockets=2,cores=1,threads=1",
        "-m", "128", "-bios", "/dev/null", "-nodefaults",
        "-display", "none", NULL
    };

    assert_qemu_rejects(args, "invalid L1 peer");
}

/*
 * A catalogue record the SN1 builder cannot build yet is refused by name
 * before anything is created, not built as something else.
 */
typedef struct UnbuiltRecordCase {
    const char *fault;
    const char *message;
} UnbuiltRecordCase;

static const UnbuiltRecordCase unbuilt_record_cases[] = {
    { "unbuilt-no-flash", "node 'n1' has no boot flash" },
    { "unbuilt-brick-type",
      "module 'module-n1' names L1 brick type 'C'; brick types from the "
      "catalogue are not built yet" },
};

static void test_unbuilt_record_refused(const void *data)
{
    const UnbuiltRecordCase *c = data;
    g_autofree char *machine = g_strdup_printf(
        "sn-builder-bedrock-test,activate=on,construction-fault=%s",
        c->fault);
    const char *args[] = {
        qtest_qemu_binary(NULL), "-M", machine,
        "-cpu", "R14000", "-smp", "2,sockets=2,cores=1,threads=1",
        "-m", "128", "-bios", "/dev/null", "-nodefaults",
        "-display", "none", NULL
    };

    assert_qemu_rejects(args, c->message);
}

/*
 * The C-brick fixture (sn-builder-fault-test.c): two IP35 nodes and an
 * I-brick module whose XBridge an XIO cable joins to c0's II.
 */
#define CBRICK_IO_SPACE UINT64_C(0x20000000000)
#define CBRICK_WIDGET(w) (CBRICK_IO_SPACE + ((uint64_t)(w) << 24))
#define CBRICK_XBRIDGE "/machine/module2/xbridge"

static char *cbrick_blank_prom(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree uint8_t *image = g_malloc0(0x100000);
    char *path = NULL;
    int fd = g_file_open_tmp("sn-builder-cbrick-prom-XXXXXX", &path, &error);

    g_assert_no_error(error);
    g_assert_cmpint(write(fd, image, 0x100000), ==, 0x100000);
    g_assert_cmpint(close(fd), ==, 0);
    return path;
}

static QTestState *cbrick_start(const char *fault, const char *prom,
                                const char *extra)
{
    return qtest_initf("-M sn-builder-bedrock-test,construction-fault=%s "
                       "-cpu R14000 -smp 2,sockets=2,cores=1,threads=1 "
                       "-m 128 -bios %s -nodefaults -display none %s",
                       fault, prom, extra);
}

static bool cbrick_bedrock_links(QTestState *qts, const char *node,
                                 unsigned int widget)
{
    g_autofree char *bedrock = g_strdup_printf("/machine/%s/bedrock", node);
    g_autofree char *property = g_strdup_printf("widget-%u", widget);
    g_autofree char *target = qom_get_str(qts, bedrock, property);

    return target[0] != '\0';
}

/*
 * The I-brick's XBridge is built in the I-brick's module, not on either
 * C-brick node, and keeps the host port its cable gives it and its
 * module's bus prefix. c0's Bedrock decodes the chip at that port and
 * nothing at the other Crosstown2 port; c1, with no cable, decodes none.
 */
static void test_cbrick_xbridge_in_its_brick(const void *data)
{
    unsigned int host_port = GPOINTER_TO_UINT(data);
    unsigned int other_port = host_port == 0xa ? 0xb : 0xa;
    g_autofree char *prom = cbrick_blank_prom();
    g_autofree char *fault = g_strdup_printf("cbrick-port-%c",
                                             host_port == 0xa ? 'a' : 'b');
    QTestState *qts = cbrick_start(fault, prom, "");
    g_autofree char *chip = qom_child_type(qts, "/machine/module2",
                                           "xbridge");
    g_autofree char *c0_child = qom_child_type(qts, "/machine/node0",
                                               "xbridge");
    g_autofree char *c1_child = qom_child_type(qts, "/machine/node1",
                                               "xbridge");
    g_autofree char *linked = qom_get_str(qts, "/machine/node0", "xbridge");
    g_autofree char *prefix = qom_get_str(qts, CBRICK_XBRIDGE, "bus-prefix");
    uint32_t identity = 0;

    g_assert_cmpstr(chip, ==, "sgi-xbridge");
    g_assert_null(c0_child);
    g_assert_null(c1_child);
    g_assert_cmpstr(linked, ==, CBRICK_XBRIDGE);
    g_assert_cmpuint(qom_get_uint(qts, CBRICK_XBRIDGE, "host-port"), ==,
                     host_port);
    g_assert_cmpuint(qom_get_uint(qts, CBRICK_XBRIDGE, "xio-port"), ==,
                     other_port);
    g_assert_cmpstr(prefix, ==, "ibrick-");

    g_assert_true(cbrick_bedrock_links(qts, "node0", host_port));
    g_assert_false(cbrick_bedrock_links(qts, "node0", other_port));
    g_assert_true(cbrick_bedrock_links(qts, "node0", 14));
    g_assert_true(cbrick_bedrock_links(qts, "node0", 15));
    for (unsigned int widget = 0; widget < 16; widget++) {
        g_assert_false(cbrick_bedrock_links(qts, "node1", widget));
    }

    /* The crossbar's own identity, seen through c0 at the cabled port. */
    g_assert_true(nasid_test_cpu_readl(qts, 0, CBRICK_WIDGET(host_port) + 4,
                                       &identity));
    g_assert_cmphex((identity >> 12) & 0xffff, ==, 0xd000);
    g_assert_cmpuint(identity >> 28, ==, 2);
    g_assert_cmpuint(identity & 1, ==, 1);
    /* Its PCI heads, through the attachments c0 hosts. */
    g_assert_true(nasid_test_cpu_readl(qts, 0, CBRICK_WIDGET(15) + 4,
                                       &identity));
    g_assert_cmphex((identity >> 12) & 0xffff, ==, 0xd002);
    g_assert_false(nasid_test_cpu_readl(qts, 0, CBRICK_WIDGET(other_port) + 4,
                                        &identity));
    /* c1's II has nothing cabled, so the same reads fault there. */
    g_assert_false(nasid_test_cpu_readl(qts, 1, CBRICK_WIDGET(host_port) + 4,
                                        &identity));
    g_assert_false(nasid_test_cpu_readl(qts, 1, CBRICK_WIDGET(15) + 4,
                                        &identity));
    qtest_quit(qts);
    g_unlink(prom);
}

#define CBRICK_CONFIG(widget, device) \
    (CBRICK_WIDGET(widget) + 0x20000 + ((uint64_t)(device) << 12))

/*
 * The IO7's functions answer at head F devices 4, 5 and 6 with the
 * identities the I-brick inventories print, from an sgi-baseio under the
 * I-brick's module. Nothing else is fitted on either head.
 */
static void test_cbrick_io7_head_f(void)
{
    static const uint32_t head_f[8] = {
        UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX,
        0x000310a9, 0x580211c1, 0x8009104c, UINT32_MAX,
    };
    g_autofree char *prom = cbrick_blank_prom();
    QTestState *qts = cbrick_start("cbrick-io7", prom, "");
    g_autofree char *io7 = qom_child_type(qts, "/machine/module2", "io7");
    g_autofree char *on_node = qom_child_type(qts, "/machine/node0", "baseio");

    g_assert_cmpstr(io7, ==, "sgi-baseio");
    g_assert_null(on_node);
    for (unsigned int device = 0; device < 8; device++) {
        g_assert_cmphex(qtest_readl(qts, CBRICK_CONFIG(15, device)), ==,
                        head_f[device]);
        g_assert_cmphex(qtest_readl(qts, CBRICK_CONFIG(14, device)), ==,
                        UINT32_MAX);
    }
    /* No subsystem register: 0x2c repeats the 0x0c word. */
    qtest_writel(qts, CBRICK_CONFIG(15, 4) + 0x0c, 0x2800);
    g_assert_cmphex(qtest_readl(qts, CBRICK_CONFIG(15, 4) + 0x2c), ==,
                    0x2800);
    qtest_quit(qts);
    g_unlink(prom);
}

/* Head state on the I-brick's XBridge and IO7 survives a save and restore. */
static void test_cbrick_save_restore(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *prom = cbrick_blank_prom();
    g_autofree char *dir = g_dir_make_tmp("sn-builder-cbrick-migrate-XXXXXX",
                                          &error);
    g_autofree char *socket = NULL;
    g_autofree char *uri = NULL;
    /* Head F's interrupt enable, the low word of its doubleword. */
    const uint64_t enable = CBRICK_WIDGET(15) + 0x10c;
    QTestState *from, *to;

    g_assert_no_error(error);
    socket = g_build_filename(dir, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    from = cbrick_start("cbrick-io7", prom, "-S");
    to = cbrick_start("cbrick-io7", prom, "-S -incoming defer");

    qtest_writel(from, enable, 0x30);
    g_assert_cmphex(qtest_readl(from, enable), ==, 0x30);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    sgi_wait_migration_status(from, "completed", 30);
    sgi_wait_migration_status(to, "completed", 30);
    g_assert_cmphex(qtest_readl(to, enable), ==, 0x30);

    qtest_quit(to);
    qtest_quit(from);
    g_unlink(socket);
    g_unlink(prom);
    g_rmdir(dir);
}

/*
 * An XIO board cabled to a port of an I/O brick's XBridge: port 8, a
 * Crosstalk port as an X-brick slot uses, or port B, the I-brick's free
 * Crosstown2 port. The board is built in its own module and joined to
 * that port by one XIO link; c0, the chip's host, reaches its widget
 * there, and c1 reaches nothing.
 */
static void test_cbrick_board_on_crossbar_port(const void *data)
{
    unsigned int port = GPOINTER_TO_UINT(data);
    const char *module = port == 8 ? "/machine/module2" : "/machine/module3";
    const char *board = port == 8 ? "xbrick-board" : "port-b-board";
    g_autofree char *prom = cbrick_blank_prom();
    g_autofree char *fault = g_strdup_printf("cbrick-board-port-%s",
                                             port == 8 ? "8" : "b");
    QTestState *qts = cbrick_start(fault, prom, "");
    g_autofree char *type = qom_child_type(qts, module, board);
    uint32_t identity = 0;

    g_assert_cmpstr(type, ==, "sgi-pci-carrier");
    g_assert_true(cbrick_bedrock_links(qts, "node0", 0xa));
    g_assert_true(cbrick_bedrock_links(qts, "node0", port));
    for (unsigned int widget = 0; widget < 16; widget++) {
        g_assert_false(cbrick_bedrock_links(qts, "node1", widget));
    }

    /* The board's Bridge answers c0 at the port its cable meets. */
    g_assert_true(nasid_test_cpu_readl(qts, 0, CBRICK_WIDGET(port) + 4,
                                       &identity));
    g_assert_cmphex((identity >> 12) & 0xffff, ==, 0xc002);
    /* The crossbar itself still answers at its host port. */
    g_assert_true(nasid_test_cpu_readl(qts, 0, CBRICK_WIDGET(0xa) + 4,
                                       &identity));
    g_assert_cmphex((identity >> 12) & 0xffff, ==, 0xd000);
    g_assert_false(nasid_test_cpu_readl(qts, 1, CBRICK_WIDGET(port) + 4,
                                        &identity));
    qtest_quit(qts);
    g_unlink(prom);
}

/*
 * An SN1 router on a topology with no L1 management record: the router
 * is built in its own module beside that module's L1 and the L1's UART,
 * and each C-brick's Bedrock is cabled to its own port of it.
 */
static void test_rbrick_router_without_l1_management(void)
{
    g_autofree char *prom = cbrick_blank_prom();
    QTestState *qts = cbrick_start("cbrick-rbrick", prom, "");
    g_autofree char *router = qom_child_type(qts, "/machine/module2",
                                             "router");
    g_autofree char *l1 = qom_child_type(qts, "/machine/module2", "l1");
    g_autofree char *uart = qom_get_str(qts, "/machine/module2/router",
                                        "l1-uart");

    g_assert_cmpstr(router, ==, "sgi-sn1-router");
    g_assert_cmpstr(l1, ==, "sgi-l1");
    g_assert_cmpstr(uart, ==, "/machine/module2/l1-uart");
    for (unsigned int port = 1; port <= 8; port++) {
        g_autofree char *name = g_strdup_printf("port%u-cable", port);
        g_autofree char *cable = qom_get_str(qts, "/machine/module2/router",
                                             name);

        if (port == 2 || port == 3) {
            g_autofree char *node = g_strdup_printf("/machine/node%u/bedrock",
                                                    port - 2);
            g_autofree char *from_node = qom_get_str(qts, node, "net-cable");
            g_autofree char *expected = g_strdup_printf(
                "/machine/c%u-to-router", port - 2);

            g_assert_cmpstr(cable, ==, expected);
            g_assert_cmpstr(from_node, ==, expected);
        } else {
            g_assert_cmpstr(cable, ==, "");
        }
    }
    qtest_quit(qts);
    g_unlink(prom);
}

/*
 * Node 0 reaches the memory node before the node has a number, as the
 * firmware reaches a peer: through node 0's local block vector engine on
 * route 0 (the sequence sn1-cross-node-test.c uses).
 */
#define MEMORY_NODE_LB_LOCAL (SPACE_IO + UINT64_C(0x01000000))
#define MEMORY_NODE_LB_REVISION UINT64_C(0x600000)
#define MEMORY_NODE_MD_CONFIG UINT64_C(0x780008)
#define MEMORY_NODE_MD_SELECT2 ((UINT64_C(2) << 32) | UINT64_C(0x3300))

static uint64_t memory_node_peer_access(QTestState *qts, uint64_t offset,
                                        bool write, uint64_t data)
{
    uint64_t status;

    (void)qtest_readq(qts, MEMORY_NODE_LB_LOCAL + 0x60c038);
    qtest_writeq(qts, MEMORY_NODE_LB_LOCAL + 0x60c008, 0);
    qtest_writeq(qts, MEMORY_NODE_LB_LOCAL + 0x60c010, data);
    qtest_writeq(qts, MEMORY_NODE_LB_LOCAL + 0x60c000,
                 (offset & UINT64_C(0xfffff8)) | (UINT64_C(0x1c8) << 40) |
                 (write ? 1 : 0));
    status = qtest_readq(qts, MEMORY_NODE_LB_LOCAL + 0x60c020);
    g_assert_cmphex(status >> 63, ==, 1);
    return qtest_readq(qts, MEMORY_NODE_LB_LOCAL + 0x60c030);
}

/*
 * A memory node: c1 has memory and no processor. It realizes with none,
 * so query-cpus-fast lists only c0's. Once c0 has configured c1's
 * memory unit and given it node number 1 over the cable, c0 reads and
 * writes c1's memory, which lands in c1's share of the machine's RAM.
 */
static void test_memory_node_serves_node0(void)
{
    g_autofree char *prom = cbrick_blank_prom();
    g_autofree char *ram = create_sized_temp_file(
        "sn-builder-memory-node-ram-XXXXXX", 128 * MiB);
    g_autofree char *extra = g_strdup_printf(
        "-object memory-backend-file,id=memory,mem-path=%s,size=128M,"
        "share=on", ram);
    QTestState *qts = qtest_initf(
        "%s -M sn-builder-bedrock-test,construction-fault=cbrick-memory-node,"
        "memory-backend=memory -cpu R14000 -smp 1 -m 128 -bios %s "
        "-nodefaults -display none -S", extra, prom);
    g_autoptr(QDict) response = qtest_qmp(qts,
        "{ 'execute': 'query-cpus-fast' }");
    QList *cpus = qdict_get_qlist(response, "return");
    QDict *cpu = qobject_to(QDict, qlist_peek(cpus));
    const uint64_t node1 = UINT64_C(1) << NASID_TEST_NODE_ADDRESS_SHIFT;
    const uint64_t probe = 0x1000;
    const uint64_t value = UINT64_C(0x0123456789abcdef);
    uint64_t revision;
    uint8_t backing[8];
    int fd;

    g_assert_cmpuint(qlist_size(cpus), ==, 1);
    g_assert_true(g_str_has_prefix(qdict_get_str(cpu, "qom-path"),
                                   "/machine/node0/"));
    g_assert_cmpuint(qom_get_uint(qts, "/machine/node1", "nr-cpus"), ==, 0);

    qtest_writeq(qts, MEMORY_NODE_LB_LOCAL + MEMORY_NODE_MD_CONFIG,
                 MEMORY_NODE_MD_SELECT2);
    memory_node_peer_access(qts, MEMORY_NODE_MD_CONFIG, true,
                            MEMORY_NODE_MD_SELECT2);
    revision = memory_node_peer_access(qts, MEMORY_NODE_LB_REVISION, false, 0);
    memory_node_peer_access(qts, MEMORY_NODE_LB_REVISION, true,
                            (revision & ~(UINT64_C(0xff) << 32)) |
                            (UINT64_C(1) << 32));

    ip53_memory_writeq_cpu(qts, 0, node1 + probe, value);
    g_assert_cmphex(ip53_memory_readq_cpu(qts, 0, node1 + probe), ==, value);
    g_assert_cmphex(ip53_memory_readq_cpu(qts, 0, probe), !=, value);
    qtest_quit(qts);

    fd = open(ram, O_RDONLY);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(pread(fd, backing, sizeof(backing), 64 * MiB + probe), ==,
                    sizeof(backing));
    g_assert_cmpint(close(fd), ==, 0);
    g_assert_cmphex(ldq_be_p(backing), ==, value);
    g_unlink(ram);
    g_unlink(prom);
}

/*
 * The master marks a node with no processor by setting bit 38 of its
 * scratch 1 (hub offset 0x608008) over the vector engine, and the node
 * answers with nothing executing on it (established, PROM).
 */
#define MEMORY_NODE_LB_SCRATCH1 UINT64_C(0x608008)
#define MEMORY_NODE_HEADLESS_BIT (UINT64_C(1) << 38)

static QTestState *memory_node_start(const char *prom)
{
    return qtest_initf(
        "-M sn-builder-bedrock-test,construction-fault=cbrick-memory-node "
        "-cpu R14000 -smp 1 -m 128 -bios %s -nodefaults -display none -S",
        prom);
}

static void test_memory_node_scratch1_marked(void)
{
    g_autofree char *prom = cbrick_blank_prom();
    QTestState *qts = memory_node_start(prom);
    uint64_t scratch;

    g_assert_cmpuint(qom_get_uint(qts, "/machine/node1", "nr-cpus"), ==, 0);
    scratch = memory_node_peer_access(qts, MEMORY_NODE_LB_SCRATCH1, false, 0);
    g_assert_cmphex(scratch & MEMORY_NODE_HEADLESS_BIT, ==, 0);
    memory_node_peer_access(qts, MEMORY_NODE_LB_SCRATCH1, true,
                            scratch | MEMORY_NODE_HEADLESS_BIT);
    g_assert_cmphex(memory_node_peer_access(qts, MEMORY_NODE_LB_SCRATCH1,
                                            false, 0), ==,
                    scratch | MEMORY_NODE_HEADLESS_BIT);
    qtest_quit(qts);
    g_unlink(prom);
}

/*
 * Failing the one vector read of the memory node's scratch 1 leaves the
 * reply invalid, which is what the firmware reports as an inaccessible
 * headless hub, and leaves the node's other registers reachable.
 */
static void test_memory_node_scratch1_read_fails(void)
{
    g_autofree char *prom = cbrick_blank_prom();
    QTestState *qts = memory_node_start(prom);
    uint64_t revision;

    qtest_qmp_assert_success(qts,
        "{'execute':'qom-set','arguments':{'path':'/machine/node1/bedrock',"
        "'property':'x-test-refuse-vector-read','value':%" PRIu64 "}}",
        MEMORY_NODE_LB_SCRATCH1);
    (void)qtest_readq(qts, MEMORY_NODE_LB_LOCAL + 0x60c038);
    qtest_writeq(qts, MEMORY_NODE_LB_LOCAL + 0x60c008, 0);
    qtest_writeq(qts, MEMORY_NODE_LB_LOCAL + 0x60c000,
                 MEMORY_NODE_LB_SCRATCH1 | (UINT64_C(0x1c8) << 40));
    g_assert_cmphex(qtest_readq(qts, MEMORY_NODE_LB_LOCAL + 0x60c020) >> 63,
                    ==, 0);
    /* The write still lands and every other register still answers. */
    memory_node_peer_access(qts, MEMORY_NODE_LB_SCRATCH1, true,
                            MEMORY_NODE_HEADLESS_BIT);
    revision = memory_node_peer_access(qts, MEMORY_NODE_LB_REVISION, false, 0);
    g_assert_cmpuint(revision & 0xffff, !=, 0xffff);
    qtest_quit(qts);
    g_unlink(prom);
}

/* A node's L1 UART in its processors' Hub-local register window. */
#define MODULE_L1_UART (NASID_TEST_HUB_LOCAL_REGISTERS + 0x80)

typedef struct ModuleL1Uart {
    QTestState *qts;
    unsigned int cpu;
} ModuleL1Uart;

static uint64_t module_l1_uart_read(void *opaque, uint64_t offset)
{
    ModuleL1Uart *uart = opaque;

    return ip53_memory_readq_cpu(uart->qts, uart->cpu,
                                 MODULE_L1_UART + offset);
}

static void module_l1_uart_write(void *opaque, uint64_t offset,
                                 uint64_t value)
{
    ModuleL1Uart *uart = opaque;

    ip53_memory_writeq_cpu(uart->qts, uart->cpu, MODULE_L1_UART + offset,
                           value);
}

/* c1's L1 reply to the brick-type request, through c1's own processor. */
static size_t module_l1_brick_type(const char *fault, uint8_t *reply,
                                   size_t capacity, char **serial)
{
    static const uint8_t request[] = { 0x10, 0, 4, 0x10, 6, 0, 3, 0 };
    g_autofree char *prom = cbrick_blank_prom();
    QTestState *qts = cbrick_start(fault, prom, "-S");
    ModuleL1Uart uart = { qts, 1 };
    SGIL1TestIO io = { &uart, module_l1_uart_read, module_l1_uart_write };
    g_autofree char *owner = g_strcmp0(fault, "cbrick-l1-module") ?
        g_strdup("/machine/node1/l1") : g_strdup("/machine/module1/l1");
    size_t length;

    *serial = qom_get_str(qts, owner, "brick-serial");
    sgi_l1_test_send_io(&io, request, sizeof(request), false);
    length = sgi_l1_test_receive_io(&io, reply, capacity);
    qtest_quit(qts);
    g_unlink(prom);
    return length;
}

/*
 * A module-owned L1 for one node is built once as /machine/module<M>/l1
 * and linked into the node, which creates none of its own. It answers
 * the brick-type request through that node exactly as the node's own L1
 * does, and carries the same serial.
 */
static void test_module_owned_l1_for_one_node(void)
{
    g_autofree char *prom = cbrick_blank_prom();
    QTestState *qts = cbrick_start("cbrick-l1-module", prom, "-S");
    g_autofree char *in_module = qom_child_type(qts, "/machine/module1",
                                                "l1");
    g_autofree char *on_node = qom_child_type(qts, "/machine/node1", "l1");
    g_autofree char *linked = qom_get_str(qts, "/machine/node1", "l1");
    g_autofree char *c0_l1 = qom_child_type(qts, "/machine/node0", "l1");
    g_autofree char *node_serial = NULL;
    g_autofree char *module_serial = NULL;
    uint8_t node_reply[32], module_reply[32];
    size_t node_length, module_length;

    g_assert_cmpstr(in_module, ==, "sgi-l1");
    g_assert_null(on_node);
    g_assert_cmpstr(linked, ==, "/machine/module1/l1");
    g_assert_cmpstr(c0_l1, ==, "sgi-l1");
    qtest_quit(qts);
    g_unlink(prom);

    node_length = module_l1_brick_type("cbrick-l1-node", node_reply,
                                       sizeof(node_reply), &node_serial);
    module_length = module_l1_brick_type("cbrick-l1-module", module_reply,
                                         sizeof(module_reply),
                                         &module_serial);
    g_assert_cmpmem(module_reply, module_length, node_reply, node_length);
    g_assert_cmpstr(module_serial, ==, node_serial);
}

/*
 * The packed rack and bay a C-brick's L1 answers the identity request
 * with, asked through the node's own processor.
 */
static uint32_t cbrick_l1_identity(QTestState *qts, unsigned int cpu)
{
    /* The general request 3, sent to the controller itself. */
    static const uint8_t request[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0, 3, 0 };
    ModuleL1Uart uart = { qts, cpu };
    SGIL1TestIO io = { &uart, module_l1_uart_read, module_l1_uart_write };
    uint8_t reply[32];

    sgi_l1_test_send_io(&io, request, sizeof(request), false);
    g_assert_cmpuint(sgi_l1_test_receive_io(&io, reply, sizeof(reply)), ==,
                     16);
    return ldl_be_p(reply + 7);
}

static void expect_l1_location(QTestState *qts, const char *l1,
                               unsigned int rack, unsigned int bay)
{
    g_assert_cmpuint(qom_get_uint(qts, l1, "rack"), ==, rack);
    g_assert_cmpuint(qom_get_uint(qts, l1, "bay"), ==, bay);
}

/*
 * Two C-bricks at bay 10 in racks 1 and 2: each L1 is built with its
 * module's rack and answers the packed (rack << 6) | bay of its own.
 */
static void test_cbrick_racks_share_a_bay(void)
{
    g_autofree char *prom = cbrick_blank_prom();
    QTestState *qts = cbrick_start("cbrick-racks-same-bay", prom, "-S");

    expect_l1_location(qts, "/machine/node0/l1", 1, 10);
    expect_l1_location(qts, "/machine/node1/l1", 2, 10);
    g_assert_cmphex(cbrick_l1_identity(qts, 0), ==, (1 << 6) | 10);
    g_assert_cmphex(cbrick_l1_identity(qts, 1), ==, (2 << 6) | 10);
    qtest_quit(qts);
    g_unlink(prom);
}

/*
 * A topology that numbers no rack leaves every L1 in rack 1, whatever
 * its bay, and the L1 of a module with no bay at all keeps its default.
 */
static void test_cbrick_without_racks_stay_in_rack_1(void)
{
    g_autofree char *prom = cbrick_blank_prom();
    QTestState *qts = cbrick_start("cbrick-racks-unnumbered", prom, "-S");

    expect_l1_location(qts, "/machine/node0/l1", 1, 10);
    expect_l1_location(qts, "/machine/node1/l1", 1, 11);
    g_assert_cmphex(cbrick_l1_identity(qts, 0), ==, (1 << 6) | 10);
    g_assert_cmphex(cbrick_l1_identity(qts, 1), ==, (1 << 6) | 11);
    qtest_quit(qts);
    qts = cbrick_start("cbrick-l1-node", prom, "-S");
    expect_l1_location(qts, "/machine/node0/l1", 1, 1);
    expect_l1_location(qts, "/machine/node1/l1", 1, 1);
    qtest_quit(qts);
    g_unlink(prom);
}

/* An R-brick's L1 takes its module's rack and bay like a C-brick's. */
static void test_rbrick_l1_takes_its_rack(void)
{
    g_autofree char *prom = cbrick_blank_prom();
    QTestState *qts = cbrick_start("cbrick-racks-router", prom, "-S");

    expect_l1_location(qts, "/machine/node0/l1", 1, 10);
    expect_l1_location(qts, "/machine/node1/l1", 2, 10);
    expect_l1_location(qts, "/machine/module2/l1", 2, 11);
    g_assert_cmphex(cbrick_l1_identity(qts, 0), ==, (1 << 6) | 10);
    g_assert_cmphex(cbrick_l1_identity(qts, 1), ==, (2 << 6) | 10);
    qtest_quit(qts);
    g_unlink(prom);
}

/*
 * An I-brick's and a V-brick's controller take their module's rack and
 * bay; the builder gives both through one function, and the profile alone
 * tells them apart.
 */
static void test_io_brick_l1_takes_its_rack(void)
{
    static const char *const names[] = { "cbrick-racks-ibrick",
                                         "cbrick-racks-vbrick" };
    static const char *const profiles[] = { "ibrick", "vbrick" };
    g_autofree char *prom = cbrick_blank_prom();

    for (unsigned int i = 0; i < G_N_ELEMENTS(names); i++) {
        QTestState *qts = cbrick_start(names[i], prom, "-S");
        g_autofree char *profile = qom_get_str(qts, "/machine/module2/l1",
                                               "brick-type");

        g_assert_cmpstr(profile, ==, profiles[i]);
        expect_l1_location(qts, "/machine/module2/l1", 3, 12);
        qtest_quit(qts);
    }
    g_unlink(prom);
}

/*
 * The Origin 300 PCI expansion's controller takes its module's rack and
 * bay, and one with no rack stays in rack 1.
 */
static void test_expansion_l1_takes_its_rack(void)
{
    g_autofree char *prom = expansion_prom();
    QTestState *qts = qtest_initf("-M sn-builder-expansion-test,"
        "activate=true,located=true -cpu R14000 -bios %s -nodefaults "
        "-display none -S", prom);

    expect_l1_location(qts, "/machine/module1/l1", 3, 12);
    qtest_quit(qts);
    qts = qtest_initf("-M sn-builder-expansion-test,activate=true "
        "-cpu R14000 -bios %s -nodefaults -display none -S", prom);
    expect_l1_location(qts, "/machine/module1/l1", 1, 1);
    qtest_quit(qts);
    g_unlink(prom);
}

/*
 * The R-brick fixtures with four C-bricks: C-brick i on router port i + 2,
 * or, reversed, on port 5 - i. Each node has one processor, cpu i, and
 * banks 2 and 3 fitted.
 */
static QTestState *rbrick_start(const char *fixture, const char *prom)
{
    return qtest_initf("-M sn-builder-bedrock-test,"
                       "construction-fault=cbrick-%s "
                       "-cpu R14000 -smp 4,sockets=4,cores=1,threads=1 "
                       "-m 256 -bios %s -nodefaults -display none",
                       fixture, prom);
}

static unsigned int rbrick_port_of(const char *fixture, unsigned int node)
{
    return strstr(fixture, "reversed") ? 5 - node : node + 2;
}

/*
 * Every port a C-brick may use takes one, by whichever order the
 * fixture cables them, and ports 1, 6, 7 and 8 stay empty.
 */
static void test_rbrick_takes_cbricks_on_ports_2_to_5(const void *data)
{
    const char *fixture = data;
    g_autofree char *prom = cbrick_blank_prom();
    QTestState *qts = rbrick_start(fixture, prom);
    bool cabled[9] = { false };

    for (unsigned int node = 0; node < 4; node++) {
        unsigned int port = rbrick_port_of(fixture, node);
        g_autofree char *name = g_strdup_printf("port%u-cable", port);
        g_autofree char *bedrock = g_strdup_printf("/machine/node%u/bedrock",
                                                   node);
        g_autofree char *expected = g_strdup_printf("/machine/c%u-to-router",
                                                    node);
        g_autofree char *at_router = qom_get_str(qts, "/machine/module4/router",
                                                 name);
        g_autofree char *at_node = qom_get_str(qts, bedrock, "net-cable");

        g_assert_cmpstr(at_router, ==, expected);
        g_assert_cmpstr(at_node, ==, expected);
        cabled[port] = true;
    }
    for (unsigned int port = 1; port <= 8; port++) {
        g_autofree char *name = g_strdup_printf("port%u-cable", port);
        g_autofree char *cable = qom_get_str(qts, "/machine/module4/router",
                                             name);

        g_assert_cmpint(cabled[port], ==, port >= 2 && port <= 5);
        if (!cabled[port]) {
            g_assert_cmpstr(cable, ==, "");
        }
    }
    qtest_quit(qts);
    g_unlink(prom);
}

/*
 * A second router on the first one's port 4: a router may sit on a port
 * a C-brick could use, since only nodes are bound to ports 2 to 5.
 */
static void test_rbrick_router_on_a_cbrick_port(void)
{
    g_autofree char *prom = cbrick_blank_prom();
    QTestState *qts = cbrick_start("cbrick-rbrick-second-router", prom, "");
    g_autofree char *first = qom_get_str(qts, "/machine/module2/router",
                                         "port4-cable");
    g_autofree char *second = qom_get_str(qts, "/machine/module3/router",
                                          "port1-cable");

    g_assert_cmpstr(first, ==, "/machine/router-to-router");
    g_assert_cmpstr(second, ==, "/machine/router-to-router");
    qtest_quit(qts);
    g_unlink(prom);
}

#define RBRICK_NI_LOCAL_ROUTE(n) (UINT64_C(0x681000) + 8 * (n))
#define RBRICK_NODE(n) ((uint64_t)(n) << NASID_TEST_NODE_ADDRESS_SHIFT)
#define RBRICK_PROBE UINT64_C(0x1000)

static uint64_t rbrick_marker(unsigned int node)
{
    return UINT64_C(0x5242000000000000) | node;
}

/*
 * Each C-brick reaches every other C-brick's memory through the router,
 * and nothing else answers for it. Each node configures its own memory
 * unit, takes its own index as its node number and leaves a marker in
 * its memory. For each other node the reader then tries all sixteen
 * values of its network interface's local routing entry for that node:
 * exactly one reaches it, through the router, and returns its marker,
 * and a write by that route lands where the owner reads it. Which value
 * that is follows the model's own router encoding, which no R-brick
 * register contract fixes, so the test does not name it. Moving the
 * C-bricks between ports 2 to 5 changes nothing that it checks. Reads
 * go through the monitor, which reports an address nothing answers; a
 * qtest read returns zeros there instead.
 */
static void test_rbrick_nodes_reach_remote_memory(const void *data)
{
    const char *fixture = data;
    g_autofree char *prom = cbrick_blank_prom();
    QTestState *qts = rbrick_start(fixture, prom);
    g_autoptr(QDict) response = qtest_qmp(qts,
        "{ 'execute': 'query-cpus-fast' }");
    QList *cpus = qdict_get_qlist(response, "return");
    QListEntry *entry;
    unsigned int cpu = 0;

    /* cpu i is node i's processor. */
    g_assert_cmpuint(qlist_size(cpus), ==, 4);
    QLIST_FOREACH_ENTRY(cpus, entry) {
        QDict *record = qobject_to(QDict, qlist_entry_obj(entry));
        g_autofree char *prefix = g_strdup_printf("/machine/node%u/", cpu++);

        g_assert_true(g_str_has_prefix(qdict_get_str(record, "qom-path"),
                                       prefix));
    }
    for (unsigned int node = 0; node < 4; node++) {
        uint64_t revision;

        ip53_memory_writeq_cpu(qts, node, MEMORY_NODE_LB_LOCAL +
                               MEMORY_NODE_MD_CONFIG, MEMORY_NODE_MD_SELECT2);
        revision = ip53_memory_readq_cpu(qts, node, MEMORY_NODE_LB_LOCAL +
                                         MEMORY_NODE_LB_REVISION);
        ip53_memory_writeq_cpu(qts, node, MEMORY_NODE_LB_LOCAL +
                               MEMORY_NODE_LB_REVISION,
                               (revision & ~(UINT64_C(0xff) << 32)) |
                               ((uint64_t)node << 32));
        ip53_memory_writeq_cpu(qts, node, RBRICK_NODE(node) + RBRICK_PROBE,
                               rbrick_marker(node));
    }
    unsigned int senders = g_test_slow() ? 4 : 1;

    for (unsigned int from = 0; from < senders; from++) {
        for (unsigned int to = 0; to < 4; to++) {
            uint64_t route = RBRICK_NI_LOCAL_ROUTE(to);
            uint64_t target = RBRICK_NODE(to) + RBRICK_PROBE;
            unsigned int reached = 0, found = 0;
            uint64_t written = rbrick_marker(to) | ((uint64_t)from << 8);

            if (from == to) {
                continue;
            }
            for (unsigned int value = 0; value < 16; value++) {
                uint64_t read;

                ip53_memory_writeq_cpu(qts, from,
                                       MEMORY_NODE_LB_LOCAL + route, value);
                if (nasid_test_cpu_readq(qts, from, target, &read)) {
                    g_assert_cmphex(read, ==, rbrick_marker(to));
                    reached++;
                    found = value;
                }
            }
            g_assert_cmpuint(reached, ==, 1);
            ip53_memory_writeq_cpu(qts, from, MEMORY_NODE_LB_LOCAL + route,
                                   found);
            ip53_memory_writeq_cpu(qts, from, target + 8, written);
            g_assert_cmphex(ip53_memory_readq_cpu(qts, to, target + 8), ==,
                            written);
            g_test_message("node %u (port %u) reaches node %u (port %u) "
                           "through the router", from,
                           rbrick_port_of(fixture, from), to,
                           rbrick_port_of(fixture, to));
        }
    }
    qtest_quit(qts);
    g_unlink(prom);
}

/* The two IP53 boards of the Cx-brick fixture, one L1 for both. */
static QTestState *cx_l1_start(const char *variant, char **files)
{
    files[0] = create_sized_temp_file("sn-builder-cx-l1-ram-XXXXXX",
                                      48 * MiB);
    files[1] = create_sized_temp_file("sn-builder-cx-l1-prom-XXXXXX",
                                      0x100000);
    files[2] = create_sized_temp_file("sn-builder-cx-l1-data-XXXXXX", 0x800);
    files[3] = create_sized_temp_file("sn-builder-cx-l1-clock-XXXXXX", 16);
    return qtest_initf(
        "-object memory-backend-file,id=memory,mem-path=%s,size=48M,share=on "
        "-M sn-builder-bedrock-test,construction-fault=ip53-cx-l1%s,"
        "memory-backend=memory "
        "-m 48M -smp %s -cpu R14000 -bios %s "
        "-drive if=none,id=sgi-ds1742-data-fixture-io9,file=%s,format=raw "
        "-drive if=none,id=sgi-ds1742-clock-fixture-io9,file=%s,format=raw "
        "-nodefaults -display none -S", files[0], variant,
        strcmp(variant, "-memory") ? "2" : "1", files[1], files[2],
        files[3]);
}

static void cx_l1_stop(QTestState *qts, char **files)
{
    qtest_quit(qts);
    for (unsigned int i = 0; i < 4; i++) {
        g_unlink(files[i]);
        g_free(files[i]);
    }
}

/* 0x000e through @cpu's own node: the position its L1 link answers. */
static uint32_t cx_l1_position(QTestState *qts, unsigned int cpu,
                               unsigned int other)
{
    static const uint8_t request[] = { 0x10, 0x0f, 0xff, 0xf0, 6, 0, 0xe, 0 };
    ModuleL1Uart uart = { qts, cpu };
    SGIL1TestIO io = { &uart, module_l1_uart_read, module_l1_uart_write };
    uint8_t reply[32];

    sgi_l1_test_send_io(&io, request, sizeof(request), false);
    g_assert_cmpuint(sgi_l1_test_receive_io(&io, reply, sizeof(reply)), ==,
                     11);
    g_assert_cmphex(ldl_be_p(reply + 1), ==, 0);
    /* The other node's window has nothing waiting. */
    g_assert_cmphex(ip53_memory_readq_cpu(qts, other, MODULE_L1_UART + 0x28),
                    ==, 0x60);
    return ldl_be_p(reply + 7);
}

/*
 * A Cx-brick's L1 is built once as /machine/module0/l1 and linked from both
 * of its nodes, boards 0 and 2. Each node adds its own UART window on its
 * board's link, and a request through either node's processor is answered
 * through that node: 0x000e answers the board number.
 */
static void test_cx_l1_shared_by_nodes(void)
{
    char *files[4];
    QTestState *qts = cx_l1_start("", files);
    g_autofree char *in_module = qom_child_type(qts, "/machine/module0",
                                                "l1");
    g_autofree char *on_node0 = qom_child_type(qts, "/machine/node0", "l1");
    g_autofree char *on_node1 = qom_child_type(qts, "/machine/node1", "l1");
    g_autofree char *linked0 = qom_get_str(qts, "/machine/node0", "l1");
    g_autofree char *linked1 = qom_get_str(qts, "/machine/node1", "l1");
    g_autofree char *profile = qom_get_str(qts, "/machine/module0/l1",
                                           "brick-type");

    g_assert_cmpstr(in_module, ==, "sgi-l1");
    g_assert_null(on_node0);
    g_assert_null(on_node1);
    g_assert_cmpstr(linked0, ==, "/machine/module0/l1");
    g_assert_cmpstr(linked1, ==, "/machine/module0/l1");
    g_assert_cmpstr(profile, ==, "cxbrick");
    g_assert_cmpuint(qom_get_uint(qts, "/machine/module0/l1", "boards"), ==,
                     0x5);
    g_assert_cmpuint(qom_get_uint(qts, "/machine/module0/l1",
                                  "compute-boards"), ==, 0x5);
    g_assert_cmpuint(qom_get_uint(qts, "/machine/node0/l1-uart",
                                  "transport-index"), ==, 0);
    g_assert_cmpuint(qom_get_uint(qts, "/machine/node1/l1-uart",
                                  "transport-index"), ==, 2);
    g_assert_cmpuint(cx_l1_position(qts, 0, 1), ==, 0);
    g_assert_cmpuint(cx_l1_position(qts, 1, 0), ==, 2);
    cx_l1_stop(qts, files);
}

/* A Cx-brick's one L1 takes its module's rack and bay. */
static void test_cx_l1_takes_its_rack(void)
{
    char *files[4];
    QTestState *qts = cx_l1_start("-racked", files);

    expect_l1_location(qts, "/machine/module0/l1", 2, 10);
    cx_l1_stop(qts, files);
    /*
     * The router window behind the brick's fifth port keeps the brick's
     * own rack and bay in a numbered rack, which has no bay to spare.
     */
    qts = cx_l1_start("-racked-router", files);
    expect_l1_location(qts, "/machine/module0/l1", 2, 10);
    expect_l1_location(qts, "/machine/module0/router-l1", 2, 10);
    cx_l1_stop(qts, files);
}

/* A memory-only board keeps its link, as a board without processors. */
static void test_cx_l1_memory_board(void)
{
    char *files[4];
    QTestState *qts = cx_l1_start("-memory", files);

    g_assert_cmpuint(qom_get_uint(qts, "/machine/module0/l1", "boards"), ==,
                     0x5);
    g_assert_cmpuint(qom_get_uint(qts, "/machine/module0/l1",
                                  "compute-boards"), ==, 0x1);
    g_assert_cmpuint(qom_get_uint(qts, "/machine/node1/l1-uart",
                                  "transport-index"), ==, 2);
    cx_l1_stop(qts, files);
}

/* The Cx-brick shapes the builder refuses before building anything. */
static void test_cx_l1_refusals(void)
{
    static const struct {
        const char *variant;
        const char *message;
    } cases[] = {
        { "-node-owned", "controller 'l1-n0' has the Cx-brick L1 profile but "
          "is not owned by its module" },
        { "-slot-reused", "Cx-brick node 'n1' has slot 0; each board takes a "
          "distinct slot 0 to 3" },
        { "-slot-4", "Cx-brick node 'n1' has slot 4; each board takes a "
          "distinct slot 0 to 3" },
        { "-not-ip53", "module 'module-n0' lists a node that is not an IP53 "
          "board" },
    };

    char *machines[G_N_ELEMENTS(cases)];
    const char *argvs[G_N_ELEMENTS(cases)][20];
    RejectSpec specs[G_N_ELEMENTS(cases)];

    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        machines[i] = g_strdup_printf(
            "sn-builder-bedrock-test,construction-fault=ip53-cx-l1%s",
            cases[i].variant);
        argvs[i][0] = qtest_qemu_binary(NULL);
        argvs[i][1] = "-M";
        argvs[i][2] = machines[i];
        argvs[i][3] = "-m";
        argvs[i][4] = "48M";
        argvs[i][5] = "-smp";
        argvs[i][6] = "2";
        argvs[i][7] = "-cpu";
        argvs[i][8] = "R14000";
        argvs[i][9] = "-bios";
        argvs[i][10] = "/dev/null";
        argvs[i][11] = "-nodefaults";
        argvs[i][12] = "-qtest";
        argvs[i][13] = "stdio";
        argvs[i][14] = "-accel";
        argvs[i][15] = "qtest";
        argvs[i][16] = "-display";
        argvs[i][17] = "none";
        argvs[i][18] = "-S";
        argvs[i][19] = NULL;
        specs[i].args = argvs[i];
        specs[i].message = cases[i].message;
        specs[i].label = cases[i].variant;
    }
    assert_qemu_rejects_batch(specs, G_N_ELEMENTS(cases));
    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_free(machines[i]);
    }
}

/* A board Bridge's interrupt enable, the low word of its doubleword. */
#define NBRICK_INT_ENABLE 0x10c

/* The X-brick slots the Origin 3200 X-brick fixture fills, by port. */
static const struct {
    unsigned int port;
    const char *board;
} origin3200_xbrick_slots[] = {
    { 8, "xbrick-slot-1" }, { 9, "xbrick-slot-2" }, { 0xd, "xbrick-slot-4" },
};

/*
 * The Origin 3200 X-brick composition: c0 carries the I-brick and c1 the
 * X-brick, whose four XIO slots sit on its XBridge's ports 8, 9, C and D
 * (108-0240-002 Figure 2-25). Each board answers c1 at its slot's port as
 * its own widget: a value written through one slot reads back there and
 * nowhere else. Slot 3, port C, is empty, and c1 decodes nothing there.
 * c0 reaches its I-brick and none of the X-brick's widgets.
 */
/*
 * The catalogue's Origin 3200: two C-bricks on one NUMAlink cable and an
 * I-brick on c0's XIO cable, booted from a blank PROM of the stock image's
 * size. Values asserted are the catalogue's own choices.
 */
#define ORIGIN3200_PROM_SIZE 1476264
#define ORIGIN3200_II_LINK_STATUS \
    (CBRICK_IO_SPACE + UINT64_C(0x1000000) + UINT64_C(0x400128))

static char *zero_prom_file(const char *pattern)
{
    g_autofree uint8_t *image = g_malloc0(ORIGIN3200_PROM_SIZE);
    g_autoptr(GError) error = NULL;
    char *prom = NULL;
    int fd = g_file_open_tmp(pattern, &prom, &error);

    g_assert_no_error(error);
    g_assert_cmpint(write(fd, image, ORIGIN3200_PROM_SIZE), ==,
                    ORIGIN3200_PROM_SIZE);
    g_assert_cmpint(close(fd), ==, 0);
    return prom;
}

static QTestState *origin3200_start_with(char **prom, const char *extra)
{
    g_autoptr(GError) error = NULL;
    g_autofree uint8_t *image = g_malloc0(ORIGIN3200_PROM_SIZE);
    int fd = g_file_open_tmp("sn-builder-origin3200-prom-XXXXXX", prom,
                             &error);

    g_assert_no_error(error);
    g_assert_cmpint(write(fd, image, ORIGIN3200_PROM_SIZE), ==,
                    ORIGIN3200_PROM_SIZE);
    g_assert_cmpint(close(fd), ==, 0);
    return qtest_initf("-M origin3000 -cpu R12000 -smp 8 -m 1024 -bios %s "
                       "-nodefaults -display none %s", *prom, extra);
}

static QTestState *origin3200_start(char **prom)
{
    return origin3200_start_with(prom, "");
}

static QTestState *origin3000_ro_pool_get(const char *topology, const char *cpu,
                                          unsigned int smp, unsigned int mib)
{
    return ro_pool_getf(
        "-M origin3000,topology=%s -cpu %s -smp %u "
        SGI_UNRESERVED_RAM("%uM") " -bios %s -nodefaults -display none",
        topology, cpu, smp, mib, shared_blank_file(ORIGIN3200_PROM_SIZE));
}

/*
 * A C-brick takes one or two two-processor PIMMs, so the two C-bricks hold
 * 4, 6 or 8 processors as 2+2, 4+2 or 4+4; any other total is refused.
 */
static void test_origin3200_cpu_populations(void)
{
    static const struct {
        unsigned int total;
        unsigned int counts[2];
    } cases[] = { { 4, { 2, 2 } }, { 6, { 4, 2 } }, { 8, { 4, 4 } } };
    const char *prom = shared_blank_file(ORIGIN3200_PROM_SIZE);
    const char *rejected[] = {
        qtest_qemu_binary(NULL), "-M", "origin3000,topology=origin3200",
        "-cpu", "R12000", "-smp", "5", "-m", "1024", "-bios", prom,
        "-display", "none", NULL
    };

    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        if (i != 2 && !g_test_slow()) {
            continue;
        }
        unsigned int counts[2];
        QTestState *qts = origin3000_ro_pool_get("origin3200", "R12000",
                                                 cases[i].total, 1024);

        count_cpus_per_node(qts, counts, 2);
        g_assert_cmpuint(counts[0], ==, cases[i].counts[0]);
        g_assert_cmpuint(counts[1], ==, cases[i].counts[1]);
    }
    assert_qemu_rejects(rejected, "accepts 4, 6 or 8 CPUs, not 5");
}

/* Each brick's L1 runs its brick's profile and reaches its neighbours. */
static void test_origin3200_brick_l1s(void)
{
    QTestState *qts = origin3000_ro_pool_get("origin3200", "R12000", 8, 1024);
    static const struct {
        const char *path;
        const char *profile;
        unsigned int bay;
    } l1s[] = {
        { "/machine/node0/l1", "cbrick", 4 },
        { "/machine/node1/l1", "cbrick", 7 },
        { "/machine/module2/l1", "ibrick", 14 },
    };

    for (size_t i = 0; i < ARRAY_SIZE(l1s); i++) {
        g_autofree char *profile = qom_get_str(qts, l1s[i].path,
                                               "brick-type");

        g_assert_cmpstr(profile, ==, l1s[i].profile);
        g_assert_cmpuint(qom_get_uint(qts, l1s[i].path, "bay"), ==,
                         l1s[i].bay);
        g_assert_true(qom_get_bool(qts, l1s[i].path, "named"));
        /* The catalogue's revision, the 6.5.30 L1 firmware's 1.44.0. */
        assert_l1_revision(qts, l1s[i].path, 1, 44, 0);
    }
    {
        g_autofree char *c0_peer = qom_get_str(qts, "/machine/node0/l1",
                                               "peer");
        g_autofree char *c1_peer = qom_get_str(qts, "/machine/node1/l1",
                                               "peer");
        g_autofree char *c0_io = qom_get_str(qts, "/machine/node0/l1",
                                             "io-peer");
        g_autofree char *c1_io = qom_get_str(qts, "/machine/node1/l1",
                                             "io-peer");

        g_assert_cmpstr(c0_peer, ==, "/machine/node1/l1");
        g_assert_cmpstr(c1_peer, ==, "/machine/node0/l1");
        g_assert_cmpstr(c0_io, ==, "/machine/module2/l1");
        g_assert_cmpstr(c1_io, ==, "");
    }
}

/*
 * Every guest restart and every L1 reset command is a machine reset here.
 * The L1 sheet has an L1 on standby power that no node reset restarts, and
 * a restart rewrites the display's second line to "L1 running"; the
 * I-brick's line keeps the "Powered Up" of the system's power-up instead.
 */
static void test_origin3200_ibrick_l1_rides_node_reset(void)
{
    g_autofree char *prom = NULL;
    QTestState *qts = origin3200_start(&prom);
    g_autofree char *before = qom_get_str(qts, "/machine/module2/l1",
                                          "display-line-2");
    g_autofree char *after = NULL;

    g_assert_cmpstr(before, ==, "Powered Up");
    qtest_system_reset(qts);
    after = qom_get_str(qts, "/machine/module2/l1", "display-line-2");
    g_assert_cmpstr(after, ==, "Powered Up");
    qtest_quit(qts);
    g_unlink(prom);
}

/*
 * The I-brick's XBridge on the Origin 3200, held in reset or without power.
 * c0 reads the chip's head F identity and the II's link word; a held chip
 * fails the first and the link reads down, with bits 13 and 14 clear.
 */
#define IBRICK_XBRIDGE "/machine/module2/xbridge"
#define II_LINK_UP_BIT (UINT64_C(1) << 13)
#define II_REMOTE_POWER_BIT (UINT64_C(1) << 14)

static bool ibrick_answers(QTestState *qts)
{
    uint32_t identity = 0;

    return nasid_test_cpu_readl(qts, 0, CBRICK_WIDGET(15) + 4, &identity) &&
           ((identity >> 12) & 0xffff) == 0xd002;
}

static uint64_t ibrick_link(QTestState *qts)
{
    uint64_t link = 0;

    g_assert_true(nasid_test_cpu_readq(qts, 0, ORIGIN3200_II_LINK_STATUS,
                                       &link));
    return link;
}

static void ibrick_assert_down(QTestState *qts, uint64_t up_link)
{
    uint64_t link = ibrick_link(qts);

    g_assert_false(ibrick_answers(qts));
    g_assert_cmphex(link & (II_LINK_UP_BIT | II_REMOTE_POWER_BIT), ==, 0);
    /* Nothing else in the word moves. */
    g_assert_cmphex(link, ==, up_link & ~(II_LINK_UP_BIT |
                                          II_REMOTE_POWER_BIT));
}

static void ibrick_assert_up(QTestState *qts, uint64_t up_link)
{
    g_assert_true(ibrick_answers(qts));
    g_assert_cmphex(ibrick_link(qts), ==, up_link);
}

static void test_origin3200_ibrick_hold(const void *data)
{
    const char *wire = data;
    bool power = !strcmp(wire, "main-power");
    g_autofree char *prom = NULL;
    QTestState *qts = origin3200_start(&prom);
    uint64_t up_link = ibrick_link(qts);

    /* The model's reset value has both bits set. */
    g_assert_cmphex(up_link & (II_LINK_UP_BIT | II_REMOTE_POWER_BIT), ==,
                    II_LINK_UP_BIT | II_REMOTE_POWER_BIT);
    ibrick_assert_up(qts, up_link);
    qtest_set_irq_in(qts, IBRICK_XBRIDGE, wire, 0, !power);
    ibrick_assert_down(qts, up_link);
    /*
     * The PROM writes the word back as read, bit 8 set. That must not
     * leave the link down once the bridge returns.
     */
    qtest_writeq(qts, ORIGIN3200_II_LINK_STATUS, ibrick_link(qts) | 0x100);
    qtest_set_irq_in(qts, IBRICK_XBRIDGE, wire, 0, power);
    ibrick_assert_up(qts, up_link | 0x100);
    qtest_quit(qts);
    g_unlink(prom);
}

/*
 * Text typed at an L1 console, with the output read back until
 * @until shows @count times: the L1 runs lines in order, so the last line
 * of a batch having answered means the earlier ones have run.
 */
static void ibrick_console(QTestState *qts, int fd, const char *text,
                           const char *until, unsigned count)
{
    g_autoptr(GString) seen = g_string_new(NULL);
    int64_t deadline = g_get_monotonic_time() + 30 * G_TIME_SPAN_SECOND;

    g_assert_cmpint(write(fd, text, strlen(text)), ==, strlen(text));
    for (;;) {
        struct pollfd wait = { .fd = fd, .events = POLLIN };
        const char *at = seen->str;
        unsigned found = 0;
        char chunk[256];
        ssize_t n;

        while ((at = strstr(at, until))) {
            found++;
            at += strlen(until);
        }
        if (found >= count) {
            return;
        }
        if (g_get_monotonic_time() >= deadline) {
            g_test_message("L1 console showed: %s", seen->str);
        }
        g_assert_cmpint(g_get_monotonic_time(), <, deadline);
        qtest_clock_step(qts, NANOSECONDS_PER_SECOND / 10);
        if (poll(&wait, 1, 100) == 1) {
            n = read(fd, chunk, sizeof(chunk));
            g_assert_cmpint(n, >, 0);
            g_string_append_len(seen, chunk, n);
        }
    }
}

/* One command to the C-brick's L1: ^T escapes to it for the one line. */
static void l1_line(QTestState *qts, int fd, const char *command,
                    const char *until)
{
    g_autofree char *text = g_strdup_printf("\x14%s\r", command);

    ibrick_console(qts, fd, text, until, 1);
}

/*
 * The I-brick's L1 resetting its brick restarts the bridge cold, and does
 * so only when the brick is on; a brick that is off holds the bridge. The
 * L1 starts the brick on with its system. The I-brick has no console of
 * its own here; the C-brick's L1 relays to it.
 */
static void test_origin3200_ibrick_l1_reset(void)
{
    g_autofree char *prom = NULL, *extra = NULL;
    int fds[2];
    QTestState *qts;
    uint32_t value = 0;
    const uint64_t head_f_register = CBRICK_WIDGET(15) + 0x28 + 4;

    g_assert_cmpint(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), ==, 0);
    extra = g_strdup_printf("-chardev socket,id=cb,fd=%d -serial chardev:cb",
                            fds[1]);
    qts = origin3200_start_with(&prom, extra);
    close(fds[1]);
    qtest_writel(qts, head_f_register, 0x12345);
    g_assert_cmphex(qtest_readl(qts, head_f_register), ==, 0x12345);
    l1_line(qts, fds[0], "cti power check", "power appears on");
    g_assert_cmphex(qtest_readl(qts, head_f_register), ==, 0x12345);
    l1_line(qts, fds[0], "cti reset", "001i14:");
    l1_line(qts, fds[0], "cti power check", "power appears on");
    g_assert_true(nasid_test_cpu_readl(qts, 0, head_f_register, &value));
    g_assert_cmphex(value, ==, 0xfffff);
    g_assert_true(ibrick_answers(qts));
    /*
     * With the brick off, the bridge is held and answers nothing, the reset
     * is refused, and power-up restarts the bridge cold.
     */
    qtest_writel(qts, head_f_register, 0x12345);
    l1_line(qts, fds[0], "cti power down", "001i14:");
    g_assert_false(ibrick_answers(qts));
    l1_line(qts, fds[0], "cti reset", "power appears off");
    g_assert_false(ibrick_answers(qts));
    l1_line(qts, fds[0], "cti power up", "001i14:");
    g_assert_true(nasid_test_cpu_readl(qts, 0, head_f_register, &value));
    g_assert_cmphex(value, ==, 0xfffff);
    close(fds[0]);
    qtest_quit(qts);
    g_unlink(prom);
}

/*
 * The I-brick's L1 owns the bridge's supply and hold, and a restored machine
 * takes them from the L1's saved state: a brick the source switched off is
 * off on the destination, and one that was running is not switched off by
 * the load.
 */
#define IBRICK_L1 "/machine/module2/l1"

static void test_origin3200_ibrick_power_migration(const void *data)
{
    bool off = !strcmp(data, "off");
    g_autoptr(GError) error = NULL;
    g_autofree char *prom = NULL, *prom_to = NULL;
    g_autofree char *dir = g_dir_make_tmp("sn-builder-ibrick-power-XXXXXX",
                                          &error);
    g_autofree char *socket = NULL;
    g_autofree char *uri = NULL;
    QTestState *from, *to;
    uint64_t up_link;

    g_assert_no_error(error);
    socket = g_build_filename(dir, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    from = origin3200_start_with(&prom, "-S");
    to = origin3200_start_with(&prom_to, "-S -incoming defer");
    up_link = ibrick_link(from);
    if (off) {
        qtest_set_irq_in(from, IBRICK_L1, "power-button", 0, 1);
        qtest_set_irq_in(from, IBRICK_L1, "power-button", 0, 0);
        ibrick_assert_down(from, up_link);
    }
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    sgi_wait_migration_status(from, "completed", 30);
    sgi_wait_migration_status(to, "completed", 30);
    g_assert_cmpint(qtest_qom_get_bool(to, IBRICK_L1, "reset-hold"), ==, off);
    if (off) {
        ibrick_assert_down(to, up_link);
        qtest_set_irq_in(to, IBRICK_L1, "power-button", 0, 1);
        qtest_set_irq_in(to, IBRICK_L1, "power-button", 0, 0);
    }
    ibrick_assert_up(to, up_link);
    qtest_quit(to);
    qtest_quit(from);
    g_unlink(socket);
    g_unlink(prom);
    g_unlink(prom_to);
    g_rmdir(dir);
}

/*
 * Whether the machine's first processor is halted, from its node's mask of
 * halted processors ("info cpus" never prints a halt on this target).
 */
static bool cpu0_halted(QTestState *qts)
{
    QDict *reply = qtest_qmp(qts,
        "{'execute':'qom-get','arguments':{'path':'/machine/node0',"
        "'property':'halted-cpus'}}");
    bool halted;

    g_assert_true(qdict_haskey(reply, "return"));
    halted = qdict_get_int(reply, "return") & 1;
    qobject_unref(reply);
    return halted;
}

static bool machine_running(QTestState *qts)
{
    QDict *status = qtest_qmp(qts, "{'execute':'query-status'}");
    bool running = !strcmp(qdict_get_str(qdict_get_qdict(status, "return"),
                                         "status"), "running");

    qobject_unref(status);
    return running;
}

/*
 * The I-brick's own L1 powers the bridge and nothing else. Power-down
 * raises the hold and drops the supply, and the bridge answers nothing
 * while the C-brick's processors and L1 run on; "power up hold" keeps the
 * bridge held with the supply on, and a reset releases it. The hold is the
 * bridge's, so the II link reads down for as long. The I-brick has no
 * console of its own here; the C-brick's L1 relays to it.
 */
static void test_origin3200_ibrick_power_leaves_the_cbrick_running(void)
{
    g_autofree char *prom = NULL, *extra = NULL;
    int fds[2];
    QTestState *qts;
    uint64_t up_link;

    g_assert_cmpint(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), ==, 0);
    extra = g_strdup_printf("-chardev socket,id=cb,fd=%d -serial chardev:cb",
                            fds[1]);
    qts = origin3200_start_with(&prom, extra);
    close(fds[1]);
    up_link = ibrick_link(qts);
    ibrick_assert_up(qts, up_link);
    g_assert_true(machine_running(qts));
    g_assert_false(qtest_qom_get_bool(qts, IBRICK_L1, "reset-hold"));

    l1_line(qts, fds[0], "cti power down", "001i14:");
    g_assert_true(qtest_qom_get_bool(qts, IBRICK_L1, "reset-hold"));
    ibrick_assert_down(qts, up_link);
    /* The C-brick's processors and L1 run on. */
    g_assert_true(machine_running(qts));
    g_assert_false(cpu0_halted(qts));
    l1_line(qts, fds[0], "power check", "power appears on");

    l1_line(qts, fds[0], "cti power up hold", "001i14:");
    l1_line(qts, fds[0], "cti power check", "power appears on");
    ibrick_assert_down(qts, up_link);
    l1_line(qts, fds[0], "cti reset", "001i14:");
    ibrick_assert_up(qts, up_link);
    g_assert_false(qtest_qom_get_bool(qts, IBRICK_L1, "reset-hold"));

    l1_line(qts, fds[0], "cti power down", "001i14:");
    ibrick_assert_down(qts, up_link);
    l1_line(qts, fds[0], "cti power up", "001i14:");
    ibrick_assert_up(qts, up_link);
    g_assert_true(machine_running(qts));
    g_assert_false(cpu0_halted(qts));
    close(fds[0]);
    qtest_quit(qts);
    g_unlink(prom);
}

/*
 * An I-brick whose L1 starts it off, as with auto-power off, starts its
 * bridge held: nothing answers, the II link reads down, and the front
 * switch brings both up. The C-bricks' L1s take the same property and leave
 * their nodes off, so the test switches node 0 on to read through it.
 */
static void test_origin3200_ibrick_starts_off_when_its_l1_does(void)
{
    g_autofree char *prom = NULL;
    QTestState *qts = origin3200_start_with(&prom,
                                            "-global sgi-l1.auto-power=off");
    uint64_t link;

    qtest_set_irq_in(qts, "/machine/node0", "power", 0, 1);
    link = ibrick_link(qts);
    g_assert_true(qtest_qom_get_bool(qts, IBRICK_L1, "reset-hold"));
    g_assert_false(ibrick_answers(qts));
    g_assert_cmphex(link & (II_LINK_UP_BIT | II_REMOTE_POWER_BIT), ==, 0);
    qtest_set_irq_in(qts, IBRICK_L1, "power-button", 0, 1);
    qtest_set_irq_in(qts, IBRICK_L1, "power-button", 0, 0);
    g_assert_false(qtest_qom_get_bool(qts, IBRICK_L1, "reset-hold"));
    ibrick_assert_up(qts, link | II_LINK_UP_BIT | II_REMOTE_POWER_BIT);
    qtest_quit(qts);
    g_unlink(prom);
}

/*
 * The machine's l1-revision replaces the catalogue's revision on every
 * C-brick and I-brick L1.
 */
static void test_origin3200_l1_revision_override(void)
{
    QTestState *qts = ro_pool_getf(
        "-M origin3000,l1-revision=1.48.1 -cpu R12000 -smp 8 -m 1024 "
        "-bios %s -nodefaults -display none",
        shared_blank_file(ORIGIN3200_PROM_SIZE));

    assert_l1_revision(qts, "/machine/node0/l1", 1, 48, 1);
    assert_l1_revision(qts, "/machine/node1/l1", 1, 48, 1);
    assert_l1_revision(qts, "/machine/module2/l1", 1, 48, 1);
}

/*
 * The catalogue's Origin 3400: four C-bricks on the ports of one R-brick,
 * and an I-brick on c0's XIO cable. Each C-brick runs its own L1, and the
 * R-brick's router is built; the PROM's discovery reaches all of them.
 */
static void test_origin3400_routed_bricks(void)
{
    QTestState *qts = origin3000_ro_pool_get("origin3400", "R12000", 16, 2048);
    static const unsigned int bays[] = { 4, 7, 10, 13 };

    for (size_t i = 0; i < ARRAY_SIZE(bays); i++) {
        g_autofree char *path = g_strdup_printf("/machine/node%zu/l1", i);
        g_autofree char *profile = qom_get_str(qts, path, "brick-type");

        g_assert_cmpstr(profile, ==, "cbrick");
        g_assert_cmpuint(qom_get_uint(qts, path, "bay"), ==, bays[i]);
    }
    {
        g_autofree char *io_peer = qom_get_str(qts, "/machine/node0/l1",
                                               "io-peer");
        g_autofree char *io_profile = qom_get_str(qts, io_peer, "brick-type");

        g_assert_cmpstr(io_profile, ==, "ibrick");
    }
}

/*
 * The catalogue's Origin 3400 with two R-bricks: two C-bricks on ports 2
 * and 3 of each, and the routers joined port 1 to port 1 and port 6 to port
 * 6. Each router-to-router cable is one cable object at both routers, and
 * the routers' other links are their C-bricks' cables or nothing.
 */
static void test_origin3400_two_routers_cables(void)
{
    static const char *const routers[] = {
        "/machine/module4/router", "/machine/module5/router",
    };
    QTestState *qts = origin3000_ro_pool_get("origin3400-two-routers", "R12000",
                                             16, 2048);
    for (unsigned int port = 1; port <= 8; port++) {
        g_autofree char *name = g_strdup_printf("port%u-cable", port);
        g_autofree char *first = qom_get_str(qts, routers[0], name);
        g_autofree char *second = qom_get_str(qts, routers[1], name);

        if (port == 1 || port == 6) {
            g_autofree char *cable =
                g_strdup_printf("/machine/router-link-%u", port);

            g_assert_cmpstr(first, ==, cable);
            g_assert_cmpstr(second, ==, cable);
        } else if (port == 2 || port == 3) {
            g_assert_cmpstr(first, !=, "");
            g_assert_cmpstr(second, !=, "");
            g_assert_cmpstr(first, !=, second);
        } else {
            g_assert_cmpstr(first, ==, "");
            g_assert_cmpstr(second, ==, "");
        }
    }
}

/*
 * The Origin 3400's R-bricks ship with ports 7 and 8 switched off: each
 * router carries both as disabled and takes a cable on none of them, while
 * ports 1 to 6 stay open. An eight-port R-brick, as the Origin 3800 uses,
 * disables nothing.
 */
static void test_origin3400_six_port_routers(void)
{
    static const char *const routers[] = {
        "/machine/module4/router", "/machine/module5/router",
    };
    QTestState *qts = origin3000_ro_pool_get("origin3400-two-routers", "R12000",
                                             16, 2048);

    for (unsigned int r = 0; r < G_N_ELEMENTS(routers); r++) {
        g_assert_cmphex(qom_get_uint(qts, routers[r], "disabled-ports"), ==,
                        0xc0);
        for (unsigned int port = 7; port <= 8; port++) {
            g_autofree char *name = g_strdup_printf("port%u-cable", port);
            g_autoptr(QDict) reply = qtest_qmp(qts,
                "{'execute':'qom-set','arguments':{'path':%s,"
                "'property':%s,'value':'/machine/router-link-1'}}",
                routers[r], name);
            g_autofree char *want = g_strdup_printf("port %u is disabled",
                                                    port);

            g_assert_true(qdict_haskey(reply, "error"));
            g_assert_nonnull(strstr(qdict_get_str(
                qdict_get_qdict(reply, "error"), "desc"), want));
        }
    }
    qts = origin3000_ro_pool_get("origin3400", "R12000", 16, 2048);
    g_assert_cmphex(qom_get_uint(qts, "/machine/module4/router",
                                 "disabled-ports"), ==, 0);
}

/*
 * The two-partition Origin 3400 (the smallest partitioned topology): two
 * C-bricks on R-brick ports 2 and 3, each with its own I-brick. Each C-brick's
 * controller holds its own partition ID, the I-bricks hold none of their own,
 * and each C-brick reaches a different I-brick, so each partition has a disk
 * and console path of its own.
 */
static void test_origin3400_two_partitions(void)
{
    QTestState *qts = origin3000_ro_pool_get("origin3400-two-partitions",
                                             "R12000", 8, 1024);
    g_autofree char *io0 = NULL, *io1 = NULL;

    g_assert_cmpuint(qom_get_uint(qts, "/machine/node0/l1", "partition"), ==,
                     1);
    g_assert_cmpuint(qom_get_uint(qts, "/machine/node1/l1", "partition"), ==,
                     2);
    io0 = qom_get_str(qts, "/machine/node0/l1", "io-peer");
    io1 = qom_get_str(qts, "/machine/node1/l1", "io-peer");
    g_assert_cmpstr(io0, !=, io1);
    g_assert_cmpstr(qom_get_str(qts, io0, "brick-type"), ==, "ibrick");
    g_assert_cmpstr(qom_get_str(qts, io1, "brick-type"), ==, "ibrick");
    g_assert_cmpuint(qom_get_uint(qts, io0, "partition"), ==, 0);
}

/*
 * controller-l2-chardev and controller-l2-partition-flag reach the L1 of the
 * controller they name and no other. Controllers 0 and 1 of the
 * two-partition Origin 3400 are the C-bricks' L1s, which node0 and node1 own.
 */
static void test_origin3400_l2_link_wiring(void)
{
    for (unsigned owner = 0; owner < 2; owner++) {
        g_autofree char *prom = zero_prom_file("sn-builder-l2-prom-XXXXXX");
        L2Stub *stub = l2_stub_listen();
        g_autofree char *mine = g_strdup_printf("/machine/node%u/l1", owner);
        g_autofree char *other = g_strdup_printf("/machine/node%u/l1",
                                                 1 - owner);
        QTestState *qts;

        qts = qtest_initf("-chardev socket,id=l2a,path=%s "
                          "-M origin3000,topology=origin3400-two-partitions,"
                          "controller-l2-chardev.0=%u=l2a,"
                          "controller-l2-partition-flag.0=%u=%u "
                          "-cpu R12000 -smp 8 -m 1024 -bios %s -nodefaults "
                          "-display none", stub->path, owner, owner,
                          owner + 1, prom);
        l2_stub_accept(stub);
        for (unsigned i = 0; i < 10000 &&
             !qom_get_bool(qts, mine, "l2-link-up"); i++) {
            g_usleep(1000);
        }
        g_assert_true(qom_get_bool(qts, mine, "l2-link-up"));
        g_assert_false(qom_get_bool(qts, other, "l2-link-up"));
        g_assert_cmpuint(qom_get_uint(qts, mine, "l2-partition-flag"), ==,
                         owner + 1);
        g_assert_cmpuint(qom_get_uint(qts, other, "l2-partition-flag"), ==, 0);
        qtest_quit(qts);
        l2_stub_free(stub);
        g_unlink(prom);
    }
}

static void test_origin3400_l2_link_refusals(void)
{
    static const struct {
        const char *input;
        const char *message;
    } cases[] = {
        { "controller-l2-chardev.0=9=l2a", "does not take an L2 link" },
        /* Controller 2 is an I-brick's L1, which the node does not build. */
        { "controller-l2-chardev.0=2=l2a", "does not take an L2 link" },
        { "controller-l2-partition-flag.0=9=1", "does not take an L2 link" },
        { "controller-l2-chardev.0=0=missing", "does not exist" },
        { "controller-l2-chardev.0=0/0=l2a", "invalid controller input" },
        { "controller-l2-chardev.0=0=", "invalid controller input" },
        { "controller-l2-chardev.0=0=l2a,controller-l2-chardev.1=0=l2b",
          "duplicate controller input" },
        { "controller-l2-chardev.0=0=l2a,controller-l2-chardev.1=1=l2a",
          "controller inputs reuse" },
        { "controller-l2-partition-flag.0=0=4", "from 0 to 3" },
        { "controller-l2-partition-flag.0=0=x", "from 0 to 3" },
        { "controller-l2-partition-flag.0=0=1,"
          "controller-l2-partition-flag.1=0=2",
          "duplicate controller input" },
    };

    char *machines[G_N_ELEMENTS(cases)];
    const char *argvs[G_N_ELEMENTS(cases)][17];
    RejectSpec specs[G_N_ELEMENTS(cases)];

    for (unsigned i = 0; i < G_N_ELEMENTS(cases); i++) {
        machines[i] = g_strdup_printf(
            "origin3000,topology=origin3400-two-partitions,%s",
            cases[i].input);
        argvs[i][0] = qtest_qemu_binary(NULL);
        argvs[i][1] = "-M";
        argvs[i][2] = machines[i];
        argvs[i][3] = "-cpu";
        argvs[i][4] = "R12000";
        argvs[i][5] = "-smp";
        argvs[i][6] = "8";
        argvs[i][7] = "-m";
        argvs[i][8] = "1024";
        argvs[i][9] = "-nodefaults";
        argvs[i][10] = "-display";
        argvs[i][11] = "none";
        argvs[i][12] = "-chardev";
        argvs[i][13] = "null,id=l2a";
        argvs[i][14] = "-chardev";
        argvs[i][15] = "null,id=l2b";
        argvs[i][16] = NULL;
        specs[i].args = argvs[i];
        specs[i].message = cases[i].message;
        specs[i].label = cases[i].input;
    }
    assert_qemu_rejects_batch(specs, G_N_ELEMENTS(cases));
    for (unsigned i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_free(machines[i]);
    }
}

/*
 * controller-pbay-chardev joins the L1 of the controller it names to a power
 * bay and no other. A bay model on the other end of a socket pair serves the
 * initialisation, and the operator's pbay command shows its answer on the
 * L1's console (serial line 0 is node 0's).
 */
static char *pbay_console(int fd, const char *want)
{
    GString *out = g_string_new(NULL);
    struct pollfd p = { .fd = fd, .events = POLLIN };

    while (!strstr(out->str, want)) {
        char c;

        g_assert_cmpint(poll(&p, 1, 30000), ==, 1);
        g_assert_cmpint(read(fd, &c, 1), ==, 1);
        g_string_append_c(out, c);
    }
    return g_string_free(out, FALSE);
}

static void pbay_console_send(int fd, const char *text)
{
    g_assert_cmpint(write(fd, text, strlen(text)), ==, strlen(text));
}

static void pbay_wait_status(QTestState *qts, const char *l1, unsigned want)
{
    for (unsigned i = 0; i < 30000 &&
         qom_get_uint(qts, l1, "pbay-status") != want; i++) {
        g_usleep(1000);
    }
    g_assert_cmpuint(qom_get_uint(qts, l1, "pbay-status"), ==, want);
}

static void test_origin3400_pbay_link_wiring(void)
{
    g_autofree char *prom = zero_prom_file("sn-builder-pbay-prom-XXXXXX");
    const char *mine = "/machine/node0/l1", *other = "/machine/node1/l1";
    int link[2], console[2];
    char *out;
    QTestState *qts;
    uint64_t passes;

    g_assert_cmpint(socketpair(AF_UNIX, SOCK_STREAM, 0, link), ==, 0);
    g_assert_cmpint(socketpair(AF_UNIX, SOCK_STREAM, 0, console), ==, 0);
    qts = qtest_initf("-chardev socket,id=pbay,fd=%d "
                      "-chardev socket,id=bay,fd=%d "
                      "-device sgi-pbay,chardev=bay "
                      "-chardev socket,id=con,fd=%d -serial chardev:con "
                      "-global sgi-l1.pbay-tick-us=200 "
                      "-global sgi-l1.pbay-poll-ms=50 "
                      "-M origin3000,topology=origin3400-two-partitions,"
                      "controller-pbay-chardev.0=0=pbay "
                      "-cpu R12000 -smp 8 -m 1024 -bios %s -nodefaults "
                      "-display none", link[0], link[1], console[0], prom);
    close(link[0]);
    close(link[1]);
    close(console[0]);
    pbay_wait_status(qts, mine, 2);
    g_assert_cmpuint(qom_get_uint(qts, mine, "pbay-records"), ==, 12);
    g_assert_cmpuint(qom_get_uint(qts, other, "pbay-status"), ==, 0);

    pbay_console_send(console[1], "\024pbay version\r");
    out = pbay_console(console[1], "PBay FW Version 00.18, Built "
                                   "09/29/2000 14:00:00");
    g_free(out);
    /* The command ends with the return to console mode. */
    out = pbay_console(console[1], "to escape to L1\r\n");
    g_free(out);

    /* Monitoring is off until pbay env on; then passes begin. */
    passes = qom_get_uint(qts, mine, "pbay-passes");
    g_assert_cmpuint(passes, ==, 0);
    pbay_console_send(console[1], "\024pbay env on\r");
    out = pbay_console(console[1], "to escape to L1\r\n");
    g_free(out);
    for (unsigned i = 0; i < 30000 &&
         qom_get_uint(qts, mine, "pbay-passes") <= passes; i++) {
        g_usleep(1000);
    }
    g_assert_cmpuint(qom_get_uint(qts, mine, "pbay-passes"), >, passes);
    g_assert_cmpuint(qom_get_uint(qts, other, "pbay-passes"), ==, 0);
    close(console[1]);
    qtest_quit(qts);
    g_unlink(prom);
}

static void test_origin3400_pbay_link_refusals(void)
{
    static const struct {
        const char *input;
        const char *message;
    } cases[] = {
        { "controller-pbay-chardev.0=9=pb", "does not take a power-bay link" },
        { "controller-pbay-chardev.0=2=pb", "does not take a power-bay link" },
        { "controller-pbay-chardev.0=0=missing", "does not exist" },
        { "controller-pbay-chardev.0=0/0=pb", "invalid controller input" },
        { "controller-pbay-chardev.0=0=pb,controller-pbay-chardev.1=0=pc",
          "duplicate controller input" },
        { "controller-pbay-chardev.0=0=pb,controller-pbay-chardev.1=1=pb",
          "controller inputs reuse" },
        { "controller-pbay-chardev.0=0=pb,controller-l2-chardev.0=1=pb",
          "controller inputs reuse" },
    };

    char *machines[G_N_ELEMENTS(cases)];
    const char *argvs[G_N_ELEMENTS(cases) + 1][17];
    RejectSpec specs[G_N_ELEMENTS(cases) + 1];

    for (unsigned i = 0; i < G_N_ELEMENTS(cases); i++) {
        machines[i] = g_strdup_printf(
            "origin3000,topology=origin3400-two-partitions,%s",
            cases[i].input);
        argvs[i][0] = qtest_qemu_binary(NULL);
        argvs[i][1] = "-M";
        argvs[i][2] = machines[i];
        argvs[i][3] = "-cpu";
        argvs[i][4] = "R12000";
        argvs[i][5] = "-smp";
        argvs[i][6] = "8";
        argvs[i][7] = "-m";
        argvs[i][8] = "1024";
        argvs[i][9] = "-nodefaults";
        argvs[i][10] = "-display";
        argvs[i][11] = "none";
        argvs[i][12] = "-chardev";
        argvs[i][13] = "null,id=pb";
        argvs[i][14] = "-chardev";
        argvs[i][15] = "null,id=pc";
        argvs[i][16] = NULL;
        specs[i].args = argvs[i];
        specs[i].message = cases[i].message;
        specs[i].label = cases[i].input;
    }
    /* The expansion controller's own chardev input is a reuse too. */
    argvs[G_N_ELEMENTS(cases)][0] = qtest_qemu_binary(NULL);
    argvs[G_N_ELEMENTS(cases)][1] = "-M";
    argvs[G_N_ELEMENTS(cases)][2] =
        "sn-builder-expansion-test,activate=true,"
        "controller-chardev.0=1=pb,controller-pbay-chardev.0=1=pb";
    argvs[G_N_ELEMENTS(cases)][3] = "-cpu";
    argvs[G_N_ELEMENTS(cases)][4] = "R14000";
    argvs[G_N_ELEMENTS(cases)][5] = "-nodefaults";
    argvs[G_N_ELEMENTS(cases)][6] = "-display";
    argvs[G_N_ELEMENTS(cases)][7] = "none";
    argvs[G_N_ELEMENTS(cases)][8] = "-chardev";
    argvs[G_N_ELEMENTS(cases)][9] = "null,id=pb";
    argvs[G_N_ELEMENTS(cases)][10] = NULL;
    specs[G_N_ELEMENTS(cases)].args = argvs[G_N_ELEMENTS(cases)];
    specs[G_N_ELEMENTS(cases)].message = "controller inputs reuse";
    specs[G_N_ELEMENTS(cases)].label = "expansion-pbay-reuse";
    assert_qemu_rejects_batch(specs, G_N_ELEMENTS(cases) + 1);
    for (unsigned i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_free(machines[i]);
    }
}

/*
 * A link blocks migration, whether or not a peer is connected, and only the
 * controller option brings the link: a machine without it migrates.
 */
static void test_origin3400_l2_link_migration_blocker(void)
{
    g_autofree char *prom = zero_prom_file("sn-builder-l2-block-prom-XXXXXX");
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = g_dir_make_tmp("sn-builder-l2-block-XXXXXX", &error);
    g_autofree char *socket = g_build_filename(dir, "l2.sock", NULL);
    QTestState *qts;
    QDict *reply;

    g_assert_no_error(error);
    qts = qtest_initf("-chardev socket,id=l2a,path=%s,server=on,wait=off "
                      "-M origin3000,topology=origin3400-two-partitions,"
                      "controller-l2-chardev.0=0=l2a "
                      "-cpu R12000 -smp 8 -m 1024 -bios %s -nodefaults "
                      "-display none", socket, prom);
    reply = qtest_qmp(qts,
        "{'execute':'migrate','arguments':{'uri':'unix:/nonexistent'}}");
    g_assert_nonnull(strstr(qdict_get_str(qdict_get_qdict(reply, "error"),
                                          "desc"), "L2 link"));
    qobject_unref(reply);
    qtest_quit(qts);

    qts = qtest_initf("-M origin3000,topology=origin3400-two-partitions "
                      "-cpu R12000 -smp 8 -m 1024 -bios %s -nodefaults "
                      "-display none", prom);
    reply = qtest_qmp(qts,
        "{'execute':'migrate','arguments':{'uri':'unix:/nonexistent'}}");
    /* An unblocked migration starts and fails later, on the socket. */
    if (qdict_haskey(reply, "error")) {
        g_assert_null(strstr(qdict_get_str(qdict_get_qdict(reply, "error"),
                                           "desc"), "L2 link"));
    }
    qobject_unref(reply);
    qtest_quit(qts);
    g_unlink(prom);
    g_rmdir(dir);
}

/*
 * The catalogue's Origin 3800 of one compute rack: four C-bricks on ports 2
 * to 5 of each of two R-bricks. The default joins the routers port to equal
 * port on 1 and 6; the high-bandwidth fit adds 7 and 8. Each router-to-router
 * cable is one cable object at both routers, and no router port is on two
 * cables.
 */
static void origin3800_cables(const char *topology, bool four_cables)
{
    static const char *const routers[] = {
        "/machine/module8/router", "/machine/module9/router",
    };
    QTestState *qts = origin3000_ro_pool_get(topology, "R12000", 32, 4096);

    for (unsigned int port = 1; port <= 8; port++) {
        g_autofree char *name = g_strdup_printf("port%u-cable", port);
        g_autofree char *first = qom_get_str(qts, routers[0], name);
        g_autofree char *second = qom_get_str(qts, routers[1], name);

        if (port == 1 || port == 6 || (four_cables && port >= 7)) {
            g_autofree char *cable =
                g_strdup_printf("/machine/router-link-%u", port);

            g_assert_cmpstr(first, ==, cable);
            g_assert_cmpstr(second, ==, cable);
        } else if (port <= 5) {
            /* Ports 2 to 5 each take a C-brick, a cable of its own. */
            g_assert_cmpstr(first, !=, "");
            g_assert_cmpstr(second, !=, "");
            g_assert_cmpstr(first, !=, second);
        } else {
            g_assert_cmpstr(first, ==, "");
            g_assert_cmpstr(second, ==, "");
        }
    }
}

static void test_origin3800_cables(void)
{
    origin3800_cables("origin3800", false);
}

static void test_origin3800_high_bandwidth_cables(void)
{
    origin3800_cables("origin3800-high-bandwidth", true);
}

/*
 * The catalogue's Origin 3800 of two compute racks and an I/O rack. Every
 * L1 answers its own rack and bay: the two racks repeat the one-rack bays,
 * their R-bricks sit at units 19 and 27, and the I-brick is at bay 20 of
 * rack 101. No two L1s answer one location, and the builder reports 16
 * nodes and 64 processors. Nothing runs guest code, so the 16 GiB of RAM
 * is mapped unreserved and never touched.
 */
static void test_origin3800_64p_racks(void)
{
    static const unsigned int bays[] = { 10, 13, 16, 21, 24, 29, 32, 35 };
    g_autofree char *prom = zero_prom_file("sn-builder-origin3800-64p-XXXXXX");
    g_autoptr(GHashTable) seen = g_hash_table_new(g_direct_hash,
                                                  g_direct_equal);
    unsigned int per_node[16];
    unsigned int total = 0;
    QTestState *qts;
    QDict *response;
    const QListEntry *entry;
    unsigned int nodes = 0, modules = 0;

    qts = qtest_initf("-M origin3000,topology=origin3800-64p "
                      "-cpu R12000 -smp 64 " SGI_UNRESERVED_RAM("8192M")
                      " -bios %s -nodefaults -display none", prom);

    /* C-bricks 0 to 7 are rack 1 and 8 to 15 rack 2, at the same bays. */
    for (unsigned int node = 0; node < 16; node++) {
        g_autofree char *l1 = g_strdup_printf("/machine/node%u/l1", node);
        g_autofree char *node_path = g_strdup_printf("/machine/node%u", node);
        unsigned int rack = 1 + node / 8, bay = bays[node % 8];

        expect_l1_location(qts, l1, rack, bay);
        g_assert_true(g_hash_table_add(seen,
                          GUINT_TO_POINTER((rack << 6) | bay)));
        /* Below 128 processors poll-sleep stays off. */
        g_assert_false(qom_get_bool(qts, node_path, "poll-sleep"));
    }
    /* Four R-bricks: units 19 and 27 of each rack, then the I-brick. */
    for (unsigned int router = 0; router < 4; router++) {
        g_autofree char *l1 = g_strdup_printf("/machine/module%u/l1",
                                              16 + router);
        unsigned int rack = 1 + router / 2, bay = router % 2 ? 27 : 19;

        expect_l1_location(qts, l1, rack, bay);
        g_assert_true(g_hash_table_add(seen,
                          GUINT_TO_POINTER((rack << 6) | bay)));
    }
    expect_l1_location(qts, "/machine/module20/l1", 101, 20);
    g_assert_true(g_hash_table_add(seen,
                      GUINT_TO_POINTER((101 << 6) | 20)));
    g_assert_cmpuint(g_hash_table_size(seen), ==, 21);

    /* The rack and bay each C-brick answers when asked, not just the QOM. */
    g_assert_cmphex(cbrick_l1_identity(qts, 0), ==, (1 << 6) | 10);
    g_assert_cmphex(cbrick_l1_identity(qts, 32), ==, (2 << 6) | 10);

    count_cpus_per_node(qts, per_node, 16);
    for (unsigned int node = 0; node < 16; node++) {
        g_assert_cmpuint(per_node[node], ==, 4);
        total += per_node[node];
    }
    g_assert_cmpuint(total, ==, 64);

    response = qtest_qmp(qts, "{ 'execute': 'qom-list',"
                              " 'arguments': { 'path': '/machine' } }");
    QLIST_FOREACH_ENTRY(qdict_get_qlist(response, "return"), entry) {
        const char *name = qdict_get_str(
            qobject_to(QDict, qlist_entry_obj(entry)), "name");
        const char *rest;

        /* "node3" and "module17" only, not their sub-objects. */
        if (g_str_has_prefix(name, "node")) {
            rest = name + strlen("node");
            nodes += rest[strspn(rest, "0123456789")] == '\0';
        } else if (g_str_has_prefix(name, "module")) {
            rest = name + strlen("module");
            modules += rest[strspn(rest, "0123456789")] == '\0';
        }
    }
    qobject_unref(response);
    g_assert_cmpuint(nodes, ==, 16);
    /* One module per brick: 16 C-bricks, four R-bricks and the I-brick. */
    g_assert_cmpuint(modules, ==, 21);
    qtest_quit(qts);
    g_unlink(prom);
}

typedef struct RouterLink {
    uint8_t a, a_port, b, b_port;
} RouterLink;

/* A rack's two routers join on ports 1 and 6, then the table's links. */
static void expect_router_links(QTestState *qts, unsigned int nodes,
                                unsigned int rack_count,
                                const RouterLink *links, unsigned int count)
{
    for (unsigned int i = 0; i < 2 * rack_count + count; i++) {
        RouterLink link = i < 2 * rack_count ?
            (RouterLink){ 2 * (i / 2), i % 2 ? 6 : 1, 2 * (i / 2) + 1,
                          i % 2 ? 6 : 1 } : links[i - 2 * rack_count];
        g_autofree char *a = g_strdup_printf("/machine/module%u/router",
                                             nodes + link.a);
        g_autofree char *b = g_strdup_printf("/machine/module%u/router",
                                             nodes + link.b);
        g_autofree char *an = g_strdup_printf("port%u-cable", link.a_port);
        g_autofree char *bn = g_strdup_printf("port%u-cable", link.b_port);
        g_autofree char *cable = qom_get_str(qts, a, an);
        g_autofree char *far = qom_get_str(qts, b, bn);

        g_assert_cmpstr(cable, !=, "");
        g_assert_cmpstr(cable, ==, far);
    }
}

/*
 * Built and not run: no guest code, so the unreserved RAM is never touched.
 * Routers are the racks' two each, then the unit-38 routers, whose racks are
 * given; those in a repeat rack have role 0xc, the others 0xe. A rack router
 * has ports 1 to 6 cabled and every router the ports the table's links name.
 */
static void origin3800_racks(const char *topology, const unsigned int *racks,
                             unsigned int rack_count,
                             const unsigned int *meta_racks,
                             unsigned int meta_count,
                             const unsigned int *repeat_racks,
                             unsigned int repeat_count, const char *ram,
                             const RouterLink *links, unsigned int link_count)
{
    static const unsigned int bays[] = { 10, 13, 16, 21, 24, 29, 32, 35 };
    unsigned int router_count = 2 * rack_count + meta_count;
    g_autofree uint16_t *router_ports = g_new0(uint16_t, router_count);
    unsigned int nodes = 8 * rack_count;
    g_autofree char *prom = zero_prom_file("sn-builder-o3800-racks-XXXXXX");
    g_autoptr(GHashTable) seen = g_hash_table_new(g_direct_hash,
                                                  g_direct_equal);
    g_autofree unsigned int *per_node = g_new0(unsigned int, nodes);
    g_autofree char *ibrick_l1 = NULL;
    unsigned int total = 0;
    QTestState *qts;

    if (sgi_skip_if_host_too_small(nodes)) {
        g_unlink(prom);
        return;
    }
    for (unsigned int router = 0; router < 2 * rack_count; router++) {
        router_ports[router] = 0x7e;
    }
    for (unsigned int i = 0; i < link_count; i++) {
        router_ports[links[i].a] |= 1u << links[i].a_port;
        router_ports[links[i].b] |= 1u << links[i].b_port;
    }
    qts = qtest_initf("-M origin3000,topology=%s -cpu R12000 -smp %u "
                      "%s -bios %s -nodefaults -display none",
                      topology, 4 * nodes, ram, prom);
    for (unsigned int node = 0; node < nodes; node++) {
        g_autofree char *l1 = g_strdup_printf("/machine/node%u/l1", node);
        g_autofree char *path = g_strdup_printf("/machine/node%u", node);
        unsigned int rack = racks[node / 8], bay = bays[node % 8];

        g_assert_cmpuint(qom_get_uint(qts, path, "nasid"), ==, node);
        /* Poll-sleep is on by itself from 128 processors. */
        g_assert_true(qom_get_bool(qts, path, "poll-sleep"));
        expect_l1_location(qts, l1, rack, bay);
        g_assert_true(g_hash_table_add(seen,
                          GUINT_TO_POINTER((rack << 6) | bay)));
    }
    /* The R-bricks follow the C-bricks: rack routers, then MetaRouters. */
    for (unsigned int router = 0; router < router_count; router++) {
        g_autofree char *module = g_strdup_printf("/machine/module%u",
                                                  nodes + router);
        g_autofree char *l1 = g_strdup_printf("%s/l1", module);
        g_autofree char *chip = g_strdup_printf("%s/router", module);
        g_autofree char *serial = NULL, *expected = NULL;
        unsigned int rack, bay, width, role;

        if (router < 2 * rack_count) {
            rack = racks[router / 2];
            bay = router % 2 ? 27 : 19;
        } else {
            rack = meta_racks[router - 2 * rack_count];
            bay = 38;
        }
        expect_l1_location(qts, l1, rack, bay);
        g_assert_true(g_hash_table_add(seen,
                          GUINT_TO_POINTER((rack << 6) | bay)));
        /* The serial counts from 1 and grows a digit when it reaches 100. */
        serial = qom_get_str(qts, l1, "brick-serial");
        width = nodes + router + 1 > 99 ? 3 : 2;
        expected = g_strdup_printf("EMUM%0*u", width, nodes + router + 1);
        g_assert_cmpstr(serial, ==, expected);
        /* Rack routers are 0xf, unit-38 ones 0xe, or 0xc in a repeat rack. */
        role = 0xf;
        if (router >= 2 * rack_count) {
            role = 0xe;
            for (unsigned int i = 0; i < repeat_count; i++) {
                if (repeat_racks[i] == rack) {
                    role = 0xc;
                }
            }
        }
        g_assert_cmpuint(qom_get_uint(qts, chip, "role"), ==, role);
        /* The role is the L1's setting, driven onto the router's pins. */
        g_assert_cmpuint(qom_get_uint(qts, l1, "router-role"), ==, role);
        g_assert_cmphex(qom_get_uint(qts, l1, "router-control") >> 4, ==, role);
        for (unsigned int port = 1; port <= 8; port++) {
            g_autofree char *name = g_strdup_printf("port%u-cable", port);
            g_autofree char *cable = qom_get_str(qts, chip, name);

            g_assert_cmpint(cable[0] != '\0', ==,
                            !!(router_ports[router] & (1u << port)));
        }
    }
    expect_router_links(qts, nodes, rack_count, links, link_count);
    ibrick_l1 = g_strdup_printf("/machine/module%u/l1", nodes + router_count);
    expect_l1_location(qts, ibrick_l1, 101, 20);
    g_assert_true(g_hash_table_add(seen,
                      GUINT_TO_POINTER((101 << 6) | 20)));
    g_assert_cmpuint(g_hash_table_size(seen), ==, nodes + router_count + 1);

    count_cpus_per_node(qts, per_node, nodes);
    for (unsigned int node = 0; node < nodes; node++) {
        g_assert_cmpuint(per_node[node], ==, 4);
        total += per_node[node];
    }
    g_assert_cmpuint(total, ==, 4 * nodes);
    qtest_quit(qts);
    g_unlink(prom);
}

/* Table 2-18: four racks, eight routers, every router port cabled. */
static void test_origin3800_128p_racks(void)
{
    static const unsigned int racks[] = { 1, 2, 3, 4 };

    /* Neighbouring racks on port 7, racks two apart on port 8. */
    static const RouterLink links[] = {
        { 0, 7, 2, 7 }, { 1, 7, 3, 7 }, { 4, 7, 6, 7 }, { 5, 7, 7, 7 },
        { 0, 8, 4, 8 }, { 1, 8, 5, 8 }, { 2, 8, 6, 8 }, { 3, 8, 7, 8 },
    };

    origin3800_racks("origin3800-128p", racks, 4, NULL, 0,
                     NULL, 0,
                     SGI_UNRESERVED_RAM("32768M"), links, ARRAY_SIZE(links));
}

/* Table 2-23: rack routers fully cabled, MetaRouters on ports 3, 4, 7, 8. */
static void test_origin3800_256p_racks(void)
{
    static const unsigned int racks[] = { 1, 2, 3, 4, 11, 12, 13, 14 };
    static const unsigned int metas[] = { 2, 3, 12, 13 };
    /* Port 7 joins neighbouring racks; port 8 goes up to a MetaRouter. */
    static const RouterLink links[] = {
        { 0, 7, 2, 7 }, { 1, 7, 3, 7 }, { 4, 7, 6, 7 }, { 5, 7, 7, 7 },
        { 8, 7, 10, 7 }, { 9, 7, 11, 7 }, { 12, 7, 14, 7 }, { 13, 7, 15, 7 },
        { 0, 8, 16, 3 }, { 4, 8, 16, 4 }, { 13, 8, 16, 7 }, { 9, 8, 16, 8 },
        { 2, 8, 17, 3 }, { 6, 8, 17, 4 }, { 15, 8, 17, 7 }, { 11, 8, 17, 8 },
        { 12, 8, 18, 3 }, { 8, 8, 18, 4 }, { 1, 8, 18, 7 }, { 5, 8, 18, 8 },
        { 14, 8, 19, 3 }, { 10, 8, 19, 4 }, { 3, 8, 19, 7 }, { 7, 8, 19, 8 },
    };

    origin3800_racks("origin3800-256p", racks, 8, metas, 4,
                     NULL, 0,
                     SGI_UNRESERVED_RAM("65536M"), links, ARRAY_SIZE(links));
}

/* Table 2-24: 9 racks, 24 routers, MetaRouters where a rack holds one. */
static void test_origin3800_288p_racks(void)
{
    static const unsigned int racks[] = {
        1, 2, 3, 4, 11, 12, 13, 14, 5,
    };
    static const unsigned int metas[] = {
        2, 3, 4, 12, 13, 14,
    };
    /* Port 7 joins neighbouring racks; port 8 goes up to a MetaRouter. */
    static const RouterLink links[] = {
        { 0, 7, 2, 7 }, { 1, 7, 3, 7 }, { 4, 7, 6, 7 }, { 5, 7, 7, 7 },
        { 8, 7, 10, 7 }, { 9, 7, 11, 7 }, { 12, 7, 14, 7 },
        { 13, 7, 15, 7 }, { 18, 7, 13, 8 }, { 19, 7, 15, 8 },
        { 0, 8, 18, 3 }, { 1, 8, 21, 7 }, { 2, 8, 19, 3 }, { 3, 8, 22, 7 },
        { 5, 8, 21, 8 }, { 7, 8, 22, 8 }, { 8, 8, 21, 4 }, { 10, 8, 22, 4 },
        { 17, 8, 23, 8 }, { 18, 1, 20, 1 }, { 18, 4, 4, 8 },
        { 18, 8, 9, 8 }, { 19, 4, 6, 8 }, { 19, 8, 11, 8 },
        { 20, 4, 16, 8 }, { 21, 1, 23, 1 }, { 21, 3, 12, 8 },
        { 22, 3, 14, 8 },
    };

    origin3800_racks("origin3800-288p", racks, 9, metas, 6,
                     NULL, 0,
                     SGI_UNRESERVED_RAM("73728M"), links, ARRAY_SIZE(links));
}

/* Table 2-25: 10 racks, 26 routers, MetaRouters where a rack holds one. */
static void test_origin3800_320p_racks(void)
{
    static const unsigned int racks[] = {
        1, 2, 3, 4, 11, 12, 13, 14, 5, 15,
    };
    static const unsigned int metas[] = {
        2, 3, 4, 12, 13, 14,
    };
    /* Port 7 joins neighbouring racks; port 8 goes up to a MetaRouter. */
    static const RouterLink links[] = {
        { 0, 7, 2, 7 }, { 1, 7, 3, 7 }, { 4, 7, 6, 7 }, { 5, 7, 7, 7 },
        { 8, 7, 10, 7 }, { 9, 7, 11, 7 }, { 12, 7, 14, 7 },
        { 13, 7, 15, 7 }, { 20, 7, 13, 8 }, { 21, 7, 15, 8 },
        { 22, 7, 19, 8 }, { 0, 8, 20, 3 }, { 1, 8, 23, 7 }, { 2, 8, 21, 3 },
        { 3, 8, 24, 7 }, { 5, 8, 23, 8 }, { 7, 8, 24, 8 }, { 8, 8, 23, 4 },
        { 10, 8, 24, 4 }, { 17, 8, 25, 8 }, { 20, 1, 22, 1 },
        { 20, 2, 22, 2 }, { 20, 4, 4, 8 }, { 20, 8, 9, 8 }, { 21, 4, 6, 8 },
        { 21, 8, 11, 8 }, { 22, 4, 16, 8 }, { 23, 1, 25, 1 },
        { 23, 2, 25, 2 }, { 23, 3, 12, 8 }, { 24, 3, 14, 8 },
        { 25, 3, 18, 8 },
    };

    origin3800_racks("origin3800-320p", racks, 10, metas, 6,
                     NULL, 0,
                     SGI_UNRESERVED_RAM("81920M"), links, ARRAY_SIZE(links));
}

/* Table 2-26: 11 racks, 30 routers, MetaRouters where a rack holds one. */
static void test_origin3800_352p_racks(void)
{
    static const unsigned int racks[] = {
        1, 2, 3, 4, 11, 12, 13, 14, 5, 6, 15,
    };
    static const unsigned int metas[] = {
        2, 3, 4, 12, 13, 14, 5, 15,
    };
    /* Port 7 joins neighbouring racks; port 8 goes up to a MetaRouter. */
    static const RouterLink links[] = {
        { 0, 7, 2, 7 }, { 1, 7, 3, 7 }, { 4, 7, 6, 7 }, { 5, 7, 7, 7 },
        { 8, 7, 10, 7 }, { 9, 7, 11, 7 }, { 12, 7, 14, 7 },
        { 13, 7, 15, 7 }, { 16, 7, 18, 7 }, { 17, 7, 19, 7 },
        { 22, 7, 13, 8 }, { 23, 7, 15, 8 }, { 24, 7, 21, 8 },
        { 0, 8, 22, 3 }, { 1, 8, 25, 7 }, { 2, 8, 23, 3 }, { 3, 8, 26, 7 },
        { 5, 8, 25, 8 }, { 7, 8, 26, 8 }, { 8, 8, 25, 4 }, { 10, 8, 26, 4 },
        { 17, 8, 27, 8 }, { 19, 8, 29, 8 }, { 22, 1, 24, 1 },
        { 22, 2, 24, 2 }, { 22, 4, 4, 8 }, { 22, 8, 9, 8 },
        { 23, 1, 28, 1 }, { 23, 4, 6, 8 }, { 23, 8, 11, 8 },
        { 24, 4, 16, 8 }, { 25, 1, 27, 1 }, { 25, 2, 27, 2 },
        { 25, 3, 12, 8 }, { 26, 1, 29, 1 }, { 26, 3, 14, 8 },
        { 27, 3, 20, 8 }, { 28, 4, 18, 8 },
    };

    origin3800_racks("origin3800-352p", racks, 11, metas, 8,
                     NULL, 0,
                     SGI_UNRESERVED_RAM("90112M"), links, ARRAY_SIZE(links));
}

/* Table 2-27: 12 racks, 32 routers, MetaRouters where a rack holds one. */
static void test_origin3800_384p_racks(void)
{
    static const unsigned int racks[] = {
        1, 2, 3, 4, 11, 12, 13, 14, 5, 6, 15, 16,
    };
    static const unsigned int metas[] = {
        2, 3, 4, 12, 13, 14, 5, 15,
    };
    /* Port 7 joins neighbouring racks; port 8 goes up to a MetaRouter. */
    static const RouterLink links[] = {
        { 0, 7, 2, 7 }, { 1, 7, 3, 7 }, { 4, 7, 6, 7 }, { 5, 7, 7, 7 },
        { 8, 7, 10, 7 }, { 9, 7, 11, 7 }, { 12, 7, 14, 7 },
        { 13, 7, 15, 7 }, { 16, 7, 18, 7 }, { 17, 7, 19, 7 },
        { 20, 7, 22, 7 }, { 21, 7, 23, 7 }, { 24, 7, 13, 8 },
        { 25, 7, 15, 8 }, { 26, 7, 21, 8 }, { 30, 7, 23, 8 },
        { 0, 8, 24, 3 }, { 1, 8, 27, 7 }, { 2, 8, 25, 3 }, { 3, 8, 28, 7 },
        { 5, 8, 27, 8 }, { 7, 8, 28, 8 }, { 8, 8, 27, 4 }, { 10, 8, 28, 4 },
        { 17, 8, 29, 8 }, { 19, 8, 31, 8 }, { 24, 1, 26, 1 },
        { 24, 2, 26, 2 }, { 24, 4, 4, 8 }, { 24, 8, 9, 8 },
        { 25, 1, 30, 1 }, { 25, 2, 30, 2 }, { 25, 4, 6, 8 },
        { 25, 8, 11, 8 }, { 26, 4, 16, 8 }, { 27, 1, 29, 1 },
        { 27, 2, 29, 2 }, { 27, 3, 12, 8 }, { 28, 1, 31, 1 },
        { 28, 2, 31, 2 }, { 28, 3, 14, 8 }, { 29, 3, 20, 8 },
        { 30, 4, 18, 8 }, { 31, 3, 22, 8 },
    };

    origin3800_racks("origin3800-384p", racks, 12, metas, 8,
                     NULL, 0,
                     SGI_UNRESERVED_RAM("98304M"), links, ARRAY_SIZE(links));
}

/* Table 2-28: 13 racks, 36 routers, MetaRouters where a rack holds one. */
static void test_origin3800_416p_racks(void)
{
    static const unsigned int racks[] = {
        1, 2, 3, 4, 11, 12, 13, 14, 5, 6, 7, 15, 16,
    };
    static const unsigned int metas[] = {
        2, 3, 4, 12, 13, 14, 5, 6, 15, 16,
    };
    static const unsigned int repeats[] = {
        4, 14,
    };
    /* Port 7 joins neighbouring racks; port 8 goes up to a MetaRouter. */
    static const RouterLink links[] = {
        { 0, 7, 2, 7 }, { 1, 7, 3, 7 }, { 4, 7, 6, 7 }, { 5, 7, 7, 7 },
        { 8, 7, 10, 7 }, { 9, 7, 11, 7 }, { 12, 7, 14, 7 },
        { 13, 7, 15, 7 }, { 16, 7, 18, 7 }, { 17, 7, 19, 7 },
        { 22, 7, 24, 7 }, { 23, 7, 25, 7 }, { 26, 7, 13, 8 },
        { 27, 7, 15, 8 }, { 0, 8, 26, 3 }, { 1, 8, 29, 7 }, { 2, 8, 27, 3 },
        { 3, 8, 30, 7 }, { 5, 8, 29, 8 }, { 7, 8, 30, 8 }, { 8, 8, 29, 4 },
        { 10, 8, 30, 4 }, { 16, 8, 33, 3 }, { 17, 8, 35, 7 },
        { 19, 8, 34, 7 }, { 21, 8, 35, 8 }, { 22, 8, 35, 4 },
        { 26, 1, 28, 8 }, { 26, 2, 28, 1 }, { 26, 4, 4, 8 },
        { 26, 5, 28, 2 }, { 26, 8, 9, 8 }, { 27, 1, 32, 1 },
        { 27, 2, 32, 2 }, { 27, 4, 6, 8 }, { 27, 8, 11, 8 },
        { 28, 4, 33, 1 }, { 28, 5, 33, 2 }, { 28, 6, 33, 5 },
        { 29, 1, 31, 4 }, { 29, 2, 31, 5 }, { 29, 3, 12, 8 },
        { 29, 5, 31, 6 }, { 30, 1, 34, 1 }, { 30, 2, 34, 2 },
        { 30, 3, 14, 8 }, { 31, 1, 35, 2 }, { 31, 2, 35, 5 },
        { 31, 8, 35, 1 }, { 32, 3, 18, 8 }, { 32, 8, 25, 8 },
        { 33, 4, 20, 8 }, { 33, 8, 23, 8 }, { 34, 4, 24, 8 },
    };

    origin3800_racks("origin3800-416p", racks, 13, metas, 10,
                     repeats, 2,
                     SGI_UNRESERVED_RAM("106496M"), links, ARRAY_SIZE(links));
}

/* Table 2-29: 14 racks, 38 routers, MetaRouters where a rack holds one. */
static void test_origin3800_448p_racks(void)
{
    static const unsigned int racks[] = {
        1, 2, 3, 4, 11, 12, 13, 14, 5, 6, 7, 15, 16, 17,
    };
    static const unsigned int metas[] = {
        2, 3, 4, 12, 13, 14, 5, 6, 15, 16,
    };
    static const unsigned int repeats[] = {
        4, 14,
    };
    /* Port 7 joins neighbouring racks; port 8 goes up to a MetaRouter. */
    static const RouterLink links[] = {
        { 0, 7, 2, 7 }, { 1, 7, 3, 7 }, { 4, 7, 6, 7 }, { 5, 7, 7, 7 },
        { 8, 7, 10, 7 }, { 9, 7, 11, 7 }, { 12, 7, 14, 7 },
        { 13, 7, 15, 7 }, { 16, 7, 18, 7 }, { 17, 7, 19, 7 },
        { 22, 7, 24, 7 }, { 23, 7, 25, 7 }, { 28, 7, 13, 8 },
        { 29, 7, 15, 8 }, { 30, 7, 35, 6 }, { 35, 7, 27, 8 },
        { 0, 8, 28, 3 }, { 1, 8, 31, 7 }, { 2, 8, 29, 3 }, { 3, 8, 32, 7 },
        { 5, 8, 31, 8 }, { 7, 8, 32, 8 }, { 8, 8, 31, 4 }, { 10, 8, 32, 4 },
        { 16, 8, 35, 3 }, { 17, 8, 37, 7 }, { 19, 8, 36, 7 },
        { 21, 8, 37, 8 }, { 22, 8, 37, 4 }, { 28, 1, 30, 8 },
        { 28, 2, 30, 1 }, { 28, 4, 4, 8 }, { 28, 5, 30, 2 },
        { 28, 6, 30, 3 }, { 28, 8, 9, 8 }, { 29, 1, 34, 1 },
        { 29, 2, 34, 2 }, { 29, 4, 6, 8 }, { 29, 8, 11, 8 },
        { 30, 4, 35, 1 }, { 30, 5, 35, 2 }, { 30, 6, 35, 5 },
        { 31, 1, 33, 4 }, { 31, 2, 33, 5 }, { 31, 3, 12, 8 },
        { 31, 5, 33, 6 }, { 31, 6, 33, 7 }, { 32, 1, 36, 1 },
        { 32, 2, 36, 2 }, { 32, 3, 14, 8 }, { 33, 1, 37, 2 },
        { 33, 2, 37, 5 }, { 33, 3, 37, 6 }, { 33, 8, 37, 1 },
        { 34, 3, 18, 8 }, { 34, 8, 25, 8 }, { 35, 4, 20, 8 },
        { 35, 8, 23, 8 }, { 36, 4, 24, 8 }, { 37, 3, 26, 8 },
    };

    origin3800_racks("origin3800-448p", racks, 14, metas, 10,
                     repeats, 2,
                     SGI_UNRESERVED_RAM("114688M"), links, ARRAY_SIZE(links));
}

/* Table 2-30: 15 racks, 42 routers, MetaRouters where a rack holds one. */
static void test_origin3800_480p_racks(void)
{
    static const unsigned int racks[] = {
        1, 2, 3, 4, 11, 12, 13, 14, 5, 6, 7, 8, 15, 16, 17,
    };
    static const unsigned int metas[] = {
        2, 3, 4, 12, 13, 14, 5, 6, 7, 15, 16, 17,
    };
    static const unsigned int repeats[] = {
        4, 14, 5, 15,
    };
    /* Port 7 joins neighbouring racks; port 8 goes up to a MetaRouter. */
    static const RouterLink links[] = {
        { 0, 7, 2, 7 }, { 1, 7, 3, 7 }, { 4, 7, 6, 7 }, { 5, 7, 7, 7 },
        { 8, 7, 10, 7 }, { 9, 7, 11, 7 }, { 12, 7, 14, 7 },
        { 13, 7, 15, 7 }, { 16, 7, 18, 7 }, { 17, 7, 19, 7 },
        { 20, 7, 22, 7 }, { 21, 7, 23, 7 }, { 24, 7, 26, 7 },
        { 25, 7, 27, 7 }, { 30, 7, 13, 8 }, { 31, 7, 15, 8 },
        { 32, 7, 37, 6 }, { 37, 7, 29, 8 }, { 0, 8, 30, 3 },
        { 1, 8, 33, 7 }, { 2, 8, 31, 3 }, { 3, 8, 34, 7 }, { 5, 8, 33, 8 },
        { 7, 8, 34, 8 }, { 8, 8, 33, 4 }, { 10, 8, 34, 4 },
        { 16, 8, 37, 3 }, { 17, 8, 40, 7 }, { 18, 8, 38, 3 },
        { 19, 8, 41, 7 }, { 21, 8, 40, 8 }, { 23, 8, 41, 8 },
        { 24, 8, 40, 4 }, { 26, 8, 41, 4 }, { 30, 1, 32, 8 },
        { 30, 2, 32, 1 }, { 30, 4, 4, 8 }, { 30, 5, 32, 2 },
        { 30, 6, 32, 3 }, { 30, 8, 9, 8 }, { 31, 1, 36, 8 },
        { 31, 2, 36, 1 }, { 31, 4, 6, 8 }, { 31, 5, 36, 2 },
        { 31, 8, 11, 8 }, { 32, 4, 37, 1 }, { 32, 5, 37, 2 },
        { 32, 6, 37, 5 }, { 33, 1, 35, 4 }, { 33, 2, 35, 5 },
        { 33, 3, 12, 8 }, { 33, 5, 35, 6 }, { 33, 6, 35, 7 },
        { 34, 1, 39, 4 }, { 34, 2, 39, 5 }, { 34, 3, 14, 8 },
        { 34, 5, 39, 6 }, { 35, 1, 40, 2 }, { 35, 2, 40, 5 },
        { 35, 3, 40, 6 }, { 35, 8, 40, 1 }, { 36, 4, 38, 1 },
        { 36, 5, 38, 2 }, { 36, 6, 38, 5 }, { 37, 4, 20, 8 },
        { 37, 8, 25, 8 }, { 38, 4, 22, 8 }, { 38, 8, 27, 8 },
        { 39, 1, 41, 2 }, { 39, 2, 41, 5 }, { 39, 8, 41, 1 },
        { 40, 3, 28, 8 },
    };

    origin3800_racks("origin3800-480p", racks, 15, metas, 12,
                     repeats, 4,
                     SGI_UNRESERVED_RAM("122880M"), links, ARRAY_SIZE(links));
}

/* Table 2-31: 16 racks, 44 routers, MetaRouters where a rack holds one. */
static void test_origin3800_512p_racks(void)
{
    static const unsigned int racks[] = {
        1, 2, 3, 4, 11, 12, 13, 14, 5, 6, 7, 8, 15, 16, 17, 18,
    };
    static const unsigned int metas[] = {
        2, 3, 4, 12, 13, 14, 5, 6, 7, 15, 16, 17,
    };
    static const unsigned int repeats[] = {
        4, 14, 5, 15,
    };
    /* Port 7 joins neighbouring racks; port 8 goes up to a MetaRouter. */
    static const RouterLink links[] = {
        { 0, 7, 2, 7 }, { 1, 7, 3, 7 }, { 4, 7, 6, 7 }, { 5, 7, 7, 7 },
        { 8, 7, 10, 7 }, { 9, 7, 11, 7 }, { 12, 7, 14, 7 },
        { 13, 7, 15, 7 }, { 16, 7, 18, 7 }, { 17, 7, 19, 7 },
        { 20, 7, 22, 7 }, { 21, 7, 23, 7 }, { 24, 7, 26, 7 },
        { 25, 7, 27, 7 }, { 28, 7, 30, 7 }, { 29, 7, 31, 7 },
        { 32, 7, 13, 8 }, { 33, 7, 15, 8 }, { 34, 7, 39, 6 },
        { 38, 7, 40, 6 }, { 39, 7, 29, 8 }, { 40, 7, 31, 8 },
        { 0, 8, 32, 3 }, { 1, 8, 35, 7 }, { 2, 8, 33, 3 }, { 3, 8, 36, 7 },
        { 5, 8, 35, 8 }, { 7, 8, 36, 8 }, { 8, 8, 35, 4 }, { 10, 8, 36, 4 },
        { 16, 8, 39, 3 }, { 17, 8, 42, 7 }, { 18, 8, 40, 3 },
        { 19, 8, 43, 7 }, { 21, 8, 42, 8 }, { 23, 8, 43, 8 },
        { 24, 8, 42, 4 }, { 26, 8, 43, 4 }, { 32, 1, 34, 8 },
        { 32, 2, 34, 1 }, { 32, 4, 4, 8 }, { 32, 5, 34, 2 },
        { 32, 6, 34, 3 }, { 32, 8, 9, 8 }, { 33, 1, 38, 8 },
        { 33, 2, 38, 1 }, { 33, 4, 6, 8 }, { 33, 5, 38, 2 },
        { 33, 6, 38, 3 }, { 33, 8, 11, 8 }, { 34, 4, 39, 1 },
        { 34, 5, 39, 2 }, { 34, 6, 39, 5 }, { 35, 1, 37, 4 },
        { 35, 2, 37, 5 }, { 35, 3, 12, 8 }, { 35, 5, 37, 6 },
        { 35, 6, 37, 7 }, { 36, 1, 41, 4 }, { 36, 2, 41, 5 },
        { 36, 3, 14, 8 }, { 36, 5, 41, 6 }, { 36, 6, 41, 7 },
        { 37, 1, 42, 2 }, { 37, 2, 42, 5 }, { 37, 3, 42, 6 },
        { 37, 8, 42, 1 }, { 38, 4, 40, 1 }, { 38, 5, 40, 2 },
        { 38, 6, 40, 5 }, { 39, 4, 20, 8 }, { 39, 8, 25, 8 },
        { 40, 4, 22, 8 }, { 40, 8, 27, 8 }, { 41, 1, 43, 2 },
        { 41, 2, 43, 5 }, { 41, 3, 43, 6 }, { 41, 8, 43, 1 },
        { 42, 3, 28, 8 }, { 43, 3, 30, 8 },
    };

    origin3800_racks("origin3800-512p", racks, 16, metas, 12,
                     repeats, 4,
                     SGI_UNRESERVED_RAM("131072M"), links, ARRAY_SIZE(links));
}

/*
 * The catalogue's Origin 3900 of 4 to 32 Cx-bricks. The table below is
 * written from the partitioning guide's figures; the R-brick ports are the
 * model's choice. Modules 0 to n - 1 are the Cx-bricks, then the R-bricks,
 * each in the order of their ids as text (cx10 before cx2), then the I-brick.
 */
typedef struct CxCable {
    unsigned int cx_or_r, port, peer_cx_or_r, peer_port;
} CxCable;

/* R-brick id j is 0 to 23; the others are Cx-bricks, by number. */
#define CX_R(j) (0x100 + (j))

static unsigned int cx_rbrick_count(unsigned int n)
{
    return n == 4 ? 0 : n <= 8 ? 2 : 4;
}

static gint cx_id_text_order(gconstpointer a, gconstpointer b)
{
    return strcmp(*(const char * const *)a, *(const char * const *)b);
}

/* The ids of the R-bricks the topology has, in module order. */
static void cx_rbrick_ids(unsigned int n, unsigned int *ids, unsigned int *nr)
{
    g_autoptr(GPtrArray) names = g_ptr_array_new_with_free_func(g_free);
    unsigned int cols = (n + 3) / 4, count = 0;

    if (n <= 16) {
        for (unsigned int j = 0; j < cx_rbrick_count(n); j++) {
            g_ptr_array_add(names, g_strdup_printf("rbrick%u", j));
        }
    } else {
        for (unsigned int j = 0; j < cols; j++) {
            g_ptr_array_add(names, g_strdup_printf("rbrick%u", j));
            g_ptr_array_add(names, g_strdup_printf("rbrick%u", 8 + j));
        }
        for (unsigned int j = 16; j < 24; j++) {
            g_ptr_array_add(names, g_strdup_printf("rbrick%u", j));
        }
    }
    g_ptr_array_sort(names, cx_id_text_order);
    for (; count < names->len; count++) {
        ids[count] = atoi((const char *)names->pdata[count] + 6);
    }
    *nr = count;
}

static unsigned int cx_module(unsigned int n, unsigned int who)
{
    unsigned int ids[24], nr;

    if (who < 0x100) {
        g_autofree char *mine = g_strdup_printf("cx%u", who);
        unsigned int before = 0;

        for (unsigned int j = 0; j < n; j++) {
            g_autofree char *other = g_strdup_printf("cx%u", j);

            before += strcmp(other, mine) < 0;
        }
        return before;
    }
    cx_rbrick_ids(n, ids, &nr);
    for (unsigned int i = 0; i < nr; i++) {
        if (ids[i] == who - 0x100) {
            return n + i;
        }
    }
    g_assert_not_reached();
}

/* The external cables of n Cx-bricks, as the guide draws their sizes. */
static unsigned int cx_cables(unsigned int n, CxCable *c)
{
    unsigned int k = 0, cols = (n + 3) / 4;

    for (unsigned int i = 0; i < n; i += 2) {
        c[k++] = (CxCable){ i, 1, i + 1, 1 };
        c[k++] = (CxCable){ i, 6, i + 1, 6 };
    }
    if (n == 4) {
        c[k++] = (CxCable){ 0, 7, 2, 7 };
        c[k++] = (CxCable){ 1, 7, 3, 7 };
        c[k++] = (CxCable){ 0, 8, 3, 8 };
        c[k++] = (CxCable){ 1, 8, 2, 8 };
    } else if (n <= 8) {
        for (unsigned int i = 0; i < n; i++) {
            c[k++] = (CxCable){ i, 7, CX_R(0), i + 1 };
            c[k++] = (CxCable){ i, 8, CX_R(1), i + 1 };
        }
    } else if (n <= 16) {
        /* Even-numbered Cx-bricks on R-bricks 2 and 3, odd ones on 0 and 1. */
        for (unsigned int i = 0; i < n; i++) {
            c[k++] = (CxCable){ i, 7, CX_R(i % 2 ? 0 : 2), i / 2 + 1 };
            c[k++] = (CxCable){ i, 8, CX_R(i % 2 ? 1 : 3), i / 2 + 1 };
        }
    } else {
        /* Two planes; four Cx-bricks share a level-2 R-brick in each. */
        for (unsigned int i = 0; i < n; i++) {
            c[k++] = (CxCable){ i, 7, CX_R(i / 4), i % 4 + 1 };
            c[k++] = (CxCable){ i, 8, CX_R(8 + i / 4), i % 4 + 1 };
        }
        for (unsigned int plane = 0; plane < 2; plane++) {
            for (unsigned int j = 0; j < cols; j++) {
                for (unsigned int t = 0; t < 4; t++) {
                    c[k++] = (CxCable){ CX_R(8 * plane + j), 5 + t,
                                        CX_R(16 + 4 * plane + t), j + 1 };
                }
            }
        }
    }
    return k;
}

static char *cx_router_path(unsigned int n, unsigned int who)
{
    return g_strdup_printf("/machine/module%u/router", cx_module(n, who));
}

/*
 * Every Cx router has its four node links on ports 2 to 5, and each cable
 * is one object at both ends; an R-brick is a MetaRouter (role 0xe), a Cx
 * router ordinary, and an R-brick port no cable names is empty. Built and
 * not run, so the unreserved RAM is never touched.
 */
static void origin3900_cx(unsigned int n)
{
    if (sgi_skip_if_host_too_small(4 * n)) {
        return;
    }

    g_autofree char *topology = g_strdup_printf("origin3900-%ucx", n);
    g_autofree char *ram = g_strdup_printf(SGI_UNRESERVED_RAM("%uM"),
                                           1024 * 4 * n);
    g_autofree char *prom = zero_prom_file("sn-builder-o3900-cx-XXXXXX");
    g_autofree unsigned int *per_node = g_new0(unsigned int, 4 * n);
    unsigned int ids[24], nr, count, routers, total = 0;
    CxCable cables[192];
    QTestState *qts;

    cx_rbrick_ids(n, ids, &nr);
    count = cx_cables(n, cables);
    g_assert_cmpuint(count, <=, G_N_ELEMENTS(cables));
    routers = n + nr;
    g_assert_cmpuint(nr, ==, n <= 16 ? cx_rbrick_count(n) :
                     2 * ((n + 3) / 4) + 8);
    qts = qtest_initf("-M origin3000,topology=%s -cpu R16000 -smp %u "
                      "%s -bios %s -nodefaults -display none",
                      topology, 16 * n, ram, prom);
    for (unsigned int router = 0; router < routers; router++) {
        g_autofree char *chip = g_strdup_printf("/machine/module%u/router",
                                                router);
        unsigned int expected_ports = 0, cabled = 0;

        for (unsigned int i = 0; i < count; i++) {
            expected_ports += (cx_module(n, cables[i].cx_or_r) == router) +
                              (cx_module(n, cables[i].peer_cx_or_r) == router);
        }
        g_assert_cmpuint(qom_get_uint(qts, chip, "role"), ==,
                         router < n ? 0xf : 0xe);
        for (unsigned int port = 1; port <= 8; port++) {
            g_autofree char *name = g_strdup_printf("port%u-cable", port);
            g_autofree char *cable = qom_get_str(qts, chip, name);

            cabled += cable[0] != '\0';
            if (router < n && port >= 2 && port <= 5) {
                /* A node link, not a cable to another router. */
                g_assert_cmpstr(cable, !=, "");
            }
        }
        /* Cx: four node links on top of its external cables. */
        g_assert_cmpuint(cabled, ==, expected_ports + (router < n ? 4 : 0));
    }
    for (unsigned int i = 0; i < count; i++) {
        g_autofree char *a = cx_router_path(n, cables[i].cx_or_r);
        g_autofree char *b = cx_router_path(n, cables[i].peer_cx_or_r);
        g_autofree char *an = g_strdup_printf("port%u-cable", cables[i].port);
        g_autofree char *bn = g_strdup_printf("port%u-cable",
                                              cables[i].peer_port);
        g_autofree char *cable = qom_get_str(qts, a, an);
        g_autofree char *far = qom_get_str(qts, b, bn);

        g_assert_cmpstr(cable, !=, "");
        g_assert_cmpstr(cable, ==, far);
    }
    if (n > 8) {
        /* Partitions of eight stripe over racks 1 to 4, at bays 4U apart. */
        for (unsigned int i = 0; i < n; i++) {
            g_autofree char *l1 = g_strdup_printf("/machine/module%u/l1",
                                                  cx_module(n, i));

            expect_l1_location(qts, l1, 1 + (i % 8) / 2,
                               7 + 8 * (i / 8) + 4 * (i % 2));
        }
    }
    /* The PROM keys hubs and routers by serial: one shared index merges. */
    for (unsigned int i = 0; i < n; i++) {
        g_autofree char *l1 = g_strdup_printf("/machine/module%u/l1",
                                              cx_module(n, i));
        g_autofree char *rl1 = g_strdup_printf("/machine/module%u/router-l1",
                                               cx_module(n, i));
        uint64_t index = qom_get_uint(qts, l1, "identity-index");

        g_assert_cmpuint(qom_get_uint(qts, rl1, "identity-index"), ==, index);
        for (unsigned int j = 0; j < i; j++) {
            g_autofree char *other = g_strdup_printf("/machine/module%u/l1",
                                                     cx_module(n, j));

            g_assert_cmpuint(qom_get_uint(qts, other, "identity-index"), !=,
                             index);
        }
    }
    /*
     * The PROM's module for node board p of a letter-6 brick: its rack and
     * bay from 0x0003 plus p from 0x000e. No two boards may share one; the
     * router window names its brick's slot and letter.
     */
    for (unsigned int i = 0; i < n; i++) {
        g_autofree char *l1 = g_strdup_printf("/machine/module%u/l1",
                                              cx_module(n, i));
        g_autofree char *rl1 = g_strdup_printf("/machine/module%u/router-l1",
                                               cx_module(n, i));
        uint64_t rack = qom_get_uint(qts, l1, "rack");
        uint64_t bay = qom_get_uint(qts, l1, "bay");

        g_assert_cmphex(qom_get_uint(qts, l1, "brick-type-code"), ==, 0x36);
        g_assert_cmphex(qom_get_uint(qts, rl1, "brick-type-code"), ==, 0x36);
        expect_l1_location(qts, rl1, rack, bay);
        g_assert_cmpuint(bay + 3, <=, 63);
        for (unsigned int j = 0; j < i; j++) {
            g_autofree char *other = g_strdup_printf("/machine/module%u/l1",
                                                     cx_module(n, j));
            uint64_t other_bay = qom_get_uint(qts, other, "bay");

            if (qom_get_uint(qts, other, "rack") == rack) {
                g_assert_true(other_bay + 3 < bay || bay + 3 < other_bay);
            }
        }
    }
    count_cpus_per_node(qts, per_node, 4 * n);
    for (unsigned int node = 0; node < 4 * n; node++) {
        g_assert_cmpuint(per_node[node], ==, 4);
        total += per_node[node];
    }
    g_assert_cmpuint(total, ==, 16 * n);
    qtest_quit(qts);
    g_unlink(prom);
}

static void test_origin3900_cx(gconstpointer data)
{
    origin3900_cx(GPOINTER_TO_UINT(data));
}

/*
 * The catalogue's Onyx 3400 with InfiniteReality3: four C-bricks, an I-brick
 * on c0 and an N-brick on c1 to c3. Each I/O brick has a controller that
 * every C-brick cabled to it reaches, and each C-brick whose chip has a
 * pipe on its other port carries that pipe's G-brick slot number (25 for
 * G-brick 0, 28 for G-brick 1), which its I/O brick's attached-brick reply
 * names. All four pipes are cabled: the I-brick's second port carries pipe
 * 0 of G-brick 0 and the N-brick's chips the other three.
 */
static void test_onyx3400_ir_io_brick_l1s(void)
{
    QTestState *qts = origin3000_ro_pool_get("onyx3400-ir", "R12000", 16, 2048);
    static const unsigned int gfx_bays[] = { 25, 25, 28, 28 };
    g_autofree char *c0_io = NULL, *c1_io = NULL, *c2_io = NULL,
                    *c3_io = NULL;

    for (size_t i = 0; i < ARRAY_SIZE(gfx_bays); i++) {
        g_autofree char *path = g_strdup_printf("/machine/node%zu/l1", i);

        g_assert_cmpuint(qom_get_uint(qts, path, "io-gfx-bay"), ==,
                         gfx_bays[i]);
    }
    c0_io = qom_get_str(qts, "/machine/node0/l1", "io-peer");
    c1_io = qom_get_str(qts, "/machine/node1/l1", "io-peer");
    c2_io = qom_get_str(qts, "/machine/node2/l1", "io-peer");
    c3_io = qom_get_str(qts, "/machine/node3/l1", "io-peer");
    {
        g_autofree char *ibrick = qom_get_str(qts, c0_io, "brick-type");
        g_autofree char *nbrick = qom_get_str(qts, c1_io, "brick-type");

        g_assert_cmpstr(ibrick, ==, "ibrick");
        g_assert_cmpstr(nbrick, ==, "nbrick");
    }
    assert_l1_revision(qts, c0_io, 1, 44, 0);
    assert_l1_revision(qts, c1_io, 1, 44, 0);
    g_assert_cmpstr(c1_io, !=, c0_io);
    g_assert_cmpstr(c2_io, ==, c1_io);
    g_assert_cmpstr(c3_io, ==, c1_io);
}

/*
 * The Onyx 3000's V-brick has an L1 of its own, reached from the second
 * C-brick, and its XBridge answers at both PCI heads with nothing on them.
 * The stock PROM builds the brick's I/O records from the heads, so a head
 * that decodes to nothing leaves a graphics board with no brick of its own.
 */
static void test_onyx3000_vbrick_l1_and_heads(void)
{
    QTestState *qts = origin3000_ro_pool_get("onyx3000", "R12000", 8, 1024);
    uint32_t value = 0;

    {
        g_autofree char *c0_io = qom_get_str(qts, "/machine/node0/l1",
                                             "io-peer");
        g_autofree char *c1_io = qom_get_str(qts, "/machine/node1/l1",
                                             "io-peer");
        g_autofree char *c0_profile = qom_get_str(qts, c0_io, "brick-type");
        g_autofree char *c1_profile = qom_get_str(qts, c1_io, "brick-type");

        g_assert_cmpstr(c0_profile, ==, "ibrick");
        g_assert_cmpstr(c1_profile, ==, "vbrick");
        g_assert_cmpuint(qom_get_uint(qts, c1_io, "bay"), ==, 10);
        /* A topology that numbers no rack leaves it at the default. */
        g_assert_cmpuint(qom_get_uint(qts, c1_io, "rack"), ==, 1);
        /*
         * The V-brick's boards take the I-brick's serial letters, so its
         * instance differs from the I-brick's.
         */
        g_assert_cmpuint(qom_get_uint(qts, c1_io, "identity-index"), !=,
                         qom_get_uint(qts, c0_io, "identity-index"));
        /* Every brick's L1 takes the catalogue's firmware revision. */
        assert_l1_revision(qts, "/machine/node1/l1", 1, 44, 0);
        assert_l1_revision(qts, c0_io, 1, 44, 0);
        assert_l1_revision(qts, c1_io, 1, 44, 0);
    }
    /* The V-brick's heads (widgets 14 and 15) answer from the C-brick. */
    for (unsigned int widget = 14; widget <= 15; widget++) {
        g_assert_true(nasid_test_cpu_readl(qts, 4,
                                           CBRICK_WIDGET(widget) + 4,
                                           &value));
        g_assert_cmphex(value, !=, UINT32_MAX);
    }
}

/*
 * The catalogue's Origin 3900: one Cx-brick whose four IP53 node boards
 * share one L1 that serves each on its own link, an I-brick on node board
 * 0's XIO cable, and R16000 processors on every board. The brick is named
 * 001c07, its boards take slots 7 to 10, and the L1 reaches the I-brick.
 */
static void test_origin3900_cx_brick(void)
{
    QTestState *qts = origin3000_ro_pool_get("origin3900-ip53", "R16000", 16,
                                             4096);

    {
        g_autofree char *profile = qom_get_str(qts, "/machine/module0/l1",
                                               "brick-type");
        g_autofree char *io_peer = qom_get_str(qts, "/machine/module0/l1",
                                               "io-peer");
        g_autofree char *io_profile = qom_get_str(qts, io_peer, "brick-type");

        g_assert_cmpstr(profile, ==, "cxbrick");
        g_assert_cmpuint(qom_get_uint(qts, "/machine/module0/l1", "bay"), ==,
                         7);
        g_assert_cmpuint(qom_get_uint(qts, "/machine/module0/l1", "boards"),
                         ==, 0xf);
        g_assert_cmpuint(qom_get_uint(qts, "/machine/module0/l1",
                                      "brick-type-code"), ==, 0x36);
        g_assert_cmpstr(io_profile, ==, "ibrick");
        /* The Cx-brick's L1 reports the catalogue's firmware revision. */
        assert_l1_revision(qts, "/machine/module0/l1", 1, 44, 0);
    }
    {
        /*
         * The launch names no R16000 property: the Cx-brick node boards
         * fit every processor with their own reset mode and cache.
         */
        g_autoptr(QDict) response = qtest_qmp(
            qts, "{'execute':'query-cpus-fast'}");
        const QListEntry *entry;
        unsigned int cpu_count = 0;

        QLIST_FOREACH_ENTRY(qdict_get_qlist(response, "return"), entry) {
            const char *path = qdict_get_str(
                qobject_to(QDict, qlist_entry_obj(entry)), "qom-path");

            g_assert_cmphex(qom_get_uint(qts, path, "reset-mode"), ==,
                            0x009cad85);
            cpu_count++;
        }
        g_assert_cmpuint(cpu_count, ==, 16);
    }
    /* The machine's l1-revision replaces it, as on the other bricks. */
    qts = ro_pool_getf(
        "-M origin3000,topology=origin3900-ip53,l1-revision=1.9.3 "
        "-cpu R16000 -smp 16 " SGI_UNRESERVED_RAM("4096M")
        " -bios %s -nodefaults -display none",
        shared_blank_file(ORIGIN3200_PROM_SIZE));
    assert_l1_revision(qts, "/machine/module0/l1", 1, 9, 3);
}

/*
 * The Origin 3900 with a memory-only node board: board 3 has a Bedrock and
 * memory and no processor, the brick's L1 serves all four boards, and the
 * machine runs the 12 processors of boards 0 to 2.
 */
static QTestState *origin3900_memory_node_start(char **prom)
{
    g_autofree uint8_t *image = g_malloc0(ORIGIN3200_PROM_SIZE);
    g_autoptr(GError) error = NULL;
    int fd = g_file_open_tmp("sn-builder-memory-node-prom-XXXXXX", prom,
                             &error);

    g_assert_no_error(error);
    g_assert_cmpint(write(fd, image, ORIGIN3200_PROM_SIZE), ==,
                    ORIGIN3200_PROM_SIZE);
    g_assert_cmpint(close(fd), ==, 0);
    return qtest_initf(
        "-M origin3000,topology=origin3900-memory-node -cpu R16000 "
        "-smp 12 -m 4096 -bios %s -nodefaults -display none -S", *prom);
}

static void test_origin3900_memory_node(void)
{
    g_autofree char *prom = NULL;
    QTestState *qts = origin3900_memory_node_start(&prom);
    g_autoptr(QDict) response = NULL;

    response = qtest_qmp(qts, "{'execute':'query-cpus-fast'}");

    g_assert_cmpuint(qlist_size(qdict_get_qlist(response, "return")), ==, 12);
    for (unsigned int node = 0; node < 4; node++) {
        g_autofree char *path = g_strdup_printf("/machine/node%u", node);

        g_assert_cmpuint(qom_get_uint(qts, path, "nr-cpus"), ==,
                         node < 3 ? 4 : 0);
    }
    g_assert_cmpuint(qom_get_uint(qts, "/machine/module0/l1", "boards"), ==,
                     0xf);
    g_assert_cmpuint(qom_get_uint(qts, "/machine/module0/l1",
                                  "compute-boards"), ==, 0x7);
    qtest_quit(qts);
    g_unlink(prom);
}

/*
 * The firmware's setup code reads a memory-only node's I/O link status and
 * records a hub diagnostic, which leaves the boot summary's diagnostic
 * results empty, when bits 13:12 are 0 or 1. Board 3 has no I/O brick, so
 * its link reads bit 13 clear (the uncabled value is inferred, not
 * measured); board 0, cabled to the I-brick, reads it set. Board 0 reads
 * its own register directly and board 3's with a vector read over the
 * router (port 5), since nothing runs on board 3.
 */
#define ORIGIN3900_MEMORY_NODE_ROUTE 0x5
#define ORIGIN3900_II_LINK_STATUS_OFFSET UINT64_C(0x400128)

static uint64_t origin3900_memory_node_vector_read(QTestState *qts,
                                                   uint64_t offset)
{
    (void)qtest_readq(qts, MEMORY_NODE_LB_LOCAL + 0x60c038);
    qtest_writeq(qts, MEMORY_NODE_LB_LOCAL + 0x60c008,
                 ORIGIN3900_MEMORY_NODE_ROUTE);
    qtest_writeq(qts, MEMORY_NODE_LB_LOCAL + 0x60c010, 0);
    qtest_writeq(qts, MEMORY_NODE_LB_LOCAL + 0x60c000,
                 (offset & UINT64_C(0xfffff8)) | (UINT64_C(0x1c8) << 40));
    g_assert_cmphex(qtest_readq(qts, MEMORY_NODE_LB_LOCAL + 0x60c020) >> 63,
                    ==, 1);
    return qtest_readq(qts, MEMORY_NODE_LB_LOCAL + 0x60c030);
}

static void test_origin3900_memory_node_ii_link(void)
{
    g_autofree char *prom = NULL;
    QTestState *qts = origin3900_memory_node_start(&prom);
    uint64_t board0 = 0, board3;

    g_assert_true(nasid_test_cpu_readq(qts, 0, ORIGIN3200_II_LINK_STATUS,
                                       &board0));
    board3 = origin3900_memory_node_vector_read(
        qts, ORIGIN3900_II_LINK_STATUS_OFFSET);
    g_assert_cmphex((board0 >> 12) & 3, >=, 2);
    g_assert_cmphex((board3 >> 12) & 3, <, 2);
    /* Board 3's word is a real II's: only the link bit differs. */
    g_assert_cmphex(board3 | (UINT64_C(1) << 13), ==, board0);
    qtest_quit(qts);
    g_unlink(prom);
}

/*
 * The model-only Origin 3200 with an I-brick on each C-brick (not a
 * documented configuration). Each C-brick's L1 reaches its own I-brick, both
 * keep widgets 14 and 15, and the two I-bricks take distinct identity
 * indexes: with one shared base I/O identity the stock PROM merges the two
 * hubs into one.
 */
static void test_origin3200_two_ibricks(void)
{
    g_autofree char *prom = NULL;
    g_autofree uint8_t *image = g_malloc0(ORIGIN3200_PROM_SIZE);
    g_autoptr(GError) error = NULL;
    int fd = g_file_open_tmp("sn-builder-two-ibricks-prom-XXXXXX", &prom,
                             &error);
    QTestState *qts;

    g_assert_no_error(error);
    g_assert_cmpint(write(fd, image, ORIGIN3200_PROM_SIZE), ==,
                    ORIGIN3200_PROM_SIZE);
    g_assert_cmpint(close(fd), ==, 0);
    qts = qtest_initf("-M origin3000,topology=origin3200-two-ibricks "
                      "-cpu R12000 -smp 8 -m 1024 -bios %s -nodefaults "
                      "-display none -S", prom);
    for (unsigned int node = 0; node < 2; node++) {
        g_autofree char *l1 = g_strdup_printf("/machine/node%u/l1", node);
        g_autofree char *io_peer = qom_get_str(qts, l1, "io-peer");
        g_autofree char *module = g_strdup_printf("/machine/module%u/l1",
                                                  node + 2);

        g_assert_cmpstr(io_peer, ==, module);
        g_assert_cmpstr(qom_get_str(qts, io_peer, "brick-type"), ==, "ibrick");
        g_assert_cmpuint(qom_get_uint(qts, io_peer, "identity-index"), ==,
                         node + 2);
    }
    /*
     * The second I-brick's NIC takes the next address; the catalogue's
     * nic-index for its firmware board carries the same offset.
     */
    for (unsigned int brick = 0; brick < 2; brick++) {
        g_autofree char *l1 = g_strdup_printf("/machine/module%u/l1",
                                              brick + 2);
        g_autofree char *io7 = g_strdup_printf("/machine/module%u/io7",
                                               brick + 2);
        g_autofree char *base = qom_get_str(qts, "/machine/module2/l1",
                                            "mac");
        g_autofree char *want = NULL;
        unsigned int mac[6];

        g_assert_cmpint(sscanf(base, "%x:%x:%x:%x:%x:%x", &mac[0], &mac[1],
                               &mac[2], &mac[3], &mac[4], &mac[5]), ==, 6);
        want = g_strdup_printf("%02x:%02x:%02x:%02x:%02x:%02x", mac[0],
                               mac[1], mac[2], mac[3], mac[4], mac[5] + brick);
        g_assert_cmpstr(qom_get_str(qts, l1, "mac"), ==, want);
        g_assert_cmpstr(qom_get_str(qts, io7, "ioc3-mac"), ==, want);
    }
    expect_l1_location(qts, "/machine/module2/l1", 1, 14);
    g_assert_cmpuint(qom_get_uint(qts, "/machine/module3/l1", "bay"), !=, 14);
    g_assert_cmpuint(qom_get_uint(qts, "/machine/module3/l1", "rack"), ==, 1);
    qtest_quit(qts);
    /*
     * One I-brick keeps the shared index, so the single-I-brick entry is
     * unchanged.
     */
    qts = qtest_initf("-M origin3000,topology=origin3200 -cpu R12000 "
                      "-smp 8 -m 1024 -bios %s -nodefaults -display none -S",
                      prom);
    g_assert_cmpuint(qom_get_uint(qts, "/machine/module2/l1",
                                  "identity-index"), ==, 0);
    qtest_quit(qts);
    g_unlink(prom);
}

/*
 * The stock PROM turns a router L1's serial text into the number it writes to
 * scratch 0, reading the characters as digits of a base 36 number, and the
 * register keeps the serial in bits 47:0 beside the booted flag (bit 63) and
 * the local identifier (bits 62:56). A serial of up to nine letters and
 * digits stays below 2^48. A longer one, or one with a hyphen, wraps through
 * the whole register: a router with the text "model-module-10" read back to
 * the PROM as already booted, with a local identifier it never set.
 */
static void assert_serial_fits_router_scratch(QTestState *qts,
                                              const char *path)
{
    g_autofree char *serial = qom_get_str(qts, path, "brick-serial");

    g_assert_cmpuint(strlen(serial), >=, 1);
    g_assert_cmpuint(strlen(serial), <=, 9);
    for (const char *c = serial; *c; c++) {
        g_assert_true(g_ascii_isalnum(*c));
    }
}

/*
 * The resident memory of the QEMU process behind qts, in KiB, or 0 where
 * /proc does not say.
 */
static uint64_t process_rss_kib(QTestState *qts)
{
    g_autofree char *path = g_strdup_printf("/proc/%d/status",
                                            (int)qtest_pid(qts));
    g_autofree char *text = NULL;
    const char *line;

    if (!g_file_get_contents(path, &text, NULL, NULL)) {
        return 0;
    }
    line = strstr(text, "VmRSS:");
    return line ? g_ascii_strtoull(line + strlen("VmRSS:"), NULL, 10) : 0;
}

/*
 * The Origin 3200 with an X-brick on the second C-brick: its XBridge sits at
 * host port A of c1's II, c0's chip a different one (bricks.rst, xbrick).
 */
static void test_origin3200_xbrick(void)
{
    g_autofree char *prom = zero_prom_file("sn-builder-xbrick-prom-XXXXXX");
    QTestState *qts;
    uint32_t identity = 0;

    qts = qtest_initf("-M origin3000,topology=origin3200-xbrick "
                      "-cpu R12000 -smp 8 -m 1024 -bios %s -nodefaults "
                      "-display none -S", prom);
    for (unsigned int node = 0; node < 2; node++) {
        g_autofree char *l1 = g_strdup_printf("/machine/node%u/l1", node);
        g_autofree char *io_peer = qom_get_str(qts, l1, "io-peer");
        g_autofree char *module = g_strdup_printf("/machine/module%u/l1",
                                                  node + 2);

        g_assert_cmpstr(io_peer, ==, module);
        g_assert_cmpstr(qom_get_str(qts, io_peer, "brick-type"), ==,
                        node ? "vbrick" : "ibrick");
    }
    g_assert_cmpuint(qom_get_uint(qts, "/machine/module3/l1", "bay"), ==, 11);
    /* Each host port A reaches its own brick's XBridge, and only it. */
    g_assert_true(cbrick_bedrock_links(qts, "node0", 0xa));
    g_assert_true(cbrick_bedrock_links(qts, "node1", 0xa));
    g_assert_cmpstr(qom_child_type(qts, "/machine/module3", "xbridge"), ==,
                    "sgi-xbridge");
    g_assert_true(nasid_test_cpu_readl(qts, 4, CBRICK_WIDGET(0xa) + 4,
                                       &identity));
    g_assert_cmphex((identity >> 12) & 0xffff, ==, 0xd000);
    for (unsigned int widget = 8; widget < 16; widget++) {
        if (widget == 0xa || widget == 0xe || widget == 0xf) {
            continue;
        }
        g_assert_false(cbrick_bedrock_links(qts, "node1", widget));
    }
    qtest_quit(qts);
    g_unlink(prom);
}

/*
 * The Origin 3200 with a P-brick on the second C-brick: U0's crossbar at the
 * host port and a bridge on ports 8, 9, C and D (bricks.rst, pbrick).
 */
static void test_origin3200_pbrick(void)
{
    g_autofree char *prom = zero_prom_file("sn-builder-pbrick-prom-XXXXXX");
    static const unsigned int bridges[] = { 8, 9, 0xc, 0xd };
    QTestState *qts;
    uint32_t identity = 0;

    qts = qtest_initf("-M origin3000,topology=origin3200-with-pbrick "
                      "-cpu R12000 -smp 8 -m 8192 -bios %s -nodefaults "
                      "-display none -S", prom);
    g_assert_cmpstr(qom_get_str(qts, "/machine/module2/l1", "brick-type"), ==,
                    "pbrick");
    g_assert_true(cbrick_bedrock_links(qts, "node1", 0xa));
    for (unsigned int i = 0; i < G_N_ELEMENTS(bridges); i++) {
        unsigned int w = bridges[i];

        g_assert_true(cbrick_bedrock_links(qts, "node1", w));
        g_assert_false(cbrick_bedrock_links(qts, "node0", w));
        g_assert_true(nasid_test_cpu_readl(qts, 4, CBRICK_WIDGET(w) + 4,
                                           &identity));
        g_assert_cmphex((identity >> 12) & 0xffff, ==, 0xc002);
    }
    /* U0 itself answers at its host port, as a crossbar, not a bridge. */
    g_assert_true(nasid_test_cpu_readl(qts, 4, CBRICK_WIDGET(0xa) + 4,
                                       &identity));
    g_assert_cmphex((identity >> 12) & 0xffff, ==, 0xd000);
    /* No chained crossbar is built: a bridge's own ports hold no widget. */
    g_assert_false(cbrick_bedrock_links(qts, "node1", 0xb));
    qtest_quit(qts);
    g_unlink(prom);
}

/*
 * The Origin 3200 with a PX-brick on the second C-brick: the middle PIC's
 * crossbar and the lower and upper PICs (bricks.rst, pxbrick).
 */
static void test_origin3200_pxbrick(void)
{
    g_autofree char *prom = zero_prom_file("sn-builder-pxbrick-prom-XXXXXX");
    QTestState *qts;

    qts = qtest_initf("-M origin3000,topology=origin3200-with-pxbrick "
                      "-cpu R12000 -smp 8 -m 1024 -bios %s -nodefaults "
                      "-display none -S", prom);
    g_assert_cmpstr(qom_get_str(qts, "/machine/module2/l1", "brick-type"), ==,
                    "pxbrick");
    g_assert_cmpstr(qom_child_type(qts, "/machine/module2", "pic"), ==,
                    "sgi-pic");
    /* A PIC crossbar on the II makes the link read up, as an XBridge does. */
    g_assert_true(qtest_qom_get_bool(qts, "/machine/node1/bedrock",
                                     "xio-peer"));
    /* The outer PICs are the topology's two boards, each its own chip. */
    g_assert_cmpstr(qom_child_type(qts, "/machine/module2", "pxbrick-wc"),
                    ==, "sgi-pic");
    g_assert_cmpstr(qom_child_type(qts, "/machine/module2", "pxbrick-wd"),
                    ==, "sgi-pic");
    /* Only the C-brick the cable joins reaches the enclosure's widgets. */
    for (unsigned int w = 0xc; w <= 0xd; w++) {
        g_assert_true(cbrick_bedrock_links(qts, "node1", w));
        g_assert_false(cbrick_bedrock_links(qts, "node0", w));
    }
    qtest_quit(qts);
    g_unlink(prom);
}

static void ixbrick_write(QTestState *qts, unsigned int cpu, uint64_t address,
                          uint64_t value, unsigned int size)
{
    uint8_t bytes[8];

    for (unsigned int i = 0; i < size; i++) {
        bytes[i] = value >> (8 * (size - 1 - i));
    }
    g_assert_true(qtest_memwrite_cpu(qts, cpu, address, bytes, size));
}

static uint8_t ixbrick_readb(QTestState *qts, unsigned int cpu,
                             uint64_t address)
{
    uint8_t byte;

    g_assert_true(qtest_memread_cpu(qts, cpu, address, &byte, 1));
    return byte;
}

/*
 * The IX-brick's IOC4, behind the lower PIC (widget 12) of the node @cpu
 * sits on, answers a byte read in its timekeeper window and its clock
 * counts the virtual seconds the test steps. Returns false when no IOC4
 * answers there, so a caller can probe for the node.
 */
static bool ixbrick_timekeeper_runs(QTestState *qts, unsigned int cpu)
{
    const uint64_t io = UINT64_C(0x20000000000);
    const uint64_t widget = io + 12 * UINT64_C(0x1000000);
    const uint64_t config = widget + 0x20000 + 1 * 0x1000;
    const uint64_t memory = io + 0x20000000 + 0x01000000;
    uint32_t id = 0;

    if (!nasid_test_cpu_readl(qts, cpu, config, &id) || id != 0x100a10a9) {
        return false;
    }
    ixbrick_write(qts, cpu, widget + 0x20, 12, 8);
    ixbrick_write(qts, cpu, widget + 0x80, (UINT64_C(15) << 20) | 1, 8);
    ixbrick_write(qts, cpu, io + UINT64_C(0x1400160), (UINT64_C(12) << 8) | 2,
                  8);
    ixbrick_write(qts, cpu, config + 4, PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER,
                  4);
    ixbrick_write(qts, cpu, config + 0x10, 0x01000000, 4);
    /* Set the time to 00 seconds, then let it run. */
    ixbrick_write(qts, cpu, memory + 0x87ff8, 0x80, 1);
    ixbrick_write(qts, cpu, memory + 0x87ff9, 0x00, 1);
    ixbrick_write(qts, cpu, memory + 0x87ffa, 0x00, 1);
    ixbrick_write(qts, cpu, memory + 0x87ffb, 0x10, 1);
    ixbrick_write(qts, cpu, memory + 0x87ffc, 0x02, 1);
    ixbrick_write(qts, cpu, memory + 0x87ffd, 0x25, 1);
    ixbrick_write(qts, cpu, memory + 0x87ffe, 0x09, 1);
    ixbrick_write(qts, cpu, memory + 0x87fff, 0x26, 1);
    ixbrick_write(qts, cpu, memory + 0x87ff8, 0x00, 1);
    g_assert_cmphex(ixbrick_readb(qts, cpu, memory + 0x87ff9), ==, 0x00);
    qtest_clock_step(qts, 3 * NANOSECONDS_PER_SECOND);
    g_assert_cmphex(ixbrick_readb(qts, cpu, memory + 0x87ff9), ==, 0x03);
    /* The NVRAM below the clock keeps a byte. */
    ixbrick_write(qts, cpu, memory + 0x80001, 0x5a, 1);
    g_assert_cmphex(ixbrick_readb(qts, cpu, memory + 0x80001), ==, 0x5a);
    return true;
}

/*
 * The Origin 3200 with an IX-brick on the second C-brick: the PX-brick's
 * enclosure plus the IO9 behind widget 12 (bricks.rst, ixbrick).
 */
static void test_origin3200_ixbrick(void)
{
    g_autofree char *prom = zero_prom_file("sn-builder-ixbrick-prom-XXXXXX");
    static const struct {
        unsigned int device;
        const char *kind;
        const char *type;
    } parts[] = {
        { 1, "d1-f0", "sgi-ioc4" },
        { 3, "d3-f0", "qlogic-isp12160" },
        { 4, "d4-f0", "bcm570x" },
    };
    bool timekeeper = false;
    QTestState *qts;

    qts = qtest_initf("-M origin3000,topology=origin3200-with-ixbrick "
                      "-cpu R12000 -smp 8 -m 1024 -bios %s -nodefaults "
                      "-rtc clock=vm -display none -S", prom);
    g_assert_cmpstr(qom_get_str(qts, "/machine/module2/l1", "brick-type"), ==,
                    "ixbrick");
    g_assert_cmpstr(qom_child_type(qts, "/machine/module2", "ixbrick-wc"),
                    ==, "sgi-pic");
    for (unsigned int i = 0; i < G_N_ELEMENTS(parts); i++) {
        g_autofree char *name = g_strdup_printf("io9-ixbrick-wc-%s",
                                                parts[i].kind);

        g_assert_cmpstr(qom_child_type(qts, "/machine", name), ==,
                        parts[i].type);
    }
    /* The IP35 PROM's IOC4 checks need the PCI status and 0x148 latch. */
    g_assert_true(qom_get_bool(qts, "/machine/io9-ixbrick-wc-d1-f0",
                               "pci-status-compat"));
    g_assert_true(qom_get_bool(qts, "/machine/io9-ixbrick-wc-d1-f0",
                               "ata-readback-compat"));
    /* Device 2 is the daughtercard slot: no function, and none on the PX. */
    g_assert_null(qom_child_type(qts, "/machine", "io9-ixbrick-wc-d2-f0"));
    /* The outer PIC without the IO9 carries no function. */
    g_assert_cmpstr(qom_child_type(qts, "/machine/module2", "ixbrick-wd"),
                    ==, "sgi-pic");
    g_assert_cmpstr(qom_child_type(qts, "/machine", "ds1744-ixbrick-wc"), ==,
                    "ds1744");
    for (unsigned int cpu = 0; cpu < 8 && !timekeeper; cpu++) {
        timekeeper = ixbrick_timekeeper_runs(qts, cpu);
    }
    g_assert_true(timekeeper);
    qtest_quit(qts);
    g_unlink(prom);
}

/*
 * The Origin 3900 with an IX-brick as its I/O brick, cabled to the Cx-brick's
 * node board 0: an IP53 board of the Cx-brick kind hosts the PIC enclosure,
 * which an Origin 350 compute module may not. The IO9's parts keep devices
 * 1, 3 and 4, and only board 0's Bedrock reaches the enclosure's widgets.
 */
static void test_origin3900_ixbrick(void)
{
    g_autofree char *prom = zero_prom_file("sn-builder-3900-ixbrick-XXXXXX");
    static const struct {
        const char *kind;
        const char *type;
    } parts[] = {
        { "d1-f0", "sgi-ioc4" },
        { "d3-f0", "qlogic-isp12160" },
        { "d4-f0", "bcm570x" },
    };
    QTestState *qts;

    qts = qtest_initf("-M origin3000,topology=origin3900-with-ixbrick "
                      "-cpu R16000 -smp 16 -m 4096 -bios %s -nodefaults "
                      "-rtc clock=vm -display none -S", prom);
    g_assert_cmpstr(qom_get_str(qts, "/machine/module1/l1", "brick-type"), ==,
                    "ixbrick");
    g_assert_cmpstr(qom_get_str(qts, "/machine/module0/l1", "io-peer"), ==,
                    "/machine/module1/l1");
    for (unsigned int i = 0; i < G_N_ELEMENTS(parts); i++) {
        g_autofree char *name = g_strdup_printf("io9-ixbrick-wc-%s",
                                                parts[i].kind);

        g_assert_cmpstr(qom_child_type(qts, "/machine", name), ==,
                        parts[i].type);
    }
    g_assert_null(qom_child_type(qts, "/machine", "io9-ixbrick-wc-d2-f0"));
    g_assert_cmpstr(qom_child_type(qts, "/machine", "ds1744-ixbrick-wc"), ==,
                    "ds1744");
    g_assert_true(ixbrick_timekeeper_runs(qts, 0));
    g_assert_true(qtest_qom_get_bool(qts, "/machine/node0/bedrock",
                                     "xio-peer"));
    for (unsigned int w = 0xc; w <= 0xf; w++) {
        if (w == 0xe) {
            continue;
        }
        g_assert_true(cbrick_bedrock_links(qts, "node0", w));
        for (unsigned int n = 1; n < 4; n++) {
            g_autofree char *node = g_strdup_printf("node%u", n);

            g_assert_false(cbrick_bedrock_links(qts, node, w));
        }
    }
    qtest_quit(qts);
    g_unlink(prom);
}

/*
 * Each router L1 is given its product's board record, which the stock PROM
 * reads at router initialisation and prints an EEPROM vector read error
 * without. The Origin 3400 R-brick takes the R-brick row, each of the two
 * on the two-router Origin 3400 included, the Origin 300
 * NUMAlink module its row, and the router-profile L1 the Origin 3900 builder
 * puts behind a Cx-brick's router window, for either node board generation,
 * the Cx-brick row. A builder that stops naming the board brings the error
 * back with every register-level L1 test still passing.
 */
static void test_router_l1_board_records(void)
{
    static const struct {
        const char *topology;
        const char *cpu;
        unsigned int smp;
        unsigned int mib;
        const char *router_l1;
        const char *board;
    } cases[] = {
        { "origin3400", "R12000", 16, 2048,
          "/machine/module4/l1", "rbrick" },
        { "origin3400-two-routers", "R12000", 16, 2048,
          "/machine/module4/l1", "rbrick" },
        { "origin3400-two-routers", "R12000", 16, 2048,
          "/machine/module5/l1", "rbrick" },
        { "origin3800", "R12000", 32, 4096,
          "/machine/module8/l1", "rbrick" },
        { "origin3800", "R12000", 32, 4096,
          "/machine/module9/l1", "rbrick" },
        { "origin3900-ip53", "R16000", 16, 4096,
          "/machine/module0/router-l1", "cxbrick" },
        { "origin3900-ip59", "R16000", 16, 4096,
          "/machine/module0/router-l1", "cxbrick" },
    };
    g_autofree char *expansion_prom_path = expansion_prom();
    g_autofree char *storage = expansion_storage_image(16 * 1024 * 1024);
    QTestState *qts;

    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_autofree char *profile = NULL, *board = NULL;

        qts = origin3000_ro_pool_get(cases[i].topology, cases[i].cpu,
                                     cases[i].smp, cases[i].mib);
        profile = qom_get_str(qts, cases[i].router_l1, "brick-type");
        board = qom_get_str(qts, cases[i].router_l1, "router-board");
        g_assert_cmpstr(profile, ==, "router");
        g_assert_cmpstr(board, ==, cases[i].board);
        assert_serial_fits_router_scratch(qts, cases[i].router_l1);
        g_test_message("%s: %" PRIu64 " MiB resident", cases[i].topology,
                       process_rss_kib(qts) / 1024);
    }
    qts = qtest_initf(
        "-M " ROUTED_TOPOLOGY "," STORAGE_BINDING " "
        "-cpu R14000 -smp 4 -m 1G -S -bios %s "
        "-drive if=none,id=cfg,file=%s,format=raw "
        "-nodefaults -display none", expansion_prom_path, storage);
    {
        g_autofree char *profile = qom_get_str(qts, "/machine/module3/l1",
                                               "brick-type");
        g_autofree char *board = qom_get_str(qts, "/machine/module3/l1",
                                             "router-board");

        g_assert_cmpstr(profile, ==, "router");
        g_assert_cmpstr(board, ==, "numalink-module");
        assert_serial_fits_router_scratch(qts, "/machine/module3/l1");
    }
    qtest_quit(qts);
    g_unlink(expansion_prom_path);
    g_unlink(storage);
}

/*
 * A Cx-brick carries either IP53 or IP59 node boards, never both, and the
 * IP53 brick stays the default. The IP59 brick's L1 reports the captured
 * IP59_4CPU record for its boards and every processor is the 1 GHz,
 * 16 MiB R16000; the IP53 brick's L1 keeps the generic record and its
 * processors the 700 MHz, 8 MiB fit.
 */
static void test_origin3900_ip59_cx_brick(void)
{
    static const struct {
        const char *topology;
        const char *board_name;
        uint32_t reset_mode;
        uint64_t clock_hz;
    } bricks[] = {
        { "origin3900-ip53", "", 0x009cad85, 700000000 },
        { "origin3900-ip59", "IP59_4CPU", 0x00edb385, 1000000000 },
    };

    for (size_t i = 0; i < G_N_ELEMENTS(bricks); i++) {
        QTestState *qts = origin3000_ro_pool_get(bricks[i].topology, "R16000",
                                                 16, 4096);
        g_autoptr(QDict) response = qtest_qmp(
            qts, "{'execute':'query-cpus-fast'}");
        QList *cpus = qdict_get_qlist(response, "return");
        const QListEntry *entry;
        g_autofree char *name = qom_get_str(qts, "/machine/module0/l1",
                                            "node-board-name");
        unsigned int count = 0;

        g_assert_cmpstr(name, ==, bricks[i].board_name);
        assert_l1_revision(qts, "/machine/module0/l1", 1, 44, 0);
        if (bricks[i].board_name[0]) {
            g_autofree char *part = qom_get_str(qts, "/machine/module0/l1",
                                                "node-board-part");
            g_autofree char *revision = qom_get_str(
                qts, "/machine/module0/l1", "node-board-revision");

            g_assert_cmpstr(part, ==, "030-1989-003");
            g_assert_cmpstr(revision, ==, "-C");
        }
        for (entry = qlist_first(cpus); entry; entry = qlist_next(entry)) {
            QDict *cpu = qobject_to(QDict, qlist_entry_obj(entry));
            const char *path = qdict_get_str(cpu, "qom-path");

            g_assert_cmphex(qom_get_uint(qts, path, "reset-mode"), ==,
                            bricks[i].reset_mode);
            count++;
        }
        g_assert_cmpuint(count, ==, 16);
        g_assert_cmpuint(qom_get_uint(qts, "/machine/cpu-refclk",
                                      "qtest-clock-period"), ==,
                         CLOCK_PERIOD_FROM_HZ(bricks[i].clock_hz));
    }
}

/*
 * The guest RAM option for a C-brick case, given its size in MiB as a string.
 * A 16 GiB machine maps its RAM unreserved so a builder host with less RAM
 * than that can still start it.
 */
static char *cbrick_ram_args(const char *mib)
{
    if (!strcmp(mib, "16384")) {
        return g_strdup(SGI_UNRESERVED_RAM("16384M"));
    }
    return g_strdup_printf("-m %s", mib);
}

/*
 * The 800 MHz R16000 C-brick is an approximation: third parties report the
 * PIMM and no SGI document names it. Each C-brick topology fits it with the
 * reset word of the 800 MHz, 8 MiB R16000 boards, whose SS field gives the
 * 8 MiB cache, and the machine refuses any other part for it.
 */
static void test_cbrick_r16000_approximation(void)
{
    static const struct {
        const char *topology;
        const char *smp;
        const char *memory;
        unsigned int cpus;
    } cases[] = {
        { "origin3200,processor=r16000-800mhz-8mb", "8", "1024", 8 },
        { "origin3400,processor=r16000-800mhz-8mb", "16", "2048", 16 },
        { "onyx3000,processor=r16000-800mhz-8mb", "8", "1024", 8 },
    };
    g_autofree char *prom = NULL;
    g_autofree uint8_t *image = g_malloc0(ORIGIN3200_PROM_SIZE);
    g_autoptr(GError) error = NULL;
    int fd = g_file_open_tmp("sn-builder-cbrick-r16000-prom-XXXXXX", &prom,
                             &error);

    g_assert_no_error(error);
    g_assert_cmpint(write(fd, image, ORIGIN3200_PROM_SIZE), ==,
                    ORIGIN3200_PROM_SIZE);
    g_assert_cmpint(close(fd), ==, 0);
    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_autofree char *ram = cbrick_ram_args(cases[i].memory);
        QTestState *qts = qtest_initf(
            "-M origin3000,topology=%s -cpu R16000 -smp %s %s -bios %s "
            "-nodefaults -display none", cases[i].topology, cases[i].smp,
            ram, prom);
        g_autoptr(QDict) response = qtest_qmp(
            qts, "{'execute':'query-cpus-fast'}");
        QList *cpus = qdict_get_qlist(response, "return");
        g_autofree char *profile = qom_get_str(qts, "/machine/node0/l1",
                                               "brick-type");
        unsigned int count = 0;

        g_assert_cmpstr(profile, ==, "cbrick");
        for (const QListEntry *entry = qlist_first(cpus); entry;
             entry = qlist_next(entry)) {
            QDict *cpu = qobject_to(QDict, qlist_entry_obj(entry));
            const char *path = qdict_get_str(cpu, "qom-path");

            /* SS field, bits 18:16, is 4: 512 KiB << 4 is 8 MiB. */
            g_assert_cmphex(qom_get_uint(qts, path, "reset-mode"), ==,
                            0x009caf85);
            count++;
        }
        g_assert_cmpuint(count, ==, cases[i].cpus);
        g_assert_cmpuint(qom_get_uint(qts, "/machine/cpu-refclk",
                                      "qtest-clock-period"), ==,
                         CLOCK_PERIOD_FROM_HZ(800000000));
        qtest_quit(qts);
    }
    g_unlink(prom);
}

/* The 800 MHz fit is an R16000 one: the C-brick's R12000 is refused. */
static void test_cbrick_r16000_refuses_the_r12000(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *prom = NULL;
    g_autofree uint8_t *image = g_malloc0(ORIGIN3200_PROM_SIZE);
    int fd = g_file_open_tmp("sn-builder-cbrick-r16000-refuse-XXXXXX", &prom,
                             &error);
    const char *args[] = {
        qtest_qemu_binary(NULL), "-M",
        "origin3000,topology=origin3200,processor=r16000-800mhz-8mb",
        "-cpu", "R12000", "-smp", "8", "-m", "1024", "-bios", NULL,
        "-nodefaults", "-display", "none", NULL
    };

    g_assert_no_error(error);
    g_assert_cmpint(write(fd, image, ORIGIN3200_PROM_SIZE), ==,
                    ORIGIN3200_PROM_SIZE);
    g_assert_cmpint(close(fd), ==, 0);
    args[10] = prom;
    assert_qemu_rejects(args, "processor 'r16000-800mhz-8mb' is an R16000, "
                        "but -cpu names R12000");
    g_unlink(prom);
}

/*
 * The 600 MHz R14000 C-brick is the captured 030-1734-00x PIMM: 600 MHz,
 * 8 MiB per processor, cache clock 300 MHz. Each C-brick topology fits it
 * with the low 25 bits of the PROM's class-0 600 MHz word, 0x549cab85, whose
 * SS field gives the 8 MiB cache (established by capture). PRId 0x0f24 is
 * established for the part revision 2.4, never read raw on a C-brick; the
 * captured parts also print 2.3, which the model does not use. The reset
 * word (Config0 reads 0x6c9cab85) is inferred and an approximation: no
 * C-brick's has been captured. The FPU identification is the R14000 type's
 * 0x00000900 (inferred).
 */
static void test_cbrick_r14000_600mhz(void)
{
    static const struct {
        const char *topology;
        const char *smp;
        const char *memory;
        unsigned int cpus;
    } cases[] = {
        { "origin3200,processor=r14000-600mhz-8mb", "8", "1024", 8 },
        { "origin3400,processor=r14000-600mhz-8mb", "16", "2048", 16 },
        { "onyx3000,processor=r14000-600mhz-8mb", "8", "1024", 8 },
    };
    g_autofree char *prom = NULL;
    g_autofree uint8_t *image = g_malloc0(ORIGIN3200_PROM_SIZE);
    g_autoptr(GError) error = NULL;
    int fd = g_file_open_tmp("sn-builder-cbrick-r14000-prom-XXXXXX", &prom,
                             &error);

    g_assert_no_error(error);
    g_assert_cmpint(write(fd, image, ORIGIN3200_PROM_SIZE), ==,
                    ORIGIN3200_PROM_SIZE);
    g_assert_cmpint(close(fd), ==, 0);
    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_autofree char *ram = cbrick_ram_args(cases[i].memory);
        QTestState *qts = qtest_initf(
            "-M origin3000,topology=%s -cpu R14000 -smp %s %s -bios %s "
            "-nodefaults -display none", cases[i].topology, cases[i].smp,
            ram, prom);
        g_autoptr(QDict) response = qtest_qmp(
            qts, "{'execute':'query-cpus-fast'}");
        QList *cpus = qdict_get_qlist(response, "return");
        g_autofree char *profile = qom_get_str(qts, "/machine/node0/l1",
                                               "brick-type");
        unsigned int count = 0;

        g_assert_cmpstr(profile, ==, "cbrick");
        for (const QListEntry *entry = qlist_first(cpus); entry;
             entry = qlist_next(entry)) {
            QDict *cpu = qobject_to(QDict, qlist_entry_obj(entry));
            const char *path = qdict_get_str(cpu, "qom-path");

            /* SS field, bits 18:16, is 4: 512 KiB << 4 is 8 MiB. */
            g_assert_cmphex(qom_get_uint(qts, path, "reset-mode"), ==,
                            0x009cab85);
            g_assert_cmphex(qom_get_uint(qts, path, "r14000-prid"), ==,
                            0x0f24);
            count++;
        }
        g_assert_cmpuint(count, ==, cases[i].cpus);
        g_assert_cmpuint(qom_get_uint(qts, "/machine/cpu-refclk",
                                      "qtest-clock-period"), ==,
                         CLOCK_PERIOD_FROM_HZ(600000000));
        qtest_quit(qts);
    }
    g_unlink(prom);
}

/*
 * The 500 MHz R14000 C-brick is the PIMM SGI's owner's guide lists: 500 MHz,
 * 8 MiB per processor. Each C-brick topology fits it with the low 25 bits of
 * the PROM's class-0 500 MHz word, 0x549ca985, whose SS field gives the
 * 8 MiB cache (established by the owner's guide). PRId 0x0f14 is
 * established for the part revision, the 1.4 a public Origin 3400
 * inventory prints and Linux prints on Origin-class machines, but has not
 * been read raw on a C-brick. The reset word (Config0 reads 0x6c9ca985) is
 * inferred and, with the board identification nibble, an approximation: no
 * C-brick's has been read. The cache clock and Tap 0xa are inferred from
 * Onyx2 boards. The FPU identification is the R14000 type's 0x00000900
 * (inferred), not the printed 1.4, which the kernel copies from PRId.
 */
static void test_cbrick_r14000_500mhz(void)
{
    static const struct {
        const char *topology;
        const char *smp;
        const char *memory;
        unsigned int cpus;
    } cases[] = {
        { "origin3200,processor=r14000-500mhz-8mb", "8", "1024", 8 },
        { "origin3400,processor=r14000-500mhz-8mb", "16", "2048", 16 },
        { "onyx3000,processor=r14000-500mhz-8mb", "8", "1024", 8 },
    };
    g_autofree char *prom = NULL;
    g_autofree uint8_t *image = g_malloc0(ORIGIN3200_PROM_SIZE);
    g_autoptr(GError) error = NULL;
    int fd = g_file_open_tmp("sn-builder-cbrick-r14000-500-prom-XXXXXX",
                             &prom, &error);

    g_assert_no_error(error);
    g_assert_cmpint(write(fd, image, ORIGIN3200_PROM_SIZE), ==,
                    ORIGIN3200_PROM_SIZE);
    g_assert_cmpint(close(fd), ==, 0);
    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_autofree char *ram = cbrick_ram_args(cases[i].memory);
        QTestState *qts = qtest_initf(
            "-M origin3000,topology=%s -cpu R14000 -smp %s %s -bios %s "
            "-nodefaults -display none", cases[i].topology, cases[i].smp,
            ram, prom);
        g_autoptr(QDict) response = qtest_qmp(
            qts, "{'execute':'query-cpus-fast'}");
        QList *cpus = qdict_get_qlist(response, "return");
        g_autofree char *profile = qom_get_str(qts, "/machine/node0/l1",
                                               "brick-type");
        unsigned int count = 0;

        g_assert_cmpstr(profile, ==, "cbrick");
        for (const QListEntry *entry = qlist_first(cpus); entry;
             entry = qlist_next(entry)) {
            QDict *cpu = qobject_to(QDict, qlist_entry_obj(entry));
            const char *path = qdict_get_str(cpu, "qom-path");

            /* SS field, bits 18:16, is 4: 512 KiB << 4 is 8 MiB. */
            g_assert_cmphex(qom_get_uint(qts, path, "reset-mode"), ==,
                            0x009ca985);
            g_assert_cmphex(qom_get_uint(qts, path, "r14000-prid"), ==,
                            0x0f14);
            count++;
        }
        g_assert_cmpuint(count, ==, cases[i].cpus);
        g_assert_cmpuint(qom_get_uint(qts, "/machine/cpu-refclk",
                                      "qtest-clock-period"), ==,
                         CLOCK_PERIOD_FROM_HZ(500000000));
        qtest_quit(qts);
    }
    g_unlink(prom);
}

/*
 * The 500 and 600 MHz fits are R14000 ones: the C-brick's R12000 is
 * refused, and the R12000 entry refuses the R14000.
 */
static void test_cbrick_r14000_refuses_other_parts(void)
{
    static const struct {
        const char *topology;
        const char *cpu;
        const char *error;
    } cases[] = {
        { "origin3200,processor=r14000-600mhz-8mb", "R12000",
          "processor 'r14000-600mhz-8mb' is an R14000, but -cpu names R12000" },
        { "origin3200,processor=r14000-600mhz-8mb", "R16000",
          "processor 'r14000-600mhz-8mb' is an R14000, but -cpu names R16000" },
        { "origin3200,processor=r14000-500mhz-8mb", "R12000",
          "processor 'r14000-500mhz-8mb' is an R14000, but -cpu names R12000" },
        { "origin3200,processor=r14000-500mhz-8mb", "R16000",
          "processor 'r14000-500mhz-8mb' is an R14000, but -cpu names R16000" },
        { "origin3200", "R14000",
          "processor 'r12000-400mhz-8mb' is an R12000, but -cpu names "
          "R14000" },
    };

    const char *prom = shared_blank_file(ORIGIN3200_PROM_SIZE);
    char *machines[G_N_ELEMENTS(cases)];
    const char *argvs[G_N_ELEMENTS(cases)][15];
    RejectSpec specs[G_N_ELEMENTS(cases)];

    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        machines[i] = g_strdup_printf(
            "origin3000,topology=%s", cases[i].topology);
        argvs[i][0] = qtest_qemu_binary(NULL);
        argvs[i][1] = "-M";
        argvs[i][2] = machines[i];
        argvs[i][3] = "-cpu";
        argvs[i][4] = cases[i].cpu;
        argvs[i][5] = "-smp";
        argvs[i][6] = "8";
        argvs[i][7] = "-m";
        argvs[i][8] = "1024";
        argvs[i][9] = "-bios";
        argvs[i][10] = prom;
        argvs[i][11] = "-nodefaults";
        argvs[i][12] = "-display";
        argvs[i][13] = "none";
        argvs[i][14] = NULL;
        specs[i].args = argvs[i];
        specs[i].message = cases[i].error;
        specs[i].label = cases[i].topology;
    }
    assert_qemu_rejects_batch(specs, G_N_ELEMENTS(cases));
    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        g_free(machines[i]);
    }
}

/*
 * The IO7 answers at head F devices 4, 5 and 6, its IEEE 1394 controller
 * fitted as on a real I-brick. Only c0 reaches it.
 */
static void test_origin3200_io7_ieee1394(void)
{
    static const uint32_t identity[] = {
        [4] = 0x000310a9, [5] = 0x580211c1, [6] = 0x8009104c,
    };
    QTestState *qts = origin3000_ro_pool_get("origin3200", "R12000", 8, 1024);
    g_autofree char *io7 = qom_child_type(qts, "/machine/module2", "io7");
    g_autofree char *link = qom_child_type(qts, "/machine/module2/io7",
                                           "ieee1394");
    uint32_t value = 0;

    g_assert_cmpstr(io7, ==, "sgi-baseio");
    g_assert_cmpstr(link, ==, "tsb12lv22");
    for (unsigned int device = 4; device <= 7; device++) {
        g_assert_cmphex(qtest_readl(qts, CBRICK_CONFIG(15, device)), ==,
                        device < 7 ? identity[device] : UINT32_MAX);
    }
    g_assert_true(nasid_test_cpu_readl(qts, 0, CBRICK_CONFIG(15, 4),
                                       &value));
    g_assert_cmphex(value, ==, identity[4]);
    g_assert_false(nasid_test_cpu_readl(qts, 4, CBRICK_CONFIG(15, 4),
                                        &value));
}

/*
 * Every product built on the I-brick fits its IEEE 1394 controller and
 * its Timekeeper under the IO7. A record that kept the controller out
 * would pass the Origin 3200 check above and still build an IO7 without
 * it here; one without the clock would leave the stock PROM's
 * time-of-day bounded 1394 probe waiting forever.
 */
static void test_ibrick_products_fit_ieee1394(void)
{
    static const struct {
        const char *topology;
        const char *cpu;
        unsigned int smp;
        unsigned int mib;
    } products[] = {
        { "origin3200", "R12000", 8, 1024 },
        { "origin3400", "R12000", 16, 2048 },
        { "origin3400-two-routers", "R12000", 16, 2048 },
        { "origin3800", "R12000", 32, 4096 },
        { "origin3800-high-bandwidth", "R12000", 32, 4096 },
        { "onyx3000", "R12000", 8, 1024 },
        { "onyx3400-ir", "R12000", 16, 2048 },
        { "origin3900-ip53", "R16000", 16, 4096 },
        { "origin3900-ip59", "R16000", 16, 4096 },
    };

    for (size_t i = 0; i < G_N_ELEMENTS(products); i++) {
        QTestState *qts = origin3000_ro_pool_get(
            products[i].topology, products[i].cpu,
            products[i].smp, products[i].mib);
        QDict *response = qtest_qmp(qts, "{ 'execute': 'qom-list',"
                                         " 'arguments': { 'path': "
                                         "'/machine' } }");
        const QListEntry *entry;
        unsigned int io7s = 0;

        g_test_message("topology %s", products[i].topology);
        for (entry = qlist_first(qdict_get_qlist(response, "return"));
             entry; entry = qlist_next(entry)) {
            QDict *item = qobject_to(QDict, qlist_entry_obj(entry));
            const char *name = qdict_get_str(item, "name");
            const char *type = qdict_get_str(item, "type");
            g_autofree char *module = NULL;
            g_autofree char *io7 = NULL;
            g_autofree char *link = NULL;

            if (!g_str_has_prefix(name, "module") ||
                !g_str_has_prefix(type, "child<")) {
                continue;
            }
            module = g_strdup_printf("/machine/%s", name);
            io7 = qom_child_type(qts, module, "io7");
            if (!io7) {
                continue;
            }
            g_free(module);
            module = g_strdup_printf("/machine/%s/io7", name);
            link = qom_child_type(qts, module, "ieee1394");
            g_assert_cmpstr(link, ==, "tsb12lv22");
            g_free(module);
            module = g_strdup_printf("/machine/%s/io7/ioc3", name);
            g_assert_cmpuint(qom_get_uint(qts, module, "timekeeper-kind"), ==,
                             1);
            g_free(link);
            link = qom_child_type(qts, module, "rtc");
            g_assert_cmpstr(link, ==, "m48t35");
            io7s++;
        }
        g_assert_cmpuint(io7s, ==, 1);
        qobject_unref(response);
    }
}

/*
 * The IO7's IOC3 carries the Origin 300's M48T35-compatible Timekeeper.
 * Without a time-of-day part the guest reads the epoch and its
 * start-up scripts stall on the 1969 date.
 */
static void test_origin3200_io7_timekeeper(void)
{
    g_autofree char *prom = NULL;
    QTestState *qts = origin3200_start(&prom);
    g_autofree char *rtc = qom_child_type(qts,
                                          "/machine/module2/io7/ioc3",
                                          "rtc");

    g_assert_cmpuint(qom_get_uint(qts, "/machine/module2/io7/ioc3",
                                  "timekeeper-kind"), ==, 1);
    g_assert_cmpstr(rtc, ==, "m48t35");
    qtest_quit(qts);
    g_unlink(prom);
}

/*
 * The I-brick's Fibre Channel card, outside the IO7, at head F device 1
 * where both retained inventories print it. Its register window is the
 * head's second 2 MiB slot window; halfword accesses flip PCI offset bits
 * 1:0 there, as on the IO-8's head F.
 */
#define ORIGIN3200_FC_DEVICE 1
#define ORIGIN3200_FC_WINDOW (CBRICK_WIDGET(15) + 0x400000)
#define ORIGIN3200_FC_MMIO 0x10000000
#define ORIGIN3200_FC_HALFWORD(offset) (((offset) & ~3u) | \
                                        (((offset) & 3u) ^ 2u))
#define ORIGIN3200_XBRIDGE_REG(offset) (CBRICK_WIDGET(15) + (offset) + 4)
#define ORIGIN3200_XBRIDGE_INT_STATUS 0x100
#define ORIGIN3200_XBRIDGE_DEVICE(n) (0x200 + (n) * 8)
#define ORIGIN3200_XBRIDGE_DEVICE_MEMORY (1u << 12)

#define ISP2200_REG_ICR 0x08
#define ISP2200_REG_SEMAPHORE 0x0c
#define ISP2200_REG_MAILBOX0 0x10
#define ISP2200_REG_HCCR 0xc0
#define ISP2200_ICR_ENABLE 0x8008
#define ISP2200_HCCR_SET_HOST 0x5000
#define ISP2200_HCCR_CLEAR_RISC 0x7000
#define ISP2200_MBOX_NOP 0x0000
#define ISP2200_MBOX_READ_RAM_WORD 0x0005
#define ISP2200_MBOX_LOAD_RAM 0x0009
#define ISP2200_MBOX_COMPLETE 0x4000

static void origin3200_fc_writew(QTestState *qts, unsigned int offset,
                                 uint16_t value)
{
    qtest_writew(qts, ORIGIN3200_FC_WINDOW + ORIGIN3200_FC_HALFWORD(offset),
                 value);
}

static uint16_t origin3200_fc_readw(QTestState *qts, unsigned int offset)
{
    return qtest_readw(qts,
                       ORIGIN3200_FC_WINDOW + ORIGIN3200_FC_HALFWORD(offset));
}

static unsigned int origin3200_head_f_pin(QTestState *qts, unsigned int pin)
{
    return (qtest_readl(qts, ORIGIN3200_XBRIDGE_REG(
                ORIGIN3200_XBRIDGE_INT_STATUS)) >> pin) & 1;
}

/*
 * The card answers with its own identity at head F device 1, and a
 * completed mailbox command raises its pin A on head F pin 1, the
 * XBridge's default mapping for device 1. Releasing the result drops it.
 */
static void test_origin3200_fibre_channel_card(void)
{
    g_autofree char *prom = NULL;
    QTestState *qts = origin3200_start(&prom);
    g_autofree char *card = qom_child_type(qts, "/machine/module2/io7",
                                           "fibre-channel");
    uint64_t config = CBRICK_CONFIG(15, ORIGIN3200_FC_DEVICE);

    g_assert_cmpstr(card, ==, "qlogic-isp2200");
    g_assert_cmphex(qtest_readl(qts, config), ==, 0x22001077);

    qtest_writel(qts, config + PCI_BASE_ADDRESS_1, ORIGIN3200_FC_MMIO);
    qtest_writel(qts, config + PCI_COMMAND,
                 PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    qtest_writel(qts, ORIGIN3200_XBRIDGE_REG(
                     ORIGIN3200_XBRIDGE_DEVICE(ORIGIN3200_FC_DEVICE)),
                 ORIGIN3200_XBRIDGE_DEVICE_MEMORY |
                 (ORIGIN3200_FC_MMIO >> 20));

    origin3200_fc_writew(qts, ISP2200_REG_ICR, ISP2200_ICR_ENABLE);
    g_assert_cmpuint(origin3200_head_f_pin(qts, ORIGIN3200_FC_DEVICE), ==, 0);
    origin3200_fc_writew(qts, ISP2200_REG_MAILBOX0, ISP2200_MBOX_NOP);
    origin3200_fc_writew(qts, ISP2200_REG_HCCR, ISP2200_HCCR_SET_HOST);
    g_assert_cmphex(origin3200_fc_readw(qts, ISP2200_REG_MAILBOX0), ==,
                    ISP2200_MBOX_COMPLETE);
    g_assert_cmpuint(origin3200_head_f_pin(qts, ORIGIN3200_FC_DEVICE), ==, 1);

    origin3200_fc_writew(qts, ISP2200_REG_HCCR, ISP2200_HCCR_CLEAR_RISC);
    origin3200_fc_writew(qts, ISP2200_REG_SEMAPHORE, 0);
    g_assert_cmpuint(origin3200_head_f_pin(qts, ORIGIN3200_FC_DEVICE), ==, 0);
    qtest_quit(qts);
    g_unlink(prom);
}

/*
 * The IO7's IOC3 at head F device 4. The XBridge's device window for
 * device 4 is the 1 MB window after device 3's, and the IOC3 BAR and the
 * device register are programmed the way the Fibre Channel card's are.
 */
#define IO7_IOC3_DEVICE 4
#define IO7_IOC3_MMIO 0x18000000u
#define IO7_IOC3_WINDOW (CBRICK_WIDGET(15) + 0x800000)
#define IO7_IOC3_BYTEBUS (IO7_IOC3_WINDOW + 0x80000)
#define IO7_CLOCK_SECONDS 0x7ff9
#define IO7_LAYOUT_PROBE_LOW 0x6
#define IO7_LAYOUT_PROBE_SELECT 0xb

static void io7_ioc3_attach(QTestState *qts)
{
    uint64_t config = CBRICK_CONFIG(15, IO7_IOC3_DEVICE);

    qtest_writel(qts, config + PCI_BASE_ADDRESS_0, IO7_IOC3_MMIO);
    qtest_writel(qts, config + PCI_COMMAND,
                 PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    qtest_writel(qts, ORIGIN3200_XBRIDGE_REG(
                     ORIGIN3200_XBRIDGE_DEVICE(IO7_IOC3_DEVICE)),
                 ORIGIN3200_XBRIDGE_DEVICE_MEMORY |
                 (IO7_IOC3_MMIO >> 20));
}

/*
 * IRIX picks the clock layout at run time: it writes 0, 0xff and 0x80 to
 * bytes 0xb, 0x6 and 0xb of the window, then reads byte 0x6 back. An M48T35
 * keeps that byte as ordinary storage and reads 0xff, so IRIX takes the
 * M48T35 map. The byte is first set to 0 so that a read which ignores the
 * writes cannot pass, and the window is checked first so that an unmapped
 * read (0xff) cannot pass either.
 */
static void test_origin3200_io7_clock_layout_probe(void)
{
    g_autofree char *prom = NULL;
    QTestState *qts = origin3200_start(&prom);
    g_autofree char *rtc = qom_child_type(qts, "/machine/module2/io7/ioc3",
                                          "rtc");
    uint8_t seconds;

    g_assert_cmpstr(rtc, ==, "m48t35");
    io7_ioc3_attach(qts);

    seconds = qtest_readb(qts, IO7_IOC3_BYTEBUS + IO7_CLOCK_SECONDS) & 0x7f;
    g_assert_cmphex(seconds & 0x0f, <=, 9);
    g_assert_cmphex(seconds >> 4, <=, 5);

    qtest_writeb(qts, IO7_IOC3_BYTEBUS + IO7_LAYOUT_PROBE_LOW, 0x00);
    qtest_writeb(qts, IO7_IOC3_BYTEBUS + IO7_LAYOUT_PROBE_SELECT, 0x00);
    qtest_writeb(qts, IO7_IOC3_BYTEBUS + IO7_LAYOUT_PROBE_LOW, 0xff);
    qtest_writeb(qts, IO7_IOC3_BYTEBUS + IO7_LAYOUT_PROBE_SELECT, 0x80);
    g_assert_cmphex(qtest_readb(qts, IO7_IOC3_BYTEBUS +
                                IO7_LAYOUT_PROBE_LOW), ==, 0xff);

    qtest_quit(qts);
    g_unlink(prom);
}

static uint16_t origin3200_fc_mailbox(QTestState *qts, const uint16_t *in,
                                      unsigned int count, unsigned int out)
{
    uint16_t value;
    unsigned int i;

    for (i = 0; i < count; i++) {
        origin3200_fc_writew(qts, ISP2200_REG_MAILBOX0 + i * 2, in[i]);
    }
    origin3200_fc_writew(qts, ISP2200_REG_HCCR, ISP2200_HCCR_SET_HOST);
    g_assert_cmphex(origin3200_fc_readw(qts, ISP2200_REG_MAILBOX0), ==,
                    ISP2200_MBOX_COMPLETE);
    value = origin3200_fc_readw(qts, ISP2200_REG_MAILBOX0 + out * 2);
    origin3200_fc_writew(qts, ISP2200_REG_HCCR, ISP2200_HCCR_CLEAR_RISC);
    origin3200_fc_writew(qts, ISP2200_REG_SEMAPHORE, 0);
    return value;
}

/*
 * The card runs 64-bit data phases in its slot, so a DMA read through
 * the 64-bit direct window with the swap bit clear reverses each aligned
 * doubleword of fabric memory: the stock PROM's control block depends on
 * it. With 32-bit phases the words would reverse in four bytes instead.
 */
static void test_origin3200_fibre_channel_doubleword_dma(void)
{
    static const uint8_t bytes[8] = { 0x11, 0x22, 0x33, 0x44,
                                      0x55, 0x66, 0x77, 0x88 };
    static const uint16_t words[4] = { 0x7788, 0x5566, 0x3344, 0x1122 };
    const uint64_t memory = 0x100000;
    /* The first locational bank, enabled by the memory configuration. */
    const uint64_t md_config = CBRICK_IO_SPACE + UINT64_C(0x1000000) +
                               UINT64_C(0x780008);
    /* Widget a, the host port: a 64-bit window address, swap bit clear. */
    const uint64_t window = (UINT64_C(0xa) << 60) | memory;
    g_autofree char *prom = NULL;
    QTestState *qts = origin3200_start(&prom);
    uint64_t config = CBRICK_CONFIG(15, ORIGIN3200_FC_DEVICE);
    uint16_t load[8] = { ISP2200_MBOX_LOAD_RAM, 0x2000,
                         (window >> 16) & 0xffff, window & 0xffff, 4, 0,
                         window >> 48, (window >> 32) & 0xffff };
    unsigned int i;

    qtest_writel(qts, config + PCI_BASE_ADDRESS_1, ORIGIN3200_FC_MMIO);
    qtest_writel(qts, config + PCI_COMMAND,
                 PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    qtest_writel(qts, ORIGIN3200_XBRIDGE_REG(
                     ORIGIN3200_XBRIDGE_DEVICE(ORIGIN3200_FC_DEVICE)),
                 ORIGIN3200_XBRIDGE_DEVICE_MEMORY |
                 (ORIGIN3200_FC_MMIO >> 20));
    ip53_memory_writeq_cpu(qts, 0, md_config, 0x11);
    g_assert_true(qtest_memwrite_cpu(qts, 0, memory, bytes, sizeof(bytes)));

    g_assert_cmphex(origin3200_fc_mailbox(qts, load, ARRAY_SIZE(load), 0), ==,
                    ISP2200_MBOX_COMPLETE);
    for (i = 0; i < ARRAY_SIZE(words); i++) {
        uint16_t read[] = { ISP2200_MBOX_READ_RAM_WORD, 0x2000 + i };

        g_assert_cmphex(origin3200_fc_mailbox(qts, read, ARRAY_SIZE(read), 2),
                        ==, words[i]);
    }
    qtest_quit(qts);
    g_unlink(prom);
}

/*
 * The catalogue's boot disk bus, scsi.0, is the card's loop: a disk named
 * by its port and node names joins it as a loop port.
 */
static void test_origin3200_loop_disk(void)
{
    g_autofree char *prom = NULL;
    QTestState *qts = origin3200_start_with(
        &prom, "-drive if=none,id=loop0,driver=null-co,read-zeroes=on "
        "-device scsi-hd,bus=scsi.0,scsi-id=1,lun=0,drive=loop0,"
        "id=loopdisk,port_wwn=0x2100000000000001,wwn=0x2000000000000001");
    g_autofree char *bus = qom_get_str(qts, "/machine/peripheral/loopdisk",
                                       "parent_bus");

    g_assert_cmpstr(bus, ==, "/machine/module2/io7/fibre-channel/scsi.0");
    qtest_quit(qts);
    g_unlink(prom);
}

/*
 * c1's II has no XIO cable, so its link reads down; c0's, cabled to the
 * I-brick, reads up. Each node reads its own II.
 */
static void test_origin3200_uncabled_ii_link_reads_down(void)
{
    g_autofree char *prom = NULL;
    QTestState *qts = origin3200_start(&prom);
    uint64_t c0 = 0, c1 = 0;

    g_assert_true(nasid_test_cpu_readq(qts, 0, ORIGIN3200_II_LINK_STATUS,
                                       &c0));
    g_assert_true(nasid_test_cpu_readq(qts, 4, ORIGIN3200_II_LINK_STATUS,
                                       &c1));
    g_assert_cmphex(c0 & (1u << 13), ==, 1u << 13);
    g_assert_cmphex(c1 & (1u << 13), ==, 0);
    qtest_quit(qts);
    g_unlink(prom);
}

static void test_origin3200_xbrick_slots_reach_their_cbrick(void)
{
    g_autofree char *prom = cbrick_blank_prom();
    QTestState *qts = cbrick_start("cbrick-origin3200-xbrick", prom, "");
    g_autofree char *chip_type = qom_child_type(qts, "/machine/module3",
                                                "xbridge");
    g_autofree char *linked = qom_get_str(qts, "/machine/node1", "xbridge");
    uint32_t identity = 0;

    g_assert_cmpstr(chip_type, ==, "sgi-xbridge");
    g_assert_cmpstr(linked, ==, "/machine/module3/xbridge");
    g_assert_cmpuint(qom_get_uint(qts, "/machine/module3/xbridge",
                                  "host-port"), ==, 0xa);
    g_assert_true(cbrick_bedrock_links(qts, "node1", 0xa));
    g_assert_false(cbrick_bedrock_links(qts, "node1", 0xc));
    g_assert_false(cbrick_bedrock_links(qts, "node1", 14));
    g_assert_false(cbrick_bedrock_links(qts, "node1", 15));

    /* Both crossbars answer their own host at port A. */
    for (unsigned int node = 0; node < 2; node++) {
        g_assert_true(nasid_test_cpu_readl(qts, node, CBRICK_WIDGET(0xa) + 4,
                                           &identity));
        g_assert_cmphex((identity >> 12) & 0xffff, ==, 0xd000);
    }

    for (size_t i = 0; i < ARRAY_SIZE(origin3200_xbrick_slots); i++) {
        unsigned int port = origin3200_xbrick_slots[i].port;
        g_autofree char *type = qom_child_type(
            qts, "/machine/module3", origin3200_xbrick_slots[i].board);
        uint8_t bytes[4];

        g_assert_cmpstr(type, ==, "sgi-pci-carrier");
        g_assert_true(cbrick_bedrock_links(qts, "node1", port));
        g_assert_false(cbrick_bedrock_links(qts, "node0", port));
        g_assert_true(nasid_test_cpu_readl(qts, 1, CBRICK_WIDGET(port) + 4,
                                           &identity));
        g_assert_cmphex((identity >> 12) & 0xffff, ==, 0xc002);
        stl_be_p(bytes, 1u << i);
        g_assert_true(qtest_memwrite_cpu(qts, 1, CBRICK_WIDGET(port) +
                                         NBRICK_INT_ENABLE,
                                         bytes, sizeof(bytes)));
    }
    for (size_t i = 0; i < ARRAY_SIZE(origin3200_xbrick_slots); i++) {
        uint32_t enable = 0;

        g_assert_true(nasid_test_cpu_readl(
            qts, 1, CBRICK_WIDGET(origin3200_xbrick_slots[i].port) +
            NBRICK_INT_ENABLE, &enable));
        g_assert_cmphex(enable, ==, 1u << i);
    }
    g_assert_false(nasid_test_cpu_readl(qts, 1, CBRICK_WIDGET(0xc) + 4,
                                        &identity));
    g_assert_false(nasid_test_cpu_readl(qts, 0, CBRICK_WIDGET(8) + 4,
                                        &identity));
    /* c0's I-brick still answers at its head F. */
    g_assert_true(cbrick_bedrock_links(qts, "node0", 15));
    qtest_quit(qts);
    g_unlink(prom);
}

/*
 * ---- IX-brick and PX-brick: three PICs behind one crossbar ----
 *
 * The reviewed PIC enclosure approximation, described in
 * docs/system/mips/sgi/sn.rst: c1 cabled to port 0xa
 * of the middle PIC's integrated crossbar; the lower and upper PICs on
 * its ports 0xc and 0xd, one link each; the middle PIC's own heads at
 * 0xf. Every PIC runs pic-rev3-enclosure-experimental. These tests check
 * the model's choices, not hardware.
 */
#define ENC_CPU 1
/*
 * c1 is NASID 1. enc_start() gives its Bedrock that node number, as its
 * PROM would, so its I/O space and memory are addressed with the node
 * field from then on.
 */
#define ENC_NASID 1
#define ENC_NODE ((uint64_t)ENC_NASID << 33)
#define ENC_WIDGET(w) (CBRICK_WIDGET(w) + ENC_NODE)
#define ENC_PI_PENDING (IP53_PI_PENDING + ENC_NODE)
#define ENC_PI_PENDING_MODIFY (ENC_PI_PENDING - 8)
#define ENC_HEAD(w, h) (ENC_WIDGET(w) + (uint64_t)(h) * 0x800000)
#define ENC_PXBOW "/machine/module2/pic/pxbow"

static const unsigned int enc_widgets[] = { 0xf, 0xc, 0xd };

static char *enc_bus(const char *module, unsigned int pic, unsigned int head)
{
    static const char *const names[] = { NULL, "pic-lower", "pic-upper" };

    return pic ? g_strdup_printf("%s-%s-head-%u.0", module, names[pic], head) :
                 g_strdup_printf("pic-head-%u.0", head);
}

#define ENC_LOCAL_MD_MEMORY_CONFIG (CBRICK_IO_SPACE + UINT64_C(0x01000000) + \
                                    UINT64_C(0x780008))
#define ENC_LOCAL_LB_REVISION (CBRICK_IO_SPACE + UINT64_C(0x01000000) + \
                               UINT64_C(0x600000))
/* Software bank 0 is c1's locational bank 2, sized and enabled. */
#define ENC_MD_BANK0 ((UINT64_C(2) << 32) | UINT64_C(0x3100))

static void enc_local_writeq(QTestState *qts, uint64_t address,
                             uint64_t value)
{
    uint8_t bytes[8];

    stq_be_p(bytes, value);
    g_assert_true(qtest_memwrite_cpu(qts, ENC_CPU, address, bytes, 8));
}

/*
 * What c1's PROM would do before anything here runs: size and enable
 * its bank 0 for DMA to reach, and give the node its NASID as its
 * number, which an interrupt packet's node field names. Until then the
 * node answers its local registers at node field 0.
 */
static void enc_prom_setup(QTestState *qts)
{
    uint64_t revision = 0;

    g_assert_cmpuint(qom_get_uint(qts, "/machine/node1", "nasid"), ==,
                     ENC_NASID);
    enc_local_writeq(qts, ENC_LOCAL_MD_MEMORY_CONFIG, ENC_MD_BANK0);
    g_assert_true(nasid_test_cpu_readq(qts, ENC_CPU, ENC_LOCAL_LB_REVISION,
                                       &revision));
    enc_local_writeq(qts, ENC_LOCAL_LB_REVISION,
                     (revision & ~(UINT64_C(0xff) << 32)) |
                     ((uint64_t)ENC_NASID << 32));
}

static QTestState *enc_start(const char *fault, const char *extra)
{
    QTestState *qts = reset_pool_getf(
        "-M sn-builder-bedrock-test,construction-fault=%s "
        "-cpu R14000 -smp 2,sockets=2,cores=1,threads=1 "
        "-m 128 -bios %s -nodefaults -display none %s",
        fault, shared_blank_file(0x100000), extra);

    enc_prom_setup(qts);
    return qts;
}

static void enc_writeq(QTestState *qts, uint64_t address, uint64_t value)
{
    uint8_t bytes[8];

    stq_be_p(bytes, value);
    g_assert_true(qtest_memwrite_cpu(qts, ENC_CPU, address, bytes, 8));
}

static uint64_t enc_readq(QTestState *qts, uint64_t address)
{
    uint64_t value = 0;

    g_assert_true(nasid_test_cpu_readq(qts, ENC_CPU, address, &value));
    return value;
}

static void enc_writel(QTestState *qts, uint64_t address, uint32_t value)
{
    uint8_t bytes[4];

    stl_be_p(bytes, value);
    g_assert_true(qtest_memwrite_cpu(qts, ENC_CPU, address, bytes, 4));
}

/*
 * One sgi-bridge-dma-test card in each slot, device 1 and device 2, of
 * every head of the three PICs: twelve cards, each with its own device
 * id so a configuration read names its slot.
 */
static char *enc_cards(const char *module)
{
    GString *args = g_string_new("");

    for (unsigned int pic = 0; pic < 3; pic++) {
        for (unsigned int head = 0; head < 2; head++) {
            g_autofree char *bus = enc_bus(module, pic, head);

            for (unsigned int dev = 1; dev <= 2; dev++) {
                g_string_append_printf(args,
                    "-device sgi-bridge-dma-test,id=enc%u%u%u,bus=%s,"
                    "addr=%u,device-id=0x%x%s ", pic, head, dev, bus, dev,
                    0x7000 | (pic << 8) | (head << 4) | dev,
                    dev == 2 ? ",interrupt-pin=2" : "");
            }
        }
    }
    return g_string_free(args, false);
}

#define ENC_CFG(w, h, d) (ENC_HEAD(w, h) + 0x20000 + ((uint64_t)(d) << 12))
#define ENC_DEVICE_REG(w, h, d) (ENC_HEAD(w, h) + 0x200 + ((d) - 1) * 8)
#define ENC_WINDOW(w, h, d) (ENC_HEAD(w, h) + 0x200000 * (uint64_t)(d))
#define ENC_DIR_MAP 0x80
/* The DMA card's read/write scratch word. */
#define ENC_LANE_SCRATCH 0x24
#define ENC_INT_STATUS 0x100
#define ENC_INT_ENABLE 0x108
#define ENC_INT_RESET 0x110
#define ENC_INT_CLEAR_ON_LOW 0x118
#define ENC_INT_DEST(pin) (0x130 + (pin) * 8)
/* Each card's BAR 0, at its own PCI memory megabyte. */
#define ENC_BAR(d) (UINT32_C(0x01000000) * (d))

/* Map a card's BAR 0 through its slot's PIO window and let it master. */
static void enc_card_start(QTestState *qts, unsigned int widget,
                           unsigned int head, unsigned int dev)
{
    enc_writel(qts, ENC_CFG(widget, head, dev) + PCI_BAR0, ENC_BAR(dev));
    enc_writel(qts, ENC_CFG(widget, head, dev) + PCI_COMMAND,
               PCI_COMMAND_MEMORY_MASTER);
    /* Bit 19 set: a byte stream, so the card's DMA keeps byte addresses. */
    enc_writeq(qts, ENC_DEVICE_REG(widget, head, dev),
               (1u << 19) | (1u << 12) | (ENC_BAR(dev) >> 20));
}

static void enc_card_writel(QTestState *qts, unsigned int widget,
                            unsigned int head, unsigned int dev,
                            unsigned int reg, uint32_t value)
{
    enc_writel(qts, ENC_WINDOW(widget, head, dev) + reg, value);
}

static void enc_card_set(QTestState *qts, unsigned int pic,
                         unsigned int head, const char *property,
                         uint64_t value)
{
    g_autofree char *path = g_strdup_printf("/machine/peripheral/enc%u%u1",
                                            pic, head);
    g_autoptr(QDict) reply = qtest_qmp(qts,
        "{ 'execute': 'qom-set', 'arguments': { 'path': %s, "
        "'property': %s, 'value': %" PRIu64 " } }", path, property, value);

    g_assert_false(qdict_haskey(reply, "error"));
}

/*
 * Point DIR_MAP of @pic's @head at widget @target. A packet to widget 10
 * is c1's memory, whose node field the XIO address carries in bits the
 * 2 GiB direct window takes from DIR_MAP's low field.
 */
static void enc_set_dir_map(QTestState *qts, unsigned int pic,
                            unsigned int head, unsigned int target)
{
    enc_writeq(qts, ENC_HEAD(enc_widgets[pic], head) + ENC_DIR_MAP,
               ((uint64_t)target << 20) |
               (target == 10 ? ENC_NODE >> 31 : 0));
}

/*
 * A seeded four-byte fill from slot 1 of @pic's @head to XIO @offset of
 * the widget its DIR_MAP names, started through the card's own test
 * properties so a downed link cannot stop the start. Returns the card's
 * DMA result.
 */
static uint32_t enc_card_fill(QTestState *qts, unsigned int pic,
                              unsigned int head, uint64_t offset,
                              uint32_t seed)
{
    g_autofree char *path = g_strdup_printf("/machine/peripheral/enc%u%u1",
                                            pic, head);

    g_assert_cmphex(offset, <, UINT64_C(0x80000000));
    enc_card_set(qts, pic, head, "test-address", 0x80000000u | offset);
    enc_card_set(qts, pic, head, "test-length", 4);
    enc_card_set(qts, pic, head, "test-seed", seed);
    enc_card_set(qts, pic, head, "test-command", 1);
    return qom_get_uint(qts, path, "test-result");
}

static char *enc_head_path(const char *module, unsigned int pic,
                           unsigned int head)
{
    static const char *const names[] = { "pic", "pic-lower", "pic-upper" };

    return pic ? g_strdup_printf("/machine/module2/%s-%s/head-%u", module,
                                 names[pic], head) :
                 g_strdup_printf("/machine/module2/pic/head-%u", head);
}

/* Drive interrupt input 0 of @pic's @head, as its slot 1 card's INTA. */
static void enc_raise(QTestState *qts, const char *module, unsigned int pic,
                      unsigned int head, bool level)
{
    g_autofree char *path = enc_head_path(module, pic, head);

    qtest_set_irq_in(qts, path, NULL, 0, level);
}

/* An XIO memory offset names that byte of c1's own memory. */
static bool enc_landed(QTestState *qts, uint64_t at, uint32_t seed)
{
    uint8_t seen[4];

    g_assert_true(qtest_memread_cpu(qts, ENC_CPU, ENC_NODE + at, seen,
                                    sizeof(seen)));
    for (unsigned int i = 0; i < sizeof(seen); i++) {
        if (seen[i] != (uint8_t)(seed + i)) {
            return false;
        }
    }
    return true;
}

static void enc_set_links_alive(QTestState *qts, uint16_t widgets)
{
    g_autoptr(QDict) response = qtest_qmp(qts,
        "{ 'execute': 'qom-set', 'arguments': { 'path': %s, "
        "'property': 'links-alive', 'value': %u } }", ENC_PXBOW, widgets);

    g_assert_false(qdict_haskey(response, "error"));
}

/* The crossbar's link status for a port, and its illegal-destination bit. */
#define ENC_XBOW_LINK_STATUS(w) (ENC_WIDGET(0) + 0x100 + ((w) - 8) * 0x40 + \
                                 0x10)
#define ENC_XBOW_ILLEGAL_DEST (UINT64_C(1) << 17)
#define ENC_XBOW_ERR_CMD 0x58

static bool enc_illegal_latched(QTestState *qts, unsigned int port)
{
    uint32_t status = 0;

    g_assert_true(nasid_test_cpu_readl(qts, ENC_CPU,
                                       ENC_XBOW_LINK_STATUS(port) + 4,
                                       &status));
    return status & ENC_XBOW_ILLEGAL_DEST;
}

static bool enc_any_illegal_latched(QTestState *qts)
{
    for (unsigned int port = 8; port < 16; port++) {
        if (enc_illegal_latched(qts, port)) {
            return true;
        }
    }
    return false;
}

static QTestState *enc_start_cards(const char *module)
{
    g_autofree char *cards = enc_cards(module);
    g_autofree char *extra = g_strdup_printf("-d guest_errors,unimp %s",
                                             cards);
    return enc_start(module, extra);
}

/*
 * Test 1: from c1, the crossbar's identity at widget 0 and the six PIC
 * heads at widgets 0xc, 0xd and 0xf; nothing at 8, 9, 0xa, 0xb or 0xe,
 * which take the unreachable drop and latch nothing on port 0xa; widget
 * 3 takes the illegal-destination path, latched on port 0xa. The
 * crossbar reports 10, 12, 13 and 15 present and alive, and again after
 * a link reset restores them.
 */
static void test_enclosure_widget_scan(const void *data)
{
    const char *module = data;
    QTestState *qts = enc_start(module, "");
    g_autofree char *linked = qom_get_str(qts, "/machine/node1",
                                          "pic-crossbar");
    static const unsigned int unreachable[] = { 8, 9, 0xa, 0xb, 0xe };
    uint32_t identity = 0;

    g_assert_cmpstr(linked, ==, "/machine/module2/pic");
    g_assert_true(nasid_test_cpu_readl(qts, ENC_CPU, ENC_WIDGET(0) + 4,
                                       &identity));
    g_assert_cmphex((identity >> 12) & 0xffff, ==, 0xd100);
    g_assert_cmphex(identity >> 28, ==, 5);
    for (size_t i = 0; i < ARRAY_SIZE(enc_widgets); i++) {
        for (unsigned int head = 0; head < 2; head++) {
            g_assert_true(nasid_test_cpu_readl(
                qts, ENC_CPU, ENC_HEAD(enc_widgets[i], head) + 4, &identity));
            g_assert_cmphex(identity, ==, (3u << 28) |
                            ((head ? 0xd112u : 0xd102u) << 12) | (0x24 << 1) |
                            1);
        }
    }
    for (size_t i = 0; i < ARRAY_SIZE(unreachable); i++) {
        g_assert_false(nasid_test_cpu_readl(
            qts, ENC_CPU, ENC_WIDGET(unreachable[i]) + 4, &identity));
    }
    g_assert_false(enc_illegal_latched(qts, 0xa));
    g_assert_false(nasid_test_cpu_readl(qts, ENC_CPU, ENC_WIDGET(3) + 4,
                                        &identity));
    g_assert_true(enc_illegal_latched(qts, 0xa));
    g_assert_cmphex(qom_get_uint(qts, ENC_PXBOW, "links-present"), ==,
                    0xb400);
    g_assert_cmphex(qom_get_uint(qts, ENC_PXBOW, "links-alive"), ==,
                    0xb400);
    enc_set_links_alive(qts, 0x8400);
    g_assert_false(nasid_test_cpu_readl(qts, ENC_CPU, ENC_HEAD(0xc, 0) + 4,
                                        &identity));
    qtest_system_reset(qts);
    enc_prom_setup(qts);
    g_assert_cmphex(qom_get_uint(qts, ENC_PXBOW, "links-alive"), ==,
                    0xb400);
    g_assert_true(nasid_test_cpu_readl(qts, ENC_CPU, ENC_HEAD(0xc, 0) + 4,
                                       &identity));
}

/*
 * Test 2: through each of the six heads, device 0 is reserved, devices
 * 1 and 2 are the slot's own cards and device 3 is empty. Device 0 and an
 * empty device are unclaimed configuration cycles, which fail.
 */
static void test_enclosure_configuration(const void *data)
{
    const char *module = data;
    QTestState *qts = enc_start_cards(module);
    uint32_t id = 0;

    for (unsigned int pic = 0; pic < 3; pic++) {
        for (unsigned int head = 0; head < 2; head++) {
            unsigned int w = enc_widgets[pic];

            g_assert_false(nasid_test_cpu_readl(qts, ENC_CPU,
                                                ENC_CFG(w, head, 0), &id));
            for (unsigned int dev = 1; dev <= 2; dev++) {
                g_assert_true(nasid_test_cpu_readl(
                    qts, ENC_CPU, ENC_CFG(w, head, dev), &id));
                g_assert_cmphex(id, ==, ((0x7000u | (pic << 8) |
                                          (head << 4) | dev) << 16) | 0x1b36);
            }
            g_assert_false(nasid_test_cpu_readl(qts, ENC_CPU,
                                                ENC_CFG(w, head, 3), &id));
        }
    }
}

/*
 * Test 3: a distinct value written through each head's slot 1 window
 * reads back there and nowhere else. DIR_MAP keeps bits 0-16 and 20-23
 * and reads the rest back clear.
 */
static void test_enclosure_pio_and_dir_map(const void *data)
{
    const char *module = data;
    QTestState *qts = enc_start_cards(module);

    for (unsigned int pic = 0; pic < 3; pic++) {
        for (unsigned int head = 0; head < 2; head++) {
            enc_card_start(qts, enc_widgets[pic], head, 1);
            enc_card_writel(qts, enc_widgets[pic], head, 1, DMA_REG_SEED,
                            0x5ee00000 | (pic << 4) | head);
        }
    }
    for (unsigned int pic = 0; pic < 3; pic++) {
        for (unsigned int head = 0; head < 2; head++) {
            uint32_t seed = 0;

            g_assert_true(nasid_test_cpu_readl(
                qts, ENC_CPU,
                ENC_WINDOW(enc_widgets[pic], head, 1) + DMA_REG_SEED, &seed));
            g_assert_cmphex(seed, ==, 0x5ee00000 | (pic << 4) | head);
            enc_writeq(qts, ENC_HEAD(enc_widgets[pic], head) + ENC_DIR_MAP,
                       UINT64_MAX);
            g_assert_cmphex(enc_readq(qts, ENC_HEAD(enc_widgets[pic], head) +
                                      ENC_DIR_MAP), ==,
                            UINT64_C(0x1ffff) | (UINT64_C(0xf) << 20));
        }
    }
}

/* c1's memory as its own XIO DMA reaches it, and as its CPU reads it. */
#define ENC_DMA_OFFSET UINT64_C(0x00100000)
/* c1's II inbound access register, one bit per source widget. */
#define ENC_II_INBOUND_ACCESS (IP53_IO_SPACE + ENC_NODE + \
                               UINT64_C(0x1400000) + 0x118)

/* The Bedrock's PI pending modify register as a packet from c1 names it. */
static uint64_t enc_pi_destination(QTestState *qts, unsigned int level)
{
    uint64_t nasid = qom_get_uint(qts, "/machine/node1", "nasid");

    g_assert_cmpuint(nasid, !=, 0);
    return ((uint64_t)level << 48) | (UINT64_C(1) << 47) | (nasid << 39) |
           UINT64_C(0x1800000) | 0x90;
}

static void enc_card_interrupt(QTestState *qts, unsigned int widget,
                               unsigned int head, unsigned int dev,
                               bool level)
{
    enc_card_writel(qts, widget, head, dev, DMA_REG_INTERRUPT, level);
}

/* Program input 0 of a head for level @level at c1's PI and enable it. */
static void enc_arm_interrupt(QTestState *qts, unsigned int widget,
                              unsigned int head, unsigned int level)
{
    enc_writeq(qts, ENC_HEAD(widget, head) + ENC_INT_DEST(0),
               enc_pi_destination(qts, level));
    enc_writeq(qts, ENC_HEAD(widget, head) + ENC_INT_CLEAR_ON_LOW, 1);
    enc_writeq(qts, ENC_HEAD(widget, head) + ENC_INT_ENABLE, 1);
}

/*
 * Test 4: from a card behind head 0 of each PIC, a DMA fill naming
 * widget 10 lands in c1's memory, and the Bedrock takes it as a packet
 * from that PIC's port: refusing that port's inbound access refuses it.
 * The card's INTA sets PI pending bit 52 through a set packet with level
 * 0x34, and its deassertion clears it. Levels 6 and 128 are refused
 * before dispatch, leaving the pending bits alone and the PIC's status
 * set. INTB reaches no PIC input.
 */
static void test_enclosure_dma_and_interrupts(const void *data)
{
    const char *module = data;
    QTestState *qts = enc_start_cards(module);
    uint64_t inbound = 0;

    for (unsigned int pic = 0; pic < 3; pic++) {
        unsigned int w = enc_widgets[pic];
        uint64_t at = ENC_DMA_OFFSET + pic * 0x100;
        uint32_t seed = 0x40 + pic * 8;

        enc_card_start(qts, w, 0, 1);
        enc_card_start(qts, w, 0, 2);
        enc_set_dir_map(qts, pic, 0, 10);
        g_assert_false(enc_landed(qts, at, seed));
        g_assert_cmpuint(enc_card_fill(qts, pic, 0, at, seed), ==, 0);
        g_assert_true(enc_landed(qts, at, seed));

        enc_arm_interrupt(qts, w, 0, IP53_PI_LEVEL);
        g_assert_cmphex(enc_readq(qts, ENC_PI_PENDING) &
                        IP53_PI_PENDING_BIT, ==, 0);
        enc_card_interrupt(qts, w, 0, 1, true);
        g_assert_cmphex(enc_readq(qts, ENC_HEAD(w, 0) + ENC_INT_STATUS) & 1,
                        ==, 1);
        g_assert_cmphex(enc_readq(qts, ENC_PI_PENDING) &
                        IP53_PI_PENDING_BIT, ==, IP53_PI_PENDING_BIT);
        enc_card_interrupt(qts, w, 0, 1, false);
        g_assert_cmphex(enc_readq(qts, ENC_PI_PENDING) &
                        IP53_PI_PENDING_BIT, ==, 0);

        for (unsigned int i = 0; i < 2; i++) {
            unsigned int level = i ? 128 : 6;
            uint64_t before = enc_readq(qts, ENC_PI_PENDING);

            enc_arm_interrupt(qts, w, 0, level);
            enc_card_interrupt(qts, w, 0, 1, true);
            g_assert_cmphex(enc_readq(qts, ENC_PI_PENDING), ==, before);
            g_assert_cmphex(enc_readq(qts, ENC_HEAD(w, 0) + ENC_INT_STATUS) &
                            1, ==, 1);
            enc_card_interrupt(qts, w, 0, 1, false);
        }

        /* INTB, from the slot 2 card, reaches no input. */
        enc_arm_interrupt(qts, w, 0, IP53_PI_LEVEL);
        enc_writeq(qts, ENC_HEAD(w, 0) + ENC_INT_RESET, 0xff);
        enc_card_interrupt(qts, w, 0, 2, true);
        g_assert_cmphex(enc_readq(qts, ENC_HEAD(w, 0) + ENC_INT_STATUS) &
                        0xff, ==, 0);
        g_assert_cmphex(enc_readq(qts, ENC_PI_PENDING) &
                        IP53_PI_PENDING_BIT, ==, 0);
        enc_card_interrupt(qts, w, 0, 2, false);
    }

    /*
     * The Bedrock takes each DMA as a packet from its PIC's port:
     * withdraw inbound access for widget 0xd and only the upper PIC's
     * write is refused.
     */
    g_assert_true(nasid_test_cpu_readq(qts, ENC_CPU, ENC_II_INBOUND_ACCESS,
                                       &inbound));
    enc_writeq(qts, ENC_II_INBOUND_ACCESS, inbound & ~(UINT64_C(1) << 0xd));
    for (unsigned int pic = 0; pic < 3; pic++) {
        uint64_t at = ENC_DMA_OFFSET + 0x1000 + pic * 0x100;

        enc_card_fill(qts, pic, 0, at, 0x90 + pic);
        g_assert_cmpint(enc_landed(qts, at, 0x90 + pic), ==, pic != 2);
    }
}

/*
 * Test 5: link down and misrouting. A downed sending link (the lower
 * PIC's own, 0xc) reaches no crossbar region; a downed host link takes
 * the unreachable drop on each sender's port. Neither writes memory,
 * latches anything or delivers an interrupt, and each PIC's interrupt
 * status stays set. Widget 3 is an illegal destination, latched on the
 * sender's port; 9, 11 and the sender's own widget are unreachable.
 * Widget 0 reaches the crossbar's registers, and a peer widget another
 * PIC's card.
 */
static void test_enclosure_link_down_and_misrouting(const void *data)
{
    const char *module = data;
    QTestState *qts = enc_start_cards(module);
    static const unsigned int unreachable[] = { 9, 11 };
    uint32_t word = 0;

    for (unsigned int pic = 0; pic < 3; pic++) {
        enc_card_start(qts, enc_widgets[pic], 0, 1);
        enc_arm_interrupt(qts, enc_widgets[pic], 0, IP53_PI_LEVEL);
    }

    /* Sending link down: the lower PIC's own link, 0xc. */
    enc_set_dir_map(qts, 1, 0, 10);
    enc_set_links_alive(qts, 0xb400 & ~(1u << 0xc));
    g_assert_cmpuint(enc_card_fill(qts, 1, 0, ENC_DMA_OFFSET, 0x11), !=, 0);
    g_assert_false(enc_landed(qts, ENC_DMA_OFFSET, 0x11));
    enc_raise(qts, module, 1, 0, true);
    g_assert_cmphex(enc_readq(qts, ENC_PI_PENDING) & IP53_PI_PENDING_BIT,
                    ==, 0);
    enc_raise(qts, module, 1, 0, false);
    /* The middle PIC's traffic still arrives. */
    enc_set_dir_map(qts, 0, 0, 10);
    g_assert_cmpuint(enc_card_fill(qts, 0, 0, ENC_DMA_OFFSET + 0x100, 0x22),
                     ==, 0);
    g_assert_true(enc_landed(qts, ENC_DMA_OFFSET + 0x100, 0x22));
    g_assert_false(enc_any_illegal_latched(qts));
    enc_set_links_alive(qts, 0xb400);
    g_assert_cmphex(enc_readq(qts, ENC_HEAD(0xc, 0) + ENC_INT_STATUS) & 1,
                    ==, 1);

    /*
     * Host link down: every PIC's DMA and interrupt are dropped. The
     * processor reaches the brick only through that link, so DIR_MAP is
     * set first.
     */
    for (unsigned int pic = 0; pic < 3; pic++) {
        enc_set_dir_map(qts, pic, 0, 10);
    }
    enc_set_links_alive(qts, 0xb400 & ~(1u << 0xa));
    for (unsigned int pic = 0; pic < 3; pic++) {
        uint64_t at = ENC_DMA_OFFSET + 0x200 + pic * 0x10;

        g_assert_cmpuint(enc_card_fill(qts, pic, 0, at, 0x30 + pic), !=, 0);
        g_assert_false(enc_landed(qts, at, 0x30 + pic));
        enc_raise(qts, module, pic, 0, true);
        enc_raise(qts, module, pic, 0, false);
    }
    enc_set_links_alive(qts, 0xb400);
    g_assert_cmphex(enc_readq(qts, ENC_PI_PENDING) & IP53_PI_PENDING_BIT,
                    ==, 0);
    g_assert_false(enc_any_illegal_latched(qts));
    for (unsigned int pic = 0; pic < 3; pic++) {
        g_assert_cmphex(enc_readq(qts, ENC_HEAD(enc_widgets[pic], 0) +
                                  ENC_INT_STATUS) & 1, ==, 1);
    }

    /* Unreachable: 9, 11 and the sender's own widget latch nothing. */
    for (unsigned int pic = 0; pic < 3; pic++) {
        for (size_t i = 0; i <= ARRAY_SIZE(unreachable); i++) {
            unsigned int target = i < ARRAY_SIZE(unreachable) ?
                                  unreachable[i] : enc_widgets[pic];

            enc_set_dir_map(qts, pic, 0, target);
            g_assert_cmpuint(enc_card_fill(qts, pic, 0, ENC_DMA_OFFSET,
                                           0x50), !=, 0);
        }
    }
    g_assert_false(enc_any_illegal_latched(qts));

    /*
     * Widget 0: the packet-timeout register, a 20-bit word in the low
     * half of its doubleword at 0x28, takes the fill; past the register
     * view nothing answers.
     */
    enc_set_dir_map(qts, 2, 0, 0);
    g_assert_cmpuint(enc_card_fill(qts, 2, 0, 0x2c, 0x01), ==, 0);
    g_assert_true(nasid_test_cpu_readl(qts, ENC_CPU, ENC_WIDGET(0) + 0x2c,
                                       &word));
    g_assert_cmphex(word, ==, 0x01020304 & 0xfffff);
    /* DIR_MAP's low field 2 puts the window at XIO 0x100000000. */
    enc_writeq(qts, ENC_HEAD(0xd, 0) + ENC_DIR_MAP, 2);
    g_assert_cmpuint(enc_card_fill(qts, 2, 0, 0x2c, 0x60), ==, 2);
    g_assert_true(nasid_test_cpu_readl(qts, ENC_CPU, ENC_WIDGET(0) + 0x2c,
                                       &word));
    g_assert_cmphex(word, ==, 0x01020304 & 0xfffff);
    g_assert_false(enc_any_illegal_latched(qts));

    /* Live peer: the lower PIC's card writes the upper PIC's card. */
    enc_set_dir_map(qts, 1, 0, 0xd);
    g_assert_cmpuint(enc_card_fill(qts, 1, 0, UINT64_C(0x40000000) +
                                   ENC_BAR(1) + ENC_LANE_SCRATCH, 0x70),
                     ==, 0);
    g_assert_true(nasid_test_cpu_readl(qts, ENC_CPU, ENC_WINDOW(0xd, 0, 1) +
                                       ENC_LANE_SCRATCH, &word));
    g_assert_cmphex(word, ==, 0x70717273);
    g_assert_false(enc_landed(qts, ENC_DMA_OFFSET + 0x300, 0x70));
    /* The upper PIC reaches the middle PIC's card the same way. */
    enc_set_dir_map(qts, 2, 0, 0xf);
    g_assert_cmpuint(enc_card_fill(qts, 2, 0, UINT64_C(0x40000000) +
                                   ENC_BAR(1) + ENC_LANE_SCRATCH, 0x74),
                     ==, 0);
    g_assert_true(nasid_test_cpu_readl(qts, ENC_CPU, ENC_WINDOW(0xf, 0, 1) +
                                       ENC_LANE_SCRATCH, &word));
    g_assert_cmphex(word, ==, 0x74757677);
    /* With the target's link down, the sender's port drops the write. */
    enc_set_links_alive(qts, 0xb400 & ~(1u << 0xd));
    enc_set_dir_map(qts, 1, 0, 0xd);
    g_assert_cmpuint(enc_card_fill(qts, 1, 0, UINT64_C(0x40000000) +
                                   ENC_BAR(1) + ENC_LANE_SCRATCH, 0x78),
                     !=, 0);
    enc_set_links_alive(qts, 0xb400);
    g_assert_true(nasid_test_cpu_readl(qts, ENC_CPU, ENC_WINDOW(0xd, 0, 1) +
                                       ENC_LANE_SCRATCH, &word));
    g_assert_cmphex(word, ==, 0x70717273);

    /* Illegal: widget 3, latched on the sender's port. */
    enc_set_dir_map(qts, 1, 0, 3);
    g_assert_cmpuint(enc_card_fill(qts, 1, 0, ENC_DMA_OFFSET, 0x80), !=, 0);
    g_assert_true(enc_illegal_latched(qts, 0xc));
    g_assert_false(enc_illegal_latched(qts, 0xa));
}

static uint64_t enc_packets(QTestState *qts, const char *module,
                            unsigned int pic)
{
    g_autofree char *head = enc_head_path(module, pic, 0);
    g_autofree char *path = g_path_get_dirname(head);

    return qom_get_uint(qts, path, "x-test-linked-packet-count");
}

/*
 * Test 6: the enclosure head policy leaves out each IP53 compatibility
 * behaviour, on all six heads.
 *
 * - Held input: a cleared PI bit stays clear while INTA is held, with
 *   no packet sent; only a new rising edge sends one.
 * - Identity: the aligned doubleword and base + 4 read the same value,
 *   with bit zero set.
 */
static void test_enclosure_head_policy(const void *data)
{
    const char *module = data;
    QTestState *qts = enc_start_cards(module);

    for (unsigned int pic = 0; pic < 3; pic++) {
        unsigned int w = enc_widgets[pic];

        for (unsigned int head = 0; head < 2; head++) {
            uint64_t base = ENC_HEAD(w, head);
            uint32_t word = 0;

            g_assert_cmphex(enc_readq(qts, base), ==,
                            (3u << 28) | ((head ? 0xd112u : 0xd102u) << 12) |
                            (0x24 << 1) | 1);
            g_assert_true(nasid_test_cpu_readl(qts, ENC_CPU, base + 4,
                                               &word));
            g_assert_cmphex(word, ==, enc_readq(qts, base));
            enc_writeq(qts, base + 0x20, 0x5);
            g_assert_cmphex(enc_readq(qts, base + 0x20), ==, 0x5);
        }

        /* Held input, from head 0's slot 1 card. */
        enc_card_start(qts, w, 0, 1);
        enc_arm_interrupt(qts, w, 0, IP53_PI_LEVEL);
        enc_card_interrupt(qts, w, 0, 1, true);
        g_assert_cmphex(enc_readq(qts, ENC_PI_PENDING) & IP53_PI_PENDING_BIT,
                        ==, IP53_PI_PENDING_BIT);
        enc_writeq(qts, ENC_PI_PENDING_MODIFY, IP53_PI_LEVEL);
        g_assert_cmphex(enc_readq(qts, ENC_PI_PENDING) & IP53_PI_PENDING_BIT,
                        ==, 0);
        {
            uint64_t sent = enc_packets(qts, module, pic);

            qtest_clock_step(qts, 10 * 1000 * 1000);
            g_assert_cmphex(enc_readq(qts, ENC_PI_PENDING) &
                            IP53_PI_PENDING_BIT, ==, 0);
            g_assert_cmpuint(enc_packets(qts, module, pic), ==, sent);
            enc_card_interrupt(qts, w, 0, 1, false);
            enc_card_interrupt(qts, w, 0, 1, true);
            /* The clear on deassertion and one new set packet. */
            g_assert_cmpuint(enc_packets(qts, module, pic), ==, sent + 2);
            g_assert_cmphex(enc_readq(qts, ENC_PI_PENDING) &
                            IP53_PI_PENDING_BIT, ==, IP53_PI_PENDING_BIT);
            enc_card_interrupt(qts, w, 0, 1, false);
        }
    }
}

static uint64_t enc_cpu_read(QTestState *qts, uint64_t address,
                             unsigned int size)
{
    uint8_t bytes[8];

    g_assert_true(qtest_memread_cpu(qts, ENC_CPU, address, bytes, size));
    return ldn_be_p(bytes, size);
}

static void enc_cpu_write(QTestState *qts, uint64_t address, unsigned int size,
                          uint32_t value)
{
    uint8_t bytes[4];

    stn_be_p(bytes, size, value);
    g_assert_true(qtest_memwrite_cpu(qts, ENC_CPU, address, bytes, size));
}

static QTestState *enc_start_lane_cards(const char *module)
{
    g_autofree char *bus = enc_bus(module, 0, 0);
    g_autofree char *cards = enc_cards(module);
    g_autofree char *extra = g_strdup_printf(
        "-d guest_errors,unimp %s -device sgi-ioc4,bus=%s,addr=3,"
        "clock-hz=66666667", cards, bus);

    return enc_start(module, extra);
}

static uint64_t enc_start_wide(QTestState *qts)
{
    enc_card_start(qts, 0xf, 0, 1);
    enc_writel(qts, ENC_CFG(0xf, 0, 1) + PCI_BASE_ADDRESS_1,
               ENC_BAR(1) + 0x100000);
    return ENC_WINDOW(0xf, 0, 1) + 0x100000;
}

/*
 * Test 7: the test card's constant is 0x0123456789abcdef, so a processor
 * read names the PCI byte it reached: XOR 3 for a byte, XOR 2 for a halfword.
 */
static void test_enclosure_cpu_pio_lanes(const void *data)
{
    QTestState *qts = enc_start_lane_cards(data);
    const uint64_t wide = enc_start_wide(qts);
    const uint8_t expect[] = { 0x89, 0xab, 0xcd, 0xef };

    for (unsigned int i = 0; i < ARRAY_SIZE(expect); i++) {
        g_assert_cmphex(enc_cpu_read(qts, wide + i, 1), ==, expect[i]);
    }
    g_assert_cmphex(enc_cpu_read(qts, wide, 2), ==, 0x89ab);
    g_assert_cmphex(enc_cpu_read(qts, wide, 4), ==, 0x89abcdef);
    g_assert_cmphex(enc_cpu_read(qts, wide, 8), ==,
                    UINT64_C(0x89abcdef01234567));
}

/* Test 8: a byte write lands at XOR 3 and a halfword at XOR 2. */
static void test_enclosure_cpu_pio_write_lanes(const void *data)
{
    QTestState *qts = enc_start_lane_cards(data);
    const uint64_t wide = enc_start_wide(qts);

    enc_cpu_write(qts, wide + 8, 1, 0xa5);
    g_assert_cmphex(enc_cpu_read(qts, wide + 8, 4), ==, 0xa5000000);
    enc_cpu_write(qts, wide + 0xa, 2, 0x1234);
    g_assert_cmphex(enc_cpu_read(qts, wide + 8, 4), ==, 0xa5001234);
}

/* Test 9: the self-ordered IOC4 keeps processor order: BAR 0 + 0x24 is 1. */
static void test_enclosure_ioc4_keeps_processor_order(const void *data)
{
    QTestState *qts = enc_start_lane_cards(data);

    enc_card_start(qts, 0xf, 0, 3);
    g_assert_cmphex(enc_cpu_read(qts, ENC_WINDOW(0xf, 0, 3) + 0x24, 4), ==, 1);
}

/*
 * Test 10: a card's 64-bit address naming widget 10 reaches memory from all
 * three PICs: bit 55 set keeps byte order, clear reverses each word.
 */
static void test_enclosure_direct64_dma(const void *data)
{
    QTestState *qts = enc_start_cards(data);
    const uint64_t host = (UINT64_C(0xa) << 60) | ENC_NODE;

    for (unsigned int pic = 0; pic < 3; pic++) {
        const uint32_t seed = 0xd0 + 0x10 * pic;
        const uint64_t at = ENC_DMA_OFFSET + 0x100 * pic;

        enc_card_start(qts, enc_widgets[pic], 0, 1);
        enc_card_set(qts, pic, 0, "test-address", host | BIT_ULL(55) | at);
        enc_card_set(qts, pic, 0, "test-length", 4);
        enc_card_set(qts, pic, 0, "test-seed", seed);
        enc_card_set(qts, pic, 0, "test-command", 1);
        g_assert_true(enc_landed(qts, at, seed));
        enc_card_set(qts, pic, 0, "test-address", host | (at + 0x40));
        enc_card_set(qts, pic, 0, "test-command", 1);
        g_assert_cmphex(enc_cpu_read(qts, ENC_NODE + at + 0x40, 4), ==,
                        ((seed + 3) << 24) | ((seed + 2) << 16) |
                        ((seed + 1) << 8) | seed);
        enc_card_set(qts, pic, 0, "test-address",
                     host | BIT_ULL(55) | BIT_ULL(54) | (at + 0x80));
        enc_card_set(qts, pic, 0, "test-command", 1);
        g_assert_false(enc_landed(qts, at + 0x80, seed));
    }
}

/*
 * Test 12: a 32-bit access at slot + 4 reaches the low half of a 64-bit
 * register, on every head; the aligned 32-bit slot stays refused.
 */
static void test_enclosure_cpu_word_view(const void *data)
{
    QTestState *qts = enc_start_cards(data);

    for (unsigned int pic = 0; pic < 3; pic++) {
        for (unsigned int head = 0; head < 2; head++) {
            uint64_t base = ENC_HEAD(enc_widgets[pic], head);

            enc_writel(qts, base + 0x204, 0x1010);
            g_assert_cmphex(enc_readq(qts, base + 0x200), ==, 0x1010);
            g_assert_cmphex(enc_cpu_read(qts, base + 0x204, 4), ==, 0x1010);
            g_assert_cmphex(enc_cpu_read(qts, base + 0x200, 4), ==, 0);
            enc_writel(qts, base + 0x214, 0x1020);
            g_assert_cmphex(enc_readq(qts, base + 0x210), ==, 0x1020);
            g_assert_cmphex(enc_readq(qts, base + 0x200), ==, 0x1010);
        }
    }
}

/*
 * Test 13: the PROM's bridge_sanity steps for one test number, in 32-bit
 * accesses: an error test at +0x7c reaches +0x104 and the PI.
 */
static void test_enclosure_prom_bridge_sanity(const void *data)
{
    QTestState *qts = enc_start_cards(data);
    const unsigned int numbers[] = { 7, 19 };

    for (unsigned int pic = 0; pic < 3; pic++) {
        uint64_t base = ENC_HEAD(enc_widgets[pic], 0);
        uint64_t modify = enc_pi_destination(qts, 0) & (BIT_ULL(48) - 1);

        enc_writel(qts, base + 0x3c, 0xa5a5a5a5);
        g_assert_cmphex(enc_cpu_read(qts, base + 0x3c, 4), ==, 0xa5a5a5a5);
        enc_writel(qts, base + 0x34, modify >> 32);
        enc_writel(qts, base + 0x3c, (uint32_t)modify);
        enc_writel(qts, base + 0x10c, 0x01000000);
        for (unsigned int i = 0; i < ARRAY_SIZE(numbers); i++) {
            unsigned int n = numbers[i];

            enc_writel(qts, base + 0x12c, n);
            g_assert_cmphex(enc_cpu_read(qts, base + 0x12c, 4), ==, n);
            enc_writel(qts, base + 0x7c, 0xdeadbeef);
            g_assert_cmphex(enc_cpu_read(qts, base + 0x104, 4), ==,
                            0x01000000);
            g_assert_cmphex(enc_readq(qts, ENC_PI_PENDING) & BIT_ULL(n), ==,
                            BIT_ULL(n));
            enc_writeq(qts, ENC_PI_PENDING_MODIFY, n);
            enc_writeq(qts, base + ENC_INT_RESET, BIT_ULL(24));
        }
        enc_writel(qts, base + 0x10c, 0);
    }
}

/*
 * Test 14: bridge_sanity's compares pass on every head, before and after a
 * reset; writes keep bits 28:27 and drop reserved ones.
 */
static void test_enclosure_prom_reset_values(const void *data)
{
    static const uint32_t device[] = {
        0x18001000, 0x18001002, 0x18001004, 0x18001005,
    };
    QTestState *qts = enc_start_cards(data);

    for (unsigned int pass = 0; pass < 2; pass++) {
        for (unsigned int pic = 0; pic < 3; pic++) {
            for (unsigned int head = 0; head < 2; head++) {
                uint64_t base = ENC_HEAD(enc_widgets[pic], head);

                g_assert_cmphex(enc_cpu_read(qts, base + 0x2c, 4) & 0xfffff,
                                ==, 0xfffff);
                g_assert_cmphex(enc_cpu_read(qts, base + 0x24, 4), ==,
                                0x0f00320f);
                for (unsigned int dev = 0; dev < 4; dev++) {
                    g_assert_cmphex(enc_cpu_read(qts, base + 0x204 + dev * 8,
                                                 4), ==, device[dev]);
                }
                if (!pass) {
                    enc_writel(qts, base + 0x24,
                               (0x0f003200 & ~0xfu) | enc_widgets[pic]);
                    g_assert_cmphex(enc_cpu_read(qts, base + 0x24, 4) &
                                    0xffffff00, ==, 0x0f003200);
                    enc_writel(qts, base + 0x204, 0x98001010);
                    g_assert_cmphex(enc_cpu_read(qts, base + 0x204, 4), ==,
                                    0x18001010);
                    enc_writel(qts, base + 0x24, 0x1f003200 | enc_widgets[pic]);
                    g_assert_cmphex(enc_cpu_read(qts, base + 0x24, 4), ==,
                                    0x0f003200 | enc_widgets[pic]);
                }
            }
        }
        if (!pass) {
            qtest_system_reset(qts);
            enc_prom_setup(qts);
        }
    }
}

static QTestState *ixbrick_migration_start(const char *prom, bool previous)
{
    g_autofree char *args = g_strdup_printf(
        "-M origin3000,topology=origin3200-with-ixbrick -cpu R12000 -smp 8 "
        "-m 1024 -bios %s -nodefaults -display none -S%s", prom,
        previous ? "" : " -incoming defer");

    return previous ?
        qtest_init_ext("QTEST_QEMU_BINARY_SRC", args, NULL, true) :
        qtest_init(args);
}

/* Test 11: a stream from a binary older than the direct64 rule is refused. */
static void test_ixbrick_pic_previous_binary_refused(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *dir = NULL;
    g_autofree char *socket = NULL;
    g_autofree char *uri = NULL;
    g_autofree char *prom = NULL;
    QTestState *from, *to;

    if (!g_test_subprocess()) {
        g_test_trap_subprocess(NULL, 30 * G_USEC_PER_SEC, 0);
        g_test_trap_assert_passed();
        g_test_trap_assert_stderr("*PIC direct64 policy mismatch*");
        return;
    }
    dir = g_dir_make_tmp("sn-builder-ixbrick-old-pic-XXXXXX", &error);
    g_assert_no_error(error);
    socket = g_build_filename(dir, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    prom = zero_prom_file("sn-builder-ixbrick-prom-XXXXXX");
    from = ixbrick_migration_start(prom, true);
    to = ixbrick_migration_start(prom, false);
    qtest_set_expected_status(to, EXIT_FAILURE);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    {
        int64_t deadline = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;

        while (qtest_probe_child(to)) {
            g_assert_cmpint(g_get_monotonic_time(), <, deadline);
            g_usleep(1000);
        }
    }
    if (qtest_probe_child(from)) {
        qtest_qmp_assert_success(from, "{'execute':'quit'}");
    }
    qtest_quit(to);
    qtest_quit(from);
    g_unlink(socket);
    g_unlink(prom);
    g_rmdir(dir);
}

/* Both enclosures build the same way until the IX-brick's IO9 is fitted. */
static const char *const enc_modules[] = { "pxbrick", "ixbrick" };

static const struct {
    const char *name;
    GTestDataFunc test;
    bool quick;
} enc_cases[] = {
    { "widget-scan", test_enclosure_widget_scan, false },
    { "configuration", test_enclosure_configuration, true },
    { "pio-dir-map", test_enclosure_pio_and_dir_map, false },
    { "dma-interrupts", test_enclosure_dma_and_interrupts, true },
    { "link-down", test_enclosure_link_down_and_misrouting, false },
    { "head-policy", test_enclosure_head_policy, false },
    { "cpu-pio-lanes", test_enclosure_cpu_pio_lanes, false },
    { "cpu-pio-write-lanes", test_enclosure_cpu_pio_write_lanes, false },
    { "ioc4-processor-order", test_enclosure_ioc4_keeps_processor_order, false },
    { "direct64-dma", test_enclosure_direct64_dma, false },
    { "cpu-word-view", test_enclosure_cpu_word_view, false },
    { "prom-bridge-sanity", test_enclosure_prom_bridge_sanity, false },
    { "prom-reset-values", test_enclosure_prom_reset_values, false },
};

static QTestState *nbrick_start(const char *prom, const char *extra)
{
    return qtest_initf("-M sn-builder-bedrock-test,"
                       "construction-fault=cbrick-nbrick -cpu R14000 "
                       "-smp 4,sockets=4,cores=1,threads=1 -m 256 -bios %s "
                       "-nodefaults -display none %s", prom, extra);
}

/*
 * An N-brick-shaped module of four XBridges, each cabled to one of four
 * C-bricks on a Crosstown2 port and to a board on the other. The chips
 * are xbridge0 to xbridge3 in the one module. Each node reaches the
 * board on its own chip at that chip's free port, and no other: a value
 * each node writes to its board's interrupt enable reads back only
 * through that node.
 */
static void test_nbrick_each_node_reaches_its_own_board(void)
{
    g_autofree char *prom = cbrick_blank_prom();
    QTestState *qts = nbrick_start(prom, "");

    for (unsigned int k = 0; k < 4; k++) {
        unsigned int host = k % 2 ? 0xb : 0xa;
        unsigned int board = k % 2 ? 0xa : 0xb;
        g_autofree char *node = g_strdup_printf("/machine/node%u", k);
        g_autofree char *chip_name = g_strdup_printf("xbridge%u", k);
        g_autofree char *chip = g_strdup_printf("/machine/module4/%s",
                                                chip_name);
        g_autofree char *board_name = g_strdup_printf("pipe-board%u", k);
        g_autofree char *chip_type = qom_child_type(qts, "/machine/module4",
                                                    chip_name);
        g_autofree char *board_type = qom_child_type(qts, "/machine/module5",
                                                     board_name);
        g_autofree char *linked = qom_get_str(qts, node, "xbridge");
        g_autofree char *prefix = qom_get_str(qts, chip, "bus-prefix");
        g_autofree char *bedrock = g_strdup_printf("node%u", k);
        uint32_t identity = 0;
        uint8_t bytes[4];

        g_assert_cmpstr(chip_type, ==, "sgi-xbridge");
        g_assert_cmpstr(board_type, ==, "sgi-pci-carrier");
        g_assert_cmpstr(linked, ==, chip);
        g_assert_cmpstr(prefix, ==, "nbrick-");
        g_assert_cmpuint(qom_get_uint(qts, chip, "host-port"), ==, host);
        g_assert_true(cbrick_bedrock_links(qts, bedrock, host));
        g_assert_true(cbrick_bedrock_links(qts, bedrock, board));
        g_assert_false(cbrick_bedrock_links(qts, bedrock, 14));
        g_assert_false(cbrick_bedrock_links(qts, bedrock, 15));

        g_assert_true(nasid_test_cpu_readl(qts, k, CBRICK_WIDGET(board) + 4,
                                           &identity));
        g_assert_cmphex((identity >> 12) & 0xffff, ==, 0xc002);
        stl_be_p(bytes, 1u << k);
        g_assert_true(qtest_memwrite_cpu(qts, k,
                                         CBRICK_WIDGET(board) +
                                         NBRICK_INT_ENABLE,
                                         bytes, sizeof(bytes)));
    }
    for (unsigned int k = 0; k < 4; k++) {
        unsigned int board = k % 2 ? 0xa : 0xb;
        uint32_t enable = 0;

        g_assert_true(nasid_test_cpu_readl(qts, k, CBRICK_WIDGET(board) +
                                           NBRICK_INT_ENABLE, &enable));
        g_assert_cmphex(enable, ==, 1u << k);
    }
    qtest_quit(qts);
    g_unlink(prom);
}

/*
 * The four chips share their module's bus prefix. Save and restore the
 * fixture, so each board's state comes back on its own chip.
 */
static void test_nbrick_save_restore(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *prom = cbrick_blank_prom();
    g_autofree char *dir = g_dir_make_tmp("sn-builder-nbrick-migrate-XXXXXX",
                                          &error);
    g_autofree char *socket = NULL;
    g_autofree char *uri = NULL;
    QTestState *from, *to;

    g_assert_no_error(error);
    socket = g_build_filename(dir, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    from = nbrick_start(prom, "-S");
    to = nbrick_start(prom, "-S -incoming defer");
    for (unsigned int k = 0; k < 4; k++) {
        uint8_t bytes[4];

        stl_be_p(bytes, 0x10u << k);
        g_assert_true(qtest_memwrite_cpu(from, k,
                                         CBRICK_WIDGET(k % 2 ? 0xa : 0xb) +
                                         NBRICK_INT_ENABLE,
                                         bytes, sizeof(bytes)));
    }
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    sgi_wait_migration_status(from, "completed", 30);
    sgi_wait_migration_status(to, "completed", 30);
    for (unsigned int k = 0; k < 4; k++) {
        uint32_t enable = 0;

        g_assert_true(nasid_test_cpu_readl(to, k,
                                           CBRICK_WIDGET(k % 2 ? 0xa : 0xb) +
                                           NBRICK_INT_ENABLE, &enable));
        g_assert_cmphex(enable, ==, 0x10u << k);
    }
    qtest_quit(to);
    qtest_quit(from);
    g_unlink(socket);
    g_unlink(prom);
    g_rmdir(dir);
}

/* The V-brick fixture's module, its midplane XBridge and its V12 slot. */
#define VBRICK_MODULE "/machine/module3"
#define VBRICK_XBRIDGE VBRICK_MODULE "/xbridge"
#define VBRICK_V12_PORT 8

/*
 * An Onyx 3000 with a V-brick: c1's XIO cable meets port A of the
 * V-brick's midplane XBridge, built in the V-brick's own module, and the
 * V12 pipe record sits on that chip's Crosstalk port 8. A pipe fitted by
 * the record's id answers c1 at that widget with the VPro identity, part
 * 0xc013 and manufacturer 0x23. c0, which hosts the I-brick, decodes no
 * widget there, and with no pipe fitted the slot stays empty.
 */
static void test_vbrick_v12_reached_only_from_its_cbrick(const void *data)
{
    bool fitted = GPOINTER_TO_UINT(data);
    g_autofree char *prom = cbrick_blank_prom();
    QTestState *qts = cbrick_start("cbrick-vbrick", prom, fitted ?
                                   "-device sgi-odyssey,slot=vbrick-v12" :
                                   "");
    g_autofree char *chip = qom_child_type(qts, VBRICK_MODULE, "xbridge");
    g_autofree char *linked = qom_get_str(qts, "/machine/node1", "xbridge");
    g_autofree char *prefix = qom_get_str(qts, VBRICK_XBRIDGE, "bus-prefix");
    uint32_t identity = 0;

    g_assert_cmpstr(chip, ==, "sgi-xbridge");
    g_assert_cmpstr(linked, ==, VBRICK_XBRIDGE);
    g_assert_cmpstr(prefix, ==, "vbrick-");
    g_assert_cmpuint(qom_get_uint(qts, VBRICK_XBRIDGE, "host-port"), ==, 0xa);
    g_assert_true(cbrick_bedrock_links(qts, "node1", 0xa));
    g_assert_true(cbrick_bedrock_links(qts, "node1", VBRICK_V12_PORT));
    for (unsigned int widget = 0x8; widget < 16; widget++) {
        if (widget != 0xa && widget != VBRICK_V12_PORT) {
            g_assert_false(cbrick_bedrock_links(qts, "node1", widget));
        }
    }
    g_assert_false(cbrick_bedrock_links(qts, "node0", VBRICK_V12_PORT));

    /* The V-brick's crossbar answers c1 at the port its cable meets. */
    g_assert_true(nasid_test_cpu_readl(qts, 1, CBRICK_WIDGET(0xa) + 4,
                                       &identity));
    g_assert_cmphex((identity >> 12) & 0xffff, ==, 0xd000);
    if (fitted) {
        g_autofree char *v12 = qom_child_type(qts, VBRICK_MODULE,
                                              "vbrick-v12");

        g_assert_cmpstr(v12, ==, "sgi-odyssey");
        g_assert_true(nasid_test_cpu_readl(qts, 1,
                                           CBRICK_WIDGET(VBRICK_V12_PORT) + 4,
                                           &identity));
        g_assert_cmphex((identity >> 12) & 0xffff, ==, 0xc013);
        g_assert_cmphex((identity >> 1) & 0x7ff, ==, 0x23);
    } else {
        /* No widget answers: the XBridge model's empty port reads zero. */
        g_assert_true(nasid_test_cpu_readl(qts, 1,
                                           CBRICK_WIDGET(VBRICK_V12_PORT) + 4,
                                           &identity));
        g_assert_cmphex(identity, ==, 0);
    }
    g_assert_false(nasid_test_cpu_readl(qts, 0,
                                        CBRICK_WIDGET(VBRICK_V12_PORT) + 4,
                                        &identity));
    qtest_quit(qts);
    g_unlink(prom);
}

/* The V12's interrupt destination, low word, a plain read-write register. */
#define VBRICK_V12_INT_DEST_LOWER 0x38

/*
 * Save and restore the V-brick fixture with its V12 fitted: a value c1
 * writes to the V12 comes back through c1 on the restored machine.
 */
static void test_vbrick_save_restore(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *prom = cbrick_blank_prom();
    g_autofree char *dir = g_dir_make_tmp("sn-builder-vbrick-migrate-XXXXXX",
                                          &error);
    const char *pipe = "-device sgi-odyssey,slot=vbrick-v12";
    const uint64_t reg = CBRICK_WIDGET(VBRICK_V12_PORT) +
                         VBRICK_V12_INT_DEST_LOWER;
    g_autofree char *socket = NULL;
    g_autofree char *uri = NULL;
    g_autofree char *from_extra = NULL;
    g_autofree char *to_extra = NULL;
    QTestState *from, *to;
    uint32_t value = 0;
    uint8_t bytes[4];

    g_assert_no_error(error);
    socket = g_build_filename(dir, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    from_extra = g_strdup_printf("-S %s", pipe);
    to_extra = g_strdup_printf("-S -incoming defer %s", pipe);
    from = cbrick_start("cbrick-vbrick", prom, from_extra);
    to = cbrick_start("cbrick-vbrick", prom, to_extra);
    stl_be_p(bytes, 0x5a5a1234);
    g_assert_true(qtest_memwrite_cpu(from, 1, reg, bytes, sizeof(bytes)));
    g_assert_true(nasid_test_cpu_readl(from, 1, reg, &value));
    g_assert_cmphex(value, ==, 0x5a5a1234);
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    sgi_wait_migration_status(from, "completed", 30);
    sgi_wait_migration_status(to, "completed", 30);
    g_assert_true(nasid_test_cpu_readl(to, 1, reg, &value));
    g_assert_cmphex(value, ==, 0x5a5a1234);
    qtest_quit(to);
    qtest_quit(from);
    g_unlink(socket);
    g_unlink(prom);
    g_rmdir(dir);
}

/*
 * A two-pipe V-brick needs a C-brick per pipe, so a second host on the
 * midplane XBridge's port B, which the builder refuses while whether one
 * XBridge serves two hosts is unknown.
 */
static void test_vbrick_two_pipes_refused(void)
{
    const char *args[] = {
        qtest_qemu_binary(NULL), "-M",
        "sn-builder-bedrock-test,activate=on,"
        "construction-fault=cbrick-vbrick-two-pipes",
        "-cpu", "R14000", "-smp", "4,sockets=4,cores=1,threads=1",
        "-m", "256", "-bios", "/dev/null", "-nodefaults",
        "-display", "none", NULL
    };

    assert_qemu_rejects(args, "XBridge 'vbrick-xbridge' takes one host "
                        "node; node 'c2' on port 0xb would be a second");
}

/*
 * An InfiniteReality pipe's widget registers (include/hw/misc/sgi-kona.h):
 * its identity, and its control register, which the model stores
 * without interpreting.
 */
#define GBRICK_PIPE_WIDGET_ID      0x04
#define GBRICK_PIPE_WIDGET_CONTROL 0x24

static const char *const gbrick_pipe_ids[] = {
    "gbrick0-pipe0", "gbrick0-pipe1", "gbrick1-pipe0", "gbrick1-pipe1",
};

/* The N-brick fixture with a pipe -device for each slot in @mask. */
static QTestState *gbrick_start(const char *prom, unsigned int mask,
                                const char *extra)
{
    g_autoptr(GString) args = g_string_new(extra);

    for (unsigned int k = 0; k < 4; k++) {
        if (mask & (1u << k)) {
            g_string_append_printf(args, " -device sgi-kona,slot=%s",
                                   gbrick_pipe_ids[k]);
        }
    }
    return qtest_initf("-M sn-builder-bedrock-test,"
                       "construction-fault=cbrick-nbrick-gbrick,"
                       "x-uncatalogued-graphics=on -cpu R14000 "
                       "-smp 4,sockets=4,cores=1,threads=1 -m 256 -bios %s "
                       "-nodefaults -display none %s", prom, args->str);
}

/*
 * Four C-bricks behind one N-brick, each chip's free Crosstown2 port
 * cabled to one pipe of two two-pipe G-bricks. Each pipe sits in its
 * G-brick's module, answers its InfiniteReality identity at that port
 * through the C-brick on the same chip, and composes its packets for
 * that chip's host port, the Bedrock. A value each node writes to its
 * pipe's control register reads back only through that node.
 */
static void test_gbrick_pipes_on_nbrick(void)
{
    g_autofree char *prom = cbrick_blank_prom();
    QTestState *qts = gbrick_start(prom, 0xf, "");

    for (unsigned int k = 0; k < 4; k++) {
        unsigned int host = k % 2 ? 0xb : 0xa;
        unsigned int port = k % 2 ? 0xa : 0xb;
        g_autofree char *module = g_strdup_printf("/machine/module%u",
                                                  5 + k / 2);
        g_autofree char *pipe = g_strdup_printf("%s/%s", module,
                                                gbrick_pipe_ids[k]);
        g_autofree char *type = qom_child_type(qts, module,
                                               gbrick_pipe_ids[k]);
        g_autofree char *bedrock = g_strdup_printf("node%u", k);
        uint32_t identity = 0;
        uint8_t bytes[4];

        g_assert_cmpstr(type, ==, "sgi-kona");
        g_assert_cmpuint(qom_get_uint(qts, pipe, "fabric-hub-widget"), ==,
                         host);
        g_assert_true(cbrick_bedrock_links(qts, bedrock, port));
        g_assert_true(nasid_test_cpu_readl(qts, k, CBRICK_WIDGET(port) +
                                           GBRICK_PIPE_WIDGET_ID, &identity));
        g_assert_cmphex((identity >> 12) & 0xffff, ==, 0xc102);
        g_assert_cmphex((identity >> 1) & 0x7ff, ==, 0x2aa);
        stl_be_p(bytes, 0x100u << k);
        g_assert_true(qtest_memwrite_cpu(qts, k,
                                         CBRICK_WIDGET(port) +
                                         GBRICK_PIPE_WIDGET_CONTROL,
                                         bytes, sizeof(bytes)));
    }
    for (unsigned int k = 0; k < 4; k++) {
        uint32_t control = 0;

        g_assert_true(nasid_test_cpu_readl(qts, k,
                                           CBRICK_WIDGET(k % 2 ? 0xa : 0xb) +
                                           GBRICK_PIPE_WIDGET_CONTROL,
                                           &control));
        g_assert_cmphex(control, ==, 0x100u << k);
    }
    qtest_quit(qts);
    g_unlink(prom);
}

/*
 * Four pipes of one device type in two G-bricks: save and restore the
 * fixture, so each pipe's control register comes back on its own chip.
 */
static void test_gbrick_save_restore(void)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *prom = cbrick_blank_prom();
    g_autofree char *dir = g_dir_make_tmp("sn-builder-gbrick-migrate-XXXXXX",
                                          &error);
    g_autofree char *socket = NULL;
    g_autofree char *uri = NULL;
    QTestState *from, *to;

    g_assert_no_error(error);
    socket = g_build_filename(dir, "migration.sock", NULL);
    uri = g_strdup_printf("unix:%s", socket);
    from = gbrick_start(prom, 0xf, "-S");
    to = gbrick_start(prom, 0xf, "-S -incoming defer");
    for (unsigned int k = 0; k < 4; k++) {
        uint8_t bytes[4];

        stl_be_p(bytes, 0x1000u << k);
        g_assert_true(qtest_memwrite_cpu(from, k,
                                         CBRICK_WIDGET(k % 2 ? 0xa : 0xb) +
                                         GBRICK_PIPE_WIDGET_CONTROL,
                                         bytes, sizeof(bytes)));
    }
    qtest_qmp_assert_success(to,
        "{'execute':'migrate-incoming','arguments':{'uri':%s}}", uri);
    qtest_qmp_assert_success(from,
        "{'execute':'migrate','arguments':{'uri':%s}}", uri);
    sgi_wait_migration_status(from, "completed", 30);
    sgi_wait_migration_status(to, "completed", 30);
    for (unsigned int k = 0; k < 4; k++) {
        uint32_t control = 0;

        g_assert_true(nasid_test_cpu_readl(to, k,
                                           CBRICK_WIDGET(k % 2 ? 0xa : 0xb) +
                                           GBRICK_PIPE_WIDGET_CONTROL,
                                           &control));
        g_assert_cmphex(control, ==, 0x1000u << k);
    }
    qtest_quit(to);
    qtest_quit(from);
    g_unlink(socket);
    g_unlink(prom);
    g_rmdir(dir);
}

/*
 * One pipe fitted, the one in slot @data. Only the C-brick on that pipe's
 * N-brick chip reaches a pipe: every other node's read at its own chip's
 * free port finds no widget there, which the chip's empty port answers
 * with no identity at all.
 */
static void test_gbrick_pipe_reached_only_through_its_chip(const void *data)
{
    unsigned int fitted = GPOINTER_TO_UINT(data);
    g_autofree char *prom = cbrick_blank_prom();
    QTestState *qts = gbrick_start(prom, 1u << fitted, "");

    for (unsigned int k = 0; k < 4; k++) {
        unsigned int port = k % 2 ? 0xa : 0xb;
        uint32_t identity = 0;
        bool read = nasid_test_cpu_readl(qts, k, CBRICK_WIDGET(port) +
                                         GBRICK_PIPE_WIDGET_ID, &identity);

        if (k == fitted) {
            g_assert_true(read);
            g_assert_cmphex((identity >> 12) & 0xffff, ==, 0xc102);
        } else {
            g_assert_cmphex(read ? identity : 0, ==, 0);
        }
    }
    qtest_quit(qts);
    g_unlink(prom);
}

typedef struct CbrickRefusalCase {
    const char *machine;
    const char *message;
    bool quick;
} CbrickRefusalCase;

#define CBRICK_FIXTURE(fault) \
    "sn-builder-bedrock-test,activate=on,construction-fault=cbrick-" fault

static const CbrickRefusalCase cbrick_refusal_cases[] = {
    { CBRICK_FIXTURE("racks-duplicate"),
      "two L1 controllers answer rack 2, bay 10", true },
    { CBRICK_FIXTURE("racks-unnumbered-duplicate"),
      "two L1 controllers answer rack 1, bay 10", false },
    { CBRICK_FIXTURE("racks-router-duplicate"),
      "two L1 controllers answer rack 1, bay 10", false },
    { CBRICK_FIXTURE("cable-out-of-range"),
      "XIO cable 'c0-to-ibrick' names an end out of range", false },
    { CBRICK_FIXTURE("node-cabled-twice"),
      "node 'c0' carries more than one XIO cable", true },
    { CBRICK_FIXTURE("port-cabled-twice"),
      "crossbar 'ibrick-xbridge' port 0xa carries more than one XIO cable",
      false },
    { CBRICK_FIXTURE("second-host-node"),
      "XBridge 'ibrick-xbridge' takes one host node; node 'c1' on port 0xb "
      "would be a second", false },
    { CBRICK_FIXTURE("node-off-crosstown"),
      "XIO cable 'c0-to-ibrick' meets crossbar 'ibrick-xbridge' at port 0x8; "
      "a node's cable meets port A or B", false },
    { CBRICK_FIXTURE("node-to-node"),
      "XIO cable 'c0-to-ibrick' joins node 'c0' to node 'c1'; a node's "
      "cable meets an XBridge port A or B", false },
    { CBRICK_FIXTURE("attachments-without-cable"),
      "crossbar 'ibrick-xbridge' has XIO attachments and no XIO cable from "
      "a node", false },
    { CBRICK_FIXTURE("attachment-names-other-node"),
      "XIO attachment on crossbar 'ibrick-xbridge' names node 'c1', which "
      "no XIO cable joins to it", false },
    { CBRICK_FIXTURE("chained-crossbars"),
      "XIO cable 'first-to-second': no reviewed contract for chained "
      "crossbars", false },
    /*
     * The four Figure 2-24 links validate, then construction refuses
     * them: a reused port is a validation refusal, and the crossbar
     * revision check, which runs while the chips are created, comes
     * before the chained-crossbar refusal.
     */
    { CBRICK_FIXTURE("pbrick"),
      "XIO cable 'u0-d-to-u2-d': no reviewed contract for chained "
      "crossbars", true },
    { CBRICK_FIXTURE("pbrick-port-reused"),
      "crossbar 'pbrick-u1' port 0x8 carries more than one XIO cable", false },
    { CBRICK_FIXTURE("pbrick-revision-mismatch"),
      "crossbar 'pbrick-u0' names revision 3; the XBridge model presents "
      "revision 2", false },
    { CBRICK_FIXTURE("board-cabled-twice"),
      "I/O board 'xbrick-board' carries more than one XIO cable", false },
    { CBRICK_FIXTURE("board-attached-elsewhere"),
      "XIO cable 'crossbar-to-board' meets I/O board 'xbrick-board' at "
      "crossbar 'xbrick-xbridge' port 0x8, but the board's XIO attachment "
      "is not there", false },
    { CBRICK_FIXTURE("board-on-head"),
      "XIO cable 'crossbar-to-board' meets crossbar 'xbrick-xbridge' at "
      "port 0xe; a board's cable meets a link port, 0x8 to 0xd", false },
    { CBRICK_FIXTURE("board-uncabled"),
      "I/O board 'xbrick-board' sits at crossbar 'xbrick-xbridge' port 0x8, "
      "which no XIO cable reaches", true },
    { CBRICK_FIXTURE("board-preset-unbuilt"),
      "I/O board 'xbrick-board' is cabled to crossbar 'xbrick-xbridge'; "
      "preset 'mgras' is not built on an enclosure crossbar yet", false },
    { CBRICK_FIXTURE("rbrick-node-port-1"),
      "node 'c1' is cabled to router 'rbrick-router' port 1; it takes a "
      "node only on ports 2, 3, 4, 5", true },
    { CBRICK_FIXTURE("rbrick-node-port-6"),
      "node 'c1' is cabled to router 'rbrick-router' port 6; it takes a "
      "node only on ports 2, 3, 4, 5", false },
    { CBRICK_FIXTURE("rbrick-node-port-7"),
      "node 'c1' is cabled to router 'rbrick-router' port 7; it takes a "
      "node only on ports 2, 3, 4, 5", false },
    { CBRICK_FIXTURE("rbrick-node-port-8"),
      "node 'c1' is cabled to router 'rbrick-router' port 8; it takes a "
      "node only on ports 2, 3, 4, 5", false },
    { CBRICK_FIXTURE("memory-node-console"),
      "memory node 'c1' cannot be the console node", false },
    { CBRICK_FIXTURE("memory-node-processor"),
      "memory node 'c1' has a fitted processor", true },
    { CBRICK_FIXTURE("memory-node-no-banks"),
      "memory node 'c1' has no populated memory bank", false },
    { CBRICK_FIXTURE("memory-node-population"),
      "population fits processors to memory node 1", false },
    { CBRICK_FIXTURE("module-l1-several-nodes"),
      "controller 'l1-c0' is owned by module 'cbrick-c0', which lists 2 "
      "nodes; no reviewed L1 attachment for several nodes", false },
    { CBRICK_FIXTURE("module-l1-no-node"),
      "controller 'l1-rbrick' is owned by module 'rbrick', which lists no "
      "node to link it into", false },
    { CBRICK_FIXTURE("pipe-without-label"),
      "pipe 'port-b-board' on crossbar 'ibrick-xbridge' has no slot label "
      "for a pipe to claim", false },
    { CBRICK_FIXTURE("onboard-xbridge-node"),
      "node 'c0' has an XBridge on its own board; only an IP35 or Cx-brick "
      "node takes an XIO cable", true },
    { CBRICK_FIXTURE("io8-on-host"),
      "node 'c0' has an XIO attachment on its own board; an IP35 or "
      "Cx-brick board has no XBridge", false },
    { CBRICK_FIXTURE("option-intx-on-host"),
      "IP35 node 'c0' selects an option INTx map; an IP35 board has no "
      "option slots", false },
    { CBRICK_FIXTURE("vbrick-with-cables"),
      "the experimental vbrick preset is Origin 300-only, and topology "
      "'sn-builder-bedrock-test' has XIO cables", false },
    { CBRICK_FIXTURE("module-without-controller-record"),
      "module 'ibrick' has controller index -1 and no controller record; "
      "an SN1 module has a controller or is marked absent", false },
    { CBRICK_FIXTURE("absent-controller-with-node"),
      "module 'cbrick-c1' has controller: absent but lists a node or I/O "
      "peer", false },
    { CBRICK_FIXTURE("absent-controller-with-index"),
      "module 'ibrick' has controller: absent but controller index 1", false },
    { CBRICK_FIXTURE("io7-off-head-f"),
      "I/O board 'ibrick-io7' places the IO7 at widget 14; it is on its "
      "XBridge's head F, widget 15", true },
    { CBRICK_FIXTURE("io7-revisions"),
      "board 'ibrick-io7' names IO7 function revisions or a MAC source, "
      "which no source gives", false },
    { CBRICK_FIXTURE("revision-mismatch"),
      "crossbar 'ibrick-xbridge' names revision 3; the XBridge model "
      "presents revision 2", false },
    { "sn-builder-bedrock-test,activate=on,"
      "construction-fault=pxbrick-second-host",
      "XIO cable 'c0-to-enclosure' meets PIC crossbar 'enclosure-pic' at "
      "port 0xb; only single attachment at port 0xa is built", false },
    { "sn-builder-bedrock-test,activate=on,"
      "construction-fault=pxbrick-origin350-host",
      "node 'c1' is an Origin 350 compute module; it cannot be named as an "
      "I/O attachment of PIC crossbar 'enclosure-pic'", false },
    { "sn-builder-bedrock-test,activate=on,"
      "construction-fault=pxbrick-outer-on-port-8",
      "XIO cable 'middle-to-lower' meets PIC crossbar 'enclosure-pic' at "
      "port 0x8; its outer PICs are on ports 0xc and 0xd", true },
    { "sn-builder-console-test,construction-fault=controller-absent",
      "module 'node1-cpu-module' has controller: absent, which only an SN1 "
      "topology builds", true },
};

static void test_cbrick_refused_all(void)
{
    const char *argvs[ARRAY_SIZE(cbrick_refusal_cases)][15];
    RejectSpec specs[ARRAY_SIZE(cbrick_refusal_cases)];
    size_t count = 0;

    for (size_t i = 0; i < ARRAY_SIZE(cbrick_refusal_cases); i++) {
        const CbrickRefusalCase *c = &cbrick_refusal_cases[i];

        if (!c->quick && !g_test_slow()) {
            continue;
        }
        argvs[count][0] = qtest_qemu_binary(NULL);
        argvs[count][1] = "-M";
        argvs[count][2] = c->machine;
        argvs[count][3] = "-cpu";
        argvs[count][4] =
            g_str_has_prefix(c->machine, "sn-builder-console-test") ?
            "R10000" : "R14000";
        argvs[count][5] = "-smp";
        argvs[count][6] = "2,sockets=2,cores=1,threads=1";
        argvs[count][7] = "-m";
        argvs[count][8] = "128";
        argvs[count][9] = "-bios";
        argvs[count][10] = "/dev/null";
        argvs[count][11] = "-nodefaults";
        argvs[count][12] = "-display";
        argvs[count][13] = "none";
        argvs[count][14] = NULL;
        specs[count].args = argvs[count];
        specs[count].message = c->message;
        specs[count].label = c->machine;
        count++;
    }
    assert_qemu_rejects_batch(specs, count);
}

static void test_origin300_two_chassis_l1s_are_peers(const void *data)
{
    g_autoptr(GError) error = NULL;
    g_autofree uint8_t *image = g_malloc0(PROM_SIZE);
    g_autofree char *path = NULL;
    g_autofree char *peer0 = NULL;
    g_autofree char *peer1 = NULL;
    QTestState *qts;
    int fd;

    fd = g_file_open_tmp("sn-builder-o300-pair-prom-XXXXXX.bin", &path,
                         &error);
    g_assert_no_error(error);
    g_assert_cmpint(write(fd, image, PROM_SIZE), ==, (ssize_t)PROM_SIZE);
    g_assert_cmpint(close(fd), ==, 0);
    qts = qtest_initf("-M origin300,topology=origin300-two-chassis "
                      "-cpu R14000 -smp 4 -m 1024 -bios %s -nodefaults "
                      "-display none", path);
    peer0 = qom_get_str(qts, "/machine/node0/l1", "peer");
    peer1 = qom_get_str(qts, "/machine/node1/l1", "peer");
    g_assert_cmpstr(peer0, ==, "/machine/node1/l1");
    g_assert_cmpstr(peer1, ==, "/machine/node0/l1");
    qtest_quit(qts);
    g_unlink(path);
}

/*
 * A node-population row the builder cannot make is refused before any
 * node is built: one leaving out the node that controls an I/O board,
 * and one graded unknown, whose evidence does not settle its wiring.
 */
static void test_unbuildable_rows_rejected(const void *data)
{
    const char *console[] = {
        qtest_qemu_binary(NULL), "-M",
        "sn-builder-console-test,activate=on,nodes=1",
        "-m", "128M", "-smp", "1", "-cpu", "R10000",
        "-bios", "/dev/null", "-display", "none", NULL
    };
    const char *unknown[] = {
        qtest_qemu_binary(NULL), "-M",
        "sn-builder-bedrock-test,activate=on,nodes=1",
        "-m", "128M", "-smp", "1", "-bios", "/dev/null",
        "-display", "none", NULL
    };

    {
        const RejectSpec specs[] = {
            { console, "topology 'sn-builder-console-test': an "
              "I/O board needs node 1, which a node-population "
              "row leaves out", "console-nodes-1" },
            { unknown, "topology 'sn-builder-bedrock-test' with 1 "
              "node board rests on evidence that does not settle "
              "its wiring; it is not built", "bedrock-nodes-1" },
        };
        assert_qemu_rejects_batch(specs, ARRAY_SIZE(specs));
    }
}

/*
 * processor= names one of the topology's own modules, and -cpu, if given,
 * its part; without -cpu the module's part is the default. A
 * module comes only in the processor counts real ones show, and its clock
 * decides the memory totals: 1024 MiB needs a 256 MB bank, which a 225 MHz
 * node keeps and a 180 MHz one does not, and 2048 MiB a 512 MiB bank 0,
 * which neither builds.
 */
static void test_origin200_processor_choices(const void *data)
{
    const char *unknown[] = {
        qtest_qemu_binary(NULL), "-M", "origin200,processor=r12000-300mhz-8mb",
        "-display", "none", NULL
    };
    const char *wrong_cpu[] = {
        qtest_qemu_binary(NULL), "-M", "origin200,processor=r12000-270mhz-4mb",
        "-cpu", "R10000", "-smp", "2", "-display", "none", NULL
    };
    const char *default_wrong_cpu[] = {
        qtest_qemu_binary(NULL), "-M", "origin200", "-cpu", "R12000",
        "-display", "none", NULL
    };
    const char *one_cpu[] = {
        qtest_qemu_binary(NULL), "-M", "origin200,processor=r10000-225mhz-2mb",
        "-smp", "1", "-display", "none", NULL
    };
    const char *no_choice[] = {
        qtest_qemu_binary(NULL), "-M",
        "origin2000,topology=origin2000-deskside,nodes=1,"
        "processor=r10000-180mhz-1mb", "-smp", "2", "-m", "256M",
        "-display", "none", NULL
    };
    const char *beyond_four_banks[] = {
        qtest_qemu_binary(NULL), "-M", "origin200,processor=r10000-225mhz-2mb",
        "-smp", "2", "-m", "2112M", "-display", "none", NULL
    };
    QTestState *qts;

    {
        const RejectSpec specs[] = {
            { unknown, "topology 'origin200' offers no processor "
              "'r12000-300mhz-8mb'; it offers r10000-180mhz-1mb, "
              "r10000-180mhz-2mb, r10000-225mhz-2mb, "
              "r12000-270mhz-4mb", "unknown" },
            { wrong_cpu, "processor 'r12000-270mhz-4mb' is an "
              "R12000, but -cpu names R10000", "wrong-cpu" },
            { default_wrong_cpu, "processor 'r10000-180mhz-1mb' is "
              "an R10000, but -cpu names R12000", "default-wrong-cpu" },
            { one_cpu, "no 1-processor module of processor "
              "'r10000-225mhz-2mb' is known", "one-cpu" },
            { no_choice, "topology 'origin2000-deskside' offers no "
              "processor choice", "no-choice" },
            { beyond_four_banks, "topology 'origin200' does not "
              "accept 2112 MiB per node, only 64, 128, 192, 256, "
              "320, 384, 448, 512, 576, 640, 704, 768, 832, 896, "
              "960, 1024, 1088, 1152, 1216, 1280, 1344, 1408, "
              "1536, 1600, 1664, 1792 or 2048 MiB", "beyond-four-banks" },
        };
        assert_qemu_rejects_batch(specs, ARRAY_SIZE(specs));
    }

    qts = qtest_init("-M origin200,processor=r10000-225mhz-2mb -smp 2 "
                     "-m 1024M -display none");
    qtest_quit(qts);
    if (g_test_slow()) {
        qts = qtest_init("-M origin200,topology=origin200-dual,"
                         "processor=r12000-270mhz-4mb -smp 4 -m 2048M "
                         "-display none");
        qtest_quit(qts);
    }
}

static void test_unsupported_memory_population_rejected(const void *data)
{
    /*
 * -m 1792M (single node, default topology, 180 MHz) needs a 256 MB bank,
 * which the stock PROM disables at that clock, so it is not in the
 * accepted list. The refusal names the totals that are.
 */
    const char *args[] = {
        qtest_qemu_binary(NULL), "-M", "origin200", "-m", "1792M",
        "-display", "none", NULL
    };

    assert_qemu_rejects(args,
                        "topology 'origin200' does not accept 1792 "
                        "MiB per node, only 64, 128, 192, 256, 320, 384, "
                        "448, 512, 576, 640, 704, 768, 832, 896, 1024, "
                        "1088, 1152, 1216, 1280, 1536, 1600, 1664 or "
                        "2048 MiB");
}

/*
 * The builder maps the whole board in one memory transaction, so before
 * the machine's first system reset each address space's flat view is
 * rendered a few times however many devices the board has: when the
 * address space is created, at the builder's commit, and at each of the
 * few commits machine creation makes after it (at most seven on an Onyx2).
 * A commit per realized device instead renders the earliest views once for
 * every device built after them, 166 times on an Origin 200 and 708 on an
 * Origin 2000. The flatview_new trace event names each rendered view's
 * root region, and the system reset begins at the root reset container.
 */
#define MAX_RENDERS_PER_VIEW 16

/* Each system reset begins with the root reset container's enter phase. */
#define RESET_STARTS "(resettable-container)"

/*
 * Start the machine with flat-view renders traced, run act, and count each
 * root's renders. With after zero, count those before the first line
 * naming marker; otherwise count those after the after'th such line.
 * Returns the most renders any one root had.
 */
static unsigned int count_renders(const char *machine,
                                  void (*act)(QTestState *qts),
                                  const char *marker, unsigned int after,
                                  GHashTable *renders)
{
    g_autoptr(GError) error = NULL;
    g_autofree char *path = NULL;
    g_autofree char *contents = NULL;
    g_auto(GStrv) lines = NULL;
    unsigned int most = 0;
    unsigned int marks = 0;
    QTestState *qts;
    int fd;

    fd = g_file_open_tmp("sn-builder-renders-XXXXXX.log", &path, &error);
    g_assert_no_error(error);
    g_assert_cmpint(close(fd), ==, 0);
    qts = qtest_initf("-M %s -display none -trace flatview_new "
                      "-trace resettable_phase_enter_begin "
                      "-trace memory_region_ops_write -D %s",
                      machine, path);
    if (act) {
        act(qts);
    }
    qtest_quit(qts);
    g_assert_true(g_file_get_contents(path, &contents, NULL, NULL));
    g_unlink(path);

    lines = g_strsplit(contents, "\n", -1);
    for (char **line = lines; *line; line++) {
        const char *root;
        unsigned int count;

        if (strstr(*line, marker)) {
            marks++;
            if (!after) {
                break;
            }
            continue;
        }
        if (marks < after || !strstr(*line, "flatview_new ")) {
            continue;
        }
        root = strstr(*line, "(root ");
        g_assert_nonnull(root);
        count = GPOINTER_TO_UINT(g_hash_table_lookup(renders, root)) + 1;
        g_hash_table_insert(renders, g_strdup(root), GUINT_TO_POINTER(count));
        most = MAX(most, count);
    }
    g_assert_cmpuint(marks, >=, MAX(after, 1));
    return most;
}

static GHashTable *new_render_table(void)
{
    return g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
}

static void test_one_memory_transaction(const void *data)
{
    g_autoptr(GHashTable) renders = new_render_table();
    unsigned int most;

#ifndef CONFIG_TRACE_LOG
    g_test_skip("flat view renders are traced only by the log backend");
    return;
#endif
    most = count_renders(data, NULL, RESET_STARTS, 0, renders);
    g_assert_cmpuint(g_hash_table_size(renders), >, 1);
    g_assert_cmpuint(most, <=, MAX_RENDERS_PER_VIEW);
}

/*
 * A system reset renders each view once per commit the reset makes, so
 * these cases count the renders that follow the second system-reset start
 * (the first is machine creation's). Each prepares state the reset must
 * undo first, because a region already where reset puts it commits
 * nothing.
 */
typedef struct ResetRenders {
    const char *machine;
    void (*prepare_and_reset)(QTestState *qts);
    unsigned int most;
} ResetRenders;

#define NI_STATUS               0x600000
#define NI_REGION_SIZE          (UINT64_C(1) << 17)

/* Number every Hub of a four-node Origin 2000, then reset. */
static void number_hubs_then_reset(QTestState *qts)
{
    for (unsigned int node = 0; node < 4; node++) {
        uint8_t bytes[8];

        stq_be_p(bytes, NI_REGION_SIZE | ((uint64_t)(0x11 + node) << 8));
        g_assert_true(qtest_memwrite_cpu(qts, 2 * node, HUB_LOCAL + NI_STATUS,
                                         bytes, sizeof(bytes)));
    }
    qtest_system_reset(qts);
}

/* Turn every slot of an Origin 200's Bridge to I/O space, then reset. */
static void bridge_io_slots_then_reset(QTestState *qts)
{
    for (unsigned int slot = 0; slot < 8; slot++) {
        qtest_writel(qts, SMALL_WINDOW(BASEIO_WIDGET) +
                     BRIDGE_DEVICE_REG(slot) + 4, 0);
    }
    qtest_system_reset(qts);
}

static void test_reset_renders(const void *data)
{
    const ResetRenders *c = data;
    g_autoptr(GHashTable) renders = new_render_table();
    unsigned int most;

#ifndef CONFIG_TRACE_LOG
    g_test_skip("flat view renders are traced only by the log backend");
    return;
#endif
    most = count_renders(c->machine, c->prepare_and_reset, RESET_STARTS, 2,
                         renders);
    g_assert_cmpuint(g_hash_table_size(renders), >, 1);
    g_assert_cmpuint(most, <=, c->most);
}

/*
 * Each Hub's reset re-aims its seven big windows. A commit per window
 * renders every view seven times per Hub, 28 on four nodes; one
 * transaction per Hub makes that four. The Routers' reset-exit floods
 * then move each numbered Hub's claim aliases: one commit per Hub, or one
 * in all when the flood is one transaction.
 */
static const ResetRenders numbered_origin2000_reset = {
    .machine = "origin2000 -smp 8 -m 256M",
    .prepare_and_reset = number_hubs_then_reset,
    .most = 5,
};

/*
 * The Bridge's reset puts each slot's window back in memory space, gating
 * one region on and one off per slot: sixteen commits, one once batched.
 * The Hub's big windows add one more.
 */
static const ResetRenders bridge_origin200_reset = {
    .machine = "origin200",
    .prepare_and_reset = bridge_io_slots_then_reset,
    .most = 2,
};

#define NI_VECTOR_PARMS         0x600200
#define NI_VECTOR               0x600208
#define NI_VECTOR_DATA          0x600210
#define NI_VECTOR_STATUS        0x600300
#define NI_VECTOR_CLEAR         0x600380
#define NI_LOCAL_TABLE          0x638100
#define NI_META_TABLE           0x638000
#define ROUTER_PROTECTION       0x10
#define ROUTER_LOCAL_TABLE      0x70100
#define VECTOR_VALID            (UINT64_C(1) << 63)

static const unsigned int module_nasids[] = { 0x11, 0x12, 0x23, 0x24 };

static void hub_write(QTestState *qts, unsigned int node, uint64_t offset,
                      uint64_t value)
{
    uint8_t bytes[8];

    stq_be_p(bytes, value);
    g_assert_true(qtest_memwrite_cpu(qts, 2 * node, HUB_LOCAL + offset,
                                     bytes, sizeof(bytes)));
}

static uint64_t hub_read(QTestState *qts, unsigned int node, uint64_t offset)
{
    uint8_t bytes[8];

    g_assert_true(qtest_memread_cpu(qts, 2 * node, HUB_LOCAL + offset,
                                    bytes, sizeof(bytes)));
    return ldq_be_p(bytes);
}

static void vector_write(QTestState *qts, uint64_t route, uint64_t address,
                         uint64_t data)
{
    uint64_t ids = ((UINT64_C(0x30) + route) << 40) | (UINT64_C(0x81) << 32);

    hub_read(qts, 0, NI_VECTOR_CLEAR);
    hub_write(qts, 0, NI_VECTOR_DATA, data);
    hub_write(qts, 0, NI_VECTOR, route);
    hub_write(qts, 0, NI_VECTOR_PARMS, ids | address | 1);
    g_assert_cmphex(hub_read(qts, 0, NI_VECTOR_STATUS) & (VECTOR_VALID | 7),
                    ==, VECTOR_VALID | 1);
}

/*
 * Number and route a four-node Origin 2000 as sn0-baseio-test does: the
 * Routers' tables through node 0's vector port, then each Hub's first
 * turns, so that every Hub reaches every other.
 */
static void program_module(QTestState *qts)
{
    static const uint8_t first_turns[][4] = {
        { 0, 5, 1, 1 }, { 1, 0, 2, 2 }, { 1, 1, 0, 5 }, { 2, 2, 1, 0 },
    };
    static const uint32_t router_entries[][4] = {
        { 0xffffff, 0xffffff, 0x5fffff, 0x4fffff },
        { 0x5fffff, 0x4fffff, 0xffffff, 0xffffff },
    };
    unsigned int from, to;

    for (from = 0; from < 4; from++) {
        hub_write(qts, from, NI_STATUS,
                  NI_REGION_SIZE | ((uint64_t)module_nasids[from] << 8));
    }
    for (from = 0; from < 2; from++) {
        uint64_t route = from ? 6 : 0;

        vector_write(qts, route, ROUTER_PROTECTION, UINT64_C(1) << 12);
        for (to = 0; to < 4; to++) {
            vector_write(qts, route,
                         ROUTER_LOCAL_TABLE + (module_nasids[to] & 15) * 8,
                         router_entries[from][to]);
        }
    }
    for (from = 0; from < 4; from++) {
        for (to = 0; to < 4; to++) {
            bool local = (module_nasids[from] >> 4) ==
                         (module_nasids[to] >> 4);
            uint64_t entry = local ?
                NI_LOCAL_TABLE + (module_nasids[to] & 15) * 8 :
                NI_META_TABLE + (module_nasids[to] >> 4) * 8;

            hub_write(qts, from, entry, first_turns[from][to]);
        }
    }
}

/*
 * A NUMAlink change floods every device the cable graph reaches, and each
 * Hub whose claim aliases move would commit on its own: one render per
 * Hub, four on a programmed four-node Origin 2000. One transaction at the
 * flood's origin makes that one. These cases program the module's routing
 * as sn0-baseio-test does, so that Hubs reach each other, then count the
 * renders after a marker store to a scratch register.
 */
#define NI_SCRATCH_0            0x600100
#define FLOOD_MARKER            "600100 value 0x1 "

static void program_module_then_mark(QTestState *qts)
{
    program_module(qts);
    hub_write(qts, 0, NI_SCRATCH_0, 1);
}

/*
 * A Hub's flood: renumbering node 0 moves every Hub's claim alias for
 * it. A route-table write starts the same flood, but only the writing
 * Hub's own claims follow its tables, so one would commit either way.
 */
static void renumber_hub_flood(QTestState *qts)
{
    program_module_then_mark(qts);
    hub_write(qts, 0, NI_STATUS, NI_REGION_SIZE | ((uint64_t)0x13 << 8));
}

/* A cable's flood: parting the Routers cuts each Hub off from two. */
static void cable_down_flood(QTestState *qts)
{
    program_module_then_mark(qts);
    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
                             "{'path': '/machine/r1-r2', "
                             "'property': 'down', 'value': true}}");
}

typedef struct FloodRenders {
    void (*flood)(QTestState *qts);
} FloodRenders;

static const FloodRenders hub_number_flood = { renumber_hub_flood };
static const FloodRenders cable_flood = { cable_down_flood };

static void test_flood_renders(const void *data)
{
    const FloodRenders *c = data;
    g_autoptr(GHashTable) renders = new_render_table();
    unsigned int most;

#ifndef CONFIG_TRACE_LOG
    g_test_skip("flat view renders are traced only by the log backend");
    return;
#endif
    most = count_renders("origin2000 -smp 8 -m 256M", c->flood, FLOOD_MARKER,
                         1, renders);
    g_assert_cmpuint(g_hash_table_size(renders), >, 1);
    g_assert_cmpuint(most, ==, 1);
}

/*
 * A device added with -device realizes after the builder has committed,
 * outside its transaction, so the device must open its own: otherwise
 * each region it maps commits alone and renders every view built so far
 * again. These cases count the renders before the first system reset, as
 * the one-memory-transaction cases do, with such a device on the command
 * line. The bounds are the counts each makes today.
 */
typedef struct DeviceRenders {
    const char *machine;
    const char *device;
    unsigned int most;
} DeviceRenders;

static void test_device_renders(const void *data)
{
    const DeviceRenders *c = data;
    g_autoptr(GHashTable) renders = new_render_table();
    unsigned int most;

#ifndef CONFIG_TRACE_LOG
    g_test_skip("flat view renders are traced only by the log backend");
    return;
#endif
    if (!qtest_has_device(c->device)) {
        g_test_skip("the device is not built in");
        return;
    }
    most = count_renders(c->machine, NULL, RESET_STARTS, 0, renders);
    g_assert_cmpuint(g_hash_table_size(renders), >, 1);
    g_assert_cmpuint(most, <=, c->most);
}

/* An XBridge: its crossbar's ports and routes and its two heads. */
#define CHIP_ARGS "none -cpu R10000 -device sgi-xio-test-target,id=fabric " \
    "-device sgi-xbridge,id=xbridge,host-port=0xb,xio-port=0xc," \
    "fabric=/machine/peripheral/fabric/fabric.ram[0]"

static const DeviceRenders xbridge_renders = { CHIP_ARGS, "sgi-xbridge", 3 };

/* An IOC3 on one of the XBridge's heads. */
static const DeviceRenders ioc3_renders = {
    CHIP_ARGS " -device sgi-ioc3,bus=head-e.0,addr=0", "sgi-ioc3", 5,
};

/* A MENET board in an Origin 2000's IO4 slot. */
static const DeviceRenders menet_renders = {
    "origin2000 -device sgi-xio-baseio,preset=menet,slot=io4",
    "sgi-xio-baseio", 11,
};

/* The test-only assembly of three XBridges. */
static const DeviceRenders assembly_renders = {
    "none -cpu R10000 -device sgi-xbridge-assembly-fixture,"
    "chip1-e-port=8,chip1-f-port=9,chip2-e-port=0xc,chip2-f-port=0xd",
    "sgi-xbridge-assembly-fixture", 2,
};

/* The test-only board fixture's two cascaded XBridges. */
static const DeviceRenders board_fixture_renders = {
    "none -cpu R10000 -device sgi-board-test-fixture,"
    "board-type=xbridge-cascade",
    "sgi-board-test-fixture", 2,
};

/*
 * The test-only PCI expansion fixture: a compute Bedrock and a whole
 * expansion module.
 */
static const DeviceRenders ni_fixture_renders = {
    "none -cpu R10000 -device sgi-pci-expansion-ni-fixture",
    "sgi-pci-expansion-ni-fixture", 8,
};

int main(int argc, char **argv)
{
    static const uint32_t ip53_bcm_direct64_no_swap;
    static const uint32_t ip53_bcm_direct64_swap_control = 0x24;

    g_test_init(&argc, &argv, NULL);

    qtest_add_data_func("sn/builder/numa-refused", NULL,
                        test_numa_refused);
    qtest_add_data_func("sn/builder/one-memory-transaction/origin200",
                        "origin200",
                        test_one_memory_transaction);
    qtest_add_data_func("sn/builder/reset-renders/bridge-origin200",
                        &bridge_origin200_reset, test_reset_renders);
    qtest_add_data_func("sn/builder/flood-renders/hub-number",
                        &hub_number_flood, test_flood_renders);
    qtest_add_data_func("sn/builder/device-renders/xbridge",
                        &xbridge_renders, test_device_renders);
    if (g_test_slow()) {
        qtest_add_data_func("sn/builder/one-memory-transaction/origin2000",
                            "origin2000",
                            test_one_memory_transaction);
        qtest_add_data_func("sn/builder/reset-renders/numbered-origin2000",
                            &numbered_origin2000_reset, test_reset_renders);
        qtest_add_data_func("sn/builder/flood-renders/cable-down",
                            &cable_flood, test_flood_renders);
        qtest_add_data_func("sn/builder/device-renders/ioc3", &ioc3_renders,
                            test_device_renders);
        qtest_add_data_func("sn/builder/device-renders/menet", &menet_renders,
                            test_device_renders);
        qtest_add_data_func("sn/builder/device-renders/xbridge-assembly",
                            &assembly_renders, test_device_renders);
        qtest_add_data_func("sn/builder/device-renders/board-fixture",
                            &board_fixture_renders, test_device_renders);
        qtest_add_data_func("sn/builder/device-renders/ni-fixture",
                            &ni_fixture_renders, test_device_renders);
    }
    qtest_add_data_func("sn/builder/pci-expansion-requires-fabric", NULL,
                        test_pci_expansion_requires_fabric);
    qtest_add_data_func("sn/builder/pci-expansion-attaches-at-a-named-slot",
                        NULL, test_pci_expansion_attaches_at_a_named_slot);
    qtest_add_data_func("sn/builder/pci-expansion-delivers-card-interrupt-"
                        "to-hub", NULL,
                        test_pci_expansion_delivers_card_interrupt_to_hub);
    qtest_add_data_func("sn/builder/spare-widget-present-only-when-claimed",
                        NULL, test_spare_widget_present_only_when_claimed);
    qtest_add_data_func("sn/builder/claimed-spare-widget-survives-link-reset",
                        NULL, test_claimed_spare_widget_survives_link_reset);
    qtest_add_data_func("sn/builder/board-selection-refusals", NULL,
                        test_board_selection_refusals);
    qtest_add_data_func("sn/builder/pic-io9-descriptor-refusals", NULL,
                        test_pic_io9_descriptor_refusals);
    qtest_add_data_func("sn/builder/unsupported-smp-population-rejected",
                        NULL, test_unsupported_smp_population_rejected);
    qtest_add_data_func("sn/builder/topology-from-another-product-refused",
                        NULL, test_topology_from_another_product_refused);
    qtest_add_data_func("sn/builder/console-node-gets-serial-line-zero", NULL,
                        test_console_field_puts_its_node_on_serial_line_zero);
    qtest_add_data_func("sn/builder/unsupported-memory-population-rejected",
                        NULL, test_unsupported_memory_population_rejected);
    qtest_add_data_func("sn/builder/origin200-processor-choices",
                        NULL, test_origin200_processor_choices);
    qtest_add_data_func("sn/builder/unbuildable-rows-rejected", NULL,
                        test_unbuildable_rows_rejected);
    qtest_add_data_func("sn/builder/bedrock-topology-accepts-two-nodes",
                        NULL, test_bedrock_topology_accepts_two_nodes);
    if (g_test_slow()) {
        qtest_add_data_func("sn/builder/expansion-boards-share-the-attach-"
                            "contract", NULL,
                            test_expansion_boards_share_the_attach_contract);
        qtest_add_data_func("sn/builder/named-slot-refusals", NULL,
                            test_named_slot_refusals);
        qtest_add_data_func("sn/builder/named-slot-takes-one-board", NULL,
                            test_named_slot_takes_one_board);
        qtest_add_data_func("sn/builder/explicit-fabric-must-match-its-slot",
                            NULL, test_explicit_fabric_must_match_its_slot);
        qtest_add_data_func("sn/builder/xio-baseio-fits-only-io1", NULL,
                            test_xio_baseio_fits_only_io1);
        qtest_add_data_func(
            "sn/builder/dropped-read-to-illegal-widget-times-out",
            NULL, test_dropped_read_to_illegal_widget_times_out);
        qtest_add_data_func(
            "sn/builder/dropped-read-to-empty-widget-times-out",
            NULL, test_dropped_read_to_empty_widget_times_out);
        qtest_add_data_func("sn/builder/dropped-write-records-nothing", NULL,
                            test_dropped_write_records_nothing);
        qtest_add_data_func("sn/builder/pci-expansion-delivers-through-spare-"
                            "fabric", NULL,
                            test_pci_expansion_delivers_through_spare_fabric);
        qtest_add_data_func("sn/builder/pci-expansion-is-inbound-addressable",
                            NULL, test_pci_expansion_is_inbound_addressable);
        qtest_add_data_func("sn/builder/expansion-card-enumerates-inbound",
                            NULL, test_expansion_card_enumerates_inbound);
        qtest_add_data_func("sn/builder/node-without-xio-attachment-rejected",
                            NULL, test_node_without_xio_attachment_rejected);
    }
    qtest_add_func("sn/builder/ip53-two-pic-hosts-keep-widget-state-and-reset",
                   test_ip53_two_pic_hosts_keep_widget_state_and_reset);
    qtest_add_func("sn/builder/ip53-descriptor-memory-refusals",
                   test_ip53_descriptor_memory_refusals);
    qtest_add_data_func("sn/builder/ip53-identical-fingerprint-migration",
                        "ip53-pic-io9", test_ip53_fingerprint_migration);
    qtest_add_data_func("sn/builder/ip53-pxbow-revision-4-mismatch",
                        "revision4", test_ip53_runtime_pxbow_migration);
    if (g_test_slow()) {
        qtest_add_data_func("sn/builder/ip53-builds-linked-pic-and-io9-d1-h0",
                            "ip53-pic-io9-d1-h0",
                            test_ip53_builds_linked_pic_and_io9);
        qtest_add_data_func("sn/builder/ip53-builds-linked-pic-and-io9-d4-h0",
                            "ip53-pic-io9-d4-h0",
                            test_ip53_builds_linked_pic_and_io9);
        qtest_add_data_func("sn/builder/ip53-builds-linked-pic-and-io9-d1-h1",
                            "ip53-pic-io9-d1-h1",
                            test_ip53_builds_linked_pic_and_io9);
        qtest_add_data_func("sn/builder/ip53-builds-linked-pic-and-io9-d4-h1",
                            "ip53-pic-io9-d4-h1",
                            test_ip53_builds_linked_pic_and_io9);
        qtest_add_func("sn/builder/ip53-two-pic-hosts-migrate-independent-state",
                       test_ip53_two_pic_hosts_migrate_independent_state);
        qtest_add_func("sn/builder/ip53-descriptor-memory-layout",
                       test_ip53_descriptor_memory_layout);
        qtest_add_func("sn/builder/heterogeneous-memory-without-ip53-refused",
                       test_heterogeneous_memory_without_ip53_refused);
        qtest_add_data_func("sn/builder/ip53-memory-layout-migration-mismatch",
                            "ip53-asymmetric-swapped",
                            test_ip53_fingerprint_migration);
        qtest_add_data_func("sn/builder/ip53-fingerprint-usb-card-mismatch",
                            "ip53-usb-wired", test_ip53_fingerprint_migration);
        qtest_add_data_func("sn/builder/ip53-fingerprint-clock-mismatch",
                            "ip53-alt-clock", test_ip53_fingerprint_migration);
        qtest_add_data_func("sn/builder/ip53-fingerprint-cpu-reset-mismatch",
                            "ip53-alt-cpu-reset",
                            test_ip53_fingerprint_migration);
        qtest_add_data_func("sn/builder/ip53-fingerprint-cpu-cache-mismatch",
                            "ip53-alt-cpu-cache",
                            test_ip53_fingerprint_migration);
        qtest_add_data_func("sn/builder/ip53-fingerprint-bank-mismatch",
                            "ip53-alt-bank", test_ip53_fingerprint_migration);
        qtest_add_data_func("sn/builder/ip53-fingerprint-board-id-mismatch",
                            "ip53-alt-board-id",
                            test_ip53_fingerprint_migration);
        qtest_add_data_func("sn/builder/ip53-fingerprint-l1-type-mismatch",
                            "ip53-alt-l1-type",
                            test_ip53_fingerprint_migration);
        qtest_add_data_func("sn/builder/ip53-fingerprint-head-mismatch",
                            "ip53-pic-io9-d1-h1",
                            test_ip53_fingerprint_migration);
        qtest_add_data_func("sn/builder/ip53-fingerprint-devfn-mismatch",
                            "ip53-pic-io9-d4-h0",
                            test_ip53_fingerprint_migration);
        qtest_add_data_func("sn/builder/ip53-fingerprint-behind-mismatch",
                            "ip53-behind-wired",
                            test_ip53_fingerprint_migration);
        qtest_add_data_func("sn/builder/ip53-fingerprint-ni-revision-mismatch",
                            "ip53-ni3-widget2",
                            test_ip53_fingerprint_migration);
        qtest_add_data_func(
            "sn/builder/ip53-fingerprint-widget-revision-mismatch",
            "ip53-ni2-widget3", test_ip53_fingerprint_migration);
        qtest_add_data_func(
            "sn/builder/ip53-pxbow-identical-revision-migration",
            "revision5", test_ip53_runtime_pxbow_migration);
    }
    if (g_getenv("QTEST_QEMU_BINARY_SRC")) {
        qtest_add_func("sn/builder/enclosure/ixbrick-pic-previous-binary",
                       test_ixbrick_pic_previous_binary_refused);
        qtest_add_func("sn/builder/ip53-legacy-composition-migration",
                       test_ip53_legacy_composition_migration);
        qtest_add_data_func("sn/builder/ip53-prior-reset-policy-to-current",
                            "prior-to-current",
                            test_ip53_reset_policy_migration_peer);
        qtest_add_data_func("sn/builder/ip53-current-reset-policy-to-prior",
                            "current-to-prior",
                            test_ip53_reset_policy_migration_peer);
        qtest_add_func("sn/builder/ip53-previous-cpu-pio-migration",
                       test_ip53_previous_cpu_pio_migration);
        qtest_add_func("sn/builder/ip53-previous-direct64-migration",
                       test_ip53_previous_direct64_migration);
    }
    qtest_add_func("sn/builder/ip53-runtime-construction",
                   test_ip53_runtime_construction);
    qtest_add_func("sn/builder/onyx4-g2-pipes", test_onyx4_g2_pipes);
    qtest_add_func("sn/builder/tezro-two-four-processor-board",
                   test_tezro_two_four_processor_board_builds_two_pic_hosts);
    for (unsigned int pin = 1; pin <= 4; pin++) {
        if (pin == 1 || g_test_slow()) {
            g_autofree char *name = g_strdup_printf(
                "sn/builder/tezro-free-head-intx-pin%u", pin);

            qtest_add_data_func(name, GUINT_TO_POINTER(pin),
                                test_tezro_free_head_intx);
        }
    }
    qtest_add_func("sn/builder/ip53-populations-fit-their-r16000s",
                   test_ip53_populations_fit_their_r16000s);
    qtest_add_func("sn/builder/onyx350-composition",
                   test_ip53_onyx350_compat_composition);
    qtest_add_func("sn/builder/onyx350-usb-card-functions",
                   test_onyx350_usb_card_functions);
    qtest_add_func("sn/builder/ip53-runtime-cpu-property-refusals",
                   test_ip53_runtime_cpu_property_refusals);
    qtest_add_data_func("sn/builder/ip53-slot-zero-refused-in-qtest",
                        "ip53-slot0",
                        test_ip53_invalid_position_refused_in_qtest);
    qtest_add_data_func("sn/builder/ip53-usb-wrong-input-refused-in-qtest",
                        "ip53-usb-wrong-input",
                        test_ip53_invalid_position_refused_in_qtest);
    qtest_add_data_func(
        "sn/builder/ip53-behind-not-a-bridge-refused-in-qtest",
        "ip53-behind-not-a-bridge",
        test_ip53_invalid_position_refused_in_qtest);
    if (g_test_slow()) {
        qtest_add_func("sn/builder/ip53-runtime-permission-refusals",
                       test_ip53_runtime_permission_refusals);
        qtest_add_func("sn/builder/catalogue-references",
                       test_sgi_catalogue_references);
        qtest_add_func("sn/builder/onyx4-ip53-compatibility-construction",
                       test_onyx4_ip53_compatibility_construction);
        qtest_add_func("sn/builder/tezro-board-follows-topology",
                       test_tezro_board_follows_topology);
        qtest_add_func(
            "sn/builder/ip53-origin-to-onyx-machine-type-migration-refused",
            test_ip53_origin_to_onyx_machine_type_migration_refused);
        qtest_add_func("sn/builder/ip53-io9-endpoint-interrupt-routes",
                       test_ip53_io9_endpoint_interrupt_routes);
        qtest_add_data_func(
            "sn/builder/bedrock-nodes-answer-at-their-own-nasid-window", NULL,
            test_bedrock_nodes_answer_at_their_own_nasid_window);
        qtest_add_func("sn/builder/ip53-runtime-option-is-gone",
                       test_ip53_runtime_option_is_gone);
        qtest_add_func("sn/builder/tezro-v12-on-both-boards",
                       test_tezro_v12_on_both_boards);
        qtest_add_func("sn/builder/tezro-named-serial-profiles-build",
                       test_tezro_named_serial_profiles_build);
        qtest_add_func("sn/builder/tezro-second-pic-link-is-live-from-reset",
                       test_tezro_second_pic_link_is_live_from_reset);
        qtest_add_func("sn/builder/tezro-second-pic-link-bringup",
                       test_tezro_second_pic_link_bringup);
        qtest_add_func("sn/builder/tezro-second-pic-identity-and-control",
                       test_tezro_second_pic_identity_and_control);
        qtest_add_func("sn/builder/tezro-audio-card",
                       test_tezro_audio_card);
        qtest_add_func("sn/builder/tezro-other-topologies-have-no-audio-card",
                       test_tezro_other_topologies_have_no_audio_card);
        qtest_add_func("sn/builder/tezro-empty-windows-fail",
                       test_tezro_empty_windows_fail);
        qtest_add_func("sn/builder/tezro-link-reset-isolates-widgets",
                       test_tezro_link_reset_isolates_widgets);
        qtest_add_func("sn/builder/tezro-one-processor-board-has-one-pic",
                       test_tezro_one_processor_board_has_one_pic);
        qtest_add_func("sn/builder/tezro-free-head-intx-masked",
                       test_tezro_free_head_intx_masked);
        qtest_add_func("sn/builder/ip53-bcm5701-takes-machine-mac",
                       test_ip53_bcm5701_takes_machine_mac);
        qtest_add_data_func(
            "sn/builder/ip53-same-machine-type-profile-migration-refused",
            "ip53-alt-product", test_ip53_fingerprint_migration);
        qtest_add_func("sn/builder/ip53-integrated-bte-reset-overlap",
                       test_ip53_integrated_bte_reset_overlap);
        qtest_add_func("sn/builder/ip53-static-bcm5701-network-backend",
                       test_ip53_static_bcm5701_network_backend);
        qtest_add_data_func("sn/builder/ip53-bcm5701-direct64-tx-no-swap",
                            &ip53_bcm_direct64_no_swap,
                            test_ip53_bcm5701_direct64_tx);
        qtest_add_data_func("sn/builder/ip53-bcm5701-direct64-tx-swap-control",
                            &ip53_bcm_direct64_swap_control,
                            test_ip53_bcm5701_direct64_tx);
        qtest_add_func("sn/builder/ip53-static-bcm5701-nic-none",
                       test_ip53_static_bcm5701_nic_none);
        qtest_add_func("sn/builder/onyx350-usb-intb-reaches-input-5",
                       test_onyx350_usb_intb_reaches_input_5);
        qtest_add_func("sn/builder/onyx350-usb-inta-and-intc-share-input-1",
                       test_onyx350_usb_inta_and_intc_share_input_1);
        qtest_add_func("sn/builder/onyx350-usb-keyboard-on-usb-bus-0",
                       test_onyx350_usb_keyboard_on_usb_bus_0);
        qtest_add_func("sn/builder/ip53-l1-reported-type",
                       test_ip53_l1_reported_type);
        qtest_add_func("sn/builder/ip53-onyx350-host-widget",
                       test_ip53_onyx350_host_widget);
        qtest_add_func("sn/builder/ip53-other-products-host-widget",
                       test_ip53_other_products_host_widget);
        qtest_add_func("sn/builder/ip53-widget-zero-pxbow-identity",
                       test_ip53_widget_zero_pxbow_identity);
        qtest_add_func("sn/builder/ip53-widget-zero-reports-revision-three",
                       test_ip53_widget_zero_reports_revision_three);
        qtest_add_func("sn/builder/ip53-widget-zero-revision-survives-migration",
                       test_ip53_widget_zero_revision_survives_migration);
        qtest_add_func("sn/builder/ip53-crossbar-accepts-error-address-writes",
                       test_ip53_crossbar_accepts_error_address_writes);
        qtest_add_func("sn/builder/ip53-widget-zero-status-source",
                       test_ip53_widget_zero_status_source);
        qtest_add_func("sn/builder/ip53-pxbow-route-fences-and-interrupt",
                       test_ip53_pxbow_route_fences_and_interrupt);
        qtest_add_func("sn/builder/ip53-pxbow-pic-memory-windows",
                       test_ip53_pxbow_pic_memory_windows);
        qtest_add_func("sn/builder/ip53-test-fixture-refused-without-qtest",
                       test_ip53_fixture_refused_without_qtest);
        qtest_add_func("sn/builder/ip53-missing-profile-refused-in-qtest",
                       test_ip53_missing_profile_refused_in_qtest);
        qtest_add_data_func("sn/builder/ip53-slot-five-refused-in-qtest",
                            "ip53-slot5",
                            test_ip53_invalid_position_refused_in_qtest);
        qtest_add_data_func("sn/builder/ip53-slot-thirty-one-refused-in-qtest",
                            "ip53-slot31",
                            test_ip53_invalid_position_refused_in_qtest);
        qtest_add_func("sn/builder/ip53-usb-card-is-built",
                       test_ip53_usb_card_is_built);
        qtest_add_data_func("sn/builder/ip53-usb-no-master-refused-in-qtest",
                            "ip53-usb-no-master",
                            test_ip53_invalid_position_refused_in_qtest);
        qtest_add_data_func("sn/builder/ip53-usb-wrong-pin-refused-in-qtest",
                            "ip53-usb-wrong-pin",
                            test_ip53_invalid_position_refused_in_qtest);
        qtest_add_data_func(
            "sn/builder/ip53-usb-duplicate-route-refused-in-qtest",
            "ip53-usb-duplicate-route",
            test_ip53_invalid_position_refused_in_qtest);
        qtest_add_data_func(
            "sn/builder/ip53-usb-duplicate-position-refused-in-qtest",
            "ip53-usb-duplicate-position",
            test_ip53_invalid_position_refused_in_qtest);
        qtest_add_data_func("sn/builder/ip53-intb-wrong-input-refused-in-qtest",
                            "ip53-intxb",
                            test_ip53_invalid_position_refused_in_qtest);
        qtest_add_data_func("sn/builder/ip53-ioc4-intb-refused-in-qtest",
                            "ip53-ioc4-intb",
                            test_ip53_invalid_position_refused_in_qtest);
        qtest_add_data_func("sn/builder/ip53-behind-wrong-pin-refused-in-qtest",
                            "ip53-behind-wrong-pin",
                            test_ip53_invalid_position_refused_in_qtest);
        qtest_add_data_func(
            "sn/builder/ip53-bridge-with-pin-refused-in-qtest",
            "ip53-behind-bridge-with-pin",
            test_ip53_invalid_position_refused_in_qtest);
        qtest_add_data_func(
            "sn/builder/ip53-behind-slot-16-refused-in-qtest",
            "ip53-behind-slot-16",
            test_ip53_invalid_position_refused_in_qtest);
        qtest_add_data_func(
            "sn/builder/ip53-behind-head-intb-wrong-input-refused-in-qtest",
            "ip53-behind-head-intb",
            test_ip53_invalid_position_refused_in_qtest);
        qtest_add_data_func(
            "sn/builder/ip53-behind-wrong-input-refused-in-qtest",
            "ip53-behind-wrong-input",
            test_ip53_invalid_position_refused_in_qtest);
        qtest_add_data_func(
            "sn/builder/ip53-behind-duplicate-refused-in-qtest",
            "ip53-behind-duplicate",
            test_ip53_invalid_position_refused_in_qtest);
        qtest_add_data_func(
            "sn/builder/bedrock-node-realize-propagates-error", NULL,
            test_bedrock_node_realize_propagates_error);
    }
    qtest_add_data_func("sn/builder/expansion/offering",
                        STORAGE_TOPOLOGY "," STORAGE_BINDING,
                        test_expansion_builder);
    qtest_add_data_func("sn/builder/expansion/composed-lifecycle/reset",
                        NULL, test_expansion_composed_lifecycle);
    qtest_add_data_func("sn/builder/expansion/cpu-board-load",
                        NULL, test_expansion_cpu_board_load);
    qtest_add_data_func("sn/builder/routed/composer-targeted",
                        GINT_TO_POINTER(1), test_routed_composer);
    qtest_add_data_func("sn/builder/routed/memory-cleanup/tcg-children",
                        GUINT_TO_POINTER(3), test_routed_memory_cleanup);
    qtest_add_func("sn/builder/routed/compute-dma",
                   test_routed_compute_dma);
    qtest_add_data_func("sn/builder/expansion/controller-serial/refusals",
                        NULL, test_expansion_serial_refusals);
    qtest_add_func("sn/builder/expansion/storage/input-refusals",
                   test_expansion_storage_input_refusals);
    qtest_add_func("sn/builder/expansion/storage/binding-required",
                   test_expansion_storage_binding_required);
    qtest_add_data_func("sn/builder/expansion/controller-refusals",
                        NULL, test_expansion_controller_refusals);
    if (g_test_slow()) {
        qtest_add_data_func(
            "sn/builder/origin300-two-chassis-refuses-an-uneven-record-list",
            NULL, test_origin300_two_chassis_refuses_an_uneven_record_list);
        qtest_add_data_func("sn/builder/expansion/construction",
                            NULL, test_expansion_builder);
        qtest_add_data_func(
            "sn/builder/expansion/composed-lifecycle/migration",
            GUINT_TO_POINTER(1), test_expansion_composed_lifecycle);
        qtest_add_func("sn/builder/expansion/controller-locations",
                       test_expansion_controller_locations);
        qtest_add_func("sn/builder/routed/synthetic-diagnostics",
                       test_routed_synthetic_diagnostics);
        qtest_add_data_func(
            "sn/builder/expansion/compute-memory/ordinary-two-cpus",
            GUINT_TO_POINTER(0), test_compute_memory_projection);
        qtest_add_data_func("sn/builder/expansion/controller-startup",
                            NULL, test_expansion_controller_startup);
        qtest_add_data_func("sn/builder/expansion/physical-board-lookup",
                            NULL, test_expansion_physical_board_lookup);
        qtest_add_data_func("sn/builder/expansion/cpu-controller-latch",
                            GINT_TO_POINTER(1), test_expansion_cpu_board_load);
        qtest_add_func("sn/builder/md-cpu/routed-ecc-store",
                       test_routed_cpu_ecc_store);
        qtest_add_data_func("sn/builder/md-special/direct", NULL,
                            test_compute_md_special_windows);
        qtest_add_data_func("sn/builder/md-special/routed",
                            GINT_TO_POINTER(1), test_compute_md_special_windows);
        qtest_add_data_func("sn/builder/routed/composer-synthetic", NULL,
                            test_routed_composer);
        qtest_add_func("sn/builder/routed/attachment-lock",
                       test_routed_attachment_lock);
        qtest_add_func("sn/builder/routed/synthetic-port-storage",
                       test_routed_synthetic_port_storage);
        qtest_add_func("sn/builder/routed/ordinary-port-refusals",
                       test_routed_ordinary_port_refusals);
        qtest_add_func("sn/builder/routed/synthetic-diagnostics-migration",
                       test_routed_synthetic_diagnostics_migration);
        qtest_add_func("sn/builder/routed/standalone-attachment",
                       test_routed_standalone_attachment);
        qtest_add_func("sn/builder/routed/partial-memory-cleanup",
                       test_routed_partial_memory_cleanup);
        qtest_add_data_func("sn/builder/routed/memory-cleanup/qtest-node",
                            GUINT_TO_POINTER(0), test_routed_memory_cleanup);
        qtest_add_data_func("sn/builder/routed/memory-cleanup/tcg-node",
                            GUINT_TO_POINTER(1), test_routed_memory_cleanup);
        qtest_add_data_func("sn/builder/routed/memory-cleanup/qtest-children",
                            GUINT_TO_POINTER(2), test_routed_memory_cleanup);
        qtest_add_data_func("sn/builder/expansion/compute-dma/alone",
                            GINT_TO_POINTER(false), test_expansion_compute_dma);
        qtest_add_data_func("sn/builder/expansion/compute-dma/cabled",
                            GINT_TO_POINTER(true), test_expansion_compute_dma);
        qtest_add_func("sn/builder/routed/serial-refusals",
                       test_routed_serial_refusals);
        qtest_add_data_func("sn/builder/expansion/controller-serial/override",
                            NULL, test_expansion_controller_serial);
        qtest_add_func("sn/builder/expansion/storage/backend-refusals",
                       test_expansion_storage_backend_refusals);
        qtest_add_func("sn/builder/expansion/storage/provider-refusals",
                       test_expansion_storage_provider_refusals);
        qtest_add_func("sn/builder/expansion/compute-board-identity",
                       test_expansion_compute_board_identity);
        qtest_add_func("sn/builder/expansion/compute-board-identity-migration",
                       test_expansion_compute_board_identity_migration);
        qtest_add_data_func("sn/builder/expansion/compute-remote-boot/payload",
                            NULL, test_expansion_compute_remote_boot);
        qtest_add_data_func("sn/builder/expansion/compute-remote-boot/pflash",
                            GINT_TO_POINTER(1),
                            test_expansion_compute_remote_boot);
        qtest_add_func("sn/builder/expansion/processor-absence",
                       test_expansion_processor_absence);
        qtest_add_data_func(
            "sn/builder/expansion/compute-memory/selected-two-cpus",
            GUINT_TO_POINTER(1), test_compute_memory_projection);
        qtest_add_data_func(
            "sn/builder/expansion/compute-memory/ordinary-four-cpus",
            GUINT_TO_POINTER(2), test_compute_memory_projection);
        qtest_add_data_func(
            "sn/builder/expansion/compute-memory/selected-four-cpus",
            GUINT_TO_POINTER(3), test_compute_memory_projection);
        qtest_add_data_func(
            "sn/builder/expansion/compute-uart/ordinary-two-cpus",
            GUINT_TO_POINTER(0), test_compute_uart_with_expansion);
        qtest_add_data_func(
            "sn/builder/expansion/compute-uart/selected-two-cpus",
            GUINT_TO_POINTER(1), test_compute_uart_with_expansion);
        qtest_add_data_func(
            "sn/builder/expansion/compute-uart/ordinary-four-cpus",
            GUINT_TO_POINTER(2), test_compute_uart_with_expansion);
        qtest_add_data_func(
            "sn/builder/expansion/compute-uart/selected-four-cpus",
            GUINT_TO_POINTER(3), test_compute_uart_with_expansion);
        qtest_add_func("sn/builder/expansion/dma-memory-decode",
                       test_expansion_dma_memory_decode);
        qtest_add_func("sn/builder/expansion/composed-adapters",
                       test_expansion_composed_adapters);
        qtest_add_func("sn/builder/expansion/six-head-pio",
                       test_expansion_six_head_pio);
        qtest_add_data_func(
            "sn/builder/expansion/pending-registers/two-cpus",
            GUINT_TO_POINTER(2), test_expansion_pending_registers);
        qtest_add_data_func(
            "sn/builder/expansion/pending-registers/four-cpus",
            GUINT_TO_POINTER(4), test_expansion_pending_registers);
        qtest_add_data_func(
            "sn/builder/expansion/unconnected-uart/two-cpus",
            GUINT_TO_POINTER(2), test_expansion_unconnected_uart);
        qtest_add_data_func(
            "sn/builder/expansion/unconnected-uart/four-cpus",
            GUINT_TO_POINTER(4), test_expansion_unconnected_uart);
        qtest_add_func("sn/builder/expansion/storage/composed-read",
                       test_expansion_storage_composed_read);
        qtest_add_data_func("sn/builder/expansion/controller-inputs",
                            NULL, test_expansion_controller_inputs);
        qtest_add_data_func("sn/builder/expansion/management-migration",
                            NULL, test_expansion_management_migration);
        qtest_add_data_func("sn/builder/expansion/migration-identity-mismatch",
                            "identity-mismatch=true",
                            test_expansion_management_mismatch);
        qtest_add_data_func(
            "sn/builder/expansion/migration-attachment-mismatch",
            "attachment-mismatch=true",
            test_expansion_management_mismatch);
        qtest_add_data_func(
            "sn/builder/expansion/migration-ownership-mismatch",
            "ownership-mismatch=true",
            test_expansion_management_mismatch);
    }
    qtest_add_data_func("sn/builder/l1-peer/without-ni", "l1-peer-explicit",
                        test_explicit_l1_peers);
    qtest_add_data_func("sn/builder/l1-peer/out-of-range",
                        "l1-peer-out-of-range",
                        test_invalid_l1_peers);
    for (size_t i = 0; i < ARRAY_SIZE(unbuilt_record_cases); i++) {
        if (i == 0 || g_test_slow()) {
            g_autofree char *path = g_strdup_printf(
                "sn/builder/unbuilt/%s",
                unbuilt_record_cases[i].fault + strlen("unbuilt-"));

            qtest_add_data_func(path, &unbuilt_record_cases[i],
                                test_unbuilt_record_refused);
        }
    }
    qtest_add_data_func("sn/builder/cbrick/xbridge-in-its-brick/port-a",
                        GUINT_TO_POINTER(0xa),
                        test_cbrick_xbridge_in_its_brick);
    qtest_add_func("sn/builder/origin3200/cpu-populations",
                   test_origin3200_cpu_populations);
    qtest_add_func("sn/builder/origin3200/brick-l1s",
                   test_origin3200_brick_l1s);
    qtest_add_func("sn/builder/origin3400/routed-bricks",
                   test_origin3400_routed_bricks);
    qtest_add_func("sn/builder/origin3400/l2-link/wiring",
                   test_origin3400_l2_link_wiring);
    qtest_add_func("sn/builder/origin3400/l2-link/refusals",
                   test_origin3400_l2_link_refusals);
    qtest_add_func("sn/builder/origin3400/pbay-link/refusals",
                   test_origin3400_pbay_link_refusals);
    qtest_add_func("sn/builder/origin3800/cables",
                   test_origin3800_cables);
    if (g_test_slow()) {
        qtest_add_data_func("sn/builder/origin3200/ibrick-power-migration/on",
                            "on", test_origin3200_ibrick_power_migration);
        qtest_add_func("sn/builder/origin3400/two-partitions",
                       test_origin3400_two_partitions);
        qtest_add_func("sn/builder/origin3400/pbay-link/wiring",
                       test_origin3400_pbay_link_wiring);
        qtest_add_func("sn/builder/origin3800-high-bandwidth/cables",
                       test_origin3800_high_bandwidth_cables);
        qtest_add_data_func("sn/builder/l1-peer/cable-only",
                            "l1-peer-cable-only", test_explicit_l1_peers);
        qtest_add_data_func("sn/builder/l1-peer/one-way", "l1-peer-one-way",
                            test_invalid_l1_peers);
        qtest_add_data_func("sn/builder/l1-peer/self", "l1-peer-self",
                            test_invalid_l1_peers);
        qtest_add_data_func("sn/builder/cbrick/xbridge-in-its-brick/port-b",
                            GUINT_TO_POINTER(0xb),
                            test_cbrick_xbridge_in_its_brick);
        qtest_add_data_func("sn/builder/cbrick/board-on-crossbar-port/8",
                            GUINT_TO_POINTER(8),
                            test_cbrick_board_on_crossbar_port);
        qtest_add_data_func("sn/builder/cbrick/board-on-crossbar-port/b",
                            GUINT_TO_POINTER(0xb),
                            test_cbrick_board_on_crossbar_port);
        qtest_add_func("sn/builder/origin3200/ibrick-l1-rides-node-reset",
                       test_origin3200_ibrick_l1_rides_node_reset);
        qtest_add_func("sn/builder/origin3200/l1-revision-override",
                       test_origin3200_l1_revision_override);
        qtest_add_data_func("sn/builder/origin3200/ibrick-reset-hold",
                            "reset-hold", test_origin3200_ibrick_hold);
        qtest_add_data_func("sn/builder/origin3200/ibrick-main-power",
                            "main-power", test_origin3200_ibrick_hold);
        qtest_add_func("sn/builder/origin3200/ibrick-l1-reset",
                       test_origin3200_ibrick_l1_reset);
        qtest_add_data_func("sn/builder/origin3200/ibrick-power-migration/off",
                            "off", test_origin3200_ibrick_power_migration);
        qtest_add_func(
            "sn/builder/origin3200/ibrick-starts-off-when-its-l1-does",
            test_origin3200_ibrick_starts_off_when_its_l1_does);
        qtest_add_func(
            "sn/builder/origin3200/ibrick-power-keeps-cbrick-running",
            test_origin3200_ibrick_power_leaves_the_cbrick_running);
        qtest_add_func("sn/builder/origin3400/two-routers-cables",
                       test_origin3400_two_routers_cables);
        qtest_add_func("sn/builder/origin3400/l2-link/migration-blocker",
                       test_origin3400_l2_link_migration_blocker);
        qtest_add_func("sn/builder/origin3800-64p/racks",
                       test_origin3800_64p_racks);
        qtest_add_func("sn/builder/origin3800-128p/racks",
                       test_origin3800_128p_racks);
        qtest_add_func("sn/builder/origin3800-256p/racks",
                       test_origin3800_256p_racks);
        qtest_add_func("sn/builder/origin3800-288p/racks",
                       test_origin3800_288p_racks);
        qtest_add_func("sn/builder/origin3800-320p/racks",
                       test_origin3800_320p_racks);
        qtest_add_func("sn/builder/origin3800-352p/racks",
                       test_origin3800_352p_racks);
        qtest_add_func("sn/builder/origin3800-384p/racks",
                       test_origin3800_384p_racks);
        qtest_add_func("sn/builder/origin3800-416p/racks",
                       test_origin3800_416p_racks);
        qtest_add_func("sn/builder/origin3800-448p/racks",
                       test_origin3800_448p_racks);
        qtest_add_func("sn/builder/origin3800-480p/racks",
                       test_origin3800_480p_racks);
        qtest_add_func("sn/builder/origin3800-512p/racks",
                       test_origin3800_512p_racks);
    }
    for (unsigned int n = 4; n <= 32; n += 2) {
        if (n == 4 || g_test_slow()) {
            g_autofree char *path = g_strdup_printf(
                "sn/builder/origin3900-%ucx/cables", n);

            qtest_add_data_func(path, GUINT_TO_POINTER(n), test_origin3900_cx);
        }
    }
    qtest_add_func("sn/builder/onyx3000/vbrick-l1-and-heads",
                   test_onyx3000_vbrick_l1_and_heads);
    qtest_add_func("sn/builder/origin3900/ip59-cx-brick",
                   test_origin3900_ip59_cx_brick);
    qtest_add_func("sn/builder/cbrick/r16000-approximation",
                   test_cbrick_r16000_approximation);
    qtest_add_func("sn/builder/cbrick/r16000-refuses-r12000",
                   test_cbrick_r16000_refuses_the_r12000);
    for (size_t m = 0; m < ARRAY_SIZE(enc_modules); m++) {
        for (size_t i = 0; i < ARRAY_SIZE(enc_cases); i++) {
            if ((m == 0 && enc_cases[i].quick) || g_test_slow()) {
                g_autofree char *path = g_strdup_printf(
                    "sn/builder/enclosure/%s/%s", enc_modules[m],
                    enc_cases[i].name);

                qtest_add_data_func(path, enc_modules[m], enc_cases[i].test);
            }
        }
    }
    qtest_add_func("sn/builder/cbrick/nbrick-own-boards",
                   test_nbrick_each_node_reaches_its_own_board);
    qtest_add_func("sn/builder/cbrick/vbrick-two-pipes-refused",
                   test_vbrick_two_pipes_refused);
    qtest_add_func("sn/builder/cbrick/gbrick-pipes-on-nbrick",
                   test_gbrick_pipes_on_nbrick);
    qtest_add_func("sn/builder/onyx3400-ir-io-brick-l1s",
                   test_onyx3400_ir_io_brick_l1s);
    qtest_add_func("sn/builder/cbrick/save-restore", test_cbrick_save_restore);
    qtest_add_func("sn/builder/origin3200/xbrick",
                   test_origin3200_xbrick);
    qtest_add_func("sn/builder/origin3200/pbrick",
                   test_origin3200_pbrick);
    qtest_add_func("sn/builder/origin3200/pxbrick",
                   test_origin3200_pxbrick);
    qtest_add_func("sn/builder/origin3200/ixbrick",
                   test_origin3200_ixbrick);
    qtest_add_func("sn/builder/origin3900/memory-node",
                   test_origin3900_memory_node);
    qtest_add_data_func("sn/builder/cbrick/rbrick-remote-memory/in-order",
                        "rbrick-four", test_rbrick_nodes_reach_remote_memory);
    qtest_add_func("sn/builder/cxbrick/l1-shared-by-nodes",
                   test_cx_l1_shared_by_nodes);
    qtest_add_func("sn/builder/cbrick/refused", test_cbrick_refused_all);
    if (g_test_slow()) {
        qtest_add_func("sn/builder/origin3900/cx-brick",
                       test_origin3900_cx_brick);
        qtest_add_func("sn/builder/origin3900/ixbrick",
                       test_origin3900_ixbrick);
        qtest_add_func("sn/builder/origin3200/io7-ieee1394",
                       test_origin3200_io7_ieee1394);
        qtest_add_data_func("sn/builder/cbrick/vbrick-v12/fitted",
                            GUINT_TO_POINTER(true),
                            test_vbrick_v12_reached_only_from_its_cbrick);
        for (unsigned int k = 0; k < 4; k++) {
            g_autofree char *path = g_strdup_printf(
                "sn/builder/cbrick/gbrick-pipe-only-through-its-chip/%u", k);

            qtest_add_data_func(path, GUINT_TO_POINTER(k),
                                test_gbrick_pipe_reached_only_through_its_chip);
        }
        qtest_add_data_func("sn/builder/cbrick/rbrick-ports/in-order",
                            "rbrick-four",
                            test_rbrick_takes_cbricks_on_ports_2_to_5);
        qtest_add_func("sn/builder/router-l1-board-records",
                       test_router_l1_board_records);
        qtest_add_func("sn/builder/ibrick/products-fit-ieee1394",
                       test_ibrick_products_fit_ieee1394);
        qtest_add_func("sn/builder/cbrick/r14000-600mhz",
                       test_cbrick_r14000_600mhz);
        qtest_add_func("sn/builder/cbrick/r14000-500mhz",
                       test_cbrick_r14000_500mhz);
        qtest_add_func("sn/builder/cbrick/r14000-refuses-other-parts",
                       test_cbrick_r14000_refuses_other_parts);
        qtest_add_func("sn/builder/origin3200/io7-timekeeper",
                       test_origin3200_io7_timekeeper);
        qtest_add_func("sn/builder/origin3200/io7-clock-layout-probe",
                       test_origin3200_io7_clock_layout_probe);
        qtest_add_func("sn/builder/origin3200/fibre-channel-doubleword-dma",
                       test_origin3200_fibre_channel_doubleword_dma);
        qtest_add_func("sn/builder/origin3200/fibre-channel-card",
                       test_origin3200_fibre_channel_card);
        qtest_add_func("sn/builder/origin3200/loop-disk",
                       test_origin3200_loop_disk);
        qtest_add_func("sn/builder/origin3200/uncabled-ii-link-reads-down",
                       test_origin3200_uncabled_ii_link_reads_down);
        qtest_add_func("sn/builder/cbrick/origin3200-xbrick-slots",
                       test_origin3200_xbrick_slots_reach_their_cbrick);
        qtest_add_func("sn/builder/cbrick/nbrick-save-restore",
                       test_nbrick_save_restore);
        qtest_add_data_func("sn/builder/cbrick/vbrick-v12/empty",
                            GUINT_TO_POINTER(false),
                            test_vbrick_v12_reached_only_from_its_cbrick);
        qtest_add_func("sn/builder/cbrick/vbrick-save-restore",
                       test_vbrick_save_restore);
        qtest_add_func("sn/builder/cbrick/gbrick-save-restore",
                       test_gbrick_save_restore);
        qtest_add_func("sn/builder/cbrick/rbrick-without-l1-management",
                       test_rbrick_router_without_l1_management);
        qtest_add_func("sn/builder/cbrick/memory-node",
                       test_memory_node_serves_node0);
        qtest_add_func("sn/builder/origin3200/two-ibricks",
                       test_origin3200_two_ibricks);
        qtest_add_func("sn/builder/origin3400/six-port-routers",
                       test_origin3400_six_port_routers);
        qtest_add_func("sn/builder/origin3900/memory-node-ii-link",
                       test_origin3900_memory_node_ii_link);
        qtest_add_func("sn/builder/cbrick/memory-node-scratch1-marked",
                       test_memory_node_scratch1_marked);
        qtest_add_func("sn/builder/cbrick/memory-node-scratch1-read-fails",
                       test_memory_node_scratch1_read_fails);
        qtest_add_data_func("sn/builder/cbrick/rbrick-ports/reversed",
                            "rbrick-four-reversed",
                            test_rbrick_takes_cbricks_on_ports_2_to_5);
        qtest_add_func("sn/builder/cbrick/rbrick-router-on-a-cbrick-port",
                       test_rbrick_router_on_a_cbrick_port);
        qtest_add_data_func("sn/builder/cbrick/rbrick-remote-memory/reversed",
                            "rbrick-four-reversed",
                            test_rbrick_nodes_reach_remote_memory);
        qtest_add_func("sn/builder/cbrick/module-owned-l1",
                       test_module_owned_l1_for_one_node);
        qtest_add_func("sn/builder/cbrick/racks-share-a-bay",
                       test_cbrick_racks_share_a_bay);
        qtest_add_func("sn/builder/cbrick/unnumbered-racks-stay-rack-1",
                       test_cbrick_without_racks_stay_in_rack_1);
        qtest_add_func("sn/builder/cbrick/rbrick-l1-takes-its-rack",
                       test_rbrick_l1_takes_its_rack);
        qtest_add_func("sn/builder/cbrick/io-brick-l1-takes-its-rack",
                       test_io_brick_l1_takes_its_rack);
        qtest_add_func("sn/builder/expansion/l1-takes-its-rack",
                       test_expansion_l1_takes_its_rack);
        qtest_add_func("sn/builder/cxbrick/l1-takes-its-rack",
                       test_cx_l1_takes_its_rack);
        qtest_add_func("sn/builder/cxbrick/l1-memory-board",
                       test_cx_l1_memory_board);
        qtest_add_func("sn/builder/cxbrick/l1-refusals", test_cx_l1_refusals);
        qtest_add_func("sn/builder/cbrick/io7-head-f", test_cbrick_io7_head_f);
    }
    qtest_add_data_func("sn/builder/origin200-accepts-its-cpu-populations",
                        NULL, test_origin200_accepts_its_cpu_populations);
    qtest_add_data_func("sn/builder/origin200-dual-accepts-its-populations",
                        NULL, test_origin200_dual_accepts_its_populations);
    qtest_add_data_func("sn/builder/origin300-two-chassis-population",
                        NULL, test_origin300_two_chassis_population);
    qtest_add_data_func(
        "sn/builder/origin2000-rack-accepts-its-populations", NULL,
        test_origin2000_rack_accepts_its_populations);
    qtest_add_data_func(
        "sn/builder/origin2000-deskside-has-two-cpus-on-node-zero", NULL,
        test_origin2000_one_node_has_two_cpus_on_node_zero);
    qtest_add_data_func("sn/builder/ip27-memory-has-no-hotplug", NULL,
                        test_ip27_memory_has_no_hotplug);
    qtest_add_data_func("sn/builder/ip27-chassis-default-to-256-mib-per-node",
                        NULL, test_ip27_chassis_default_to_256_mib_per_node);
    qtest_add_data_func("sn/builder/mgras-fitted-in-io3", NULL,
                        test_mgras_fitted_in_io3);
    qtest_add_data_func("sn/builder/odyssey-fitted-at-a-named-slot", NULL,
                        test_odyssey_fitted_at_a_named_slot);
    if (g_test_slow()) {
        qtest_add_data_func("sn/builder/origin300-two-chassis-l1s-are-peers",
                            NULL, test_origin300_two_chassis_l1s_are_peers);
        qtest_add_data_func(
            "sn/builder/origin200-accepts-its-memory-populations", NULL,
            test_origin200_accepts_its_memory_populations);
        for (size_t i = 0; i < G_N_ELEMENTS(routed_populations); i++) {
            g_autofree char *path = g_strdup_printf(
                "sn/builder/routed-expansion-population/%s",
                routed_populations[i].population);

            qtest_add_data_func(path, &routed_populations[i],
                                test_routed_expansion_population);
        }
        qtest_add_data_func(
            "sn/builder/origin2000-deskside-accepts-its-populations", NULL,
            test_origin2000_one_node_accepts_its_populations);
        qtest_add_data_func("sn/builder/onyx2-accepts-256-mib-per-node", NULL,
                            test_onyx2_accepts_256_mib_per_node);
        qtest_add_data_func("sn/builder/ip27-nodes-take-up-to-4-gib", NULL,
                            test_ip27_nodes_take_up_to_4_gib);
        qtest_add_data_func("sn/builder/origin200-onboard-board-is-ip29-preset",
                            NULL, test_origin200_onboard_board_is_ip29_preset);
        qtest_add_data_func("sn/builder/origin2000-onboard-board-is-xio-baseio",
                            NULL, test_origin2000_onboard_board_is_xio_baseio);
        qtest_add_data_func(
            "sn/builder/origin2000-deskside-baseio-follows-the-preset", NULL,
            test_origin2000_deskside_baseio_follows_the_preset);
        qtest_add_data_func("sn/builder/fitted-boards-have-distinct-serials",
                            NULL, test_fitted_boards_have_distinct_serials);
        qtest_add_data_func("sn/builder/origin2000-deskside-slots", NULL,
                            test_origin2000_deskside_slots);
        qtest_add_data_func("sn/builder/boards-on-two-crossbows", NULL,
                            test_boards_on_two_crossbows);
        qtest_add_data_func("sn/builder/widget-boards-on-two-crossbows", NULL,
                            test_widget_boards_on_two_crossbows);
        qtest_add_data_func("sn/builder/board-ids-are-unique", NULL,
                            test_board_ids_are_unique);
        qtest_add_data_func("sn/builder/mgras-fitted-at-a-named-slot", NULL,
                            test_mgras_fitted_at_a_named_slot);
        qtest_add_data_func("sn/builder/no-mgras-without-a-catalogue-record",
                            NULL, test_no_mgras_without_a_catalogue_record);
        qtest_add_data_func("sn/builder/mgras-in-a-gigachannel-cabinet", NULL,
                            test_mgras_in_a_gigachannel_cabinet);
        qtest_add_func(
            "sn/builder/odyssey-bad-nic-serial-does-not-leak-fabric",
            test_odyssey_bad_nic_serial_does_not_leak_fabric);
    }

    int ret = g_test_run();

    qtest_pools_cleanup();
    return ret;
}

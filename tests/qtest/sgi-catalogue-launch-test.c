/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Launch every machine query-sgi-machines describes from its description
 * alone: each size and processor, with its stores and
 * memory. All launches use -nodefaults. A machine with
 * graphics slots is launched again with a pipe in its first slot and the
 * graphics record's machine-properties. A required input the description
 * omits fails here, as does an unlisted SCSI adapter the machine builds.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "sgi-configurations.h"
#include "sgi-test.h"
#include "sgi-l1-l2-stub.h"
#include "qobject/qdict.h"
#include "qobject/qlist.h"
#include "qobject/qnum.h"
#include "qobject/qstring.h"

static QList *configurations;
static char *directory;

typedef struct Launch {
    QDict *configuration;
    /* With a pipe from the machine's graphics record. */
    bool pipe;
    /*
     * With a backend on every listed network, each by a -net nic naming
     * no model, rather than one on the default network only.
     */
    bool all_networks;
    /* Memory per node in MiB; 0 for the configuration's default. */
    int64_t memory_mib;
    /* With a disk on every target of every listed SCSI bus. */
    bool scsi_targets;
    /* With the first card of each board slot, placed as the slot says. */
    bool board_card;
    /* With every listed l2-link backed by a listening L2Stub. */
    bool l2_links;
    void (*test)(const void *launch);
} Launch;

/*
 * A zeroed file for store @name of @size bytes, numbered so that the
 * name stays short: a configuration id grows with its node count, past 255 bytes.
 */
static char *make_store(const char *name, uint64_t size)
{
    static unsigned int stores;
    char *path = g_strdup_printf("%s/%u-%s.raw", directory, stores++, name);
    g_autofree char *zeroes = g_malloc0(size);

    g_assert_true(g_file_set_contents(path, zeroes, size, NULL));
    return path;
}

/* "slot=io3" or "bus=pci,addr=5" from a slot's placement list. */
static void append_properties(GString *out, QList *properties)
{
    const QListEntry *e;

    QLIST_FOREACH_ENTRY(properties, e) {
        QDict *p = qobject_to(QDict, qlist_entry_obj(e));

        g_string_append_printf(out, ",%s=%s", qdict_get_str(p, "name"),
                               qdict_get_str(p, "value"));
    }
}

/*
 * The -device for the first slot of @graphics and its first family's first
 * product, which takes every setting's default.
 */
static char *first_pipe(QDict *graphics)
{
    QDict *slot = qobject_to(QDict, qlist_peek(
        qdict_get_qlist(graphics, "slots")));
    QDict *family = qobject_to(QDict, qlist_peek(
        qdict_get_qlist(slot, "families")));
    QDict *product = qobject_to(QDict, qlist_peek(
        qdict_get_qlist(family, "products")));
    GString *device = g_string_new(qdict_get_str(family, "device"));

    append_properties(device, qdict_get_qlist(slot, "placement"));
    g_string_append_printf(device, ",product=%s",
                           qdict_get_str(product, "product"));
    return g_string_free(device, false);
}

/* A -device for each board slot's first product, placed as listed. */
static void append_board_cards(GPtrArray *args, QDict *found)
{
    const QListEntry *e;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(found, "board-slots"), e) {
        QDict *slot = qobject_to(QDict, qlist_entry_obj(e));
        QDict *product = qobject_to(QDict, qlist_peek(
            qdict_get_qlist(slot, "products")));
        GString *device = g_string_new(qdict_get_str(product, "device"));

        append_properties(device, qdict_get_qlist(product, "properties"));
        append_properties(device, qdict_get_qlist(slot, "placement"));
        g_ptr_array_add(args, g_strdup("-device"));
        g_ptr_array_add(args, g_string_free(device, false));
    }
}

/*
 * Whether @line is the reply to a QMP command, as opposed to the greeting
 * or an event.
 */
static bool is_reply(const char *line)
{
    return g_str_has_prefix(line, "{\"return\"") ||
           g_str_has_prefix(line, "{\"error\"");
}

/*
 * Run QEMU with @args (NULL-terminated) and the QMP @commands, one per
 * line, after qmp_capabilities and before quit. Returns its exit status;
 * @out and @err hold what it printed.
 *
 * quit goes out only once every reply has been read. QEMU drops the
 * monitor output still queued when it exits, so a quit sent with the
 * commands loses the tail of a long reply (the device tree of an Origin 3800
 * is over 64 KiB) whenever this process reads the pipe slower than QEMU
 * fills it.
 */
static int run_qemu(GPtrArray *args, const char *commands,
                    GPtrArray *l2_stubs, GPtrArray *l2_paths,
                    char **out, char **err)
{
    static const char quit[] = "{\"execute\":\"quit\"}\n";
    g_autofree char *input = g_strdup_printf(
        "{\"execute\":\"qmp_capabilities\"}\n%s", commands);
    g_autoptr(GString) text = g_string_new(NULL);
    struct sigaction ignore = { .sa_handler = SIG_IGN }, previous;
    unsigned int expected = 0, replies = 0;
    GPid pid;
    int input_fd, output_fd, error_fd, status;
    GIOChannel *channel;
    gsize length;
    ssize_t written;

    for (const char *c = input; *c; c++) {
        expected += *c == '\n';
    }
    g_assert_true(g_spawn_async_with_pipes(NULL, (char **)args->pdata, NULL,
                    G_SPAWN_DO_NOT_REAP_CHILD, NULL, NULL, &pid, &input_fd,
                    &output_fd, &error_fd, NULL));
    /*
     * A refused launch exits before it reads its input, so a short write
     * is no failure; the exit status is the result.
     */
    sigemptyset(&ignore.sa_mask);
    g_assert_cmpint(sigaction(SIGPIPE, &ignore, &previous), ==, 0);
    written = qemu_write_full(input_fd, input, strlen(input));
    g_assert_cmpint(written, <=, strlen(input));
    channel = g_io_channel_unix_new(output_fd);
    while (replies < expected) {
        g_autofree char *line = NULL;
        GIOStatus st = g_io_channel_read_line(channel, &line, &length, NULL,
                                              NULL);

        if (st == G_IO_STATUS_EOF) {
            break;
        }
        g_assert_cmpint(st, ==, G_IO_STATUS_NORMAL);
        g_string_append_len(text, line, length);
        replies += is_reply(line);
    }
    if (replies == expected && l2_stubs && l2_stubs->len > 0) {
        for (guint i = 0; i < l2_stubs->len; i++) {
            l2_stub_accept(g_ptr_array_index(l2_stubs, i));
        }
        for (guint i = 0; i < l2_paths->len; i++) {
            const char *path = g_ptr_array_index(l2_paths, i);
            g_autofree char *cmd = g_strdup_printf(
                "{\"execute\":\"qom-get\",\"arguments\":"
                "{\"path\":\"%s\",\"property\":\"l2-link-up\"}}\n", path);
            bool up = false;

            for (unsigned n = 0; n < 10000 && !up; n++) {
                written = qemu_write_full(input_fd, cmd, strlen(cmd));
                g_assert_cmpint(written, ==, strlen(cmd));
                for (;;) {
                    g_autofree char *line = NULL;
                    GIOStatus st = g_io_channel_read_line(channel, &line,
                                                          &length, NULL, NULL);

                    g_assert_cmpint(st, ==, G_IO_STATUS_NORMAL);
                    if (is_reply(line)) {
                        up = strstr(line, "\"return\": true") != NULL;
                        break;
                    }
                }
                if (!up) {
                    g_usleep(1000);
                }
            }
            g_assert_true(up);
        }
    }
    written = qemu_write_full(input_fd, quit, strlen(quit));
    g_assert_cmpint(written, <=, strlen(quit));
    g_assert_cmpint(sigaction(SIGPIPE, &previous, NULL), ==, 0);
    close(input_fd);
    {
        g_autofree char *rest = NULL;

        g_assert_cmpint(g_io_channel_read_to_end(channel, &rest, &length,
                                                 NULL),
                        ==, G_IO_STATUS_NORMAL);
        g_string_append_len(text, rest, length);
    }
    g_io_channel_unref(channel);
    close(output_fd);
    *out = g_string_free(g_steal_pointer(&text), false);
    channel = g_io_channel_unix_new(error_fd);
    g_assert_cmpint(g_io_channel_read_to_end(channel, err, &length, NULL),
                    ==, G_IO_STATUS_NORMAL);
    g_io_channel_unref(channel);
    close(error_fd);
    g_assert_cmpint(waitpid(pid, &status, 0), ==, pid);
    g_spawn_close_pid(pid);
    g_assert_true(WIFEXITED(status));
    return WEXITSTATUS(status);
}

/* The device tree, which names every SCSI bus the machine built. */
#define QTREE "{\"execute\":\"human-monitor-command\",\"arguments\":" \
    "{\"command-line\":\"info qtree\"}}\n"

/*
 * A launcher attaches disks only to the SCSI buses described, so
 * each listed bus must exist, and a machine that builds a QLogic adapter
 * must list at least one. @out holds the QTREE reply, whose text escapes
 * each line end as \r\n.
 */
static void check_scsi_adapters(QDict *o, const char *machine,
                                const char *out)
{
    QList *adapters = qdict_get_qlist(o, "scsi-buses");
    const QListEntry *e;

    QLIST_FOREACH_ENTRY(adapters, e) {
        QDict *adapter = qobject_to(QDict, qlist_entry_obj(e));
        g_autofree char *line = g_strdup_printf(
            "bus: %s\\r\\n", qdict_get_str(adapter, "bus"));

        if (!strstr(out, line)) {
            g_printerr("%s lacks expected SCSI bus %s\nQMP stdout:\n%s\n",
                       machine, qdict_get_str(adapter, "bus"), out);
        }
        g_assert_nonnull(strstr(out, line));
    }
    if (strstr(out, "dev: qlogic-isp") && qlist_empty(adapters)) {
        g_test_message("%s builds a QLogic SCSI adapter it does not list",
                       machine);
        g_assert_false(qlist_empty(adapters));
    }
}

/* A disk on every target of each described bus. */
static void append_scsi_targets(GPtrArray *args, QDict *o)
{
    const QListEntry *a, *t;
    unsigned int i = 0;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(o, "scsi-buses"), a) {
        QDict *adapter = qobject_to(QDict, qlist_entry_obj(a));

        QLIST_FOREACH_ENTRY(qdict_get_qlist(adapter, "targets"), t) {
            int64_t id = 0;

            g_assert_true(qnum_get_try_int(
                qobject_to(QNum, qlist_entry_obj(t)), &id));
            g_ptr_array_add(args, g_strdup("-drive"));
            g_ptr_array_add(args, g_strdup_printf(
                "if=none,id=scsi%u,file=null-co://,format=raw", i));
            g_ptr_array_add(args, g_strdup("-device"));
            g_ptr_array_add(args, g_strdup_printf(
                "scsi-hd,drive=scsi%u,bus=%s,scsi-id=%" PRId64, i,
                qdict_get_str(adapter, "bus"), id));
            i++;
        }
    }
}

/* Each NIC, its model, its address and its backend. */
#define NETWORK "{\"execute\":\"human-monitor-command\",\"arguments\":" \
    "{\"command-line\":\"info network\"}}\n"

/*
 * Bind a user-mode backend to the default network the way a
 * launcher does from the description alone: a -net nic naming the entry's
 * model, and where the address is derived, the derived default through
 * the entry's option, which QEMU must accept. With @all, bind every
 * listed network instead, in catalogue order, each by a -net nic naming
 * no model, which QEMU hands to the onboard NICs in that same order.
 */
static void append_networks(GPtrArray *args, QDict *o, bool all)
{
    const QListEntry *e;
    unsigned int i = 0;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(o, "networks"), e) {
        QDict *n = qobject_to(QDict, qlist_entry_obj(e));
        QDict *mac = qdict_get_qdict(n, "mac");
        bool is_default = qdict_get_bool(n, "default");

        if (all) {
            g_ptr_array_add(args, g_strdup("-netdev"));
            g_ptr_array_add(args,
                            g_strdup_printf("user,id=catalogue-net%u", i));
            g_ptr_array_add(args, g_strdup("-net"));
            if (is_default) {
                g_ptr_array_add(args, qdict_get_bool(mac, "derived") ?
                    g_strdup_printf("nic,model=%s,netdev=catalogue-net%u,%s=%s",
                                    qdict_get_str(n, "nic-model"), i,
                                    qdict_get_str(n, "nic-mac-option"),
                                    qdict_get_str(mac, "default-address")) :
                    g_strdup_printf("nic,model=%s,netdev=catalogue-net%u",
                                    qdict_get_str(n, "nic-model"), i));
            } else {
                g_ptr_array_add(args,
                                g_strdup_printf("nic,netdev=catalogue-net%u",
                                                i));
            }
            i++;
            continue;
        }
        if (!is_default) {
            continue;
        }
        g_ptr_array_add(args, g_strdup("-netdev"));
        g_ptr_array_add(args, g_strdup("user,id=catalogue-net"));
        g_ptr_array_add(args, g_strdup("-net"));
        g_ptr_array_add(args, qdict_get_bool(mac, "derived") ?
            g_strdup_printf("nic,model=%s,netdev=catalogue-net,%s=%s",
                            qdict_get_str(n, "nic-model"),
                            qdict_get_str(n, "nic-mac-option"),
                            qdict_get_str(mac, "default-address")) :
            g_strdup_printf("nic,model=%s,netdev=catalogue-net",
                            qdict_get_str(n, "nic-model")));
    }
}

/*
 * Every onboard Ethernet described exists with the model it
 * names and, where derived, its address, and the default one carries
 * the backend bound above. With @all, each derived NIC carries the
 * backend bound for its own catalogue position. @out holds the NETWORK
 * reply, whose text escapes each line end as \r\n and a backslash as
 * \\.
 */
static void check_networks(QDict *o, const char *machine, const char *out,
                           bool all)
{
    const QListEntry *e;
    unsigned int i = 0;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(o, "networks"), e) {
        QDict *n = qobject_to(QDict, qlist_entry_obj(e));
        QDict *mac = qdict_get_qdict(n, "mac");
        bool derived = qdict_get_bool(mac, "derived");
        g_autofree char *nic = derived ?
            g_strdup_printf("model=%s,macaddr=%s",
                            qdict_get_str(n, "nic-model"),
                            qdict_get_str(mac, "default-address")) :
            g_strdup_printf("model=%s,", qdict_get_str(n, "nic-model"));
        g_autofree char *bound = all && derived ?
            g_strdup_printf("%s\\r\\n \\\\ catalogue-net%u: ", nic, i) :
            g_strdup(nic);

        if (!strstr(out, bound)) {
            g_test_message("%s has no NIC %s in %s", machine, bound, out);
        }
        g_assert_nonnull(strstr(out, bound));
        i++;
    }
    if (!all && !qlist_empty(qdict_get_qlist(o, "networks"))) {
        g_assert_nonnull(strstr(out, "catalogue-net: index="));
    }
}

/*
 * The processor part, CPU count and memory the description gives; @memory_mib replaces the default per-node memory.
 */
static void append_cpu_memory(GPtrArray *args, QDict *o, int64_t memory_mib)
{
    int64_t nodes = qdict_get_int(o, "nodes");
    QDict *memory = qdict_get_qdict(o, "memory");
    const char *part = qdict_get_str(o, "cpu");
    int64_t ram_mib;

    g_ptr_array_add(args, g_strdup("-cpu"));
    g_ptr_array_add(args, g_strdup(part));
    g_ptr_array_add(args, g_strdup("-smp"));
    g_ptr_array_add(args, g_strdup_printf("%" PRId64,
                                          qdict_get_int(o, "smp")));
    /*
     * From 16 GiB up (the Origin 3400 and 3800) a builder host
     * cannot back one plain -m reservation, so those launches map their
     * RAM unreserved.
     */
    ram_mib = (memory_mib ? memory_mib : qdict_get_int(memory, "default-mib")) *
              nodes;
    if (ram_mib >= 16 * 1024) {
        g_autofree char *ram =
            g_strdup_printf(SGI_UNRESERVED_RAM("%" PRId64 "M"), ram_mib);
        g_auto(GStrv) words = g_strsplit(ram, " ", 0);

        for (char **w = words; *w; w++) {
            g_ptr_array_add(args, g_strdup(*w));
        }
    } else {
        g_ptr_array_add(args, g_strdup("-m"));
        g_ptr_array_add(args, g_strdup_printf("%" PRId64 "M", ram_mib));
    }
}

static unsigned count_l1_signals(QDict *o);

/*
 * A file for each store of @o and for a PROM no store holds, or that a
 * machine property takes as well.
 */
static void append_stores(GPtrArray *args, GString *machine,
                          GPtrArray *files, QDict *o)
{
    QDict *found = qdict_get_qdict(o, "configuration");
    QDict *firmware = qobject_to(QDict, qlist_peek(
        qdict_get_qlist(found, "firmware")));
    const char *rom_property = qdict_get_try_str(firmware, "property");
    bool prom_stored = false;
    const QListEntry *e;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(o, "stores"), e) {
        QDict *item = qobject_to(QDict, qlist_entry_obj(e));
        const char *name = qdict_get_str(item, "name");
        char *path = make_store(name, qdict_get_int(item, "size"));

        g_string_append_printf(machine, ",%s=%s", name, name);
        g_ptr_array_add(args, g_strdup("-blockdev"));
        g_ptr_array_add(args, g_strdup_printf(
            "driver=raw,node-name=%s,file.driver=file,file.filename=%s%s",
            name, path, qdict_get_bool(item, "read-only") ?
            ",read-only=on" : ""));
        g_ptr_array_add(files, path);
        prom_stored |= g_str_equal(qdict_get_str(item, "initial"),
                                   "boot-prom");
    }
    if (rom_property || !prom_stored) {
        char *path = make_store("prom", qdict_get_int(firmware, "size"));

        if (rom_property) {
            g_string_append_printf(machine, ",%s=%s", rom_property, path);
        } else {
            g_ptr_array_add(args, g_strdup("-bios"));
            g_ptr_array_add(args, g_strdup(path));
        }
        g_ptr_array_add(files, path);
    }
}

static void test_launch(const void *opaque)
{
    const Launch *l = opaque;
    QDict *o = l->configuration;
    QDict *found = qdict_get_qdict(o, "configuration");
    int64_t nodes = qdict_get_int(o, "nodes");
    QDict *graphics = qdict_get_qdict(found, "graphics");
    QDict *machine_properties = graphics ?
        qdict_get_qdict(graphics, "machine-properties") : NULL;
    /*
     * An Origin 2000 with a pipe needs a keyboard for its X server, which
     * only the BaseIO-G's MediaIO carries: the launch must build it,
     * whatever the description says.
     */
    bool mediaio = l->pipe &&
                   g_str_has_prefix(qdict_get_str(o, "machine"),
                                    "origin2000");
    g_autoptr(GString) machine = g_string_new(
        qdict_get_str(o, "options"));
    g_autoptr(GPtrArray) args = g_ptr_array_new_with_free_func(g_free);
    g_autoptr(GPtrArray) files = g_ptr_array_new_with_free_func(g_free);
    g_autoptr(GPtrArray) l2_stubs = g_ptr_array_new();
    g_autoptr(GPtrArray) l2_paths = g_ptr_array_new_with_free_func(g_free);
    g_autofree char *out = NULL, *err = NULL;
    const QListEntry *e;
    int status;

    g_ptr_array_add(args, g_strdup(qtest_qemu_binary(NULL)));
    append_stores(args, machine, files, o);
    if (l->pipe) {
        char *device = first_pipe(graphics);

        g_assert_nonnull(device);
        if (machine_properties) {
            append_properties(machine, qdict_get_qlist(machine_properties,
                                                       "properties"));
        }
        g_ptr_array_add(args, g_strdup("-device"));
        g_ptr_array_add(args, device);
    }
    /*
     * The machine derives its own address when mac= is not given, so a
     * launcher that wants the catalogue's listed addresses names the
     * first one, and every derived NIC follows by its offset.
     */
    QLIST_FOREACH_ENTRY(qdict_get_qlist(o, "networks"), e) {
        QDict *n = qobject_to(QDict, qlist_entry_obj(e));
        QDict *mac = qdict_get_qdict(n, "mac");

        if (qdict_get_bool(mac, "derived") &&
            qdict_get_int(mac, "offset") == 0) {
            g_string_append_printf(machine, ",%s=%s",
                                   qdict_get_str(mac, "machine-property"),
                                   qdict_get_str(mac, "default-address"));
            break;
        }
    }
    if (l->l2_links) {
        QLIST_FOREACH_ENTRY(qdict_get_qlist(o, "serial-lines"), e) {
            QDict *line = qobject_to(QDict, qlist_entry_obj(e));
            L2Stub *stub;

            if (!g_str_equal(qdict_get_str(line, "kind"), "l2-link")) {
                continue;
            }
            stub = l2_stub_listen();
            g_ptr_array_add(l2_stubs, stub);
            g_ptr_array_add(l2_paths, g_strdup_printf(
                "/machine/node%" PRId64 "/l1", qdict_get_int(line, "node")));
            g_ptr_array_add(args, g_strdup("-chardev"));
            g_ptr_array_add(args, g_strdup_printf(
                "socket,id=%s,path=%s", qdict_get_str(line, "chardev"),
                stub->path));
            g_string_append_printf(machine, ",%s=%" PRId64 "=%s",
                                   qdict_get_str(line, "property"),
                                   qdict_get_int(line, "controller"),
                                   qdict_get_str(line, "chardev"));
        }
        g_assert_cmpuint(l2_stubs->len, >, 0);
    }
    g_ptr_array_add(args, g_strdup("-M"));
    g_ptr_array_add(args, g_strdup(machine->str));
    append_cpu_memory(args, o, l->memory_mib);
    for (const char *const *word = (const char *const[]) {
             "-nodefaults", "-display", "none", "-S", "-accel", "qtest",
             "-qmp", "stdio", NULL }; *word; word++) {
        g_ptr_array_add(args, g_strdup(*word));
    }
    append_networks(args, o, l->all_networks);
    if (l->scsi_targets) {
        append_scsi_targets(args, o);
    }
    if (l->board_card) {
        append_board_cards(args, found);
    }
    g_ptr_array_add(args, NULL);

    bool check_l1_behav = !l->memory_mib && count_l1_signals(o);
    g_autoptr(GString) qmp = g_string_new(NULL);

    if (mediaio) {
        g_string_append(qmp,
            "{\"execute\":\"qom-get\",\"arguments\":{\"path\":"
            "\"/machine/module0/io1/baseio/mio-ioc3/kbc\","
            "\"property\":\"type\"}}\n");
    }
    g_string_append(qmp, QTREE NETWORK);
    if (check_l1_behav) {
        static const char *const names[] = {
            "node-board-name", "node-board-part", "node-board-revision" };

        for (int64_t node = 0; node < nodes; node++) {
            for (int i = 0; i < 3; i++) {
                g_string_append_printf(qmp,
                    "{\"execute\":\"qom-get\",\"arguments\":{\"path\":"
                    "\"/machine/node%" PRId64 "/l1\",\"property\":\"%s\"},"
                    "\"id\":\"l1b-%" PRId64 "-%d\"}\n",
                    node, names[i], node, i);
            }
        }
    }
    status = run_qemu(args, qmp->str, l2_stubs, l2_paths, &out, &err);
    for (guint i = 0; i < l2_stubs->len; i++) {
        l2_stub_free(g_ptr_array_index(l2_stubs, i));
    }
    for (guint i = 0; i < files->len; i++) {
        unlink(g_ptr_array_index(files, i));
    }
    if (status) {
        g_test_message("%s refused: %s", machine->str, err);
    }
    g_assert_cmpint(status, ==, 0);
    check_scsi_adapters(o, machine->str, out);
    check_networks(o, machine->str, out, l->all_networks);
    /* The qom-get answers with the controller's type, not an error. */
    if (mediaio) {
        if (strstr(out, "\"error\"")) {
            g_test_message("%s has no MediaIO keyboard controller: %s",
                           machine->str, out);
        }
        g_assert_null(strstr(out, "\"error\""));
    }
    if (check_l1_behav) {
        for (int64_t node = 0; node < nodes; node++) {
            for (int i = 0; i < 3; i++) {
                g_autofree char *want = g_strdup_printf(
                    "{\"return\": \"\", \"id\": \"l1b-%" PRId64 "-%d\"}",
                    node, i);

                g_assert_nonnull(strstr(out, want));
            }
        }
    }
}

/* How many l2-link lines @o has. */
static unsigned count_l2_links(QDict *o)
{
    const QListEntry *e;
    unsigned count = 0;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(o, "serial-lines"), e) {
        QDict *line = qobject_to(QDict, qlist_entry_obj(e));

        count += g_str_equal(qdict_get_str(line, "kind"), "l2-link");
    }
    return count;
}

static unsigned count_node_serial_lines(QDict *o);
static void append_node_serial_args(GPtrArray *args, QDict *o,
                                    GPtrArray *wanted);
static void check_node_serial_lines(QTestState *qts, QDict *o,
                                    GPtrArray *wanted);

/*
 * The l1-node-link and l1-signals lines of a machine, applied as a
 * launcher does with the firmware setting on: every C-brick controller
 * the lines name is built as a link to a board, and no other. The
 * l1-board and l1-cable lines bind nothing and are not applied.
 */
static void test_l1_links(const void *opaque)
{
    const Launch *l = opaque;
    QDict *o = l->configuration;
    bool check_ioc3 = count_node_serial_lines(o) > 0;
    g_autoptr(GString) machine = g_string_new(
        qdict_get_str(o, "options"));
    g_autoptr(GPtrArray) args = g_ptr_array_new_with_free_func(g_free);
    g_autoptr(GPtrArray) files = g_ptr_array_new_with_free_func(g_free);
    g_autoptr(GPtrArray) paths = g_ptr_array_new_with_free_func(g_free);
    g_autoptr(GPtrArray) ioc3_wanted = g_ptr_array_new();
    g_autofree char *command = NULL;
    const QListEntry *e;
    QTestState *qts;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(o, "serial-lines"), e) {
        QDict *line = qobject_to(QDict, qlist_entry_obj(e));
        const char *kind = qdict_get_str(line, "kind");
        int64_t controller;

        if (!g_str_equal(kind, "l1-node-link") &&
            !g_str_equal(kind, "l1-signals")) {
            continue;
        }
        controller = qdict_get_int(line, "controller");
        g_ptr_array_add(args, g_strdup("-chardev"));
        g_ptr_array_add(args, g_strdup_printf(
            "socket,id=%s,path=%s/%s.sock,reconnect-ms=1000",
            qdict_get_str(line, "chardev"), directory,
            qdict_get_str(line, "chardev")));
        if (g_str_equal(kind, "l1-node-link")) {
            g_string_append_printf(machine, ",%s=%" PRId64 "/%" PRId64 "=%s",
                                   qdict_get_str(line, "property"),
                                   controller,
                                   qdict_get_int(line, "transport"),
                                   qdict_get_str(line, "chardev"));
            g_ptr_array_add(paths, g_strdup_printf(
                "/machine/node%" PRId64 "/l1", qdict_get_int(line, "node")));
        } else {
            g_string_append_printf(machine, ",%s=%" PRId64 "=%s",
                                   qdict_get_str(line, "property"),
                                   controller, qdict_get_str(line, "chardev"));
        }
    }
    g_assert_cmpuint(paths->len, >, 0);
    append_stores(args, machine, files, o);
    g_ptr_array_add(args, g_strdup("-M"));
    g_ptr_array_add(args, g_strdup(machine->str));
    if (check_ioc3) {
        append_node_serial_args(args, o, ioc3_wanted);
    }
    append_cpu_memory(args, o, 0);
    g_ptr_array_add(args, g_strdup("-nodefaults"));
    g_ptr_array_add(args, g_strdup("-display"));
    g_ptr_array_add(args, g_strdup("none"));
    g_ptr_array_add(args, NULL);
    command = g_strjoinv(" ", (char **)args->pdata);
    qts = qtest_init(command);
    for (guint i = 0; i < paths->len; i++) {
        g_autoptr(QDict) reply = qtest_qmp(
            qts, "{'execute':'qom-get','arguments':"
            "{'path':%s,'property':'type'}}",
            (char *)g_ptr_array_index(paths, i));

        g_assert_cmpstr(qdict_get_str(reply, "return"), ==, "sgi-l1-link");
    }
    if (check_ioc3) {
        check_node_serial_lines(qts, o, ioc3_wanted);
    }
    qtest_quit(qts);
    for (guint i = 0; i < files->len; i++) {
        unlink(g_ptr_array_index(files, i));
    }
}

/* How many l1-signals lines @o has. */
static unsigned count_l1_signals(QDict *o)
{
    const QListEntry *e;
    unsigned count = 0;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(o, "serial-lines"), e) {
        QDict *line = qobject_to(QDict, qlist_entry_obj(e));

        count += g_str_equal(qdict_get_str(line, "kind"), "l1-signals");
    }
    return count;
}

/* How many serial ports on later nodes @o has. */
static unsigned count_node_serial_lines(QDict *o)
{
    const QListEntry *e;
    unsigned count = 0;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(o, "serial-lines"), e) {
        QDict *line = qobject_to(QDict, qlist_entry_obj(e));

        count += g_str_equal(qdict_get_str(line, "kind"), "second-port") &&
                 qdict_get_int(line, "node") > 0;
    }
    return count;
}

static char *qom_string(QTestState *qts, const char *path, const char *prop)
{
    g_autoptr(QDict) reply = qtest_qmp(
        qts, "{'execute':'qom-get','arguments':{'path':%s,'property':%s}}",
        path, prop);

    g_assert_true(qdict_haskey(reply, "return"));
    return g_strdup(qdict_get_str(reply, "return"));
}

/* The IO7 of the I-brick on @node: the I-bricks are in node order. */
static char *io7_path(QTestState *qts, int64_t node)
{
    for (unsigned int module = 0; module < 32; module++) {
        g_autofree char *path = g_strdup_printf("/machine/module%u/io7",
                                                module);
        g_autoptr(QDict) reply = qtest_qmp(
            qts, "{'execute':'qom-list','arguments':{'path':%s}}", path);

        if (qdict_haskey(reply, "return")) {
            return g_strdup_printf("/machine/module%" PRId64 "/io7",
                                   module + node);
        }
    }
    g_assert_not_reached();
}

/* The backend of the port that serial line @line of @o names. */
static char *line_backend(QTestState *qts, QDict *o, QDict *line)
{
    const char *name = qdict_get_str(line, "name");
    const char *machine = qdict_get_str(o, "machine");
    int64_t node = qdict_get_int(line, "node");
    bool record = g_str_has_suffix(name, "-record");
    g_autofree char *path = NULL, *property = NULL;

    if (g_str_equal(machine, "origin200") ||
        g_str_equal(machine, "origin300")) {
        path = g_strdup_printf("/machine/node%" PRId64 "/baseio/ioc3", node);
    } else if (g_str_equal(machine, "origin2000-rack") ||
               g_str_equal(machine, "onyx2-rack")) {
        /* A rack's standard sizes have four node boards in each module. */
        path = g_strdup_printf("/machine/module%" PRId64 "/m%" PRId64
                               "-io1/baseio/ioc3", node / 4, node / 4);
    } else if (g_str_has_prefix(name, "ioc4-serial-")) {
        path = g_str_equal(machine, "origin3200") ?
            g_strdup("/machine/io9-ixbrick-wc-d1-f0") :
            g_strdup_printf("/machine/io9-module%" PRId64 "-io9-d1-f0", node);
        property = g_strdup_printf("chardev%c",
                                   name[strlen("ioc4-serial-")] + 1);
        return qom_string(qts, path, property);
    } else {
        path = io7_path(qts, node);
    }
    property = g_strdup_printf("%s-%c", record ? "record" : "chardev",
                               name[strlen("ioc3-")]);
    return qom_string(qts, path, property);
}

static void append_node_serial_args(GPtrArray *args, QDict *o,
                                    GPtrArray *wanted)
{
    const char *by_position[6 * 32] = { NULL };
    int64_t last = 0;
    const QListEntry *e;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(o, "serial-lines"), e) {
        QDict *line = qobject_to(QDict, qlist_entry_obj(e));
        const char *kind = qdict_get_str(line, "kind");

        if (qdict_get_int(line, "node") < 1 || !qdict_haskey(line, "serial") ||
            (!g_str_equal(kind, "second-port") &&
             !g_str_equal(kind, "record"))) {
            continue;
        }
        g_assert_cmpint(qdict_get_int(line, "serial"), <,
                        G_N_ELEMENTS(by_position));
        by_position[qdict_get_int(line, "serial")] =
            qdict_get_str(line, "chardev");
        last = MAX(last, qdict_get_int(line, "serial"));
        g_ptr_array_add(wanted, line);
    }
    g_assert_cmpuint(wanted->len, >, 0);
    for (int64_t i = 0; i <= last; i++) {
        if (by_position[i]) {
            g_ptr_array_add(args, g_strdup("-chardev"));
            g_ptr_array_add(args, g_strdup_printf("null,id=%s",
                                                  by_position[i]));
            g_ptr_array_add(args, g_strdup("-serial"));
            g_ptr_array_add(args, g_strdup_printf("chardev:%s",
                                                  by_position[i]));
        } else {
            g_ptr_array_add(args, g_strdup("-serial"));
            g_ptr_array_add(args, g_strdup("null"));
        }
    }
}

static void check_node_serial_lines(QTestState *qts, QDict *o,
                                    GPtrArray *wanted)
{
    const QListEntry *e;

    for (guint i = 0; i < wanted->len; i++) {
        QDict *line = g_ptr_array_index(wanted, i);
        bool record = g_str_equal(qdict_get_str(line, "kind"), "record");
        g_autofree char *got = line_backend(qts, o, line);

        /* The record line's name is its port's name and "-record". */
        g_assert_true(g_str_has_suffix(qdict_get_str(line, "name"), "-record")
                      == record);
        g_assert_cmpstr(got, ==, qdict_get_str(line, "chardev"));
    }
    QLIST_FOREACH_ENTRY(qdict_get_qlist(o, "scsi-buses"), e) {
        QDict *adapter = qobject_to(QDict, qlist_entry_obj(e));
        g_autofree char *io7 = NULL;
        g_autofree char *card = NULL;
        g_autoptr(QDict) reply = NULL;
        const QListEntry *c;
        bool found = false;

        if (!qdict_haskey(adapter, "node")) {
            continue;
        }
        io7 = io7_path(qts, qdict_get_int(adapter, "node"));
        card = g_strdup_printf("%s/fibre-channel", io7);
        reply = qtest_qmp(qts, "{'execute':'qom-list','arguments':"
                          "{'path':%s}}", card);
        g_assert_true(qdict_haskey(reply, "return"));
        QLIST_FOREACH_ENTRY(qdict_get_qlist(reply, "return"), c) {
            found |= g_str_equal(qdict_get_str(
                qobject_to(QDict, qlist_entry_obj(c)), "name"),
                qdict_get_str(adapter, "bus"));
        }
        g_assert_true(found);
    }
}

/*
 * The later nodes' serial lines of a machine, backed as a launcher does: each
 * must reach its port, and an I-brick's SCSI adapter must be on its IOC3.
 */
static void test_node_serial_lines(const void *opaque)
{
    const Launch *l = opaque;
    QDict *o = l->configuration;
    g_autoptr(GPtrArray) args = g_ptr_array_new_with_free_func(g_free);
    g_autoptr(GPtrArray) files = g_ptr_array_new_with_free_func(g_free);
    g_autoptr(GPtrArray) wanted = g_ptr_array_new();
    g_autoptr(GString) machine = g_string_new(qdict_get_str(o, "options"));
    g_autofree char *command = NULL;
    QTestState *qts;

    append_stores(args, machine, files, o);
    g_ptr_array_add(args, g_strdup("-M"));
    g_ptr_array_add(args, g_strdup(machine->str));
    append_node_serial_args(args, o, wanted);
    append_cpu_memory(args, o, 0);
    for (const char *const *word = (const char *const[]) {
             "-nodefaults", "-display", "none", "-S", NULL };
         *word; word++) {
        g_ptr_array_add(args, g_strdup(*word));
    }
    g_ptr_array_add(args, NULL);
    command = g_strjoinv(" ", (char **)args->pdata);
    qts = qtest_init(command);
    check_node_serial_lines(qts, o, wanted);
    qtest_quit(qts);
    for (guint i = 0; i < files->len; i++) {
        unlink(g_ptr_array_index(files, i));
    }
}

static void run_launch(const void *opaque)
{
    const Launch *l = opaque;

    if (!sgi_skip_if_host_too_small(qdict_get_int(l->configuration, "nodes"))) {
        l->test(l);
    }
}

/* Representative machines for quick runs; thorough tests every one. */
static const char * const quick_ids[] = {
    "fuel.1",
    "indigo.1.r3000a-33-0m",
    "indigo.1.r4000-100-1m",
    "o2.1.r12000-400mhz-2mb",
    "o2.1.r5000-200mhz-1mb",
    "o2plus.1.r12000-400mhz-2mb",
    "octane.1",
    "octane2.2",
    "onyx2-deskside.1",
    "onyx2-rack.2-2-2-2",
    "onyx350.4.r16000-800mhz-8mb",
    "onyx4-g2.4",
    "origin200.2-2.r10000-180mhz-1mb",
    "origin200-gigachannel",
    "origin2000-deskside.1",
    "origin2000-rack.2-2-2-2",
    "origin300.2",
    "origin300-numalink-pci-expansion",
    "origin350.4.r16000-1000mhz-16mb",
    "tezro.4.r16000-700mhz-4mb",
    "onyx3000.4-4.r12000-400mhz-8mb",
    "onyx3400.4-4-4-4.r12000-400mhz-8mb",
    "origin3200-two-ibricks",
    "origin3400-two-partitions",
    "origin3900.4-4-4-4.r16000-700mhz-8mb",
};

static bool id_is_quick(const char *id)
{
    for (size_t i = 0; i < G_N_ELEMENTS(quick_ids); i++) {
        if (g_str_equal(id, quick_ids[i])) {
            return true;
        }
    }
    return false;
}

static void add_launch(const char *path, Launch *l,
                       void (*test)(const void *launch))
{
    l->test = test;
    qtest_add_data_func(path, l, run_launch);
}

int main(int argc, char **argv)
{
    g_autoptr(GHashTable) seen = g_hash_table_new(g_str_hash, g_str_equal);
    g_autoptr(GHashTable) piped = g_hash_table_new_full(
        g_str_hash, g_str_equal, g_free, NULL);
    g_autoptr(GHashTable) o2_mem_tested =
        g_hash_table_new(g_str_hash, g_str_equal);
    g_autoptr(GPtrArray) launches = g_ptr_array_new_with_free_func(g_free);
    const QListEntry *e;
    QTestState *qts;
    int result;

    g_test_init(&argc, &argv, NULL);
    directory = g_dir_make_tmp("sgi-catalogue-launch-XXXXXX", NULL);
    g_assert_nonnull(directory);

    qts = qtest_init("-M none");
    configurations = sgi_query_configurations(qts);
    qtest_quit(qts);

    /*
     * A pipe goes in once per machine and processor: what a pipe needs does
     * not change with the size.
     */
    QLIST_FOREACH_ENTRY(configurations, e) {
        QDict *o = qobject_to(QDict, qlist_entry_obj(e));
        const char *id = qdict_get_str(o, "id");
        g_autofree char *kind = g_strdup_printf("%s %s",
            qdict_get_str(o, "name"),
            qdict_get_str(qdict_get_qdict(o, "processor"), "id"));
        const char *type = qdict_get_str(o, "machine");
        QDict *graphics;
        bool is_o2;

        g_assert_true(g_hash_table_add(seen, (gpointer)id));
        if (sgi_launch_is_thorough_only(qdict_get_int(o, "smp")) ||
            (!g_test_slow() && !id_is_quick(id))) {
            continue;
        }
        is_o2 = g_str_has_prefix(type, "o2");
        Launch *base = g_new0(Launch, 1);
        g_autofree char *base_path = NULL;

        graphics = qdict_get_qdict(qdict_get_qdict(o, "configuration"),
                                   "graphics");
        base->configuration = o;
        base->pipe = graphics &&
                     g_hash_table_add(piped, g_steal_pointer(&kind));
        base->l2_links = count_l2_links(o) > 0;
        base->all_networks = qlist_size(qdict_get_qlist(o, "networks")) > 1;
        if (is_o2) {
            base->scsi_targets = true;
            base->board_card = true;
        }
        base_path = g_strdup_printf("/sgi-catalogue-launch/%s/%s", id,
                                    base->pipe ? "pipe" : "bare");
        g_ptr_array_add(launches, base);
        g_strdelimit(base_path + strlen("/sgi-catalogue-launch/"), ",=", '-');
        add_launch(base_path, base, test_launch);

        if (count_l1_signals(o)) {
            Launch *l = g_new0(Launch, 1);
            g_autofree char *path = g_strdup_printf(
                "/sgi-catalogue-launch/%s/l1-links", id);

            l->configuration = o;
            g_ptr_array_add(launches, l);
            g_strdelimit(path + strlen("/sgi-catalogue-launch/"), ",=",
                         '-');
            add_launch(path, l, test_l1_links);
        }
        /* Every memory size once per O2 machine type. */
        if (is_o2) {
            if (!g_hash_table_contains(o2_mem_tested, type)) {
                QDict *memory = qdict_get_qdict(o, "memory");
                QList *accepted = qdict_get_qlist(memory, "accepted-mib");
                int64_t def_mib = qdict_get_int(memory, "default-mib");
                int64_t min_mib = INT64_MAX, max_mib = 0;
                const QListEntry *m;

                g_hash_table_add(o2_mem_tested, (gpointer)type);
                QLIST_FOREACH_ENTRY(accepted, m) {
                    int64_t mib = 0;

                    g_assert_true(qnum_get_try_int(
                        qobject_to(QNum, qlist_entry_obj(m)), &mib));
                    if (mib != def_mib) {
                        min_mib = MIN(min_mib, mib);
                        max_mib = MAX(max_mib, mib);
                    }
                }
                QLIST_FOREACH_ENTRY(accepted, m) {
                    QNum *n = qobject_to(QNum, qlist_entry_obj(m));
                    int64_t mib = 0;
                    Launch *l;
                    g_autofree char *path = NULL;

                    g_assert_true(qnum_get_try_int(n, &mib));
                    if (mib == def_mib ||
                        (!g_test_slow() && mib != min_mib && mib != max_mib)) {
                        continue;
                    }
                    l = g_new0(Launch, 1);
                    path = g_strdup_printf("/sgi-catalogue-launch/%s/memory-%"
                                           PRId64, id, mib);
                    l->configuration = o;
                    l->memory_mib = mib;
                    g_ptr_array_add(launches, l);
                    g_strdelimit(path + strlen("/sgi-catalogue-launch/"), ",=",
                                 '-');
                    add_launch(path, l, test_launch);
                }
            }
        }
        if (count_node_serial_lines(o) && !count_l1_signals(o)) {
            Launch *l = g_new0(Launch, 1);
            g_autofree char *path = g_strdup_printf(
                "/sgi-catalogue-launch/%s/node-serial-lines", id);

            l->configuration = o;
            g_ptr_array_add(launches, l);
            g_strdelimit(path + strlen("/sgi-catalogue-launch/"), ",=",
                         '-');
            add_launch(path, l, test_node_serial_lines);
        }
    }
    for (size_t i = 0; i < G_N_ELEMENTS(quick_ids); i++) {
        g_assert_true(g_hash_table_contains(seen, quick_ids[i]));
    }

    result = g_test_run();
    qobject_unref(configurations);
    g_rmdir(directory);
    g_free(directory);
    return result;
}

/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Launch every offering query-sgi-machines lists, by its id, from its
 * catalogue data: machine-options, storage bindings, processor, CPU count
 * and memory.
 * The IP32 recipe supplies original synthetic ROM and identity inputs and
 * the selected CPU tuple. All launches use -nodefaults. A topology with
 * graphics slots is launched again with a pipe in its first slot and the
 * graphics record's machine-properties. Any other unadvertised required
 * input fails here, as does an unlisted SCSI adapter the machine builds.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "sgi-o2-product-fixture.h"
#include "sgi-test.h"
#include "sgi-l1-l2-stub.h"
#include "qobject/qdict.h"
#include "qobject/qlist.h"
#include "qobject/qnum.h"
#include "qobject/qstring.h"

static QDict *catalogue;
static char *directory;

typedef struct Launch {
    QDict *offering;
    /* With a pipe from the topology's graphics record. */
    bool pipe;
    /*
     * With a backend on every listed network, each by a -net nic naming
     * no model, rather than one on the default network only.
     */
    bool all_networks;
    /* Memory per node in MiB; 0 for the offering's default. */
    int64_t memory_mib;
    /* With a disk on every target of every listed SCSI bus. */
    bool scsi_targets;
    /* With the first card of each board slot, placed as the slot says. */
    bool board_card;
    /* With every listed l2-link backed by a listening L2Stub. */
    bool l2_links;
    void (*test)(const void *launch);
} Launch;

static QDict *topology_record(const char *name)
{
    const QListEntry *e;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(catalogue, "topologies"), e) {
        QDict *t = qobject_to(QDict, qlist_entry_obj(e));

        if (g_str_equal(qdict_get_str(t, "name"), name)) {
            return t;
        }
    }
    g_assert_not_reached();
}

/*
 * A zeroed file for storage item @name of @size bytes, numbered so that the
 * name stays short: an offering id grows with its node count, past 255 bytes.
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
 * The first slot of @graphics that exists at @nodes, and the -device for
 * its first family's first product, which takes every setting's default.
 */
static char *first_pipe(QDict *graphics, int64_t nodes)
{
    const QListEntry *e;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(graphics, "slots"), e) {
        QDict *slot = qobject_to(QDict, qlist_entry_obj(e));
        QDict *requires = qdict_get_qdict(slot, "requires");
        QDict *family = qobject_to(QDict, qlist_peek(
            qdict_get_qlist(slot, "families")));
        QDict *product = qobject_to(QDict, qlist_peek(
            qdict_get_qlist(family, "products")));
        GString *device;

        if (requires && qdict_haskey(requires, "min-nodes") &&
            qdict_get_int(requires, "min-nodes") > nodes) {
            continue;
        }
        device = g_string_new(qdict_get_str(family, "device"));
        append_properties(device, qdict_get_qlist(slot, "placement"));
        g_string_append_printf(device, ",product=%s",
                               qdict_get_str(product, "product"));
        return g_string_free(device, false);
    }
    return NULL;
}

/* A -device for each board slot's first product, placed as listed. */
static void append_board_cards(GPtrArray *args, QDict *topology)
{
    const QListEntry *e;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(topology, "board-slots"), e) {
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
 * A launcher attaches disks only to the SCSI buses the offering lists, so
 * each listed bus must exist, and a machine that builds a QLogic adapter
 * must list at least one. @out holds the QTREE reply, whose text escapes
 * each line end as \r\n.
 */
static void check_scsi_adapters(QDict *o, const char *machine,
                                const char *out)
{
    QList *adapters = qdict_get_qlist(o, "scsi-adapters");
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

/* A disk on every target the offering lists for each of its buses. */
static void append_scsi_targets(GPtrArray *args, QDict *o)
{
    const QListEntry *a, *t;
    unsigned int i = 0;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(o, "scsi-adapters"), a) {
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
 * Bind a user-mode backend to the offering's default network the way a
 * launcher does from the catalogue alone: a -net nic naming the entry's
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
 * Every onboard Ethernet the offering lists exists with the model it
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
 * The offering's processor part, CPU count and memory, as the catalogue
 * lists them; @memory_mib replaces the default per-node memory.
 */
static void append_cpu_memory(GPtrArray *args, QDict *o, int64_t memory_mib)
{
    int64_t nodes = qdict_get_int(o, "nodes");
    QDict *memory = qdict_get_qdict(o, "memory-per-node-mib");
    const char *part = qdict_get_str(o, "default-cpu-model");
    int64_t ram_mib;

    g_ptr_array_add(args, g_strdup("-cpu"));
    g_ptr_array_add(args, g_strdup(part));
    g_ptr_array_add(args, g_strdup("-smp"));
    g_ptr_array_add(args, g_strdup_printf("%" PRId64,
                                          qdict_get_int(o, "smp")));
    /*
     * From 16 GiB up (the Origin 3400 and 3800 offerings) a builder host
     * cannot back one plain -m reservation, so those launches map their
     * RAM unreserved.
     */
    ram_mib = (memory_mib ? memory_mib : qdict_get_int(memory, "default")) *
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

static unsigned offering_l1_links(QDict *o);

static void test_launch(const void *opaque)
{
    const Launch *l = opaque;
    QDict *o = l->offering;
    const char *topology = qdict_get_str(o, "topology");
    int64_t nodes = qdict_get_int(o, "nodes");
    QDict *graphics = qdict_get_qdict(topology_record(topology), "graphics");
    QDict *machine_properties = graphics ?
        qdict_get_qdict(graphics, "machine-properties") : NULL;
    /*
     * Every offering launches as the catalogue gives it, with no -cpu
     * properties: an IP53 runtime profile and the Origin 3900's Cx-brick
     * node board both fit their R16000s themselves.
     */
    bool ip32 = qdict_haskey(o, "launch-recipe") &&
                g_str_equal(qdict_get_str(o, "launch-recipe"), "ip32");
    /*
     * An Origin 2000 with a pipe needs a keyboard for its X server, which
     * only the BaseIO-G's MediaIO carries: the catalogue launch must
     * build it, whatever the catalogue's record says.
     */
    bool mediaio = l->pipe &&
                   g_str_equal(qdict_get_str(o, "product"), "origin2000");
    g_autoptr(GString) machine = g_string_new(
        qdict_get_str(o, "machine-options"));
    g_autoptr(GPtrArray) args = g_ptr_array_new_with_free_func(g_free);
    g_autoptr(GPtrArray) files = g_ptr_array_new_with_free_func(g_free);
    g_autoptr(GPtrArray) l2_stubs = g_ptr_array_new();
    g_autoptr(GPtrArray) l2_paths = g_ptr_array_new_with_free_func(g_free);
    g_autofree char *out = NULL, *err = NULL;
    const QListEntry *e;
    int status;
    O2ProductTest product = { 0 };

    if (ip32) {
        o2_product_prepare(&product);
        g_string_append(machine, strchr(product.machine, ','));
    }
    g_ptr_array_add(args, g_strdup(qtest_qemu_binary(NULL)));
    QLIST_FOREACH_ENTRY(qdict_get_qlist(o, "storage"), e) {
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
    }
    /* The Indigo's PROM is read-only, so no store holds it: -bios does. */
    if (g_strcmp0(qdict_get_try_str(o, "launch-recipe"), "ip20") == 0 ||
        g_strcmp0(qdict_get_try_str(o, "launch-recipe"), "ip12") == 0) {
        char *path = make_store("prom", qdict_get_int(
            qdict_get_qdict(o, "firmware"), "size"));

        g_ptr_array_add(args, g_strdup("-bios"));
        g_ptr_array_add(args, g_strdup(path));
        g_ptr_array_add(files, path);
    }
    if (l->pipe) {
        char *device = first_pipe(graphics, nodes);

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
        append_board_cards(args, topology_record(topology));
    }
    g_ptr_array_add(args, NULL);

    bool check_l1_behav = !l->memory_mib && offering_l1_links(o);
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
    if (ip32) {
        o2_product_cleanup(&product);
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

/* How many l2-link lines the offering lists. */
static unsigned offering_l2_links(QDict *o)
{
    const QListEntry *e;
    unsigned count = 0;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(o, "serial-lines"), e) {
        QDict *line = qobject_to(QDict, qlist_entry_obj(e));

        count += g_str_equal(qdict_get_str(line, "kind"), "l2-link");
    }
    return count;
}

static unsigned offering_node_ioc3_lines(QDict *o);
static void append_node_ioc3_args(GPtrArray *args, QDict *o,
                                  GPtrArray *wanted);
static void check_node_ioc3_lines(QTestState *qts, QDict *o,
                                  GPtrArray *wanted);

/*
 * The l1-node-link and l1-signals lines of an offering, applied as a
 * launcher does with the firmware setting on: every C-brick controller
 * the lines name is built as a link to a board, and no other. The
 * l1-board and l1-cable lines bind nothing and are not applied.
 */
static void test_l1_links(const void *opaque)
{
    const Launch *l = opaque;
    QDict *o = l->offering;
    bool check_ioc3 = offering_node_ioc3_lines(o) > 0;
    g_autoptr(GString) machine = g_string_new(
        qdict_get_str(o, "machine-options"));
    g_autoptr(GPtrArray) args = g_ptr_array_new_with_free_func(g_free);
    g_autoptr(GPtrArray) paths = g_ptr_array_new_with_free_func(g_free);
    g_autoptr(GPtrArray) ioc3_wanted = g_ptr_array_new();
    g_autofree char *command = NULL;
    g_autofree char *prom = make_store("prom", 1476264);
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
    g_ptr_array_add(args, g_strdup("-M"));
    g_ptr_array_add(args, g_strdup(machine->str));
    if (check_ioc3) {
        append_node_ioc3_args(args, o, ioc3_wanted);
    }
    append_cpu_memory(args, o, 0);
    g_ptr_array_add(args, g_strdup("-bios"));
    g_ptr_array_add(args, g_strdup(prom));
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
        check_node_ioc3_lines(qts, o, ioc3_wanted);
    }
    qtest_quit(qts);
    unlink(prom);
}

/* How many l1-signals lines the offering lists. */
static unsigned offering_l1_links(QDict *o)
{
    const QListEntry *e;
    unsigned count = 0;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(o, "serial-lines"), e) {
        QDict *line = qobject_to(QDict, qlist_entry_obj(e));

        count += g_str_equal(qdict_get_str(line, "kind"), "l1-signals");
    }
    return count;
}

/* How many second-node IOC3 port A lines the offering lists. */
static unsigned offering_node_ioc3_lines(QDict *o)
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

/* The module index of the IO7 I/O board whose host is @node, or -1. */
static int64_t io7_module_of_node(QDict *o, int64_t node)
{
    QDict *topology = topology_record(qdict_get_str(o, "topology"));
    QList *attachments = qdict_get_qlist(topology, "xio-attachments");
    const QListEntry *e;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(topology, "io-boards"), e) {
        QDict *board = qobject_to(QDict, qlist_entry_obj(e));
        QDict *attachment;
        const QListEntry *a = QTAILQ_FIRST(&attachments->head);

        if (!g_str_equal(qdict_get_str(board, "preset"), "io7") ||
            !qdict_haskey(board, "attachment")) {
            continue;
        }
        for (int64_t i = 0; i < qdict_get_int(board, "attachment"); i++) {
            a = QTAILQ_NEXT(a, next);
        }
        attachment = qobject_to(QDict, qlist_entry_obj(a));
        if (qdict_get_int(attachment, "node-index") == node) {
            return qdict_get_int(board, "module-index");
        }
    }
    return -1;
}

static char *qom_string(QTestState *qts, const char *path, const char *prop)
{
    g_autoptr(QDict) reply = qtest_qmp(
        qts, "{'execute':'qom-get','arguments':{'path':%s,'property':%s}}",
        path, prop);

    g_assert_true(qdict_haskey(reply, "return"));
    return g_strdup(qdict_get_str(reply, "return"));
}

static void append_node_ioc3_args(GPtrArray *args, QDict *o,
                                  GPtrArray *wanted)
{
    const char *by_position[32] = { NULL };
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
        g_assert_cmpint(qdict_get_int(line, "serial"), <, 32);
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

static void check_node_ioc3_lines(QTestState *qts, QDict *o,
                                  GPtrArray *wanted)
{
    const QListEntry *e;

    for (guint i = 0; i < wanted->len; i++) {
        QDict *line = g_ptr_array_index(wanted, i);
        bool record = g_str_equal(qdict_get_str(line, "kind"), "record");
        int64_t module = io7_module_of_node(o, qdict_get_int(line, "node"));
        g_autofree char *path = g_strdup_printf("/machine/module%" PRId64
                                                "/io7", module);
        g_autofree char *got = NULL;

        g_assert_cmpint(module, >=, 0);
        /* The record line's name is its port's name and "-record". */
        g_assert_true(g_str_has_suffix(qdict_get_str(line, "name"), "-record")
                      == record);
        got = qom_string(qts, path, record ? "record-a" : "chardev-a");
        g_assert_cmpstr(got, ==, qdict_get_str(line, "chardev"));
    }
    QLIST_FOREACH_ENTRY(qdict_get_qlist(o, "scsi-adapters"), e) {
        QDict *adapter = qobject_to(QDict, qlist_entry_obj(e));
        g_autofree char *card = NULL;
        g_autoptr(QDict) reply = NULL;
        const QListEntry *c;
        bool found = false;

        if (!qdict_haskey(adapter, "node")) {
            continue;
        }
        card = g_strdup_printf("/machine/module%" PRId64 "/io7/fibre-channel",
            io7_module_of_node(o, qdict_get_int(adapter, "node")));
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
 * The second-node IOC3 lines of an offering, backed as a launcher does: each
 * must reach its I-brick's IOC3, and each SCSI adapter must be on that bus.
 */
static void test_node_ioc3_lines(const void *opaque)
{
    const Launch *l = opaque;
    QDict *o = l->offering;
    g_autoptr(GPtrArray) args = g_ptr_array_new_with_free_func(g_free);
    g_autoptr(GPtrArray) wanted = g_ptr_array_new();
    g_autofree char *prom = make_store("prom", 1476264);
    g_autofree char *command = NULL;
    QTestState *qts;

    g_ptr_array_add(args, g_strdup("-M"));
    g_ptr_array_add(args, g_strdup(qdict_get_str(o, "machine-options")));
    append_node_ioc3_args(args, o, wanted);
    append_cpu_memory(args, o, 0);
    for (const char *const *word = (const char *const[]) {
             "-bios", prom, "-nodefaults", "-display", "none", "-S", NULL };
         *word; word++) {
        g_ptr_array_add(args, g_strdup(*word));
    }
    g_ptr_array_add(args, NULL);
    command = g_strjoinv(" ", (char **)args->pdata);
    qts = qtest_init(command);
    check_node_ioc3_lines(qts, o, wanted);
    qtest_quit(qts);
    unlink(prom);
}

/* Whether this binary builds @product, so a configured-out one is skipped. */
static bool machine_built(QTestState *qts, const char *product)
{
    g_autoptr(QDict) reply = qtest_qmp(qts, "{'execute':'query-machines'}");
    const QListEntry *e;

    QLIST_FOREACH_ENTRY(qdict_get_qlist(reply, "return"), e) {
        QDict *m = qobject_to(QDict, qlist_entry_obj(e));

        if (g_str_equal(qdict_get_str(m, "name"), product)) {
            return true;
        }
    }
    return false;
}

static void run_launch(const void *opaque)
{
    const Launch *l = opaque;

    if (!sgi_skip_if_host_too_small(qdict_get_int(l->offering, "nodes"))) {
        l->test(l);
    }
}

/* Representative offerings for quick runs; thorough tests every one. */
static const char * const quick_offerings[] = {
    "fuel.1",
    "indigo-r3000.1",
    "indigo-r4000.1",
    "o2.1",
    "o2.1.r5000-200mhz-1mb",
    "o2plus.1",
    "octane.1",
    "octane2.2",
    "onyx2-deskside.1",
    "onyx2-rack.2-2-2-2",
    "onyx350-ip53.4",
    "onyx4-g2.4",
    "origin200-dual.2-2.r10000-180mhz-1mb",
    "origin200-gigachannel.2.r10000-180mhz-1mb",
    "origin2000-deskside.1",
    "origin2000-rack.2-2-2-2",
    "origin300.2",
    "origin300-numalink-pci-expansion.2-2",
    "origin350-ip59.4",
    "tezro-ip53.4.r16000-700mhz-4mb",
    "onyx3000.4-4.r12000-400mhz-8mb",
    "onyx3400-ir.4-4-4-4",
    "origin3200-two-ibricks.4-4",
    "origin3400-two-partitions.4-4",
    "origin3900-ip53.4-4-4-4",
};

static bool offering_is_quick(const char *id)
{
    for (size_t i = 0; i < G_N_ELEMENTS(quick_offerings); i++) {
        if (g_str_equal(id, quick_offerings[i])) {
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
    g_autoptr(GHashTable) piped = g_hash_table_new(g_str_hash, g_str_equal);
    g_autoptr(GHashTable) o2_mem_tested =
        g_hash_table_new(g_str_hash, g_str_equal);
    g_autoptr(GPtrArray) launches = g_ptr_array_new_with_free_func(g_free);
    const QListEntry *e;
    QTestState *qts;
    QDict *reply;
    int result;

    g_test_init(&argc, &argv, NULL);
    directory = g_dir_make_tmp("sgi-catalogue-launch-XXXXXX", NULL);
    g_assert_nonnull(directory);

    qts = qtest_init("-M none");
    reply = qtest_qmp(qts, "{'execute':'query-sgi-machines'}");
    catalogue = qobject_ref(qdict_get_qdict(reply, "return"));
    qobject_unref(reply);

    /*
     * One launch per offering id. An id is unique, so the processor
     * options and populations that share a -M value each launch, and an
     * offering that needs more than its -M value to launch (the four
     * Origin 300 splits of two totals) cannot be missed. A pipe goes in
     * once per topology, on its first offering: what a pipe needs is the
     * topology's, not the population's.
     */
    QLIST_FOREACH_ENTRY(qdict_get_qlist(catalogue, "offerings"), e) {
        QDict *o = qobject_to(QDict, qlist_entry_obj(e));
        const char *id = qdict_get_str(o, "id");
        const char *topology = qdict_get_str(o, "topology");
        QDict *graphics;

        g_assert_false(g_hash_table_contains(seen, id));
        g_hash_table_add(seen, (gpointer)id);
        g_assert_nonnull(topology_record(topology));
        /*
         * Another target runs this offering, even where this binary has a
         * machine of the name (the Magnum).
         */
        if (!g_str_equal(qdict_get_str(o, "target"), "mips64") ||
            sgi_launch_is_thorough_only(qdict_get_int(o, "smp")) ||
            (!g_test_slow() && !offering_is_quick(id)) ||
            !machine_built(qts, qdict_get_str(o, "product"))) {
            continue;
        }
        bool is_o2 = g_str_has_prefix(qdict_get_str(o, "machine-options"),
                                      "o2");
        Launch *base = g_new0(Launch, 1);
        g_autofree char *base_path = NULL;

        graphics = qdict_get_qdict(topology_record(topology), "graphics");
        base->offering = o;
        if (graphics && !g_hash_table_contains(piped, topology)) {
            g_hash_table_add(piped, (gpointer)topology);
            base->pipe = true;
        }
        base->l2_links = offering_l2_links(o) > 0;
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

        if (offering_l1_links(o)) {
            Launch *l = g_new0(Launch, 1);
            g_autofree char *path = g_strdup_printf(
                "/sgi-catalogue-launch/%s/l1-links", id);

            l->offering = o;
            g_ptr_array_add(launches, l);
            g_strdelimit(path + strlen("/sgi-catalogue-launch/"), ",=",
                         '-');
            add_launch(path, l, test_l1_links);
        }
        /* Every memory size once per O2 product (o2 and o2plus). */
        if (is_o2) {
            const char *product = qdict_get_str(o, "product");

            if (!g_hash_table_contains(o2_mem_tested, product)) {
                QDict *memory = qdict_get_qdict(o, "memory-per-node-mib");
                QList *accepted = qdict_get_qlist(memory, "accepted");
                int64_t def_mib = qdict_get_int(memory, "default");
                int64_t min_mib = INT64_MAX, max_mib = 0;
                const QListEntry *m;

                g_hash_table_add(o2_mem_tested, (gpointer)product);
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
                    l->offering = o;
                    l->memory_mib = mib;
                    g_ptr_array_add(launches, l);
                    g_strdelimit(path + strlen("/sgi-catalogue-launch/"), ",=",
                                 '-');
                    add_launch(path, l, test_launch);
                }
            }
        }
        if (offering_node_ioc3_lines(o) && !offering_l1_links(o)) {
            Launch *l = g_new0(Launch, 1);
            g_autofree char *path = g_strdup_printf(
                "/sgi-catalogue-launch/%s/node-ioc3-lines", id);

            l->offering = o;
            g_ptr_array_add(launches, l);
            g_strdelimit(path + strlen("/sgi-catalogue-launch/"), ",=",
                         '-');
            add_launch(path, l, test_node_ioc3_lines);
        }
    }
    for (size_t i = 0; i < G_N_ELEMENTS(quick_offerings); i++) {
        g_assert_true(g_hash_table_contains(seen, quick_offerings[i]));
    }
    qtest_quit(qts);

    result = g_test_run();
    qobject_unref(catalogue);
    g_rmdir(directory);
    g_free(directory);
    return result;
}

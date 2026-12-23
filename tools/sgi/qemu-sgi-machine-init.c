/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * qemu-sgi-machine-init: create a new SGI machine's writable state.
 *
 * The machine description lists, for every topology, the writable
 * stores the machine attaches and the images their initial contents
 * are built from. This tool resolves a selection with the same
 * code the machine uses and builds those contents with the same code the
 * machine uses when it has no file, so a machine started on the result
 * sees what an unbacked one would.
 *
 * Copyright (c) 2026 James Braid
 */

#include "qemu/osdep.h"
#include <getopt.h>
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "qemu/cutils.h"
#include "qemu/help-texts.h"
#include "qemu/keyval.h"
#include "qemu/version.h"
#include "qobject/qdict.h"
#include "hw/mips/sgi/initial-flash.h"
#include "hw/mips/sgi/prom-image.h"
#include "hw/mips/sgi/sgi-machines.h"
#include "hw/misc/sgi-kona-flash.h"
#include "hw/mips/sgi/sn1-topology.h"
#include "hw/nvram/sgi-elsc-nvram.h"
#include "hw/rtc/m48t35-ip27.h"

#define CMD_NAME "qemu-sgi-machine-init"

/* Cleared by --skip-fsync. */
static bool sync_to_disk = true;

/* The images a new machine's storage reads, by their firmware name. */
typedef struct InitInputs {
    const char *boot_prom;
    const char *io_prom;
    SGIAltix350PromVariable *variables;
    size_t n_variables;
} InitInputs;

static void usage(FILE *out)
{
    fprintf(out,
            "Usage: " CMD_NAME " --machine OPTIONS [--boot-prom FILE]\n"
            "                           [--io-prom FILE]\n"
            "                           [--prom-variable NAME=VALUE]... "
            "[--skip-fsync] DIR\n"
            "       " CMD_NAME " --machine help\n"
            "       " CMD_NAME " --print-prom-variables FILE\n"
            "\n"
            "Create the directory DIR holding every writable store the SGI\n"
            "machine selected by OPTIONS attaches, one DIR/<name>.raw file\n"
            "per store, with the contents a new machine starts from.\n"
            "OPTIONS is what -M takes: a machine and any of topology=,\n"
            "nodes=, population= and processor=.\n"
            "\n"
            "  -M, --machine OPTIONS  the machine, or 'help' to list them\n"
            "  -b, --boot-prom FILE   the node boot PROM image\n"
            "  -i, --io-prom FILE     the BASEIO or GIGAchannel I/O PROM image\n"
            "  -e, --prom-variable NAME=VALUE\n"
            "                         set a PROM variable in an Altix 350 "
            "or O2 flash; repeatable\n"
            "      --skip-fsync       do not fsync the files or directories; "
            "for\n"
            "                         throwaway directories\n"
            "      --print-prom-variables FILE\n"
            "                         print the PROM variables of an O2 flash "
            "file, one NAME=VALUE per line\n"
            "  -h, --help             print this text\n"
            "  -V, --version          print the version\n");
}

static void usage_error(const char *fmt, ...) G_GNUC_PRINTF(1, 2);

static void usage_error(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    error_vreport(fmt, ap);
    va_end(ap);
    error_printf("Try '" CMD_NAME " --help' for more information.\n");
    exit(EXIT_FAILURE);
}

/* What --machine selects. */
typedef struct Selection {
    /* --machine as given, for messages. */
    const char *options;
    const SGITopology *described;
    /* The build record with the node boards the selection fits. */
    const SGIModelTopology *topology;
    const SGIProcessor *processor;
    const uint32List *cpus;
    uint32_t nodes;
} Selection;

static void list_machines(void)
{
    for (const SGITopologyEntry *t = sgi_topology_entries(); t->name; t++) {
        g_autofree char *options =
            g_strdup_printf("%s,topology=%s", t->machine, t->name);

        printf("%-56s %s\n", options,
               sgi_topology_describe(t->name)->description);
    }
}

static void append_populations(const Selection *s, unsigned int nodes,
                               Error **errp)
{
    const SGIPopulationList *p = s->processor->has_populations ?
        s->processor->populations : s->described->populations;

    error_append_hint(errp, "It takes");
    for (; p; p = p->next) {
        const uint32List *cpus = p->value->u.cpus_per_node;

        if (!nodes || QAPI_LIST_LENGTH(cpus) == nodes) {
            g_autofree char *text = sgi_population_text(cpus);

            error_append_hint(errp, " %s", text);
        }
    }
    error_append_hint(errp, "\n");
}

static bool resolve_population(Selection *s, QDict *args, Error **errp)
{
    const char *text = qdict_get_try_str(args, "population");
    const char *nodes_text = qdict_get_try_str(args, "nodes");
    unsigned int nodes = 0;

    if (nodes_text && (qemu_strtoui(nodes_text, NULL, 10, &nodes) < 0 ||
                       !nodes)) {
        error_setg(errp, "nodes must be a node board count, not '%s'",
                   nodes_text);
        return false;
    }
    if (text) {
        /* Kept: the selection lives as long as the program. */
        s->cpus = sgi_population_parse(text);
        if (!s->cpus || (nodes && QAPI_LIST_LENGTH(s->cpus) != nodes) ||
            !sgi_population_listed(s->described->populations, s->cpus) ||
            (s->processor->has_populations &&
             !sgi_population_listed(s->processor->populations, s->cpus))) {
            error_setg(errp, "topology '%s' takes no population '%s'",
                       s->described->name, text);
            append_populations(s, nodes, errp);
            return false;
        }
    } else {
        s->cpus = sgi_first_population(s->described, s->processor, nodes);
        if (!s->cpus) {
            error_setg(errp, "topology '%s' does not fit %u node board%s",
                       s->described->name, nodes, nodes == 1 ? "" : "s");
            return false;
        }
    }
    s->nodes = QAPI_LIST_LENGTH(s->cpus);
    return true;
}

/* Resolve @options, which -M would take, as the machine resolves them. */
static bool resolve_machine(Selection *s, const char *options, Error **errp)
{
    static const char *const known[] = {
        "type", "topology", "nodes", "population", "processor", NULL
    };
    g_autoptr(QDict) args = keyval_parse(options, "type", NULL, errp);
    const char *machine, *name, *processor;
    const SGIModelTopology *chassis;

    if (!args) {
        return false;
    }
    for (const QDictEntry *option = qdict_first(args); option;
         option = qdict_next(args, option)) {
        const char *key = qdict_entry_key(option);

        if (!g_strv_contains(known, key) || !qdict_get_try_str(args, key)) {
            error_setg(errp, "machine option '%s' selects no stores; give "
                       "only the machine, topology=, nodes=, population= or "
                       "processor=", key);
            return false;
        }
    }
    machine = qdict_get_try_str(args, "type");
    if (!machine) {
        error_setg(errp, "no machine named in '%s'", options);
        return false;
    }
    name = qdict_get_try_str(args, "topology");
    name = name ? name : sgi_model_default_topology(machine);
    chassis = name ? sgi_model_find_product_topology(machine, name) : NULL;
    if (!chassis) {
        g_autofree char *names = sgi_machine_topology_names(machine);

        if (!*names) {
            error_setg(errp, "unknown machine '%s'", machine);
        } else {
            error_setg(errp, "%s has no topology '%s'; it has %s", machine,
                       name ? name : "(none)", names);
        }
        return false;
    }
    s->options = options;
    s->described = sgi_topology_describe(name);
    processor = qdict_get_try_str(args, "processor");
    s->processor = sgi_topology_processor(s->described, processor);
    if (!s->processor) {
        error_setg(errp, "topology '%s' offers no processor '%s'", name,
                   processor);
        return false;
    }
    if (!resolve_population(s, args, errp)) {
        return false;
    }
    s->topology = sgi_model_resolve_population(chassis, s->nodes, errp);
    return s->topology;
}

/* The file supplied for the firmware @name, or NULL. */
static const char *input_path(const InitInputs *inputs, const char *name)
{
    if (g_str_equal(name, "boot-prom")) {
        return inputs->boot_prom;
    }
    if (g_str_equal(name, "io-prom")) {
        return inputs->io_prom;
    }
    return NULL;
}

/* The next store the selection fits, or NULL after the last. */
static const SGIStore *next_store(const Selection *s,
                                  const SGIStoreList **entry)
{
    while (*entry && (*entry)->value->min_nodes > s->nodes) {
        *entry = (*entry)->next;
    }
    if (*entry) {
        const SGIStore *item = (*entry)->value;

        *entry = (*entry)->next;
        return item;
    }
    return NULL;
}

/* The firmware @name, if one of the selection's stores starts from it. */
static const SGIFirmware *find_firmware(const Selection *s, const char *name)
{
    const SGIStoreList *entry = s->described->stores;
    const SGIStore *item;

    while ((item = next_store(s, &entry))) {
        if (g_str_equal(SGIStoreInitial_str(item->initial), name)) {
            const SGIFirmwareList *f = s->described->firmware;

            while (f && !g_str_equal(f->value->name, name)) {
                f = f->next;
            }
            return f ? f->value : NULL;
        }
    }
    return NULL;
}

/*
 * Refuse an image the machine does not read and a missing required one,
 * before anything is created.
 */
static bool check_inputs(const Selection *s, const InitInputs *inputs,
                         Error **errp)
{
    static const char *const names[] = { "boot-prom", "io-prom" };
    const SGIFirmware *boot = find_firmware(s, "boot-prom");
    bool o2 = boot && boot->kind == SGI_FIRMWARE_KIND_IP32_PROM;

    for (size_t i = 0; i < ARRAY_SIZE(names); i++) {
        const SGIFirmware *firmware = find_firmware(s, names[i]);
        const char *path = input_path(inputs, names[i]);

        if (path && !firmware) {
            error_setg(errp, "%s takes no --%s", s->options, names[i]);
            return false;
        }
        if (!path && firmware && firmware->required) {
            error_setg(errp, "%s requires --%s", s->options, names[i]);
            return false;
        }
    }
    if (inputs->n_variables && !o2 &&
        (!boot || boot->kind != SGI_FIRMWARE_KIND_SNPROM)) {
        error_setg(errp, "%s takes no --prom-variable", s->options);
        return false;
    }
    for (size_t i = 0; i < inputs->n_variables; i++) {
        if (!(o2 ? sgi_o2_prom_variable_check(&inputs->variables[i], errp)
                 : sgi_altix350_prom_variable_check(&inputs->variables[i],
                                                    errp))) {
            return false;
        }
    }
    return true;
}

/*
 * The IP27 configuration-block values the machine patches into node
 * flash built for @t: the product values from the topology's
 * ip27-firmware record, which the catalogue compiler requires on every
 * SN0 topology, and the processor values from @cpu, the part the
 * selection fits, as the machine takes them.
 */
static SGIIP27FlashValues ip27_flash_values(const SGIModelTopology *t,
                                            const SGIModelProcessor *cpu)
{
    const SGIModelIp27FirmwareConfig *firmware = t->ip27_firmware;

    g_assert(firmware);
    return (SGIIP27FlashValues) {
        .machine_type = firmware->machine_type,
        .read_cycles = firmware->flash_read_cycles,
        .write_cycles = firmware->flash_write_cycles,
        .cpu_mode_bits = cpu->mode_bits,
        .cpu_clock_hz = cpu->clock_hz,
    };
}

/*
 * A PROM read as the machine's -bios or rom-image is: the file's bytes,
 * exactly @expected of them, with no container to decode.
 */
static SGIPromImage *load_raw_input(const char *path, size_t expected,
                                    const char *holds, Error **errp)
{
    g_autofree char *contents = NULL;
    g_autoptr(GError) gerr = NULL;
    SGIPromImage *image;
    gsize length;

    if (!g_file_get_contents(path, &contents, &length, &gerr)) {
        error_setg(errp, "cannot read PROM image '%s': %s", path,
                   gerr->message);
        return NULL;
    }
    if (length != expected) {
        error_setg(errp, "PROM image '%s' is %zu bytes; %s exactly %zu", path,
                   (size_t)length, holds, expected);
        return NULL;
    }
    image = g_new0(SGIPromImage, 1);
    image->file = g_bytes_new_take(g_steal_pointer(&contents), length);
    image->payload = g_bytes_ref(image->file);
    return image;
}

/*
 * The decoded image for @input, sized for @item. The boot PROM fills a
 * whole IP27 or IP30 flash or half an IP35 flash (one of its two
 * positions). The I/O PROM is stored as supplied, container included, so
 * the whole file must fit.
 */
static SGIPromImage *load_input(const SGIFirmware *input, const char *path,
                                const SGIStore *item, Error **errp)
{
    g_autoptr(SGIPromImage) image = NULL;

    switch (input->kind) {
    case SGI_FIRMWARE_KIND_IP27_PROM:
    case SGI_FIRMWARE_KIND_IP30_PROM:
        return sgi_prom_image_load(path, item->size, errp);
    case SGI_FIRMWARE_KIND_IP35_PROM:
        return sgi_prom_image_load(path, item->size / SGI_IP35_FLASH_POSITIONS,
                                   errp);
    case SGI_FIRMWARE_KIND_IP32_PROM:
        return load_raw_input(path, item->size, "the flash holds", errp);
    case SGI_FIRMWARE_KIND_SNPROM:
        if (item->size != SGI_ALTIX350_FLASH_SIZE) {
            error_setg(errp, "%s is no %u-byte Altix 350 PROM flash",
                       item->name, SGI_ALTIX350_FLASH_SIZE);
            return NULL;
        }
        return load_raw_input(path, SGI_ALTIX350_FIRMWARE_SIZE,
                              "the firmware is", errp);
    case SGI_FIRMWARE_KIND_IO6_PROM:
        image = sgi_prom_image_load(path, item->size, errp);
        if (image && g_bytes_get_size(image->file) > item->size) {
            error_setg(errp, "I/O PROM image '%s' exceeds flash capacity "
                       "(%" PRIu64 " bytes)", path, item->size);
            return NULL;
        }
        return g_steal_pointer(&image);
    default:
        g_assert_not_reached();
    }
}

/*
 * The module whose controller NVRAM is the store @name, numbered as the
 * machine numbers its module<N>-nvram stores, or NULL.
 */
static const SGIModelModule *nvram_module(const SGIModelTopology *t,
                                          const char *name)
{
    const SGIModelModuleList *entry;

    for (entry = t->modules; entry; entry = entry->next) {
        g_autofree char *store = NULL;

        if (!sgi_model_module_has_nvram(t, entry->value)) {
            continue;
        }
        store = g_strdup_printf("module%u-nvram",
                                sgi_model_module_nvram_index(t, entry->value));
        if (g_str_equal(store, name)) {
            return entry->value;
        }
    }
    return NULL;
}

/* Mark the CPU slots node<N>'s population leaves empty, if the product asks. */
static void disable_empty_cpu_slots(const SGIStore *item, const Selection *s,
                                    uint8_t *buf)
{
    const SGIModelTopology *t = s->topology;
    const SGIModelNodeList *node = t->nodes;
    const uint32List *cpus = s->cpus;
    unsigned int index;
    int end = 0, matched;

    if (!t->ip35_firmware || !t->ip35_firmware->disable_empty_cpu_slots) {
        return;
    }
    /* The catalogue names a node's flash node<N>-flash. */
    matched = sscanf(item->name, "node%u-flash%n", &index, &end);
    g_assert(matched == 1 && end && !item->name[end]);
    for (; index; index--) {
        node = node ? node->next : NULL;
        cpus = cpus ? cpus->next : NULL;
    }
    g_assert(node && cpus);
    sgi_ip35_disable_empty_cpu_slots(
        buf, item->size, sn1_cpu_population_mask(node->value, cpus->value));
}

/*
 * Fill @buf with @item's initial contents for a machine created @now.
 * @cpu is the processor the selection fits and @ip35_mode_word the flash
 * configuration word that processor module carries.
 */
static void build_item(const SGIStore *item, const Selection *s,
                       const SGIFirmware *input, const SGIPromImage *image,
                       const SGIModelProcessor *cpu, uint32_t ip35_mode_word,
                       const InitInputs *inputs, const struct tm *now,
                       uint8_t *buf)
{
    const SGIModelTopology *t = s->topology;
    const uint8_t *data;
    size_t length;
    SGIIP27FlashValues values;

    switch (item->initial) {
    case SGI_STORE_INITIAL_ZERO:
        memset(buf, 0, item->size);
        return;
    case SGI_STORE_INITIAL_IP27_NVRAM:
        g_assert(item->size == M48T35_SIZE);
        m48t35_ip27_fresh_image(buf, now);
        return;
    case SGI_STORE_INITIAL_CONTROLLER_NVRAM: {
        const SGIModelModule *module = nvram_module(t, item->name);
        uint8_t config, module_number, clock;

        g_assert(module && item->size == SGI_ELSC_NVRAM_BYTES);
        sgi_model_module_nvram_seed(t, module, &config, &module_number,
                                    &clock);
        sgi_elsc_nvram_fresh_image(buf, config, module_number, clock);
        return;
    }
    case SGI_STORE_INITIAL_KONA_FLASH:
        g_assert(item->size == SGI_KONA_FLASH_SIZE);
        sgi_kona_flash_fresh_image(buf);
        return;
    case SGI_STORE_INITIAL_IO_PROM:
        data = g_bytes_get_data(image->file, &length);
        sgi_io6_initial_flash(buf, item->size, data, length);
        return;
    case SGI_STORE_INITIAL_BOOT_PROM:
        break;
    default:
        g_assert_not_reached();
    }

    data = g_bytes_get_data(image->payload, &length);
    switch (input->kind) {
    case SGI_FIRMWARE_KIND_IP27_PROM:
        values = ip27_flash_values(t, cpu);
        sgi_ip27_initial_flash(buf, item->size, &values, data, length);
        break;
    case SGI_FIRMWARE_KIND_IP35_PROM:
        sgi_ip35_initial_flash(buf, item->size, data, length);
        if (t->ip35_firmware) {
            SGIIP35FlashValues ip35 = {
                .machine_type = t->ip35_firmware->machine_type,
                .cpu_mode_word = ip35_mode_word,
                .cpu_clock_hz = cpu->clock_hz,
            };

            sgi_ip35_flash_configure(buf, &ip35);
        }
        disable_empty_cpu_slots(item, s, buf);
        break;
    case SGI_FIRMWARE_KIND_IP30_PROM:
        sgi_ip30_initial_flash(buf, item->size, data, length);
        break;
    case SGI_FIRMWARE_KIND_IP32_PROM:
        g_assert(length == item->size);
        memcpy(buf, data, length);
        if (inputs->n_variables) {
            sgi_o2_prom_env_set(buf, item->size, inputs->variables,
                                inputs->n_variables, &error_abort);
        }
        break;
    case SGI_FIRMWARE_KIND_SNPROM:
        sgi_altix350_initial_flash(buf, item->size, data, length,
                                   inputs->variables, inputs->n_variables,
                                   &error_abort);
        break;
    default:
        g_assert_not_reached();
    }
}

#ifdef _WIN32
/* Windows opens nothing inheritable by default; _O_NOINHERIT is the flag. */
#define STORE_OPEN_FLAGS (O_WRONLY | O_CREAT | O_EXCL | O_BINARY | \
                          _O_NOINHERIT)
#else
#define STORE_OPEN_FLAGS (O_WRONLY | O_CREAT | O_EXCL | O_BINARY | O_CLOEXEC)
#endif

/* Write @size bytes to the new file @name in @dir, then fsync it. */
static bool write_store(const char *dir, const char *name, const uint8_t *buf,
                        size_t size, Error **errp)
{
    g_autofree char *path = g_strdup_printf("%s/%s", dir, name);
    int fd = open(path, STORE_OPEN_FLAGS, 0666);

    if (fd < 0) {
        error_setg_errno(errp, errno, "cannot create '%s'", name);
        return false;
    }
    if (qemu_write_full(fd, buf, size) != size) {
        error_setg_errno(errp, errno, "cannot write '%s'", name);
        close(fd);
        return false;
    }
    if (sync_to_disk && fsync(fd) < 0) {
        error_setg_errno(errp, errno, "cannot flush '%s'", name);
        close(fd);
        return false;
    }
    if (close(fd) < 0) {
        error_setg_errno(errp, errno, "cannot close '%s'", name);
        return false;
    }
    return true;
}

static bool sync_directory(const char *path, Error **errp)
{
    if (!sync_to_disk) {
        return true;
    }
#ifdef _WIN32
    /*
     * Windows cannot open a directory as a file descriptor, and NTFS
     * journals the metadata of the renames and creations made here, so
     * there is nothing to flush.
     */
    return true;
#else
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    int ret;

    if (fd < 0) {
        error_setg_errno(errp, errno, "cannot open '%s'", path);
        return false;
    }
    ret = fsync(fd);
    close(fd);
    if (ret < 0) {
        error_setg_errno(errp, errno, "cannot flush '%s'", path);
        return false;
    }
    return true;
#endif
}

/*
 * Move the finished @tmp to @dir without replacing anything there. Where
 * the kernel and filesystem can say so atomically they do; elsewhere the
 * caller's earlier check that @dir does not exist is all there is.
 */
static bool publish_directory(const char *tmp, const char *dir, Error **errp)
{
#ifdef _WIN32
    /* Without MOVEFILE_REPLACE_EXISTING the move fails on an existing @dir. */
    g_autofree wchar_t *wtmp = g_utf8_to_utf16(tmp, -1, NULL, NULL, NULL);
    g_autofree wchar_t *wdir = g_utf8_to_utf16(dir, -1, NULL, NULL, NULL);

    if (!wtmp || !wdir) {
        error_setg(errp, "cannot create '%s': invalid name", dir);
        return false;
    }
    if (!MoveFileExW(wtmp, wdir, 0)) {
        DWORD err = GetLastError();

        if (err == ERROR_ALREADY_EXISTS || err == ERROR_FILE_EXISTS) {
            error_setg(errp, "'%s' already exists", dir);
        } else {
            error_setg_win32(errp, err, "cannot create '%s'", dir);
        }
        return false;
    }
    return true;
#else
#ifdef RENAME_NOREPLACE
    if (renameat2(AT_FDCWD, tmp, AT_FDCWD, dir, RENAME_NOREPLACE) == 0) {
        return true;
    }
    if (errno != EINVAL && errno != ENOSYS) {
        error_setg_errno(errp, errno, "cannot create '%s'", dir);
        return false;
    }
#endif
    if (access(dir, F_OK) == 0 || errno != ENOENT) {
        error_setg(errp, "'%s' already exists", dir);
        return false;
    }
    if (rename(tmp, dir) < 0) {
        error_setg_errno(errp, errno, "cannot create '%s'", dir);
        return false;
    }
    return true;
#endif
}

/*
 * Refuse anything already at @dir, a dangling symbolic link included. On
 * Windows g_lstat sees a reparse point as the entry it is.
 */
static bool check_absent(const char *dir, Error **errp)
{
    GStatBuf st;

    if (g_lstat(dir, &st) == 0) {
        error_setg(errp, "'%s' already exists", dir);
        return false;
    }
    if (errno != ENOENT) {
        error_setg_errno(errp, errno, "cannot check '%s'", dir);
        return false;
    }
    return true;
}

/*
 * Build every store @s fits into a private directory
 * beside @dir, then rename it to @dir, so a failure leaves nothing at
 * @dir and nothing beside it.
 */
static bool create_machine(const Selection *s, const InitInputs *inputs,
                           const char *dir, Error **errp)
{
    g_autoptr(GHashTable) images = g_hash_table_new_full(
        g_str_hash, g_str_equal, NULL,
        (GDestroyNotify)sgi_prom_image_free);
    g_autofree char *parent = NULL;
    g_autofree char *base = NULL;
    g_autofree char *tmp = NULL;
    const SGIStoreList *entry;
    const SGIStore *item;
    const SGIModelTopology *t = s->topology;
    const SGIModelProcessor *cpu;
    bool published = false, ok = false;
    uint32_t ip35_mode_word = 0;
    time_t seconds = time(NULL);
    struct tm now;
    Error *sync_err = NULL;

    cpu = t->nodes->value->cpu_slots->value->assembly;
    if (t->ip35_firmware) {
        ip35_mode_word = t->ip35_firmware->cpu_mode_word;
    }
    if (t->processor_options) {
        const SGIModelProcessorOption *option =
            sgi_model_find_processor_option(t, s->processor->id, errp);

        if (!option) {
            return false;
        }
        cpu = option->assembly;
        /* A module whose word differs from the topology's carries its own. */
        if (option->has_firmware_word) {
            ip35_mode_word = option->firmware_word;
        }
    }
    if (!check_absent(dir, errp)) {
        return false;
    }
    parent = g_path_get_dirname(dir);
    base = g_path_get_basename(dir);

    /* Read every image first: a bad one should not get as far as a file. */
    entry = s->described->stores;
    while ((item = next_store(s, &entry))) {
        const char *name = SGIStoreInitial_str(item->initial);
        const SGIFirmware *input;
        SGIPromImage *image;

        g_assert(!strchr(item->name, '/'));
        if (item->initial == SGI_STORE_INITIAL_CONTROLLER_NVRAM &&
            (!nvram_module(t, item->name) ||
             item->size != SGI_ELSC_NVRAM_BYTES)) {
            error_setg(errp, "%s lists %s, which is no %u-byte module "
                       "controller NVRAM", s->options,
                       item->name, SGI_ELSC_NVRAM_BYTES);
            return false;
        }
        if (item->initial == SGI_STORE_INITIAL_KONA_FLASH &&
            item->size != SGI_KONA_FLASH_SIZE) {
            error_setg(errp, "%s lists %s, which is no %u-byte pipe flash",
                       s->options, item->name,
                       SGI_KONA_FLASH_SIZE);
            return false;
        }
        if ((item->initial != SGI_STORE_INITIAL_BOOT_PROM &&
             item->initial != SGI_STORE_INITIAL_IO_PROM) ||
            g_hash_table_contains(images, name)) {
            continue;
        }
        input = find_firmware(s, name);
        image = load_input(input, input_path(inputs, name), item, errp);
        if (!image) {
            return false;
        }
        g_hash_table_insert(images, (gpointer)name, image);
        /* Refuse variables the record cannot hold before a file is made. */
        if (input->kind == SGI_FIRMWARE_KIND_IP32_PROM &&
            inputs->n_variables) {
            g_autofree uint8_t *probe = g_memdup2(
                g_bytes_get_data(image->payload, NULL), item->size);

            if (!sgi_o2_prom_env_set(probe, item->size, inputs->variables,
                                     inputs->n_variables, errp)) {
                return false;
            }
        }
        /*
         * A Bedrock machine takes only a payload of exactly its node's
         * PROM size as -bios; build no flash it could not have built.
         */
        if (input->kind == SGI_FIRMWARE_KIND_IP35_PROM &&
            g_bytes_get_size(image->payload) != t->nodes->value->flash->size) {
            error_setg(errp, "boot PROM '%s' decodes to %zu bytes; %s needs "
                       "exactly %" PRIu64, input_path(inputs, name),
                       g_bytes_get_size(image->payload),
                       s->options,
                       t->nodes->value->flash->size);
            return false;
        }
    }

    /* The date an unbacked Timekeeper takes under the default -rtc. */
    gmtime_r(&seconds, &now);

    tmp = g_strdup_printf("%s/.%s.XXXXXX", parent, base);
    if (!g_mkdtemp(tmp)) {
        error_setg_errno(errp, errno, "cannot create a directory beside "
                         "'%s'", dir);
        return false;
    }

    entry = s->described->stores;
    while ((item = next_store(s, &entry))) {
        const char *initial = SGIStoreInitial_str(item->initial);
        g_autofree uint8_t *buf = g_malloc(item->size);
        g_autofree char *file = g_strdup_printf("%s.raw", item->name);

        build_item(item, s, find_firmware(s, initial),
                   g_hash_table_lookup(images, initial), cpu, ip35_mode_word,
                   inputs, &now, buf);
        if (!write_store(tmp, file, buf, item->size, errp)) {
            error_prepend(errp, "%s: ", tmp);
            goto out;
        }
    }
    if (!sync_directory(tmp, errp) || !publish_directory(tmp, dir, errp)) {
        goto out;
    }
    published = true;
    ok = true;
    /*
     * DIR is complete and in place. A failed flush of its parent only
     * weakens how durable the rename is, and a retry would find DIR
     * already there, so it is reported but does not fail the run.
     */
    if (!sync_directory(parent, &sync_err)) {
        error_prepend(&sync_err, "created '%s', but ", dir);
        warn_report_err(sync_err);
    }

out:
    if (!published) {
        /* Take back every file this run created, and the directory. */
        entry = s->described->stores;
        while ((item = next_store(s, &entry))) {
            g_autofree char *file =
                g_strdup_printf("%s/%s.raw", tmp, item->name);

            unlink(file);
        }
        rmdir(tmp);
    }
    return ok;
}

/* Print the PROM variables of the O2 flash file @path. */
static bool print_prom_variables(const char *path, Error **errp)
{
    g_autofree char *contents = NULL;
    g_autoptr(GPtrArray) vars = NULL;
    g_autoptr(GError) gerr = NULL;
    gsize length;

    if (!g_file_get_contents(path, &contents, &length, &gerr)) {
        error_setg(errp, "cannot read '%s': %s", path, gerr->message);
        return false;
    }
    vars = sgi_o2_prom_env_get((uint8_t *)contents, length, errp);
    if (!vars) {
        error_prepend(errp, "'%s': ", path);
        return false;
    }
    for (guint i = 0; i < vars->len; i++) {
        printf("%s\n", (const char *)g_ptr_array_index(vars, i));
    }
    return true;
}

int main(int argc, char **argv)
{
    static const struct option long_options[] = {
        { "machine", required_argument, NULL, 'M' },
        { "boot-prom", required_argument, NULL, 'b' },
        { "io-prom", required_argument, NULL, 'i' },
        { "prom-variable", required_argument, NULL, 'e' },
        { "skip-fsync", no_argument, NULL, 'n' },
        { "print-prom-variables", required_argument, NULL, 'r' },
        { "help", no_argument, NULL, 'h' },
        { "version", no_argument, NULL, 'V' },
        { NULL, 0, NULL, 0 },
    };
    InitInputs inputs = { 0 };
    Selection selection = { 0 };
    const char *machine = NULL;
    const char *print_file = NULL;
    g_autofree char *dir = NULL;
    Error *err = NULL;
    int c;

    error_init(argv[0]);
    while ((c = getopt_long(argc, argv, "+M:b:i:e:hV", long_options,
                            NULL)) != -1) {
        switch (c) {
        case 'M':
            machine = optarg;
            break;
        case 'b':
            inputs.boot_prom = optarg;
            break;
        case 'i':
            inputs.io_prom = optarg;
            break;
        case 'e': {
            const char *equals = strchr(optarg, '=');

            if (!equals) {
                usage_error("--prom-variable takes NAME=VALUE, not '%s'",
                            optarg);
            }
            inputs.variables = g_renew(SGIAltix350PromVariable,
                                       inputs.variables,
                                       inputs.n_variables + 1);
            inputs.variables[inputs.n_variables++] =
                (SGIAltix350PromVariable) {
                    .name = g_strndup(optarg, equals - optarg),
                    .value = g_strdup(equals + 1),
                };
            break;
        }
        case 'n':
            sync_to_disk = false;
            break;
        case 'r':
            print_file = optarg;
            break;
        case 'h':
            usage(stdout);
            return EXIT_SUCCESS;
        case 'V':
            printf(CMD_NAME " version " QEMU_FULL_VERSION "\n"
                   QEMU_COPYRIGHT "\n");
            return EXIT_SUCCESS;
        default:
            error_printf("Try '" CMD_NAME " --help' for more "
                         "information.\n");
            return EXIT_FAILURE;
        }
    }

    if (print_file) {
        if (machine || optind != argc || inputs.boot_prom || inputs.io_prom ||
            inputs.n_variables) {
            usage_error("--print-prom-variables takes no other arguments");
        }
        if (!print_prom_variables(print_file, &err)) {
            error_report_err(err);
            return EXIT_FAILURE;
        }
        return EXIT_SUCCESS;
    }
    if (!machine) {
        usage_error("--machine is required");
    }
    if (g_str_equal(machine, "help")) {
        if (optind != argc || inputs.boot_prom || inputs.io_prom ||
            inputs.n_variables) {
            usage_error("--machine help takes no other arguments");
        }
        list_machines();
        return EXIT_SUCCESS;
    }
    if (optind == argc) {
        usage_error("no directory named");
    }
    if (argc - optind > 1) {
        usage_error("unexpected argument '%s'", argv[optind + 1]);
    }

    dir = g_strdup(argv[optind]);
    /*
     * "new/" names the directory new, not a place inside it; on Windows
     * so does "new\" with its own separator.
     */
    while (strlen(dir) > 1 && G_IS_DIR_SEPARATOR(dir[strlen(dir) - 1])) {
        dir[strlen(dir) - 1] = '\0';
    }

    if (!resolve_machine(&selection, machine, &err) ||
        !check_inputs(&selection, &inputs, &err) ||
        !create_machine(&selection, &inputs, dir, &err)) {
        error_report_err(err);
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}

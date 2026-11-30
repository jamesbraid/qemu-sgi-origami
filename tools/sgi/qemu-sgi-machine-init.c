/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * qemu-sgi-machine-init: create a new SGI machine's writable state.
 *
 * The compiled machine catalogue lists, for every -M selection, the
 * writable stores the machine attaches and the images their initial
 * contents are built from. This tool resolves a selection with the same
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
#include "qemu/version.h"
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

/* The images a new machine's storage reads, by their init-inputs name. */
typedef struct InitInputs {
    const char *boot_prom;
    const char *io_prom;
    SGIAltix350PromVariable *variables;
    size_t n_variables;
} InitInputs;

static void usage(FILE *out)
{
    fprintf(out,
            "Usage: " CMD_NAME " --machine OPTIONS [--population SPLIT]\n"
            "                           [--boot-prom FILE] [--io-prom FILE]\n"
            "                           [--prom-variable NAME=VALUE]... "
            "[--skip-fsync] DIR\n"
            "       " CMD_NAME " --machine help\n"
            "       " CMD_NAME " --print-prom-variables FILE\n"
            "\n"
            "Create the directory DIR holding every writable store the SGI\n"
            "machine selected by OPTIONS attaches, one DIR/<name>.raw file\n"
            "per store, with the contents a new machine starts from.\n"
            "OPTIONS is one of the -M values '--machine help' lists.\n"
            "\n"
            "  -M, --machine OPTIONS  the machine selection, or 'help'\n"
            "  -p, --population SPLIT the processors on each node, in node\n"
            "                         order, colon-separated (\"4:2\");\n"
            "                         default the selection's first\n"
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

/* Every selection the catalogue lists, once each. */
static void list_machines(void)
{
    g_autoptr(GHashTable) seen = g_hash_table_new(g_str_hash, g_str_equal);
    const SGIModelOfferingList *entry;

    for (entry = sgi_machines()->offerings; entry; entry = entry->next) {
        const SGIModelOffering *offering = entry->value;

        if (g_hash_table_add(seen, offering->machine_options)) {
            printf("%-56s %s\n", offering->machine_options,
                   offering->display_name);
        }
    }
}

/*
 * The offering @options selects. It is resolved as the machine resolves
 * -M, then held to the catalogue's own spelling of it: a launcher stores
 * that string beside the files, so one machine has one name.
 */
static const SGIModelOffering *resolve_machine(const char *options,
                                               Error **errp)
{
    const SGIModelOffering *offering =
        sgi_model_resolve_options(sgi_machines(), options, errp);

    if (!offering) {
        return NULL;
    }
    if (!g_str_equal(options, offering->machine_options)) {
        error_setg(errp, "'%s' is not a listed machine", options);
        error_append_hint(errp, "It selects '%s'; '--machine help' lists "
                          "every machine.\n", offering->machine_options);
        return NULL;
    }
    return offering;
}

/* Parse a plain decimal count: no sign, no leading zero, no trailing text. */
static bool parse_count(const char *text, unsigned int *count)
{
    return g_ascii_isdigit(text[0]) && (text[0] != '0' || !text[1]) &&
           qemu_strtoui(text, NULL, 10, count) == 0;
}

/* Whether @offering fits exactly the per-node processor counts @split. */
static bool population_matches(const SGIModelOffering *offering,
                               char **split)
{
    const uint32List *entry = offering->cpus_per_node;
    unsigned int count;

    for (; *split; split++, entry = entry->next) {
        if (!entry || !parse_count(*split, &count) || count != entry->value) {
            return false;
        }
    }
    return !entry;
}

/*
 * The offering that fits @text ("4:2") among those of @first's product,
 * topology, node count and processor. -M names only the first population
 * of that row; the others carry a population= option of their own, which
 * @text must then agree with.
 */
static const SGIModelOffering *resolve_population(
    const SGIModelOffering *first, const char *text, Error **errp)
{
    g_auto(GStrv) split = g_strsplit(text, ":", -1);
    g_autoptr(GString) offered = g_string_new(NULL);
    const SGIModelOfferingList *entry;

    for (entry = sgi_machines()->offerings; entry; entry = entry->next) {
        const SGIModelOffering *offering = entry->value;
        const uint32List *count;

        if (!g_str_equal(offering->product, first->product) ||
            !g_str_equal(offering->topology, first->topology) ||
            offering->nodes != first->nodes ||
            !g_str_equal(offering->processor->id, first->processor->id)) {
            continue;
        }
        if (population_matches(offering, split)) {
            if (offering != first && strstr(first->machine_options,
                                            ",population=")) {
                error_setg(errp, "%s names a population, not '%s'",
                           first->machine_options, text);
                return NULL;
            }
            return offering;
        }
        g_string_append(offered, offered->len ? ", " : "");
        for (count = offering->cpus_per_node; count; count = count->next) {
            g_string_append_printf(offered, "%" PRIu32 "%s", count->value,
                                   count->next ? ":" : "");
        }
    }
    error_setg(errp, "%s has no population '%s'", first->machine_options,
               text);
    error_append_hint(errp, "It offers %s.\n", offered->str);
    return NULL;
}

/* The file supplied for the init input @name, or NULL. */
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

static const SGIModelInitInput *find_input(const SGIModelOffering *offering,
                                           const char *name)
{
    const SGIModelInitInputList *entry;

    for (entry = offering->init_inputs; entry; entry = entry->next) {
        if (g_str_equal(entry->value->name, name)) {
            return entry->value;
        }
    }
    return NULL;
}

/*
 * Refuse an image the machine does not read and a missing required one,
 * before anything is created.
 */
static bool check_inputs(const SGIModelOffering *offering,
                         const InitInputs *inputs, Error **errp)
{
    static const char *const names[] = { "boot-prom", "io-prom" };
    const SGIModelInitInputList *entry;
    size_t i;

    for (i = 0; i < ARRAY_SIZE(names); i++) {
        if (input_path(inputs, names[i]) && !find_input(offering, names[i])) {
            error_setg(errp, "%s takes no --%s", offering->machine_options,
                       names[i]);
            return false;
        }
    }
    if (inputs->n_variables) {
        const SGIModelInitInput *boot = find_input(offering, "boot-prom");
        bool o2 = boot && boot->kind == SGI_MODEL_INIT_INPUT_KIND_IP32_PROM;

        if (!o2 && (!boot ||
                    boot->kind != SGI_MODEL_INIT_INPUT_KIND_ALTIX350_PROM)) {
            error_setg(errp, "%s takes no --prom-variable",
                       offering->machine_options);
            return false;
        }
        for (i = 0; i < inputs->n_variables; i++) {
            if (!(o2 ? sgi_o2_prom_variable_check(&inputs->variables[i], errp)
                     : sgi_altix350_prom_variable_check(&inputs->variables[i],
                                                        errp))) {
                return false;
            }
        }
    }
    for (entry = offering->init_inputs; entry; entry = entry->next) {
        const SGIModelInitInput *input = entry->value;
        bool known = false;

        for (i = 0; i < ARRAY_SIZE(names); i++) {
            known |= g_str_equal(input->name, names[i]);
        }
        if (!known) {
            error_setg(errp, "%s needs init input '%s', which this tool "
                       "does not know", offering->machine_options,
                       input->name);
            return false;
        }
        if (input->required && !input_path(inputs, input->name)) {
            error_setg(errp, "%s requires --%s", offering->machine_options,
                       input->name);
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
 * offering fits, as the machine takes them.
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
static SGIPromImage *load_input(const SGIModelInitInput *input,
                                const char *path,
                                const SGIModelStorageItem *item, Error **errp)
{
    g_autoptr(SGIPromImage) image = NULL;

    switch (input->kind) {
    case SGI_MODEL_INIT_INPUT_KIND_IP27_PROM:
    case SGI_MODEL_INIT_INPUT_KIND_IP30_PROM:
        return sgi_prom_image_load(path, item->size, errp);
    case SGI_MODEL_INIT_INPUT_KIND_IP35_PROM:
        return sgi_prom_image_load(path, item->size / SGI_IP35_FLASH_POSITIONS,
                                   errp);
    case SGI_MODEL_INIT_INPUT_KIND_IP32_PROM:
        return load_raw_input(path, item->size, "the flash holds", errp);
    case SGI_MODEL_INIT_INPUT_KIND_ALTIX350_PROM:
        if (item->size != SGI_ALTIX350_FLASH_SIZE) {
            error_setg(errp, "%s is no %u-byte Altix 350 PROM flash",
                       item->name, SGI_ALTIX350_FLASH_SIZE);
            return NULL;
        }
        return load_raw_input(path, SGI_ALTIX350_FIRMWARE_SIZE,
                              "the firmware is", errp);
    case SGI_MODEL_INIT_INPUT_KIND_IO6_PROM:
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
static void disable_empty_cpu_slots(const SGIModelStorageItem *item,
                                    const SGIModelOffering *offering,
                                    const SGIModelTopology *t, uint8_t *buf)
{
    const SGIModelNodeList *node = t->nodes;
    const uint32List *cpus = offering->cpus_per_node;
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
 * @cpu is the processor the offering fits and @ip35_mode_word the flash
 * configuration word that processor module carries.
 */
static void build_item(const SGIModelStorageItem *item,
                       const SGIModelOffering *offering,
                       const SGIModelInitInput *input,
                       const SGIPromImage *image, const SGIModelTopology *t,
                       const SGIModelProcessor *cpu, uint32_t ip35_mode_word,
                       const InitInputs *inputs, const struct tm *now,
                       uint8_t *buf)
{
    const uint8_t *data;
    size_t length;
    SGIIP27FlashValues values;

    switch (item->initial) {
    case SGI_MODEL_STORAGE_INITIAL_ZERO:
        memset(buf, 0, item->size);
        return;
    case SGI_MODEL_STORAGE_INITIAL_IP27_NVRAM:
        g_assert(item->size == M48T35_SIZE);
        m48t35_ip27_fresh_image(buf, now);
        return;
    case SGI_MODEL_STORAGE_INITIAL_CONTROLLER_NVRAM: {
        const SGIModelModule *module = nvram_module(t, item->name);
        uint8_t config, module_number, clock;

        g_assert(module && item->size == SGI_ELSC_NVRAM_BYTES);
        sgi_model_module_nvram_seed(t, module, &config, &module_number,
                                    &clock);
        sgi_elsc_nvram_fresh_image(buf, config, module_number, clock);
        return;
    }
    case SGI_MODEL_STORAGE_INITIAL_KONA_FLASH:
        g_assert(item->size == SGI_KONA_FLASH_SIZE);
        sgi_kona_flash_fresh_image(buf);
        return;
    case SGI_MODEL_STORAGE_INITIAL_IO_PROM:
        data = g_bytes_get_data(image->file, &length);
        sgi_io6_initial_flash(buf, item->size, data, length);
        return;
    case SGI_MODEL_STORAGE_INITIAL_BOOT_PROM:
        break;
    default:
        g_assert_not_reached();
    }

    data = g_bytes_get_data(image->payload, &length);
    switch (input->kind) {
    case SGI_MODEL_INIT_INPUT_KIND_IP27_PROM:
        values = ip27_flash_values(t, cpu);
        sgi_ip27_initial_flash(buf, item->size, &values, data, length);
        break;
    case SGI_MODEL_INIT_INPUT_KIND_IP35_PROM:
        sgi_ip35_initial_flash(buf, item->size, data, length);
        if (t->ip35_firmware) {
            SGIIP35FlashValues ip35 = {
                .machine_type = t->ip35_firmware->machine_type,
                .cpu_mode_word = ip35_mode_word,
                .cpu_clock_hz = cpu->clock_hz,
            };

            sgi_ip35_flash_configure(buf, &ip35);
        }
        disable_empty_cpu_slots(item, offering, t, buf);
        break;
    case SGI_MODEL_INIT_INPUT_KIND_IP30_PROM:
        sgi_ip30_initial_flash(buf, item->size, data, length);
        break;
    case SGI_MODEL_INIT_INPUT_KIND_IP32_PROM:
        g_assert(length == item->size);
        memcpy(buf, data, length);
        if (inputs->n_variables) {
            sgi_o2_prom_env_set(buf, item->size, inputs->variables,
                                inputs->n_variables, &error_abort);
        }
        break;
    case SGI_MODEL_INIT_INPUT_KIND_ALTIX350_PROM:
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
 * Build every storage item @offering lists into a private directory
 * beside @dir, then rename it to @dir, so a failure leaves nothing at
 * @dir and nothing beside it.
 */
static bool create_machine(const SGIModelOffering *offering,
                           const InitInputs *inputs, const char *dir,
                           Error **errp)
{
    g_autoptr(GHashTable) images = g_hash_table_new_full(
        g_str_hash, g_str_equal, NULL,
        (GDestroyNotify)sgi_prom_image_free);
    g_autofree char *parent = NULL;
    g_autofree char *base = NULL;
    g_autofree char *tmp = NULL;
    const SGIModelStorageItemList *entry;
    const SGIModelTopology *chassis, *t;
    const SGIModelProcessor *cpu;
    bool published = false, ok = false;
    uint32_t ip35_mode_word = 0;
    time_t seconds = time(NULL);
    struct tm now;
    Error *sync_err = NULL;

    chassis = sgi_model_product_topology(sgi_machines(), offering->product,
                                         offering->topology);
    t = chassis ? sgi_model_resolve_population(chassis, offering->nodes, errp)
                : NULL;
    if (!t) {
        if (!chassis) {
            error_setg(errp, "%s has no topology '%s'", offering->product,
                       offering->topology);
        }
        return false;
    }
    cpu = t->nodes->value->cpu_slots->value->assembly;
    if (t->ip35_firmware) {
        ip35_mode_word = t->ip35_firmware->cpu_mode_word;
    }
    if (t->processor_options) {
        const SGIModelProcessorOption *option =
            sgi_model_find_processor_option(t, offering->processor->id, errp);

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
    for (entry = offering->storage; entry; entry = entry->next) {
        const SGIModelStorageItem *item = entry->value;
        const char *name = SGIModelStorageInitial_str(item->initial);
        const SGIModelInitInput *input;
        SGIPromImage *image;

        g_assert(!strchr(item->name, '/'));
        if (item->initial == SGI_MODEL_STORAGE_INITIAL_CONTROLLER_NVRAM &&
            (!nvram_module(t, item->name) ||
             item->size != SGI_ELSC_NVRAM_BYTES)) {
            error_setg(errp, "%s lists %s, which is no %u-byte module "
                       "controller NVRAM", offering->machine_options,
                       item->name, SGI_ELSC_NVRAM_BYTES);
            return false;
        }
        if (item->initial == SGI_MODEL_STORAGE_INITIAL_KONA_FLASH &&
            item->size != SGI_KONA_FLASH_SIZE) {
            error_setg(errp, "%s lists %s, which is no %u-byte pipe flash",
                       offering->machine_options, item->name,
                       SGI_KONA_FLASH_SIZE);
            return false;
        }
        if ((item->initial != SGI_MODEL_STORAGE_INITIAL_BOOT_PROM &&
             item->initial != SGI_MODEL_STORAGE_INITIAL_IO_PROM) ||
            g_hash_table_contains(images, name)) {
            continue;
        }
        input = find_input(offering, name);
        if (!input) {
            error_setg(errp, "%s builds %s from '%s', which is not one of "
                       "its init inputs", offering->machine_options,
                       item->name, name);
            return false;
        }
        image = load_input(input, input_path(inputs, name), item, errp);
        if (!image) {
            return false;
        }
        g_hash_table_insert(images, (gpointer)name, image);
        /* Refuse variables the record cannot hold before a file is made. */
        if (input->kind == SGI_MODEL_INIT_INPUT_KIND_IP32_PROM &&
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
        if (input->kind == SGI_MODEL_INIT_INPUT_KIND_IP35_PROM &&
            g_bytes_get_size(image->payload) != t->nodes->value->flash->size) {
            error_setg(errp, "boot PROM '%s' decodes to %zu bytes; %s needs "
                       "exactly %" PRIu64, input_path(inputs, name),
                       g_bytes_get_size(image->payload),
                       offering->machine_options,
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

    for (entry = offering->storage; entry; entry = entry->next) {
        const SGIModelStorageItem *item = entry->value;
        const char *initial = SGIModelStorageInitial_str(item->initial);
        g_autofree uint8_t *buf = g_malloc(item->size);
        g_autofree char *file = g_strdup_printf("%s.raw", item->name);

        build_item(item, offering, find_input(offering, initial),
                   g_hash_table_lookup(images, initial), t, cpu,
                   ip35_mode_word, inputs, &now, buf);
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
        for (entry = offering->storage; entry; entry = entry->next) {
            g_autofree char *file =
                g_strdup_printf("%s/%s.raw", tmp, entry->value->name);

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
        { "population", required_argument, NULL, 'p' },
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
    const SGIModelOffering *offering;
    const char *machine = NULL, *population = NULL;
    const char *print_file = NULL;
    g_autofree char *dir = NULL;
    Error *err = NULL;
    int c;

    error_init(argv[0]);
    while ((c = getopt_long(argc, argv, "+M:p:b:i:e:hV", long_options,
                            NULL)) != -1) {
        switch (c) {
        case 'M':
            machine = optarg;
            break;
        case 'p':
            population = optarg;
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
        if (optind != argc || population || inputs.boot_prom ||
            inputs.io_prom || inputs.n_variables) {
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

    offering = resolve_machine(machine, &err);
    if (offering && population) {
        offering = resolve_population(offering, population, &err);
    }
    if (!offering || !check_inputs(offering, &inputs, &err) ||
        !create_machine(offering, &inputs, dir, &err)) {
        error_report_err(err);
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}

/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Writable stores an SGI machine binds through machine properties named
 * for the catalogue's storage items. The SN family and Octane share this,
 * so both refuse an unknown, missing or wrongly sized store the same way.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "qom/object.h"
#include "block/block.h"
#include "block/graph-lock.h"
#include "hw/core/qdev.h"
#include "hw/mips/sgi/sgi-storage.h"

static void sgi_storage_visit_get(GHashTable *bindings, Visitor *v,
                                  const char *name, Error **errp)
{
    g_autofree char *value = g_strdup(sgi_storage_node(bindings, name));

    if (!value) {
        value = g_strdup("");
    }
    visit_type_str(v, name, &value, errp);
}

static void sgi_storage_visit_set(GHashTable **bindings, Visitor *v,
                                  const char *name, Error **errp)
{
    char *value;

    if (phase_check(PHASE_MACHINE_INITIALIZED)) {
        error_setg(errp, "%s cannot change once the machine is built", name);
        return;
    }
    if (!visit_type_str(v, name, &value, errp)) {
        return;
    }
    if (!*bindings) {
        *bindings = g_hash_table_new_full(g_str_hash, g_str_equal,
                                          g_free, g_free);
    }
    if (*value) {
        g_hash_table_insert(*bindings, g_strdup(name), value);
    } else {
        g_hash_table_remove(*bindings, name);
        g_free(value);
    }
}

/* A class property's opaque is the table's offset in the instance. */
static GHashTable **sgi_storage_class_bindings(Object *obj, void *opaque)
{
    return (GHashTable **)((char *)obj + (uintptr_t)opaque);
}

static void sgi_storage_class_get(Object *obj, Visitor *v, const char *name,
                                  void *opaque, Error **errp)
{
    sgi_storage_visit_get(*sgi_storage_class_bindings(obj, opaque), v, name,
                          errp);
}

static void sgi_storage_class_set(Object *obj, Visitor *v, const char *name,
                                  void *opaque, Error **errp)
{
    sgi_storage_visit_set(sgi_storage_class_bindings(obj, opaque), v, name,
                          errp);
}

static char *sgi_storage_description(const char *name)
{
    return g_strdup_printf("Block node or drive backing %s; it must be "
                           "exactly the size query-sgi-machines lists for "
                           "the configuration", name);
}

void sgi_storage_class_add_property(ObjectClass *oc, size_t offset,
                                    const char *name)
{
    g_autofree char *description = sgi_storage_description(name);

    object_class_property_add(oc, name, "str", NULL, sgi_storage_class_get,
                              sgi_storage_class_set, NULL,
                              (void *)(uintptr_t)offset);
    object_class_property_set_description(oc, name, description);
}

void sgi_storage_class_add_machine(ObjectClass *oc, size_t offset,
                                   const char *machine)
{
    g_auto(GStrv) names = sgi_machine_store_names(sgi_machine_entry(machine));

    for (char **name = names; *name; name++) {
        if (!object_class_property_find(oc, *name)) {
            sgi_storage_class_add_property(oc, offset, *name);
        }
    }
}

const char *sgi_storage_node(GHashTable *bindings, const char *name)
{
    return bindings ? g_hash_table_lookup(bindings, name) : NULL;
}

/* Store @name of @stores, or NULL. */
static const SGIStore *sgi_storage_item(const SGIStoreList *stores,
                                        const char *name)
{
    while (stores && !g_str_equal(stores->value->name, name)) {
        stores = stores->next;
    }
    return stores ? stores->value : NULL;
}

/*
 * The block layer rounds a length up to a 512-byte sector, so a 256-byte
 * file would pass a 512-byte store's check. A regular raw file reports its
 * real size; any other node has only the rounded length to offer.
 */
static int64_t sgi_storage_length(BlockDriverState *bs)
{
    int64_t length;

    GRAPH_RDLOCK_GUARD_MAINLOOP();
    length = bdrv_get_full_raw_file_length(bs);
    if (length != -ENOTSUP) {
        return length;
    }
    return bdrv_getlength(bs);
}

/* g_ptr_array_sort() order for an array of strings. */
static gint sgi_storage_compare_names(gconstpointer a, gconstpointer b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

bool sgi_storage_check(GHashTable *bindings, const char *machine,
                       const SGIMachineBuild *build, Error **errp)
{
    g_autoptr(SGIMachineParts) parts = NULL;
    g_autoptr(GHashTable) claimed = NULL;
    g_autoptr(GPtrArray) names = NULL;
    GHashTableIter iter;
    gpointer key;
    guint i;

    if (!bindings) {
        return true;
    }
    parts = sgi_describe_parts(build);
    /* In name order, so a refusal names the same items every run. */
    names = g_ptr_array_new();
    g_hash_table_iter_init(&iter, bindings);
    while (g_hash_table_iter_next(&iter, &key, NULL)) {
        g_ptr_array_add(names, key);
    }
    g_ptr_array_sort(names, sgi_storage_compare_names);
    claimed = g_hash_table_new(NULL, NULL);
    for (i = 0; i < names->len; i++) {
        const char *name = g_ptr_array_index(names, i);
        const char *node = g_hash_table_lookup(bindings, name);
        const SGIStore *item = sgi_storage_item(parts->stores, name);
        bool clock = g_str_has_suffix(name, "-clock");
        const char *other;
        BlockDriverState *bs;
        int64_t length;

        if (!item) {
            unsigned int boards = QAPI_LIST_LENGTH(build->population);

            error_setg(errp, "%s: this machine, with %u node board%s, has no "
                       "%s", machine, boards, boards == 1 ? "" : "s", name);
            return false;
        }
        bs = bdrv_lookup_bs(node, node, NULL);
        if (!bs) {
            error_setg(errp, "%s: %s names '%s', which is no block node or "
                       "drive", machine, name, node);
            return false;
        }
        /* Two parts writing one node would corrupt each other. */
        other = g_hash_table_lookup(claimed, bs);
        if (other) {
            error_setg(errp, "%s: %s and %s both name '%s'", machine, other,
                       name, node);
            return false;
        }
        g_hash_table_insert(claimed, bs, (gpointer)name);
        length = sgi_storage_length(bs);
        if (length < 0) {
            error_setg_errno(errp, -length, "%s: cannot read the size of %s",
                             machine, name);
            return false;
        }
        if (clock ? (uint64_t)length < item->size :
                    (uint64_t)length != item->size) {
            error_setg(errp, "%s: %s is %" PRId64 " bytes; it must be %s%"
                       PRIu64, machine, name, length,
                       clock ? "at least " : "exactly ", item->size);
            return false;
        }
    }
    return true;
}

bool sgi_storage_check_boot_prom(const char *machine, bool bios,
                                 unsigned int bound, unsigned int flashes,
                                 bool allow_blank, Error **errp)
{
    if (bios && bound == flashes) {
        error_setg(errp, "%s: -bios has no unbound boot flash to fill; the "
                   "bound boot flash already holds the PROM", machine);
        return false;
    }
    if (!bios && !bound && !allow_blank) {
        error_setg(errp, "%s: no boot PROM: pass -bios, or bind "
                   "node<N>-flash for every node", machine);
        return false;
    }
    /* An unbound node would otherwise boot a flash with no PROM in it. */
    if (!bios && bound < flashes && !allow_blank) {
        error_setg(errp, "%s: %u of %u boot flashes are bound; pass -bios "
                   "to fill the rest, or bind node<N>-flash for every node",
                   machine, bound, flashes);
        return false;
    }
    return true;
}

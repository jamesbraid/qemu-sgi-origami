/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * A qtest probe of one RAM region: it drives the SGI RAM provider and reports
 * the VGA dirty pages. Requests (qom-set "request", qom-get "result") are span,
 * write, mark, read, log, clean and dirty; fixture_request has the grammar.
 */
#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/cutils.h"
#include "qemu/module.h"
#include "hw/core/qdev.h"
#include "hw/core/qdev-properties.h"
#include "hw/display/sgi/sgi-ram.h"
#include "exec/target_page.h"
#include "system/qtest.h"
#include "migration/vmstate.h"

#define TYPE_SGI_RAM_FIXTURE "sgi-ram-fixture"
OBJECT_DECLARE_SIMPLE_TYPE(SGIRamFixture, SGI_RAM_FIXTURE)

struct SGIRamFixture {
    DeviceState parent_obj;
    MemoryRegion *ram;
    SGIRamProvider *provider;
    AddressSpace as;
    char *result;
    bool migrate_ram;
};

static void fixture_request(Object *obj, const char *request, Error **errp)
{
    SGIRamFixture *s = SGI_RAM_FIXTURE(obj);
    g_auto(GStrv) a = g_strsplit(request, " ", -1);
    GString *reply = g_string_new(NULL);
    uint64_t off = 0, len = 0;
    unsigned argc = g_strv_length(a);
    SGIRamSpan span;

    if (!DEVICE(obj)->realized) {
        error_setg(errp, "the fixture is not realized");
        goto out;
    }
    if (argc == 3) {
        qemu_strtou64(a[1], NULL, 0, &off);
        if (!strcmp(a[0], "write")) {
            len = strlen(a[2]) / 2;
        } else {
            qemu_strtou64(a[2], NULL, 0, &len);
        }
    }
    if (argc == 3 && !strcmp(a[0], "span")) {
        bool ok = sgi_ram_span(s->provider, off, len, &span);

        g_string_printf(reply, "%d %" PRIu64, ok, ok ? span.len : 0);
    } else if (argc == 3 && !strcmp(a[0], "write")) {
        bool ok = sgi_ram_span(s->provider, off, len, &span);

        for (uint64_t i = 0; ok && i < len; i++) {
            span.host[i] = g_ascii_xdigit_value(a[2][2 * i]) << 4 |
                           g_ascii_xdigit_value(a[2][2 * i + 1]);
        }
        g_string_printf(reply, "%d", ok);
    } else if (argc == 3 && !strcmp(a[0], "mark")) {
        sgi_ram_mark_written(s->provider, off, len);
        g_string_printf(reply, "1");
    } else if (argc == 3 && !strcmp(a[0], "read")) {
        g_autofree uint8_t *buf = g_malloc(len);
        MemTxResult r = address_space_read(&s->as, off,
                                           MEMTXATTRS_UNSPECIFIED, buf, len);

        g_string_printf(reply, "%d ", r == MEMTX_OK);
        for (uint64_t i = 0; r == MEMTX_OK && i < len; i++) {
            g_string_append_printf(reply, "%02x", buf[i]);
        }
    } else if (argc == 2 && !strcmp(a[0], "log")) {
        memory_region_set_log(s->ram, !strcmp(a[1], "on"), DIRTY_MEMORY_VGA);
        g_string_printf(reply, "1");
    } else if (argc == 1 && !strcmp(a[0], "clean")) {
        memory_region_reset_dirty(s->ram, 0, memory_region_size(s->ram),
                                  DIRTY_MEMORY_VGA);
        g_string_printf(reply, "1");
    } else if (argc == 3 && !strcmp(a[0], "dirty")) {
        uint64_t page = qemu_target_page_size();
        DirtyBitmapSnapshot *snap = memory_region_snapshot_and_clear_dirty(
            s->ram, off * page, len * page, DIRTY_MEMORY_VGA);

        for (uint64_t i = 0; i < len; i++) {
            g_string_append_c(reply, memory_region_snapshot_get_dirty(
                s->ram, snap, (off + i) * page, 1) ? '1' : '0');
        }
        g_free(snap);
    } else {
        error_setg(errp, "unknown request '%s'", request);
    }
out:
    g_free(s->result);
    s->result = g_string_free(reply, false);
}

static char *fixture_result(Object *obj, Error **errp)
{
    return g_strdup(SGI_RAM_FIXTURE(obj)->result ?: "");
}

static void fixture_realize(DeviceState *dev, Error **errp)
{
    SGIRamFixture *s = SGI_RAM_FIXTURE(dev);

    if (!qtest_driver()) {
        error_setg(errp, "sgi-ram-fixture requires a qtest server");
        return;
    }
    s->provider = sgi_ram_provider_new(s->ram);
    if (!s->provider) {
        error_setg(errp, "sgi-ram-fixture needs a writable RAM region");
        return;
    }
    address_space_init(&s->as, s->ram, "sgi-ram-fixture");
    if (s->migrate_ram) {
        /* A memory backend under -M none is not migrated by anyone else. */
        vmstate_register_ram_global(s->ram);
    }
}

static void fixture_unrealize(DeviceState *dev)
{
    SGIRamFixture *s = SGI_RAM_FIXTURE(dev);

    if (s->provider) {
        address_space_destroy(&s->as);
        sgi_ram_provider_free(s->provider);
        s->provider = NULL;
    }
    g_clear_pointer(&s->result, g_free);
}

static const Property fixture_properties[] = {
    DEFINE_PROP_LINK("ram", SGIRamFixture, ram, TYPE_MEMORY_REGION,
                     MemoryRegion *),
    DEFINE_PROP_BOOL("migrate-ram", SGIRamFixture, migrate_ram, false),
};

static void fixture_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    dc->realize = fixture_realize;
    dc->unrealize = fixture_unrealize;
    device_class_set_props(dc, fixture_properties);
    object_class_property_add_str(oc, "request", NULL, fixture_request);
    object_class_property_add_str(oc, "result", fixture_result, NULL);
}

static const TypeInfo fixture_type = {
    .name = TYPE_SGI_RAM_FIXTURE,
    .parent = TYPE_DEVICE,
    .instance_size = sizeof(SGIRamFixture),
    .class_init = fixture_class_init,
};

static void fixture_register_types(void)
{
    type_register_static(&fixture_type);
}

type_init(fixture_register_types)

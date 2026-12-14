/*
 * SPDX-License-Identifier: BSD-3-Clause
 * Altix 350 multi-module topologies: rings, router layouts and risers.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qapi/error.h"
#include "qobject/qdict.h"
#include "qobject/qlist.h"
#include "qobject/qnum.h"
#include "qobject/qstring.h"
#include "qemu/units.h"
#include "sgi-altix350-test.h"

#define SHUB_LOCAL_MMR 0x8000000000ULL
#define SHUB_SCRATCH2 0x1101d0100ULL
#define SHUB_SHUB_ID 0x110060580ULL

static char *image_path;

#define MM_VEC_DATA 0x110066000ULL
#define MM_VEC_PARMS 0x110066080ULL
#define MM_VEC_ROUTE 0x110066100ULL
#define MM_VEC_RDDATA 0x110074000ULL
#define MM_VEC_STATUS 0x110074100ULL
#define MM_VEC_START (1ULL << 62)
#define MM_VEC_BUSY (1ULL << 63)
#define MM_ROUTE_END 0xf00000000ULL
#define MM_NO_REPLY 0xdeadbeefdeadbeefULL
#define MM_CHIP_WORD 0x100000000ULL
#define MM_NASID_SHIFT 38
#define MM_GLOBAL(nasid) \
    (0x800000000ULL + ((uint64_t)(nasid) << MM_NASID_SHIFT))
#define MM_CACHEABLE(nasid) \
    (0x3000000000ULL + ((uint64_t)(nasid) << MM_NASID_SHIFT))
#define MM_ID_BASE 0x30000000ULL
#define MM_PATTERN 1024
#define MM_MODULES 16

/* The guide's drawn rings, "module.port-module.port" (design table). */
static const char *const mm_rings[] = {
    [2] = "1.0-2.0 1.1-2.1",
    [3] = "1.0-3.1 1.1-2.0 2.1-3.0",
    [4] = "1.0-2.0 1.1-3.1 2.1-4.1 3.0-4.0",
    [5] = "1.0-3.1 1.1-2.0 2.1-4.0 3.0-5.1 4.1-5.0",
    [6] = "1.0-3.1 1.1-2.0 2.1-4.0 3.0-5.1 4.1-6.0 5.0-6.1",
    [7] = "1.0-3.1 1.1-2.0 2.1-4.0 3.0-5.1 4.1-6.0 5.0-7.1 6.1-7.0",
    [8] = "1.0-3.1 1.1-2.0 2.1-4.0 3.0-5.1 4.1-6.0 5.0-7.1 6.1-8.0 7.0-8.1",
};

/* The 16-module layouts: module pairs on port 0, then the router cables. */
static const char mm_pairs[] =
    "1.0-5.0 2.0-6.0 3.0-7.0 4.0-8.0 9.0-13.0 10.0-14.0 11.0-15.0 12.0-16.0";
static const char mm_single_router[] =
    "5.1-R1.1 6.1-R1.2 7.1-R1.3 8.1-R1.4 9.1-R1.5 10.1-R1.6 11.1-R1.7 "
    "12.1-R1.8";
static const char mm_dual_router[] =
    "1.1-R2.1 2.1-R2.2 3.1-R2.3 4.1-R2.4 13.1-R2.5 14.1-R2.6 15.1-R2.7 "
    "16.1-R2.8";

static QTestState *mm_start_extra(const char *topology, unsigned nodes,
                                  const char *extra)
{
    unimp_log_new();
    /*
     * The tests touch a few pages, so the RAM is not reserved: a host with
     * less memory than a 16-module layout's 32 GiB refuses a reserved one.
     */
    return qtest_initf("-machine altix350,topology=%s,nodes=%u,"
                       "memory-backend=mm-ram -object memory-backend-ram,"
                       "id=mm-ram,size=%uM,reserve=off -smp %u "
                       "-d unimp -D %s %s", topology, nodes, 2048 * nodes,
                       2 * nodes, unimp_log, extra);
}

static QTestState *mm_start(const char *topology, unsigned nodes)
{
    return mm_start_extra(topology, nodes, "");
}

typedef struct MMShared {
    QTestState *qts;
    char *log_path;
} MMShared;

/* Ring 3 and ring 4 serve both layout checks and fault/cable-down tests. */
static MMShared mm_shared_rings[2];

static QTestState *mm_shared_ring(unsigned nodes)
{
    MMShared *slot = &mm_shared_rings[nodes - 3];

    g_assert(nodes == 3 || nodes == 4);
    if (!slot->qts) {
        slot->qts = mm_start("altix350-ring", nodes);
        slot->log_path = g_strdup(unimp_log);
    } else {
        qtest_system_reset(slot->qts);
        g_free(unimp_log);
        unimp_log = g_strdup(slot->log_path);
        unimp_seen = unimp_count();
    }
    return slot->qts;
}

static void mm_shared_finish(void)
{
    for (unsigned i = 0; i < ARRAY_SIZE(mm_shared_rings); i++) {
        if (mm_shared_rings[i].qts) {
            qtest_quit(mm_shared_rings[i].qts);
            mm_shared_rings[i].qts = NULL;
        }
        g_free(mm_shared_rings[i].log_path);
        mm_shared_rings[i].log_path = NULL;
    }
}

static gint mm_compare(gconstpointer a, gconstpointer b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static QObject *mm_qom_get(QTestState *qts, const char *path,
                           const char *property)
{
    QDict *reply = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': "
                             "{'path': %s, 'property': %s}}", path, property);
    QObject *value = qdict_get(reply, "return");

    g_assert_nonnull(value);
    qobject_ref(value);
    qobject_unref(reply);
    return value;
}

static char *mm_qom_str(QTestState *qts, const char *path,
                        const char *property)
{
    QObject *value = mm_qom_get(qts, path, property);
    char *text = g_strdup(qstring_get_str(qobject_to(QString, value)));

    qobject_unref(value);
    return text;
}

static int64_t mm_qom_int(QTestState *qts, const char *path,
                          const char *property)
{
    QObject *value = mm_qom_get(qts, path, property);
    int64_t number = qnum_get_int(qobject_to(QNum, value));

    qobject_unref(value);
    return number;
}

/* The names under /machine whose type is child<@type>, sorted. */
static GPtrArray *mm_children(QTestState *qts, const char *type)
{
    g_autofree char *want = g_strdup_printf("child<%s>", type);
    GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
    QDict *reply = qtest_qmp(qts, "{'execute': 'qom-list', 'arguments': "
                             "{'path': '/machine'}}");
    QList *list = qdict_get_qlist(reply, "return");
    const QListEntry *entry;

    for (entry = qlist_first(list); entry; entry = qlist_next(entry)) {
        QDict *item = qobject_to(QDict, qlist_entry_obj(entry));

        if (!strcmp(qdict_get_str(item, "type"), want)) {
            g_ptr_array_add(names, g_strdup(qdict_get_str(item, "name")));
        }
    }
    qobject_unref(reply);
    g_ptr_array_sort(names, mm_compare);
    return names;
}

/* "3.1" for node 2's port 1, "R1.4" for router 1's connector 4. */
static char *mm_end_name(QTestState *qts, const char *cable, unsigned end)
{
    g_autofree char *path = g_strdup_printf("/machine/%s", cable);
    g_autofree char *prop = g_strdup_printf("end%u", end);
    g_autofree char *index = g_strdup_printf("end%u-index", end);
    g_autofree char *target = mm_qom_str(qts, path, prop);
    unsigned number;

    if (sscanf(target, "/machine/node%u/shub", &number) == 1) {
        return g_strdup_printf("%u.%" PRId64, number + 1,
                               mm_qom_int(qts, path, index));
    }
    g_assert_cmpint(sscanf(target, "/machine/r%u-router", &number), ==, 1);
    return g_strdup_printf("R%u.%" PRId64, number,
                           mm_qom_int(qts, path, index));
}

/* "a-b" with the ends in string order, so a cable has one spelling. */
static char *mm_cable_name(const char *a, const char *b)
{
    return strcmp(a, b) < 0 ? g_strdup_printf("%s-%s", a, b) :
                              g_strdup_printf("%s-%s", b, a);
}

/* Every cable of the machine, verifying each port end appears once. */
static GPtrArray *mm_cables(QTestState *qts, unsigned expected_ports)
{
    g_autoptr(GPtrArray) names = mm_children(qts, "sgi-net-cable");
    g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash,
                                                      g_str_equal, g_free,
                                                      NULL);
    GPtrArray *cables = g_ptr_array_new_with_free_func(g_free);

    for (unsigned i = 0; i < names->len; i++) {
        const char *cable = g_ptr_array_index(names, i);
        char *a = mm_end_name(qts, cable, 0);
        char *b = mm_end_name(qts, cable, 1);

        g_assert_false(g_hash_table_contains(seen, a));
        g_hash_table_add(seen, a);
        g_assert_false(g_hash_table_contains(seen, b));
        g_hash_table_add(seen, b);
        g_ptr_array_add(cables, mm_cable_name(a, b));
    }
    g_assert_cmpuint(g_hash_table_size(seen), ==, expected_ports);
    g_ptr_array_sort(cables, mm_compare);
    return cables;
}

/* The printed cables, @lists being space-separated "a.p-b.q" strings. */
static GPtrArray *mm_expected(const char *const *lists, unsigned count)
{
    GPtrArray *cables = g_ptr_array_new_with_free_func(g_free);

    for (unsigned i = 0; i < count; i++) {
        g_auto(GStrv) list = g_strsplit(lists[i], " ", -1);

        for (unsigned j = 0; list[j]; j++) {
            g_auto(GStrv) ends = g_strsplit(list[j], "-", 2);

            g_ptr_array_add(cables, mm_cable_name(ends[0], ends[1]));
        }
    }
    g_ptr_array_sort(cables, mm_compare);
    return cables;
}

static void mm_assert_cables(QTestState *qts, const char *const *lists,
                             unsigned count)
{
    g_autoptr(GPtrArray) want = mm_expected(lists, count);
    g_autoptr(GPtrArray) have = mm_cables(qts, 2 * want->len);

    g_assert_cmpuint(have->len, ==, want->len);
    for (unsigned i = 0; i < want->len; i++) {
        g_assert_cmpstr(g_ptr_array_index(have, i), ==,
                        g_ptr_array_index(want, i));
    }
}

static unsigned mm_cpu_count(QTestState *qts)
{
    QDict *reply = qtest_qmp(qts, "{'execute': 'query-cpus-fast'}");
    unsigned n = qlist_size(qdict_get_qlist(reply, "return"));

    qobject_unref(reply);
    return n;
}

static void mm_assert_modules(QTestState *qts, unsigned nodes,
                              unsigned routers)
{
    g_autoptr(GPtrArray) node = mm_children(qts, "sgi-sn2-node");
    g_autoptr(GPtrArray) l1 = mm_children(qts, "sgi-l1-sn2");
    g_autoptr(GPtrArray) router = mm_children(qts, "sgi-nl4-router");

    g_assert_cmpuint(node->len, ==, nodes);
    g_assert_cmpuint(router->len, ==, routers);
    /* One L1 per module and one per router. */
    g_assert_cmpuint(l1->len, ==, nodes + routers);
    g_assert_cmpuint(mm_cpu_count(qts), ==, 2 * nodes);
}

/* SH_SCRATCH2, the node and its L1 name module n as rack 1, bay n, slab 0. */
static void mm_assert_identity(QTestState *qts, unsigned node)
{
    g_autofree char *shub = g_strdup_printf("/machine/node%u/shub", node);
    g_autofree char *path = g_strdup_printf("/machine/node%u", node);
    g_autofree char *l1 = g_strdup_printf("/machine/node%u-l1", node);
    uint64_t word = 1ULL << 26 | (uint64_t)(node + 1) << 20 | 0x6c;

    g_assert_cmphex(mm_qom_int(qts, shub, "scratch2-reset"), ==, word);
    g_assert_cmpint(mm_qom_int(qts, path, "slab"), ==, 0);
    g_assert_cmpint(mm_qom_int(qts, path, "bay"), ==, node + 1);
    g_assert_cmpint(mm_qom_int(qts, path, "rack"), ==, 1);
    g_assert_cmpint(mm_qom_int(qts, l1, "bay"), ==, node + 1);
    g_assert_cmpint(mm_qom_int(qts, l1, "rack"), ==, 1);
}

/*
 * A vector request out of node 0's NI port @port, @route being the nibbles
 * after the first. True when a reply came.
 */
static bool mm_vec(QTestState *qts, unsigned port, uint64_t route,
                   uint64_t addr, bool write, uint64_t data, uint64_t *value)
{
    uint64_t parms = MM_VEC_BUSY | MM_VEC_START | 0x1c8ULL << 35 | addr |
                     port << 1 | write;

    qtest_writeq(qts, SHUB_LOCAL_MMR + MM_VEC_STATUS, 0);
    qtest_writeq(qts, SHUB_LOCAL_MMR + MM_VEC_RDDATA, MM_NO_REPLY);
    qtest_writeq(qts, SHUB_LOCAL_MMR + MM_VEC_DATA, data);
    qtest_writeq(qts, SHUB_LOCAL_MMR + MM_VEC_ROUTE, route);
    qtest_writeq(qts, SHUB_LOCAL_MMR + MM_VEC_PARMS, parms);
    g_assert_cmphex(qtest_readq(qts, SHUB_LOCAL_MMR + MM_VEC_PARMS) &
                    MM_VEC_BUSY, ==, 0);
    if (!(qtest_readq(qts, SHUB_LOCAL_MMR + MM_VEC_STATUS) >> 63)) {
        return false;
    }
    *value = qtest_readq(qts, SHUB_LOCAL_MMR + MM_VEC_RDDATA);
    return true;
}

/*
 * The printed wiring as a graph, to route requests by: vertices 0 to 15 are
 * modules 1 to 16 and 16 up the routers; an edge is a port on each side.
 */
typedef struct MMEdge {
    unsigned from, from_port, to, to_port;
} MMEdge;

static unsigned mm_vertex(const char *end, unsigned *port)
{
    unsigned number;

    if (end[0] == 'R') {
        g_assert_cmpint(sscanf(end, "R%u.%u", &number, port), ==, 2);
        return MM_MODULES + number - 1;
    }
    g_assert_cmpint(sscanf(end, "%u.%u", &number, port), ==, 2);
    return number - 1;
}

static GArray *mm_graph(const char *const *lists, unsigned count)
{
    GArray *edges = g_array_new(false, false, sizeof(MMEdge));

    for (unsigned i = 0; i < count; i++) {
        g_auto(GStrv) list = g_strsplit(lists[i], " ", -1);

        for (unsigned j = 0; list[j]; j++) {
            g_auto(GStrv) ends = g_strsplit(list[j], "-", 2);
            MMEdge a, b;

            a.from = mm_vertex(ends[0], &a.from_port);
            a.to = mm_vertex(ends[1], &a.to_port);
            b = (MMEdge){ a.to, a.to_port, a.from, a.from_port };
            g_array_append_val(edges, a);
            g_array_append_val(edges, b);
        }
    }
    return edges;
}

/*
 * Node 0's NI port and route nibbles to @target by a shortest path; a module's
 * hop names NI0 or NI1 as 1 or 2, a router's its connector 1 to 8.
 */
static unsigned mm_route(const GArray *edges, unsigned target,
                         uint64_t *route)
{
    int from[MM_MODULES + 2];
    unsigned via[MM_MODULES + 2];
    unsigned queue[MM_MODULES + 2], head = 0, tail = 0;
    unsigned path_from[8], path_port[8], len = 0, v = target;

    memset(from, -1, sizeof(from));
    from[0] = 0;
    queue[tail++] = 0;
    while (head < tail) {
        unsigned u = queue[head++];

        for (unsigned e = 0; e < edges->len; e++) {
            const MMEdge *edge = &g_array_index(edges, MMEdge, e);

            if (edge->from == u && from[edge->to] < 0) {
                from[edge->to] = u;
                via[edge->to] = e;
                queue[tail++] = edge->to;
            }
        }
    }
    g_assert_cmpint(from[target], >=, 0);
    while (v) {
        const MMEdge *edge = &g_array_index(edges, MMEdge, via[v]);

        g_assert_cmpuint(len, <, ARRAY_SIZE(path_from));
        path_from[len] = edge->from;
        path_port[len] = edge->from_port;
        len++;
        v = edge->from;
    }
    *route = MM_ROUTE_END;
    for (unsigned i = 1; i < len; i++) {
        /* path[len - 1] is the hop out of node 0, path[0] the last. */
        unsigned hop = len - 1 - i;
        unsigned nibble = path_from[hop] >= MM_MODULES ? path_port[hop] :
                                                         path_port[hop] + 1;

        *route |= (uint64_t)nibble << (4 * (i - 1));
    }
    return path_port[len - 1];
}

/* Number module @k's SHub @nasid with a vector write of its ID, as the PROM. */
static void mm_set_nasid(QTestState *qts, const GArray *edges, unsigned k,
                         unsigned nasid)
{
    uint64_t route, value;
    unsigned port = mm_route(edges, k, &route);

    g_assert_true(mm_vec(qts, port, route, SHUB_SHUB_ID, true,
                         MM_ID_BASE | (uint64_t)nasid << 32, &value));
}

/* Give modules 1 to n-1 the NASIDs 2, 4 ...; node 0 keeps 0. */
static void mm_number_modules(QTestState *qts, const GArray *edges,
                              unsigned nodes)
{
    for (unsigned k = 1; k < nodes; k++) {
        mm_set_nasid(qts, edges, k, 2 * k);
    }
}

static void mm_put(QTestState *qts, uint64_t addr, uint8_t seed)
{
    uint8_t buf[MM_PATTERN];

    memset(buf, seed, sizeof(buf));
    qtest_memwrite(qts, addr, buf, sizeof(buf));
}

static bool mm_holds(QTestState *qts, uint64_t addr, uint8_t seed)
{
    uint8_t buf[MM_PATTERN], want[MM_PATTERN];

    memset(want, seed, sizeof(want));
    qtest_memread(qts, addr, buf, sizeof(buf));
    return !memcmp(buf, want, sizeof(buf));
}

/* Once numbered, module k answers at NASID 2k with its own identity and RAM. */
static void mm_assert_numbered(QTestState *qts, unsigned nodes)
{
    for (unsigned k = 1; k < nodes; k++) {
        g_assert_cmphex(qtest_readq(qts, MM_GLOBAL(2 * k) + SHUB_SCRATCH2),
                        ==, 1ULL << 26 | (uint64_t)(k + 1) << 20 | 0x6c);
    }
    mm_put(qts, MM_CACHEABLE(0) + 0x40, 0xa0);
    for (unsigned k = 1; k < nodes; k++) {
        mm_put(qts, MM_CACHEABLE(2 * k) + 0x40, 0xa0 + k);
    }
    for (unsigned k = 0; k < nodes; k++) {
        g_assert_true(mm_holds(qts, MM_CACHEABLE(2 * k) + 0x40, 0xa0 + k));
    }
    /* Node 0's own memory is the one at 0, and no other claim aliases it. */
    g_assert_true(mm_holds(qts, 0x40, 0xa0));
}

/*
 * One start per layout: parts, printed cables, identities, then numbering over
 * the cables, where a miswired cable reaches the wrong module.
 */
static void mm_check_layout(const char *topology, unsigned nodes,
                            const char *const *lists, unsigned count,
                            unsigned routers)
{
    g_autoptr(GArray) edges = mm_graph(lists, count);
    bool shared = !strcmp(topology, "altix350-ring") &&
                  (nodes == 3 || nodes == 4);
    QTestState *qts = shared ? mm_shared_ring(nodes) :
                               mm_start(topology, nodes);
    unsigned unimp_before = unimp_count();
    uint64_t route, word;
    unsigned port;

    mm_assert_modules(qts, nodes, routers);
    mm_assert_cables(qts, lists, count);
    for (unsigned k = 0; k < nodes; k++) {
        mm_assert_identity(qts, k);
    }
    /* Node 0 reads its own word, as the PROM would. */
    g_assert_cmphex(qtest_readq(qts, SHUB_LOCAL_MMR + SHUB_SCRATCH2), ==,
                    1ULL << 26 | 1ULL << 20 | 0x6c);
    mm_number_modules(qts, edges, nodes);
    mm_assert_numbered(qts, nodes);
    for (unsigned r = 0; r < routers; r++) {
        g_autofree char *l1 = g_strdup_printf("/machine/r%u-router-l1", r + 1);

        g_assert_cmpint(mm_qom_int(qts, l1, "bay"), ==, 17 + r);
        /* A router answers its chip word: part 0x239 and the arrival port. */
        port = mm_route(edges, MM_MODULES + r, &route);
        g_assert_true(mm_vec(qts, port, route, MM_CHIP_WORD, false, 0,
                             &word));
        g_assert_cmphex(word >> 12 & 0xffff, ==, 0x239);
        g_assert_cmphex(word >> 40 & 0xf, ==, 1);
    }
    assert_running(qts);
    g_assert_cmpuint(unimp_count(), ==, unimp_before);
    if (!shared) {
        qtest_quit(qts);
    }
}

static void test_multi_ring(const void *data)
{
    unsigned n = GPOINTER_TO_UINT(data);

    mm_check_layout("altix350-ring", n, &mm_rings[n], 1, 0);
}

static void test_multi_single_plane(void)
{
    const char *const lists[] = { mm_pairs, mm_single_router };

    mm_check_layout("altix350-single-plane", 16, lists, 2, 1);
}

static void test_multi_dual_plane(void)
{
    const char *const lists[] = { mm_pairs, mm_single_router,
                                  mm_dual_router };

    mm_check_layout("altix350-dual-plane", 16, lists, 3, 2);
}

/* Until the PROM numbers the SHubs every claim collides and none answers. */
static void test_multi_claims_wait_for_nasids(void)
{
    g_autoptr(GArray) edges = mm_graph(&mm_rings[3], 1);
    QTestState *qts = mm_shared_ring(3);
    unsigned prev_several = log_count("several reachable");

    mm_put(qts, MM_CACHEABLE(2) + 0x40, 0x5a);
    g_assert_false(mm_holds(qts, MM_CACHEABLE(2) + 0x40, 0x5a));
    /* Two modules numbered alike stay refused, whatever the third holds. */
    mm_set_nasid(qts, edges, 1, 2);
    mm_set_nasid(qts, edges, 2, 2);
    mm_put(qts, MM_CACHEABLE(2) + 0x40, 0x5a);
    g_assert_false(mm_holds(qts, MM_CACHEABLE(2) + 0x40, 0x5a));
    g_assert_cmphex(qtest_readq(qts, MM_GLOBAL(2) + SHUB_SCRATCH2), ==, 0);
    g_assert_cmpuint(log_count("several reachable"), >, prev_several);
    /* Numbering the third apart makes each claim answer for itself. */
    mm_set_nasid(qts, edges, 2, 4);
    mm_put(qts, MM_CACHEABLE(2) + 0x40, 0x5a);
    mm_put(qts, MM_CACHEABLE(4) + 0x40, 0x6b);
    g_assert_true(mm_holds(qts, MM_CACHEABLE(2) + 0x40, 0x5a));
    g_assert_true(mm_holds(qts, MM_CACHEABLE(4) + 0x40, 0x6b));
}

/* A ring of four reaches module 2 by two cables; it is cut off with both. */
static void test_multi_cable_down(void)
{
    g_autoptr(GArray) edges = mm_graph(&mm_rings[4], 1);
    QTestState *qts = mm_shared_ring(4);
    const uint64_t word = 1ULL << 26 | 2ULL << 20 | 0x6c;

    mm_number_modules(qts, edges, 4);
    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
        "{'path': '/machine/cable-1-0-2-0', 'property': 'down', "
        "'value': true}}");
    g_assert_cmphex(qtest_readq(qts, MM_GLOBAL(2) + SHUB_SCRATCH2), ==, word);
    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
        "{'path': '/machine/cable-2-1-4-1', 'property': 'down', "
        "'value': true}}");
    g_assert_cmphex(qtest_readq(qts, MM_GLOBAL(2) + SHUB_SCRATCH2), ==, 0);
    assert_unmodelled(qts);
    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
        "{'path': '/machine/cable-2-1-4-1', 'property': 'down', "
        "'value': false}}");
    g_assert_cmphex(qtest_readq(qts, MM_GLOBAL(2) + SHUB_SCRATCH2), ==, word);
    /* Restore cable state because system_reset does not reset cables. */
    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
        "{'path': '/machine/cable-1-0-2-0', 'property': 'down', "
        "'value': false}}");
}

/*
 * RAM as an unreserved backend, not -m: a host with less memory than a large
 * -m refuses to map it, before the check under test runs.
 */
static char *mm_big_ram(const char *machine, unsigned smp, unsigned mib)
{
    return g_strdup_printf("%s,memory-backend=mm-ram -object "
                           "memory-backend-ram,id=mm-ram,size=%uM,"
                           "reserve=off -smp %u", machine, mib, smp);
}

static void test_multi_refusals(void)
{
    const char *ring = "-machine altix350,topology=altix350-ring";
    g_autofree char *args = NULL;

    args = mm_big_ram("-machine altix350,topology=altix350-ring,nodes=9", 18,
                      18432);
    expect_startup_error(args, "fits 2, 3, 4, 5, 6, 7 or 8 node boards, "
                         "not 9");
    args = g_strdup_printf("%s,nodes=1 -smp 2", ring);
    expect_startup_error(args, "not 1");
    args = mm_big_ram("-machine altix350,topology=altix350-single-plane,"
                      "nodes=9", 18, 18432);
    expect_startup_error(args, "fits 16 node boards, not 9");
    args = mm_big_ram("-machine altix350,topology=altix350-dual-plane,"
                      "nodes=15", 30, 30720);
    expect_startup_error(args, "fits 16 node boards, not 15");
    expect_startup_error("-machine altix350,nodes=2 -smp 4 -m 4096",
                         "topology 'altix350' fits 1 node board, not 2");
    expect_startup_error("-machine altix350,topology=bogus",
                         "unknown topology 'bogus'");
    args = g_strdup_printf("%s,nodes=2 -smp 4 -m 2048", ring);
    expect_startup_error(args, "requires exactly 4096 MiB RAM");
    args = g_strdup_printf("%s,nodes=2 -smp 2 -m 4096", ring);
    expect_startup_error(args, "takes -smp 4, not 2");
    args = g_strdup_printf("%s,nodes=2 -smp 4 -m 4096 -numa node,nodeid=0",
                           ring);
    /* QEMU refuses it: no processor is described to place on a NUMA node. */
    expect_startup_error(args, "NUMA is not supported by this machine-type");
    args = g_strdup_printf("%s,nodes=2 -smp 4 -m 4096 -bios %s", ring,
                           image_path);
    expect_startup_error(args, "-bios fills one flash");
    args = g_strdup_printf("%s,nodes=2,node0-flash=x -smp 4 -m 4096", ring);
    expect_startup_error(args, "1 of 2 boot flashes are bound");
    expect_startup_error("-machine altix350,node1-flash=x", "has no "
                         "node1-flash");
    expect_startup_error("-machine altix350,node0-flash=x -smp 3",
                         "takes -smp 1 or 2, not 3");
}

/* One device of "info qtree": its type, the buses above it and its mac. */
typedef struct QtreeDev {
    char *type;
    char *path;
    uint64_t mac;
} QtreeDev;

static void qtree_free(GArray *devs)
{
    for (unsigned i = 0; i < devs->len; i++) {
        g_free(g_array_index(devs, QtreeDev, i).type);
        g_free(g_array_index(devs, QtreeDev, i).path);
    }
    g_array_free(devs, true);
}

/* Parse the monitor's device tree: a device's path is its buses' names. */
static GArray *qtree_devices(QTestState *qts)
{
    g_autofree char *text = qtest_hmp(qts, "info qtree");
    g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
    GArray *devs = g_array_new(false, true, sizeof(QtreeDev));
    char *buses[32] = { };
    unsigned indents[32] = { }, depth = 0;
    QtreeDev *dev = NULL;

    for (unsigned i = 0; lines[i]; i++) {
        const char *line = lines[i];
        unsigned indent = strspn(line, " ");
        const char *body = line + indent;
        unsigned mac[6];

        if (g_str_has_prefix(body, "bus: ")) {
            while (depth && indents[depth - 1] >= indent) {
                g_free(buses[--depth]);
            }
            g_assert_cmpuint(depth, <, 32);
            buses[depth] = g_strdup(body + 5);
            indents[depth++] = indent;
        } else if (g_str_has_prefix(body, "dev: ")) {
            QtreeDev d = { };
            g_autoptr(GString) path = g_string_new(NULL);
            const char *comma = strchr(body + 5, ',');

            while (depth && indents[depth - 1] >= indent) {
                g_free(buses[--depth]);
            }
            for (unsigned b = 0; b < depth; b++) {
                g_string_append_printf(path, "/%s", buses[b]);
            }
            d.type = g_strndup(body + 5, comma - (body + 5));
            d.path = g_strdup(path->str);
            g_array_append_val(devs, d);
            dev = &g_array_index(devs, QtreeDev, devs->len - 1);
        } else if (dev && sscanf(body, "mac = \"%x:%x:%x:%x:%x:%x", &mac[0],
                                 &mac[1], &mac[2], &mac[3], &mac[4],
                                 &mac[5]) == 6) {
            dev->mac = 0;
            for (unsigned b = 0; b < 6; b++) {
                dev->mac = dev->mac << 8 | mac[b];
            }
        }
    }
    while (depth) {
        g_free(buses[--depth]);
    }
    return devs;
}

/* The device of @type under the bus named @head, or NULL. */
static QtreeDev *qtree_find(GArray *devs, const char *type, const char *head)
{
    QtreeDev *found = NULL;

    for (unsigned i = 0; i < devs->len; i++) {
        QtreeDev *d = &g_array_index(devs, QtreeDev, i);

        if (!strcmp(d->type, type) && strstr(d->path, head)) {
            g_assert_null(found);
            found = d;
        }
    }
    return found;
}

static char *mm_blank_file(const char *name, size_t size)
{
    char *path = g_strdup_printf("%s/%s", tmp_dir, name);
    g_autofree uint8_t *data = g_malloc0(size);

    g_assert_true(g_file_set_contents(path, (char *)data, size, NULL));
    return path;
}

/*
 * Three modules on two -nic: every riser has its own NIC, scsi buses, flash,
 * IDE channel and L1 serial line, and only the first two NICs have a backend.
 */
static void test_multi_risers(void)
{
    g_autofree char *flash[3] = { };
    g_autofree char *disk1 = mm_blank_file("module2.img", MiB);
    g_autofree char *disk2 = mm_blank_file("module3.img", MiB);
    g_autoptr(GString) args = g_string_new(NULL);
    GArray *devs;
    QTestState *qts;
    g_autofree char *tree = NULL;
    char *name;

    for (unsigned i = 0; i < 3; i++) {
        name = g_strdup_printf("node%u-flash.raw", i);
        flash[i] = mm_blank_file(name, 8 * MiB);
        g_free(name);
        g_string_append_printf(args, "-blockdev driver=raw,node-name=node%u-"
                               "flash,file.driver=file,file.filename=%s ", i,
                               flash[i]);
    }
    unimp_log_new();
    qts = qtest_initf("-machine altix350,topology=altix350-ring,nodes=3,"
                      "node0-flash=node0-flash,node1-flash=node1-flash,"
                      "node2-flash=node2-flash -smp 6 -m 6144 -d unimp -D %s "
                      "%s-nic user,model=bcm570x -nic user,model=bcm570x "
                      "-drive if=ide,index=2,format=raw,file=%s "
                      "-drive if=ide,index=4,format=raw,file=%s "
                      "-serial null -serial null -serial null", unimp_log,
                      args->str, disk1, disk2);
    tree = qtest_hmp(qts, "info qtree");
    devs = qtree_devices(qts);
    /* Each riser has an IOC4, an ISP12160 and a NIC, on its own PIC. */
    for (unsigned i = 0; i < 3; i++) {
        g_autofree char *head = i ? g_strdup_printf("/pic%u-head-0.0", i) :
                                    g_strdup("/pic-head-0.0");
        QtreeDev *nic = qtree_find(devs, "bcm570x", head);

        g_assert_nonnull(nic);
        g_assert_nonnull(qtree_find(devs, "qlogic-isp12160", head));
        g_assert_nonnull(qtree_find(devs, "sgi-ioc4", head));
        /* The station address steps by one a module. */
        g_assert_cmphex(nic->mac, ==,
                        qtree_find(devs, "bcm570x", "/pic-head-0.0")->mac + i);
        /* The IDE disks sit on the channels of modules 2 and 3 only. */
        g_assert_true((qtree_find(devs, "ide-hd", head) != NULL) == !!i);
    }
    /* The SCSI buses run on, two a module. */
    for (unsigned b = 0; b < 6; b++) {
        g_autofree char *bus = g_strdup_printf("bus: scsi.%u", b);

        g_assert_nonnull(strstr(tree, bus));
    }
    /* Each module binds its own flash and the next -serial line. */
    for (unsigned i = 0; i < 3; i++) {
        g_autofree char *node = g_strdup_printf("/machine/node%u", i);
        g_autofree char *l1 = g_strdup_printf("/machine/node%u-l1", i);
        g_autofree char *want = g_strdup_printf("node%u-flash", i);
        g_autofree char *serial = g_strdup_printf("serial%u", i);
        g_autofree char *have = mm_qom_str(qts, node, "flash-node");
        g_autofree char *line = mm_qom_str(qts, l1, "chardev");

        g_assert_cmpstr(have, ==, want);
        g_assert_cmpstr(line, ==, serial);
    }
    /* Two -nic have a backend; the third NIC has none. */
    {
        g_autofree char *net = qtest_hmp(qts, "info network");
        const char *p = net;
        unsigned peers = 0;

        while ((p = strstr(p, "type=user"))) {
            peers++;
            p++;
        }
        g_assert_cmpuint(peers, ==, 2);
        peers = 0;
        for (p = net; (p = strstr(p, "type=nic")); p++) {
            peers++;
        }
        g_assert_cmpuint(peers, ==, 3);
    }
    qtree_free(devs);
    qtest_quit(qts);
    for (unsigned i = 0; i < 3; i++) {
        g_unlink(flash[i]);
    }
    g_unlink(disk1);
    g_unlink(disk2);
}

int main(int argc, char **argv)
{
    g_autofree char *directory = NULL;
    g_autofree uint8_t *data = g_malloc0(6 * MiB);
    int ret;

    g_test_init(&argc, &argv, NULL);
    directory = g_dir_make_tmp("sgi-altix350-multimodule-test-XXXXXX", NULL);
    g_assert_nonnull(directory);
    tmp_dir = directory;
    image_path = g_build_filename(directory, "image.bin", NULL);
    g_assert_true(g_file_set_contents(image_path, (char *)data, 6 * MiB,
                                     NULL));

    for (unsigned n = 2; n <= 4; n++) {
        g_autofree char *path = g_strdup_printf("/sgi-altix350/multi/ring-%u",
                                                n);

        qtest_add_data_func(path, GUINT_TO_POINTER(n), test_multi_ring);
    }
    qtest_add_func("/sgi-altix350/multi/dual-plane", test_multi_dual_plane);
    qtest_add_func("/sgi-altix350/multi/claims-wait-for-nasids",
                   test_multi_claims_wait_for_nasids);
    qtest_add_func("/sgi-altix350/multi/cable-down",
                   test_multi_cable_down);
    qtest_add_func("/sgi-altix350/multi/refusals", test_multi_refusals);
    qtest_add_func("/sgi-altix350/multi/risers", test_multi_risers);
    /* Layer the 5-to-8-module rings and 1-router plane under slow. */
    if (g_test_slow()) {
        for (unsigned n = 5; n <= 8; n++) {
            g_autofree char *path =
                g_strdup_printf("/sgi-altix350/multi/ring-%u", n);

            qtest_add_data_func(path, GUINT_TO_POINTER(n), test_multi_ring);
        }
        qtest_add_func("/sgi-altix350/multi/single-plane",
                       test_multi_single_plane);
    }
    ret = g_test_run();
    mm_shared_finish();
    unlink(image_path);
    for (unsigned i = 0; i < unimp_serial; i++) {
        g_autofree char *log = g_strdup_printf("%s/unimp-%u.log", directory, i);

        unlink(log);
    }
    g_free(unimp_log);
    unimp_log = NULL;
    rmdir(directory);
    g_free(image_path);
    return ret;
}

/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * LSI SAS1064 as the Altix 330 carries it: the SAS1068 model under the
 * 1064's PCI identity, plus the two configuration pages the PROM's driver
 * needs and the parent lacks. The manual page lists where the model departs
 * from the 330. A subtype with the same pages is the Altix 4700's SAS1068.
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "qemu/module.h"
#include "qapi/error.h"
#include "hw/pci/pci_device.h"
#include "hw/scsi/scsi.h"
#include "hw/scsi/mptsas.h"
#include "qom/object.h"

#define TYPE_SGI_MPTSAS1064 "mptsas1064"
#define SGI_MPTSAS1064_DEVICE_ID 0x0050
/* Not known for the 330; any value is accepted, 4 prints the plain name. */
#define SGI_MPTSAS1064_REVISION 0x04
#define TYPE_SGI_MPTSAS1068 "sgi-mptsas1068"

/* Approximations: a real part's values are unknown (see the manual page). */
#define SGI_TOTAL_NV_STORE 0x1000
#define SGI_BIOS1_IOC_SETTINGS 0x30
#define SGI_BIOS1_DEVICE_SETTINGS 0x0f
#define SGI_BIOS1_IO_TIMEOUT 10
/* MPI_BIOSPAGE1_PAGEVERSION, Linux lsi/mpi_cnfg.h. */
#define SGI_BIOS1_PAGE_VERSION 0x03
#define SGI_IOC0_PAGE_VERSION 0x01

typedef struct SgiMptsasWindow SgiMptsasWindow;
typedef struct SgiMptsas1064State SgiMptsas1064State;
typedef struct SgiMptsas1064Class SgiMptsas1064Class;

/* A 4-byte overlay on one register the model watches. */
struct SgiMptsasWindow {
    SgiMptsas1064State *dev;
    MemoryRegion *regs;
    hwaddr base;
    MemoryRegion mr;
};

struct SgiMptsas1064State {
    MPTSASState parent_obj;

    /* Indexed by PCI BAR: 0 is the I/O registers, 1 the memory ones. */
    MemoryRegion box[2];
    SgiMptsasWindow window[2][2];
};

struct SgiMptsas1064Class {
    PCIDeviceClass parent_class;
    void (*parent_realize)(PCIDevice *dev, Error **errp);
};

DECLARE_OBJ_CHECKERS(SgiMptsas1064State, SgiMptsas1064Class,
                     SGI_MPTSAS1064, TYPE_SGI_MPTSAS1064)

enum { PAGE_NONE, PAGE_IOC0, PAGE_BIOS1 };

static unsigned sgi_page_for(const MPIMsgConfig *req)
{
    switch (req->Action) {
    case MPI_CONFIG_ACTION_PAGE_HEADER:
    case MPI_CONFIG_ACTION_PAGE_READ_CURRENT:
    case MPI_CONFIG_ACTION_PAGE_DEFAULT:
    case MPI_CONFIG_ACTION_PAGE_READ_DEFAULT:
    case MPI_CONFIG_ACTION_PAGE_READ_NVRAM:
        break;
    default:
        return PAGE_NONE;
    }
    if (req->Function != MPI_FUNCTION_CONFIG) {
        return PAGE_NONE;
    }
    switch (req->PageType & MPI_CONFIG_PAGETYPE_MASK) {
    case MPI_CONFIG_PAGETYPE_IOC:
        return req->PageNumber == 0 ? PAGE_IOC0 : PAGE_NONE;
    case MPI_CONFIG_PAGETYPE_BIOS:
        return req->PageNumber == 1 ? PAGE_BIOS1 : PAGE_NONE;
    default:
        return PAGE_NONE;
    }
}

/* The parent's IOC Page 0 but for the NV store size; the PCI ids are its. */
static size_t sgi_build_ioc0(MPTSASState *s, uint8_t *p)
{
    PCIDeviceClass *pc = PCI_DEVICE_GET_CLASS(s);

    p[0] = SGI_IOC0_PAGE_VERSION;
    p[1] = 7;
    p[3] = MPI_CONFIG_PAGETYPE_IOC;
    stl_le_p(p + 4, SGI_TOTAL_NV_STORE);
    stw_le_p(p + 0xc, pc->vendor_id);
    stw_le_p(p + 0xe, pc->device_id);
    p[0x10] = pc->revision;
    stl_le_p(p + 0x14, pc->class_id);
    stw_le_p(p + 0x18, pc->subsystem_vendor_id);
    stw_le_p(p + 0x1a, pc->subsystem_id);
    return 0x1c;
}

static size_t sgi_build_bios1(uint8_t *p)
{
    p[0] = SGI_BIOS1_PAGE_VERSION;
    p[1] = 8;
    p[2] = 1;
    p[3] = MPI_CONFIG_PAGETYPE_BIOS;
    stl_le_p(p + 8, SGI_BIOS1_IOC_SETTINGS);
    stl_le_p(p + 0x10, SGI_BIOS1_DEVICE_SETTINGS);
    stw_le_p(p + 0x14, MPTSAS_NUM_PORTS);
    for (unsigned i = 0; i < 4; i++) {
        stw_le_p(p + 0x18 + 2 * i, SGI_BIOS1_IO_TIMEOUT);
    }
    return 0x20;
}

/* @req is in host byte order; the reply goes the parent's way. */
static void sgi_answer(MPTSASState *s, const MPIMsgConfig *req, unsigned page)
{
    uint8_t data[0x20] = { 0 };
    size_t len = page == PAGE_IOC0 ? sgi_build_ioc0(s, data)
                                   : sgi_build_bios1(data);
    uint32_t flags = req->PageBufferSGE.FlagsLength;
    uint32_t dmalen = flags & MPI_SGE_LENGTH_MASK;
    MPIMsgConfigReply reply = {
        .Action = req->Action,
        .Function = req->Function,
        .MsgLength = sizeof(reply) / 4,
        .MsgContext = req->MsgContext,
        .PageVersion = req->PageVersion,
        .PageLength = len / 4,
        .PageNumber = req->PageNumber,
        .PageType = req->PageType,
    };

    if (req->Action != MPI_CONFIG_ACTION_PAGE_HEADER &&
        req->Action != MPI_CONFIG_ACTION_PAGE_DEFAULT && dmalen) {
        uint64_t pa = (flags & MPI_SGE_FLAGS_64_BIT_ADDRESSING) ?
                      req->PageBufferSGE.u.Address64 :
                      req->PageBufferSGE.u.Address32;

        pci_dma_write(PCI_DEVICE(s), pa, data, MIN(len, dmalen));
    }
    mptsas_fix_config_reply_endianness(&reply);
    mptsas_reply(s, (MPIDefaultReply *)&reply);
}

/*
 * The windows skip the core's guard, or forwarding to the parent's regions
 * would trip it; this one covers the DMA against a buffer aimed at the BAR.
 */
static void sgi_guard(MPTSASState *s, bool engage)
{
    DEVICE(s)->mem_reentrancy_guard.engaged_in_io = engage;
}

/* A request-queue post: answer it here if it is one of our pages. */
static bool sgi_serve_post(MPTSASState *s, uint32_t val)
{
    MPIMsgConfig req;
    unsigned page = PAGE_NONE;

    if (s->state != MPI_IOC_STATE_OPERATIONAL ||
        s->request_post_head ==
        (s->request_post_tail + 1) % ARRAY_SIZE(s->request_post)) {
        return false;
    }
    sgi_guard(s, true);
    if (pci_dma_read(PCI_DEVICE(s), s->host_mfa_high_addr | (val & ~3),
                     &req, sizeof(req)) == MEMTX_OK) {
        mptsas_fix_config_endianness(&req);
        page = sgi_page_for(&req);
        if (page) {
            sgi_answer(s, &req, page);
        }
    }
    sgi_guard(s, false);
    return page != PAGE_NONE;
}

/* The last word of a handshake: answer it here if it completes our request. */
static bool sgi_serve_doorbell(MPTSASState *s, uint32_t val)
{
    MPIMsgConfig req;
    unsigned page;

    if (s->doorbell_state != DOORBELL_WRITE ||
        s->doorbell_cnt * 4 != sizeof(req) ||
        s->doorbell_idx != s->doorbell_cnt - 1) {
        return false;
    }
    memcpy(&req, s->doorbell_msg, sizeof(req) - 4);
    stl_le_p((uint8_t *)&req + sizeof(req) - 4, val);
    mptsas_fix_config_endianness(&req);
    page = sgi_page_for(&req);
    if (!page) {
        return false;
    }
    s->doorbell_msg[s->doorbell_idx++] = cpu_to_le32(val);
    sgi_guard(s, true);
    sgi_answer(s, &req, page);
    sgi_guard(s, false);
    return true;
}

static MemTxResult sgi_window_read(void *opaque, hwaddr addr, uint64_t *data,
                                   unsigned size, MemTxAttrs attrs)
{
    SgiMptsasWindow *w = opaque;

    return memory_region_dispatch_read(w->regs, w->base + addr, data,
                                       size_memop(size) | MO_LE, attrs);
}

static MemTxResult sgi_window_write(void *opaque, hwaddr addr, uint64_t val,
                                    unsigned size, MemTxAttrs attrs)
{
    SgiMptsasWindow *w = opaque;
    MPTSASState *s = MPT_SAS(w->dev);
    hwaddr reg = w->base + addr;

    if (!DEVICE(s)->mem_reentrancy_guard.engaged_in_io &&
        ((reg == MPI_REQUEST_POST_FIFO_OFFSET && sgi_serve_post(s, val)) ||
         (reg == MPI_DOORBELL_OFFSET && sgi_serve_doorbell(s, val)))) {
        return MEMTX_OK;
    }
    return memory_region_dispatch_write(w->regs, reg, val,
                                        size_memop(size) | MO_LE, attrs);
}

static const MemoryRegionOps sgi_window_ops = {
    .read_with_attrs = sgi_window_read,
    .write_with_attrs = sgi_window_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .impl = {
        .min_access_size = 4,
        .max_access_size = 4,
    },
};

/*
 * Put the parent's register region in a box of its size, with a window over
 * the doorbell and the request post, and give the box to the BAR.
 */
static void sgi_wrap_bar(SgiMptsas1064State *x, unsigned bar,
                         MemoryRegion *regs)
{
    static const hwaddr watched[2] = {
        MPI_DOORBELL_OFFSET, MPI_REQUEST_POST_FIFO_OFFSET
    };
    PCIIORegion *r = &PCI_DEVICE(x)->io_regions[bar];

    assert(r->memory == regs);
    memory_region_init(&x->box[bar], OBJECT(x),
                       bar ? "sgi-mptsas-mmio-box" : "sgi-mptsas-io-box",
                       r->size);
    memory_region_add_subregion(&x->box[bar], 0, regs);
    for (unsigned i = 0; i < 2; i++) {
        SgiMptsasWindow *w = &x->window[bar][i];

        w->dev = x;
        w->regs = regs;
        w->base = watched[i];
        memory_region_init_io(&w->mr, OBJECT(x), &sgi_window_ops, w,
                              "sgi-mptsas-window", 4);
        w->mr.disable_reentrancy_guard = true;
        memory_region_add_subregion_overlap(&x->box[bar], w->base, &w->mr, 1);
    }
    r->memory = &x->box[bar];
}

static void sgi_mptsas1064_realize(PCIDevice *dev, Error **errp)
{
    SgiMptsas1064Class *c = SGI_MPTSAS1064_GET_CLASS(dev);
    SgiMptsas1064State *x = SGI_MPTSAS1064(dev);
    MPTSASState *s = MPT_SAS(dev);
    Error *err = NULL;

    c->parent_realize(dev, &err);
    if (err) {
        error_propagate(errp, err);
        return;
    }
    sgi_wrap_bar(x, 0, &s->port_io);
    sgi_wrap_bar(x, 1, &s->mmio_io);
}

static void sgi_mptsas1064_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    PCIDeviceClass *pc = PCI_DEVICE_CLASS(oc);
    SgiMptsas1064Class *c = SGI_MPTSAS1064_CLASS(oc);

    c->parent_realize = pc->realize;
    pc->realize = sgi_mptsas1064_realize;
    pc->device_id = SGI_MPTSAS1064_DEVICE_ID;
    pc->revision = SGI_MPTSAS1064_REVISION;
    /* The PROM's PCI test expects vendor 0x1000; the id is a placeholder. */
    pc->subsystem_vendor_id = 0x1000;
    pc->subsystem_id = 0xffff;
    dc->desc = "LSI SAS 1064";
}

static const TypeInfo sgi_mptsas1064_info = {
    .name = TYPE_SGI_MPTSAS1064,
    .parent = TYPE_MPTSAS1068,
    .instance_size = sizeof(SgiMptsas1064State),
    .class_size = sizeof(SgiMptsas1064Class),
    .class_init = sgi_mptsas1064_class_init,
};

/* The identity lspci printed on a real Altix 4700. */
static void sgi_mptsas1068_class_init(ObjectClass *oc, const void *data)
{
    PCIDeviceClass *pc = PCI_DEVICE_CLASS(oc);

    pc->device_id = PCI_DEVICE_ID_LSI_SAS1068;
    pc->revision = 0x01;
    pc->subsystem_id = 0x1000;
    DEVICE_CLASS(oc)->desc = "LSI SAS 1068 of the SGI Altix 4700";
}

static const TypeInfo sgi_mptsas1068_info = {
    .name = TYPE_SGI_MPTSAS1068,
    .parent = TYPE_SGI_MPTSAS1064,
    .class_init = sgi_mptsas1068_class_init,
};

static void sgi_mptsas1064_register_types(void)
{
    type_register_static(&sgi_mptsas1064_info);
    type_register_static(&sgi_mptsas1068_info);
}

type_init(sgi_mptsas1064_register_types)

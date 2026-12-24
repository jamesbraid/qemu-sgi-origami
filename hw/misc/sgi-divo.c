/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI DIVO video board: one LINC PCI function (a video pipe) with its
 * memory window, mailbox, flash and packet ring, and a firmware stand-in
 * that answers the mailbox. Pipe 1 plays buffers out to a file sink; pipe 0
 * fills them from a file source, or with a made-up picture without one.
 *
 * The facts and the stand-in's limits are in
 * docs/system/mips/sgi/hardware/divo.rst; comments cite its section names.
 */

#include "qemu/osdep.h"
#include <math.h>
#include "hw/core/qdev-properties.h"
#include "hw/core/resettable.h"
#include "hw/pci/pci.h"
#include "hw/pci/pci_device.h"
#include "migration/vmstate.h"
#include "qapi/error.h"
#include "qemu/bitops.h"
#include "qemu/bswap.h"
#include "qemu/error-report.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "qemu/units.h"
#include "system/memory.h"
#include "hw/display/sgi/video-io.h"

#define TYPE_SGI_DIVO_LINC "sgi-divo-linc"
OBJECT_DECLARE_SIMPLE_TYPE(SGIDivoLincState, SGI_DIVO_LINC)

/* "Identity" and "Config space". */
#define LINC_VENDOR_ID          0x10a9
#define LINC_DEVICE_ID          0x0002
#define LINC_WINDOW_SIZE        (128 * MiB)
/* The board's status block, at the start of the host's packet buffer. */
#define STATUS_UST              0x00
#define STATUS_MSC              0x08
#define STATUS_CONSUMER         0x14

/* "Window map". */
#define MAILBOX_BASE            0x4400000
#define MAILBOX_SLOTS           32
#define MAILBOX_STRIDE          0x10000
#define VIP_BASE                0x4c00800
#define VIP_SIZE                0x10
#define VIP_ID                  0x000810a9
#define CTL_BASE                0x7800000
#define CTL_SIZE                0x20
#define CTL_CONTROL             0x00
#define CTL_CONTROL_BUSY       BIT(6)
#define CTL_STATUS              0x18
#define STATUS_INT              BIT(20)
#define STATUS_PANIC            BIT(21)
#define FLASH_BASE              0x7c00000
#define FLASH_SIZE              (512 * KiB)

/* "Flash". */
#define FLASH_ID                0x1fa4
#define FLASH_SECTOR_SHIFT      8
#define FLASH_ADDR_MASK         0x7fff
#define FLASH_CMD1              0x5555
#define FLASH_CMD2              0x2aaa

/* "Mailbox". */
#define OP_SHIFT                58
#define OP_WRITE_BYTE           0x00
#define OP_WRITE_WORD           0x02
#define OP_CONTROL              0x03
#define OP_RING_BASE            0x09
#define OP_RING_COUNT           0x0a
#define OP_RING_CONSUMED        0x0b
#define OP_BUFFER_BASE          0x0c
#define OP_CLOCK_OFFSET         0x0d
#define OP_READ_BYTE            0x10
#define OP_READ_HALF            0x11
#define OP_READ_WORD            0x12
#define OP_BLOCK_SEND           0x20
#define OP_DMA_BUFFER0          0x21
#define OP_LOAD_FIRST           0x23
#define OP_DMA_BUFFER1          0x24
#define OP_DMA_ABORT            0x26
#define OP_LOAD_AUDIO           0x28
#define CTL_INDEX_WIDTH         0x00
#define CTL_INDEX_FIELD_LINES   0x01
#define CTL_INDEX_ROW_DWORDS    0x02
#define CTL_INDEX_TIMING        0x03
#define CTL_INDEX_COMPRESSION   0x04
#define CTL_INDEX_FRAME_MODE    0x06
#define CTL_INDEX_DOMINANCE     0x07
#define CTL_INDEX_SDTI          0x0a
#define CTL_INDEX_DMA           0x13
#define CTL_INDEX_RASTER        0x17
/* "Starting a capture": the capture type, a frame of both fields or one. */
#define CAPTURE_FRAME           1
#define CAPTURE_FIELD           4
#define DMA_DESC_HEADER         0x50
#define DMA_PAGE_SIZE           (16 * KiB)
#define PKT_DMA_DONE            0x8000
#define PKT_CAPTURE_FAILED      0x80000000

/* "Packet ring". */
#define RING_ENTRIES            64
#define RING_ENTRY_SIZE         0x80
#define RING_VALID              0x7c
#define PKT_READ_REPLY          0x04000000
#define READ_UNALIGNED          14
#define READ_ADDR_BITS          26
/* "Pipe and direction": the strap bytes, as the bits 25:0 a read takes. */
#define STRAP_DIRECTION         (0x5000004 & MAKE_64BIT_MASK(0, READ_ADDR_BITS))
#define STRAP_DIRECTION_INPUT   BIT(0)
#define STRAP_PACKING           (0x7e08000 & MAKE_64BIT_MASK(0, READ_ADDR_BITS))
#define STRAP_PACKING_INPUT     BIT(7)
#define PKT_CONSUMER            0x01000000
#define PKT_BLOCK_DONE          0x08000000
#define PKT_VIDEO_PACKER_DONE   0x20000000
#define PKT_AUDIO_PACKER_DONE   0x40000000
#define BLOCK_UNIT              128
#define PENDING_MAX             128
/* A packet fills the entry's words 0 to 29; the board writes 30 and 31. */
#define PKT_WORDS               ((RING_VALID - 4) / 4)
/* A real board answers after its firmware runs, never inside the store. */
#define REPLY_DELAY_NS          100000
/* How often a board with a full ring looks for the host to have made room. */
#define RING_RETRY_NS           1000000

typedef enum {
    FLASH_IDLE,
    FLASH_UNLOCK1,
    FLASH_UNLOCK2,
    FLASH_ERASE1,
    FLASH_ERASE2,
    FLASH_ERASE3,
} FlashState;

struct SGIDivoLincState {
    PCIDevice parent_obj;

    MemoryRegion window;
    MemoryRegion ram;
    MemoryRegion mailbox;
    MemoryRegion vip;
    MemoryRegion ctl;
    MemoryRegion flash_mr;

    uint32_t ctl_reg[CTL_SIZE / 4];
    uint32_t vip_reg[VIP_SIZE / 4];
    uint32_t mailbox_hi;
    uint64_t status_base;
    bool status_set;
    uint64_t ring_base;
    uint32_t ring_next;
    bool ring_set;
    bool ring_stalled;
    QEMUTimer *reply_timer;
    uint32_t pending_count;
    uint32_t pending[PENDING_MAX][PKT_WORDS];

    uint8_t pipe;
    Object *out_sink;
    /* The input pipe's picture, when a source is linked. */
    Object *in_source;
    /* The source frame a field capture is taking its fields from. */
    const SGIVideoFrame *cap_src;
    uint64_t in_pos;
    uint32_t control[64];
    bool dma_on;
    bool dma_stopping;
    uint64_t desc[2];
    uint32_t desc_count;
    QEMUTimer *frame_timer;
    uint64_t msc;

    uint8_t flash[FLASH_SIZE];
    uint32_t flash_state;
    bool flash_id_mode;
    bool flash_program;
    uint32_t flash_sector;
};

static void divo_update_irq(SGIDivoLincState *s)
{
    pci_set_irq(PCI_DEVICE(s), !!(s->ctl_reg[CTL_STATUS / 4] & STATUS_INT));
}

/*
 * "Packet ring": one packet, valid dword last; 0x78 is left as the host set
 * it. False if the entry is still unread: the caller keeps the packet.
 */
static bool divo_post_now(SGIDivoLincState *s, const uint32_t *w)
{
    PCIDevice *pdev = PCI_DEVICE(s);
    hwaddr entry = s->ring_base + (hwaddr)s->ring_next * RING_ENTRY_SIZE;
    uint8_t body[RING_VALID - 4] = { 0 };
    uint32_t valid;

    if (!s->ring_set) {
        /* The model's own reply with nowhere to go, not a guest mistake. */
        qemu_log_mask(LOG_UNIMP, "sgi-divo: packet 0x%x before the "
                      "host announced the ring\n", w[0]);
        return true;
    }
    if (pci_dma_read(pdev, entry + RING_VALID, &valid, 4) != MEMTX_OK) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-divo: DMA from ring entry %u "
                      "failed\n", s->ring_next);
        return true;
    }
    if (valid) {
        if (!s->ring_stalled) {
            qemu_log_mask(LOG_GUEST_ERROR, "sgi-divo: ring entry %u is not "
                          "free; packet 0x%x held\n", s->ring_next, w[0]);
        }
        s->ring_stalled = true;
        return false;
    }
    s->ring_stalled = false;
    for (int i = 0; i < PKT_WORDS; i++) {
        stl_le_p(body + 4 * i, w[i]);
    }
    stl_le_p(&valid, 1);
    if (pci_dma_write(pdev, entry, body, sizeof(body)) != MEMTX_OK ||
        pci_dma_write(pdev, entry + RING_VALID, &valid, 4) != MEMTX_OK) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-divo: DMA to ring entry %u "
                      "failed\n", s->ring_next);
        return true;
    }
    s->ring_next = (s->ring_next + 1) % RING_ENTRIES;
    s->ctl_reg[CTL_STATUS / 4] |= STATUS_INT;
    divo_update_irq(s);
    return true;
}

static void divo_reply_fire(void *opaque)
{
    SGIDivoLincState *s = opaque;
    uint32_t i = 0;

    while (i < s->pending_count && divo_post_now(s, s->pending[i])) {
        i++;
    }
    s->pending_count -= i;
    memmove(s->pending, s->pending[i],
            s->pending_count * sizeof(s->pending[0]));
    if (s->pending_count) {
        timer_mod(s->reply_timer,
                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + RING_RETRY_NS);
    }
}

static void divo_postn(SGIDivoLincState *s, const uint32_t *w)
{
    if (s->pending_count == PENDING_MAX) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-divo: reply 0x%x dropped, %d "
                      "replies are already waiting%s\n", w[0], PENDING_MAX,
                      s->ring_stalled ? " for the host to read its full ring"
                                      : "");
        return;
    }
    memcpy(s->pending[s->pending_count], w, sizeof(uint32_t) * PKT_WORDS);
    if (!s->pending_count++) {
        timer_mod(s->reply_timer,
                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + REPLY_DELAY_NS);
    }
}

static void divo_post(SGIDivoLincState *s, uint32_t type, uint32_t w1,
                      uint32_t w2)
{
    uint32_t w[PKT_WORDS] = { type, w1, w2 };

    divo_postn(s, w);
}

/* Address >> 7 in bits 40:0, bits 62:56 in 47:41; bit 63 is implied. */
static uint64_t divo_dma_address(uint64_t word)
{
    return (extract64(word, 0, 41) << 7) | (extract64(word, 41, 7) << 56) |
           BIT_ULL(63);
}

/* A 32-bit word of the status block, as the host reads it. */
static void divo_status_put(SGIDivoLincState *s, unsigned off, uint32_t val)
{
    uint8_t buf[4];

    if (!s->status_set) {
        return;
    }
    stl_le_p(buf, val);
    if (pci_dma_write(PCI_DEVICE(s), s->status_base + off, buf, 4) !=
        MEMTX_OK) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-divo: DMA to the status block "
                      "failed\n");
    }
}

static void divo_status_put64(SGIDivoLincState *s, unsigned off, uint64_t val)
{
    divo_status_put(s, off, val >> 32);
    divo_status_put(s, off + 4, val);
}

static void divo_read_block(SGIDivoLincState *s, uint64_t word, size_t len)
{
    g_autofree uint8_t *buf = g_malloc(len);

    if (pci_dma_read(PCI_DEVICE(s), divo_dma_address(word), buf, len) !=
        MEMTX_OK) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-divo: DMA read of a block at "
                      "0x%" PRIx64 " failed\n", divo_dma_address(word));
    }
}

/* The two 32-bit halves of a doubleword in a DMA buffer, host word order. */
static uint64_t divo_dma_u64(const uint8_t *p)
{
    return ((uint64_t)(uint32_t)ldl_le_p(p) << 32) | (uint32_t)ldl_le_p(p + 4);
}

/* Bytes in a row of memory: control word 2 in dwords, else 16 bits a pixel. */
static unsigned divo_row_bytes(SGIDivoLincState *s)
{
    unsigned dwords = s->control[CTL_INDEX_ROW_DWORDS];

    return dwords ? dwords * 4 : (s->control[CTL_INDEX_WIDTH] * 2);
}

/*
 * The frame the controls describe: N lines in each of two fields, or one
 * field's N lines when the capture-type control says so.
 */
static bool divo_format(SGIDivoLincState *s, SGIVideoFormat *fmt)
{
    unsigned lines = s->control[CTL_INDEX_FIELD_LINES];

    fmt->width = s->control[CTL_INDEX_WIDTH];
    fmt->height = s->control[CTL_INDEX_FRAME_MODE] == CAPTURE_FRAME ?
                  2 * lines : lines;
    fmt->fields = fmt->height == 2 * lines ? SGI_VIDEO_TFF :
                  SGI_VIDEO_PROGRESSIVE;
    fmt->depth = 8;
    fmt->rate_num = lines == 243 ? 30000 : 25;
    fmt->rate_den = lines == 243 ? 1001 : 1;
    return sgi_video_format_valid(fmt);
}

/*
 * An RGB row (R, G, B, then an alpha byte for 4 bytes a pixel) as limited
 * range BT.601 4:2:2, the chroma of a pair averaged.
 */
static void divo_rgb_row(SGIVideoFrame *f, unsigned y, const uint8_t *px,
                         unsigned bytes)
{
    size_t at = (size_t)y * f->fmt.width;

    for (unsigned x = 0; x < f->fmt.width; x += 2) {
        double cb = 0, cr = 0;

        for (unsigned k = 0; k < 2; k++) {
            const uint8_t *p = px + (x + k) * bytes;
            double r = p[0], g = p[1], b = p[2];

            f->y[at + x + k] = lround(16 + (65.481 * r + 128.553 * g +
                                            24.966 * b) / 255);
            cb += 128 + (-37.797 * r - 74.203 * g + 112.0 * b) / 255;
            cr += 128 + (112.0 * r - 93.786 * g - 18.214 * b) / 255;
        }
        f->cb[(at + x) / 2] = lround(cb / 2);
        f->cr[(at + x) / 2] = lround(cr / 2);
    }
}

static void divo_play_frame(SGIDivoLincState *s, uint64_t word)
{
    PCIDevice *pdev = PCI_DEVICE(s);
    uint64_t desc = divo_dma_address(word);
    unsigned pages = extract64(word, 49, 9);
    g_autofree uint8_t *list = g_malloc(pages * 8 + 8);
    g_autofree uint8_t *data = g_malloc(pages * DMA_PAGE_SIZE + 1);
    SGIVideoFormat fmt;
    SGIVideoFrame *f;
    size_t row;
    unsigned bpp, i;

    if (!s->out_sink) {
        return;
    }
    if (!divo_format(s, &fmt)) {
        qemu_log_mask(LOG_UNIMP, "sgi-divo: a frame of %u by %u is not "
                      "played\n", fmt.width, fmt.height);
        return;
    }
    row = divo_row_bytes(s);
    bpp = row * 8 / fmt.width;
    if (row * 8 != fmt.width * bpp ||
        (bpp != 16 && bpp != 24 && bpp != 32) ||
        pages != DIV_ROUND_UP(row * fmt.height, DMA_PAGE_SIZE)) {
        qemu_log_mask(LOG_UNIMP, "sgi-divo: a buffer of %u pages with rows of "
                      "%zu bytes is not played\n", pages, row);
        return;
    }
    if (pci_dma_read(pdev, desc + DMA_DESC_HEADER, list, pages * 8) !=
        MEMTX_OK) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-divo: DMA descriptor at 0x%"
                      PRIx64 " unreadable\n", desc);
        return;
    }
    for (i = 0; i < pages; i++) {
        uint64_t page = divo_dma_u64(list + 8 * i);

        if (pci_dma_read(pdev, page, data + i * DMA_PAGE_SIZE,
                         DMA_PAGE_SIZE) != MEMTX_OK) {
            qemu_log_mask(LOG_GUEST_ERROR, "sgi-divo: page %u at 0x%"
                          PRIx64 " unreadable\n", i, page);
            return;
        }
    }
    /* The Bridge's word-value window reverses the bytes of each dword. */
    for (i = 0; i < pages * DMA_PAGE_SIZE; i += 4) {
        stl_he_p(data + i, bswap32(ldl_he_p(data + i)));
    }
    f = sgi_video_frame_new(&fmt);
    for (i = 0; i < fmt.height; i++) {
        if (bpp == 16) {
            sgi_video_unpack_row(SGI_PACK_8, data + i * row, f, i);
        } else {
            divo_rgb_row(f, i, data + i * row, bpp / 8);
        }
    }
    sgi_video_sink_put_frame(s->out_sink, f);
    sgi_video_frame_free(f);
}

/*
 * "Capture buffer": the packings a capture writes. The host's packing is
 * never sent to the board, so the row length picks one (an approximation);
 * only those with a layout the guide draws and no alpha slot are offered.
 */
typedef enum {
    CAP_Y0,
    CAP_Y1,
    CAP_CB,
    CAP_CR,
    CAP_R,
    CAP_G,
    CAP_B,
} CapComp;

typedef struct {
    uint8_t comp;
    uint8_t bits;
    /* Bits of "p" after the component: a copy of its top bits. */
    uint8_t pad;
} CapSlot;

typedef struct {
    const char *name;
    unsigned group_pixels;
    unsigned group_dwords;
    /* The layout's smallest repeat, a whole number of bytes. */
    unsigned repeat_pixels;
    unsigned nslots;
    CapSlot slots[4];
} CapPacking;

static const CapPacking cap_packings[] = {
    { "4_8", 4, 1, 1, 1, { { CAP_Y0, 8, 0 } } },
    { "444_8", 4, 3, 1, 3, { { CAP_R, 8, 0 }, { CAP_G, 8, 0 },
                             { CAP_B, 8, 0 } } },
    { "R242_8", 2, 1, 2, 4, { { CAP_CB, 8, 0 }, { CAP_Y0, 8, 0 },
                              { CAP_CR, 8, 0 }, { CAP_Y1, 8, 0 } } },
    { "R242_10", 8, 5, 2, 4, { { CAP_CB, 10, 0 }, { CAP_Y0, 10, 0 },
                               { CAP_CR, 10, 0 }, { CAP_Y1, 10, 0 } } },
    { "R242_10_in_16_L", 2, 2, 2, 4, { { CAP_CB, 10, 6 }, { CAP_Y0, 10, 6 },
                                       { CAP_CR, 10, 6 }, { CAP_Y1, 10, 6 } } },
};

static const CapPacking *divo_cap_packing(unsigned width, unsigned dwords)
{
    for (int i = 0; i < ARRAY_SIZE(cap_packings); i++) {
        const CapPacking *p = &cap_packings[i];

        if (width % p->group_pixels == 0 &&
            dwords == width / p->group_pixels * p->group_dwords) {
            return p;
        }
    }
    return NULL;
}

/* Where a capture row's samples come from: the source's row, else the ramp. */
typedef struct {
    const SGIVideoFrame *src;
    unsigned row;
    unsigned line, field;
} CapLine;

/*
 * The model's picture: a ramp of CCIR 601 YCbCr that differs by field and
 * line (an approximation). A linked source's samples replace it, top 8 bits.
 */
static unsigned cap_ycc(CapComp comp, unsigned x, const CapLine *l)
{
    if (l->src) {
        const SGIVideoFrame *f = l->src;
        size_t at = (size_t)l->row * f->fmt.width + x;
        unsigned shift = f->fmt.depth - 8;

        switch (comp) {
        case CAP_Y0:
            return f->y[at] >> shift;
        case CAP_Y1:
            return f->y[at + 1] >> shift;
        case CAP_CB:
            return f->cb[at / 2] >> shift;
        default:
            return f->cr[at / 2] >> shift;
        }
    }
    switch (comp) {
    case CAP_Y0:
        return 16 + (x * 7 + l->line * 3 + l->field * 100) % 220;
    case CAP_Y1:
        return 16 + ((x + 1) * 7 + l->line * 3 + l->field * 100) % 220;
    case CAP_CB:
        return 16 + (x / 2 * 5 + l->line + l->field * 40) % 225;
    default:
        return 16 + (x / 2 * 3 + l->line * 2 + l->field * 60) % 225;
    }
}

static unsigned cap_clamp(double v)
{
    return v < 0 ? 0 : v > 255 ? 255 : lround(v);
}

/* RGB is the pixel's YCbCr through the playout matrix's inverse. */
static unsigned cap_sample(CapComp comp, unsigned x, const CapLine *l)
{
    double y, cb, cr;

    if (comp < CAP_R) {
        return cap_ycc(comp, x, l);
    }
    y = 1.16438 * ((int)cap_ycc(CAP_Y0, x, l) - 16);
    cb = (int)cap_ycc(CAP_CB, x, l) - 128;
    cr = (int)cap_ycc(CAP_CR, x, l) - 128;
    switch (comp) {
    case CAP_R:
        return cap_clamp(y + 1.59603 * cr);
    case CAP_G:
        return cap_clamp(y - 0.39176 * cb - 0.81297 * cr);
    default:
        return cap_clamp(y + 2.01723 * cb);
    }
}

/* Bits from the most significant down, a byte's top bit first. */
static void cap_put_bits(uint8_t *row, unsigned pos, unsigned n, uint32_t v)
{
    while (n--) {
        if ((v >> n) & 1) {
            row[pos / 8] |= 0x80 >> (pos % 8);
        }
        pos++;
    }
}

static void divo_cap_row(const CapPacking *p, uint8_t *row, unsigned width,
                         const CapLine *l)
{
    unsigned pos = 0;

    for (unsigned x = 0; x < width; x += p->repeat_pixels) {
        for (unsigned i = 0; i < p->nslots; i++) {
            const CapSlot *sl = &p->slots[i];
            unsigned v = cap_sample(sl->comp, x, l);

            /* A 10-bit component takes the 8-bit one's top bits again. */
            v = (v << (sl->bits - 8)) | (v >> (16 - sl->bits));
            cap_put_bits(row, pos, sl->bits, v);
            pos += sl->bits;
            cap_put_bits(row, pos, sl->pad, v >> (sl->bits - sl->pad));
            pos += sl->pad;
        }
    }
}

/* "Fields, rows and lines": true when this field takes the odd rows. */
static bool divo_field_odd_rows(SGIDivoLincState *s, uint64_t count)
{
    bool dominance0 = s->control[CTL_INDEX_DOMINANCE] == 0;
    bool line525 = s->control[CTL_INDEX_TIMING] == 0;

    return (dominance0 != line525) != ((count & 1) == 0);
}

/*
 * The linked source's frame for this buffer: one a frame, one a pair of
 * fields. False, with the reason logged, if its raster is not the capture's.
 */
static bool divo_source_frame(SGIDivoLincState *s, unsigned width,
                              unsigned height)
{
    if (!s->cap_src || s->control[CTL_INDEX_FRAME_MODE] == CAPTURE_FRAME ||
        !(s->msc & 1)) {
        s->cap_src = sgi_video_source_next(s->in_source);
    }
    if (!s->cap_src) {
        qemu_log_mask(LOG_UNIMP, "sgi-divo: the in-source has no frame to "
                      "capture\n");
        return false;
    }
    if (s->cap_src->fmt.width != width || s->cap_src->fmt.height != height) {
        qemu_log_mask(LOG_UNIMP, "sgi-divo: the in-source is %u by %u, not "
                      "the %u by %u the capture asks for\n",
                      s->cap_src->fmt.width, s->cap_src->fmt.height, width,
                      height);
        return false;
    }
    return true;
}

/*
 * "Capture buffer", "Fields, rows and lines": fill the buffer a mailbox word
 * names. False, with the reason logged, when the controls name a capture the
 * model does not make; *bytes is what was written.
 */
static bool divo_capture_frame(SGIDivoLincState *s, uint64_t word,
                               uint32_t *bytes)
{
    PCIDevice *pdev = PCI_DEVICE(s);
    uint64_t desc = divo_dma_address(word);
    unsigned pages = extract64(word, 49, 9);
    unsigned type = s->control[CTL_INDEX_FRAME_MODE];
    unsigned width = s->control[CTL_INDEX_WIDTH];
    unsigned lines = s->control[CTL_INDEX_FIELD_LINES];
    unsigned dwords = s->control[CTL_INDEX_ROW_DWORDS];
    const CapPacking *pk;
    g_autofree uint8_t *list = NULL;
    g_autofree uint8_t *data = NULL;
    uint64_t size, row_bytes;
    unsigned fields, i;

    *bytes = 0;
    if (type != CAPTURE_FRAME && type != CAPTURE_FIELD) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-divo: capture type %u is neither "
                      "a frame nor a field\n", type);
        return false;
    }
    if (s->control[CTL_INDEX_TIMING] > 1) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-divo: video standard %u is neither "
                      "525-line nor 625-line\n", s->control[CTL_INDEX_TIMING]);
        return false;
    }
    if (s->control[CTL_INDEX_DOMINANCE] > 1) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-divo: field dominance %u is "
                      "neither 0 nor 1\n", s->control[CTL_INDEX_DOMINANCE]);
        return false;
    }
    if (s->control[CTL_INDEX_COMPRESSION] || s->control[CTL_INDEX_RASTER]) {
        qemu_log_mask(LOG_UNIMP, "sgi-divo: a compressed or raster capture "
                      "is not modelled\n");
        return false;
    }
    pk = divo_cap_packing(width, dwords);
    if (!width || !lines || !pk) {
        qemu_log_mask(LOG_UNIMP, "sgi-divo: a capture of %u pixels in rows of "
                      "%u dwords has no packing the model writes\n", width,
                      dwords);
        return false;
    }
    fields = type == CAPTURE_FRAME ? 2 : 1;
    row_bytes = dwords * 4ULL;
    size = fields * lines * row_bytes;
    if (pages != DIV_ROUND_UP(size, DMA_PAGE_SIZE)) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-divo: a buffer of %u pages for a "
                      "capture of %" PRIu64 " bytes\n", pages, size);
        return false;
    }
    if (s->in_source && !divo_source_frame(s, width, 2 * lines)) {
        return false;
    }
    list = g_malloc(pages * 8);
    data = g_malloc0(size);
    if (pci_dma_read(pdev, desc + DMA_DESC_HEADER, list, pages * 8) !=
        MEMTX_OK) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-divo: DMA descriptor at 0x%"
                      PRIx64 " unreadable\n", desc);
        return false;
    }
    for (unsigned f = 0; f < fields; f++) {
        uint64_t count = s->msc + f;
        bool odd = divo_field_odd_rows(s, count);

        for (unsigned k = 0; k < lines; k++) {
            unsigned r = fields == 2 ? 2 * k + odd : k;
            /* A woven source frame: this field's line k is its row 2k + odd. */
            CapLine l = { s->in_source ? s->cap_src : NULL, 2 * k + odd, k,
                          count & 1 };

            divo_cap_row(pk, data + r * row_bytes, width, &l);
        }
    }
    /*
     * Approximation: the page rates a capture buffer's byte order unknown.
     * Reversing each dword, as playout undoes it, gives the guide's layout.
     */
    for (i = 0; i < size; i += 4) {
        stl_he_p(data + i, bswap32(ldl_he_p(data + i)));
    }
    for (i = 0; i < pages; i++) {
        uint64_t page = divo_dma_u64(list + 8 * i);
        uint64_t off = (uint64_t)i * DMA_PAGE_SIZE;

        if (pci_dma_write(pdev, page, data + off,
                          MIN(DMA_PAGE_SIZE, size - off)) != MEMTX_OK) {
            qemu_log_mask(LOG_GUEST_ERROR, "sgi-divo: page %u at 0x%"
                          PRIx64 " unwritable\n", i, page);
            return false;
        }
    }
    *bytes = size;
    return true;
}

/*
 * "The completion packet": the words past the common ones. The VITC is made
 * up: a time code counting frames from the start of the stream as non-drop
 * (an approximation; the page gives no source for it). The SDTI status word
 * stays 0.
 */
static void divo_capture_words(SGIDivoLincState *s, uint32_t *w)
{
    bool line625 = s->control[CTL_INDEX_TIMING] == 1;
    uint64_t frames = s->msc / 2;
    unsigned fps = line625 ? 25 : 30;

    w[7] = 1;
    w[9] = frames / fps / 3600 % 24;
    w[10] = frames / fps / 60 % 60;
    w[11] = frames / fps % 60;
    w[12] = frames % fps;
    w[13] = line625 ? 0x204 : 0x102;
    w[23] = s->control[CTL_INDEX_SDTI] != 0;
}

static int64_t divo_frame_ns(SGIDivoLincState *s)
{
    bool line525 = s->pipe ? s->control[CTL_INDEX_FIELD_LINES] == 243 :
                             s->control[CTL_INDEX_TIMING] == 0;
    int64_t frame = line525 ? NANOSECONDS_PER_SECOND * 1001 / 30000 :
                              NANOSECONDS_PER_SECOND / 25;

    /* The input pipe completes a buffer for each field in field mode. */
    if (!s->pipe && s->control[CTL_INDEX_FRAME_MODE] != CAPTURE_FRAME) {
        return frame / 2;
    }
    return frame;
}

static void divo_arm_frame(SGIDivoLincState *s)
{
    if (s->dma_on && s->desc_count && !timer_pending(s->frame_timer)) {
        timer_mod(s->frame_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  divo_frame_ns(s));
    }
}

/* A stream, like a reset, takes the source's first frame first. */
static void divo_rewind_source(SGIDivoLincState *s)
{
    s->cap_src = NULL;
    if (s->in_source) {
        SGI_VIDEO_SOURCE_GET_CLASS(s->in_source)->seek(s->in_source, 0);
    }
}

static void divo_control(SGIDivoLincState *s, unsigned index, uint32_t val)
{
    s->control[index] = val & 0xffff;
    if (index == CTL_INDEX_DMA) {
        /* Clearing bit 0 lets the queued buffers finish, then stops. */
        if (!s->dma_on && (val & 1)) {
            s->msc = 0;
            divo_rewind_source(s);
        }
        s->dma_on |= val & 1;
        s->dma_stopping = !(val & 1);
        /* Buffers queued before the start play from it. */
        divo_arm_frame(s);
    }
}

/* A report trailing posted packets names an unread entry: keep our place. */
static void divo_ring_consumed(SGIDivoLincState *s, uint64_t word)
{
    uint32_t next = ((uint32_t)word + 1) % RING_ENTRIES;
    uint32_t valid = 0;

    if (s->ring_set) {
        pci_dma_read(PCI_DEVICE(s), s->ring_base + (hwaddr)next *
                     RING_ENTRY_SIZE + RING_VALID, &valid, 4);
    }
    if (!valid) {
        s->ring_next = next;
    }
}

/* A command word the host sent by itself or in a block. */
static void divo_exec_word(SGIDivoLincState *s, uint64_t word)
{
    /* Board writes are accepted and dropped, as the page says. */
    if ((word >> OP_SHIFT) == OP_CONTROL) {
        divo_control(s, extract64(word, 52, 6), word);
    }
}

static void divo_frame_tick(void *opaque)
{
    SGIDivoLincState *s = opaque;
    uint64_t word;
    unsigned slot;
    uint32_t w[PKT_WORDS] = { PKT_DMA_DONE };
    uint64_t ust = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    if (!s->dma_on) {
        return;
    }
    if (s->dma_stopping && !s->desc_count) {
        s->dma_on = false;
        return;
    }
    divo_status_put64(s, STATUS_UST, ust);
    divo_status_put64(s, STATUS_MSC, s->msc);
    if (s->desc_count) {
        word = s->desc[0];
        s->desc[0] = s->desc[1];
        s->desc_count--;
        slot = (word >> OP_SHIFT) == OP_DMA_BUFFER1;
        /* "Pipe and direction": pipe 0 captures, pipe 1 plays out. */
        if (s->pipe) {
            divo_play_frame(s, word);
        } else if (divo_capture_frame(s, word, &w[6])) {
            divo_capture_words(s, w);
        } else {
            w[0] = PKT_CAPTURE_FAILED;
        }
        w[1] = slot;
        w[2] = ust >> 32;
        w[3] = ust;
        w[4] = s->msc >> 32;
        w[5] = s->msc;
        divo_postn(s, w);
    }
    /* The firmware's count goes up by 2 for a frame and by 1 for a field. */
    s->msc += s->control[CTL_INDEX_FRAME_MODE] == CAPTURE_FRAME ? 2 : 1;
    timer_mod(s->frame_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
              divo_frame_ns(s));
}

static void divo_dma_queue(SGIDivoLincState *s, uint64_t word)
{
    if (s->desc_count == 2) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-divo: DMA descriptor with both "
                      "buffers busy dropped\n");
        return;
    }
    s->desc[s->desc_count++] = word;
    divo_arm_frame(s);
}

static void divo_block_exec(SGIDivoLincState *s, uint64_t word, size_t len)
{
    g_autofree uint8_t *buf = g_malloc(len);
    size_t i;

    if (pci_dma_read(PCI_DEVICE(s), divo_dma_address(word), buf, len) !=
        MEMTX_OK) {
        qemu_log_mask(LOG_GUEST_ERROR, "sgi-divo: DMA read of a block at "
                      "0x%" PRIx64 " failed\n", divo_dma_address(word));
        return;
    }
    for (i = 0; i + 8 <= len; i += 8) {
        divo_exec_word(s, divo_dma_u64(buf + i));
    }
}

/*
 * 0 but for the input pipe's straps; a wider read of one is logged, as the
 * page gives no byte lane for it.
 */
static uint32_t divo_board_read(SGIDivoLincState *s, uint32_t addr,
                                unsigned size)
{
    static const struct {
        uint32_t addr;
        uint32_t input;
    } straps[] = {
        { STRAP_DIRECTION, STRAP_DIRECTION_INPUT },
        { STRAP_PACKING, STRAP_PACKING_INPUT },
    };

    for (int i = 0; i < ARRAY_SIZE(straps); i++) {
        if (size == 1 && addr == straps[i].addr) {
            return s->pipe ? 0 : straps[i].input;
        }
        if (addr <= straps[i].addr && straps[i].addr < addr + size) {
            qemu_log_mask(LOG_UNIMP, "sgi-divo: a read of %u bytes at 0x%x "
                          "covers a strap byte, which reads 0 to it\n",
                          size, addr);
        }
    }
    return 0;
}

/*
 * "Firmware stand-in": a register read. Code 14 leaves the value unwritten in
 * the firmware; the model sends 0.
 */
static void divo_read(SGIDivoLincState *s, unsigned op, uint64_t word)
{
    unsigned size = op == OP_READ_WORD ? 4 : 1 << (op - OP_READ_BYTE);
    uint32_t addr = extract64(word, 0, READ_ADDR_BITS);

    if (op == OP_READ_HALF) {
        qemu_log_mask(LOG_UNIMP, "sgi-divo: halfword read at 0x%x: no caller "
                      "was seen\n", addr);
    }
    if (addr & (size - 1)) {
        divo_post(s, PKT_READ_REPLY, 0, READ_UNALIGNED);
    } else {
        divo_post(s, PKT_READ_REPLY, divo_board_read(s, addr, size), 0);
    }
}

/* "Firmware stand-in": the whole of the board's answer to a command word. */
static void divo_command(SGIDivoLincState *s, unsigned slot, uint64_t word)
{
    unsigned op = word >> OP_SHIFT;
    unsigned scratch = extract64(word, 49, 2);

    divo_status_put(s, STATUS_CONSUMER, slot);
    /* The host's writer sleeps until the board reports its progress. */
    if (op != OP_RING_BASE && op != OP_RING_CONSUMED) {
        divo_post(s, PKT_CONSUMER, slot, 0);
    }
    switch (op) {
    case OP_WRITE_BYTE:
    case OP_WRITE_WORD:
    case OP_CONTROL:
        divo_exec_word(s, word);
        break;
    case OP_BUFFER_BASE:
        s->status_base = divo_dma_address(word);
        s->status_set = true;
        divo_status_put(s, STATUS_CONSUMER, slot);
        break;
    case OP_RING_COUNT:
    case OP_CLOCK_OFFSET:
        break;
    case OP_RING_BASE:
        s->ring_base = divo_dma_address(word);
        s->ring_next = 0;
        s->ring_set = true;
        s->ring_stalled = false;
        /* Packets held for the old ring answered it. */
        s->pending_count = 0;
        divo_post(s, PKT_CONSUMER, slot, 0);
        break;
    case OP_RING_CONSUMED:
        divo_ring_consumed(s, word);
        break;
    case OP_READ_BYTE:
    case OP_READ_HALF:
    case OP_READ_WORD:
        divo_read(s, op, word);
        break;
    case OP_BLOCK_SEND:
        divo_block_exec(s, word, extract64(word, 51, 7) * 8);
        divo_post(s, PKT_BLOCK_DONE, 0, scratch);
        break;
    case OP_DMA_BUFFER0:
    case OP_DMA_BUFFER1:
        divo_dma_queue(s, word);
        break;
    case OP_DMA_ABORT:
        s->desc_count = 0;
        s->dma_on = false;
        s->dma_stopping = false;
        timer_del(s->frame_timer);
        break;
    case OP_LOAD_FIRST:
    case OP_LOAD_FIRST + 2:
    case OP_LOAD_FIRST + 4:
    case OP_LOAD_AUDIO:
        divo_read_block(s, word, BLOCK_UNIT);
        divo_post(s, op == OP_LOAD_AUDIO ? PKT_AUDIO_PACKER_DONE :
                  PKT_VIDEO_PACKER_DONE, scratch, 0);
        break;
    default:
        qemu_log_mask(LOG_UNIMP, "sgi-divo: mailbox opcode 0x%x dropped\n",
                      op);
        break;
    }
}

static MemTxResult mailbox_write(void *opaque, hwaddr addr, uint64_t val,
                                 unsigned size, MemTxAttrs attrs)
{
    SGIDivoLincState *s = opaque;
    unsigned slot = addr / MAILBOX_STRIDE;
    unsigned off = addr % MAILBOX_STRIDE;

    if (size == 4 && off == 0) {
        s->mailbox_hi = val;
    } else if (size == 4 && off == 4) {
        divo_command(s, slot, ((uint64_t)s->mailbox_hi << 32) | val);
    } else {
        qemu_log_mask(LOG_UNIMP, "sgi-divo: mailbox write of %u bytes at "
                      "0x%" HWADDR_PRIx " ignored\n", size, addr);
    }
    return MEMTX_OK;
}

static uint64_t mailbox_read(void *opaque, hwaddr addr, unsigned size)
{
    qemu_log_mask(LOG_UNIMP, "sgi-divo: mailbox read at 0x%" HWADDR_PRIx
                  "\n", addr);
    return 0;
}

/* The Bridge splits a doubleword to this 32-bit window into word cycles. */
static uint32_t block_word(SGIDivoLincState *s, uint32_t *regs, hwaddr off)
{
    if (regs == s->ctl_reg && off == CTL_CONTROL) {
        return regs[0] & ~CTL_CONTROL_BUSY;
    }
    if (regs == s->vip_reg && off == 0) {
        return VIP_ID;
    }
    return regs[off / 4];
}

static uint64_t ctl_read(void *opaque, hwaddr addr, unsigned size)
{
    SGIDivoLincState *s = opaque;

    return block_word(s, s->ctl_reg, addr);
}

static void ctl_write_word(SGIDivoLincState *s, hwaddr off, uint32_t val)
{
    uint32_t *reg = &s->ctl_reg[off / 4];

    switch (off) {
    case CTL_CONTROL:
        *reg = val;
        break;
    case CTL_STATUS:
        /* Bit 20 is write-1-to-clear and the interrupt line; 21 never sets. */
        *reg = (*reg & (STATUS_INT | STATUS_PANIC) & ~val) |
               (val & ~(STATUS_INT | STATUS_PANIC));
        divo_update_irq(s);
        break;
    default:
        *reg = val;
        break;
    }
}

static void ctl_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    SGIDivoLincState *s = opaque;

    ctl_write_word(s, addr, val);
}

static uint64_t vip_read(void *opaque, hwaddr addr, unsigned size)
{
    SGIDivoLincState *s = opaque;

    return block_word(s, s->vip_reg, addr);
}

static void vip_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    SGIDivoLincState *s = opaque;

    s->vip_reg[addr / 4] = val;
}

/* "Flash": one byte cycle of the command sequences. */
static void flash_cycle(SGIDivoLincState *s, hwaddr a, uint8_t d)
{

    uint32_t cmd = a & FLASH_ADDR_MASK;

    if (s->flash_program) {
        if (s->flash_sector == ~0u) {
            s->flash_sector = a >> FLASH_SECTOR_SHIFT;
        }
        if ((a >> FLASH_SECTOR_SHIFT) == s->flash_sector) {
            s->flash[a] = d;
            if ((a & 0xff) == 0xff) {
                s->flash_program = false;
            }
            return;
        }
        s->flash_program = false;
    }
    if (d == 0xf0) {
        s->flash_state = FLASH_IDLE;
        s->flash_id_mode = false;
        return;
    }
    switch (s->flash_state) {
    case FLASH_IDLE:
    case FLASH_ERASE1:
        if (cmd == FLASH_CMD1 && d == 0xaa) {
            s->flash_state++;
            return;
        }
        break;
    case FLASH_UNLOCK1:
    case FLASH_ERASE2:
        if (cmd == FLASH_CMD2 && d == 0x55) {
            s->flash_state++;
            return;
        }
        break;
    case FLASH_UNLOCK2:
        if (cmd == FLASH_CMD1) {
            s->flash_state = FLASH_IDLE;
            if (d == 0x90) {
                s->flash_id_mode = true;
            } else if (d == 0xa0) {
                s->flash_program = true;
                s->flash_sector = ~0u;
            } else if (d == 0x80) {
                s->flash_state = FLASH_ERASE1;
            } else {
                break;
            }
            return;
        }
        break;
    case FLASH_ERASE3:
        /* The library erases several sectors after one prefix. */
        if (d == 0x30) {
            memset(&s->flash[a & ~0xffULL], 0xff, 1 << FLASH_SECTOR_SHIFT);
            return;
        }
        break;
    default:
        break;
    }
    qemu_log_mask(LOG_GUEST_ERROR, "sgi-divo: flash write 0x%02x at 0x%"
                  HWADDR_PRIx " is not part of a command\n", d, a);
    s->flash_state = FLASH_IDLE;
}

static uint8_t flash_byte(SGIDivoLincState *s, hwaddr a)
{
    if (s->flash_id_mode && a < 2) {
        return a ? FLASH_ID & 0xff : FLASH_ID >> 8;
    }
    return s->flash[a];
}

/*
 * A byte or halfword reaches the device at its offset xor (4 - size), as
 * the Bridge places it; the flash is addressed by the host's offset.
 */
static uint64_t flash_read(void *opaque, hwaddr addr, unsigned size)
{
    SGIDivoLincState *s = opaque;
    uint64_t val = 0;
    unsigned i;

    if (size == 8) {
        return (flash_read(s, addr, 4) << 32) | flash_read(s, addr + 4, 4);
    }
    addr ^= size < 4 ? 4 - size : 0;
    for (i = 0; i < size; i++) {
        val = (val << 8) | flash_byte(s, addr + i);
    }
    return val;
}

static void flash_write(void *opaque, hwaddr addr, uint64_t val,
                        unsigned size)
{
    SGIDivoLincState *s = opaque;
    unsigned i;

    if (size == 8) {
        flash_write(s, addr, val >> 32, 4);
        flash_write(s, addr + 4, val, 4);
        return;
    }
    addr ^= size < 4 ? 4 - size : 0;
    for (i = 0; i < size; i++) {
        flash_cycle(s, addr + i, val >> (8 * (size - 1 - i)));
    }
}

static const MemoryRegionOps mailbox_ops = {
    .read = mailbox_read,
    .write_with_attrs = mailbox_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static const MemoryRegionOps ctl_ops = {
    .read = ctl_read,
    .write = ctl_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static const MemoryRegionOps vip_ops = {
    .read = vip_read,
    .write = vip_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static const MemoryRegionOps flash_ops = {
    .read = flash_read,
    .write = flash_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8 },
    .impl = { .min_access_size = 1, .max_access_size = 8 },
};

static void divo_reset_hold(Object *obj, ResetType type)
{
    SGIDivoLincState *s = SGI_DIVO_LINC(obj);

    memset(s->ctl_reg, 0, sizeof(s->ctl_reg));
    memset(s->vip_reg, 0, sizeof(s->vip_reg));
    s->mailbox_hi = 0;
    s->status_set = false;
    s->ring_base = 0;
    s->ring_next = 0;
    s->ring_set = false;
    s->ring_stalled = false;
    s->pending_count = 0;
    timer_del(s->reply_timer);
    timer_del(s->frame_timer);
    memset(s->control, 0, sizeof(s->control));
    /* "Starting a capture": pipe 0 is the input pipe. */
    s->control[CTL_INDEX_FRAME_MODE] = s->pipe ? CAPTURE_FRAME : CAPTURE_FIELD;
    s->dma_on = false;
    s->dma_stopping = false;
    s->desc_count = 0;
    s->msc = 0;
    divo_rewind_source(s);
    s->flash_state = FLASH_IDLE;
    s->flash_id_mode = false;
    s->flash_program = false;
    divo_update_irq(s);
}

static void divo_realize(PCIDevice *dev, Error **errp)
{
    SGIDivoLincState *s = SGI_DIVO_LINC(dev);
    Object *obj = OBJECT(s);

    if (s->pipe > 1) {
        error_setg(errp, "sgi-divo-linc: pipe must be 0 or 1");
        return;
    }
    if (s->pipe == 0 && s->out_sink) {
        qemu_log_mask(LOG_UNIMP, "sgi-divo: pipe 0 captures, so its "
                      "out-sink never receives a frame\n");
    }
    if (s->pipe == 1 && s->in_source) {
        qemu_log_mask(LOG_UNIMP, "sgi-divo: pipe 1 plays out, so its "
                      "in-source is never read\n");
    }
    dev->config[PCI_INTERRUPT_PIN] = 1;
    s->reply_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, divo_reply_fire, s);
    s->frame_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, divo_frame_tick, s);
    memset(s->flash, 0xff, sizeof(s->flash));

    memory_region_init(&s->window, obj, "sgi-divo.window", LINC_WINDOW_SIZE);
    if (!memory_region_init_ram(&s->ram, obj, "sgi-divo.storage",
                                LINC_WINDOW_SIZE, errp)) {
        return;
    }
    memory_region_add_subregion(&s->window, 0, &s->ram);
    memory_region_init_io(&s->mailbox, obj, &mailbox_ops, s,
                          "sgi-divo.mailbox", MAILBOX_SLOTS * MAILBOX_STRIDE);
    memory_region_add_subregion_overlap(&s->window, MAILBOX_BASE,
                                        &s->mailbox, 1);
    memory_region_init_io(&s->vip, obj, &vip_ops, s, "sgi-divo.vip", VIP_SIZE);
    memory_region_add_subregion_overlap(&s->window, VIP_BASE, &s->vip, 1);
    memory_region_init_io(&s->ctl, obj, &ctl_ops, s, "sgi-divo.ctl", CTL_SIZE);
    memory_region_add_subregion_overlap(&s->window, CTL_BASE, &s->ctl, 1);
    memory_region_init_io(&s->flash_mr, obj, &flash_ops, s, "sgi-divo.flash",
                          FLASH_SIZE);
    memory_region_add_subregion_overlap(&s->window, FLASH_BASE,
                                        &s->flash_mr, 1);
    pci_register_bar(dev, 0, PCI_BASE_ADDRESS_SPACE_MEMORY, &s->window);
}

static void divo_exit(PCIDevice *dev)
{
    SGIDivoLincState *s = SGI_DIVO_LINC(dev);

    timer_free(s->reply_timer);
    timer_free(s->frame_timer);
}

static bool divo_input_needed(void *opaque)
{
    return ((SGIDivoLincState *)opaque)->in_source;
}

static int divo_input_pre_save(void *opaque)
{
    SGIDivoLincState *s = opaque;

    s->in_pos = SGI_VIDEO_SOURCE_GET_CLASS(s->in_source)->position(
                    s->in_source);
    /* Between a pair's two fields the held frame is read again on restore. */
    if (s->in_pos && s->cap_src && (s->msc & 1)) {
        s->in_pos--;
    }
    return 0;
}

static int divo_input_post_load(void *opaque, int version_id)
{
    SGIDivoLincState *s = opaque;

    /* The source of the saved run must be linked here too. */
    if (!s->in_source) {
        error_report("sgi-divo-linc: the saved machine has an in-source, "
                     "link one here");
        return -EINVAL;
    }
    s->cap_src = NULL;
    SGI_VIDEO_SOURCE_GET_CLASS(s->in_source)->seek(s->in_source, s->in_pos);
    return 0;
}

/* The source's place in its file, so a restored run carries on from it. */
static const VMStateDescription vmstate_sgi_divo_input = {
    .name = TYPE_SGI_DIVO_LINC "/input",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = divo_input_needed,
    .pre_save = divo_input_pre_save,
    .post_load = divo_input_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT64(in_pos, SGIDivoLincState),
        VMSTATE_END_OF_LIST()
    },
};

static const VMStateDescription vmstate_sgi_divo_linc = {
    .name = TYPE_SGI_DIVO_LINC,
    .version_id = 3,
    .minimum_version_id = 3,
    .fields = (const VMStateField[]) {
        VMSTATE_PCI_DEVICE(parent_obj, SGIDivoLincState),
        VMSTATE_UINT32_ARRAY(ctl_reg, SGIDivoLincState, CTL_SIZE / 4),
        VMSTATE_UINT32_ARRAY(vip_reg, SGIDivoLincState, VIP_SIZE / 4),
        VMSTATE_UINT32(mailbox_hi, SGIDivoLincState),
        VMSTATE_UINT64(status_base, SGIDivoLincState),
        VMSTATE_BOOL(status_set, SGIDivoLincState),
        VMSTATE_UINT64(ring_base, SGIDivoLincState),
        VMSTATE_UINT32(ring_next, SGIDivoLincState),
        VMSTATE_BOOL(ring_set, SGIDivoLincState),
        VMSTATE_BOOL(ring_stalled, SGIDivoLincState),
        VMSTATE_TIMER_PTR(reply_timer, SGIDivoLincState),
        VMSTATE_UINT32(pending_count, SGIDivoLincState),
        VMSTATE_UINT32_2DARRAY(pending, SGIDivoLincState, PENDING_MAX,
                               PKT_WORDS),
        VMSTATE_UINT32_ARRAY(control, SGIDivoLincState, 64),
        VMSTATE_BOOL(dma_on, SGIDivoLincState),
        VMSTATE_BOOL(dma_stopping, SGIDivoLincState),
        VMSTATE_UINT64_ARRAY(desc, SGIDivoLincState, 2),
        VMSTATE_UINT32(desc_count, SGIDivoLincState),
        VMSTATE_TIMER_PTR(frame_timer, SGIDivoLincState),
        VMSTATE_UINT64(msc, SGIDivoLincState),
        VMSTATE_BUFFER(flash, SGIDivoLincState),
        VMSTATE_UINT32(flash_state, SGIDivoLincState),
        VMSTATE_BOOL(flash_id_mode, SGIDivoLincState),
        VMSTATE_BOOL(flash_program, SGIDivoLincState),
        VMSTATE_UINT32(flash_sector, SGIDivoLincState),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &vmstate_sgi_divo_input,
        NULL
    },
};

static const Property divo_properties[] = {
    DEFINE_PROP_UINT8("pipe", SGIDivoLincState, pipe, 0),
    DEFINE_PROP_LINK("out-sink", SGIDivoLincState, out_sink,
                     TYPE_SGI_VIDEO_SINK, Object *),
    DEFINE_PROP_LINK("in-source", SGIDivoLincState, in_source,
                     TYPE_SGI_VIDEO_SOURCE, Object *),
};

static void divo_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    PCIDeviceClass *pc = PCI_DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->desc = "SGI DIVO video board LINC (one video pipe)";
    dc->vmsd = &vmstate_sgi_divo_linc;
    device_class_set_props(dc, divo_properties);
    set_bit(DEVICE_CATEGORY_MISC, dc->categories);
    pc->realize = divo_realize;
    pc->exit = divo_exit;
    pc->vendor_id = LINC_VENDOR_ID;
    pc->device_id = LINC_DEVICE_ID;
    pc->class_id = PCI_CLASS_MULTIMEDIA_VIDEO;
    rc->phases.hold = divo_reset_hold;
}

static const TypeInfo divo_types[] = {
    {
        .name = TYPE_SGI_DIVO_LINC,
        .parent = TYPE_PCI_DEVICE,
        .instance_size = sizeof(SGIDivoLincState),
        .class_init = divo_class_init,
        .interfaces = (const InterfaceInfo[]) {
            { INTERFACE_CONVENTIONAL_PCI_DEVICE },
            { },
        },
    },
};

DEFINE_TYPES(divo_types)

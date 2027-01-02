/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * SGI DMediaPro DM2 (XT-DIGVID) XIO video board: the board's XIO side, with
 * a virtual Video Breakout Box (VBOB) behind its control channel. The DM3,
 * the Tezro and Onyx 350 board, is a subtype of it. The XT-HDIO, the HD I/O
 * board of the Onyx2 and Origin, has the same XG and GIF design without a VBOB;
 * its contract and model choices are in xt-hdio.rst.
 *
 * The board is one widget on a Crossbow option port. The model has the
 * widget and XG registers, the map RAM, the FPGA programming register and
 * the load handshake of all eight FPGAs, the GIF register file, DMA control
 * with one slot completed per buffer, the status ring and its interrupts, the
 * board's timestamp counter, and
 * the VBOB message channel with genlock reporting. It runs no FPGA image and
 * moves no video payload, except over an optional loopback cable fitted
 * between a VBOB output jack and an input jack, which copies each completed
 * output frame to the input pipe's next completed buffer.
 *
 * Every behaviour, and every value the hardware does not state, is in
 * docs/system/mips/sgi/hardware/xt-digvid.rst. The page rates each fact and
 * collects the model's choices in its "Model choices" table; comments here
 * cite its section names and do not repeat the ratings.
 */

#include "qemu/osdep.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/resettable.h"
#include "hw/core/sysbus.h"
#include "hw/display/sgi/scanout.h"
#include "hw/display/sgi/video-io.h"
#include "hw/mips/sgi/sgi-synthetic-serial.h"
#include "hw/mips/sgi/xio-board.h"
#include "hw/misc/sgi-xio-widget.h"
#include "hw/misc/sgi-xt-digvid.h"
#include "hw/i2c/pcf8584.h"
#include "hw/misc/sgi-onewire-slot.h"
#include "migration/vmstate.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "qemu/bitops.h"
#include "qemu/error-report.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "qemu/units.h"
#include "qom/object.h"
#include "system/memory.h"
#include "trace.h"

#define TYPE_SGI_XT_DIGVID "sgi-xt-digvid"
#define TYPE_SGI_XG_VIDEO "sgi-xg-video"
OBJECT_DECLARE_TYPE(DM2State, DM2Class, SGI_XG_VIDEO)

/* "Identity" and "Window map". */
#define DM2_WINDOW_SIZE         (16 * MiB)
#define DM2_PART                0xc102
#define DM2_MANUFACTURER        682
#define DM2_ID                  ((DM2_PART << 12) | (DM2_MANUFACTURER << 1) | 1)
#define DM2_BOARD_PART          "030-1653-002"
#define DM2_BOARD_NAME          "XT-DIGVID"
/* The revision text is free; nothing validates it. */
#define DM2_BOARD_REVISION      "G"

/* "Widget block and XG registers": window offsets of the second words. */
#define XG_ID                   0x04
#define XG_STATUS               0x0c
#define XG_ERR_ADDR_UPPER       0x14
#define XG_ERR_ADDR_LOWER       0x1c
#define XG_CONTROL              0x24
#define XG_REQ_TIMEOUT          0x2c
#define XG_INT_DEST_UPPER       0x34
#define XG_INT_DEST_LOWER       0x3c
#define XG_ERR_CMD              0x44
#define XG_LLP_CONFIG           0x4c
#define XG_FLUSH                0x54
#define XG_VECTORS              0x5c
#define XG_CONFIG               0x64
#define XG_ERROR_CAUSE          0x6c
#define XG_WATER_MARKS          0x74
#define XG_MAP_ERR_ADDR         0x94
#define XG_NIC                  0x9c
/* The PROM drives the word before it: one register, as an approximation. */
#define XG_NIC_PROM             0x98
#define XG_SIZE                 0x100

#define XG_CONTROL_ERR_ENABLE   BIT(17)
#define XG_VECTORS_VIDEO0_EN    BIT(8)
#define XG_VECTORS_VIDEO1_EN    BIT(17)
#define XG_CONFIG_VALUE         0x09
#define XG_WATER_MASK           0x0fffffff
#define XG_MAP_ERR_MASK         0xfffff

/* "Error cause bits". */
#define XG_ERR_MAP_INVALID      BIT(13)

/* The one-wire register uses the Bridge's master layout. */
#define NIC_LEVEL               BIT(0)
#define NIC_DONE                BIT(1)
#define NIC_SAMPLE_SHIFT        2
#define NIC_PULSE_SHIFT         10
#define NIC_WRITABLE            0x000ffffcu

/* "Map RAM". */
#define MAP_BASE                0x100000
#define MAP_ENTRIES             32768
#define MAP_SIZE                (MAP_ENTRIES * 4)
#define MAP_PAGE_SHIFT          14
#define MAP_VALID               BIT(29)
#define MAP_INVALID             BIT(28)

/* "FPGA programming". */
#define FPGA_REG                0x120000
#define FPGA_CLOCK              BIT(8)
#define FPGA_STROBE             BIT(9)
#define FPGA_COUNT              8
#define FPGA_GIF                0
#define FPGA_PORT_STRIDE        0x800
#define FPGA_SELECT_STROBE      BIT(7)
#define FPGA_READY              BIT(7)

/* "GIF register file". */
#define GIF_BASE                0x800000
#define GIF_SIZE                0x4000
#define PORT_BASE               0x880000
#define GIF_SLOTS               (GIF_SIZE / 8)
#define GIF_ID_VALUE            0x47494601
#define GIF_IDX(addr)           (((addr) - GIF_BASE) >> 3)

/* "DMA", "DMA control word" and "Status ring". */
#define PIPE_OUT                0
#define PIPE_IN                 1
#define PIPE_COUNT              2
#define SLOTS                   4
#define CTL_VALID_MASK          0xf
#define CTL_ABORT               BIT(4)
#define CTL_IE                  BIT(16)
#define CTL_STORE_OUT           0x1e7fe0
#define CTL_STORE_IN            0x7fe0
#define EN_VIDEO                BIT(0)
#define SLOT_WINDOW             (16 * MiB)
#define SLOT_WINDOW_OUT         0x4000000u
#define START_MASK              0xfffff8
#define GIF_PROM_STORE          0x800024

#define RING_ENTRIES            16
#define RING_ENTRY_SIZE         0x80
#define RING_BOARD_ADDR_OUT     0x8000000u
#define RING_BOARD_ADDR_IN      0x9000000u
#define RING_FLAG_VALID         BIT(0)
#define RING_FLAG_ONE           BIT(1)
#define RING_FLAG_INPUT_OFF     BIT(2)
#define RING_FLAG_SYNC_GAINED   (BIT(2) | BIT(3))       /* XT-HDIO output */
#define RING_FLAG_INPUT_CHANGE  BIT(5)
#define RING_FLAG_PARITY        BIT(6)
#define RING_FLAG_FIELD         BIT(7)
#define RING_FLAG_SLOT_DONE(k)  BIT(8 + (k))
#define RING_FLAG_SLOT_ABORTED(k) BIT(12 + (k))
#define RING_FLAG_LINK_TX       BIT(18)
#define RING_FLAG_LINK_RX       BIT(19)
/* "Timestamps and buffer completion": the IP30 driver scales word 0 by 12. */
#define UST_MASK                0xffffff
#define UST_HOST_TICK_NS        80
#define DM2_UST_TICK_NS         (12 * UST_HOST_TICK_NS)
#define DM3_UST_TICK_NS         UST_HOST_TICK_NS
/* XT-HDIO: raster word, DMA control mode bits and the output's pixel clock. */
#define HDIO_RASTER_MASK        0x7ffffff
#define HDIO_RASTER_PROGRESSIVE BIT(25)
#define HDIO_CTL_INTERLEAVED    BIT(9)
#define HDIO_CTL_REPEAT         BIT(10)
#define HDIO_CTL_STORE          0xfffeffe0u
#define HDIO_OUT_RASTER         0x802014
#define HDIO_CLOCK_HZ           74250000
#define HDIO_SAMPLES_25HZ       2640
#define HDIO_MAX_RATE           120

/* How often a held status entry looks at the host's VALID bit again. */
#define RING_POLL_NS            (1 * SCALE_MS)
/* A board held up this long still gives every field; longer, some are lost. */
#define FIELD_CATCH_UP_NS       (250 * SCALE_MS)

/* "VBOB control channel". */
#define VBOB_WORDS              12
#define VBOB_MSG_BYTES          24
#define VBOB_RXQ                8
#define VBOB_INPUT_SLOTS        6
/* The digital input slots a cable can end on: the first four. */
#define VBOB_CABLE_SLOTS        4
#define SIDES                   2
#define SIDE_HD                 0
#define SIDE_SD                 1
#define VBOB_PORTS              16
#define TIMING_NONE             1
#define TIMING_525              3
#define TIMING_625              4
#define TIMING_FIRST            3
#define TIMING_LAST             17

/* Message registers. */
#define MSG_TV_STANDARD         0x20
#define MSG_GENLOCK_SOURCE      0x21
#define MSG_TIMING              0x22
#define MSG_ROUTE_IN            0x24
#define MSG_ROUTE_OUT           0x25
#define MSG_SYNC_ENABLE         0x26
#define MSG_INPUT_ENABLE        0x27
#define MSG_MISC                0x28
#define MSG_INFO                0x40
#define MSG_RESET               0x47
#define MSG_NOTIFY_SYNC         0xa6
#define MSG_NOTIFY_INPUT        0xa7

typedef enum {
    GR_PLAIN,
    GR_UST,
    GR_ID,
    GR_SELECT,
    GR_CTL_OUT,
    GR_CTL_IN,
    GR_RING_OUT,
    GR_RING_IN,
    GR_RESET_OUT,
    GR_RESET_IN,
    GR_ENABLE_OUT,
    GR_ENABLE_IN,
    GR_LUT_DATA,
    GR_TX,
    GR_RX,
    GR_DOORBELL,
    GR_RX_RELEASE,
    GR_GENLOCK_DATA,
    GR_GENLOCK_INDEX,
} GifKind;

typedef struct GifReg {
    uint32_t addr;
    uint32_t mask;
    GifKind kind;
} GifReg;

#define FULL 0xffffffffu

/*
 * The registers the page lists for the GIF file, with the diagnostic's
 * storage masks where it gives one ("Reset and storage"). Anything not here
 * is an unimplemented offset.
 */
static const GifReg dm2_gif_regs[] = {
    /* "Core and the two pipes" */
    { 0x800004, FULL, GR_PLAIN },
    { 0x80000c, 0xff, GR_SELECT },
    { 0x800014, 0, GR_CTL_OUT },
    { 0x80001c, START_MASK, GR_PLAIN },
    { 0x800024, START_MASK, GR_PLAIN },
    { 0x80002c, 0x3ffffff, GR_PLAIN },
    { 0x800034, 0xfff, GR_PLAIN },
    { 0x80003c, 0, GR_CTL_IN },
    { 0x800044, START_MASK, GR_PLAIN },
    { 0x80004c, START_MASK, GR_PLAIN },
    { 0x800054, 0x3ffffff, GR_PLAIN },
    { 0x80005c, 0xfff, GR_PLAIN },
    { 0x800064, 0, GR_RING_IN },
    { 0x80006c, 0, GR_RESET_IN },
    { 0x800074, 0, GR_RING_OUT },
    { 0x80007c, 0, GR_RESET_OUT },
    { 0x800084, 0, GR_ID },
    { 0x80008c, FULL, GR_UST },
    /* Packer and unpacker constants */
    { 0x800804, FULL, GR_PLAIN },
    { 0x80080c, FULL, GR_PLAIN },
    { 0x800814, FULL, GR_PLAIN },
    { 0x800824, 0x5, GR_PLAIN },
    { 0x800844, FULL, GR_PLAIN },
    { 0x80084c, FULL, GR_PLAIN },
    { 0x800854, FULL, GR_PLAIN },
    { 0x801004, FULL, GR_PLAIN },
    { 0x80100c, FULL, GR_PLAIN },
    { 0x80101c, 0xffd, GR_PLAIN },
    { 0x801044, FULL, GR_PLAIN },
    { 0x80104c, FULL, GR_PLAIN },
    /* VIF */
    { 0x801804, 0x3fff, GR_PLAIN },
    { 0x80180c, 0x3, GR_ENABLE_IN },
    { 0x801814, FULL, GR_PLAIN },
    { 0x80182c, 0xff, GR_PLAIN },
    { 0x801884, 0x3fffff, GR_PLAIN },
    { 0x80188c, 0x3fffff, GR_PLAIN },
    { 0x801894, FULL, GR_PLAIN },
    /* HDOC */
    { 0x802004, 0x3ffffff, GR_PLAIN },
    { 0x80200c, 0x1, GR_ENABLE_OUT },
    { 0x802014, 0x7fffff, GR_PLAIN },
    { 0x80201c, 0xffffff, GR_PLAIN },
    { 0x802024, 0xffffff, GR_PLAIN },
    { 0x80202c, 0x3fffff, GR_PLAIN },
    { 0x802034, 0x3fffff, GR_PLAIN },
    { 0x80203c, 0x3fffff, GR_PLAIN },
    { 0x802044, 0x3fffff, GR_PLAIN },
    { 0x80204c, 0x3fffff, GR_PLAIN },
    { 0x802054, 0xffffff, GR_PLAIN },
    { 0x80205c, 0x7fffff, GR_PLAIN },
    { 0x802064, 0x7fffff, GR_PLAIN },
    { 0x80206c, 0x7fffff, GR_PLAIN },
    { 0x802074, 0xffffff, GR_PLAIN },
    { 0x80207c, 0xffffff, GR_PLAIN },
    { 0x802084, 0xffffff, GR_PLAIN },
    { 0x8020b4, FULL, GR_PLAIN },
    { 0x8020bc, FULL, GR_PLAIN },
    { 0x8020c4, FULL, GR_PLAIN },
    { 0x8020cc, FULL, GR_PLAIN },
    { 0x8020d4, FULL, GR_PLAIN },
    { 0x8020dc, FULL, GR_PLAIN },
    { 0x8020e4, FULL, GR_PLAIN },
    { 0x8020ec, FULL, GR_PLAIN },
    /* Input colour converter, the module's "programmable" layout */
    { 0x802804, FULL, GR_PLAIN },
    { 0x80280c, 0, GR_LUT_DATA },
    { 0x802814, FULL, GR_PLAIN },
    { 0x80281c, FULL, GR_PLAIN },
    { 0x802824, FULL, GR_PLAIN },
    { 0x80282c, FULL, GR_PLAIN },
    { 0x802834, FULL, GR_PLAIN },
    { 0x80283c, FULL, GR_PLAIN },
    { 0x802844, FULL, GR_PLAIN },
    { 0x80284c, FULL, GR_PLAIN },
    { 0x802854, FULL, GR_PLAIN },
    { 0x80285c, FULL, GR_PLAIN },
    /* Output colour converter */
    { 0x803004, FULL, GR_PLAIN },
    { 0x80300c, 0, GR_LUT_DATA },
    { 0x803014, FULL, GR_PLAIN },
    { 0x80301c, FULL, GR_PLAIN },
    { 0x803024, FULL, GR_PLAIN },
    { 0x80302c, FULL, GR_PLAIN },
    { 0x803034, FULL, GR_PLAIN },
    { 0x80303c, FULL, GR_PLAIN },
    { 0x803044, FULL, GR_PLAIN },
    { 0x80304c, FULL, GR_PLAIN },
    { 0x803054, FULL, GR_PLAIN },
    { 0x80305c, FULL, GR_PLAIN },
    { 0x803064, FULL, GR_PLAIN },
    { 0x80306c, FULL, GR_PLAIN },
    /* CLINK: twelve transmit halfwords, then the link and receive words */
    { 0x803804, 0xffff, GR_TX },
    { 0x80380c, 0xffff, GR_TX },
    { 0x803814, 0xffff, GR_TX },
    { 0x80381c, 0xffff, GR_TX },
    { 0x803824, 0xffff, GR_TX },
    { 0x80382c, 0xffff, GR_TX },
    { 0x803834, 0xffff, GR_TX },
    { 0x80383c, 0xffff, GR_TX },
    { 0x803844, 0xffff, GR_TX },
    { 0x80384c, 0xffff, GR_TX },
    { 0x803854, 0xffff, GR_TX },
    { 0x80385c, 0xffff, GR_TX },
    { 0x803864, 0xffff, GR_PLAIN },
    { 0x80386c, 0xff, GR_PLAIN },
    { 0x803874, 0x1ff, GR_PLAIN },
    { 0x803884, 0, GR_RX },
    { 0x80388c, 0, GR_RX },
    { 0x803894, 0, GR_RX },
    { 0x80389c, 0, GR_RX },
    { 0x8038a4, 0, GR_RX },
    { 0x8038ac, 0, GR_RX },
    { 0x8038b4, 0, GR_RX },
    { 0x8038bc, 0, GR_RX },
    { 0x8038c4, 0, GR_RX },
    { 0x8038cc, 0, GR_RX },
    { 0x8038d4, 0, GR_RX },
    { 0x8038dc, 0, GR_RX },
    { 0x8038e4, 0x1, GR_PLAIN },
    { 0x8038ec, 0, GR_DOORBELL },
    { 0x8038f4, 0, GR_RX_RELEASE },
};

/* The XT-HDIO's file (xt-hdio.rst, "Register map"); no masks are known. */
static const GifReg hdio_gif_regs[] = {
    { 0x800004, FULL, GR_PLAIN },
    { 0x80000c, 0xff, GR_SELECT },
    { 0x800014, 0, GR_CTL_OUT },
    { 0x80001c, START_MASK, GR_PLAIN },
    { 0x800024, HDIO_RASTER_MASK, GR_PLAIN },
    { 0x80002c, 0, GR_CTL_IN },
    { 0x800034, START_MASK, GR_PLAIN },
    { 0x80003c, HDIO_RASTER_MASK, GR_PLAIN },
    { 0x800044, 0, GR_RING_IN },
    { 0x80004c, 0, GR_RESET_IN },
    { 0x800054, 0, GR_RING_OUT },
    { 0x80005c, 0, GR_RESET_OUT },
    { 0x800064, 0, GR_ID },
    { 0x80006c, FULL, GR_UST },
    /* Packer and unpacker */
    { 0x800804, FULL, GR_PLAIN },
    { 0x80080c, FULL, GR_PLAIN },
    { 0x800814, FULL, GR_PLAIN },
    { 0x800824, FULL, GR_PLAIN },
    { 0x800844, FULL, GR_PLAIN },
    { 0x80084c, FULL, GR_PLAIN },
    { 0x800854, FULL, GR_PLAIN },
    { 0x801004, FULL, GR_PLAIN },
    { 0x80100c, FULL, GR_PLAIN },
    { 0x80101c, FULL, GR_PLAIN },
    { 0x801044, FULL, GR_PLAIN },
    { 0x80104c, FULL, GR_PLAIN },
    /* Video input */
    { 0x801804, FULL, GR_PLAIN },
    { 0x80180c, FULL, GR_ENABLE_IN },
    { 0x80182c, FULL, GR_PLAIN },
    /* Video output */
    { 0x802004, FULL, GR_PLAIN },
    { 0x80200c, FULL, GR_ENABLE_OUT },
    { 0x802014, FULL, GR_PLAIN },
    { 0x80201c, FULL, GR_PLAIN },
    { 0x802024, FULL, GR_PLAIN },
    { 0x80202c, FULL, GR_PLAIN },
    { 0x802034, FULL, GR_PLAIN },
    { 0x80203c, FULL, GR_PLAIN },
    { 0x802044, FULL, GR_PLAIN },
    { 0x80204c, FULL, GR_PLAIN },
    { 0x802054, FULL, GR_PLAIN },
    { 0x802064, FULL, GR_PLAIN },
    { 0x80206c, FULL, GR_PLAIN },
    { 0x802074, FULL, GR_PLAIN },
    { 0x80207c, FULL, GR_PLAIN },
    { 0x802084, FULL, GR_PLAIN },
    /* Colour converters, then the daughtercard's data and index words */
    { 0x802804, FULL, GR_PLAIN },
    { 0x80280c, FULL, GR_PLAIN },
    { 0x802814, FULL, GR_PLAIN },
    { 0x80281c, 0, GR_LUT_DATA },
    { 0x803004, FULL, GR_PLAIN },
    { 0x80300c, FULL, GR_PLAIN },
    { 0x803014, FULL, GR_PLAIN },
    { 0x80301c, 0, GR_LUT_DATA },
    { 0x803804, 0, GR_GENLOCK_DATA },
    { 0x80380c, 0, GR_GENLOCK_INDEX },
};

/* Where one board of the family keeps what the code below reaches by name. */
typedef struct GifLayout {
    const GifReg *regs;
    unsigned count;
    /* By pipe, output first; no second start is 0. */
    uint32_t start[PIPE_COUNT];
    uint32_t second[PIPE_COUNT];
    /* The length of each FPGA's image, in fpga_info order. */
    uint32_t fpga_bytes[FPGA_COUNT];
    uint8_t lookup[GIF_SLOTS];
} GifLayout;

static GifLayout dm2_layout = {
    .regs = dm2_gif_regs,
    .count = ARRAY_SIZE(dm2_gif_regs),
    .start = { 0x80001c, 0x800044 },
    .second = { 0x800024, 0x80004c },
    .fpga_bytes = { 179233, 104066, 104066, 104066, 104066, 318256, 318256,
                    35428 },
};

static GifLayout hdio_layout = {
    .regs = hdio_gif_regs,
    .count = ARRAY_SIZE(hdio_gif_regs),
    .start = { 0x80001c, 0x800034 },
    .fpga_bytes = { 126866, 104066, 104066, 104066, 104066, 218976, 218976,
                    35428 },
};

#define CLINK_TX_FIRST          0x803804
#define CLINK_RX_FIRST          0x803884

/*
 * The table of the FPGA load path, indexed by the block the FPGA owns in
 * the GIF register file ("The programming register").
 */
typedef struct FpgaInfo {
    const char *name;
    uint8_t kind;
    uint8_t select;
    uint8_t done_bit;
} FpgaInfo;

static const FpgaInfo fpga_info[FPGA_COUNT] = {
    { "GIF", 1, 0x00, 0 },
    { "packer", 0, 0x01, 2 },
    { "unpacker", 0, 0x02, 4 },
    { "VIF", 0, 0x04, 10 },
    { "HDOC", 0, 0x08, 12 },
    { "input colour converter", 2, 0x10, 6 },
    { "output colour converter", 2, 0x20, 8 },
    /* The XT-HDIO's is its genlock daughtercard's bridge. */
    { "CLINK", 0, 0x40, 14 },
};

typedef struct DM2Fpga {
    bool done;
    /* INIT reads one when it is not asserted. */
    bool init;
    /* Between a reset pulse and DONE: bytes are being counted. */
    bool loading;
    uint32_t count;
} DM2Fpga;

typedef struct DM2Pipe {
    /* The stored control bits; the latches, abort and enable are below. */
    uint32_t ctl;
    bool ie;
    uint8_t armed;
    /* The slots in the order they were armed. */
    uint8_t queue[SLOTS];
    uint8_t queued;
    /* The timestamp counter when the pending entry was last posted to. */
    uint32_t pending_ust;
    uint32_t field_ints;
    uint8_t ring_head;
    bool pending;
    uint32_t pending_flags;
    /* When the pending (or last) field timer was set to fire; 0 when idle. */
    int64_t next_field_ns;
    int64_t run_ns;             /* when the last field began to run */
    /* When the last field tick ran; for the trace only, not migrated. */
    int64_t last_tick_ns;
    QEMUTimer *field_timer;
    QEMUTimer *poll_timer;
} DM2Pipe;

typedef struct DM2Frame {
    uint8_t bytes[VBOB_MSG_BYTES];
} DM2Frame;

typedef struct DM2Vbob {
    /* The properties of the virtual endpoint's world. */
    uint8_t output_override;
    uint8_t input_timings[VBOB_INPUT_SLOTS];
    uint8_t present;
    /*
     * The coax cables fitted from an output jack to an input slot: for input
     * slot n (HD in 1, HD in 2, SD in 1, SD in 2), 0 for none, else the
     * output jack plus one (HD out 1, HD out 2, SD out 1, SD out 2).
     */
    uint8_t cable[VBOB_CABLE_SLOTS];
    /* The state the host sets over the control channel. */
    uint8_t tv_standard;
    /* Genlock source of each side, HD then SD. */
    uint8_t source[SIDES];
    /* The latest timing record of each side, and the side of the latest. */
    uint8_t record[SIDES][VBOB_MSG_BYTES];
    bool have_record[SIDES];
    uint8_t active_side;
    /* Crosspoints: source port by destination port, input then output. */
    uint8_t routing[2][VBOB_PORTS];
    uint8_t sync_enable;
    uint8_t input_enable;
    uint8_t misc;
    /* What was last reported to the host. */
    bool reported_locked[SIDES];
    uint8_t reported_input[2];
    bool reported_present;
    /* The receive buffer and frames waiting for it. */
    bool rx_busy;
    DM2Frame rxq[VBOB_RXQ];
    uint8_t rxq_head;
    uint8_t rxq_count;
} DM2Vbob;

/*
 * An XT-HDIO's genlock daughtercard (xt-hdio.rst, "The genlock
 * daughtercard"): a register file behind an index, two of whose indexes
 * are an I2C controller's registers.
 */
#define GENLOCK_PART            "030-1382-004"
#define GENLOCK_REGS            32
#define GENLOCK_STATUS          12
#define GENLOCK_STATUS_PRESENT  BIT(2)
#define GENLOCK_STATUS_LOCKED   BIT(3)
#define GENLOCK_PHASE           13      /* and 14 */
/* From the last write of a sync register to the lock; the time is a guess. */
#define GENLOCK_LOCK_NS         (2 * SCALE_MS)
#define GENLOCK_I2C_DATA        128
#define GENLOCK_I2C_CONTROL     129
/* What the index word reads: the I2C and the phase registers are ready. */
#define GENLOCK_READY           0x3
#define GENLOCK_EEPROM_ADDR     0x50
#define GENLOCK_CALIBRATION     1996    /* the library's own default */
#define GENLOCK_CLOCK_ADDR      0x26

typedef struct HdioGenlock {
    bool fitted;
    uint8_t index;
    /* The first read after an index write runs the I2C bus cycle. */
    bool fetched;
    uint8_t latch;
    uint8_t regs[GENLOCK_REGS];
    QEMUTimer *lock_timer;
    PCF8584State *i2c;
    struct HdioI2CPart *eeprom;
    char barcode[SGI_SYNTHETIC_BARCODE_SIZE];
} HdioGenlock;

struct DM2State {
    SGIXioBoardState parent_obj;

    MemoryRegion *fabric;
    AddressSpace fabric_as;
    MemoryRegion regs;

    uint32_t control;
    uint32_t int_dest_upper;
    uint32_t int_dest_lower;
    uint32_t vectors;
    uint32_t water_marks;
    uint32_t misc[6];
    uint32_t error_cause;
    uint32_t map_err_addr;
    uint32_t nic_control;
    bool prom_store_logged;

    /* The timestamp counter read ust_base when the clock read ust_zero_ns. */
    uint32_t ust_base;
    int64_t ust_zero_ns;

    uint32_t map[MAP_ENTRIES];
    uint32_t fpga_ctl;
    DM2Fpga fpga[FPGA_COUNT];
    uint32_t gif[GIF_SLOTS];
    DM2Pipe pipe[PIPE_COUNT];
    DM2Vbob vbob;
    /* The last frame the output pipe sent, held for a cabled input. */
    uint8_t *loop_frame;
    uint32_t loop_len;

    /* The output pipe's picture: a console, and a sink the user may link. */
    SGIScanout scanout;
    Object *out_sink;
    SGIVideoFrame *out_frame;
    SGIVideoPacking packing;

    /* The input pipe's picture, when a source is linked. */
    Object *in_source;
    uint64_t in_pos;

    /* The one-wire record's barcode, built per slot. */
    char barcode[SGI_SYNTHETIC_BARCODE_SIZE];

    /* A DM3 only: set by sgi_dm3_claim, not by the user. */
    bool claimed;

    /* An XT-HDIO only: a cable from output to input, and a clock not /1.001. */
    bool hdio_loopback;
    bool hdio_integer_rate;
    bool repeat_logged;
    bool field_source_logged;
    HdioGenlock genlock;
};

struct DM2Class {
    SGIXioBoardClass parent_class;
    DeviceUnrealize parent_unrealize;
    ResettablePhases parent_phases;
    uint32_t ust_tick_ns;
    /* The IP35 PROM drives the one-wire register through the word at 0x98. */
    bool nic_prom_word;
    /* Its widget probe stores the control word at 0x800024 before any load. */
    bool prom_link_store;
    GifLayout *layout;
    /* An XT-HDIO: no VBOB, and the raster word describes a buffer. */
    bool hdio;
    /* The ring flag that names the field of an entry. */
    uint32_t parity_flag;
};

static bool dm2_is_hdio(DM2State *s)
{
    return SGI_XG_VIDEO_GET_CLASS(s)->hdio;
}

static const GifReg *gif_find(DM2State *s, uint32_t addr)
{
    const GifLayout *l = SGI_XG_VIDEO_GET_CLASS(s)->layout;
    unsigned idx = l->lookup[GIF_IDX(addr)];

    /* The first word of a slot shares its index and is not a register. */
    if (!idx || l->regs[idx - 1].addr != addr) {
        return NULL;
    }
    return &l->regs[idx - 1];
}

static void gif_lookup_init(GifLayout *l)
{
    for (unsigned i = 0; i < l->count; i++) {
        l->lookup[GIF_IDX(l->regs[i].addr)] = i + 1;
    }
}

/* The pipe's start address in its slot, and the second one of a DM2 or DM3. */
static uint32_t dm2_start(DM2State *s, unsigned p)
{
    return s->gif[GIF_IDX(SGI_XG_VIDEO_GET_CLASS(s)->layout->start[p])] &
           START_MASK;
}

static uint32_t dm2_second_start(DM2State *s, unsigned p)
{
    uint32_t addr = SGI_XG_VIDEO_GET_CLASS(s)->layout->second[p];

    return addr ? s->gif[GIF_IDX(addr)] & START_MASK : 0;
}

/* ---- Interrupts and DMA through the fabric ---- */

static unsigned dm2_host_widget(DM2State *s)
{
    return sgi_xio_int_dest(s->int_dest_upper, s->int_dest_lower).widget;
}

static bool dm2_packet(DM2State *s, hwaddr host, hwaddr *packet)
{
    return sgi_xio_compose(TYPE_SGI_XT_DIGVID, dm2_host_widget(s), host,
                           packet);
}

/* "Interrupts": a write of the vector to the destination address. */
static void dm2_send_irq(DM2State *s, uint8_t vector)
{
    SGIXioIntDest dest = sgi_xio_int_dest(s->int_dest_upper,
                                          s->int_dest_lower);
    hwaddr packet;

    if (!s->int_dest_upper && !s->int_dest_lower) {
        qemu_log_mask(LOG_GUEST_ERROR, TYPE_SGI_XT_DIGVID ": interrupt "
                      "with no destination programmed; dropped\n");
        return;
    }
    if (!sgi_xio_compose(TYPE_SGI_XT_DIGVID, dest.widget, dest.address,
                         &packet)) {
        return;
    }
    sgi_xio_send_interrupt(&s->fabric_as, packet, vector, true);
}

static void dm2_video_irq(DM2State *s, unsigned pipe)
{
    /* Video 0 belongs to the input pipe and video 1 to the output pipe. */
    if (pipe == PIPE_IN) {
        if (s->vectors & XG_VECTORS_VIDEO0_EN) {
            dm2_send_irq(s, extract32(s->vectors, 0, 8));
        }
    } else if (s->vectors & XG_VECTORS_VIDEO1_EN) {
        dm2_send_irq(s, extract32(s->vectors, 9, 8));
    }
}

/* "Error cause bits": the model raises bit 13 alone. */
static void dm2_raise_error(DM2State *s, uint32_t cause, uint32_t map_offset)
{
    s->error_cause |= cause;
    if (cause & XG_ERR_MAP_INVALID) {
        s->map_err_addr = map_offset & XG_MAP_ERR_MASK;
    }
    if (s->control & XG_CONTROL_ERR_ENABLE) {
        dm2_send_irq(s, extract32(s->vectors, 18, 8));
    }
}

static bool dm2_map_valid(DM2State *s, uint32_t board_addr)
{
    uint32_t index = board_addr >> MAP_PAGE_SHIFT;
    uint32_t entry = index < MAP_ENTRIES ? s->map[index] : 0;

    return (entry & MAP_VALID) && !(entry & MAP_INVALID);
}

/*
 * "Map RAM": the valid test is bit 29 set and bit 28 clear. A page through
 * an invalid entry raises error cause bit 13 and records the entry's byte
 * offset.
 */
static bool dm2_translate(DM2State *s, uint32_t board_addr, hwaddr *host)
{
    uint32_t index = board_addr >> MAP_PAGE_SHIFT;
    uint32_t entry = index < MAP_ENTRIES ? s->map[index] : 0;

    if (!(entry & MAP_VALID) || (entry & MAP_INVALID)) {
        dm2_raise_error(s, XG_ERR_MAP_INVALID, index * 4);
        return false;
    }
    *host = ((hwaddr)extract32(entry, 2, 26) << MAP_PAGE_SHIFT) |
            (board_addr & ((1u << MAP_PAGE_SHIFT) - 1));
    return true;
}

/* ---- The status ring ---- */

/*
 * "Timestamps and buffer completion": the counter at the virtual clock's now.
 * The register is 32 bits wide in the model; an entry's word 0 keeps 24.
 */
static uint32_t dm2_ust_counter_at(DM2State *s, int64_t when_ns)
{
    /* A field due before the last store to the register reads its base. */
    if (when_ns < s->ust_zero_ns) {
        return s->ust_base;
    }
    return s->ust_base + (when_ns - s->ust_zero_ns) /
           SGI_XG_VIDEO_GET_CLASS(s)->ust_tick_ns;
}

static uint32_t dm2_ust_counter(DM2State *s)
{
    return dm2_ust_counter_at(s, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
}

static void dm2_ust_set(DM2State *s, uint32_t value)
{
    s->ust_base = value;
    s->ust_zero_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    /* Fields still due from before would all be stamped with the base. */
    for (unsigned p = 0; p < PIPE_COUNT; p++) {
        if (s->pipe[p].next_field_ns) {
            s->pipe[p].next_field_ns = MAX(s->pipe[p].next_field_ns,
                                           s->ust_zero_ns);
        }
    }
}

static uint32_t dm2_ring_base(unsigned pipe)
{
    return pipe == PIPE_IN ? RING_BOARD_ADDR_IN : RING_BOARD_ADDR_OUT;
}

/*
 * Write the pipe's pending entry, if the entry at the head is free. A head
 * that still has VALID set holds the entry until the host clears it
 * ("Status ring and interrupt acknowledgement").
 */
/*
 * Whether an entry for the pipe can be written now: the GIF is configured
 * and the ring page at the head has a valid map RAM entry.
 */
static bool dm2_ring_ready(DM2State *s, unsigned p)
{
    DM2Pipe *pp = &s->pipe[p];

    return s->fpga[FPGA_GIF].done &&
           dm2_map_valid(s, dm2_ring_base(p) + pp->ring_head * RING_ENTRY_SIZE);
}

static void dm2_rx_next(DM2State *s);

/*
 * Drop the pipe's pending entry. If it carried link receive done, the host
 * will never be told of the frame and so never release the buffer: free it
 * and go on with the frames behind it.
 */
static void dm2_ring_drop(DM2State *s, unsigned p)
{
    DM2Pipe *pp = &s->pipe[p];
    bool had_rx = pp->pending_flags & RING_FLAG_LINK_RX;

    pp->pending = false;
    pp->pending_flags = 0;
    if (had_rx) {
        s->vbob.rx_busy = false;
        dm2_rx_next(s);
    }
}

static void dm2_ring_flush(DM2State *s, unsigned p)
{
    DM2Pipe *pp = &s->pipe[p];
    uint32_t board_addr = dm2_ring_base(p) + pp->ring_head * RING_ENTRY_SIZE;
    uint8_t zeros[RING_ENTRY_SIZE - 8] = { 0 };
    hwaddr host, packet;
    MemTxResult res;
    uint32_t cur;

    if (!pp->pending) {
        return;
    }
    /*
     * Before the GIF is configured, or while the ring page is unmapped,
     * there is nowhere to write: drop the entry without an error.
     */
    if (!s->fpga[FPGA_GIF].done || !dm2_map_valid(s, board_addr) ||
        !dm2_translate(s, board_addr, &host) ||
        !dm2_packet(s, host, &packet)) {
        dm2_ring_drop(s, p);
        return;
    }
    cur = address_space_ldl_be(&s->fabric_as, packet + 4,
                               MEMTXATTRS_UNSPECIFIED, &res);
    if (res != MEMTX_OK) {
        qemu_log_mask(LOG_GUEST_ERROR, TYPE_SGI_XT_DIGVID ": status ring "
                      "read at host 0x%" HWADDR_PRIx " failed\n", host);
        dm2_ring_drop(s, p);
        return;
    }
    if (cur & RING_FLAG_VALID) {
        trace_sgi_xt_digvid_ring_held(p, pp->ring_head);
        timer_mod(pp->poll_timer,
                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + RING_POLL_NS);
        return;
    }
    /* Word 0 before the flag word, so a consumer sees whole entries. */
    res = address_space_write(&s->fabric_as, packet + 8,
                             MEMTXATTRS_UNSPECIFIED, zeros, sizeof(zeros));
    if (res == MEMTX_OK) {
        address_space_stl_be(&s->fabric_as, packet,
                             pp->pending_ust & UST_MASK,
                             MEMTXATTRS_UNSPECIFIED, &res);
    }
    if (res == MEMTX_OK) {
        address_space_stl_be(&s->fabric_as, packet + 4,
                             pp->pending_flags | RING_FLAG_VALID,
                             MEMTXATTRS_UNSPECIFIED, &res);
    }
    if (res != MEMTX_OK) {
        qemu_log_mask(LOG_GUEST_ERROR, TYPE_SGI_XT_DIGVID ": status ring "
                      "write at host 0x%" HWADDR_PRIx " failed; entry "
                      "dropped\n", host);
        dm2_ring_drop(s, p);
        return;
    }
    trace_sgi_xt_digvid_ring_write(p, pp->ring_head, pp->pending_ust & UST_MASK,
                                   pp->pending_flags | RING_FLAG_VALID);
    pp->ring_head = (pp->ring_head + 1) % RING_ENTRIES;
    pp->pending = false;
    pp->pending_flags = 0;
    dm2_video_irq(s, p);
}

static void dm2_ring_post(DM2State *s, unsigned p, uint32_t flags)
{
    DM2Pipe *pp = &s->pipe[p];

    pp->pending_flags |= flags;
    pp->pending_ust = dm2_ust_counter(s);
    pp->pending = true;
    dm2_ring_flush(s, p);
}

/*
 * A field entry is stamped with the field's own time, not the moment the
 * host thread got to run its timer, so the stamps do not carry the host's
 * scheduling jitter.
 */
static void dm2_ring_post_at(DM2State *s, unsigned p, uint32_t flags,
                             int64_t when_ns)
{
    DM2Pipe *pp = &s->pipe[p];

    pp->pending_flags |= flags;
    pp->pending_ust = dm2_ust_counter_at(s, when_ns);
    pp->pending = true;
    dm2_ring_flush(s, p);
}

/* ---- Per-pipe field timing ---- */

typedef struct Rate {
    uint32_t num;
    uint32_t den;
} Rate;

/*
 * The field (segment for PsF, frame for progressive) rate of a timing the
 * endpoint was given. Anything else, including none given, runs at the
 * page's default of 1001/60000 s.
 */
static Rate dm2_field_rate(uint8_t code)
{
    switch (code) {
    case 4:  /* 625 */
    case 16: /* 1080 50i */
        return (Rate){ 50, 1 };
    case 6:  /* 720 60p */
    case 8:  /* 1080 60i */
        return (Rate){ 60, 1 };
    case 9:  /* 1080 29.97p */
        return (Rate){ 30000, 1001 };
    case 10: /* 1080 30p */
        return (Rate){ 30, 1 };
    case 11: /* 1080 23.98p */
        return (Rate){ 24000, 1001 };
    case 12: /* 1080 24p */
        return (Rate){ 24, 1 };
    case 13: /* 1080 23.98 PsF */
        return (Rate){ 48000, 1001 };
    case 14: /* 1080 24 PsF */
        return (Rate){ 48, 1 };
    case 15: /* 1080 25p */
        return (Rate){ 25, 1 };
    default:
        return (Rate){ 60000, 1001 };
    }
}

/*
 * "Timing record": the rows of the module's timing table, as the record
 * carries them, and the wire code each reaches. 1080 25 PsF has the bytes
 * of 1080 50i and no code of its own.
 */
typedef struct TimingRow {
    uint8_t code;
    uint16_t samples;
    uint16_t lines;
    uint8_t first_active;
    uint8_t clock;
    bool progressive;
} TimingRow;

static const TimingRow timing_rows[] = {
    { 3, 858, 525, 16, 1, false },
    { 4, 864, 625, 22, 1, false },
    { 8, 2200, 1125, 20, 5, false },
    { 7, 2200, 1125, 20, 4, false },
    { 16, 2640, 1125, 20, 5, false },
    { 10, 2200, 1125, 41, 5, true },
    { 9, 2200, 1125, 41, 4, true },
    { 15, 2640, 1125, 41, 5, true },
    { 12, 2750, 1125, 41, 5, true },
    { 11, 2750, 1125, 41, 4, true },
    { 14, 2750, 1125, 20, 5, false },
    { 13, 2750, 1125, 20, 4, false },
    { 17, 2200, 1125, 40, 4, false },
    { 6, 1650, 750, 25, 5, true },
    { 5, 1650, 750, 25, 4, true },
};

static unsigned dm2_code_side(uint8_t code)
{
    return code == TIMING_525 || code == TIMING_625 ? SIDE_SD : SIDE_HD;
}

/* The wire code of a record, or 0 when no row has its counts. */
static uint8_t dm2_record_code(const uint8_t *m)
{
    uint16_t samples = (m[4] << 8) | m[5];
    uint16_t lines = (m[8] << 8) | m[9];
    bool progressive = !(m[14] | m[15]);

    for (unsigned i = 0; i < ARRAY_SIZE(timing_rows); i++) {
        const TimingRow *r = &timing_rows[i];

        if (r->samples == samples && r->lines == lines &&
            r->first_active == m[16] && r->clock == m[18] &&
            r->progressive == progressive) {
            return r->code;
        }
    }
    return 0;
}

/*
 * "Timing record": line period is the samples per line over the luma
 * clock, the frame period is the lines times that, and a field is the
 * frame for a progressive record, else half. 0 for a record whose clock
 * code names no luma clock.
 */
static int64_t dm2_record_field_ns(const uint8_t *m)
{
    uint64_t samples = (m[4] << 8) | m[5];
    uint64_t lines = (m[8] << 8) | m[9];
    bool progressive = !(m[14] | m[15]);
    uint64_t pixels = samples * lines;
    int64_t frame;

    if (!pixels) {
        return 0;
    }
    /* Nanoseconds a frame takes at each luma clock, in kHz-scaled terms. */
    if (m[3] == 6) {
        frame = muldiv64(pixels, 1000000, 13500);
    } else if (m[18] == 5) {
        frame = muldiv64(pixels, 1000000, 74250);
    } else if (m[18] == 4) {
        /* 74.25 MHz / 1.001 */
        frame = muldiv64(pixels * 1001, 1000, 74250);
    } else {
        return 0;
    }
    return progressive ? frame : frame / 2;
}

/*
 * The field period: the property override, else the latest timing
 * record's, else 1001/60000 s.
 */
static int64_t dm2_field_period_ns(DM2State *s)
{
    DM2Vbob *v = &s->vbob;
    Rate r;

    if (!v->output_override && v->have_record[v->active_side]) {
        int64_t ns = dm2_record_field_ns(v->record[v->active_side]);

        if (ns) {
            return ns;
        }
    }
    r = dm2_field_rate(v->output_override);
    return muldiv64(NANOSECONDS_PER_SECOND, r.den, r.num);
}

/* ---- The XT-HDIO's raster and timing (xt-hdio.rst, "Model") ---- */

static uint32_t hdio_raster(DM2State *s, unsigned p)
{
    return s->gif[GIF_IDX(p == PIPE_IN ? 0x80003c : 0x800024)];
}

static bool hdio_progressive(DM2State *s, unsigned p)
{
    return hdio_raster(s, p) & HDIO_RASTER_PROGRESSIVE;
}

/* Whether one slot, and so one field interrupt, covers a whole frame. */
static bool hdio_whole_frame(DM2State *s, unsigned p)
{
    uint32_t ctl = s->pipe[p].ctl;

    return hdio_progressive(s, p) ||
           ((ctl & HDIO_CTL_INTERLEAVED) && !(ctl & HDIO_CTL_REPEAT));
}

/* The output's frame rate: the pixel clock over the samples of its raster. */
static void hdio_out_rate(DM2State *s, uint32_t *num, uint32_t *den)
{
    uint32_t v = s->gif[GIF_IDX(HDIO_OUT_RASTER)];
    uint32_t samples = extract32(v, 0, 12) + 1;
    uint32_t lines = extract32(v, 12, 11) + 1;
    bool integer = s->hdio_integer_rate || samples == HDIO_SAMPLES_25HZ;
    uint64_t n = HDIO_CLOCK_HZ * 1000ull;
    uint64_t d = (uint64_t)samples * lines * (integer ? 1000 : 1001);
    uint64_t a = n, b = d;

    /* No raster yet, or none a format has: run as 59.94 fields a second. */
    if (HDIO_CLOCK_HZ / (samples * lines) > HDIO_MAX_RATE) {
        *num = 30000;
        *den = 1001;
        return;
    }
    while (b) {
        uint64_t rest = a % b;

        a = b;
        b = rest;
    }
    n /= a;
    d /= a;
    while (n > INT32_MAX || d > INT32_MAX) {
        n >>= 1;
        d >>= 1;
    }
    *num = n;
    *den = MAX(d, 1);
}

static int64_t hdio_period_ns(DM2State *s, unsigned p)
{
    SGIVideoFormat f;
    uint32_t num, den;
    int64_t frame;

    if (p == PIPE_IN && s->in_source &&
        sgi_video_source_signal(s->in_source, &f) && f.rate_num) {
        num = f.rate_num;
        den = f.rate_den;
    } else {
        hdio_out_rate(s, &num, &den);
    }
    frame = muldiv64(NANOSECONDS_PER_SECOND, den, num);
    return hdio_whole_frame(s, p) ? frame : frame / 2;
}

/*
 * The picture one slot holds. The line length is in words and the packing is
 * the user's, so the width is the format width that packs to that length.
 */
static bool hdio_format(DM2State *s, unsigned p, SGIVideoFormat *fmt)
{
    static const unsigned widths[] = { 1920, 1280, 720 };
    uint32_t raster = hdio_raster(s, p);
    size_t line = extract32(raster, 0, 12) * 4;
    bool weave = hdio_whole_frame(s, p) && !hdio_progressive(s, p);

    for (unsigned i = 0; i < ARRAY_SIZE(widths); i++) {
        if (ROUND_UP(sgi_video_packed_row_bytes(s->packing, widths[i]), 8) !=
            line) {
            continue;
        }
        fmt->width = widths[i];
        fmt->height = extract32(raster, 12, 12) * (weave ? 2 : 1);
        fmt->fields = weave ? SGI_VIDEO_TFF : SGI_VIDEO_PROGRESSIVE;
        fmt->depth = sgi_video_packing_depth(s->packing);
        hdio_out_rate(s, &fmt->rate_num, &fmt->rate_den);
        if (!hdio_whole_frame(s, p)) {
            fmt->rate_num *= 2;
        }
        return sgi_video_format_valid(fmt);
    }
    if (line) {
        qemu_log_mask(LOG_GUEST_ERROR, TYPE_SGI_XT_HDIO ": a line of %zu "
                      "bytes is no format's in %s; no picture\n", line,
                      sgi_video_packing_name(s->packing));
    }
    return false;
}

/* A flipped buffer starts at its last line, or the last of either field. */
static bool hdio_bottom_up(DM2State *s, unsigned p, uint32_t lines,
                           uint32_t line)
{
    bool weave = hdio_whole_frame(s, p) && !hdio_progressive(s, p);
    uint32_t start = dm2_start(s, p);

    return start && (start == (lines - 1) * line ||
                     (weave && start == (lines - 2) * line));
}

/*
 * Where a slot's buffer ends and, when it is flipped, the length of the
 * lines to turn over; else 0.
 */
static uint32_t hdio_buffer(DM2State *s, unsigned p, uint32_t *flip)
{
    uint32_t raster = hdio_raster(s, p);
    uint32_t line = extract32(raster, 0, 12) * 4;
    uint32_t lines = extract32(raster, 12, 12);
    uint32_t start = dm2_start(s, p);

    if (hdio_whole_frame(s, p) && !hdio_progressive(s, p)) {
        lines *= 2;
    }
    *flip = hdio_bottom_up(s, p, lines, line) ? line : 0;
    return MIN((*flip ? 0 : start) + lines * line, SLOT_WINDOW);
}

static void hdio_turn_over(uint8_t *buf, uint32_t len, uint32_t line)
{
    g_autofree uint8_t *tmp = g_malloc(line);

    for (uint32_t a = 0, b = len / line; a + 1 < b; a++) {
        b--;
        memcpy(tmp, buf + a * line, line);
        memcpy(buf + a * line, buf + b * line, line);
        memcpy(buf + b * line, tmp, line);
    }
}

static bool dm2_pipe_running(DM2State *s, unsigned p);

/* The input has a signal from its source, or from the output by a cable. */
static bool hdio_input_present(DM2State *s)
{
    SGIVideoFormat f;

    if (s->in_source) {
        return sgi_video_source_signal(s->in_source, &f) && f.width >= 1280;
    }
    return s->hdio_loopback && dm2_pipe_running(s, PIPE_OUT);
}

/*
 * The input pipe has a signal when the HD or the SD input slot (bytes 4
 * and 6 of the input-signal reply, slots 0 and 2) is present.
 */
#define INPUT_SLOT_HD   0
#define INPUT_SLOT_SD   2

static uint8_t dm2_side_output(DM2State *s, unsigned side);

/* The side of the output jack a cable starts at (jack plus one). */
static unsigned dm2_cable_side(uint8_t cable)
{
    return cable > 2 ? SIDE_SD : SIDE_HD;
}

/*
 * The wire code of a source's raster, for the rows the module's table
 * has, or 0 for a raster none of them matches.
 */
static uint8_t dm2_source_code(const SGIVideoFormat *f)
{
    bool tff = f->fields != SGI_VIDEO_PROGRESSIVE;
    unsigned n = f->rate_num, d = f->rate_den;

    /* The module's 525 raster is 244 + 243 lines; 486 is the usual count. */
    if (f->width == 720 && (f->height == 486 || f->height == 487) && tff &&
        n == 30000 && d == 1001) {
        return TIMING_525;
    }
    if (f->width == 720 && f->height == 576 && tff && n == 25 && d == 1) {
        return TIMING_625;
    }
    if (f->width == 1920 && f->height == 1080) {
        static const struct {
            unsigned n, d;
            bool tff;
            uint8_t code;
        } rows[] = {
            { 30000, 1001, true, 7 }, { 30, 1, true, 8 },
            { 25, 1, true, 16 }, { 30000, 1001, false, 9 },
            { 30, 1, false, 10 }, { 25, 1, false, 15 },
            { 24, 1, false, 12 }, { 24000, 1001, false, 11 },
        };

        for (unsigned i = 0; i < ARRAY_SIZE(rows); i++) {
            if (rows[i].n == n && rows[i].d == d && rows[i].tff == tff) {
                return rows[i].code;
            }
        }
    }
    if (f->width == 1280 && f->height == 720 && !tff && d != 0) {
        return n == 60000 && d == 1001 ? 5 : n == 60 && d == 1 ? 6 : 0;
    }
    return 0;
}

/* The input slot a source feeds: HD or SD by its timing's side. */
static bool dm2_source_slot(DM2State *s, unsigned slot, uint8_t *code)
{
    SGIVideoFormat f;
    uint8_t c;

    if (!s->in_source || !sgi_video_source_signal(s->in_source, &f)) {
        return false;
    }
    c = dm2_source_code(&f);
    if (!c || slot != (dm2_code_side(c) == SIDE_SD ? INPUT_SLOT_SD :
                                                     INPUT_SLOT_HD)) {
        return false;
    }
    *code = c;
    return true;
}

/*
 * "Genlock and lock reporting", the cable: a fitted cable carries its
 * output jack's timing, so the input slot has a signal when that output's
 * side has a timing and none otherwise. A slot without a cable is the
 * properties'.
 */
static bool dm2_slot_present(DM2State *s, unsigned slot)
{
    DM2Vbob *v = &s->vbob;
    uint8_t code;

    if (dm2_source_slot(s, slot, &code)) {
        return true;
    }
    if (slot < VBOB_CABLE_SLOTS && v->cable[slot]) {
        return dm2_side_output(s, dm2_cable_side(v->cable[slot])) != 0;
    }
    return v->present & BIT(slot);
}

static uint8_t dm2_slot_timing(DM2State *s, unsigned slot)
{
    DM2Vbob *v = &s->vbob;
    uint8_t code;

    if (!dm2_slot_present(s, slot)) {
        return TIMING_NONE;
    }
    if (dm2_source_slot(s, slot, &code)) {
        return code;
    }
    if (slot < VBOB_CABLE_SLOTS && v->cable[slot]) {
        return dm2_side_output(s, dm2_cable_side(v->cable[slot]));
    }
    return v->input_timings[slot];
}

static bool dm2_input_present(DM2State *s)
{
    if (dm2_is_hdio(s)) {
        return hdio_input_present(s);
    }
    return dm2_slot_present(s, INPUT_SLOT_HD) ||
           dm2_slot_present(s, INPUT_SLOT_SD);
}

/* Whether a cable ends at an input slot, and one starts on the output side. */
static bool dm2_cabled_input(DM2State *s)
{
    if (dm2_is_hdio(s)) {
        return s->hdio_loopback;
    }
    for (unsigned i = 0; i < VBOB_CABLE_SLOTS; i++) {
        if (s->vbob.cable[i]) {
            return true;
        }
    }
    return false;
}

static bool dm2_cabled_output(DM2State *s)
{
    DM2Vbob *v = &s->vbob;
    /* The side the output drives: the override's, else the latest record's. */
    unsigned side = v->output_override ? dm2_code_side(v->output_override) :
                                         v->active_side;

    if (dm2_is_hdio(s)) {
        return s->hdio_loopback;
    }
    for (unsigned i = 0; i < VBOB_CABLE_SLOTS; i++) {
        if (v->cable[i] && dm2_cable_side(v->cable[i]) == side) {
            return true;
        }
    }
    return false;
}

static uint32_t dm2_enable_reg(DM2State *s, unsigned p)
{
    return s->gif[GIF_IDX(p == PIPE_IN ? 0x80180c : 0x80200c)];
}

/*
 * A pipe runs its fields while its video enable is set or a slot is armed,
 * and the input pipe only with an input signal ("Interrupts" and "The data
 * transfer").
 */
static bool dm2_pipe_running(DM2State *s, unsigned p)
{
    DM2Pipe *pp = &s->pipe[p];

    if (!s->fpga[FPGA_GIF].done) {
        return false;
    }
    if (!(pp->armed || (dm2_enable_reg(s, p) & EN_VIDEO))) {
        return false;
    }
    return p == PIPE_OUT || dm2_input_present(s);
}

/* A linked source sets the input pipe's raster; all else is the VBOB's. */
static bool dm2_in_format(DM2State *s, unsigned p, SGIVideoFormat *f)
{
    return p == PIPE_IN && s->in_source &&
           sgi_video_source_signal(s->in_source, f) && dm2_source_code(f);
}

static int64_t dm2_pipe_period_ns(DM2State *s, unsigned p)
{
    SGIVideoFormat f;

    if (dm2_is_hdio(s)) {
        return hdio_period_ns(s, p);
    }
    if (dm2_in_format(s, p, &f)) {
        int64_t frame = muldiv64(NANOSECONDS_PER_SECOND, f.rate_den,
                                 f.rate_num);

        return f.fields == SGI_VIDEO_PROGRESSIVE ? frame : frame / 2;
    }
    return dm2_field_period_ns(s);
}

static unsigned dm2_buffer_fields(DM2State *s);
static void dm2_vbob_notify(DM2State *s);

static unsigned dm2_pipe_fields(DM2State *s, unsigned p)
{
    SGIVideoFormat f;

    /* The driver counts the two fields of a frame in one interrupt. */
    if (dm2_is_hdio(s)) {
        return 1;
    }
    if (dm2_in_format(s, p, &f)) {
        return f.fields == SGI_VIDEO_PROGRESSIVE ? 1 : 2;
    }
    return dm2_buffer_fields(s);
}

static void dm2_pipe_update(DM2State *s, unsigned p)
{
    DM2Pipe *pp = &s->pipe[p];

    if (!pp->field_timer) {
        return;
    }
    if (p == PIPE_OUT && s->hdio_loopback) {
        dm2_vbob_notify(s);
    }
    if (dm2_pipe_running(s, p)) {
        if (!timer_pending(pp->field_timer)) {
            int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
            int64_t period = dm2_pipe_period_ns(s, p);
            int64_t when = (pp->next_field_ns ? pp->next_field_ns : now) +
                           period;

            /*
             * Each field is one period after the last, not after its run. Late
             * ones come at twice the pace, for the guest to requeue buffers.
             */
            pp->next_field_ns = MAX(when, now - FIELD_CATCH_UP_NS);
            timer_mod(pp->field_timer, pp->next_field_ns >= now ?
                                       pp->next_field_ns :
                                       MAX(now, pp->run_ns + period / 2));
        }
    } else {
        timer_del(pp->field_timer);
        pp->next_field_ns = 0;
        pp->last_tick_ns = 0;
    }
}

static bool dm2_slot_start_page(DM2State *s, unsigned p, unsigned slot)
{
    uint32_t start = dm2_start(s, p);
    uint32_t window = p == PIPE_IN ? 0 : SLOT_WINDOW_OUT;
    hwaddr host;

    /* Validate the page of the first start address; no payload moves. */
    return dm2_translate(s, window + slot * SLOT_WINDOW + start, &host);
}

/*
 * Field interrupts in one buffer: 2 for an interlaced timing, whose
 * INTERLEAVED buffer is a frame, and 1 for a progressive one and before
 * any timing is known ("The data transfer").
 */
static unsigned dm2_buffer_fields(DM2State *s)
{
    DM2Vbob *v = &s->vbob;

    if (v->output_override) {
        for (unsigned i = 0; i < ARRAY_SIZE(timing_rows); i++) {
            if (timing_rows[i].code == v->output_override) {
                return timing_rows[i].progressive ? 1 : 2;
            }
        }
        return 2;
    }
    if (v->have_record[v->active_side]) {
        const uint8_t *m = v->record[v->active_side];

        return (m[14] | m[15]) ? 2 : 1;
    }
    return 1;
}

/*
 * Bytes mapped from a board address to the end of its slot window or the
 * first invalid page. The driver invalidates the page after a buffer, so
 * the run is the buffer rounded up to a page.
 */
static uint32_t dm2_mapped_run(DM2State *s, uint32_t addr, uint32_t end)
{
    uint32_t n = 0;

    while (addr < end && dm2_map_valid(s, addr)) {
        uint32_t next = MIN(((addr >> MAP_PAGE_SHIFT) + 1) << MAP_PAGE_SHIFT,
                            end);

        n += next - addr;
        addr = next;
    }
    return n;
}

/* Move bytes between a board address range, known mapped, and the buffer. */
static bool dm2_move(DM2State *s, uint32_t addr, uint8_t *buf, uint32_t len,
                     bool to_host)
{
    while (len) {
        uint32_t n = MIN(len, (1u << MAP_PAGE_SHIFT) -
                              (addr & ((1u << MAP_PAGE_SHIFT) - 1)));
        hwaddr host, packet;
        MemTxResult res;

        if (!dm2_translate(s, addr, &host) || !dm2_packet(s, host, &packet)) {
            return false;
        }
        res = address_space_rw(&s->fabric_as, packet, MEMTXATTRS_UNSPECIFIED,
                               buf, n, to_host);
        if (res != MEMTX_OK) {
            qemu_log_mask(LOG_GUEST_ERROR, TYPE_SGI_XT_DIGVID ": video DMA "
                          "at host 0x%" HWADDR_PRIx " failed\n", host);
            return false;
        }
        addr += n;
        buf += n;
        len -= n;
    }
    return true;
}

/*
 * "The data transfer", the cable: a completed output slot's bytes, from its
 * first start address to the end of its mapped buffer, are what the output
 * jack sends. The copy is raw, as if the packers and converters were the
 * identity.
 */
static void dm2_loop_capture(DM2State *s, unsigned slot)
{
    uint32_t base = SLOT_WINDOW_OUT + slot * SLOT_WINDOW;
    uint32_t addr = base + dm2_start(s, PIPE_OUT);
    uint32_t len, flip = 0, end = SLOT_WINDOW;

    s->loop_len = 0;
    if (!dm2_cabled_output(s)) {
        return;
    }
    if (dm2_is_hdio(s)) {
        end = hdio_buffer(s, PIPE_OUT, &flip);
        addr = flip ? base : addr;
    }
    len = dm2_mapped_run(s, addr, base + end);
    s->loop_frame = g_realloc(s->loop_frame, MAX(len, 1));
    if (dm2_move(s, addr, s->loop_frame, len, false)) {
        s->loop_len = len;
        if (flip) {
            hdio_turn_over(s->loop_frame, len, flip);
        }
    }
}

/* A completed input slot receives the frame the cable carried, once. */
static void dm2_loop_deliver(DM2State *s, unsigned slot)
{
    uint32_t base = slot * SLOT_WINDOW;
    uint32_t addr = base + dm2_start(s, PIPE_IN);
    uint32_t len, flip = 0, end = SLOT_WINDOW;

    if (!s->loop_len || !dm2_cabled_input(s)) {
        return;
    }
    if (dm2_is_hdio(s)) {
        end = hdio_buffer(s, PIPE_IN, &flip);
        addr = flip ? base : addr;
    }
    len = MIN(s->loop_len, dm2_mapped_run(s, addr, base + end));
    s->loop_len = 0;
    if (flip) {
        hdio_turn_over(s->loop_frame, len, flip);
    }
    dm2_move(s, addr, s->loop_frame, len, true);
}

/* "Payload": the latest timing record's raster (bytes 6, 7, 10 to 15). */
static bool dm2_out_format(DM2State *s, SGIVideoFormat *fmt)
{
    DM2Vbob *v = &s->vbob;
    const uint8_t *m = v->record[v->active_side];
    uint8_t code;
    unsigned h2 = (m[14] << 8) | m[15];

    if (dm2_is_hdio(s)) {
        return hdio_format(s, PIPE_OUT, fmt);
    }
    if (!v->have_record[v->active_side]) {
        return false;
    }
    code = v->output_override ? v->output_override : dm2_record_code(m);
    fmt->width = (m[6] << 8) | m[7];
    fmt->height = ((m[10] << 8) | m[11]) + h2;
    fmt->fields = h2 ? SGI_VIDEO_TFF : SGI_VIDEO_PROGRESSIVE;
    fmt->depth = sgi_video_packing_depth(s->packing);
    if (code) {
        Rate r = dm2_field_rate(code);

        /* An interlaced frame is two fields (or PsF segments). */
        fmt->rate_num = h2 && !(r.num & 1) ? r.num / 2 : r.num;
        fmt->rate_den = h2 && (r.num & 1) ? r.den * 2 : r.den;
    } else {
        fmt->rate_num = NANOSECONDS_PER_SECOND;
        fmt->rate_den = dm2_field_period_ns(s) * (h2 ? 2 : 1);
    }
    return sgi_video_format_valid(fmt);
}

/*
 * Flame's RGB frame is bottom-up: the two starts are its last two lines,
 * in the 525 order or the 625 one (the same rule on both pipes).
 */
static bool dm2_bottom_up(DM2State *s, unsigned p, uint32_t start,
                          uint32_t second, unsigned height, size_t row)
{
    if (dm2_is_hdio(s)) {
        return hdio_bottom_up(s, p, height, row);
    }
    if (!(s->packing == SGI_PACK_444_8 || s->packing == SGI_PACK_444_10) ||
        height <= 2) {
        return false;
    }
    return (start == (height - 2) * row && second == start + row) ||
           (start == (height - 1) * row && second == start - row);
}

/* A frame the mapped run cannot hold usually means a wrong x-packing. */
static void dm2_log_short_frame(DM2State *s, const char *pipe, uint32_t from,
                                uint32_t start, uint32_t second,
                                unsigned rows, unsigned height)
{
    qemu_log_mask(LOG_GUEST_ERROR, TYPE_SGI_XT_DIGVID ": %s slot maps %u of "
                  "%u lines of %s from slot offset 0x%x (starts 0x%x, 0x%x); "
                  "the rest are not transferred\n", pipe, rows, height,
                  sgi_video_packing_name(s->packing), from, start, second);
}

/*
 * A completed output slot: show its frame, give it to the sink. A whole frame
 * stays packed, since converting a large one here would hold up the fields.
 */
static void dm2_out_frame(DM2State *s, unsigned slot)
{
    uint32_t base = SLOT_WINDOW_OUT + slot * SLOT_WINDOW;
    uint32_t start = dm2_start(s, PIPE_OUT);
    uint32_t second = dm2_second_start(s, PIPE_OUT);
    uint32_t addr = base + start;
    SGIVideoFormat fmt;
    SGIVideoFrame *f;
    g_autofree uint8_t *buf = NULL;
    size_t row;
    unsigned rows;
    bool bottom_up;

    if (!dm2_out_format(s, &fmt)) {
        return;
    }
    row = sgi_video_packed_row_bytes(s->packing, fmt.width);
    bottom_up = dm2_bottom_up(s, PIPE_OUT, start, second, fmt.height, row);
    if (bottom_up) {
        addr = base;
    }
    rows = MIN(fmt.height, dm2_mapped_run(s, addr, base + SLOT_WINDOW) / row);
    if (rows < fmt.height) {
        dm2_log_short_frame(s, "output", addr - base, start, second, rows,
                            fmt.height);
    }
    buf = g_malloc(row * MAX(rows, 1));
    if (!dm2_move(s, addr, buf, row * rows, false)) {
        f = sgi_video_frame_new(&fmt);
    } else if (rows == fmt.height) {
        if (bottom_up) {
            uint8_t *down = g_malloc(row * rows);

            for (unsigned y = 0; y < rows; y++) {
                memcpy(down + y * row, buf + (rows - 1 - y) * row, row);
            }
            g_free(buf);
            buf = down;
        }
        f = sgi_video_frame_new_packed(&fmt, s->packing, g_steal_pointer(&buf));
    } else {
        f = sgi_video_frame_new(&fmt);
        for (unsigned y = 0; y < fmt.height; y++) {
            unsigned src = bottom_up ? fmt.height - 1 - y : y;

            if (src < rows) {
                sgi_video_unpack_row(s->packing, buf + src * row, f, y);
            }
        }
    }
    if (s->scanout.mode.width != fmt.width ||
        s->scanout.mode.height != fmt.height) {
        sgi_scanout_set_mode(&s->scanout, &(SGIScanoutMode){
            .width = fmt.width, .height = fmt.height });
    }
    sgi_video_frame_free(s->out_frame);
    s->out_frame = f;
    sgi_scanout_invalidate_all(&s->scanout);
    if (s->out_sink) {
        sgi_video_sink_put_frame(s->out_sink, f);
    }
}

static void dm2_scanout_row(void *opaque, unsigned y, uint32_t *dst)
{
    DM2State *s = opaque;

    if (s->out_frame && y < s->out_frame->fmt.height) {
        sgi_video_row_rgb(s->out_frame, y, dst);
    } else {
        memset(dst, 0, s->scanout.mode.width * sizeof(*dst));
    }
}

static const SGIHeadOps dm2_scanout_ops = {
    .resolve_row = dm2_scanout_row,
};

/*
 * A completed input slot receives the source's next frame, packed per the
 * packing property, from its first start address, or from offset 0 and
 * flipped for a bottom-up RGB buffer. False when the source has lost its
 * signal; a source that is merely behind repeats a frame.
 */
static bool dm2_in_frame(DM2State *s, unsigned slot)
{
    uint32_t base = slot * SLOT_WINDOW;
    uint32_t start = dm2_start(s, PIPE_IN);
    uint32_t second = dm2_second_start(s, PIPE_IN);
    uint32_t addr = base + start;
    const SGIVideoFrame *f = sgi_video_source_next(s->in_source);
    g_autofree uint8_t *buf = NULL;
    size_t row;
    unsigned rows;
    bool bottom_up, packed;

    sgi_video_source_pack_ahead(s->in_source, s->packing);
    if (!f) {
        SGIVideoFormat fmt;

        return sgi_video_source_signal(s->in_source, &fmt);
    }
    if (dm2_is_hdio(s) && !hdio_whole_frame(s, PIPE_IN) &&
        !s->field_source_logged) {
        s->field_source_logged = true;
        qemu_log_mask(LOG_UNIMP, TYPE_SGI_XT_HDIO ": separate fields of an "
                      "in-source are not modelled; each field is given the "
                      "top of the next frame\n");
    }
    row = sgi_video_packed_row_bytes(s->packing, f->fmt.width);
    bottom_up = dm2_bottom_up(s, PIPE_IN, start, second, f->fmt.height, row);
    if (bottom_up) {
        addr = base;
    }
    rows = MIN(f->fmt.height,
               dm2_mapped_run(s, addr, base + SLOT_WINDOW) / row);
    if (rows < f->fmt.height) {
        dm2_log_short_frame(s, "input", addr - base, start, second, rows,
                            f->fmt.height);
    }
    packed = f->packed && f->packed_as == s->packing;
    if (packed && !bottom_up) {
        dm2_move(s, addr, f->packed, row * rows, true);
        return true;
    }
    buf = g_malloc(row * MAX(rows, 1));
    for (unsigned y = 0; y < rows; y++) {
        unsigned from = bottom_up ? f->fmt.height - 1 - y : y;

        if (packed) {
            memcpy(buf + y * row, f->packed + from * row, row);
        } else {
            sgi_video_pack_row(s->packing, f, from, buf + y * row);
        }
    }
    dm2_move(s, addr, buf, row * rows, true);
    return true;
}

static void dm2_field_tick(DM2State *s, unsigned p)
{
    DM2Class *dc = SGI_XG_VIDEO_GET_CLASS(s);
    DM2Pipe *pp = &s->pipe[p];
    uint32_t flags = RING_FLAG_FIELD;
    bool prev_parity = pp->field_ints & 1;
    unsigned fields = dm2_pipe_fields(s, p);
    int64_t field_ns = pp->next_field_ns;
    bool signal_lost = false;

    pp->run_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    /* "Pipe start, counters and timing": 1 on a stream's first field. */
    if (!(pp->field_ints & 1) || (dm2_is_hdio(s) && hdio_whole_frame(s, p))) {
        flags |= dc->parity_flag;
    }
    pp->field_ints++;
    /* A buffer completes on the last field interrupt of its frame. */
    if (pp->queued && !(pp->field_ints % fields)) {
        unsigned slot = pp->queue[0];

        memmove(pp->queue, pp->queue + 1, --pp->queued);
        pp->armed &= ~BIT(slot);
        /* An invalid page raises the error and aborts the slot. */
        if (dm2_slot_start_page(s, p, slot)) {
            flags |= RING_FLAG_SLOT_DONE(slot);
            if (p == PIPE_OUT) {
                dm2_loop_capture(s, slot);
                dm2_out_frame(s, slot);
            } else if (s->in_source) {
                signal_lost = !dm2_in_frame(s, slot);
            } else {
                dm2_loop_deliver(s, slot);
            }
        } else {
            flags |= RING_FLAG_SLOT_ABORTED(slot);
        }
        /* Flag 1 tracks the parity flag of the previous field entry. */
        if (fields == 2 && prev_parity) {
            flags |= RING_FLAG_ONE;
        }
    }
    if (trace_event_get_state_backends(TRACE_SGI_XT_DIGVID_FIELD)) {
        int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

        trace_sgi_xt_digvid_field(p, now - field_ns,
                                  pp->last_tick_ns ? now - pp->last_tick_ns : 0,
                                  pp->armed, pp->queued, pp->field_ints, flags,
                                  qemu_clock_get_ns(QEMU_CLOCK_REALTIME));
        pp->last_tick_ns = now;
    }
    dm2_ring_post_at(s, p, flags, field_ns);
    if (signal_lost) {
        dm2_vbob_notify(s);
    }
    dm2_pipe_update(s, p);
}

static void dm2_field_tick_out(void *opaque)
{
    dm2_field_tick(opaque, PIPE_OUT);
}

static void dm2_field_tick_in(void *opaque)
{
    dm2_field_tick(opaque, PIPE_IN);
}

static void dm2_ring_poll_out(void *opaque)
{
    dm2_ring_flush(opaque, PIPE_OUT);
}

static void dm2_ring_poll_in(void *opaque)
{
    dm2_ring_flush(opaque, PIPE_IN);
}

/* "DMA control word". */
static uint32_t dm2_ctl_read(DM2State *s, unsigned p)
{
    DM2Pipe *pp = &s->pipe[p];

    return pp->ctl | pp->armed | (pp->ie ? CTL_IE : 0);
}

static void dm2_ctl_write(DM2State *s, unsigned p, uint32_t value)
{
    DM2Pipe *pp = &s->pipe[p];

    if (dm2_is_hdio(s)) {
        pp->ctl = value & HDIO_CTL_STORE;
        if ((value & HDIO_CTL_REPEAT) && !s->repeat_logged) {
            s->repeat_logged = true;
            qemu_log_mask(LOG_UNIMP, TYPE_SGI_XT_HDIO ": the repeat-one-field "
                          "mode is not modelled; each field completes a "
                          "slot\n");
        }
    } else {
        pp->ctl = value & (p == PIPE_IN ? CTL_STORE_IN : CTL_STORE_OUT);
    }
    pp->ie = value & CTL_IE;
    if (value & CTL_ABORT) {
        /*
         * "Abort": slot-aborted for each armed incomplete slot in arming
         * order, one entry each; the latches clear and the bit is not kept.
         */
        uint8_t queue[SLOTS];
        unsigned n = pp->queued;

        memcpy(queue, pp->queue, sizeof(queue));
        pp->armed = 0;
        pp->queued = 0;
        for (unsigned i = 0; i < n; i++) {
            dm2_ring_post(s, p, RING_FLAG_SLOT_ABORTED(queue[i]));
        }
    } else {
        for (unsigned k = 0; k < SLOTS; k++) {
            if ((value & BIT(k)) && !(pp->armed & BIT(k))) {
                pp->armed |= BIT(k);
                pp->queue[pp->queued++] = k;
            }
        }
    }
    dm2_pipe_update(s, p);
}

/* ---- The VBOB endpoint ---- */

/*
 * "Genlock and lock reporting": the supported genlock input timings and the
 * output timings that lock to each (the owner's guide, Table 5-3), by wire
 * code. The table does not name 1080 29.97p or 30p, which have no genlock.
 */
static uint32_t dm2_genlock_outputs(uint8_t reference)
{
    switch (reference) {
    case 3:  /* 525 */
        return BIT(7) | BIT(5) | BIT(11) | BIT(13) | BIT(17);
    case 4:  /* 625 */
        return BIT(16) | BIT(15);
    case 5:  /* 720 59.94p */
    case 7:  /* 1080 59.94i */
    case 17: /* 1035 59.94i */
        return BIT(5) | BIT(17) | BIT(7) | BIT(11) | BIT(13);
    case 6:  /* 720 60p */
        return BIT(6) | BIT(12) | BIT(14) | BIT(8);
    case 8:  /* 1080 60i */
        return BIT(8) | BIT(6) | BIT(12) | BIT(14);
    case 11: /* 1080 23.98p */
    case 13: /* 1080 23.98 PsF */
        return BIT(11) | BIT(13);
    case 12: /* 1080 24p */
    case 14: /* 1080 24 PsF */
        return BIT(12) | BIT(14);
    case 15: /* 1080 25p */
    case 16: /* 1080 50i */
        return BIT(15) | BIT(16);
    default:
        return 0;
    }
}

/*
 * The output timing a side reports: the property override when it names
 * this side's standard, else the code of the side's latest record.
 */
static uint8_t dm2_side_output(DM2State *s, unsigned side)
{
    DM2Vbob *v = &s->vbob;

    if (v->output_override && dm2_code_side(v->output_override) == side) {
        return v->output_override;
    }
    return v->have_record[side] ? dm2_record_code(v->record[side]) : 0;
}

/*
 * The input slot that carries a side's reference, by wire source ("Replies
 * and status", the input-signal table): HD output jack A byte 4, jack B
 * byte 5, analog byte 8; SD output byte 6, byte 7, byte 9.
 */
static unsigned dm2_reference_slot(unsigned side, unsigned source)
{
    static const uint8_t slots[SIDES][3] = { { 0, 1, 4 }, { 2, 3, 5 } };

    return slots[side][source - 1];
}

/*
 * Lock state and detected timing of one side. Internal genlock, and an
 * unknown source value, is locked with the side's output timing. An
 * external source is locked when its slot holds a reference that Table 5-3
 * (HD) or the same standard (SD) pairs with the output timing; otherwise it
 * is unlocked and the detected timing is none.
 */
static bool dm2_side_lock(DM2State *s, unsigned side, uint8_t *code)
{
    DM2Vbob *v = &s->vbob;
    uint8_t out = dm2_side_output(s, side);
    unsigned source = v->source[side];
    unsigned slot;
    uint8_t ref;

    if (source < 1 || source > 3) {
        *code = out;
        return true;
    }
    slot = dm2_reference_slot(side, source);
    ref = dm2_slot_timing(s, slot);
    *code = TIMING_NONE;
    if (!dm2_slot_present(s, slot) || !out) {
        return false;
    }
    if (side == SIDE_SD ? ref != out :
        !(dm2_genlock_outputs(ref) & BIT(out))) {
        return false;
    }
    *code = ref;
    return true;
}

/* The detected input timing of the HD and SD input slots. */
static void dm2_input_codes(DM2State *s, uint8_t codes[2])
{
    codes[0] = dm2_slot_timing(s, INPUT_SLOT_HD);
    codes[1] = dm2_slot_timing(s, INPUT_SLOT_SD);
}

/* Put the frame in the receive buffer and tell the frame's pipe. */
static void dm2_rx_deposit(DM2State *s, const DM2Frame *f)
{
    DM2Vbob *v = &s->vbob;
    unsigned pipe = f->bytes[1] ? PIPE_IN : PIPE_OUT;

    /*
     * A frame the host can never be told about must not occupy the buffer,
     * or no later frame would be deposited: drop it with its entry.
     */
    if (!dm2_ring_ready(s, pipe)) {
        qemu_log_mask(LOG_UNIMP, TYPE_SGI_XT_DIGVID ": VBOB frame for pipe "
                      "%u dropped: no status ring to report it in\n", pipe);
        return;
    }
    for (unsigned k = 0; k < VBOB_WORDS; k++) {
        s->gif[GIF_IDX(CLINK_RX_FIRST + 8 * k)] =
            (f->bytes[2 * k] << 8) | f->bytes[2 * k + 1];
    }
    v->rx_busy = true;
    dm2_ring_post(s, pipe, RING_FLAG_LINK_RX);
}

static void dm2_rx_send(DM2State *s, const DM2Frame *f)
{
    DM2Vbob *v = &s->vbob;

    if (!v->rx_busy) {
        dm2_rx_deposit(s, f);
        return;
    }
    if (v->rxq_count == VBOB_RXQ) {
        qemu_log_mask(LOG_GUEST_ERROR, TYPE_SGI_XT_DIGVID ": VBOB frame "
                      "queue full; frame dropped\n");
        return;
    }
    v->rxq[(v->rxq_head + v->rxq_count++) % VBOB_RXQ] = *f;
}

/*
 * Deposit queued frames until one posts, or none is left: a frame whose
 * ring cannot take its entry is dropped and the next is tried.
 */
static void dm2_rx_next(DM2State *s)
{
    DM2Vbob *v = &s->vbob;

    while (!v->rx_busy && v->rxq_count) {
        DM2Frame f = v->rxq[v->rxq_head];

        v->rxq_head = (v->rxq_head + 1) % VBOB_RXQ;
        v->rxq_count--;
        dm2_rx_deposit(s, &f);
    }
}

static void dm2_rx_release(DM2State *s)
{
    s->vbob.rx_busy = false;
    dm2_rx_next(s);
}

/*
 * Report a change in a side's lock state with an 0xa6 frame on pipe 0's
 * ring, and in the input signal with an 0xa7 frame and status flags on
 * pipe 1's ("Genlock and lock reporting").
 */
static void dm2_vbob_notify(DM2State *s)
{
    DM2Vbob *v = &s->vbob;
    uint8_t codes[2];
    bool present = dm2_input_present(s);
    DM2Frame f = { { 0 } };

    if (dm2_is_hdio(s)) {
        if (present != v->reported_present) {
            v->reported_present = present;
            dm2_ring_post(s, PIPE_IN, present ? RING_FLAG_INPUT_CHANGE :
                          RING_FLAG_INPUT_CHANGE | RING_FLAG_INPUT_OFF);
        }
        dm2_pipe_update(s, PIPE_IN);
        return;
    }

    for (unsigned side = 0; side < SIDES; side++) {
        uint8_t code;
        bool locked = dm2_side_lock(s, side, &code);

        if (locked == v->reported_locked[side]) {
            continue;
        }
        v->reported_locked[side] = locked;
        memset(&f, 0, sizeof(f));
        f.bytes[0] = 5;
        f.bytes[1] = PIPE_OUT;
        f.bytes[2] = MSG_NOTIFY_SYNC;
        f.bytes[3] = 0x80 | (locked ? (side == SIDE_SD ? 1 : 2) : 0);
        f.bytes[side == SIDE_SD ? 5 : 4] = code;
        dm2_rx_send(s, &f);
    }
    dm2_input_codes(s, codes);
    if (memcmp(codes, v->reported_input, sizeof(codes)) ||
        present != v->reported_present) {
        memcpy(v->reported_input, codes, sizeof(codes));
        v->reported_present = present;
        memset(&f, 0, sizeof(f));
        f.bytes[0] = 7;
        f.bytes[1] = PIPE_IN;
        f.bytes[2] = MSG_NOTIFY_INPUT;
        f.bytes[3] = 0x80;
        f.bytes[4] = codes[0];
        f.bytes[6] = codes[1];
        dm2_rx_send(s, &f);
        dm2_ring_post(s, PIPE_IN, present ? RING_FLAG_INPUT_CHANGE :
                      RING_FLAG_INPUT_CHANGE | RING_FLAG_INPUT_OFF);
    }
    dm2_pipe_update(s, PIPE_IN);
}

static void dm2_vbob_reset_state(DM2Vbob *v)
{
    v->tv_standard = 0;
    memset(v->source, 0, sizeof(v->source));
    memset(v->record, 0, sizeof(v->record));
    memset(v->have_record, 0, sizeof(v->have_record));
    v->active_side = SIDE_HD;
    memset(v->routing, 0, sizeof(v->routing));
    v->sync_enable = 0;
    v->input_enable = 0;
    v->misc = 0;
}

/* Take the state as already reported, as at reset. */
static void dm2_vbob_sync_reported(DM2State *s)
{
    DM2Vbob *v = &s->vbob;
    uint8_t code;

    for (unsigned side = 0; side < SIDES; side++) {
        v->reported_locked[side] = dm2_side_lock(s, side, &code);
    }
    dm2_input_codes(s, v->reported_input);
    v->reported_present = dm2_input_present(s);
}

/* Answer a message: the get replies and the acknowledgement. */
static void dm2_vbob_message(DM2State *s, const uint8_t *m)
{
    DM2Vbob *v = &s->vbob;
    unsigned reg = m[2] & 0x7f;
    bool write = m[2] & 0x80;
    unsigned pipe = m[1];
    DM2Frame reply = { { 0 } };
    bool replied = false;
    reply.bytes[1] = m[1];
    reply.bytes[2] = reg;
    switch (reg) {
    case MSG_TV_STANDARD:
        if (write) {
            v->tv_standard = m[4];
        }
        break;
    case MSG_GENLOCK_SOURCE:
        /* One nibble names the side; a zero nibble leaves the other. */
        if (write) {
            if ((m[3] >> 4) & 8) {
                v->source[SIDE_HD] = (m[3] >> 4) & 7;
            }
            if (m[3] & 8) {
                v->source[SIDE_SD] = m[3] & 7;
            }
        }
        break;
    case MSG_TIMING:
        if (write) {
            unsigned side = m[3] == 6 ? SIDE_SD : SIDE_HD;

            memcpy(v->record[side], m, sizeof(v->record[side]));
            v->have_record[side] = true;
            v->active_side = side;
        }
        break;
    case MSG_ROUTE_IN:
    case MSG_ROUTE_OUT: {
        unsigned which = reg == MSG_ROUTE_IN ? 1 : 0;

        if (m[3] >= VBOB_PORTS) {
            qemu_log_mask(LOG_GUEST_ERROR, TYPE_SGI_XT_DIGVID ": VBOB "
                          "route destination port %u is not a port\n", m[3]);
        } else if (write) {
            v->routing[which][m[3]] = m[4];
        } else if (reg == MSG_ROUTE_IN) {
            qemu_log_mask(LOG_UNIMP, TYPE_SGI_XT_DIGVID ": VBOB message "
                          "register 0x%02x (read) is not modelled\n", reg);
        } else {
            reply.bytes[0] = 4;
            reply.bytes[4] = v->routing[which][m[3]];
            replied = true;
        }
        break;
    }
    case MSG_SYNC_ENABLE:
        if (write) {
            v->sync_enable = m[3] & 0x80;
        } else {
            /* A reply has byte 3 bit 7 clear; a notification has it set. */
            uint8_t hd_code, sd_code;
            bool hd = dm2_side_lock(s, SIDE_HD, &hd_code);
            bool sd = dm2_side_lock(s, SIDE_SD, &sd_code);

            /*
             * Each detector reports its own timing; the lock bits are the
             * latest record's side's, as the page chooses.
             */
            reply.bytes[0] = 5;
            reply.bytes[2] = MSG_NOTIFY_SYNC;
            reply.bytes[3] = (v->active_side == SIDE_SD ? sd : hd) ? 3 : 0;
            reply.bytes[4] = hd_code;
            reply.bytes[5] = sd_code;
            replied = true;
        }
        break;
    case MSG_INPUT_ENABLE:
        if (write) {
            v->input_enable = m[3] & 0x80;
        } else {
            reply.bytes[0] = 9;
            reply.bytes[2] = MSG_NOTIFY_INPUT;
            for (unsigned i = 0; i < VBOB_INPUT_SLOTS; i++) {
                reply.bytes[4 + i] = dm2_slot_timing(s, i);
            }
            replied = true;
        }
        break;
    case MSG_MISC:
        if (write) {
            v->misc = m[3];
        }
        break;
    case MSG_INFO:
        if (!write) {
            reply.bytes[0] = 1;
            replied = true;
        }
        break;
    case MSG_RESET:
        if (write && !memcmp(m + 3, "RESET", 5)) {
            dm2_vbob_reset_state(v);
        }
        break;
    default:
        qemu_log_mask(LOG_UNIMP, TYPE_SGI_XT_DIGVID ": VBOB message "
                      "register 0x%02x (%s) is not modelled\n", reg,
                      write ? "write" : "read");
        break;
    }
    /* Set messages are acknowledged with link transmit done only. */
    dm2_ring_post(s, pipe, RING_FLAG_LINK_TX);
    if (replied) {
        dm2_rx_send(s, &reply);
    }
    dm2_vbob_notify(s);
}

static void dm2_doorbell(DM2State *s)
{
    uint8_t m[VBOB_MSG_BYTES];

    for (unsigned k = 0; k < VBOB_WORDS; k++) {
        uint32_t w = s->gif[GIF_IDX(CLINK_TX_FIRST + 8 * k)];

        m[2 * k] = w >> 8;
        m[2 * k + 1] = w;
    }
    /* Byte 1 is the pipe, and the driver refuses a pipe above 1. */
    if (m[1] > PIPE_IN) {
        qemu_log_mask(LOG_GUEST_ERROR, TYPE_SGI_XT_DIGVID ": VBOB message "
                      "names pipe %u; not acknowledged\n", m[1]);
        return;
    }
    dm2_vbob_message(s, m);
}

/* ---- FPGA programming ---- */

static uint32_t dm2_fpga_read(DM2State *s)
{
    uint32_t word = 0;

    for (unsigned i = 0; i < FPGA_COUNT; i++) {
        if (s->fpga[i].done) {
            word |= BIT(fpga_info[i].done_bit);
        }
        if (s->fpga[i].init) {
            word |= BIT(fpga_info[i].done_bit + 1);
        }
    }
    return word;
}

static void dm2_fpga_reset_pulse(DM2State *s, unsigned i)
{
    s->fpga[i].done = false;
    s->fpga[i].init = true;
    s->fpga[i].loading = i != FPGA_GIF;
    s->fpga[i].count = 0;
    if (i == FPGA_GIF) {
        for (unsigned p = 0; p < PIPE_COUNT; p++) {
            dm2_pipe_update(s, p);
        }
    }
}

/* A clock a bit ("GIF load"). */
static uint32_t gif_load_clocks(DM2State *s)
{
    return 8 * SGI_XG_VIDEO_GET_CLASS(s)->layout->fpga_bytes[FPGA_GIF];
}

/* "GIF load": clocks are counted from the strobe. */
static void dm2_fpga_write(DM2State *s, uint32_t value)
{
    uint32_t old = s->fpga_ctl;
    DM2Fpga *gif = &s->fpga[FPGA_GIF];
    uint32_t need = gif_load_clocks(s);

    s->fpga_ctl = value & 0x3ff;
    if ((value & FPGA_CLOCK) && !(value & FPGA_STROBE)) {
        dm2_fpga_reset_pulse(s, FPGA_GIF);
    } else if ((value & (FPGA_CLOCK | FPGA_STROBE)) ==
               (FPGA_CLOCK | FPGA_STROBE) && !(old & FPGA_CLOCK)) {
        if (gif->count < UINT32_MAX) {
            gif->count++;
        }
        if (gif->count >= need && !gif->done) {
            gif->done = true;
            for (unsigned p = 0; p < PIPE_COUNT; p++) {
                dm2_pipe_update(s, p);
            }
        }
    }
}

/* One configuration byte for the FPGA owning block @blk. */
static void dm2_fpga_byte(DM2State *s, unsigned blk)
{
    DM2Fpga *f = &s->fpga[blk];

    if (!f->loading) {
        qemu_log_mask(LOG_GUEST_ERROR, TYPE_SGI_XT_DIGVID ": configuration "
                      "byte for the %s FPGA outside a load; dropped\n",
                      fpga_info[blk].name);
        return;
    }
    if (++f->count >= SGI_XG_VIDEO_GET_CLASS(s)->layout->fpga_bytes[blk]) {
        f->done = true;
        f->loading = false;
    }
}

static void dm2_unimp(const char *what, hwaddr addr, bool write)
{
    qemu_log_mask(LOG_UNIMP, TYPE_SGI_XT_DIGVID ": %s of %s offset 0x%"
                  HWADDR_PRIx " is not modelled\n", write ? "write" : "read",
                  what, addr);
}

/* ---- The XT-HDIO's genlock daughtercard ---- */

/* A byte to address, then bytes from there on: the card's two I2C parts. */
#define TYPE_HDIO_I2C_PART "sgi-xt-hdio-i2c-part"
OBJECT_DECLARE_SIMPLE_TYPE(HdioI2CPart, HDIO_I2C_PART)

struct HdioI2CPart {
    I2CSlave parent_obj;

    uint8_t mem[256];
    uint8_t pos;
    bool addressed;
};

static int hdio_i2c_event(I2CSlave *i2c, enum i2c_event event)
{
    if (event == I2C_START_SEND) {
        HDIO_I2C_PART(i2c)->addressed = false;
    }
    return 0;
}

static int hdio_i2c_send(I2CSlave *i2c, uint8_t data)
{
    HdioI2CPart *part = HDIO_I2C_PART(i2c);

    if (!part->addressed) {
        part->pos = data;
        part->addressed = true;
    } else {
        part->mem[part->pos++] = data;
    }
    return 0;
}

static uint8_t hdio_i2c_recv(I2CSlave *i2c)
{
    HdioI2CPart *part = HDIO_I2C_PART(i2c);

    return part->mem[part->pos++];
}

/* The memory stays: the EEPROM's has to, and the clock chip's is unknown. */
static void hdio_i2c_reset_hold(Object *obj, ResetType type)
{
    HdioI2CPart *part = HDIO_I2C_PART(obj);

    part->pos = 0;
    part->addressed = false;
}

static const VMStateDescription vmstate_hdio_i2c_part = {
    .name = TYPE_HDIO_I2C_PART,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_I2C_SLAVE(parent_obj, HdioI2CPart),
        VMSTATE_UINT8_ARRAY(mem, HdioI2CPart, 256),
        VMSTATE_UINT8(pos, HdioI2CPart),
        VMSTATE_BOOL(addressed, HdioI2CPart),
        VMSTATE_END_OF_LIST()
    },
};

static void hdio_i2c_part_class_init(ObjectClass *oc, const void *data)
{
    I2CSlaveClass *sc = I2C_SLAVE_CLASS(oc);

    sc->event = hdio_i2c_event;
    sc->send = hdio_i2c_send;
    sc->recv = hdio_i2c_recv;
    RESETTABLE_CLASS(oc)->phases.hold = hdio_i2c_reset_hold;
    DEVICE_CLASS(oc)->vmsd = &vmstate_hdio_i2c_part;
    DEVICE_CLASS(oc)->desc = "I2C part of the HD I/O genlock daughtercard";
}

/* An EEPROM word: twelve bits, and the sum of their three digits on top. */
static uint16_t hdio_eeprom_word(uint16_t v)
{
    return ((v >> 8) + (v >> 4) + v) << 12 | v;
}

/* The words at 8 point at the calibration for each of three pixel clocks. */
static void hdio_genlock_calibrate(HdioI2CPart *part)
{
    for (unsigned i = 0; i < 3; i++) {
        unsigned at = 0x40 + 0x20 * i;

        stw_be_p(&part->mem[8 + 2 * i], hdio_eeprom_word(at));
        stw_be_p(&part->mem[at], hdio_eeprom_word(GENLOCK_CALIBRATION));
    }
}

static void hdio_genlock_locked(void *opaque)
{
    dm2_ring_post(opaque, PIPE_OUT, RING_FLAG_SYNC_GAINED);
}

static bool hdio_genlock_build(DM2State *s, Error **errp)
{
    HdioGenlock *g = &s->genlock;
    DeviceState *i2c;

    for (strList *p = SGI_XIO_BOARD(s)->other_identity_parts; p;
         p = p->next) {
        g->fitted |= g_str_equal(p->value, GENLOCK_PART);
    }
    /* Without the card too: the state of a board with one may be loaded. */
    g->lock_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, hdio_genlock_locked, s);
    if (!g->fitted) {
        return true;
    }
    i2c = qdev_new(TYPE_PCF8584);
    object_property_add_child(OBJECT(s), "genlock-i2c", OBJECT(i2c));
    if (!sysbus_realize_and_unref(SYS_BUS_DEVICE(i2c), errp)) {
        return false;
    }
    g->i2c = PCF8584(i2c);
    g->eeprom = HDIO_I2C_PART(
        i2c_slave_create_simple(g->i2c->bus, TYPE_HDIO_I2C_PART,
                                GENLOCK_EEPROM_ADDR));
    hdio_genlock_calibrate(g->eeprom);
    i2c_slave_create_simple(g->i2c->bus, TYPE_HDIO_I2C_PART,
                            GENLOCK_CLOCK_ADDR);
    return true;
}

static hwaddr hdio_genlock_i2c_reg(HdioGenlock *g)
{
    return (g->index - GENLOCK_I2C_DATA) * PCF8584_A0_STRIDE;
}

static uint8_t hdio_genlock_read(DM2State *s)
{
    HdioGenlock *g = &s->genlock;

    switch (g->index) {
    case GENLOCK_I2C_DATA:
    case GENLOCK_I2C_CONTROL:
        if (!g->fetched) {
            g->latch = pcf8584_read_register(g->i2c, hdio_genlock_i2c_reg(g),
                                             1);
            g->fetched = true;
        }
        return g->latch;
    case GENLOCK_STATUS:
        return GENLOCK_STATUS_PRESENT | GENLOCK_STATUS_LOCKED;
    case GENLOCK_PHASE:
    case GENLOCK_PHASE + 1:
        return 0;
    default:
        if (g->index >= GENLOCK_REGS) {
            dm2_unimp("genlock daughtercard index", g->index, false);
            return 0;
        }
        return g->regs[g->index];
    }
}

static void hdio_genlock_write(DM2State *s, uint8_t value)
{
    HdioGenlock *g = &s->genlock;

    g->fetched = false;
    switch (g->index) {
    case GENLOCK_I2C_DATA:
    case GENLOCK_I2C_CONTROL:
        pcf8584_write_register(g->i2c, hdio_genlock_i2c_reg(g), value, 1);
        break;
    default:
        if (g->index >= GENLOCK_REGS) {
            dm2_unimp("genlock daughtercard index", g->index, true);
            break;
        }
        g->regs[g->index] = value;
        if ((g->index >= 7 && g->index <= 12) ||
            (g->index >= 15 && g->index <= 18)) {
            timer_mod(g->lock_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                                     GENLOCK_LOCK_NS);
        }
        break;
    }
}

/* ---- Register files ---- */

static uint32_t dm2_xg_read(DM2State *s, hwaddr addr, bool *known)
{
    switch (addr) {
    case XG_ID:
        return DM2_ID;
    case XG_STATUS:
        return 0;
    case XG_ERR_ADDR_UPPER:
        return s->misc[0];
    case XG_ERR_ADDR_LOWER:
        return s->misc[1];
    case XG_CONTROL:
        return s->control;
    case XG_REQ_TIMEOUT:
        return s->misc[2];
    case XG_INT_DEST_UPPER:
        return s->int_dest_upper;
    case XG_INT_DEST_LOWER:
        return s->int_dest_lower;
    case XG_ERR_CMD:
        return s->misc[3];
    case XG_LLP_CONFIG:
        return s->misc[4];
    case XG_FLUSH:
        return s->misc[5];
    case XG_VECTORS:
        return s->vectors;
    case XG_CONFIG:
        return XG_CONFIG_VALUE;
    case XG_ERROR_CAUSE:
        return s->error_cause;
    case XG_WATER_MARKS:
        return s->water_marks;
    case XG_MAP_ERR_ADDR:
        return s->map_err_addr;
    case XG_NIC_PROM:
        if (!SGI_XG_VIDEO_GET_CLASS(s)->nic_prom_word) {
            *known = false;
            return 0;
        }
        return s->nic_control;
    case XG_NIC:
        return s->nic_control;
    default:
        *known = false;
        return 0;
    }
}

static void dm2_nic_write(DM2State *s, uint32_t value)
{
    uint32_t pulse = extract32(value, NIC_PULSE_SHIFT, 10);
    uint32_t sample = extract32(value, NIC_SAMPLE_SHIFT, 8);
    bool level = sgi_onewire_slot(SGI_XIO_BOARD(s)->onewire_bus, pulse,
                                  sample);

    s->nic_control = (value & NIC_WRITABLE) | NIC_DONE |
                     (level ? NIC_LEVEL : 0);
}

static bool dm2_xg_write(DM2State *s, hwaddr addr, uint32_t value)
{
    switch (addr) {
    case XG_ID:
    case XG_STATUS:
    case XG_CONFIG:
    case XG_MAP_ERR_ADDR:
        qemu_log_mask(LOG_GUEST_ERROR, TYPE_SGI_XT_DIGVID ": write of 0x%x "
                      "to read-only register 0x%" HWADDR_PRIx "\n", value,
                      addr);
        break;
    case XG_ERR_ADDR_UPPER:
        s->misc[0] = value;
        break;
    case XG_ERR_ADDR_LOWER:
        s->misc[1] = value;
        break;
    case XG_CONTROL:
        s->control = value;
        break;
    case XG_REQ_TIMEOUT:
        s->misc[2] = value;
        break;
    case XG_INT_DEST_UPPER:
        s->int_dest_upper = value;
        break;
    case XG_INT_DEST_LOWER:
        s->int_dest_lower = value;
        break;
    case XG_ERR_CMD:
        s->misc[3] = value;
        break;
    case XG_LLP_CONFIG:
        s->misc[4] = value;
        break;
    case XG_FLUSH:
        s->misc[5] = value;
        break;
    case XG_VECTORS:
        s->vectors = value;
        break;
    case XG_ERROR_CAUSE:
        /* Write one to clear; a store of zero is the module's delay. */
        s->error_cause &= ~value;
        break;
    case XG_WATER_MARKS:
        s->water_marks = value & XG_WATER_MASK;
        break;
    case XG_NIC_PROM:
        if (!SGI_XG_VIDEO_GET_CLASS(s)->nic_prom_word) {
            return false;
        }
        dm2_nic_write(s, value);
        break;
    case XG_NIC:
        dm2_nic_write(s, value);
        break;
    default:
        return false;
    }
    return true;
}

static uint32_t dm2_gif_read(DM2State *s, uint32_t addr)
{
    unsigned blk = (addr - GIF_BASE) / FPGA_PORT_STRIDE;
    const GifReg *r;

    /* A kind 0 or 2 FPGA being loaded answers READY at its port. */
    if (blk && ((addr - GIF_BASE) % FPGA_PORT_STRIDE) == 4 &&
        s->fpga[blk].loading) {
        return FPGA_READY;
    }
    r = gif_find(s, addr);
    if (!r) {
        dm2_unimp("the GIF register file", addr, false);
        return 0;
    }
    switch (r->kind) {
    case GR_ID:
        return GIF_ID_VALUE;
    case GR_UST:
        return dm2_ust_counter(s);
    case GR_GENLOCK_DATA:
        return s->genlock.fitted ? hdio_genlock_read(s) : 0;
    case GR_GENLOCK_INDEX:
        return s->genlock.fitted ? GENLOCK_READY : 0;
    case GR_CTL_OUT:
        return dm2_ctl_read(s, PIPE_OUT);
    case GR_CTL_IN:
        return dm2_ctl_read(s, PIPE_IN);
    case GR_RING_OUT:
    case GR_RING_IN:
    case GR_RESET_OUT:
    case GR_RESET_IN:
    case GR_LUT_DATA:
    case GR_DOORBELL:
    case GR_RX_RELEASE:
        return 0;
    default:
        return s->gif[GIF_IDX(addr)];
    }
}

static void dm2_gif_write(DM2State *s, uint32_t addr, uint32_t value)
{
    unsigned blk = (addr - GIF_BASE) / FPGA_PORT_STRIDE;
    const GifReg *r;
    unsigned i;

    /* The colour converters take their configuration bytes here. */
    if (blk && ((addr - GIF_BASE) % FPGA_PORT_STRIDE) == 4 &&
        fpga_info[blk].kind == 2 && s->fpga[blk].loading) {
        dm2_fpga_byte(s, blk);
        return;
    }
    r = gif_find(s, addr);
    if (!r) {
        dm2_unimp("the GIF register file", addr, true);
        return;
    }
    switch (r->kind) {
    case GR_ID:
        qemu_log_mask(LOG_GUEST_ERROR, TYPE_SGI_XT_DIGVID ": write of 0x%x "
                      "to the read-only GIF identification\n", value);
        break;
    case GR_SELECT:
        s->gif[GIF_IDX(addr)] = value & r->mask;
        /* The strobe's low period resets the FPGA the select names. */
        if (!(value & FPGA_SELECT_STROBE)) {
            for (i = 1; i < FPGA_COUNT; i++) {
                if ((value & 0x7f) == fpga_info[i].select) {
                    dm2_fpga_reset_pulse(s, i);
                }
            }
        }
        break;
    case GR_UST:
        dm2_ust_set(s, value);
        break;
    case GR_CTL_OUT:
        dm2_ctl_write(s, PIPE_OUT, value);
        break;
    case GR_CTL_IN:
        dm2_ctl_write(s, PIPE_IN, value);
        break;
    case GR_RING_OUT:
    case GR_RING_IN:
        if (value) {
            dm2_unimp("a status ring pointer reset with a non-zero value",
                      addr, true);
            break;
        }
        s->pipe[r->kind == GR_RING_IN].ring_head = 0;
        break;
    case GR_RESET_OUT:
    case GR_RESET_IN:
        if (value) {
            dm2_unimp("a pipe reset with a non-zero value", addr, true);
            break;
        }
        s->pipe[r->kind == GR_RESET_IN].field_ints = 0;
        break;
    case GR_ENABLE_OUT:
    case GR_ENABLE_IN:
        s->gif[GIF_IDX(addr)] = value & r->mask;
        dm2_pipe_update(s, r->kind == GR_ENABLE_IN);
        break;
    case GR_LUT_DATA:
        /* "Lookup tables": the writes are accepted and dropped. */
        break;
    case GR_GENLOCK_DATA:
        if (s->genlock.fitted) {
            hdio_genlock_write(s, value);
        }
        break;
    case GR_GENLOCK_INDEX:
        s->genlock.index = value;
        s->genlock.fetched = false;
        break;
    case GR_RX:
        qemu_log_mask(LOG_GUEST_ERROR, TYPE_SGI_XT_DIGVID ": write of 0x%x "
                      "to a read-only VBOB receive word\n", value);
        break;
    case GR_DOORBELL:
        if (value == 1) {
            dm2_doorbell(s);
        } else {
            qemu_log_mask(LOG_GUEST_ERROR, TYPE_SGI_XT_DIGVID ": VBOB "
                          "doorbell written 0x%x, not 1\n", value);
        }
        break;
    case GR_RX_RELEASE:
        if (value == 1) {
            dm2_rx_release(s);
        } else {
            qemu_log_mask(LOG_GUEST_ERROR, TYPE_SGI_XT_DIGVID ": VBOB "
                          "receive release written 0x%x, not 1\n", value);
        }
        break;
    default:
        s->gif[GIF_IDX(addr)] = value & r->mask;
        break;
    }
}

static uint64_t dm2_read(void *opaque, hwaddr addr, unsigned size)
{
    DM2State *s = opaque;
    bool known = true;
    uint32_t value = 0;

    if (addr < XG_SIZE) {
        value = dm2_xg_read(s, addr, &known);
        if (!known) {
            dm2_unimp("the widget block", addr, false);
        }
    } else if (addr >= MAP_BASE && addr < MAP_BASE + MAP_SIZE) {
        value = s->map[(addr - MAP_BASE) / 4];
    } else if (addr == FPGA_REG) {
        value = dm2_fpga_read(s);
    } else if (addr >= GIF_BASE && addr < GIF_BASE + GIF_SIZE &&
               s->fpga[FPGA_GIF].done) {
        value = dm2_gif_read(s, addr);
    } else {
        dm2_unimp("the window", addr, false);
    }
    return value;
}

static void dm2_write(void *opaque, hwaddr addr, uint64_t data, unsigned size)
{
    DM2State *s = opaque;
    uint32_t value = data;

    if (addr < XG_SIZE) {
        if (!dm2_xg_write(s, addr, value)) {
            dm2_unimp("the widget block", addr, true);
        }
    } else if (addr >= MAP_BASE && addr < MAP_BASE + MAP_SIZE) {
        s->map[(addr - MAP_BASE) / 4] = value;
    } else if (addr == FPGA_REG) {
        dm2_fpga_write(s, value);
    } else if (addr >= GIF_BASE && addr < GIF_BASE + GIF_SIZE &&
               s->fpga[FPGA_GIF].done) {
        dm2_gif_write(s, addr, value);
    } else if (addr >= PORT_BASE && addr < PORT_BASE + GIF_SIZE &&
               s->fpga[FPGA_GIF].done) {
        unsigned blk = (addr - PORT_BASE) / FPGA_PORT_STRIDE;

        if (blk && ((addr - PORT_BASE) % FPGA_PORT_STRIDE) == 4) {
            dm2_fpga_byte(s, blk);
        } else {
            dm2_unimp("the FPGA data ports", addr, true);
        }
    } else if (addr == GIF_PROM_STORE &&
               SGI_XG_VIDEO_GET_CLASS(s)->prom_link_store) {
        /* Known PROM write; before the GIF load the board need not answer. */
        if (!s->prom_store_logged) {
            s->prom_store_logged = true;
            qemu_log_mask(LOG_UNIMP, TYPE_SGI_XT_DIGVID ": the PROM's widget "
                          "probe stored 0x%x at 0x%x before the GIF load; "
                          "dropped\n", value, GIF_PROM_STORE);
        }
    } else {
        dm2_unimp("the window", addr, true);
    }
}

/*
 * Every access software makes is a 32-bit word ("Window map"), and the
 * board refuses other widths. memory_region_access_valid() rejects a wider
 * access from a processor, so a 64-bit load or store faults. Only the
 * physical-memory path and qtest's plain accesses split one into words.
 */
static const MemoryRegionOps dm2_ops = {
    .read = dm2_read,
    .write = dm2_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

/* ---- Lifecycle ---- */

static const SGIBridgeBoardRecord dm2_record = {
    .barcode = "EMUO00",
    .part = DM2_BOARD_PART,
    .revision = DM2_BOARD_REVISION,
    .name = DM2_BOARD_NAME,
};

static const SGIXioBoardIdentity dm2_identity = {
    .family = SGI_XIO_BOARD_FAMILY_DS2505,
    .own = {
        .child_name = "onewire-nic",
        .record = &dm2_record,
        .serial = SGI_SYNTHETIC_ONEWIRE_SERIAL('O', 0),
    },
};

/* SGI's library starts no board below part suffix -002. */
static const SGIBridgeBoardRecord hdio_record = {
    .barcode = "EMUO00",
    .part = "030-1282-002",
    .revision = "A",
    .name = "HDTV1",
};

/* The library calls a daughtercard below -004 out of date. */
static const SGIBridgeBoardRecord hdio_genlock_record = {
    .barcode = "EMUD00",
    .part = GENLOCK_PART,
    .revision = "A",
    .name = "HDTV_GENLOCK",
};

static const SGIXioBoardIdentityPart hdio_others[] = {
    {
        .child_name = "onewire-genlock",
        .record = &hdio_genlock_record,
        .serial = SGI_SYNTHETIC_ONEWIRE_SERIAL('D', 0),
        .fitted = true,
    },
};

static const SGIXioBoardIdentity hdio_identity = {
    .family = SGI_XIO_BOARD_FAMILY_DS2505,
    .own = {
        .child_name = "onewire-nic",
        .record = &hdio_record,
        .serial = SGI_SYNTHETIC_ONEWIRE_SERIAL('O', 0),
    },
    .others = hdio_others,
    .num_others = ARRAY_SIZE(hdio_others),
};

/* A board in each slot is a different unit: name its marked serial. */
static void dm2_identity_record(SGIXioBoardState *board,
                                const SGIXioBoardIdentityPart *part,
                                SGIBridgeBoardRecord *record, uint64_t *serial)
{
    DM2State *s = SGI_XG_VIDEO(board);

    *serial = SGI_SYNTHETIC_ONEWIRE_SERIAL('O', board->slot);
    sgi_synthetic_barcode(s->barcode, 'O', *serial);
    record->barcode = s->barcode;
}

static void hdio_identity_record(SGIXioBoardState *board,
                                 const SGIXioBoardIdentityPart *part,
                                 SGIBridgeBoardRecord *record,
                                 uint64_t *serial)
{
    HdioGenlock *g = &SGI_XG_VIDEO(board)->genlock;

    if (part != &hdio_others[0]) {
        dm2_identity_record(board, part, record, serial);
        return;
    }
    *serial = SGI_SYNTHETIC_ONEWIRE_SERIAL('D', board->slot);
    sgi_synthetic_barcode(g->barcode, 'D', *serial);
    memcpy(g->eeprom->mem, g->barcode, 6);
    record->barcode = g->barcode;
}

static const SGIBridgeBoardRecord dm3_record = {
    .barcode = "EMUO00",
    .part = SGI_DM3_TEZRO_PART,
    .revision = SGI_DM3_TEZRO_REVISION,
    .name = DM2_BOARD_NAME,
};

static const SGIXioBoardIdentity dm3_identity = {
    .family = SGI_XIO_BOARD_FAMILY_DS2505,
    .own = {
        .child_name = "onewire-nic",
        .record = &dm3_record,
        .serial = SGI_SYNTHETIC_ONEWIRE_SERIAL('O', 0),
    },
};

static void dm3_identity_record(SGIXioBoardState *board,
                                const SGIXioBoardIdentityPart *part,
                                SGIBridgeBoardRecord *record, uint64_t *serial)
{
    dm2_identity_record(board, part, record, serial);
    if (g_str_equal(record->part, SGI_DM3_ONYX350_PART)) {
        record->revision = SGI_DM3_ONYX350_REVISION;
    }
}

/*
 * "Attach and reset": a widget reset, which the Crossbow's link reset
 * delivers, returns the XG block to its power-on values and invalidates the
 * map RAM; the FPGAs stay configured and the GIF file keeps its registers.
 */
static void dm2_widget_reset(void *opaque, int line, int level)
{
    DM2State *s = opaque;

    if (!level) {
        return;
    }
    s->control = 0;
    s->int_dest_upper = s->int_dest_lower = 0;
    s->vectors = 0;
    s->water_marks = 0;
    memset(s->misc, 0, sizeof(s->misc));
    /* The XT-HDIO's error handler resets the widget, then reads the cause. */
    if (!dm2_is_hdio(s)) {
        s->error_cause = 0;
        s->map_err_addr = 0;
    }
    memset(s->map, 0, sizeof(s->map));
}

static bool dm2_build_widget(SGIXioBoardState *board, Error **errp)
{
    DM2State *s = SGI_XG_VIDEO(board);
    QEMUTimerCB *field_cb[PIPE_COUNT] = { dm2_field_tick_out,
                                          dm2_field_tick_in };
    QEMUTimerCB *poll_cb[PIPE_COUNT] = { dm2_ring_poll_out,
                                         dm2_ring_poll_in };

    if (!s->fabric) {
        error_setg(errp, TYPE_SGI_XT_DIGVID " needs the fabric its "
                   "interrupts and DMA travel");
        return false;
    }
    memory_region_init_io(&s->regs, OBJECT(s), &dm2_ops, s,
                          TYPE_SGI_XT_DIGVID ".regs", DM2_WINDOW_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(s), &s->regs);
    address_space_init(&s->fabric_as, s->fabric, TYPE_SGI_XT_DIGVID ".fabric");
    for (unsigned p = 0; p < PIPE_COUNT; p++) {
        s->pipe[p].field_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, field_cb[p],
                                              s);
        s->pipe[p].poll_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, poll_cb[p],
                                             s);
    }
    sgi_scanout_init(&s->scanout, DEVICE(s), &dm2_scanout_ops, s);
    /* It shows the video the output pipe sends, not a desktop with a pointer. */
    sgi_scanout_set_steerable(&s->scanout, false);
    board->cpu_face = &s->regs;
    board->packet_face = &s->regs;
    board->link_reset = qdev_get_gpio_in_named(DEVICE(s), "link-reset", 0);
    return true;
}

static bool hdio_build_widget(SGIXioBoardState *board, Error **errp)
{
    return dm2_build_widget(board, errp) &&
           hdio_genlock_build(SGI_XG_VIDEO(board), errp);
}

static void dm2_unrealize(DeviceState *dev)
{
    DM2Class *dc = SGI_XG_VIDEO_GET_CLASS(dev);
    DM2State *s = SGI_XG_VIDEO(dev);

    dc->parent_unrealize(dev);
    for (unsigned p = 0; p < PIPE_COUNT; p++) {
        timer_free(s->pipe[p].field_timer);
        timer_free(s->pipe[p].poll_timer);
        s->pipe[p].field_timer = s->pipe[p].poll_timer = NULL;
    }
    timer_free(s->genlock.lock_timer);
    s->genlock.lock_timer = NULL;
    address_space_destroy(&s->fabric_as);
    sgi_scanout_cleanup(&s->scanout);
    sgi_video_frame_free(s->out_frame);
    s->out_frame = NULL;
    g_free(s->loop_frame);
    s->loop_frame = NULL;
}

/*
 * Reset zeroes every register, the map RAM, the FPGA state and the pipes,
 * the model's choice for every value the page does not state. The
 * endpoint's world (its properties) is configuration and stays; a file
 * source goes back to its first frame.
 */
static void dm2_reset_hold(Object *obj, ResetType type)
{
    DM2Class *dc = SGI_XG_VIDEO_GET_CLASS(obj);
    DM2State *s = SGI_XG_VIDEO(obj);
    DM2Vbob saved = s->vbob;

    if (dc->parent_phases.hold) {
        dc->parent_phases.hold(obj, type);
    }
    s->control = 0;
    s->int_dest_upper = s->int_dest_lower = 0;
    s->vectors = 0;
    s->water_marks = 0;
    memset(s->misc, 0, sizeof(s->misc));
    s->error_cause = 0;
    s->map_err_addr = 0;
    s->nic_control = NIC_DONE;
    s->prom_store_logged = false;
    s->repeat_logged = false;
    s->field_source_logged = false;
    dm2_ust_set(s, 0);
    memset(s->map, 0, sizeof(s->map));
    s->fpga_ctl = 0;
    memset(s->fpga, 0, sizeof(s->fpga));
    memset(s->gif, 0, sizeof(s->gif));
    s->genlock.index = s->genlock.latch = 0;
    s->genlock.fetched = false;
    memset(s->genlock.regs, 0, sizeof(s->genlock.regs));
    if (s->genlock.lock_timer) {
        timer_del(s->genlock.lock_timer);
    }
    for (unsigned p = 0; p < PIPE_COUNT; p++) {
        DM2Pipe *pp = &s->pipe[p];
        QEMUTimer *field = pp->field_timer, *poll = pp->poll_timer;

        if (field) {
            timer_del(field);
            timer_del(poll);
        }
        memset(pp, 0, sizeof(*pp));
        pp->field_timer = field;
        pp->poll_timer = poll;
    }
    memset(&s->vbob, 0, sizeof(s->vbob));
    s->vbob.output_override = saved.output_override;
    memcpy(s->vbob.input_timings, saved.input_timings,
           sizeof(s->vbob.input_timings));
    s->vbob.present = saved.present;
    memcpy(s->vbob.cable, saved.cable, sizeof(s->vbob.cable));
    s->loop_len = 0;
    /* Like a deck, a reset puts the source back at its first frame. */
    if (s->in_source) {
        SGI_VIDEO_SOURCE_GET_CLASS(s->in_source)->seek(s->in_source, 0);
    }
    /* A reset blanks the console until the next frame. */
    sgi_video_frame_free(s->out_frame);
    s->out_frame = NULL;
    if (s->scanout.con) {
        sgi_scanout_set_mode(&s->scanout, &(SGIScanoutMode){ });
    }
    dm2_vbob_sync_reported(s);
}

/* ---- Properties of the virtual endpoint ---- */

static void dm2_prop_apply(DM2State *s)
{
    if (DEVICE(s)->realized) {
        dm2_vbob_notify(s);
    }
}

static void dm2_get_output_timing(Object *obj, Visitor *v, const char *name,
                                  void *opaque, Error **errp)
{
    uint8_t value = SGI_XG_VIDEO(obj)->vbob.output_override;

    visit_type_uint8(v, name, &value, errp);
}

static void dm2_set_output_timing(Object *obj, Visitor *v, const char *name,
                                  void *opaque, Error **errp)
{
    DM2State *s = SGI_XG_VIDEO(obj);
    uint8_t value;

    if (!visit_type_uint8(v, name, &value, errp)) {
        return;
    }
    if (value && (value < TIMING_FIRST || value > TIMING_LAST)) {
        error_setg(errp, "x-vbob-output-timing is 0 or a wire code from %u "
                   "to %u", TIMING_FIRST, TIMING_LAST);
        return;
    }
    s->vbob.output_override = value;
    dm2_prop_apply(s);
}

static void dm2_get_present(Object *obj, Visitor *v, const char *name,
                         void *opaque, Error **errp)
{
    uint8_t value = SGI_XG_VIDEO(obj)->vbob.present;

    visit_type_uint8(v, name, &value, errp);
}

static void dm2_set_present(Object *obj, Visitor *v, const char *name,
                         void *opaque, Error **errp)
{
    DM2State *s = SGI_XG_VIDEO(obj);
    uint8_t value;

    if (!visit_type_uint8(v, name, &value, errp)) {
        return;
    }
    s->vbob.present = value & (BIT(VBOB_INPUT_SLOTS) - 1);
    dm2_prop_apply(s);
}

/* One byte per slot, slot 0 in the low byte. */
static void dm2_get_inputs(Object *obj, Visitor *v, const char *name,
                           void *opaque, Error **errp)
{
    DM2State *s = SGI_XG_VIDEO(obj);
    uint64_t value = 0;

    for (unsigned i = 0; i < VBOB_INPUT_SLOTS; i++) {
        value |= (uint64_t)s->vbob.input_timings[i] << (8 * i);
    }
    visit_type_uint64(v, name, &value, errp);
}

static void dm2_set_inputs(Object *obj, Visitor *v, const char *name,
                           void *opaque, Error **errp)
{
    DM2State *s = SGI_XG_VIDEO(obj);
    uint64_t value;

    if (!visit_type_uint64(v, name, &value, errp)) {
        return;
    }
    if (value >> (8 * VBOB_INPUT_SLOTS)) {
        error_setg(errp, "x-vbob-input-timings holds %u bytes",
                   VBOB_INPUT_SLOTS);
        return;
    }
    for (unsigned i = 0; i < VBOB_INPUT_SLOTS; i++) {
        s->vbob.input_timings[i] = value >> (8 * i);
    }
    dm2_prop_apply(s);
}

/*
 * The cables, "output:input" pairs joined by "+" (a comma would end the
 * -device option): outputs hd-out1,
 * hd-out2, sd-out1, sd-out2 and inputs hd-in1, hd-in2, sd-in1, sd-in2, the
 * VBOB's coax jacks.
 */
static const char *const cable_outs[] = {
    "hd-out1", "hd-out2", "sd-out1", "sd-out2",
};
static const char *const cable_ins[] = {
    "hd-in1", "hd-in2", "sd-in1", "sd-in2",
};

static int cable_find(const char *const *names, const char *name)
{
    for (unsigned i = 0; i < VBOB_CABLE_SLOTS; i++) {
        if (!strcmp(names[i], name)) {
            return i;
        }
    }
    return -1;
}

static char *dm2_get_loopback(Object *obj, Error **errp)
{
    DM2State *s = SGI_XG_VIDEO(obj);
    GString *out = g_string_new("");

    for (unsigned i = 0; i < VBOB_CABLE_SLOTS; i++) {
        if (s->vbob.cable[i]) {
            g_string_append_printf(out, "%s%s:%s", out->len ? "+" : "",
                                   cable_outs[s->vbob.cable[i] - 1],
                                   cable_ins[i]);
        }
    }
    return g_string_free(out, false);
}

static void dm2_set_loopback(Object *obj, const char *value, Error **errp)
{
    DM2State *s = SGI_XG_VIDEO(obj);
    uint8_t cable[VBOB_CABLE_SLOTS] = { 0 };
    g_auto(GStrv) pairs = g_strsplit(value, "+", -1);

    for (char **pair = pairs; *pair; pair++) {
        g_auto(GStrv) ends = g_strsplit(*pair, ":", -1);
        int out, in;

        if (g_strv_length(ends) != 2) {
            out = in = -1;
        } else {
            out = cable_find(cable_outs, ends[0]);
            in = cable_find(cable_ins, ends[1]);
        }
        if (out < 0 || in < 0) {
            error_setg(errp, "x-vbob-loopback takes output:input pairs, "
                       "such as sd-out1:sd-in1; got '%s'", *pair);
            return;
        }
        if (cable[in]) {
            error_setg(errp, "x-vbob-loopback: %s has two cables", ends[1]);
            return;
        }
        cable[in] = out + 1;
    }
    memcpy(s->vbob.cable, cable, sizeof(cable));
    dm2_prop_apply(s);
}

static char *dm2_get_packing(Object *obj, Error **errp)
{
    return g_strdup(sgi_video_packing_name(SGI_XG_VIDEO(obj)->packing));
}

static void dm2_set_packing(Object *obj, const char *value, Error **errp)
{
    int p = sgi_video_packing_parse(value);

    if (p < 0) {
        error_setg(errp, "x-packing takes 8, 10, 10in16l, 10in16r, 444_8 or "
                   "444_10; got '%s'", value);
        return;
    }
    SGI_XG_VIDEO(obj)->packing = p;
}

/*
 * Host-only qtest: report the GIF configured without the 1.4 million clocks
 * of its load ("GIF load"), so a test of the GIF register file does not pay
 * for them. The load itself has its own test. It is a run-time qom-set
 * only: the reset at machine start clears the state it sets.
 */
static bool dm2_get_gif_loaded(Object *obj, Error **errp)
{
    return SGI_XG_VIDEO(obj)->fpga[FPGA_GIF].done;
}

static void dm2_set_gif_loaded(Object *obj, bool value, Error **errp)
{
    DM2State *s = SGI_XG_VIDEO(obj);
    DM2Fpga *gif = &s->fpga[FPGA_GIF];

    gif->done = value;
    gif->init = value;
    gif->loading = false;
    gif->count = value ? gif_load_clocks(s) : 0;
    for (unsigned p = 0; p < PIPE_COUNT; p++) {
        dm2_pipe_update(s, p);
    }
}

static void dm2_instance_init(Object *obj)
{
    DM2State *s = SGI_XG_VIDEO(obj);

    memset(s->vbob.input_timings, TIMING_NONE, sizeof(s->vbob.input_timings));
    qdev_init_gpio_in_named(DEVICE(obj), dm2_widget_reset, "link-reset", 1);
}

/* ---- Migration ---- */

static int dm2_post_load(void *opaque, int version_id)
{
    DM2State *s = opaque;

    for (unsigned p = 0; p < PIPE_COUNT; p++) {
        DM2Pipe *pp = &s->pipe[p];

        if (pp->queued > SLOTS || pp->ring_head >= RING_ENTRIES ||
            pp->armed > CTL_VALID_MASK) {
            return -EINVAL;
        }
        for (unsigned i = 0; i < pp->queued; i++) {
            if (pp->queue[i] >= SLOTS) {
                return -EINVAL;
            }
        }
    }
    if (s->vbob.rxq_count > VBOB_RXQ || s->vbob.rxq_head >= VBOB_RXQ ||
        s->vbob.active_side >= SIDES) {
        return -EINVAL;
    }
    return 0;
}

static const VMStateDescription vmstate_dm2_fpga = {
    .name = TYPE_SGI_XT_DIGVID "/fpga",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_BOOL(done, DM2Fpga),
        VMSTATE_BOOL(init, DM2Fpga),
        VMSTATE_BOOL(loading, DM2Fpga),
        VMSTATE_UINT32(count, DM2Fpga),
        VMSTATE_END_OF_LIST()
    },
};

static const VMStateDescription vmstate_dm2_pipe = {
    .name = TYPE_SGI_XT_DIGVID "/pipe",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(ctl, DM2Pipe),
        VMSTATE_BOOL(ie, DM2Pipe),
        VMSTATE_UINT8(armed, DM2Pipe),
        VMSTATE_UINT8_ARRAY(queue, DM2Pipe, SLOTS),
        VMSTATE_UINT8(queued, DM2Pipe),
        VMSTATE_UINT32(pending_ust, DM2Pipe),
        VMSTATE_UINT32(field_ints, DM2Pipe),
        VMSTATE_INT64(next_field_ns, DM2Pipe),
        VMSTATE_UINT8(ring_head, DM2Pipe),
        VMSTATE_BOOL(pending, DM2Pipe),
        VMSTATE_UINT32(pending_flags, DM2Pipe),
        VMSTATE_TIMER_PTR(field_timer, DM2Pipe),
        VMSTATE_TIMER_PTR(poll_timer, DM2Pipe),
        VMSTATE_END_OF_LIST()
    },
};

static const VMStateDescription vmstate_dm2_frame = {
    .name = TYPE_SGI_XT_DIGVID "/frame",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8_ARRAY(bytes, DM2Frame, VBOB_MSG_BYTES),
        VMSTATE_END_OF_LIST()
    },
};

static const VMStateDescription vmstate_dm2_vbob = {
    .name = TYPE_SGI_XT_DIGVID "/vbob",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8(output_override, DM2Vbob),
        VMSTATE_UINT8_ARRAY(input_timings, DM2Vbob, VBOB_INPUT_SLOTS),
        VMSTATE_UINT8(present, DM2Vbob),
        VMSTATE_UINT8_ARRAY(cable, DM2Vbob, VBOB_CABLE_SLOTS),
        VMSTATE_UINT8(tv_standard, DM2Vbob),
        VMSTATE_UINT8_ARRAY(source, DM2Vbob, SIDES),
        VMSTATE_UINT8_2DARRAY(record, DM2Vbob, SIDES, VBOB_MSG_BYTES),
        VMSTATE_BOOL_ARRAY(have_record, DM2Vbob, SIDES),
        VMSTATE_UINT8(active_side, DM2Vbob),
        VMSTATE_UINT8_2DARRAY(routing, DM2Vbob, 2, VBOB_PORTS),
        VMSTATE_UINT8(sync_enable, DM2Vbob),
        VMSTATE_UINT8(input_enable, DM2Vbob),
        VMSTATE_UINT8(misc, DM2Vbob),
        VMSTATE_BOOL_ARRAY(reported_locked, DM2Vbob, SIDES),
        VMSTATE_UINT8_ARRAY(reported_input, DM2Vbob, 2),
        VMSTATE_BOOL(reported_present, DM2Vbob),
        VMSTATE_BOOL(rx_busy, DM2Vbob),
        VMSTATE_STRUCT_ARRAY(rxq, DM2Vbob, VBOB_RXQ, 1, vmstate_dm2_frame,
                             DM2Frame),
        VMSTATE_UINT8(rxq_head, DM2Vbob),
        VMSTATE_UINT8(rxq_count, DM2Vbob),
        VMSTATE_END_OF_LIST()
    },
};

static bool dm2_input_needed(void *opaque)
{
    return ((DM2State *)opaque)->in_source;
}

static int dm2_input_pre_save(void *opaque)
{
    DM2State *s = opaque;

    s->in_pos = SGI_VIDEO_SOURCE_GET_CLASS(s->in_source)->position(
                    s->in_source);
    return 0;
}

static int dm2_input_post_load(void *opaque, int version_id)
{
    DM2State *s = opaque;

    /* The source of the saved run must be linked here too. */
    if (!s->in_source) {
        error_report("%s: the saved machine has an in-source, link one here",
                     TYPE_SGI_XT_DIGVID);
        return -EINVAL;
    }
    SGI_VIDEO_SOURCE_GET_CLASS(s->in_source)->seek(s->in_source, s->in_pos);
    return 0;
}

/* The source's place in its file, so a restored run carries on from it. */
static const VMStateDescription vmstate_dm2_input = {
    .name = TYPE_SGI_XT_DIGVID "/input",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = dm2_input_needed,
    .pre_save = dm2_input_pre_save,
    .post_load = dm2_input_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT64(in_pos, DM2State),
        VMSTATE_END_OF_LIST()
    },
};

static bool hdio_genlock_needed(void *opaque)
{
    return ((DM2State *)opaque)->genlock.fitted;
}

static const VMStateDescription vmstate_hdio_genlock = {
    .name = TYPE_SGI_XT_DIGVID "/genlock",
    .version_id = 2,
    .minimum_version_id = 2,
    .needed = hdio_genlock_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8(genlock.index, DM2State),
        VMSTATE_BOOL(genlock.fetched, DM2State),
        VMSTATE_UINT8(genlock.latch, DM2State),
        VMSTATE_UINT8_ARRAY(genlock.regs, DM2State, GENLOCK_REGS),
        VMSTATE_TIMER_PTR(genlock.lock_timer, DM2State),
        VMSTATE_END_OF_LIST()
    },
};

static const VMStateDescription vmstate_dm2 = {
    .name = TYPE_SGI_XT_DIGVID,
    .version_id = 1,
    .minimum_version_id = 1,
    .post_load = dm2_post_load,
    .fields = (const VMStateField[]) {
        /* The slot, which the destination board's must match. */
        VMSTATE_STRUCT(parent_obj, DM2State, 0, vmstate_sgi_xio_board_slot,
                       SGIXioBoardState),
        VMSTATE_UINT32(control, DM2State),
        VMSTATE_UINT32(int_dest_upper, DM2State),
        VMSTATE_UINT32(int_dest_lower, DM2State),
        VMSTATE_UINT32(vectors, DM2State),
        VMSTATE_UINT32(water_marks, DM2State),
        VMSTATE_UINT32_ARRAY(misc, DM2State, 6),
        VMSTATE_UINT32(error_cause, DM2State),
        VMSTATE_UINT32(map_err_addr, DM2State),
        VMSTATE_UINT32(nic_control, DM2State),
        VMSTATE_UINT32(ust_base, DM2State),
        VMSTATE_INT64(ust_zero_ns, DM2State),
        VMSTATE_UINT32_ARRAY(map, DM2State, MAP_ENTRIES),
        VMSTATE_UINT32(fpga_ctl, DM2State),
        VMSTATE_STRUCT_ARRAY(fpga, DM2State, FPGA_COUNT, 1, vmstate_dm2_fpga,
                             DM2Fpga),
        VMSTATE_UINT32_ARRAY(gif, DM2State, GIF_SLOTS),
        VMSTATE_STRUCT_ARRAY(pipe, DM2State, PIPE_COUNT, 1, vmstate_dm2_pipe,
                             DM2Pipe),
        VMSTATE_STRUCT(vbob, DM2State, 1, vmstate_dm2_vbob, DM2Vbob),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &vmstate_dm2_input,
        &vmstate_hdio_genlock,
        NULL
    },
};

static const Property dm2_properties[] = {
    DEFINE_PROP_LINK("fabric", DM2State, fabric, TYPE_MEMORY_REGION,
                     MemoryRegion *),
    DEFINE_PROP_LINK("out-sink", DM2State, out_sink, TYPE_SGI_VIDEO_SINK,
                     Object *),
    DEFINE_PROP_LINK("in-source", DM2State, in_source, TYPE_SGI_VIDEO_SOURCE,
                     Object *),
};

static void xg_video_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);
    DM2Class *dmc = SGI_XG_VIDEO_CLASS(oc);
    SGIXioBoardClass *bc = SGI_XIO_BOARD_CLASS(oc);

    bc->build_widget = dm2_build_widget;
    bc->identity_record = dm2_identity_record;
    device_class_set_parent_unrealize(dc, dm2_unrealize,
                                      &dmc->parent_unrealize);
    resettable_class_set_parent_phases(rc, NULL, dm2_reset_hold, NULL,
                                       &dmc->parent_phases);
    dc->vmsd = &vmstate_dm2;
    device_class_set_props(dc, dm2_properties);
    object_class_property_add_bool(oc, "x-test-gif-loaded", dm2_get_gif_loaded,
                                   dm2_set_gif_loaded);
    object_class_property_set_description(oc, "x-test-gif-loaded",
        "Host-only qtest: report the GIF configured without its load; set "
        "at run time, since machine reset clears it");
    object_class_property_add_str(oc, "x-packing", dm2_get_packing,
                                  dm2_set_packing);
    object_class_property_set_description(oc, "x-packing",
        "How the output pipe's frames are packed in memory: 8 (Cb Y Cr Y "
        "bytes), 10, 10in16l or 10in16r, 4:2:2 each, or 444_8 (R G B "
        "bytes) or 444_10 (R, G, B and 2 bits in a 32-bit word); the "
        "image the driver loads is not visible to the model; Flame asks for "
        "444_8 or 444_10");
}

static void dm2_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    DM2Class *dmc = SGI_XG_VIDEO_CLASS(oc);

    gif_lookup_init(&dm2_layout);
    dmc->layout = &dm2_layout;
    dmc->parity_flag = RING_FLAG_PARITY;
    dmc->ust_tick_ns = DM2_UST_TICK_NS;
    sgi_xio_board_class_set_identity(oc, &dm2_identity);
    dc->desc = "SGI DMediaPro DM2 (XT-DIGVID) digital video XIO board";
    /* Fitted to an empty XIO slot it names (slot=widget-10). */
    dc->user_creatable = true;
    object_class_property_add(oc, "x-vbob-output-timing", "uint8", NULL,
                              dm2_get_output_timing, dm2_set_output_timing,
                              NULL, NULL);
    object_class_property_set_description(oc, "x-vbob-output-timing",
        "Wire code (3 to 17) that overrides the output timing the virtual "
        "VBOB takes from the host's timing record; 0 for no override");
    object_class_property_add(oc, "x-vbob-input-timings", "uint64", NULL,
                              dm2_get_inputs, dm2_set_inputs, NULL, NULL);
    object_class_property_set_description(oc, "x-vbob-input-timings",
        "Detected input timing wire code of each of the six jack slots, "
        "slot 0 in the low byte; 1 is none");
    object_class_property_add_str(oc, "x-vbob-loopback", dm2_get_loopback,
                                  dm2_set_loopback);
    object_class_property_set_description(oc, "x-vbob-loopback",
        "Coax cables fitted from an output jack to an input jack, as "
        "output:input pairs joined by +, such as sd-out1:sd-in1; the "
        "input then sees the output's timing and its frames");
    object_class_property_add(oc, "x-vbob-present", "uint8", NULL,
                              dm2_get_present,
                              dm2_set_present, NULL, NULL);
    object_class_property_set_description(oc, "x-vbob-present",
        "A signal is present on input slot n of the six, bit n; slots 0 and "
        "2 are the HD and SD inputs");
}

/* Only the machine's own placement fits a DM3: no other machine has a slot. */
static bool dm3_build_widget(SGIXioBoardState *board, Error **errp)
{
    if (!SGI_XG_VIDEO(board)->claimed) {
        error_setg(errp, TYPE_SGI_DM3 " fits only the widget a Tezro, Onyx 350 "
                   "or Origin 3000 X-brick gives it");
        return false;
    }
    return dm2_build_widget(board, errp);
}

/* Called by the machine that places the board, before realize. */
void sgi_dm3_claim(Object *obj)
{
    g_assert(object_dynamic_cast(obj, TYPE_SGI_DM3));
    SGI_XG_VIDEO(obj)->claimed = true;
}

/* An empty board-part is the machine's own assembly. */
static void dm3_instance_init(Object *obj)
{
    SGIXioBoardState *board = SGI_XIO_BOARD(obj);

    g_free(board->board_part);
    board->board_part = g_strdup("");
}

/* The DM3 has the DM2's register contract; only the board assembly differs. */
static void dm3_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    SGIXioBoardClass *bc = SGI_XIO_BOARD_CLASS(oc);

    bc->build_widget = dm3_build_widget;
    SGI_XG_VIDEO_CLASS(oc)->ust_tick_ns = DM3_UST_TICK_NS;
    SGI_XG_VIDEO_CLASS(oc)->nic_prom_word = true;
    SGI_XG_VIDEO_CLASS(oc)->prom_link_store = true;
    bc->identity_record = dm3_identity_record;
    /* Set directly: the parent's class_init already added the properties. */
    bc->identity = &dm3_identity;
    dc->desc = "SGI DMediaPro DM3 (XT-DIGVID) digital video XIO board";
}

static bool hdio_get_loopback(Object *obj, Error **errp)
{
    return SGI_XG_VIDEO(obj)->hdio_loopback;
}

static void hdio_set_loopback(Object *obj, bool value, Error **errp)
{
    DM2State *s = SGI_XG_VIDEO(obj);

    s->hdio_loopback = value;
    dm2_prop_apply(s);
}

static bool hdio_get_integer_rate(Object *obj, Error **errp)
{
    return SGI_XG_VIDEO(obj)->hdio_integer_rate;
}

static void hdio_set_integer_rate(Object *obj, bool value, Error **errp)
{
    SGI_XG_VIDEO(obj)->hdio_integer_rate = value;
}

static void hdio_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    DM2Class *dmc = SGI_XG_VIDEO_CLASS(oc);

    gif_lookup_init(&hdio_layout);
    dmc->layout = &hdio_layout;
    dmc->hdio = true;
    dmc->parity_flag = RING_FLAG_ONE;
    dmc->ust_tick_ns = DM3_UST_TICK_NS;
    dmc->nic_prom_word = true;
    dmc->prom_link_store = true;
    sgi_xio_board_class_set_identity(oc, &hdio_identity);
    SGI_XIO_BOARD_CLASS(oc)->identity_record = hdio_identity_record;
    SGI_XIO_BOARD_CLASS(oc)->build_widget = hdio_build_widget;
    dc->desc = "SGI HD I/O (XT-HDIO) high-definition video XIO board";
    dc->user_creatable = true;
    object_class_property_add_bool(oc, "x-loopback", hdio_get_loopback,
                                   hdio_set_loopback);
    object_class_property_set_description(oc, "x-loopback",
        "A cable from the output connector to the input one: the input then "
        "sees the output's timing and its frames");
    object_class_property_add_bool(oc, "x-integer-rate", hdio_get_integer_rate,
                                   hdio_set_integer_rate);
    object_class_property_set_description(oc, "x-integer-rate",
        "Run the output's pixel clock at 74.25 MHz, for 24, 30 and 60 Hz "
        "formats, rather than at 74.25/1.001 MHz");
}

static const TypeInfo dm2_types[] = {
    {
        .name = TYPE_SGI_XG_VIDEO,
        .parent = TYPE_SGI_XIO_BOARD,
        .abstract = true,
        .instance_size = sizeof(DM2State),
        .instance_init = dm2_instance_init,
        .class_size = sizeof(DM2Class),
        .class_init = xg_video_class_init,
    },
    {
        .name = TYPE_SGI_XT_DIGVID,
        .parent = TYPE_SGI_XG_VIDEO,
        .class_init = dm2_class_init,
    },
    {
        .name = TYPE_SGI_XT_HDIO,
        .parent = TYPE_SGI_XG_VIDEO,
        .class_init = hdio_class_init,
    },
    {
        .name = TYPE_SGI_DM3,
        .parent = TYPE_SGI_XT_DIGVID,
        .instance_init = dm3_instance_init,
        .class_init = dm3_class_init,
    },
    {
        .name = TYPE_HDIO_I2C_PART,
        .parent = TYPE_I2C_SLAVE,
        .instance_size = sizeof(HdioI2CPart),
        .class_init = hdio_i2c_part_class_init,
    },
};

DEFINE_TYPES(dm2_types)

/* SPDX-License-Identifier: BSD-3-Clause */
/* Copyright (c) 2026 James Braid */
#ifndef HW_MIPS_SGI_MACE_VIDEO_H
#define HW_MIPS_SGI_MACE_VIDEO_H

#include "hw/display/sgi/video-port.h"
#include "hw/display/sgi/video-source.h"
#include "migration/vmstate.h"
#include "qemu/timer.h"
#include "system/memory.h"
#include "qemu/notify.h"

#define MACE_VIDEO_CHANNELS 3       /* inputs 1 and 2, then the output */
#define MACE_VIDEO_REGS 24
#define MACE_VIDEO_MAX_PIXELS 2048  /* one raster line */

/* A raster's timing; every one runs from the 13.5 MHz pixel clock. */
typedef struct MACEVideoClock {
    int64_t origin;                 /* virtual ns of field 0 */
    uint32_t pixels;                /* per line */
    uint32_t lines[2];              /* odd field, even field */
    bool on;
} MACEVideoClock;

/* The buffer of one field, latched at start of field. */
typedef struct MACEVideoDMA {
    int64_t done;                   /* when the last image line is over */
    uint16_t page[32];
    uint32_t offset;                /* first byte, from the first page */
    uint32_t line_bytes;
    uint32_t transfer;              /* bytes moved for each line */
    uint32_t stride;
    uint32_t across;                /* tiles in a row; 0 for linear */
    uint32_t mip_lines;             /* mipmap level 0 per field, or 0 */
    uint32_t x, y;                  /* image origin in the raster */
    uint32_t pixels, lines;         /* of the buffer */
    uint32_t clip, filtered, rows;  /* before and after filter, lines */
    uint32_t filter, xratio, yratio; /* filter mode, input scaler ratios */
    uint32_t black_end;             /* input: lines above this are black */
    uint32_t format;
    uint32_t causes;                /* posted with completion */
    uint8_t alpha;
    uint8_t clamping;
    bool notch;
    bool active;                    /* the transfer is still to happen */
    bool loaded;                    /* the field has a buffer */
} MACEVideoDMA;

typedef struct MACEVideoChannel {
    uint64_t reg[MACE_VIDEO_REGS];
    MACEVideoClock clock;
    MACEVideoDMA dma;
    uint64_t next_desc;             /* the descriptor taken for a later field */
    uint64_t next_offset;           /* and the field offset that came with it */
    uint64_t next_field;            /* index of the next start of field */
    uint32_t ust, msc;
    bool open;                      /* a field is in progress */
    uint64_t hpad, vpad;            /* output: the field's padding */
    bool refused;                   /* the queued descriptor was logged */
    uint8_t refusals;               /* fields since a write, up to 2 */
} MACEVideoChannel;

typedef struct MACEVideo MACEVideo;

/* What the host puts on a D1 input port. */
typedef struct MACEVideoFeed {
    char *path;                     /* "pattern" or a Y4M file */
    SGIVideoSource *source;
    uint8_t *pixels;                /* the frame last asked for */
    uint64_t frame;
} MACEVideoFeed;

typedef struct MACEVideoPort {
    MACEVideo *video;
    unsigned channel;
    MemoryRegion mmio;
} MACEVideoPort;

struct MACEVideo {
    MACEVideoChannel channel[MACE_VIDEO_CHANNELS];
    MACEVideoPort port[MACE_VIDEO_CHANNELS];
    AddressSpace *as;
    const uint8_t *legacy_dma;     /* as the serial and audio rings */
    uint32_t (*get_ust)(void *opaque, int64_t event_ns);
    void (*update_irq)(void *opaque, unsigned levels);
    void *opaque;
    QEMUTimer *timer;

    MACEVideoFeed feed[2];          /* primary and secondary D1 ports */
    char *standard;                 /* "ntsc" (default) or "pal" */
    bool pal;
    int64_t epoch;                  /* when the fed signals began */

    char *sink_id;                  /* a sgi-video-sink, by -device id */
    Object *sink;
    Notifier ready;
    bool waiting;                   /* the notifier is registered */
    SGIVideoFrame *out;             /* the frame being played out */
    bool field_sent;                /* this output field is in it */
};

/* Open the sources and find the sink the properties name. */
bool mace_video_realize(MACEVideo *s, Error **errp);
void mace_video_init(MACEVideo *s, Object *owner, AddressSpace *as,
                     uint32_t (*get_ust)(void *, int64_t),
                     void (*update_irq)(void *, unsigned), void *opaque);
void mace_video_cleanup(MACEVideo *s);
void mace_video_reset(MACEVideo *s);
/* Bring the fields up to the virtual clock. */
void mace_video_sync(MACEVideo *s);
int mace_video_post_load(MACEVideo *s);
/* Drive the interrupt lines again, once the owner accepts them after a load. */
void mace_video_irq(MACEVideo *s);
/* The three UST/MSC pairs of the MACE timer block. */
MemTxResult mace_video_timestamp(MACEVideo *s, hwaddr offset, uint64_t *value,
                                 unsigned size, bool write,
                                 bool debug);
extern const VMStateDescription vmstate_mace_video;

#endif

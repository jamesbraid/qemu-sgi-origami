/* SPDX-License-Identifier: BSD-3-Clause */
/* The Visual Workstation's four video DMA channels: registers, clock, data. */
#ifndef HW_I386_SGI_SGI_VIDEO_IO_H
#define HW_I386_SGI_SGI_VIDEO_IO_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define TYPE_SGI_VIDEO_IO "sgi-video-io"
OBJECT_DECLARE_SIMPLE_TYPE(SGIVideoIOState, SGI_VIDEO_IO)

/* Regions 0 to 3 are the channels: outputs first, then inputs. */
#define SGI_VIDEO_IO_CHANNELS 4
#define SGI_VIDEO_IO_MMIO_PAIRS 4
#define SGI_VIDEO_IO_BASE 0xf8000000
#define SGI_VIDEO_IO_STRIDE 0x01000000
/* The pairs sit inside the audio engine's first page, and map over it. */
#define SGI_VIDEO_IO_PAIRS_BASE 0xff001340
/* Channel n raises Cobalt entry SGI_VIDEO_IO_LINE + n. */
#define SGI_VIDEO_IO_LINE 16

/* Mirror of the Rust structure; sgi_video_io_size() checks it. */
typedef struct SGIVideoIOCore {
    uint32_t win[SGI_VIDEO_IO_CHANNELS][0x90 / 4];
    uint32_t pair[0x20 / 4];
    uint32_t status[SGI_VIDEO_IO_CHANNELS];
    uint32_t next_second[SGI_VIDEO_IO_CHANNELS];
    uint32_t in_service[SGI_VIDEO_IO_CHANNELS];
    uint32_t line[SGI_VIDEO_IO_CHANNELS];
    uint32_t taken[SGI_VIDEO_IO_CHANNELS * 2 * 8];
} SGIVideoIOCore;

/* Mirror of the Rust structure: what a field transfer asks of the shell. */
typedef struct SGIVideoIOOps {
    void *opaque;
    bool (*read)(void *opaque, uint64_t addr, uint8_t *buf, size_t len);
    bool (*write)(void *opaque, uint64_t addr, const uint8_t *buf, size_t len);
    /* NULL when no file takes the output. */
    void (*sink)(void *opaque, const uint8_t *buf, size_t len);
    bool pattern;
} SGIVideoIOOps;

size_t sgi_video_io_size(void);
void sgi_video_io_reset(SGIVideoIOCore *s);
uint32_t sgi_video_io_window_read(SGIVideoIOCore *s, uint32_t win,
                                  uint32_t off);
uint32_t sgi_video_io_window_peek(const SGIVideoIOCore *s, uint32_t win,
                                  uint32_t off);
bool sgi_video_io_running(const SGIVideoIOCore *s, uint32_t win);
bool sgi_video_io_irq(const SGIVideoIOCore *s, uint32_t win);
/* Returns 0, or why a field that named a pointer moved no data. */
uint32_t sgi_video_io_field_tick(SGIVideoIOCore *s, uint32_t win,
                                 uint32_t now_us, SGIVideoIOOps *ops);
/* The field period of a channel, from its output's timing registers. */
int64_t sgi_video_io_field_ns(const SGIVideoIOCore *s, uint32_t win);
void sgi_video_io_window_write(SGIVideoIOCore *s, uint32_t win, uint32_t off,
                               uint32_t val, uint32_t lanes);
uint32_t sgi_video_io_pair_read(const SGIVideoIOCore *s, uint32_t off);
void sgi_video_io_pair_write(SGIVideoIOCore *s, uint32_t off, uint32_t val,
                             uint32_t lanes);

#endif

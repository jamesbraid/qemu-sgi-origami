/* SPDX-License-Identifier: BSD-3-Clause */
/* The Visual Workstation's four video DMA channels, as registers only. */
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

/* Mirror of the Rust structure; sgi_video_io_size() checks it. */
typedef struct SGIVideoIOCore {
    uint32_t win[SGI_VIDEO_IO_CHANNELS][0x90 / 4];
    uint32_t pair[0x20 / 4];
} SGIVideoIOCore;

size_t sgi_video_io_size(void);
void sgi_video_io_reset(SGIVideoIOCore *s);
uint32_t sgi_video_io_window_read(const SGIVideoIOCore *s, uint32_t win,
                                  uint32_t off);
void sgi_video_io_window_write(SGIVideoIOCore *s, uint32_t win, uint32_t off,
                               uint32_t val, uint32_t lanes);
uint32_t sgi_video_io_pair_read(const SGIVideoIOCore *s, uint32_t off);
void sgi_video_io_pair_write(SGIVideoIOCore *s, uint32_t off, uint32_t val,
                             uint32_t lanes);

#endif

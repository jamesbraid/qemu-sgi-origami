/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Video overlay windows on a scan-out head: a board that mixes a video
 * input over the graphics screen (the Octane's Galileo preview windows)
 * registers a provider, and the scan-out pulls the windows from it.
 *
 * The scan-out calls get_windows() at each retrace and before it resolves
 * lines for a console, a display-shm sample or a tap: several times per
 * retrace, so it must be cheap and must not flip buffers on each call. An
 * enabled window's frame replaces the graphics pixels it covers in the
 * rectangle, under the cursor; the graphics show where it does not. Later
 * windows lie over earlier ones. While any window is on, the head stops
 * lending its GPU picture and viewers get CPU frames.
 *
 * Main loop only. The scan-out keeps no copy of a frame: its data must stay
 * valid, and the part the scan-out reads unchanged, until the next call to
 * get_windows() or sgi_scanout_overlay_unregister(). A frame that changes
 * in place bumps its generation.
 */
#ifndef HW_DISPLAY_SGI_SCANOUT_OVERLAY_H
#define HW_DISPLAY_SGI_SCANOUT_OVERLAY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SGI_OVERLAY_WINDOWS 3   /* A, B, C */
#define SGI_OVERLAY_MAX_DIM 4096 /* the largest frame, either way */

typedef struct SGIScanout SGIScanout;

typedef enum SGIOverlayFormat {
    SGI_OVERLAY_X8R8G8B8,       /* host-endian words, 0x00RRGGBB */
    SGI_OVERLAY_B8G8R8,         /* bytes B, G, R: three per pixel */
    SGI_OVERLAY_CBYCRY8,        /* packed 4:2:2 bytes Cb, Y, Cr, Y */
    SGI_OVERLAY_YUV422P,        /* planar 4:2:2, host-endian 16-bit samples */
} SGIOverlayFormat;

/* Samples are limited range: BT.601 up to 720 wide, else BT.709. */
typedef struct SGIOverlayFrame {
    SGIOverlayFormat format;
    uint32_t width, height;     /* pixels and lines; width even for 4:2:2 */
    size_t stride;              /* bytes per line (the Y plane's) */
    const void *data;           /* pixels, or the Y plane */
    /* SGI_OVERLAY_YUV422P: chroma planes, width / 2 samples, stride / 2 */
    const void *cb, *cr;
    unsigned depth;             /* SGI_OVERLAY_YUV422P: 8 or 10 bit samples */
    uint64_t generation;        /* changes when the pixels do */
} SGIOverlayFrame;

typedef enum SGIOverlayScale {
    SGI_OVERLAY_CROP,           /* from src_x, src_y at scale_num / scale_den */
    SGI_OVERLAY_NEAREST,        /* the whole frame stretched to the rectangle */
} SGIOverlayScale;

typedef struct SGIOverlayWindow {
    bool enable;                /* off: the other fields are not read */
    /* Display pixels and lines, from the top left; right, bottom exclusive */
    uint32_t left, right, top, bottom;
    SGIOverlayScale scale;
    /* CROP: (x, y) shows video pixel src + (x - left, y - top) * den / num. */
    int32_t src_x, src_y;
    /* A zoom has num > den, a decimation den > num; 0 reads as 1. */
    uint32_t scale_num, scale_den;
    SGIOverlayFrame frame;
} SGIOverlayWindow;

typedef struct SGIOverlayProvider {
    /* Fill win[0..2], handed over zeroed, for windows A to C. */
    void (*get_windows)(void *opaque,
                        SGIOverlayWindow win[SGI_OVERLAY_WINDOWS]);
    void *opaque;
} SGIOverlayProvider;

/* Attach provider (the caller's memory) to head s; false if it has one. */
/* Unregister it before the head goes. */
bool sgi_scanout_overlay_register(SGIScanout *s, SGIOverlayProvider *provider);
void sgi_scanout_overlay_unregister(SGIScanout *s,
                                    SGIOverlayProvider *provider);

#endif

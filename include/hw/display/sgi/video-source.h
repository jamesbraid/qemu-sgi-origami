/* SPDX-License-Identifier: BSD-3-Clause */
/* Where a board captures from: colour bars, or the frames of a Y4M file. */
#ifndef HW_DISPLAY_SGI_VIDEO_SOURCE_H
#define HW_DISPLAY_SGI_VIDEO_SOURCE_H

typedef struct SGIVideoSource SGIVideoSource;

/* A NULL path is the built-in test pattern. A file needs 8-bit 4:2:0/2/4. */
SGIVideoSource *sgi_video_source_new(const char *y4m_path, Error **errp);
void sgi_video_source_free(SGIVideoSource *s);

/*
 * Frame number n (a file's frames loop) as w by h pixels of three bytes,
 * B G R, lines back to back; a file's raster is scaled to fit by nearest
 * pixel. False if the file's frame is damaged.
 */
/* A file holds YCbCr: these give it unconverted, w even, chroma 4:2:2. */
bool sgi_video_source_has_yuv(const SGIVideoSource *s);
bool sgi_video_source_yuv(SGIVideoSource *s, uint32_t n, unsigned w,
                          unsigned h, uint8_t *y, uint8_t *cb, uint8_t *cr);

bool sgi_video_source_bgr(SGIVideoSource *s, uint32_t n, unsigned w,
                          unsigned h, uint8_t *dst);

#endif

/* SPDX-License-Identifier: BSD-3-Clause */
/* PsiTech RAD4 and RAD1 scan-out, as src/ffi.rs. Entries return 0 or -1. */

#ifndef PSITECH_RAD4_H
#define PSITECH_RAD4_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Sizes of the shell's register state a Rad4Tables points at. */
#define PSITECH_RAD4_RGB_STORE_SIZE 0x10000
#define PSITECH_RAD4_WAT_COUNT      256
#define PSITECH_RAD4_GAMMA_COUNT    256
#define PSITECH_RAD4_COLOR_LUT_COUNT 1024
#define PSITECH_RAD4_CURSOR_LUT_COUNT 16
#define PSITECH_RAD4_CURSOR_HEIGHT  64

/* Read-only views of the shell's register state; the shell keeps ownership. */
typedef struct Rad4Tables {
    const uint8_t *rgb;         /* PSITECH_RAD4_RGB_STORE_SIZE bytes */
    const uint16_t *fb_wat;     /* PSITECH_RAD4_WAT_COUNT entries */
    const uint16_t *ol_wat;     /* PSITECH_RAD4_WAT_COUNT entries */
    const uint16_t *gamma;      /* 3 tables of PSITECH_RAD4_GAMMA_COUNT */
    const uint8_t *color_lut;   /* COLOR_LUT_COUNT r, g, b */
    const uint8_t *cursor_lut;  /* CURSOR_LUT_COUNT r, g, b */
} Rad4Tables;
_Static_assert(sizeof(Rad4Tables) == 6 * sizeof(void *), "Rad4Tables layout");

/* What a conversion fell back on; an address of -1 means nothing. */
typedef struct Rad4Unimplemented {
    int32_t fb_wat_addr;
    uint16_t fb_wat;
    int32_t overlay_ol_addr;
    uint8_t overlay_conf1;
    uint16_t overlay_wat;
} Rad4Unimplemented;
_Static_assert(sizeof(Rad4Unimplemented) == 16, "Rad4Unimplemented layout");

/* Convert rows y_start..=y_end of the big-endian framebuffer. */
int psitech_rad4_convert_rows(const Rad4Tables *t,
                              const uint8_t *framebuffer,
                              size_t framebuffer_len,
                              uint32_t *out, size_t out_len,
                              uint32_t width, uint32_t height,
                              uint32_t y_start, uint32_t y_end,
                              Rad4Unimplemented *report);

/* The same to x2r10g10b10 pixels: the gamma tables' ten bits; the top 8 of each are the 8-bit result. */
int psitech_rad4_convert_rows10(const Rad4Tables *t,
                                const uint8_t *framebuffer,
                                size_t framebuffer_len,
                                uint32_t *out, size_t out_len,
                                uint32_t width, uint32_t height,
                                uint32_t y_start, uint32_t y_end,
                                Rad4Unimplemented *report);

/* Overlay the cursor; shown_start/end are its rows, height and -1 if off. */
int psitech_rad4_compose_cursor(const Rad4Tables *t,
                                uint32_t *out, size_t out_len,
                                uint32_t width, uint32_t height,
                                int32_t y_start, int32_t y_end,
                                int32_t *shown_start, int32_t *shown_end);

/* The same onto x2r10g10b10 rows, the sprite's colours widened. */
int psitech_rad4_compose_cursor10(const Rad4Tables *t,
                                  uint32_t *out, size_t out_len,
                                  uint32_t width, uint32_t height,
                                  int32_t y_start, int32_t y_end,
                                  int32_t *shown_start, int32_t *shown_end);

/* The cursor location registers as a signed pair. */
int psitech_rad4_cursor_location(const uint8_t *rgb, int32_t *x, int32_t *y);

/* The pixel map's top-left corner, meaningful only when enabled. */
int psitech_rad4_cursor_origin(const uint8_t *rgb, bool *enabled,
                               int32_t *x0, int32_t *y0);

/* Convert big-endian RAD1 framebuffer words to host-order pixels. */
int psitech_rad1_convert(const uint8_t *framebuffer, size_t framebuffer_len,
                         uint32_t *out, size_t pixels);

#endif

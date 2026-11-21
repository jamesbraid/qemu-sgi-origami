/* Shared by the ati-r300 qtests. SPDX-License-Identifier: BSD-3-Clause */
#ifndef ATI_R300_COMMON_H
#define ATI_R300_COMMON_H

#include "libqtest.h"
#include <glib/gstdio.h>

#define R_GEN_INT_CNTL   0x40
#define R_GEN_INT_STATUS 0x44
#define R_CP_ME_CNTL     0x7d0
#define R_DAC_CNTL       0x58
#define R_PALETTE_INDEX  0xb0
#define R_PALETTE_DATA   0xb4
#define R_SCRATCH_REG0   0x15e0
#define R_RB3D_CMASK     0x4e0c      /* RB3D_COLOR_CHANNEL_MASK */
#define R_CP_RB_BASE     0x700
#define R_CP_RB_CNTL     0x704
#define R_CP_RB_RPTR_ADDR 0x70c
#define R_CP_RB_WPTR     0x714
#define R_CP_CSQ_CNTL    0x740

/* The first pixel of a head's screendump, as 0xRRGGBB. */
static inline uint32_t mode_pixel(QTestState *qts, const char *id,
                                  unsigned head, unsigned w, unsigned h)
{
    g_autofree char *dir = g_dir_make_tmp("ati-r300-screen-XXXXXX", NULL);
    g_autofree char *path = g_build_filename(dir, "screen.ppm", NULL);
    g_autofree char *header = g_strdup_printf("P6\n%u %u\n255\n", w, h);
    g_autofree char *data = NULL;
    gsize size;
    const uint8_t *p;
    uint32_t rgb;

    qtest_qmp_assert_success(qts, "{'execute': 'screendump', 'arguments': "
        "{'filename': %s, 'device': %s, 'head': %u}}", path, id, head);
    g_assert_true(g_file_get_contents(path, &data, &size, NULL));
    g_assert_cmpmem(data, strlen(header), header, strlen(header));
    p = (const uint8_t *)data + strlen(header);
    rgb = p[0] << 16 | p[1] << 8 | p[2];
    g_unlink(path);
    g_rmdir(dir);
    return rgb;
}

#endif /* ATI_R300_COMMON_H */

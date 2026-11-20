/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The GVO option board of an InfiniteReality DG5-2 (030-1184): a device of
 * the KONA pipe, on the display generator's bus. See hw/misc/sgi-kona-gvo.c.
 */
#ifndef HW_MISC_SGI_KONA_GVO_H
#define HW_MISC_SGI_KONA_GVO_H

#include "hw/display/sgi/scanout.h"
#include "qom/object.h"

#define TYPE_SGI_KONA_GVO "sgi-kona-gvo"
OBJECT_DECLARE_SIMPLE_TYPE(SGIKonaGvoState, SGI_KONA_GVO)

/* The engine's display-bus callbacks: 1 when the board has the register. */
int sgi_kona_gvo_bus_read(void *opaque, uint32_t addr, uint32_t *data);
int sgi_kona_gvo_bus_write(void *opaque, uint32_t addr, uint32_t data);

/* The sink is looked up once, when the machine is ready. */
bool sgi_kona_gvo_wants_frames(SGIKonaGvoState *s);
void sgi_kona_gvo_resolve_sink(SGIKonaGvoState *s);

/*
 * One picture of the GVO channel, from its head's tap, with that head's
 * timing: the board's output as the video sink receives it.
 */
void sgi_kona_gvo_frame(SGIKonaGvoState *s, const SGIScanoutFrame *f,
                        const SGIVideoTiming *timing);

#endif

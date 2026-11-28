/* SPDX-License-Identifier: BSD-3-Clause */
/* The Lithium audio engine's logic, in rust/hw/i386/sgi-lithium-audio. */
#ifndef HW_I386_SGI_SGI_LITHIUM_AUDIO_H
#define HW_I386_SGI_SGI_LITHIUM_AUDIO_H

/* Mirrors of the Rust structures; sgi_lithium_audio_core_size() checks them. */
typedef struct SGILithiumAudioChannel {
    uint64_t credit;
    int64_t last_ns;
    uint32_t base, ctl, cfg, stamp, count, pad;
} SGILithiumAudioChannel;

typedef struct SGILithiumAudioCore {
    uint64_t ust_base;
    int64_t ust_epoch_ns, init_at, power_at;
    SGILithiumAudioChannel chan[2];
    uint32_t host_ctl, intr_status, intr_mask, cmd, data, power_down;
    uint16_t codec[32];
} SGILithiumAudioCore;

typedef struct SGILithiumAudioMove {
    uint32_t chan, cfg;
    uint64_t addr;
    uint32_t len;
    /* Left and right level in 16.16 fixed point; 0 is silence. */
    uint32_t gain[2], pad;
} SGILithiumAudioMove;

typedef struct SGILithiumAudioMoves {
    uint32_t n, pad;
    SGILithiumAudioMove mv[4];
} SGILithiumAudioMoves;

/* sgi_lithium_audio_write() returns this if the codec refused an access. */
#define SGI_LITHIUM_AUDIO_FX_CODEC_DROPPED 1

size_t sgi_lithium_audio_core_size(void);
size_t sgi_lithium_audio_moves_size(void);
void sgi_lithium_audio_reset(SGILithiumAudioCore *core, int64_t now);
uint32_t sgi_lithium_audio_read(const SGILithiumAudioCore *core, int64_t now,
                                uint32_t off);
/* lanes: a mask of the four bytes of val that are stored. */
uint32_t sgi_lithium_audio_write(SGILithiumAudioCore *core, int64_t now,
                                 uint32_t off, uint32_t val, uint32_t lanes);
void sgi_lithium_audio_advance(SGILithiumAudioCore *core, int64_t now,
                               SGILithiumAudioMoves *out);
bool sgi_lithium_audio_irq(const SGILithiumAudioCore *core);
bool sgi_lithium_audio_busy(const SGILithiumAudioCore *core);
uint32_t sgi_lithium_audio_rate(const SGILithiumAudioCore *core, uint32_t chan);
bool sgi_lithium_audio_input_unmodelled(const SGILithiumAudioCore *core);
bool sgi_lithium_audio_audible(const SGILithiumAudioCore *core, int64_t now);
/* dst holds 4 * len bytes; returns the bytes of 16-bit stereo written. */
size_t sgi_lithium_audio_convert_out(uint32_t cfg, uint32_t left,
                                     uint32_t right, const uint8_t *src,
                                     size_t len, uint8_t *dst);
/* Host bytes (16-bit stereo) that len ring bytes of this row consume. */
size_t sgi_lithium_audio_host_bytes(uint32_t cfg, size_t len);
/* Fill dst_len ring bytes from host frames; returns the src bytes used. */
size_t sgi_lithium_audio_convert_in(uint32_t cfg, uint32_t left,
                                    uint32_t right, const uint8_t *src,
                                    size_t src_len, uint8_t *dst,
                                    size_t dst_len);

#endif

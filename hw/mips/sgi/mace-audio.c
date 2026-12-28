/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Copyright (c) 2026 James Braid
 * MACE 2.0 audio and AD1843 functional model.
 *
 * Implements the reviewed functional contract, including its selected digital
 * filters, virtual timing and finite staging. Electrical wiring, analog
 * quality, external synchronization and physical memory latency remain
 * unqualified.
 */

#include "qemu/osdep.h"
#include <math.h>
#include "qemu/bswap.h"
#include "qemu/log.h"
#include "qemu/host-utils.h"
#include "qemu/rcu.h"
#include "system/dma.h"
#include "migration/qemu-file.h"
#include "mace-audio.h"
#include "hw/mips/sgi/crime.h"
#include "hw/mips/sgi/regs/ad1843.h"
#include "hw/mips/sgi/regs/mace_audio.h"
#include "trace.h"

#define AUDIO_INIT_NS 400000
#define AUDIO_RESET R_MACE_AUDIO_CHANNEL_CONTROL_CHANNEL_RESET_MASK
#define AUDIO_ENABLE R_MACE_AUDIO_CHANNEL_CONTROL_DMA_ENABLE_MASK
#define AUDIO_POINTER R_MACE_AUDIO_CHANNEL_READ_PTR_BLOCK_INDEX_MASK
#define AUDIO_CHANNEL_WRITABLE (AUDIO_RESET | AUDIO_ENABLE | \
                                R_MACE_AUDIO_CHANNEL_CONTROL_THRESHOLD_MASK)
#define AUDIO_VOLUME_EDGES \
    ((uint32_t)(R_MACE_AUDIO_CONTROL_VOLUME_EDGE_23_MASK | \
                R_MACE_AUDIO_CONTROL_VOLUME_EDGE_24_MASK))
#define AUDIO_CODEC_RESET R_MACE_AUDIO_CONTROL_CODEC_RESET_MASK
#define AUDIO_CONTROL_STORED (AUDIO_VOLUME_EDGES | AUDIO_CODEC_RESET)
#define AUDIO_CH_REG(r) (R_MACE_AUDIO_CHANNEL_##r & 3)
#define AUDIO_CODEC_DIRECTION R_MACE_AUDIO_CODEC_CONTROL_CODEC_DIRECTION_MASK
#define AUDIO_CODEC_WORD R_MACE_AUDIO_CODEC_CONTROL_CODEC_WORD_MASK
#define AUDIO_COMMAND_MASK \
    ((uint32_t)(R_MACE_AUDIO_CODEC_CONTROL_CODEC_ADDRESS_MASK | \
                AUDIO_CODEC_DIRECTION | AUDIO_CODEC_WORD))
/* Frames queued before the host input starts, to ride out batch jitter. */
#define HOST_IN_PRIME 1024
#define NEVER INT64_MAX
#define AUDIO_IDLE_NS 100000000LL
/* From a batch's first sample to its last: 8 at a time, as on RAD1. */
#define AUDIO_HOST_BATCH_NS DIV_ROUND_UP(7 * NANOSECONDS_PER_SECOND, 48000)
/* Three host frames: the shortest span of whole nanoseconds. */
#define AUDIO_HOST_PERIOD_NS 62500
#define RATE_SCALE 7ULL
#define FIXED_RATE (48000 * RATE_SCALE)
/* Exact common units for Hz/7, nanoseconds and 1/3000-cycle phase work. */
#define CYCLE 21000000000LL
#define PHASE_UNIT (CYCLE / 3000)

enum {
    POWER_DOWN,
    POWER_STARTING,
    POWER_ON,
    POWER_STOPPING,
};

static const uint16_t codec_reset[32] = {
    [AD1843_STATUS_ID_INDEX] = AD1843_STATUS_ID_RESET,
    [AD1843_UNDERRUN_PEAK_INDEX] = AD1843_UNDERRUN_PEAK_RESET,
    [AD1843_ADC_INPUT_INDEX] = AD1843_ADC_INPUT_RESET,
    [AD1843_DAC2_TO_DAC1_MIX_INDEX] = AD1843_DAC2_TO_DAC1_MIX_RESET,
    [AD1843_AUX1_MIX_INDEX] = AD1843_AUX1_MIX_RESET,
    [AD1843_AUX2_MIX_INDEX] = AD1843_AUX2_MIX_RESET,
    [AD1843_AUX3_MIX_INDEX] = AD1843_AUX3_MIX_RESET,
    [AD1843_MIC_MIX_INDEX] = AD1843_MIC_MIX_RESET,
    [AD1843_MONO_CONTROL_INDEX] = AD1843_MONO_CONTROL_RESET,
    [AD1843_DAC1_OUTPUT_INDEX] = AD1843_DAC1_OUTPUT_RESET,
    [AD1843_DAC2_OUTPUT_INDEX] = AD1843_DAC2_OUTPUT_RESET,
    [AD1843_DAC1_DIGITAL_ATTENUATION_INDEX] =
        AD1843_DAC1_DIGITAL_ATTENUATION_RESET,
    [AD1843_DAC2_DIGITAL_ATTENUATION_INDEX] =
        AD1843_DAC2_DIGITAL_ATTENUATION_RESET,
    [AD1843_ADC_TO_DAC1_MIX_INDEX] = AD1843_ADC_TO_DAC1_MIX_RESET,
    [AD1843_ADC_TO_DAC2_MIX_INDEX] = AD1843_ADC_TO_DAC2_MIX_RESET,
    [AD1843_CLOCK_SELECT_INDEX] = AD1843_CLOCK_SELECT_RESET,
    [AD1843_CLOCK1_MODE_INDEX] = AD1843_CLOCK1_MODE_RESET,
    [AD1843_CLOCK1_HZ_INDEX] = AD1843_CLOCK1_HZ_RESET,
    [AD1843_CLOCK1_PHASE_INDEX] = AD1843_CLOCK1_PHASE_RESET,
    [AD1843_CLOCK2_MODE_INDEX] = AD1843_CLOCK2_MODE_RESET,
    [AD1843_CLOCK2_HZ_INDEX] = AD1843_CLOCK2_HZ_RESET,
    [AD1843_CLOCK2_PHASE_INDEX] = AD1843_CLOCK2_PHASE_RESET,
    [AD1843_CLOCK3_MODE_INDEX] = AD1843_CLOCK3_MODE_RESET,
    [AD1843_CLOCK3_HZ_INDEX] = AD1843_CLOCK3_HZ_RESET,
    [AD1843_CLOCK3_PHASE_INDEX] = AD1843_CLOCK3_PHASE_RESET,
    [AD1843_DIGITAL_FILTER_INDEX] = AD1843_DIGITAL_FILTER_RESET,
    [AD1843_FORMAT_LOCK_INDEX] = AD1843_FORMAT_LOCK_RESET,
    [AD1843_ENABLES_INDEX] = AD1843_ENABLES_RESET,
    [AD1843_POWER_CLOCK_INDEX] = AD1843_POWER_CLOCK_RESET,
};

static const uint16_t codec_mask[32] = {
    0xc00f, 0x030f, 0xffff, 0x9f9f, 0x9f9f, 0x9f9f, 0x9f9f, 0x9f9f,
    0x9ffb, 0xbfbf, 0xbfbf, 0xbfbf, 0xbfbf, 0xbfbf, 0xbfbf, 0x0f0f,
    0xfcff, 0xffff, 0x01ff, 0xfcff, 0xffff, 0x01ff, 0xfcff, 0xffff,
    0x01ff, 0xc3f3, 0xcfff, 0x93d3, 0xffff, 0, 0, 0,
};

static void audio_schedule(MACEAudio *s);
static void audio_skip(MACEAudio *s, int64_t now);
static void codec_domains(MACEAudio *s);
static void codec_write(MACEAudio *s, unsigned reg, uint16_t value);
static void codec_clocks_update(MACEAudio *s, int64_t now);

static double audio_clip(double value)
{
    return MAX(-32768.0, MIN(32767.0, value));
}

static int16_t audio_quantize(double value)
{
    double rounded, fraction;
    int32_t integral;

    value = audio_clip(value);
    rounded = floor(value);
    fraction = value - rounded;
    integral = rounded;
    if (fraction > 0.5 || (fraction == 0.5 && (integral & 1))) {
        integral++;
    }
    return integral;
}

/* G.711 law conversion uses the standard piecewise companding intervals. */
static int16_t codec_decode(uint16_t slot, unsigned format)
{
    unsigned code = slot >> 8;
    int sample, segment;

    switch (format) {
    case 0:
        return ((int)code - 128) * 256;
    case 1:
        return (int16_t)slot;
    case 2:
        code = ~code & 0xff;
        sample = ((code & 15) * 8 + 132) << ((code >> 4) & 7);
        sample -= 132;
        return code & 128 ? -sample : sample;
    default:
        code ^= 0x55;
        segment = (code >> 4) & 7;
        sample = (code & 15) * 16 + (segment ? 264 : 8);
        if (segment > 1) {
            sample <<= segment - 1;
        }
        return code & 128 ? sample : -sample;
    }
}

static unsigned codec_law_character(unsigned format, unsigned interval,
                                     bool negative)
{
    unsigned code = format == 2 ? 255 - interval : (128 + interval) ^ 0x55;

    return negative ? code ^ 128 : code;
}

static uint16_t codec_encode(int16_t sample, unsigned format)
{
    bool negative = sample < 0;
    unsigned magnitude = negative ? -(int32_t)sample : sample;
    unsigned interval = 0, lower = 0;
    unsigned width = format == 2 ? 4 : 16;
    unsigned count = format == 2 ? 1 : 32;
    unsigned code;
    bool exact = false;

    if (format == 0) {
        return ((sample + 32768) >> 8) << 8;
    }
    if (format == 1) {
        return (uint16_t)sample;
    }
    /* Compare exact PCM16 magnitudes with the scaled G.711 decisions. */
    while (interval < 128) {
        unsigned upper = lower + count * width;

        if (magnitude < upper) {
            unsigned offset = (magnitude - lower) / width;

            interval += offset;
            exact = interval && magnitude == lower + offset * width;
            break;
        }
        lower = upper;
        interval += count;
        width *= 2;
        count = format == 2 && interval == 1 ? 15 : 16;
    }
    interval = MIN(interval, 127);
    code = codec_law_character(format, interval, negative);
    if (exact) {
        unsigned previous = codec_law_character(format, interval - 1, negative);
        int current_distance = abs(sample - codec_decode(code << 8, format));
        int previous_distance = abs(sample -
                                    codec_decode(previous << 8, format));

        /* Preserve the selected equipment rule only at shared decisions. */
        if (previous_distance < current_distance ||
            (previous_distance == current_distance && previous < code)) {
            code = previous;
        }
    }
    return code << 8;
}

static unsigned codec_selector(const uint16_t *reg, unsigned converter)
{
    return (reg[15] >> (converter < 2 ? converter * 2 :
                       8 + (converter - 2) * 2)) & 3;
}

static uint64_t codec_rate(const uint16_t *reg, unsigned converter)
{
    unsigned selector = codec_selector(reg, converter);
    unsigned mode;

    if (!selector) {
        return FIXED_RATE;
    }
    mode = reg[16 + 3 * (selector - 1)];
    if (!(reg[28] & (1 << (10 + selector))) || (mode & 0x8000)) {
        return 0;
    }
    return (uint64_t)reg[17 + 3 * (selector - 1)] *
           (mode & 0x800 ? 8 : RATE_SCALE);
}

static bool codec_enabled(const uint16_t *reg, unsigned converter)
{
    return reg[27] & (1 << (converter < 2 ? converter : converter + 6));
}

static bool codec_configuration_valid(const uint16_t *reg)
{
    unsigned enabled = reg[27];
    unsigned adc = enabled & 3;
    unsigned dac = (enabled >> 8) & 3;
    bool enhanced = reg[25] & 0x8000;
    uint64_t rate[4];
    uint64_t sdfs = (reg[26] & 0x80 ? 16384000ULL : 12288000ULL) *
                    RATE_SCALE / (reg[26] & 0x40 ? 256 : 512);

    if ((reg[26] & 0x10) && adc && adc != 3) {
        return false;
    }
    if (enhanced && (dac & 2)) {
        return false;
    }
    for (unsigned i = 0; i < 4; i++) {
        unsigned filter = i < 2 ? i : i + 6;

        rate[i] = codec_rate(reg, i);
        if (!codec_enabled(reg, i)) {
            continue;
        }
        if (!rate[i] || rate[i] < 4000 * RATE_SCALE ||
            rate[i] > 54000 * RATE_SCALE ||
            (rate[i] > 49000 * RATE_SCALE &&
             (!(enabled & 0x8000) || (dac == 3 && adc)))) {
            return false;
        }
        if (!enhanced && (reg[25] & (1 << filter)) &&
            rate[i] > 24000 * RATE_SCALE) {
            return false;
        }
        if (i < 2 && ((reg[25] >> (4 + 2 * i)) & 3) == 1) {
            return false;
        }
        if (i >= 2) {
            uint16_t mix = reg[13 + i - 2];

            for (unsigned side = 0; side < 2; side++) {
                unsigned byte = (mix >> (side ? 0 : 8)) & 255;

                if (!(byte & 128) && (byte & 63) != 63 &&
                    (codec_selector(reg, side) != codec_selector(reg, i) ||
                     codec_rate(reg, side) != rate[i] || sdfs < rate[i])) {
                    return false;
                }
            }
        }
    }
    return !(reg[26] & 0x10) || !adc || rate[0] == rate[1];
}

static uint16_t audio_depth(MACEAudioChannel *c)
{
    return (c->write - c->read) & AUDIO_POINTER;
}

static bool audio_threshold(MACEAudioChannel *c, unsigned channel)
{
    unsigned blocks = audio_depth(c) >> 5;
    unsigned mode = (c->control >>
                     R_MACE_AUDIO_CHANNEL_CONTROL_THRESHOLD_SHIFT) &
                    (R_MACE_AUDIO_CHANNEL_CONTROL_THRESHOLD_MASK >>
                     R_MACE_AUDIO_CHANNEL_CONTROL_THRESHOLD_SHIFT);

    if (c->control & AUDIO_RESET) {
        return false;
    }
    switch (mode) {
    case MACE_AUDIO_CHANNEL_CONTROL_THRESHOLD_DEPTH_QUARTER:
    case MACE_AUDIO_CHANNEL_CONTROL_THRESHOLD_DEPTH_HALF:
    case MACE_AUDIO_CHANNEL_CONTROL_THRESHOLD_DEPTH_THREE_QUARTER:
        return channel ? blocks < mode * 32 : blocks >= mode * 32;
    case MACE_AUDIO_CHANNEL_CONTROL_THRESHOLD_EMPTY:
        return blocks == 0;
    case MACE_AUDIO_CHANNEL_CONTROL_THRESHOLD_NOT_EMPTY:
        return blocks != 0;
    case MACE_AUDIO_CHANNEL_CONTROL_THRESHOLD_FULL:
        return blocks == 127;
    case MACE_AUDIO_CHANNEL_CONTROL_THRESHOLD_NOT_FULL:
        return blocks != 127;
    default:
        return false;
    }
}

static void audio_update_irq(MACEAudio *s)
{
    uint32_t status = (!!(s->response & s->mask)) |
                      (!!(s->control & AUDIO_VOLUME_EDGES) << 1);

    for (unsigned i = 0; i < 3; i++) {
        MACEAudioChannel *c = &s->channel[i];

        status |= audio_threshold(c, i) << (2 + i * 2);
        /* Bit 3 is the input FIFO overflowing, which is not modelled. */
        if (i && !(c->control & AUDIO_RESET)) {
            status |= c->fault ? 1U << (3 + i * 2) : 0;
        }
    }
    s->update_irq(s->opaque, status);
}

static void audio_stamp(MACEAudio *s, unsigned channel)
{
    MACEAudioChannel *c = &s->channel[channel];

    if (!(c->control & AUDIO_RESET)) {
        c->msc++;
        c->ust = s->get_ust(s->opaque, s->next_serial);
        s->stamp_ns[channel] = s->next_serial;
    }
}

static bool audio_dma(MACEAudio *s, unsigned channel, bool write)
{
    MACEAudioChannel *c = &s->channel[channel];
    hwaddr addr = (*s->ring_base & 0xffff8000U) | (channel << 12) |
                  (write ? c->write : c->read);
    hwaddr translated, length = 32;
    MemoryRegion *mr;
    MemTxResult result;
    uint8_t mace_id = channel ? SGI_CRIME_MACE_AUDIO_OUT1 + channel - 1 :
                                SGI_CRIME_MACE_AUDIO_IN;

    /* The serial rings' legacy policy: the PROM's ring base is a RAM offset. */
    if (addr < 0x40000000 && s->ring_offsets && *s->ring_offsets) {
        addr += 0x40000000;
    }
    RCU_READ_LOCK_GUARD();
    mr = address_space_translate(s->as, addr, &translated, &length, write,
                                  MEMTXATTRS_UNSPECIFIED);
    if (length < 32 || !memory_region_is_ram(mr) ||
        memory_region_is_rom(mr) ||
        !address_space_access_valid(s->as, addr, 32, write,
                                     MEMTXATTRS_UNSPECIFIED)) {
        hwaddr failed = length < 32 && memory_region_is_ram(mr) ?
                         addr + length : addr;
        hwaddr failed_length = 1;
        uint8_t ignored = 0;
        MemoryRegion *failed_mr = address_space_translate(
            s->as, failed, &translated, &failed_length, write,
            MEMTXATTRS_UNSPECIFIED);

        /*
         * This bus contains only RAM and its decoder's error responders.
         * Reach the failing responder without publishing a partial RAM block.
         */
        if (!memory_region_is_ram(failed_mr)) {
            result = write ?
                dma_memory_write(s->as, failed, &ignored, 1,
                                 MEMTXATTRS_UNSPECIFIED) :
                dma_memory_read(s->as, failed, &ignored, 1,
                                MEMTXATTRS_UNSPECIFIED);
            sgi_crime_mace_dma_result(result, mace_id);
        }
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-mace-audio: inaccessible channel %u DMA at 0x%"
                      HWADDR_PRIx "\n", channel, addr);
        c->fault = 2;
        return false;
    }
    result = write ? dma_memory_write(s->as, addr, c->data, 32,
                                      MEMTXATTRS_UNSPECIFIED) :
                     dma_memory_read(s->as, addr, c->data, 32,
                                     MEMTXATTRS_UNSPECIFIED);
    if (result != MEMTX_OK) {
        sgi_crime_mace_dma_result(result, mace_id);
        c->fault = 2;
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-mace-audio: channel %u memory transaction failed\n",
                      channel);
        return false;
    }
    if (write) {
        c->write = (c->write + 32) & AUDIO_POINTER;
        c->count = 0;
    } else {
        c->read = (c->read + 32) & AUDIO_POINTER;
        c->count = 4;
        c->cursor = 0;
    }
    return true;
}

static void audio_capture_drain(MACEAudio *s)
{
    MACEAudioChannel *c = &s->channel[0];

    if ((c->control & (AUDIO_RESET | AUDIO_ENABLE)) == AUDIO_ENABLE &&
        !c->fault && c->count == 4 && audio_depth(c) != AUDIO_POINTER) {
        audio_dma(s, 0, true);
    }
}

static uint16_t audio_playback_slot(uint32_t raw)
{
    unsigned extension = raw >> 24;

    if (extension != ((raw & 0x80000000U) ? 255 : 0)) {
        return 0xffff;
    }
    return (raw >> 8) & 0xffff;
}

static bool audio_playback(MACEAudio *s, unsigned channel, uint16_t *slot)
{
    MACEAudioChannel *c = &s->channel[channel];

    slot[0] = slot[1] = 0;
    if ((c->control & (AUDIO_RESET | AUDIO_ENABLE)) != AUDIO_ENABLE ||
        c->fault) {
        return false;
    }
    if (!c->count && audio_depth(c) && !audio_dma(s, channel, false)) {
        return false;
    }
    if (!c->count) {
        return false;
    }
    slot[0] = audio_playback_slot(ldl_be_p(c->data + c->cursor * 8));
    slot[1] = audio_playback_slot(ldl_be_p(c->data + c->cursor * 8 + 4));
    c->cursor++;
    c->count--;
    return true;
}

static void audio_capture(MACEAudio *s, uint16_t left, uint16_t right)
{
    MACEAudioChannel *c = &s->channel[0];
    uint32_t lanes[2] = {
        ((uint32_t)(int32_t)(int16_t)left << 8) | 255,
        ((uint32_t)(int32_t)(int16_t)right << 8) | 255,
    };

    audio_stamp(s, 0);
    if ((c->control & (AUDIO_RESET | AUDIO_ENABLE)) != AUDIO_ENABLE ||
        c->fault) {
        return;
    }
    audio_capture_drain(s);
    if (c->fault) {
        return;
    }
    /* The ring is full: the pair is lost and DMA goes on. */
    if (c->count == 4) {
        return;
    }
    stl_be_p(c->data + c->count * 8, lanes[0]);
    stl_be_p(c->data + c->count * 8 + 4, lanes[1]);
    c->count++;
    audio_capture_drain(s);
    /* Once per full ring: the pairs after this one are dropped untraced. */
    if (c->count == 4 && !c->fault) {
        trace_mace_audio_capture_full(s->next_serial, c->write, c->msc);
    }
}

/* Gains take few values and pow() ran on every codec event; fill once. */
static double gain_attenuation[2][64];
static double gain_adc[32];

static void *gain_tables_fill(void *unused)
{
    for (unsigned code = 0; code < 64; code++) {
        gain_attenuation[0][code] = pow(10.0, (0.0 - 1.5 * code) / 20.0);
        gain_attenuation[1][code] = pow(10.0, (12.0 - 1.5 * code) / 20.0);
    }
    for (unsigned i = 0; i < 32; i++) {
        gain_adc[i] = pow(10.0, (1.5 * (i & 15) + (i & 16 ? 20 : 0)) / 20.0);
    }
    return NULL;
}

static double codec_gain(uint16_t reg, unsigned side, unsigned bits,
                          double initial, bool mix)
{
    unsigned value = (reg >> (side ? 0 : 8)) & 255;
    unsigned code = value & ((1 << bits) - 1);

    if ((value & 128) || (mix && code == 63)) {
        return 0;
    }
    g_assert(initial == 0 || initial == 12);
    return gain_attenuation[initial == 12][code];
}

static double converter_interpolate(MACEAudioConverter *c, unsigned side,
                                     int64_t now)
{
    double fraction;

    if (!c->rate || !c->sample_time) {
        return 0;
    }
    fraction = (double)(now - c->sample_time) * c->rate /
               (1000000000.0 * RATE_SCALE);
    fraction = MIN(1.0, MAX(0.0, fraction));
    return c->previous[side] +
           (c->sample[side] - c->previous[side]) * fraction;
}

static double converter_output(MACEAudioConverter *c, unsigned side,
                                int64_t now)
{
    double fraction;

    if (!c->rate || !c->output_time) {
        return 0;
    }
    fraction = (double)(now - c->output_time) * c->rate /
               (1000000000.0 * RATE_SCALE);
    fraction = MIN(1.0, MAX(0.0, fraction));
    return c->output_previous[side] +
           (c->output[side] - c->output_previous[side]) * fraction;
}

/* Linear blend between the last two 48 kHz host frames, as for a converter. */
static double host_input_at(MACEAudio *s, unsigned side, int64_t now)
{
    double fraction = (double)(now - s->host_time) * 48000 / 1000000000.0;

    fraction = MIN(1.0, MAX(0.0, fraction));
    return s->host_previous[side] +
           (s->host_input[side] - s->host_previous[side]) * fraction;
}

/* The host is plugged into the jacks: line in, microphone, camera mic. */
static double codec_node(MACEAudio *s, unsigned node, unsigned side,
                         int64_t now)
{
    double value = s->input[node][side];

    if (node == MACE_AUDIO_AUX1 || node == MACE_AUDIO_MIC ||
        node == MACE_AUDIO_LINE) {
        value += host_input_at(s, side, now);
    }
    return value;
}

static void codec_analog(MACEAudio *s, int64_t now)
{
    bool analog = s->power_state == POWER_ON && (s->reg[27] & 128);
    bool mixer = analog && (s->reg[27] & 16);
    bool all_mute = s->reg[8] & 128;

    for (unsigned side = 0; side < 2; side++) {
        double dac[2];
        double sum = 0;

        for (unsigned d = 0; d < 2; d++) {
            MACEAudioConverter *c = &s->converter[2 + d];

            dac[d] = analog && c->active ?
                     converter_output(c, side, now) : 0;
        }
        if (mixer) {
            if (!all_mute) {
                for (unsigned node = 0; node < 4; node++) {
                    sum += codec_node(s, MACE_AUDIO_AUX1 + node, side, now) *
                           codec_gain(s->reg[4 + node], side, 5, 12, false);
                }
                if ((s->reg[27] & 0x1000) && codec_enabled(s->reg, 3)) {
                    sum += dac[1] *
                           codec_gain(s->reg[3], side, 5, 12, false);
                }
            }
            sum += codec_node(s, MACE_AUDIO_MONO, side, now) *
                   codec_gain(s->reg[8], 0, 5, 12, false);
            if (!(s->reg[8] & 8)) {
                sum += s->input[MACE_AUDIO_SUM][side];
            }
        }
        s->line[0][side] = audio_clip(sum + dac[0] *
            codec_gain(s->converter[2].applied_gain, side, 6, 12, false));
        s->line[1][side] = audio_clip(dac[1] *
            codec_gain(s->converter[3].applied_gain, side, 6, 12, false));
        s->headphone[side] = analog && (s->reg[27] & 64) &&
                             !(s->reg[8] & 32) ?
                             s->line[0][side] *
                             (s->reg[8] & 16 ? 1.0 : 0.5) : 0;
    }
    s->mono = !(s->reg[8] & 64) ?
              (s->line[0][0] + s->line[0][1]) * 0.5 : 0;
    if (!mixer) {
        s->mono = s->pdmnft ? (codec_node(s, MACE_AUDIO_MONO, 0, now) +
                              codec_node(s, MACE_AUDIO_MONO, 1, now)) * 0.5 : 0;
    }
}

static void codec_peak(MACEAudio *s, unsigned side, double value)
{
    double amplitude = fabs(value);
    unsigned peak = amplitude > 36765 ? 3 : amplitude > 32767 ? 2 :
                    amplitude >= 29204 ? 1 : 0;
    unsigned shift = side * 2;

    s->reg[1] = (s->reg[1] & ~(3 << shift)) |
                (MAX((s->reg[1] >> shift) & 3, peak) << shift);
}

static void codec_convert(MACEAudio *s, unsigned index, int64_t now)
{
    MACEAudioConverter *c = &s->converter[index];
    double sample[2] = { 0, 0 };

    if (index < 2) {
        unsigned side = index;
        unsigned source = (s->reg[25] >> (4 + side * 2)) & 3;
        unsigned analog = (s->reg[2] >> (side ? 5 : 13)) & 7;
        unsigned byte = s->reg[2] >> (side ? 0 : 8);
        double value;

        /* Before the ADC samples: its sources 6 and 7 are the line outputs. */
        codec_analog(s, now);
        if (source >= 2) {
            value = codec_enabled(s->reg, source) &&
                    s->converter[source].active ?
                    converter_interpolate(&s->converter[source], side, now) : 0;
        } else {
            switch (analog) {
            case 0:
                value = codec_node(s, MACE_AUDIO_LINE, side, now) -
                        (s->reg[28] & (1 << side) ?
                         s->line_negative[side] : 0);
                break;
            case 1:
                value = codec_node(s, MACE_AUDIO_MIC, side, now);
                break;
            case 2:
            case 3:
            case 4:
                value = codec_node(s, analog - 1, side, now);
                break;
            case 5:
                value = codec_node(s, MACE_AUDIO_MONO, side, now);
                break;
            default:
                value = s->line[analog - 6][side];
                break;
            }
            value *= gain_adc[(byte & 15) | (analog == 1 ? byte & 16 : 0)];
        }
        codec_peak(s, side, value);
        sample[side] = audio_clip(value);
        if (c->count < 4) {
            unsigned tail = (c->head + c->count) & 3;

            c->fifo[tail] = codec_encode(audio_quantize(value),
                                        (s->reg[26] >> (side * 2)) & 3);
            c->count++;
        } else {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "sgi-mace-audio: ADC serial FIFO overflow\n");
        }
    } else {
        unsigned dac = index - 2;

        if (c->count) {
            sample[0] = c->fifo[c->head * 2];
            sample[1] = c->fifo[c->head * 2 + 1];
            c->head = (c->head + 1) & 3;
            c->count--;
        } else {
            s->reg[1] |= 1 << (8 + dac);
        }
        for (unsigned side = 0; side < 2; side++) {
            MACEAudioConverter *adc = &s->converter[side];
            double input = adc->sample_time == now ? adc->previous[side] :
                                                   adc->sample[side];

            sample[side] += input *
                           codec_gain(s->reg[13 + dac], side, 6, 0, true);
            sample[side] = audio_clip(sample[side]) *
                           codec_gain(s->reg[11 + dac], side, 6, 0, false);
        }
    }
    c->previous[0] = c->sample[0];
    c->previous[1] = c->sample[1];
    memcpy(c->sample, sample, sizeof(sample));
    c->sample_time = now;
    c->converted++;
    if (index >= 2) {
        double output[2];

        for (unsigned side = 0; side < 2; side++) {
            output[side] = sample[side];
            if (s->reg[25] & 0x4000) {
                output[side] = 0;
                for (unsigned d = 2; d < 4; d++) {
                    if (codec_enabled(s->reg, d) && s->converter[d].active) {
                        output[side] += converter_interpolate(&s->converter[d],
                                                              side, now);
                    }
                }
                output[side] = audio_clip(output[side]);
            }
        }
        if (c->gain_wait) {
            bool crossing = false;

            for (unsigned side = 0; side < 2; side++) {
                crossing |= (output[side] <= 0 && c->output[side] >= 0) ||
                            (output[side] >= 0 && c->output[side] <= 0);
            }
            if (crossing || !--c->gain_wait) {
                c->applied_gain = c->pending_gain;
                c->gain_wait = 0;
            }
        }
        c->output_previous[0] = c->output[0];
        c->output_previous[1] = c->output[1];
        memcpy(c->output, output, sizeof(output));
        c->output_time = now;
        /* Only a DAC moves what the analog graph reads. */
        codec_analog(s, now);
    }
}

static void audio_host_input(MACEAudio *s, int64_t now)
{
    memcpy(s->host_previous, s->host_input, sizeof(s->host_input));
    s->host_time = now;
    if (!s->host_in_primed && s->host_in_count >= HOST_IN_PRIME) {
        s->host_in_primed = true;
    }
    if (s->host_in_primed && s->host_in_count) {
        s->host_input[0] = s->host_in[s->host_in_head * 2];
        s->host_input[1] = s->host_in[s->host_in_head * 2 + 1];
        s->host_in_head = (s->host_in_head + 1) % MACE_AUDIO_HOST_IN_FRAMES;
        s->host_in_count--;
    } else {
        /* Source ended or stalled: silence until the queue refills. */
        s->host_in_primed = false;
        s->host_input[0] = s->host_input[1] = 0;
    }
}

/*
 * What a listener hears: DAC1 unless speaker and headphones are both muted,
 * plus DAC2's jack. In DAC mix mode each output already carries the sum.
 */
static int16_t audio_heard(MACEAudio *s, unsigned side)
{
    bool muted = (s->reg[8] & R_AD1843_MONO_CONTROL_MNOM_MASK) &&
                 (s->reg[8] & R_AD1843_MONO_CONTROL_HPOM_MASK);

    if (s->reg[25] & R_AD1843_DIGITAL_FILTER_DAMIX_MASK) {
        muted |= s->reg[9] & (side ? R_AD1843_DAC1_OUTPUT_RDA1GM_MASK :
                                     R_AD1843_DAC1_OUTPUT_LDA1GM_MASK);
        return audio_quantize(s->line[muted][side]);
    }
    return audio_quantize((muted ? 0 : s->line[0][side]) + s->line[1][side]);
}

/* Give the backend queued frames, up to what it asks for and takes. */
static void audio_write_host(MACEAudio *s, int available)
{
    while (available >= 4 && s->host_count) {
        size_t pairs = MIN(s->host_count,
                            ARRAY_SIZE(s->host_output) / 2 - s->host_head);
        size_t accepted;

        pairs = MIN(pairs, available / 4);
        accepted = audio_be_write(s->backend, s->voice_out,
                                  &s->host_output[2 * s->host_head],
                                  pairs * 4) / 4;
        s->host_head = (s->host_head + accepted) %
                       (ARRAY_SIZE(s->host_output) / 2);
        s->host_count -= accepted;
        available -= accepted * 4;
        if (!accepted) {
            break;
        }
    }
}

static void audio_host_sample(MACEAudio *s, int64_t now)
{
    uint64_t period = 1000000000ULL + s->host_fraction;

    audio_host_input(s, now);
    codec_analog(s, now);
    if (s->voice_out) {
        /* A late catch-up can outrun the queue before the backend asks. */
        if (s->host_count == ARRAY_SIZE(s->host_output) / 2 && !s->in_lap) {
            audio_write_host(s, sizeof(s->host_output));
        }
        if (s->host_count < ARRAY_SIZE(s->host_output) / 2) {
            unsigned tail = (s->host_head + s->host_count) %
                            (ARRAY_SIZE(s->host_output) / 2);

            for (unsigned side = 0; side < 2; side++) {
                s->host_output[tail * 2 + side] = audio_heard(s, side);
            }
            s->host_count++;
        }
    }
    s->next_host = now + period / 48000;
    s->host_fraction = period % 48000;
}

static void codec_converters_update(MACEAudio *s)
{
    for (unsigned i = 0; i < 4; i++) {
        MACEAudioConverter *c = &s->converter[i];
        bool enabled = s->power_state == POWER_ON &&
                       codec_enabled(s->reg, i);
        uint64_t rate = codec_rate(s->reg, i);

        if (!enabled) {
            c->active = false;
            c->edges = 0;
            c->count = 0;
            c->head = 0;
            c->requested = false;
            c->sample[0] = c->sample[1] = 0;
            c->previous[0] = c->previous[1] = 0;
            c->output[0] = c->output[1] = 0;
            c->output_previous[0] = c->output_previous[1] = 0;
            if (i < 2) {
                s->reg[1] &= ~(3 << (i * 2));
            } else {
                s->reg[1] &= ~(1 << (i + 6));
            }
        } else if (!c->active) {
            if (!c->edges) {
                c->edges = 6;
            }
        }
        c->rate = rate;
    }
}

static int64_t codec_work_deadline(MACEAudio *s, uint64_t index)
{
    uint64_t ns = muldiv64(index, 1000000000, 3072000);
    uint64_t residue = ((index % 3072000) * 1000000000ULL) % 3072000;

    return s->reference_ready + ns + !!residue;
}

static void codec_work_start(MACEAudio *s, MACEAudioClock *c, int64_t now)
{
    if (!c->rate || !(c->phase & 255)) {
        c->phase_next = NEVER;
        return;
    }
    c->work_index = muldiv64(now - s->reference_ready, 3072000,
                             1000000000) + 1;
    c->phase_next = codec_work_deadline(s, c->work_index);
}

static void codec_clock_advance(MACEAudioClock *c, int64_t now)
{
    c->progress += (now - c->time) * (int64_t)c->rate * 3;
    c->time = now;
}

static void codec_clock_schedule(MACEAudioClock *c, int64_t now)
{
    if (!c->rate) {
        c->next = NEVER;
        return;
    }
    c->next = now + DIV_ROUND_UP(CYCLE - c->progress, c->rate * 3);
}

static void codec_clock_edge(MACEAudio *s, unsigned clock, int64_t now)
{
    for (unsigned i = 0; i < 4; i++) {
        unsigned selector = codec_selector(s->reg, i);
        unsigned selected = selector ? selector - 1 : 3;

        if (s->converter[i].active && selected == clock) {
            codec_convert(s, i, now);
        }
    }
}

static void codec_clocks_update(MACEAudio *s, int64_t now)
{
    for (unsigned g = 0; g < 3; g++) {
        MACEAudioClock *c = &s->clock[g];
        bool enabled = s->reg[28] & (1 << (11 + g));
        bool internal = !(s->reg[16 + g * 3] & 0x8000);
        uint64_t rate = enabled && internal ?
                        (uint64_t)s->reg[17 + g * 3] *
                        (s->reg[16 + g * 3] & 0x800 ? 8 : RATE_SCALE) : 0;

        if (c->rate == rate) {
            continue;
        }
        if (c->rate) {
            codec_clock_advance(c, now);
        } else {
            c->time = now;
            c->progress = 0;
        }
        c->rate = rate;
        codec_clock_schedule(c, now);
        if (!enabled) {
            c->phase = c->phase_latch = 0;
        }
        if (!c->rate) {
            c->phase_next = NEVER;
        } else if (c->phase_next == NEVER) {
            codec_work_start(s, c, now);
        }
    }
}

bool mace_audio_frequency(MACEAudio *s, unsigned generator, bool bit,
                          uint64_t *numerator, uint64_t *denominator)
{
    static const unsigned bit_basis[] = {
        2400, 4800, 7200, 9600, 12000, 14400,
        16800, 19200, 21600, 24000, 26400, 28800,
    };
    /* Conversion bases use sevenths of Hz for the 8/7 table entries. */
    static const unsigned conversion_basis[] = {
        50400, 58800, 63000, 67200, 78400, 84000,
        89600, 57600, 72000, 76800, 96000,
    };
    uint16_t mode = s->reg[16 + 3 * generator];
    uint64_t frequency = (uint64_t)s->reg[17 + 3 * generator] *
                         (mode & 0x800 ? 8 : RATE_SCALE);
    unsigned low = mode & 15;
    unsigned high = (mode >> 4) & 15;

    if (mode & 0x8000) {
        return false;
    }
    if (!bit) {
        *numerator = frequency * (mode & 0x400 ? 128 : 1);
        *denominator = RATE_SCALE;
    } else if (low == 15 && high == 15) {
        *numerator = 128 * frequency + (mode & 0x1000 ? 1400 : 0);
        *denominator = RATE_SCALE;
    } else if (low < ARRAY_SIZE(bit_basis) &&
               high < ARRAY_SIZE(conversion_basis)) {
        *numerator = bit_basis[low] * frequency;
        *denominator = conversion_basis[high];
        if (mode & 0x1000) {
            *numerator += 200 * *denominator;
        }
    } else {
        return false;
    }
    return true;
}

static void codec_domains(MACEAudio *s)
{
    bool down = s->reg[0] & 0x4000;
    bool analog = !down && (s->reg[27] & 128);
    bool mixer = analog && (s->reg[27] & 16);

    if (down) {
        for (unsigned i = 1; i <= 15; i++) {
            s->reg[i] = codec_reset[i];
        }
        s->reg[25] = codec_reset[25];
        s->reg[27] = codec_reset[27];
    }
    if (!analog || (s->reg[27] & 0x1200) != 0x1200) {
        s->reg[3] = codec_reset[3];
    }
    if (!mixer) {
        for (unsigned i = 4; i <= 7; i++) {
            s->reg[i] = codec_reset[i];
        }
        s->reg[8] = (s->reg[8] & 255) | (codec_reset[8] & 0xff00);
    }
    for (unsigned d = 0; d < 2; d++) {
        MACEAudioConverter *c = &s->converter[2 + d];

        if (!analog || !codec_enabled(s->reg, d + 2)) {
            s->reg[9 + d] = codec_reset[9 + d];
            c->applied_gain = c->pending_gain = codec_reset[9 + d];
            c->gain_wait = 0;
        }
    }
    for (unsigned g = 0; g < 3; g++) {
        if (!(s->reg[28] & (1 << (11 + g)))) {
            s->clock[g].phase = 0;
            s->clock[g].phase_latch = 0;
            s->reg[18 + 3 * g] = 0;
        }
    }
}

static uint16_t codec_read(MACEAudio *s, unsigned reg, bool phase_latch)
{
    uint16_t value;

    if (reg == 18 || reg == 21 || reg == 24) {
        MACEAudioClock *c = &s->clock[(reg - 18) / 3];

        return phase_latch ? c->phase_latch : c->phase;
    }
    value = s->reg[reg];
    if (reg == 1) {
        s->reg[1] = 0;
    }
    return value;
}

static void codec_power_start(MACEAudio *s, int64_t now)
{
    s->power_state = POWER_STARTING;
    s->power_deadline = now + 470000000 +
                        (!s->calibrated || (s->reg[28] & 0x4000) ?
                         4000000 : 0);
    s->reg[0] |= 0x4000;
}

static void codec_write(MACEAudio *s, unsigned reg, uint16_t value)
{
    uint16_t candidate[32];
    uint16_t old = s->reg[reg];
    int64_t now = s->next_serial;
    bool down = s->reg[0] & 0x4000;

    if (value & ~codec_mask[reg]) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-mace-audio: register %u reserved data 0x%04x\n",
                      reg, value & ~codec_mask[reg]);
    }
    value &= codec_mask[reg];
    if (!reg || reg >= 29 || (s->control & AUDIO_CODEC_RESET) ||
        s->pwrdwn || s->pwrdwn_pending ||
        (s->reg[0] & 0x8000)) {
        return;
    }
    if (down && !((reg >= 16 && reg <= 24) || reg == 26 || reg == 28)) {
        return;
    }
    if (reg == 1) {
        s->reg[1] = 0;
        return;
    }
    if (reg == 28) {
        if (s->power_state == POWER_STARTING ||
            s->power_state == POWER_STOPPING) {
            value = (value & ~0x8000) | (old & 0x8000);
        }
        if (!s->calibrated) {
            value |= 0x4000;
        }
    }
    memcpy(candidate, s->reg, sizeof(candidate));
    candidate[reg] = value;
    if ((reg == 25 &&
         (((old ^ value) & 0x8000 && (s->reg[27] & 0x303)) ||
          ((old ^ value) & 0x4000 && (s->reg[27] & 0x300)) ||
          ((old ^ value) & s->reg[27] & 0x303))) ||
        (reg == 26 && !(old & 16) && (value & 16) &&
         (s->reg[27] & 3)) ||
        !codec_configuration_valid(candidate)) {
        qemu_log_mask(LOG_UNIMP,
                      "sgi-mace-audio: unsupported active codec configuration "
                      "at register %u\n", reg);
        return;
    }
    s->reg[reg] = value;
    if ((reg == 16 || reg == 19 || reg == 22) &&
        (value & ~old & R_AD1843_CLOCK1_MODE_C1REF_MASK)) {
        qemu_log_mask(LOG_UNIMP, "sgi-mace-audio: no signal on SYNC%u\n",
                      (reg - 13) / 3);
    }
    if (reg == 18 || reg == 21 || reg == 24) {
        MACEAudioClock *c = &s->clock[(reg - 18) / 3];

        c->phase = value;
        codec_work_start(s, c, now);
    }
    if (reg == 9 || reg == 10) {
        unsigned d = reg - 9;
        MACEAudioConverter *c = &s->converter[2 + d];

        c->pending_gain = value;
        if (s->reg[8] & (1 << d)) {
            c->applied_gain = value;
            c->gain_wait = 0;
        } else if (old != value) {
            c->gain_wait = 384;
        }
    }
    if (reg == 28 && ((old ^ value) & 0x8000)) {
        if (value & 0x8000) {
            s->power_state = POWER_STOPPING;
            s->power_deadline = now + 5000000;
            s->reg[0] |= 0x4000;
        } else {
            codec_power_start(s, now);
        }
    }
    codec_domains(s);
    codec_clocks_update(s, now);
    codec_converters_update(s);
    if (s->update_ttl) {
        s->update_ttl(s->opaque, (s->reg[28] >> 8) & 3);
    }
}

static void codec_reset_state(MACEAudio *s, int64_t now)
{
    memcpy(s->reg, codec_reset, sizeof(s->reg));
    memset(s->clock, 0, sizeof(s->clock));
    memset(s->converter, 0, sizeof(s->converter));
    memset(s->line, 0, sizeof(s->line));
    memset(s->headphone, 0, sizeof(s->headphone));
    s->mono = 0;
    s->power_state = POWER_DOWN;
    s->power_deadline = NEVER;
    s->init_deadline = NEVER;
    s->calibrated = false;
    s->presence = false;
    s->response_pending = false;
    s->transaction_valid = false;
    s->pending_response = 0;
    s->current_response = 0;
    s->latched_command = 0;
    s->next_serial = NEVER;
    s->next_host = NEVER;
    s->host_fraction = 0;
    s->serial_fraction = 0;
    s->serial_stage = 0;
    s->group = 0;
    s->frames = 0;
    s->sclk = 12288000;
    s->frame_slots = 32;
    s->reset_start = now;
    memset(s->playback_valid, 0, sizeof(s->playback_valid));
    memset(s->capture_valid, 0, sizeof(s->capture_valid));
    for (unsigned i = 0; i < 4; i++) {
        s->converter[i].rate = FIXED_RATE;
        s->clock[i].next = s->clock[i].phase_next = NEVER;
        s->clock[i].time = now;
        if (i >= 2) {
            s->converter[i].applied_gain = codec_reset[9 + i - 2];
            s->converter[i].pending_gain = codec_reset[9 + i - 2];
        }
    }
    s->host_head = s->host_count = 0;
    s->host_in_head = s->host_in_count = 0;
    s->host_in_primed = false;
    memset(s->host_input, 0, sizeof(s->host_input));
    memset(s->host_previous, 0, sizeof(s->host_previous));
    if (s->update_ttl) {
        s->update_ttl(s->opaque, 0);
    }
}

static void codec_serial_advance(MACEAudio *s, unsigned clocks)
{
    uint64_t time = (uint64_t)clocks * 1000000000 + s->serial_fraction;

    s->next_serial += time / s->sclk;
    s->serial_fraction = time % s->sclk;
}

static void codec_deliver_playback(MACEAudio *s, unsigned dac)
{
    MACEAudioConverter *c = &s->converter[2 + dac];

    if (s->playback_valid[dac] && codec_enabled(s->reg, 2 + dac)) {
        uint16_t slot[2];
        unsigned tail = (c->head + c->count) & 3;
        unsigned format = (s->reg[26] >> (8 + dac * 2)) & 3;

        bool supplied = audio_playback(s, 1 + dac, slot);

        if (c->count < 4) {
            /* No frame is silence, which not every format codes as zero. */
            c->fifo[tail * 2] = supplied ? codec_decode(slot[0], format) : 0;
            c->fifo[tail * 2 + 1] = supplied ? codec_decode(
                s->reg[26] & (1 << (14 + dac)) ? slot[0] : slot[1],
                format) : 0;
            c->count++;
        }
    }
}

static void codec_serial_event(MACEAudio *s)
{
    unsigned reg;

    switch (s->serial_stage) {
    case 0:
        if (!s->group) {
            s->frames++;
            for (unsigned i = 0; i < 4; i++) {
                MACEAudioConverter *c = &s->converter[i];

                if (c->edges && !--c->edges) {
                    c->active = true;
                }
            }
        }
        s->presence = true;
        codec_serial_advance(s, 1);
        break;
    case 1:
        if (!s->group) {
            for (unsigned g = 0; g < 3; g++) {
                s->clock[g].phase_latch = s->clock[g].phase;
            }
        }
        s->latched_command = s->command;
        reg = FIELD_EX32(s->latched_command, MACE_AUDIO_CODEC_CONTROL,
                        CODEC_ADDRESS);
        s->transaction_valid = reg < 32;
        if (!s->transaction_valid) {
            qemu_log_mask(LOG_UNIMP,
                          "sgi-mace-audio: unsupported codec address %u\n",
                          reg);
        } else if (s->latched_command & AUDIO_CODEC_DIRECTION) {
            s->current_response = codec_read(s, reg, true);
        }
        /* Do not overwrite the response still due at this group's slot 1. */
        for (unsigned d = 0; d < 2; d++) {
            MACEAudioConverter *c = &s->converter[2 + d];

            s->playback_valid[d] = c->requested && c->count < 4;
            c->requested = codec_enabled(s->reg, 2 + d) &&
                           c->count + s->playback_valid[d] < 4;
        }
        for (unsigned side = 0; side < 2; side++) {
            MACEAudioConverter *c = &s->converter[side];

            s->capture_valid[side] = c->count != 0;
            if (c->count) {
                s->capture_slot[side] = c->fifo[c->head];
                c->head = (c->head + 1) & 3;
                c->count--;
            }
        }
        codec_serial_advance(s, 16);
        break;
    case 2:
        for (unsigned d = 0; d < 2; d++) {
            if (s->converter[2 + d].requested) {
                audio_stamp(s, 1 + d);
            }
        }
        if (s->response_pending) {
            s->response = s->pending_response;
            s->response_pending = false;
        }
        if (s->transaction_valid &&
            (s->latched_command & AUDIO_CODEC_DIRECTION)) {
            s->pending_response = s->current_response;
            s->response_pending = true;
        }
        codec_serial_advance(s, 16);
        break;
    case 3:
        codec_deliver_playback(s, 0);
        if (s->capture_valid[0] && s->capture_valid[1]) {
            audio_capture(s, s->capture_slot[0], s->capture_slot[1]);
        } else if (s->capture_valid[0] || s->capture_valid[1]) {
            MACEAudioChannel *c = &s->channel[0];

            if ((c->control & (AUDIO_RESET | AUDIO_ENABLE)) == AUDIO_ENABLE &&
                !c->fault) {
                c->fault = 3;
                qemu_log_mask(LOG_UNIMP,
                              "sgi-mace-audio: partial-valid stereo capture\n");
            }
        }
        codec_serial_advance(s, 32);
        break;
    case 4:
        codec_deliver_playback(s, 1);
        codec_serial_advance(s, 32);
        break;
    case 5:
        if (s->transaction_valid &&
            !(s->latched_command & AUDIO_CODEC_DIRECTION)) {
            /* The AD1843 decodes 5 address bits; the field is 7 wide. */
            reg = (s->latched_command >>
                   R_MACE_AUDIO_CODEC_CONTROL_CODEC_ADDRESS_SHIFT) & 31;
            s->pending_response = codec_read(s, reg, false);
            s->response_pending = true;
            codec_write(s, reg, s->latched_command & AUDIO_CODEC_WORD);
        }
        codec_analog(s, s->next_serial);
        if ((s->reg[26] & 128 ? 16384000U : 12288000U) != s->sclk) {
            unsigned rate = s->reg[26] & 128 ? 16384000 : 12288000;

            s->serial_fraction = muldiv64(s->serial_fraction, rate, s->sclk);
            s->sclk = rate;
        }
        codec_serial_advance(s, 159);
        break;
    }
    if (++s->serial_stage == 6) {
        s->serial_stage = 0;
        s->group = s->frame_slots == 32 ? !s->group : 0;
        if (!s->group || (s->reg[26] & 32)) {
            s->frame_slots = s->reg[26] & 64 ? 16 : 32;
            if (s->frame_slots == 16) {
                s->group = 0;
            }
        }
    }
}

static int64_t audio_next(MACEAudio *s)
{
    int64_t next = MIN(s->next_serial,
                       MIN(s->init_deadline, s->power_deadline));

    next = MIN(next, s->next_host);

    for (unsigned g = 0; g < 4; g++) {
        next = MIN(next, MIN(s->clock[g].next, s->clock[g].phase_next));
    }
    return next;
}

/* Whether the next serial event stores a capture block in guest RAM. */
static bool audio_capture_block_due(MACEAudio *s)
{
    MACEAudioChannel *c = &s->channel[0];

    return s->serial_stage == 3 && s->capture_valid[0] &&
           s->capture_valid[1] && c->count == 3 && !c->fault &&
           (c->control & (AUDIO_RESET | AUDIO_ENABLE)) == AUDIO_ENABLE &&
           audio_depth(c) != AUDIO_POINTER;
}

static void audio_replay(MACEAudio *s, int64_t now)
{
    int64_t event;

    while ((event = audio_next(s)) != NEVER && event <= now) {
        if (s->saving && event == s->next_serial &&
            audio_capture_block_due(s)) {
            break;
        }
        if (s->init_deadline == event) {
            s->init_deadline = NEVER;
            s->reg[0] &= ~0x8000;
            s->next_serial = event;
            s->reference_ready = event;
            s->clock[3].time = event;
            s->clock[3].progress = 0;
            s->clock[3].rate = FIXED_RATE;
            codec_clock_schedule(&s->clock[3], event);
            if (s->voice_out || s->voice_in) {
                s->next_host = event;
            }
        }
        if (s->power_deadline == event) {
            s->power_deadline = NEVER;
            if (s->power_state == POWER_STARTING) {
                s->calibrated = true;
                if (s->pwrdwn_pending) {
                    s->power_state = POWER_STOPPING;
                    s->power_deadline = event + 5000000;
                } else {
                    s->power_state = POWER_ON;
                    s->reg[0] &= ~0x4000;
                }
            } else {
                s->power_state = POWER_DOWN;
                if (s->pwrdwn_pending) {
                    codec_reset_state(s, event);
                    s->pwrdwn_pending = false;
                    if (!s->pwrdwn && !(s->control & AUDIO_CODEC_RESET)) {
                        s->init_deadline = event + AUDIO_INIT_NS;
                    }
                }
            }
            codec_domains(s);
            codec_converters_update(s);
        }
        for (unsigned g = 0; g < 4; g++) {
            MACEAudioClock *c = &s->clock[g];

            if (c->next == event) {
                codec_clock_advance(c, event);
                c->progress -= CYCLE;
                codec_clock_edge(s, g, event);
                codec_clock_schedule(c, event);
            }
        }
        for (unsigned g = 0; g < 3; g++) {
            MACEAudioClock *c = &s->clock[g];

            if (c->phase_next == event) {
                codec_clock_advance(c, event);
                c->progress += c->phase & 256 ? -PHASE_UNIT : PHASE_UNIT;
                c->phase = (c->phase & 256) | ((c->phase & 255) - 1);
                if (c->progress >= CYCLE) {
                    c->progress -= CYCLE;
                    codec_clock_edge(s, g, event);
                }
                codec_clock_schedule(c, event);
                c->work_index++;
                c->phase_next = c->phase & 255 ?
                                codec_work_deadline(s, c->work_index) : NEVER;
            }
        }
        if (s->next_serial == event) {
            codec_serial_event(s);
        }
        if (s->next_host == event) {
            audio_host_sample(s, event);
        }
        audio_update_irq(s);
    }
}

void mace_audio_sync(MACEAudio *s)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    audio_skip(s, now);
    audio_replay(s, now);
    audio_schedule(s);
}

/* RAM has been copied by now, so a write here would miss the destination. */
void mace_audio_pre_save(MACEAudio *s)
{
    s->saving = true;
    mace_audio_sync(s);
    s->saving = false;
}

static void audio_timer(void *opaque)
{
    MACEAudio *s = opaque;

    s->wakes++;
    mace_audio_sync(s);
}

/* The codec already holds what this command writes, so it changes nothing. */
static bool audio_command_settled(MACEAudio *s, uint32_t command)
{
    unsigned reg = FIELD_EX32(command, MACE_AUDIO_CODEC_CONTROL,
                              CODEC_ADDRESS) & 31;

    return (command & AUDIO_CODEC_DIRECTION) ||
           s->reg[reg] == (command & AUDIO_CODEC_WORD);
}

/* Whether the channel can move a sample before the guest touches it. */
static bool audio_channel_moves(MACEAudio *s, unsigned i)
{
    MACEAudioChannel *c = &s->channel[i];

    if ((c->control & (AUDIO_RESET | AUDIO_ENABLE)) != AUDIO_ENABLE ||
        c->fault) {
        return false;
    }
    /* A full input ring changes nothing until software moves its pointer. */
    if (!i && c->count == 4 && audio_depth(c) == AUDIO_POINTER) {
        return false;
    }
    /* A command on its way in may yet enable the DAC. */
    return !i || (audio_depth(c) && (codec_enabled(s->reg, 1 + i) ||
                                     !audio_command_settled(s, s->command)));
}

/*
 * Events can only reach an interrupt, DMA or a TTL pin unprompted.
 * Host streams catch the model up from their own callbacks.
 */
static bool audio_observable(MACEAudio *s)
{
    if (s->mask || (s->ttl_wired && s->ttl_wired(s->opaque))) {
        return true;
    }
    /* The test reference times each event, with no callback to lean on. */
    if (s->tick_all && s->next_host != NEVER) {
        return true;
    }
    for (unsigned i = 0; i < 3; i++) {
        if (audio_channel_moves(s, i)) {
            return true;
        }
    }
    return false;
}

#define AUDIO_TIMES 23
#define AUDIO_LAP_MAX_NS 50000000LL

static void audio_times(MACEAudio *s, int64_t *time[AUDIO_TIMES])
{
    unsigned n = 0;

    time[n++] = &s->next_serial;
    time[n++] = &s->next_host;
    time[n++] = &s->host_time;
    for (unsigned i = 0; i < 4; i++) {
        time[n++] = &s->clock[i].time;
        time[n++] = &s->clock[i].next;
        time[n++] = &s->clock[i].phase_next;
        time[n++] = &s->converter[i].sample_time;
        time[n++] = &s->converter[i].output_time;
    }
}

static uint64_t audio_gcd(uint64_t a, uint64_t b)
{
    while (b) {
        uint64_t t = a % b;

        a = b;
        b = t;
    }
    return a;
}

/* Time for slots and clock edges to repeat, times four for the FIFO indexes. */
static int64_t audio_lap(MACEAudio *s)
{
    int64_t lap = 1536 * 1000000000LL / s->sclk;

    if (1536 * 1000000000LL % s->sclk) {
        return 0;
    }
    for (unsigned i = 0; i < 4; i++) {
        uint64_t step = s->clock[i].rate * 3;
        int64_t edges;

        if (!step || s->clock[i].next == NEVER) {
            continue;
        }
        edges = CYCLE / audio_gcd(CYCLE, step);
        edges /= audio_gcd(lap, edges);
        if (edges > AUDIO_LAP_MAX_NS / 4 / lap) {
            return 0;
        }
        lap *= edges;
    }
    if (s->next_host != NEVER) {
        lap *= AUDIO_HOST_PERIOD_NS / audio_gcd(lap, AUDIO_HOST_PERIOD_NS);
    }
    return lap <= AUDIO_LAP_MAX_NS / 4 ? lap * 4 : 0;
}

/* Queued host input frames, from head on, that hold the current input. */
static unsigned audio_level_input(MACEAudio *s, unsigned head, unsigned count)
{
    unsigned n;

    for (n = 0; n < count; n++) {
        const int16_t *frame =
            &s->host_in[(head + n) % MACE_AUDIO_HOST_IN_FRAMES * 2];

        if (frame[0] != s->host_input[0] || frame[1] != s->host_input[1]) {
            break;
        }
    }
    return n;
}

/* The ring repeats its last lap of output, until it is full. */
static void audio_repeat_output(MACEAudio *s, unsigned made, int64_t frames)
{
    unsigned size = ARRAY_SIZE(s->host_output) / 2;

    for (; frames && s->host_count < size; frames--, s->host_count++) {
        unsigned tail = (s->host_head + s->host_count) % size;

        memcpy(&s->host_output[tail * 2],
               &s->host_output[(tail + size - made) % size * 2],
               2 * sizeof(s->host_output[0]));
    }
}

/* Run a lap; if it ends as it began, shifted by the lap, so does the next. */
static bool audio_lap_repeats(MACEAudio *s, int64_t begin, int64_t lap,
                              int64_t limit)
{
    MACEAudio *old, *norm;
    int64_t *was[AUDIO_TIMES], *is[AUDIO_TIMES], *rest[AUDIO_TIMES];
    int64_t laps;
    unsigned made, taken;
    bool same = true;

    s->in_lap = true;
    old = g_memdup2(s, sizeof(*s));
    audio_replay(s, begin + lap - 1);
    made = s->host_count - old->host_count;
    taken = old->host_in_count - s->host_in_count;
    norm = g_memdup2(s, sizeof(*s));
    audio_times(old, was);
    audio_times(s, is);
    audio_times(norm, rest);
    for (unsigned i = 0; i < AUDIO_TIMES; i++) {
        if (*is[i] == *was[i]) {
            continue;
        }
        if (*was[i] == NEVER || *is[i] != *was[i] + lap) {
            same = false;
            break;
        }
        *rest[i] = *was[i];
    }
    norm->frames = old->frames;
    for (unsigned i = 0; i < 4; i++) {
        norm->converter[i].converted = old->converter[i].converted;
    }
    for (unsigned i = 0; i < 3; i++) {
        norm->channel[i].msc = old->channel[i].msc;
        norm->channel[i].ust = old->channel[i].ust;
        norm->stamp_ns[i] = old->stamp_ns[i];
    }
    /* The host rings move on; their contents are dealt with apart. */
    memcpy(norm->host_output, old->host_output, sizeof(s->host_output));
    norm->host_count = old->host_count;
    norm->host_in_head = old->host_in_head;
    norm->host_in_count = old->host_in_count;
    same = same && !memcmp(norm, old, sizeof(*s));
    laps = (limit + 1 - begin - lap) / lap;
    if (same && taken) {
        unsigned level = audio_level_input(old, old->host_in_head,
                                           old->host_in_count);

        same = level >= taken;
        laps = same ? MIN(laps, (level - taken) / taken) : 0;
    }
    if (same) {
        s->skipped += laps;
        /* Fewer frames than the lap's means the ring filled up. */
        if (made == lap / AUDIO_HOST_PERIOD_NS * 3) {
            audio_repeat_output(s, made, laps * made);
        }
        s->host_in_head = (s->host_in_head + laps * taken) %
                          MACE_AUDIO_HOST_IN_FRAMES;
        s->host_in_count -= laps * taken;
        for (unsigned i = 0; i < AUDIO_TIMES; i++) {
            if (*is[i] != *was[i]) {
                *is[i] += laps * lap;
            }
        }
        s->frames += laps * (s->frames - old->frames);
        for (unsigned i = 0; i < 4; i++) {
            s->converter[i].converted += laps * (s->converter[i].converted -
                                                 old->converter[i].converted);
        }
        for (unsigned i = 0; i < 3; i++) {
            s->channel[i].msc += laps * (s->channel[i].msc -
                                         old->channel[i].msc);
            if (s->stamp_ns[i] != old->stamp_ns[i]) {
                s->stamp_ns[i] += laps * lap;
                s->channel[i].ust = s->get_ust(s->opaque, s->stamp_ns[i]);
            }
        }
    }
    s->in_lap = false;
    g_free(old);
    g_free(norm);
    return same;
}

/* The edges of a generator no converter takes change only that generator. */
static bool audio_clock_used(MACEAudio *s, unsigned clock)
{
    for (unsigned i = 0; i < 4; i++) {
        unsigned selector = codec_selector(s->reg, i);

        if ((s->converter[i].active || s->converter[i].edges) &&
            (selector ? selector - 1 : 3) == clock) {
            return true;
        }
    }
    return false;
}

/* Idle events replay exactly: a lap that ends as it began repeats until now. */
static void audio_skip(MACEAudio *s, int64_t now)
{
    /* A command still on its way could select another generator. */
    bool settled = audio_command_settled(s, s->command) &&
                   audio_command_settled(s, s->latched_command);
    int64_t parked[4];

    /* Unused generators stay out of the lap; their edges run afterwards. */
    for (unsigned i = 0; i < 4; i++) {
        parked[i] = s->clock[i].next;
        if (settled && !audio_clock_used(s, i)) {
            s->clock[i].next = NEVER;
        }
    }
    for (unsigned tries = 0; tries < 3 && !s->tick_all &&
         s->next_serial != NEVER && !audio_observable(s) &&
         !qemu_loglevel_mask(LOG_GUEST_ERROR | LOG_UNIMP); tries++) {
        int64_t limit = MIN(now, MIN(s->init_deadline, s->power_deadline) - 1);
        int64_t begin = audio_next(s);
        int64_t lap = audio_lap(s);

        for (unsigned i = 0; i < 4; i++) {
            lap = s->clock[i].phase_next != NEVER ? 0 : lap;
        }
        for (unsigned side = 0; side < 2; side++) {
            lap = s->host_input[side] != s->host_previous[side] ? 0 : lap;
        }
        if (!lap || limit - begin + 1 < 2 * lap ||
            audio_lap_repeats(s, begin, lap, limit)) {
            break;
        }
    }
    for (unsigned i = 0; i < 4; i++) {
        if (s->clock[i].next == NEVER) {
            s->clock[i].next = parked[i];
        }
    }
}

/* Serial pass: 256 SCLK cycles, 15625 ns at the faster SCLK. */
static const uint8_t audio_stage_cycles[6] = { 1, 16, 16, 32, 32, 159 };

/*
 * With only DMA watching, the first visible event is a ring block moving: a
 * staged one runs out in k passes, a capture one fills in 4 - k.
 */
static int64_t audio_visible(MACEAudio *s, int64_t next)
{
    int64_t due = MIN(s->init_deadline, s->power_deadline);

    if (s->tick_all || s->next_serial == NEVER || s->mask ||
        (s->ttl_wired && s->ttl_wired(s->opaque))) {
        return next;
    }
    if (s->next_host != NEVER) {
        due = MIN(due, s->next_host + AUDIO_HOST_BATCH_NS);
    }
    for (unsigned i = 0; i < 3; i++) {
        MACEAudioChannel *c = &s->channel[i];
        unsigned cycles, passes;

        if (!audio_channel_moves(s, i)) {
            continue;
        }
        /* The last capture slot and its DMA share a pass. */
        passes = i ? c->count : c->count < 3 ? 3 - c->count : 0;
        cycles = 256 * passes;
        for (unsigned stage = s->serial_stage; stage != (i ? 2 + i : 3);
             stage = (stage + 1) % 6) {
            cycles += audio_stage_cycles[stage];
        }
        due = MIN(due, s->next_serial + cycles * 1000000000LL / 16384000);
    }
    return due == NEVER ? next : MAX(next, due);
}

/* Unobserved events replay at the next access or a slow tick, never later. */
static void audio_schedule(MACEAudio *s)
{
    int64_t next = audio_next(s);

    if (next == NEVER) {
        timer_del(s->timer);
    } else if (audio_observable(s)) {
        timer_mod(s->timer, audio_visible(s, next));
    } else {
        timer_mod(s->timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                            AUDIO_IDLE_NS);
    }
}

static bool audio_access_valid(hwaddr offset, unsigned size)
{
    if ((size != 4 && size != 8) || (offset & (size - 1))) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "sgi-mace-audio: invalid PIO offset 0x%" HWADDR_PRIx
                      " width %u\n", offset, size);
        return false;
    }
    return true;
}

uint64_t mace_audio_read(MACEAudio *s, hwaddr offset, unsigned size,
                         bool debug)
{
    uint32_t value = 0;
    unsigned reg = (offset & 0x78) / 8;

    /* A debugger sees the stored state: the codec does not run. */
    if (!debug) {
        mace_audio_sync(s);
    }
    if (!audio_access_valid(offset, size)) {
        return 0;
    }
    switch (reg) {
    case R_MACE_AUDIO_CONTROL:
        value = (s->control & AUDIO_CONTROL_STORED) |
                (s->presence << R_MACE_AUDIO_CONTROL_CODEC_PRESENT_SHIFT) |
                ((s->channel[0].write >> 5) <<
                 R_MACE_AUDIO_CONTROL_CAPTURE_WRITE_ALIAS_SHIFT) |
                ((s->channel[1].read >> 5) <<
                 R_MACE_AUDIO_CONTROL_PLAYBACK1_READ_ALIAS_SHIFT) |
                ((s->channel[2].read >> 5) <<
                 R_MACE_AUDIO_CONTROL_PLAYBACK2_READ_ALIAS_SHIFT);
        break;
    case R_MACE_AUDIO_CODEC_CONTROL:
        value = s->command;
        break;
    case R_MACE_AUDIO_CODEC_MASK:
        value = s->mask;
        break;
    case R_MACE_AUDIO_CODEC_READ:
        value = s->response;
        break;
    default: {
        MACEAudioChannel *c = &s->channel[reg / 4 - 1];

        switch (reg & 3) {
        case AUDIO_CH_REG(CONTROL):
            value = c->control;
            break;
        case AUDIO_CH_REG(READ_PTR):
            value = c->read;
            break;
        case AUDIO_CH_REG(WRITE_PTR):
            value = c->write;
            break;
        case AUDIO_CH_REG(DEPTH):
            value = audio_depth(c);
            break;
        }
        break;
    }
    }
    value = size == 4 && !(offset & 4) ? 0 : value;
    trace_mace_audio_read(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), offset, size,
                          value, s->presence);
    return value;
}

void mace_audio_write(MACEAudio *s, hwaddr offset, uint64_t value,
                      unsigned size)
{
    unsigned reg = (offset & 0x78) / 8;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    mace_audio_sync(s);
    trace_mace_audio_write(now, offset, size, value);
    if (!audio_access_valid(offset, size) ||
        (size == 4 && !(offset & 4))) {
        return;
    }
    switch (reg) {
    case R_MACE_AUDIO_CONTROL: {
        bool asserting = value & AUDIO_CODEC_RESET;
        bool old_reset = s->control & AUDIO_CODEC_RESET;

        s->control &= (value & AUDIO_VOLUME_EDGES) | ~AUDIO_VOLUME_EDGES;
        s->control = (s->control & ~(uint32_t)AUDIO_CODEC_RESET) | asserting;
        if (asserting && !old_reset) {
            codec_reset_state(s, now);
            s->pwrdwn_pending = false;
        } else if (!asserting && old_reset && !s->pwrdwn) {
            if (now - s->reset_start >= 100) {
                s->init_deadline = now + AUDIO_INIT_NS;
            } else {
                qemu_log_mask(LOG_GUEST_ERROR,
                              "sgi-mace-audio: codec reset shorter than 100ns\n");
            }
        }
        break;
    }
    case R_MACE_AUDIO_CODEC_CONTROL:
        s->command = value & AUDIO_COMMAND_MASK;
        break;
    case R_MACE_AUDIO_CODEC_MASK:
        s->mask = value & R_MACE_AUDIO_CODEC_MASK_MASK_MASK;
        break;
    case R_MACE_AUDIO_CODEC_READ:
        break;
    default: {
        unsigned channel = reg / 4 - 1;
        MACEAudioChannel *c = &s->channel[channel];

        switch (reg & 3) {
        case AUDIO_CH_REG(CONTROL):
            if (value & AUDIO_RESET) {
                memset(c, 0, sizeof(*c));
                c->control = AUDIO_RESET;
            } else {
                c->control = value & AUDIO_CHANNEL_WRITABLE;
            }
            break;
        case AUDIO_CH_REG(READ_PTR):
        case AUDIO_CH_REG(WRITE_PTR):
            if (!(c->control & AUDIO_RESET) &&
                (!((reg & 3) == (channel ? AUDIO_CH_REG(READ_PTR) :
                                           AUDIO_CH_REG(WRITE_PTR))) ||
                 !(c->control & AUDIO_ENABLE))) {
                if ((reg & 3) == AUDIO_CH_REG(READ_PTR)) {
                    c->read = value & AUDIO_POINTER;
                } else {
                    c->write = value & AUDIO_POINTER;
                }
            }
            break;
        case AUDIO_CH_REG(DEPTH):
            break;
        }
        if (!channel && (reg & 3) != AUDIO_CH_REG(DEPTH)) {
            audio_capture_drain(s);
        }
        break;
    }
    }
    audio_update_irq(s);
    audio_schedule(s);
}

static MemTxResult audio_mmio_read(void *opaque, hwaddr offset, uint64_t *data,
                                   unsigned size, MemTxAttrs attrs)
{
    *data = mace_audio_read(opaque, offset, size,
                            !sgi_crime_guest_access(attrs));
    return MEMTX_OK;
}

static void audio_mmio_write(void *opaque, hwaddr offset, uint64_t value,
                             unsigned size)
{
    mace_audio_write(opaque, offset, value, size);
}

const MemoryRegionOps mace_audio_ops = {
    .read_with_attrs = audio_mmio_read,
    .write = audio_mmio_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 8,
    .valid.unaligned = true,
    .impl.min_access_size = 1,
    .impl.max_access_size = 8,
    .impl.unaligned = true,
};

uint64_t mace_audio_timestamp_read(MACEAudio *s, unsigned channel,
                                   unsigned half, unsigned size, bool debug)
{
    MACEAudioChannel *c = &s->channel[channel];

    /* A debugger sees the stored pair: the codec does not run. */
    if (!debug) {
        mace_audio_sync(s);
    }
    /* MSC in the high word, UST in the low, as the drivers read them. */
    if (size == 8) {
        return ((uint64_t)c->msc << 32) | c->ust;
    }
    return half ? c->ust : c->msc;
}

void mace_audio_timestamp_write(MACEAudio *s, unsigned channel,
                                unsigned half, unsigned size, uint64_t value)
{
    MACEAudioChannel *c = &s->channel[channel];

    mace_audio_sync(s);
    if (size == 8 || !half) {
        c->msc = size == 8 ? value >> 32 : value;
    }
    if (size == 8 || half) {
        c->ust = value;
    }
}

void mace_audio_volume(MACEAudio *s, unsigned button, bool level)
{
    mace_audio_sync(s);
    if (level && !s->volume[button]) {
        s->control |= 1 << (R_MACE_AUDIO_CONTROL_VOLUME_EDGE_23_SHIFT +
                            button);
    }
    s->volume[button] = level;
    audio_update_irq(s);
}

void mace_audio_set_input(MACEAudio *s, unsigned pin, int32_t value)
{
    assert(pin < 16);
    mace_audio_sync(s);
    if (pin < 14) {
        s->input[pin / 2][pin & 1] = value;
    } else {
        s->line_negative[pin & 1] = value;
    }
    codec_analog(s, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
}

void mace_audio_pdmnft(MACEAudio *s, bool level)
{
    mace_audio_sync(s);
    s->pdmnft = level;
    codec_analog(s, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
}

void mace_audio_pwrdwn(MACEAudio *s, bool level)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    mace_audio_sync(s);
    if (level == s->pwrdwn) {
        return;
    }
    s->pwrdwn = level;
    if (level) {
        s->pwrdwn_pending = true;
        if (s->power_state == POWER_ON) {
            s->power_state = POWER_STOPPING;
            s->reg[0] |= 0x4000;
            s->power_deadline = now + 5000000;
            codec_domains(s);
            codec_converters_update(s);
        } else if (s->power_state == POWER_DOWN) {
            codec_reset_state(s, now);
            s->pwrdwn_pending = false;
        }
    } else if (!(s->control & AUDIO_CODEC_RESET) &&
               s->power_state == POWER_DOWN) {
        if (now - s->reset_start >= 100) {
            s->init_deadline = now + AUDIO_INIT_NS;
        } else {
            qemu_log_mask(LOG_GUEST_ERROR,
                          "sgi-mace-audio: PWRDWN shorter than 100ns\n");
        }
    }
    audio_schedule(s);
}

static void audio_output(void *opaque, int available)
{
    MACEAudio *s = opaque;

    mace_audio_sync(s);
    audio_write_host(s, available);
}

static void audio_input(void *opaque, int available)
{
    MACEAudio *s = opaque;
    int16_t scratch[128];

    mace_audio_sync(s);
    while (available >= 4) {
        /* Dropped while the codec is off; a full queue waits in the backend. */
        bool queue = s->next_host != NEVER;
        unsigned tail = (s->host_in_head + s->host_in_count) %
                        MACE_AUDIO_HOST_IN_FRAMES;
        size_t room = queue ? MIN(MACE_AUDIO_HOST_IN_FRAMES - tail,
                                  MACE_AUDIO_HOST_IN_FRAMES -
                                  s->host_in_count) : ARRAY_SIZE(scratch) / 2;
        size_t received = room ? audio_be_read(s->backend, s->voice_in,
                                  queue ? &s->host_in[tail * 2] : scratch,
                                  MIN(available / 4, room) * 4) : 0;

        if (received < 4) {
            break;
        }
        if (queue) {
            s->host_in_count += received / 4;
        }
        available -= received;
    }
}

static void audio_open_voices(MACEAudio *s)
{
    struct audsettings settings = {
        .freq = 48000,
        .nchannels = 2,
        .fmt = AUDIO_FORMAT_S16,
        .big_endian = HOST_BIG_ENDIAN,
    };

    /* A voice on a default "none" driver only keeps the codec awake. */
    if (!s->backend || (s->default_backend &&
                        object_dynamic_cast(OBJECT(s->backend),
                                            "audio-none"))) {
        return;
    }
    s->voice_out = audio_be_open_out(s->backend, s->voice_out,
                                    "MACE audio output", s, audio_output,
                                    &settings);
    s->voice_in = audio_be_open_in(s->backend, s->voice_in,
                                  "MACE host input", s, audio_input, &settings);
    if (s->voice_out) {
        audio_be_set_active_out(s->backend, s->voice_out, true);
    }
    if (s->voice_in) {
        audio_be_set_active_in(s->backend, s->voice_in, true);
    }
}

bool mace_audio_realize(MACEAudio *s, Error **errp)
{
    if (s->backend && !audio_be_check(&s->backend, errp)) {
        return false;
    }
    audio_open_voices(s);
    if (s->update_ttl) {
        s->update_ttl(s->opaque, (s->reg[28] >> 8) & 3);
    }
    return true;
}

void mace_audio_init(MACEAudio *s, AddressSpace *as, uint32_t *ring_base,
                     uint32_t (*get_ust)(void *, int64_t),
                     void (*update_irq)(void *, uint32_t), void *opaque)
{
    static GOnce gains = G_ONCE_INIT;

    g_once(&gains, gain_tables_fill, NULL);
    s->as = as;
    s->ring_base = ring_base;
    s->get_ust = get_ust;
    s->update_irq = update_irq;
    s->opaque = opaque;
    s->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, audio_timer, s);
    mace_audio_reset(s);
}

void mace_audio_reset(MACEAudio *s)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    s->control = 1;
    s->command = MACE_AUDIO_CODEC_CONTROL_RESET;
    s->mask = 0;
    s->response = 0;
    s->pwrdwn = false;
    s->pwrdwn_pending = false;
    memset(s->channel, 0, sizeof(s->channel));
    for (unsigned i = 0; i < 3; i++) {
        s->channel[i].control = AUDIO_RESET;
    }
    codec_reset_state(s, now);
    /* Software tests bit 1 before its first reset pulse; see mace.rst. */
    s->presence = true;
    timer_del(s->timer);
    audio_update_irq(s);
}

void mace_audio_cleanup(MACEAudio *s)
{
    timer_free(s->timer);
    s->timer = NULL;
    if (s->voice_out) {
        audio_be_close_out(s->backend, s->voice_out);
        s->voice_out = NULL;
    }
    if (s->voice_in) {
        audio_be_close_in(s->backend, s->voice_in);
        s->voice_in = NULL;
    }
}

static bool audio_load_double(QEMUFile *f, void *opaque, size_t size,
                               const VMStateField *field, Error **errp)
{
    uint64_t bits = qemu_get_be64(f);

    memcpy(opaque, &bits, sizeof(bits));
    return isfinite(*(double *)opaque);
}

static bool audio_save_double(QEMUFile *f, void *opaque, size_t size,
                               const VMStateField *field, JSONWriter *vmdesc,
                               Error **errp)
{
    uint64_t bits;

    memcpy(&bits, opaque, sizeof(bits));
    qemu_put_be64(f, bits);
    return true;
}

static const VMStateInfo vmstate_audio_double = {
    .name = "mace-audio-double",
    .load = audio_load_double,
    .save = audio_save_double,
};

#define VMSTATE_AUDIO_DOUBLE_ARRAY(field, state, count) \
    VMSTATE_ARRAY(field, state, count, 0, vmstate_audio_double, double)

static const VMStateDescription vmstate_audio_channel = {
    .name = "mace-audio/channel",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT16(control, MACEAudioChannel),
        VMSTATE_UINT16(read, MACEAudioChannel),
        VMSTATE_UINT16(write, MACEAudioChannel),
        VMSTATE_UINT8_ARRAY(data, MACEAudioChannel, 32),
        VMSTATE_UINT8(count, MACEAudioChannel),
        VMSTATE_UINT8(cursor, MACEAudioChannel),
        VMSTATE_UINT8(fault, MACEAudioChannel),
        VMSTATE_UINT32(msc, MACEAudioChannel),
        VMSTATE_UINT32(ust, MACEAudioChannel),
        VMSTATE_END_OF_LIST()
    },
};

static const VMStateDescription vmstate_audio_clock = {
    .name = "mace-audio/clock",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_INT64(time, MACEAudioClock),
        VMSTATE_INT64(progress, MACEAudioClock),
        VMSTATE_UINT64(rate, MACEAudioClock),
        VMSTATE_INT64(next, MACEAudioClock),
        VMSTATE_INT64(phase_next, MACEAudioClock),
        VMSTATE_UINT64(work_index, MACEAudioClock),
        VMSTATE_UINT16(phase, MACEAudioClock),
        VMSTATE_UINT16(phase_latch, MACEAudioClock),
        VMSTATE_END_OF_LIST()
    },
};

static const VMStateDescription vmstate_audio_converter = {
    .name = "mace-audio/converter",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT64(rate, MACEAudioConverter),
        VMSTATE_UINT8(edges, MACEAudioConverter),
        VMSTATE_BOOL(active, MACEAudioConverter),
        VMSTATE_INT16_ARRAY(fifo, MACEAudioConverter, 8),
        VMSTATE_UINT8(head, MACEAudioConverter),
        VMSTATE_UINT8(count, MACEAudioConverter),
        VMSTATE_BOOL(requested, MACEAudioConverter),
        VMSTATE_AUDIO_DOUBLE_ARRAY(previous, MACEAudioConverter, 2),
        VMSTATE_AUDIO_DOUBLE_ARRAY(sample, MACEAudioConverter, 2),
        VMSTATE_INT64(sample_time, MACEAudioConverter),
        VMSTATE_AUDIO_DOUBLE_ARRAY(output_previous, MACEAudioConverter, 2),
        VMSTATE_AUDIO_DOUBLE_ARRAY(output, MACEAudioConverter, 2),
        VMSTATE_INT64(output_time, MACEAudioConverter),
        VMSTATE_UINT64(converted, MACEAudioConverter),
        VMSTATE_UINT16(applied_gain, MACEAudioConverter),
        VMSTATE_UINT16(pending_gain, MACEAudioConverter),
        VMSTATE_UINT16(gain_wait, MACEAudioConverter),
        VMSTATE_END_OF_LIST()
    },
};

int mace_audio_post_load(MACEAudio *s)
{
    if ((s->control & ~AUDIO_CONTROL_STORED) ||
        (s->command & ~AUDIO_COMMAND_MASK) ||
        s->serial_stage >= 6 || s->group > 1 ||
        (s->frame_slots != 16 && s->frame_slots != 32) ||
        (s->sclk != 12288000 && s->sclk != 16384000) ||
        s->serial_fraction >= s->sclk || s->power_state > POWER_STOPPING ||
        s->host_count > ARRAY_SIZE(s->host_output) / 2 ||
        s->host_head >= ARRAY_SIZE(s->host_output) / 2 ||
        s->host_in_count > MACE_AUDIO_HOST_IN_FRAMES ||
        s->host_in_head >= MACE_AUDIO_HOST_IN_FRAMES ||
        s->fixture_policy != 0) {
        return -EINVAL;
    }
    for (unsigned i = 0; i < 32; i++) {
        if (s->reg[i] & ~codec_mask[i]) {
            return -EINVAL;
        }
    }
    for (unsigned i = 0; i < 3; i++) {
        MACEAudioChannel *c = &s->channel[i];

        if ((c->control & ~AUDIO_CHANNEL_WRITABLE) ||
            (c->read & ~AUDIO_POINTER) ||
            (c->write & ~AUDIO_POINTER) || c->count > 4 || c->cursor > 4 ||
            c->fault > 3) {
            return -EINVAL;
        }
    }
    for (unsigned i = 0; i < 4; i++) {
        MACEAudioConverter *c = &s->converter[i];
        MACEAudioClock *g = &s->clock[i];

        if (c->edges > 6 || c->count > 4 || c->head > 3 ||
            (c->active && !c->rate) || c->gain_wait > 384 ||
            (g->phase & ~0x1ff) || (g->phase_latch & ~0x1ff) ||
            g->progress >= CYCLE || g->progress < INT64_MIN / 4 ||
            g->rate > 65535 * 8 || c->rate != codec_rate(s->reg, i) ||
            (!g->rate && (g->next != NEVER || g->phase_next != NEVER)) ||
            (g->phase_next != NEVER && !(g->phase & 255)) ||
            (i == 3 && (g->phase || g->phase_next != NEVER ||
                         (g->rate && g->rate != FIXED_RATE)))) {
            return -EINVAL;
        }
    }
    audio_open_voices(s);
    /* No voice will renew input the source heard: it would stay as DC. */
    if (!s->voice_in) {
        memset(s->host_input, 0, sizeof(s->host_input));
        memset(s->host_previous, 0, sizeof(s->host_previous));
    }
    /* The source may have had no host stream, or one this side lacks. */
    if (!s->voice_out && !s->voice_in) {
        s->next_host = NEVER;
    } else if (s->next_host == NEVER && s->next_serial != NEVER) {
        s->next_host = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    }
    audio_update_irq(s);
    if (s->update_ttl) {
        s->update_ttl(s->opaque, (s->reg[28] >> 8) & 3);
    }
    audio_schedule(s);
    return 0;
}

const VMStateDescription vmstate_mace_audio = {
    .name = "mace-audio",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_STRUCT_ARRAY(channel, MACEAudio, 3, 0,
                              vmstate_audio_channel, MACEAudioChannel),
        VMSTATE_STRUCT_ARRAY(clock, MACEAudio, 4, 0,
                              vmstate_audio_clock, MACEAudioClock),
        VMSTATE_STRUCT_ARRAY(converter, MACEAudio, 4, 0,
                              vmstate_audio_converter, MACEAudioConverter),
        VMSTATE_UINT16_ARRAY(reg, MACEAudio, 32),
        VMSTATE_UINT32(control, MACEAudio),
        VMSTATE_UINT32(command, MACEAudio),
        VMSTATE_UINT16(mask, MACEAudio),
        VMSTATE_UINT16(response, MACEAudio),
        VMSTATE_UINT32(latched_command, MACEAudio),
        VMSTATE_UINT16(pending_response, MACEAudio),
        VMSTATE_UINT16(current_response, MACEAudio),
        VMSTATE_BOOL(response_pending, MACEAudio),
        VMSTATE_BOOL(transaction_valid, MACEAudio),
        VMSTATE_BOOL_ARRAY(playback_valid, MACEAudio, 2),
        VMSTATE_BOOL_ARRAY(capture_valid, MACEAudio, 2),
        VMSTATE_UINT16_ARRAY(capture_slot, MACEAudio, 2),
        VMSTATE_UINT8(group, MACEAudio),
        VMSTATE_UINT8(serial_stage, MACEAudio),
        VMSTATE_UINT8(frame_slots, MACEAudio),
        VMSTATE_UINT32(sclk, MACEAudio),
        VMSTATE_INT64(next_serial, MACEAudio),
        VMSTATE_UINT64(serial_fraction, MACEAudio),
        VMSTATE_INT64(reset_start, MACEAudio),
        VMSTATE_INT64(init_deadline, MACEAudio),
        VMSTATE_INT64(power_deadline, MACEAudio),
        VMSTATE_UINT8(power_state, MACEAudio),
        VMSTATE_BOOL(calibrated, MACEAudio),
        VMSTATE_BOOL(presence, MACEAudio),
        VMSTATE_BOOL(pwrdwn, MACEAudio),
        VMSTATE_BOOL(pwrdwn_pending, MACEAudio),
        VMSTATE_UINT64(frames, MACEAudio),
        VMSTATE_INT64(reference_ready, MACEAudio),
        VMSTATE_INT64(next_host, MACEAudio),
        VMSTATE_UINT64(host_fraction, MACEAudio),
        VMSTATE_2DARRAY(input, MACEAudio, MACE_AUDIO_INPUTS, 2, 0,
                        vmstate_audio_double, double),
        VMSTATE_AUDIO_DOUBLE_ARRAY(host_input, MACEAudio, 2),
        VMSTATE_AUDIO_DOUBLE_ARRAY(host_previous, MACEAudio, 2),
        VMSTATE_INT64(host_time, MACEAudio),
        VMSTATE_INT16_ARRAY(host_in, MACEAudio,
                            MACE_AUDIO_HOST_IN_FRAMES * 2),
        VMSTATE_UINT16(host_in_head, MACEAudio),
        VMSTATE_UINT16(host_in_count, MACEAudio),
        VMSTATE_BOOL(host_in_primed, MACEAudio),
        VMSTATE_AUDIO_DOUBLE_ARRAY(line_negative, MACEAudio, 2),
        VMSTATE_2DARRAY(line, MACEAudio, 2, 2, 0,
                        vmstate_audio_double, double),
        VMSTATE_AUDIO_DOUBLE_ARRAY(headphone, MACEAudio, 2),
        VMSTATE_SINGLE(mono, MACEAudio, 0, vmstate_audio_double, double),
        VMSTATE_BOOL(pdmnft, MACEAudio),
        VMSTATE_BOOL_ARRAY(volume, MACEAudio, 2),
        VMSTATE_UINT32_EQUAL(fixture_policy, MACEAudio),
        VMSTATE_INT16_ARRAY(host_output, MACEAudio, 4096),
        VMSTATE_UINT16(host_head, MACEAudio),
        VMSTATE_UINT16(host_count, MACEAudio),
        VMSTATE_END_OF_LIST()
    },
};

/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include <aaudio/AAudio.h>
#include "qemu/audio.h"
#include "qemu/cutils.h"
#include "qemu/error-report.h"
#include "qemu/module.h"
#include "qom/object.h"
#include "audio_int.h"
#include "trace.h"

#define TYPE_AUDIO_AAUDIO "audio-aaudio"
#define AAUDIO_BUFFER_FRAMES 2048
#define AAUDIO_RETRY_US 500000
OBJECT_DECLARE_SIMPLE_TYPE(AudioAAudio, AUDIO_AAUDIO)

typedef struct AAudioVoiceOut AAudioVoiceOut;

struct AudioAAudio {
    AudioMixengBackend parent_obj;
    AAudioVoiceOut *voice;
    char *last_error;
    bool muted;
};

struct AAudioVoiceOut {
    HWVoiceOut hw;
    AAudioStream *stream;
    int32_t rate;
    int32_t channels;
    int64_t retry_at;
    uint64_t underruns;
    bool enabled;
    bool reported_error;
};

static void aaudio_error(AAudioVoiceOut *voice, const char *message)
{
    AudioAAudio *audio = AUDIO_AAUDIO(voice->hw.s);

    g_free(audio->last_error);
    audio->last_error = g_strdup(message);
}

static void aaudio_close(AAudioVoiceOut *voice)
{
    if (voice->stream) {
        int32_t count = AAudioStream_getXRunCount(voice->stream);
        if (count > 0) {
            voice->underruns += count;
        }
        AAudioStream_close(voice->stream);
        voice->stream = NULL;
    }
}

static bool aaudio_open(AAudioVoiceOut *voice, bool initial)
{
    AAudioStreamBuilder *builder = NULL;
    AAudioStream *stream = NULL;
    aaudio_result_t result;
    int32_t rate, channels;

    result = AAudio_createStreamBuilder(&builder);
    if (result != AAUDIO_OK) {
        goto fail;
    }
    AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setSampleRate(builder, voice->rate);
    AAudioStreamBuilder_setChannelCount(builder, voice->channels);
    AAudioStreamBuilder_setUsage(builder, AAUDIO_USAGE_GAME);
    AAudioStreamBuilder_setSharingMode(builder, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setBufferCapacityInFrames(builder,
                                                  AAUDIO_BUFFER_FRAMES);
    result = AAudioStreamBuilder_openStream(builder, &stream);
    AAudioStreamBuilder_delete(builder);
    builder = NULL;
    if (result != AAUDIO_OK) {
        goto fail;
    }
    rate = AAudioStream_getSampleRate(stream);
    channels = AAudioStream_getChannelCount(stream);
    if (AAudioStream_getFormat(stream) != AAUDIO_FORMAT_PCM_I16 ||
        rate <= 0 || channels < 1 || channels > 2 ||
        (!initial && (rate != voice->rate || channels != voice->channels))) {
        aaudio_error(voice, "unsupported output stream format");
        if (!voice->reported_error) {
            error_report("aaudio: unsupported output stream format");
            voice->reported_error = true;
        }
        AAudioStream_close(stream);
        return false;
    }
    voice->rate = rate;
    voice->channels = channels;
    voice->stream = stream;
    AAudioStream_setBufferSizeInFrames(stream, AAUDIO_BUFFER_FRAMES);
    if (voice->enabled) {
        result = AAudioStream_requestStart(stream);
        if (result != AAUDIO_OK) {
            aaudio_close(voice);
            goto fail;
        }
    }
    return true;

fail:
    aaudio_error(voice, AAudio_convertResultToText(result));
    if (builder) {
        AAudioStreamBuilder_delete(builder);
    }
    if (initial) {
        error_report("aaudio: cannot open output: %s",
                     AAudio_convertResultToText(result));
    }
    return false;
}

static int aaudio_init_out(HWVoiceOut *hw, audsettings *as)
{
    AAudioVoiceOut *voice = (AAudioVoiceOut *)hw;
    audsettings obtained;

    voice->rate = as->freq;
    voice->channels = as->nchannels == 1 ? 1 : 2;
    if (!aaudio_open(voice, true)) {
        return -1;
    }
    obtained = (audsettings) {
        .freq = voice->rate,
        .nchannels = voice->channels,
        .fmt = AUDIO_FORMAT_S16,
        .big_endian = false,
    };
    audio_pcm_init_info(&hw->info, &obtained);
    hw->samples = AAUDIO_BUFFER_FRAMES;
    AUDIO_AAUDIO(hw->s)->voice = voice;
    return 0;
}

static void aaudio_fini_out(HWVoiceOut *hw)
{
    AUDIO_AAUDIO(hw->s)->voice = NULL;
    aaudio_close((AAudioVoiceOut *)hw);
}

static void aaudio_enable_out(HWVoiceOut *hw, bool enable)
{
    AAudioVoiceOut *voice = (AAudioVoiceOut *)hw;
    aaudio_result_t result;

    voice->enabled = enable;
    if (!voice->stream) {
        return;
    }
    result = enable ? AAudioStream_requestStart(voice->stream) :
                      AAudioStream_requestPause(voice->stream);
    if (result != AAUDIO_OK) {
        aaudio_error(voice, AAudio_convertResultToText(result));
        aaudio_close(voice);
        voice->retry_at = g_get_monotonic_time() + AAUDIO_RETRY_US;
    }
}

static size_t aaudio_write(HWVoiceOut *hw, void *buf, size_t size)
{
    AAudioVoiceOut *voice = (AAudioVoiceOut *)hw;
    AudioAAudio *audio = AUDIO_AAUDIO(hw->s);
    static const int16_t silence[AAUDIO_BUFFER_FRAMES * 2];
    int32_t frames = MIN(size / hw->info.bytes_per_frame, AAUDIO_BUFFER_FRAMES);
    int32_t written, count;
    const void *samples;
    bool signal = false;
    uint64_t underruns;

    if (!voice->stream) {
        int64_t now = g_get_monotonic_time();
        if (!voice->enabled || now < voice->retry_at) {
            return 0;
        }
        voice->retry_at = now + AAUDIO_RETRY_US;
        if (!aaudio_open(voice, false)) {
            return 0;
        }
    }
    samples = audio->muted ? silence : buf;
    written = AAudioStream_write(voice->stream, samples, frames, 0);
    if (written < 0) {
        aaudio_error(voice, AAudio_convertResultToText(written));
        if (!voice->reported_error) {
            error_report("aaudio: output failed: %s",
                         AAudio_convertResultToText(written));
            voice->reported_error = true;
        }
        aaudio_close(voice);
        voice->retry_at = g_get_monotonic_time() + AAUDIO_RETRY_US;
        return 0;
    }
    if (written > 0) {
        g_clear_pointer(&audio->last_error, g_free);
        voice->reported_error = false;
    }
    count = AAudioStream_getXRunCount(voice->stream);
    underruns = voice->underruns + (count > 0 ? count : 0);
    if (written && trace_event_get_state_dynamic_by_id(TRACE_AAUDIO_WRITE)) {
        signal = !buffer_is_zero(samples, written * hw->info.bytes_per_frame);
    }
    trace_aaudio_write(frames, written, audio->muted, signal, underruns);
    return written * hw->info.bytes_per_frame;
}

static bool aaudio_get_muted(Object *obj, Error **errp)
{
    return AUDIO_AAUDIO(obj)->muted;
}

static void aaudio_set_muted(Object *obj, bool value, Error **errp)
{
    AUDIO_AAUDIO(obj)->muted = value;
}

static char *aaudio_get_state(Object *obj, Error **errp)
{
    AudioAAudio *audio = AUDIO_AAUDIO(obj);

    if (!audio->voice || !audio->voice->stream) {
        return g_strdup(audio->last_error ? "unavailable" : "idle");
    }
    return g_strdup(AAudio_convertStreamStateToText(
        AAudioStream_getState(audio->voice->stream)));
}

static char *aaudio_get_error(Object *obj, Error **errp)
{
    const char *error = AUDIO_AAUDIO(obj)->last_error;

    return g_strdup(error ? error : "");
}

static void audio_aaudio_finalize(Object *obj)
{
    g_free(AUDIO_AAUDIO(obj)->last_error);
}

static void audio_aaudio_class_init(ObjectClass *klass, const void *data)
{
    AudioMixengBackendClass *k = AUDIO_MIXENG_BACKEND_CLASS(klass);

    k->max_voices_out = 1;
    k->max_voices_in = 0;
    k->voice_size_out = sizeof(AAudioVoiceOut);
    k->init_out = aaudio_init_out;
    k->fini_out = aaudio_fini_out;
    k->write = aaudio_write;
    k->buffer_get_free = audio_generic_buffer_get_free;
    k->run_buffer_out = audio_generic_run_buffer_out;
    k->enable_out = aaudio_enable_out;
    object_class_property_add_bool(klass, "muted", aaudio_get_muted,
                                   aaudio_set_muted);
    object_class_property_add_str(klass, "output-state", aaudio_get_state,
                                  NULL);
    object_class_property_add_str(klass, "last-error", aaudio_get_error, NULL);
}

static const TypeInfo audio_types[] = {
    {
        .name = TYPE_AUDIO_AAUDIO,
        .parent = TYPE_AUDIO_MIXENG_BACKEND,
        .instance_size = sizeof(AudioAAudio),
        .class_init = audio_aaudio_class_init,
        .instance_finalize = audio_aaudio_finalize,
    },
};

DEFINE_TYPES(audio_types)
module_obj(TYPE_AUDIO_AAUDIO);

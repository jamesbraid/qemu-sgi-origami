/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <aaudio/AAudio.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>

typedef aaudio_result_t (*WriteFn)(AAudioStream *, const void *, int32_t,
                                   int64_t);

aaudio_result_t AAudioStream_write(AAudioStream *stream, const void *buffer,
                                  int32_t frames, int64_t timeout)
{
    static bool injected;
    static WriteFn real_write;

    if (!injected || getenv("QTEST_AAUDIO_ALWAYS_DISCONNECT")) {
        injected = true;
        return AAUDIO_ERROR_DISCONNECTED;
    }
    if (!real_write) {
        real_write = (WriteFn)dlsym(RTLD_NEXT, "AAudioStream_write");
    }
    return real_write ? real_write(stream, buffer, frames, timeout) :
                        AAUDIO_ERROR_INTERNAL;
}

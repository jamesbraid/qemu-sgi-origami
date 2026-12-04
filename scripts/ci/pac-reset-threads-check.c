/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Prints "shared" if two threads compute the same pointer authentication
 * code, "distinct" if their keys differ.  Build with -march=armv8.3-a.
 * Exits 0 on "distinct", so that pac-reset-threads.so can be checked.
 */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>

static void *code(void *out)
{
    uint64_t a = 1, b = 2;

    asm volatile("pacga %0, %1, %2" : "=r"(*(uint64_t *)out) : "r"(a), "r"(b));
    return NULL;
}

int main(void)
{
    pthread_t t;
    uint64_t first, second;

    pthread_create(&t, NULL, code, &first);
    pthread_join(t, NULL);
    pthread_create(&t, NULL, code, &second);
    pthread_join(t, NULL);
    puts(first == second ? "shared" : "distinct");
    return first == second;
}

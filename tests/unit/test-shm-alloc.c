/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include "qapi/error.h"
#include <sys/mman.h>
#include <sys/wait.h>

/* The memory outlives its creator's descriptor and reaches a forked child. */
static void test_shared_lifetime(void)
{
    Error *err = NULL;
    int fd = qemu_shm_alloc(4096, &err);
    int syncfd[2];
    pid_t child;
    char byte;
    int status;

    g_assert_null(err);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(pipe(syncfd), ==, 0);
    child = fork();
    g_assert_cmpint(child, >=, 0);
    if (child == 0) {
        char *ptr;

        close(syncfd[1]);
        if (read(syncfd[0], &byte, 1) != 1) {
            _exit(1);
        }
        ptr = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, 0);
        if (ptr == MAP_FAILED || ptr[0] != 'x') {
            _exit(2);
        }
        _exit(0);
    }
    close(syncfd[0]);
    g_assert_cmpint(pwrite(fd, "x", 1, 0), ==, 1);
    close(fd);
    g_assert_cmpint(write(syncfd[1], "x", 1), ==, 1);
    close(syncfd[1]);
    g_assert_cmpint(waitpid(child, &status, 0), ==, child);
    g_assert_true(WIFEXITED(status));
    g_assert_cmpint(WEXITSTATUS(status), ==, 0);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/shm-alloc/shared-lifetime", test_shared_lifetime);
    return g_test_run();
}

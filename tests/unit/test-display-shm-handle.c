/* SPDX-License-Identifier: BSD-3-Clause */
/* Which producer handles display-shm accepts for a GPU image, on any host. */
#include "qemu/osdep.h"
#include "ui/display-shm.h"

/* A tagged arm64 Android heap pointer reads as negative in 64 bits. */
static void test_ahb_tagged_pointer(void)
{
    g_assert_true(dshm_gpu_handle_ok(DSHM_GPU_AHB,
                                     (int64_t)0xb400007c4b20be70ull));
    g_assert_true(dshm_gpu_handle_ok(DSHM_GPU_AHB, 0x7c4b20be70ll));
    g_assert_false(dshm_gpu_handle_ok(DSHM_GPU_AHB, 0));
}

static void test_other_kinds(void)
{
    g_assert_true(dshm_gpu_handle_ok(DSHM_GPU_DMABUF, 0));
    g_assert_false(dshm_gpu_handle_ok(DSHM_GPU_DMABUF, -1));
    g_assert_true(dshm_gpu_handle_ok(DSHM_GPU_WIN32, 4));
    g_assert_false(dshm_gpu_handle_ok(DSHM_GPU_WIN32, 0));
    g_assert_false(dshm_gpu_handle_ok(DSHM_GPU_WIN32, -1));
    g_assert_true(dshm_gpu_handle_ok(DSHM_GPU_IOSURFACE, 7));
    g_assert_false(dshm_gpu_handle_ok(DSHM_GPU_IOSURFACE, 0));
    g_assert_false(dshm_gpu_handle_ok(DSHM_GPU_NONE, 1));
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/display-shm/handle/ahb-tagged-pointer",
                    test_ahb_tagged_pointer);
    g_test_add_func("/display-shm/handle/other-kinds", test_other_kinds);
    return g_test_run();
}

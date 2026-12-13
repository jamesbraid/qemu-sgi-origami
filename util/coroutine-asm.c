/*
 * AArch64 assembly coroutine backend
 *
 * Keeps no libc jmp_buf: Bionic signs the saved return address with a
 * per-thread pointer authentication key, so a coroutine woken on another
 * thread than it yielded on faults in siglongjmp().
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include "qemu/osdep.h"
#include "qemu/coroutine_int.h"
#include "qemu/coroutine-tls.h"

#if defined(CONFIG_TSAN) || \
    (defined(QEMU_SANITIZE_ADDRESS) && defined(CONFIG_ASAN_IFACE_FIBER))
#error "the asm coroutine backend does not support TSan or ASan"
#endif

/*
 * QEMU's own frames on a coroutine stack would hold signatures made with the
 * resuming thread's key (or a shadow call stack entry of another thread).
 */
#if defined(__ARM_FEATURE_PAC_DEFAULT) && __ARM_FEATURE_PAC_DEFAULT
#error "the asm coroutine backend does not work with pac-ret"
#endif
#if defined(__has_feature)
#if __has_feature(shadow_call_stack)
#error "the asm coroutine backend does not work with shadow call stack"
#endif
#endif

/* A BTI build may reach the switch through a linker veneer (br x16). */
#ifdef __ARM_FEATURE_BTI_DEFAULT
#define BTI_C "    hint #34\n"
#else
#define BTI_C
#endif

typedef struct {
    Coroutine base;
    void *stack;
    size_t stack_size;
    void *sp;
} CoroutineAsm;

QEMU_DEFINE_STATIC_CO_TLS(Coroutine *, current);
QEMU_DEFINE_STATIC_CO_TLS(CoroutineAsm, leader);

/*
 * Saved lowest first: x19-x28, x29, x30, d8-d15.  x18 belongs to the thread
 * (Android's shadow call stack), so it is not saved.
 */
#define FRAME_X19  0
#define FRAME_X29  80
#define FRAME_D8   96
#define FRAME_SIZE 160
G_STATIC_ASSERT(FRAME_SIZE == FRAME_D8 + 8 * 8);

/*
 * Top-level asm rather than naked functions: GCC before 14 does not support
 * naked on AArch64.
 *
 * Returns @action in the context that @to_sp was saved by.
 */
G_GNUC_INTERNAL
CoroutineAction coroutine_asm_switch(void **from_sp, void *to_sp,
                                     CoroutineAction action);
asm(
    "    .pushsection .text\n"
    "    .p2align 2\n"
    "    .globl coroutine_asm_switch\n"
    "    .hidden coroutine_asm_switch\n"
    "    .type coroutine_asm_switch, %function\n"
    "coroutine_asm_switch:\n"
    "    .cfi_startproc\n"
    BTI_C
    "    sub  sp, sp, #" stringify(FRAME_SIZE) "\n"
    "    stp  x19, x20, [sp, #" stringify(FRAME_X19) "]\n"
    "    stp  x21, x22, [sp, #16]\n"
    "    stp  x23, x24, [sp, #32]\n"
    "    stp  x25, x26, [sp, #48]\n"
    "    stp  x27, x28, [sp, #64]\n"
    "    stp  x29, x30, [sp, #" stringify(FRAME_X29) "]\n"
    "    stp  d8,  d9,  [sp, #" stringify(FRAME_D8) "]\n"
    "    stp  d10, d11, [sp, #112]\n"
    "    stp  d12, d13, [sp, #128]\n"
    "    stp  d14, d15, [sp, #144]\n"
    "    mov  x9, sp\n"
    "    str  x9, [x0]\n"
    "    mov  sp, x1\n"
    "    ldp  x19, x20, [sp, #" stringify(FRAME_X19) "]\n"
    "    ldp  x21, x22, [sp, #16]\n"
    "    ldp  x23, x24, [sp, #32]\n"
    "    ldp  x25, x26, [sp, #48]\n"
    "    ldp  x27, x28, [sp, #64]\n"
    "    ldp  x29, x30, [sp, #" stringify(FRAME_X29) "]\n"
    "    ldp  d8,  d9,  [sp, #" stringify(FRAME_D8) "]\n"
    "    ldp  d10, d11, [sp, #112]\n"
    "    ldp  d12, d13, [sp, #128]\n"
    "    ldp  d14, d15, [sp, #144]\n"
    "    add  sp, sp, #" stringify(FRAME_SIZE) "\n"
    "    mov  w0, w2\n"
    "    ret\n"
    "    .cfi_endproc\n"
    "    .size coroutine_asm_switch, .-coroutine_asm_switch\n"
    "    .popsection\n"
);

static void coroutine_asm_main(Coroutine *co)
{
    while (true) {
        co->entry(co->entry_arg);
        qemu_coroutine_switch(co, co->caller, COROUTINE_TERMINATE);
    }
}

/* First entry of a new coroutine: x19 is the Coroutine, x20 its main loop. */
G_GNUC_INTERNAL void coroutine_asm_start(void);
asm(
    "    .pushsection .text\n"
    "    .p2align 2\n"
    "    .globl coroutine_asm_start\n"
    "    .hidden coroutine_asm_start\n"
    "    .type coroutine_asm_start, %function\n"
    "coroutine_asm_start:\n"
    "    .cfi_startproc\n"
    "    .cfi_undefined x30\n"
    "    mov  x0, x19\n"
    "    blr  x20\n"
    "    brk  #0\n"
    "    .cfi_endproc\n"
    "    .size coroutine_asm_start, .-coroutine_asm_start\n"
    "    .popsection\n"
);

Coroutine *qemu_coroutine_new(void)
{
    CoroutineAsm *co;
    uint64_t *frame;

    co = g_malloc0(sizeof(*co));
    co->stack_size = COROUTINE_STACK_SIZE;
    co->stack = qemu_alloc_stack(&co->stack_size);

    /* The new stack looks as if coroutine_asm_switch() had just saved it. */
    frame = (uint64_t *)((uintptr_t)(co->stack + co->stack_size) - FRAME_SIZE);
    memset(frame, 0, FRAME_SIZE);
    frame[FRAME_X19 / 8] = (uintptr_t)co;
    frame[FRAME_X19 / 8 + 1] = (uintptr_t)coroutine_asm_main;
    frame[FRAME_X29 / 8 + 1] = (uintptr_t)coroutine_asm_start;
    co->sp = frame;

    return &co->base;
}

void qemu_coroutine_delete(Coroutine *co_)
{
    CoroutineAsm *co = DO_UPCAST(CoroutineAsm, base, co_);

    qemu_free_stack(co->stack, co->stack_size);
    g_free(co);
}

/*
 * noinline: a coroutine may resume on another thread, so the compiler must
 * not cache the TLS address across the switch.
 */
CoroutineAction __attribute__((noinline))
qemu_coroutine_switch(Coroutine *from_, Coroutine *to_, CoroutineAction action)
{
    CoroutineAsm *from = DO_UPCAST(CoroutineAsm, base, from_);
    CoroutineAsm *to = DO_UPCAST(CoroutineAsm, base, to_);

    set_current(to_);
    return coroutine_asm_switch(&from->sp, to->sp, action);
}

Coroutine *qemu_coroutine_self(void)
{
    Coroutine *self = get_current();

    if (!self) {
        self = &get_ptr_leader()->base;
        set_current(self);
    }
    return self;
}

bool qemu_in_coroutine(void)
{
    Coroutine *self = get_current();

    return self && self->caller;
}

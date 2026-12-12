/* SPDX-License-Identifier: BSD-3-Clause */
/* Internals shared by the display-shm producer's files. */
#ifndef UI_DISPLAY_SHM_PRIV_H
#define UI_DISPLAY_SHM_PRIV_H

#include "qemu/bitmap.h"
#include "qemu/queue.h"
#include "qemu/timer.h"
#include "hw/core/qdev.h"
#include "ui/console.h"
#include "ui/display-shm.h"
#include "ui/display-shm-proto.h"

#define TYPE_DISPLAY_SHM "display-shm"
OBJECT_DECLARE_SIMPLE_TYPE(DisplayShm, DISPLAY_SHM)

#define DSHM_VIEWERS_MAX        8
#define DSHM_OUT_MAX_BYTES      (4u << 20)
#define DSHM_PENDING_MAX        8
#define DSHM_STEER_QUEUE        64
#define DSHM_REPORT_MAX         256
#define DSHM_EXT_STEER          "qemu.pointer-steering"
#define DSHM_EXT_TEST           "qemu.test"

typedef struct DShmViewer DShmViewer;
typedef struct DShmVH DShmVH;
typedef struct DShmSet DShmSet;
typedef struct DShmSlot DShmSlot;
typedef struct DShmOut DShmOut;

/* A handle value that went into the viewer's process, and its count. */
typedef struct DShmSent {
    uint64_t ordinal, value;
} DShmSent;

/* A descriptor on POSIX hosts, a section handle on Windows. */
#ifdef _WIN32
typedef HANDLE DShmHandle;
#define DSHM_NO_HANDLE NULL
#define DSHM_HANDLE_OK(h) ((h) != NULL)
#else
typedef int DShmHandle;
#define DSHM_NO_HANDLE (-1)
#define DSHM_HANDLE_OK(h) ((h) >= 0)
#endif

/*
 * GPU slots: AHardwareBuffers on Android, dma-bufs on Linux, NT handles on
 * Windows, IOSurfaces on macOS.
 */
#if defined(CONFIG_ANDROID_AHB)
#define DSHM_GPU_CLASS DSHM_STORAGE_AHB
#define DSHM_GPU_EXT DSHM_EXT_AHB
#elif defined(CONFIG_LINUX)
#define DSHM_GPU_CLASS DSHM_STORAGE_DMABUF
#define DSHM_GPU_EXT DSHM_EXT_DMABUF
#define DSHM_GPU_VERSION_MAX 2
#elif defined(_WIN32)
#define DSHM_GPU_CLASS DSHM_STORAGE_WIN32
#define DSHM_GPU_EXT DSHM_EXT_WIN32
#elif defined(CONFIG_DARWIN)
#define DSHM_GPU_CLASS DSHM_STORAGE_IOSURFACE
#define DSHM_GPU_EXT DSHM_EXT_IOSURFACE
#else
#define DSHM_GPU_CLASS 0
#define DSHM_GPU_EXT ""
#endif
#ifndef DSHM_GPU_VERSION_MAX
#define DSHM_GPU_VERSION_MAX 1
#endif

/* One shared allocation with one handle. */
typedef struct DShmRegion {
    uint32_t id;
    uint32_t kind;
    uint32_t access;            /* DSHM_ACCESS_* for the viewer's handle */
    size_t size;
    uint8_t *ptr;               /* NULL for a GPU slot: never mapped */
    DShmHandle h;               /* none for an IOSurface: a Mach port rides */
    unsigned refs;
    bool gpu;
    uint32_t gpu_id;            /* the head's name for the image */
    DisplayShmGpuSlot gpu_slot;
#ifdef _WIN32
    uint32_t fence_id;          /* gpu: the region the shared fence goes as */
    HANDLE fence_h;             /* gpu: ours; NULL for none */
#endif
} DShmRegion;

struct DShmSlot {
    DShmRegion *r;
    DShmSet *set;
    unsigned long *stale;       /* lines the reference frame has changed */
    unsigned lent;              /* leases naming it */
    bool retired;
    bool rendering;             /* a GPU is drawing it */
};

struct DShmSet {
    QTAILQ_ENTRY(DShmSet) next;
    DShmHead *h;
    bool writable;
    bool gpu;                   /* dma-buf images; at most one per head */
    bool wide;                  /* XB30 words, copied from the head's ref10 */
    DShmSlot *cur;              /* gpu: the newest picture */
#ifdef CONFIG_ANDROID_AHB
    uint64_t cur_serial;        /* the serial cur was drawn from */
    DShmSlot *drawing;          /* the image a worker is filling */
#endif
    bool current;               /* matches the head's mode */
    uint32_t width, height, stride;
    size_t slot_bytes;
    unsigned viewers;
    unsigned credits;           /* the sum over its viewers */
    DShmSlot *slot[DSHM_MAX_SLOTS];
    unsigned n;
    bool list_changed;          /* a slot left; announce the new list */
};

typedef struct DShmReq {
    bool frame, cursor;
    uint64_t frame_seen;
    uint32_t cursor_seen;
    bool sample_now;
    uint64_t bound;             /* sample number, 0 when unbound */
} DShmReq;

/* One viewer's view of one head. */
struct DShmVH {
    DShmViewer *v;
    DShmHead *h;
    DShmSet *set;
    unsigned credit;
    uint32_t mode_serial;
    struct {
        bool used;
        bool started;           /* the FRAME's first byte has gone out */
        uint64_t seq;
        DShmSlot *slot;
    } lease[DSHM_MAX_LEASES];
    uint64_t next_seq;
    uint64_t last_lent;
    bool reset;                 /* frame_seen and last_lent read as 0 */
    DShmReq req;
    unsigned long *damage;
    bool damage_all;
    DShmOut *queued;            /* the one unsent FRAME */
    bool too_large;
    bool lost_once;             /* device-lost re-creation used */
    bool gpu_off;               /* the viewer refused GPU frames */
    bool gpu_wait;              /* gpu_off only because the GPU was not ready */
    bool wide_off;              /* the viewer refused wide pixels here */
    bool nothing;               /* the set could not be allocated */
    bool needs_eval;
    uint64_t set_gen;           /* one more for every re-home or mode change */
    bool over_logged[DSHM_MAX_LEASES];
};

/* A queued message. */
struct DShmOut {
    QTAILQ_ENTRY(DShmOut) next;
    uint8_t *buf;
    size_t len, off;
    DShmHandle h;               /* ours until the first byte goes */
#ifdef _WIN32
    uint64_t staged;            /* the copy already made in the viewer */
#endif
#ifdef CONFIG_DARWIN
    uint32_t mach_port;         /* an IOSurface REGION: a send right of ours */
#endif
    uint16_t type;
    bool urgent;                /* sent even while writes are held */
    uint32_t region;            /* REGION, FRAME: the region it names */
    DShmVH *vh;                 /* FRAME */
    unsigned lease;
    uint64_t lease_seq;
    uint64_t gen;
    uint64_t saved_last_lent;
    DShmReq saved_req;
    unsigned long *saved_damage;
    bool saved_damage_all;
    DShmSlot *slot;
};

struct DShmViewer {
    DisplayShm *d;
    int fd;
#ifdef _WIN32
    HANDLE peer_process;        /* handles are copied into it */
    DWORD peer_pid;
    DShmSent started[DSHM_HANDLE_WINDOW];
#endif
    uint32_t id;
    bool hello, ready, closing;
    bool doomed;                /* a close is scheduled */
    unsigned refs;              /* the viewer's life, and each bottom half */
    uint32_t doom_code;
    char doom_text[512];
    char name[33];
    uint32_t features;
    uint32_t storage[8];
    unsigned credit;            /* granted */
    uint32_t max_width, max_height;
    uint8_t *in;
    size_t in_len;
    QTAILQ_HEAD(, DShmOut) out;
    size_t out_bytes;
    bool want_write;
    bool hold_writes;
    DShmOut *partial;           /* the message being sent, if any */
    unsigned urgent_queued;     /* urgent messages waiting */
    bool in_forget;             /* dshm_region_forget() is running */
    uint64_t handles_started, handles_seen;
    GHashTable *announced;      /* region ids this viewer was told of */
    DShmRegion *feedback;
    DShmFeedbackHeader *fbh;
    DShmVH **vh;                /* by head number */
    unsigned n_vh;
    unsigned wholly_queued_max;
    unsigned test_idx, steer_idx;
#ifdef CONFIG_ANDROID_AHB
    int ahb_fd;                 /* android.ahb: our end of the buffer socket */
#endif
#ifdef CONFIG_DARWIN
    uint64_t mach_token;        /* macos.iosurface: what the viewer registers */
    uint32_t mach_port;         /* the viewer's receive port, once it has */
    GQueue mach_q;              /* DShmMachSlot messages not yet sent */
#endif
    /* input */
    uint8_t keys_down[(0x2ff + 8) / 8];
    uint8_t key_head[0x300];    /* the head each held key went to */
    uint8_t button_head[16];
    uint64_t buttons_down;
    uint32_t wheel_dropped;     /* wheel buttons whose press was dropped */
    uint64_t sync_pending;
    bool ext_test, ext_steer;
    bool ext_gpu;               /* linux.dmabuf accepted */
    uint8_t gpu_ver, steer_ver; /* the version each extension was accepted at */
};

struct DShmHead {
    DisplayShm *d;
    unsigned idx;
    bool present;
    bool pending_add;           /* added before the machine was ready */
    bool unsupported;
    QemuConsole *con;
    QemuConsole *seen_con;      /* the console of an unsupported head */
    const DShmSourceOps *ops;
    void *opaque;
    char label[32];
    DisplayChangeListener dcl;
    const DisplayChangeListenerOps *dcl_ops;
    bool dcl_on;
    /* mode and reference frame */
    uint32_t width, height, mhz, stride;
    uint32_t *ref;
    size_t ref_stride;
    uint32_t *own;              /* the reference frame the producer owns */
    bool ref_valid;
    bool need_first;
    uint64_t n;                 /* the newest serial */
    uint64_t sample_ns, publish_ns, guest_ns;
    uint32_t input_seq, cur_input_seq;  /* events injected before the sample */
    bool unsampled;
    unsigned long *marks;       /* a core-owned source's marked lines */
    unsigned long *changed;     /* lines that differed in this sample */
    bool changed_any;
    uint64_t sample_seq, completed_seq;
    int64_t sample_start_ns;
    bool in_sample;             /* the producer asked for this sample */
    bool sample_open;           /* between sample_start and sample_end */
    int64_t cur_ns;
    bool hold_armed, held;
    bool steerable;
    bool cursor_embedded;
    bool wide;                  /* the source carries more than 8 bits */
    uint32_t *ref10;            /* XB30 reference frame, width * 4 stride */
    bool ref10_valid;           /* every line has been resolved into it */
    const DShmGpuOps *gpu_ops;
    bool lend_off;              /* the source cannot lend GPU images now */
    uint32_t gpu_next_id;
    uint32_t gpu_pending;       /* the image whose draw ends the sample */
    bool deferred;              /* the source finishes the sample later */
    bool waiting_retrace;
    QEMUBH *bh;
    unsigned skipped;
    /* cursor */
    bool cursor_visible;
    int32_t cursor_x, cursor_y;
    uint32_t cursor_seq, cursor_image_serial;
    uint32_t cursor_w, cursor_h;
    int32_t cursor_hot_x, cursor_hot_y;
    uint32_t *cursor_pixels;
    /* what the guest drew, for steering */
    uint32_t fb_kind;
    int32_t fb_x, fb_y;
    QTAILQ_HEAD(, DShmSet) sets;
    /* the test source */
    void *test;
};

#ifdef _WIN32
/* What a departed viewer left open in its process, for ORPHANS. */
typedef struct DShmDeparted {
    uint32_t viewer_id;
    DWORD pid;
    uint64_t seen, started;
    int64_t at_ns;
    DShmSent entry[DSHM_HANDLE_WINDOW];
} DShmDeparted;
#define DSHM_DEPARTED_MAX 8
#define DSHM_DEPARTED_NS (60 * NANOSECONDS_PER_SECOND)
#endif

typedef struct DShmSteerQ {
    bool key;
    unsigned code;
    bool down;
    unsigned head;
} DShmSteerQ;

typedef struct DShmStatsCounters {
    uint64_t samples, fills, lines_produced, lines_stored, lines_copied;
    uint64_t bytes_copied, publishes, frames_sent, wakeups;
    uint64_t frames_acked, frames_replaced;
} DShmStatsCounters;

struct DisplayShm {
    DeviceState parent_obj;
    /* properties */
    int32_t listen_fd_prop;
    char *path;
    uint32_t max_viewers;
    uint32_t head_capacity;
    char *allow_uid;
    char *vulkan, *udmabuf;
    char *steering;
    uint64_t max_head_bytes;
    uint32_t max_sets;
    uint64_t max_retained;
    char *retire;
    char *shm_prefix;
    bool x_test;
    bool x_gpu_strict;          /* qemu.test: android.ahb's rules on any host */

    uint64_t session_id;
    int listen_fd;
    char *bound_path;
    bool ready;
    Notifier done;
    Notifier exit;
    bool exiting;
    DShmHead **pre;             /* sources added before the machine was ready */
    unsigned n_pre;
    GHashTable *seen_cons;      /* consoles that have a head */
    DShmRegion *state;
    uint32_t steer_block_offset;
    uint32_t next_region_id;
    uint32_t next_viewer_id;
    DShmHead **heads;
    unsigned n_heads;
    DShmViewer *viewers[DSHM_VIEWERS_MAX];
    unsigned n_viewers;
#ifdef _WIN32
    DShmDeparted departed[DSHM_DEPARTED_MAX];
    unsigned n_departed;
#endif
    DShmViewer **pending;       /* connections before their HELLO */
    unsigned n_pending;
    uint64_t retained;
    DShmStatsCounters stats;
    bool vm_handler;
    VMChangeStateEntry *vm_entry;
    /* input */
    DShmViewer *owner;
    unsigned report_n;
    unsigned report_head;
    bool acc_on;
    unsigned acc_head;
    int64_t acc_x, acc_y;
    int64_t window_ns;
    int64_t rel_used[2];
    int64_t wheel_used;
    uint32_t echo_seq;
    uint32_t leds;
    /* steering */
    DShmSteerQ steerq[DSHM_STEER_QUEUE];
    unsigned steerq_n;
    int64_t steerq_since;
    QEMUTimer *steerq_timer;
    void *steer;
    void *test;
#ifdef CONFIG_DARWIN
    void *mach;                 /* the bootstrap service, once offered */
#endif
};

/* display-shm.c */
bool dshm_storage_has(const uint32_t *storage, uint32_t class);
DShmHead *dshm_head(DisplayShm *d, unsigned idx);
int64_t dshm_now_ns(void);
void dshm_head_send_to(DShmViewer *v, DShmHead *h);
void dshm_viewer_join(DShmViewer *v);
void dshm_viewer_leave(DShmViewer *v);
void dshm_vh_request(DShmVH *vh, const DShmRequest *m);
void dshm_vh_set_storage(DShmVH *vh, const uint32_t *storage);
void dshm_vh_eval(DShmVH *vh);
void dshm_head_changed_geometry(DShmHead *h);
uint32_t dshm_head_pointer_mode(DShmHead *h, DShmViewer *v);
DShmHead *dshm_head_new(DisplayShm *d, QemuConsole *con,
                        const DShmSourceOps *ops, void *opaque,
                        const char *label);
void dshm_head_announce(DShmHead *h);
void dshm_head_do_sample(DShmHead *h);
void dshm_stats_fill(DisplayShm *d, DShmViewer *v, DShmStats *s);
void dshm_head_hold_release(DShmHead *h);
unsigned dshm_vh_retire_queued(DShmVH *vh);
bool dshm_head_demand(DShmHead *h);
void dshm_head_state_cursor_notify(DShmHead *h);
void dshm_import_failed(DShmViewer *v, uint32_t region, uint32_t reason);
void dshm_frame_started(DShmViewer *v, DShmOut *o);
void dshm_frame_cancel(DShmViewer *v, DShmOut *o);
void dshm_viewer_eval_flagged(DShmViewer *v);
void dshm_eval_flagged_all(DisplayShm *d);
void dshm_viewer_refresh_gone(DShmViewer *v);
void dshm_head_mark_bits(DShmHead *h, int first, int count);
void dshm_dcl_mouse_set(DisplayChangeListener *dcl, int x, int y, bool on);
void dshm_dcl_cursor_define(DisplayChangeListener *dcl, QEMUCursor *c);

/* display-shm-storage.c */
DShmRegion *dshm_region_new(DisplayShm *d, uint32_t kind, size_t size,
                            bool writable_by_viewer, Error **errp);
DShmRegion *dshm_region_new_gpu(DisplayShm *d, const DisplayShmGpuSlot *g,
                                uint32_t id);
void dshm_region_ref(DShmRegion *r);
void dshm_region_unref(DisplayShm *d, DShmRegion *r);
DShmHandle dshm_region_dup(const DShmRegion *r, uint32_t access);
#ifdef _WIN32
HANDLE dshm_region_dup_fence(const DShmRegion *r);
#endif

/* display-shm-transport.c */
void dshm_transport_start(DisplayShm *d, Error **errp);
void dshm_transport_stop(DisplayShm *d);
DShmOut *dshm_queue(DShmViewer *v, const void *msg, size_t len, DShmHandle h,
                    bool tail_handle);
DShmOut *dshm_queue_ext(DShmViewer *v, const void *msg, size_t len,
                        bool urgent);
void dshm_viewer_close(DShmViewer *v, uint32_t code, const char *text);
void dshm_viewer_doom(DShmViewer *v, uint32_t code, const char *text);
void dshm_out_remove(DShmViewer *v, DShmOut *o);
void dshm_out_free(DShmViewer *v, DShmOut *o);
void dshm_flush(DShmViewer *v);
bool dshm_region_announce(DShmViewer *v, DShmRegion *r, uint32_t access);
void dshm_region_forget(DShmViewer *v, DShmRegion *r);
DShmViewer *dshm_viewer_by_id(DisplayShm *d, uint32_t id);
unsigned dshm_live_viewers(DisplayShm *d);
void dshm_message(DShmViewer *v, const DShmHdr *hdr, const uint8_t *msg);
bool dshm_head_test_gpu_failed(DShmHead *h, const char *failure);

#ifdef CONFIG_ANDROID_AHB
/* display-shm-ahb.c: AHardwareBuffer slots, drawn from the CPU frame */
bool dshm_ahb_slot_new(uint32_t width, uint32_t height, bool readable,
                       DisplayShmGpuSlot *out, Error **errp);
void dshm_ahb_slot_drop(int64_t handle);
bool dshm_ahb_viewer_socket(DShmViewer *v, unsigned ext_index);
bool dshm_ahb_lend(DShmViewer *v, const DShmRegion *r);
void dshm_ahb_viewer_free(DShmViewer *v);
void dshm_ahb_draw(int64_t handle, const uint32_t *ref, size_t ref_stride,
                   uint32_t width, uint32_t height,
                   void (*done)(void *opaque, const char *failure),
                   void *opaque);
void dshm_ahb_stop(void);
void dshm_ahb_test_hold(bool hold);
#endif

#ifdef CONFIG_DARWIN
/* display-shm-mach.c: IOSurface slots, their ports sent over Mach */
bool dshm_mach_start(DisplayShm *d, const char **service);
uint64_t dshm_mach_token(DShmViewer *v);
uint32_t dshm_mach_port_dup(int64_t port);
void dshm_mach_port_drop(uint32_t port);
void dshm_mach_pump(DShmViewer *v);
void dshm_mach_queue_slot(DShmViewer *v, uint32_t region, uint32_t port);
void dshm_mach_forget(DShmViewer *v, uint32_t region);
void dshm_mach_viewer_free(DShmViewer *v);
/* display-shm-mach-test.c: IOSurfaces for qemu.test's GPU images */
bool dshm_mach_test_surface_new(uint32_t w, uint32_t h, DisplayShmGpuSlot *out,
                                void **surface);
uint8_t *dshm_mach_test_surface_lock(void *surface);
void dshm_mach_test_surface_unlock(void *surface);
void dshm_mach_test_surface_free(void *surface);
#endif

#ifdef _WIN32
/* display-shm-win32.c */
bool dshm_win_peer(DShmViewer *v);
bool dshm_win_stage(DShmViewer *v, DShmOut *o);
void dshm_win_discard(DShmViewer *v, DShmOut *o);
void dshm_win_started(DShmViewer *v, DShmOut *o);
void dshm_win_depart(DShmViewer *v);
bool dshm_win_hello(DShmViewer *v, const DShmHello *h);
void dshm_win_viewer_free(DShmViewer *v);
#endif

/* display-shm-input.c */
void dshm_input_message(DShmViewer *v, const DShmHdr *hdr,
                        const uint8_t *msg);
void dshm_input_release(DShmViewer *v);
void dshm_input_claim_on_join(DShmViewer *v);
void dshm_input_ack_state(DShmViewer *v);
void dshm_inject_rel(DShmHead *h, int dx, int dy);
void dshm_inject_key(DShmHead *h, unsigned code, bool down);
void dshm_inject_button(DShmHead *h, unsigned button, bool down);
void dshm_inject_abs(DShmHead *h, int x, int y);
void dshm_inject_sync(DShmHead *h);
void dshm_inject_steer(DShmHead *h, int dx, int dy);
void dshm_input_apply_deferred(DShmViewer *v, unsigned head, bool key,
                               unsigned code, bool down);
void dshm_echo(DisplayShm *d, uint32_t head, uint32_t kind, uint32_t code,
               int32_t a, int32_t b);
void dshm_input_end_report(DisplayShm *d);

/* display-shm-steer.c */
bool dshm_steer_wanted(DisplayShm *d);
void dshm_steer_abs(DShmViewer *v, DShmHead *h, int x, int y);
bool dshm_steer_defer(DShmViewer *v, unsigned head, bool key, unsigned code,
                      bool down);
void dshm_steer_cancel(DisplayShm *d, bool drop);
void dshm_steer_cursor_moved(DShmHead *h);
void dshm_steer_init(DisplayShm *d);
void dshm_steer_head_changed(DShmHead *h);

/* display-shm-test.c */
void dshm_test_init(DisplayShm *d);
void dshm_test_head_add(DisplayShm *d);
void dshm_test_message(DShmViewer *v, unsigned local, const uint8_t *msg,
                       size_t len);
void dshm_test_viewer_gone(DShmViewer *v);

/* display-shm-surface.c */
bool dshm_surface_wanted(QemuConsole *con);
void dshm_surface_attach(DisplayShm *d, QemuConsole *con);
void dshm_rescan(DisplayShm *d);

#endif

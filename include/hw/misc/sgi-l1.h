/* SPDX-License-Identifier: BSD-3-Clause */
/* Origin 300 L1 controller and node-side UART state. */
#ifndef HW_MISC_SGI_L1_H
#define HW_MISC_SGI_L1_H

#include "hw/misc/sgi-l1-env.h"
#include "hw/misc/sgi-l1-frame.h"
#include "hw/misc/sgi-l1-l2-link.h"
#include "hw/misc/sgi-l1-pbay.h"
#include "hw/misc/sgi-l1-provider.h"
#include "hw/core/sysbus.h"
#include "chardev/char-fe.h"

#define TYPE_SGI_L1 "sgi-l1"
#define TYPE_SGI_L1_LINK "sgi-l1-link"
OBJECT_DECLARE_SIMPLE_TYPE(SGIL1State, SGI_L1)
#define TYPE_SGI_L1_UART "sgi-l1-uart"
OBJECT_DECLARE_SIMPLE_TYPE(SGIL1UARTState, SGI_L1_UART)
#define SGI_L1_SIZE 0x40
#define SGI_L1_QUEUE_SIZE 4096
/* The operator console: 38400 baud, ten bits to a character (l1.rst). */
#define SGI_L1_CONSOLE_CHAR_NS (NANOSECONDS_PER_SECOND / 3840)
/* Characters that may run ahead of that rate. */
#define SGI_L1_CONSOLE_BURST 64
#define SGI_L1_LOG_ENTRIES 128
#define SGI_L1_LOG_TEXT 48
#define SGI_L1_IROUTER_TRANSPORTS 4
#define SGI_L1_IROUTER_CHANNELS 32
#define SGI_L1_IROUTER_MAX_FRAGMENT 0x400
/* The node boards a Cx-brick's one L1 serves, one UART window each. */
#define SGI_L1_CX_BOARDS 4

typedef struct SGIL1ProductProfile SGIL1ProductProfile;
typedef struct SGIL1QueryRouter SGIL1QueryRouter;

typedef struct SGIL1QueryOwner {
    SGIL1State *controller;
    uint64_t identity;
} SGIL1QueryOwner;

typedef struct SGIL1QueryAssociation {
    uint32_t from;
    uint32_t to;
    bool reachable;
} SGIL1QueryAssociation;

typedef struct SGIL1QueryAttachment {
    uint32_t issuer;
    uint32_t owner;
} SGIL1QueryAttachment;

struct SGIL1QueryRouter {
    SGIL1QueryOwner *owners;
    unsigned owner_count;
    SGIL1QueryAssociation *associations;
    unsigned association_count;
    SGIL1QueryAttachment *attachments;
    unsigned attachment_count;
    bool active;
};

/* The synchronous return path is private to this request. */
typedef struct SGIL1QueryRequest {
    SGIL1State *issuer;
    SGIL1State *recipient;
    uint32_t destination;
    const uint8_t *payload;
    unsigned length;
    uint8_t channel;
} SGIL1QueryRequest;

void sgi_l1_query_router_init(SGIL1QueryRouter *router,
                             SGIL1QueryOwner *owners, unsigned owner_count,
                             SGIL1QueryAssociation *associations,
                             unsigned association_count, Error **errp);
bool sgi_l1_query_router_set_attached(SGIL1QueryRouter *router,
                                     SGIL1QueryAttachment *attachments,
                                     unsigned count, Error **errp);
void sgi_l1_query_router_destroy(SGIL1QueryRouter *router);
void sgi_l1_query_route(SGIL1QueryRouter *router,
                       const SGIL1QueryRequest *request);

/* Explicit functional experiment; no physical controller bus is modeled. */
typedef enum SGIL1BICStartup {
    SGI_L1_BIC_STARTUP_NONE,
    SGI_L1_BIC_STARTUP_EXPERIMENT,
} SGIL1BICStartup;

typedef bool (*SGIL1BICOperation)(Object *receiver, unsigned position,
                                uint8_t bus, uint8_t address,
                                uint8_t command, uint8_t value);

typedef struct SGIL1BICEndpoint {
    Object *receiver;
    uint64_t identity;
} SGIL1BICEndpoint;

bool sgi_l1_bind_bic_startup(SGIL1State *s, SGIL1BICStartup selection,
                           const SGIL1BICEndpoint endpoints[2],
                           SGIL1BICOperation operation, Error **errp);

typedef bool (*SGIL1PowerRequest)(Object *receiver, SGIL1State *issuer,
                                  uint64_t identity, bool on, Error **errp);
bool sgi_l1_bind_expansion_power(SGIL1State *s, Object *receiver,
    uint64_t identity, SGIL1PowerRequest request, Error **errp);
bool sgi_l1_bind_power_command(SGIL1State *issuer, SGIL1State *owner,
                               uint64_t identity, Error **errp);

typedef struct SGIL1EEPROM {
    uint32_t length;
    uint8_t *data;
    bool invalid;
} SGIL1EEPROM;

typedef struct SGIL1SelectedEEPROM {
    bool present;
    uint8_t kind;
    uint32_t capacity;
    uint8_t *image;
    uint32_t start[5];
    uint32_t length[5];
    uint8_t status[5];
} SGIL1SelectedEEPROM;

typedef struct SGIL1IRouterAssembly {
    bool active;
    uint8_t fragment_count;
    uint8_t fragments_left;
    uint16_t expected;
    uint16_t received;
    uint16_t total;
    uint16_t first_length;
    uint8_t data[SGI_L1_IROUTER_MAX_FRAGMENT];
} SGIL1IRouterAssembly;

/* Qtest-only inputs for the selected image's software status builder. */
typedef struct SGIL1USBTestState {
    bool set;
    uint8_t config;
    uint8_t ep0;
    uint8_t out1;
    uint8_t in2;
} SGIL1USBTestState;

/* The controller: what the L1 keeps on its own side of the link. */
struct SGIL1State {
    DeviceState parent_obj;
    SGIL1UARTState *uart;
    SGIL1UARTState *transport[SGI_L1_IROUTER_TRANSPORTS];
    bool irouter_compat;
    uint64_t irouter_profile_identity;
    SGIL1IRouterAssembly irouter[SGI_L1_IROUTER_TRANSPORTS *
                                 SGI_L1_IROUTER_CHANNELS];
    /*
     * The other chassis's controller across the RS-422 pair in a two-chassis
     * Origin 300's NUMAlink cable, or NULL. The link carries no wire format:
     * a forwarded request is an in-process call. It works only while both
     * controllers' network mode is 422.
     */
    struct SGIL1State *peer;
    /*
     * A second controller across a separate cable, or NULL: an I/O brick's
     * controller on a compute brick's XIO cable. The peer record admits one
     * controller, and a compute brick with an I/O brick and another compute
     * brick has two. Like the peer, the link carries no wire format.
     */
    struct SGIL1State *io_peer;
    bool network_422;
    SGIL1QueryRouter *query_router;
    Object *power_receiver;
    uint64_t power_identity;
    SGIL1PowerRequest power_request;
    SGIL1State *power_command_owner;
    uint64_t power_command_identity;
    bool power_command_reachable;
    bool power_command_active;
    uint32_t bic_startup;
    SGIL1BICEndpoint bic_endpoints[2];
    SGIL1BICOperation bic_operation;
    bool bic_operation_active;
    bool bic_startup_needed;
    uint64_t query_owner_identity;
    /* While answering a peer's forwarded request, where its replies go. */
    struct SGIL1State *reply_to;
    CharFrontend chr;
    /* When the console line has carried the input forwarded to the node. */
    int64_t line_due;
    QEMUTimer *line_timer;
    /*
     * The optional link to an L2: not migrated, because a link blocks
     * migration. A request in flight is remembered by the transport and
     * subchannel it came from, which the source word names again.
     */
    CharFrontend l2_chr;
    bool l2_up;
    uint8_t l2_pending[SGI_L1_IROUTER_TRANSPORTS * SGI_L1_IROUTER_CHANNELS];
    uint8_t l2_rx[1 + SGI_L1_L2_SEGMENT_MAX];
    unsigned l2_rx_len;
    uint8_t l2_chain_tag;
    uint8_t l2_chain_left;
    bool l2_chain_first;
    Error *l2_blocker;
    /*
     * The L1's module table beyond its own entries (the entries learned
     * from the peer on port 1) and the serial text the L2's
     * request carried. Neither is migrated: only a request that arrived on
     * an L2 link fills them, and that link blocks migration.
     */
    uint8_t peer_table[SGI_L1_TABLE_GROUPS - 1][SGI_L1_TABLE_GROUP]
                      [SGI_L1_L2_RECORD_SIZE];
    char l2_serial[SGI_L1_L2_RECORD_SIZE - SGI_L1_L2_RECORD_TEXT];
    qemu_irq node_power_out;
    /* The machine joined a node's power input to node_power_out. */
    bool node_driven;
    qemu_irq node_reset_out;
    /* An I-brick's bridge and PCI reset lines, high while held in reset. */
    qemu_irq reset_hold_out;
    /* An R-brick's router role pins: the nibble in bits 7:4 of its byte. */
    qemu_irq router_role_out;
    qemu_irq soft_reset_out;
    /* One line per node board served; only a Cx-brick serves several. */
    qemu_irq nmi_out[SGI_L1_CX_BOARDS];
    /* A Cx-brick's per-node reset and soft reset pulses. */
    qemu_irq board_reset_out[SGI_L1_CX_BOARDS];
    qemu_irq board_soft_reset_out[SGI_L1_CX_BOARDS];
    QEMUBH *power_up_bh;
    int32_t revision_major;
    int32_t revision_minor;
    int32_t revision_patch;
    bool auto_power;
    /* Setting 0x77 disables an I-brick's front On/Off switch. */
    bool power_button_disabled;
    bool reset_hold;
    bool node_power;
    bool power_up_pending;
    bool console_mode;
    bool escaped;
    bool warned_off;
    bool promreq_debug;
    bool power_down_pending;
    /* The last power-state notice the cabled peer published to this L1. */
    uint32_t notice_count;
    uint32_t notice_rack;
    uint32_t notice_bay;
    bool notice_power;
    uint32_t debug_switches;
    uint32_t partition;
    uint8_t two_bit_setting;
    /* Initial value of the two-bit setting: the L2 partition-record flag. */
    uint8_t l2_partition_flag;
    uint8_t last_reason[2];
    char *system_serial;
    char *fuel_mac_eeprom;
    /*
     * The board's station address and the record carrying it, and the node
     * board's identity, for the synthetic records built when no raw file
     * supplies them.
     */
    char *mac;
    char *mac_record;
    char *node_board_name;
    char *node_board_part;
    char *node_board_revision;
    /* The router profile's board record: rbrick or numalink-module. */
    char *router_board;
    bool cpu_context_present;
    uint32_t cpu_mode_word;
    uint64_t cpu_clock_hz;
    uint64_t hub_clock_hz;
    /* The instance the synthetic board-area serials name: the node's. */
    uint8_t identity_index;
    /* The address the identity records carry, for the onboard Ethernet. */
    uint8_t board_mac[6];
    bool board_mac_valid;
    char *brick_serial;
    /* The node's system board text serial, when the machine gives one. */
    char *board_serial;
    char *brick_type;
    uint32_t brick_type_code;
    bool o300_l1cmd_compat;
    const SGIL1ProductProfile *profile;
    uint32_t product_identity;
    uint32_t port_speed_first;
    uint32_t processors;
    GString *capture;
    /* A pbay command: can its caller wait for the bay, and who waits. */
    bool pbay_can_wait;
    bool pbay_sync;
    bool pbay_ok;
    bool pbay_pending;
    bool pbay_issued;
    bool pbay_console;
    uint8_t pbay_channel;
    GString *pbay_capture;
    /* The controller a relayed task-3 request's reply goes back through. */
    struct SGIL1State *pbay_reply_to;
    /* Running a command the cabled peer relayed with ctc; not migrated. */
    bool serving_peer;
    uint8_t command[128];
    uint32_t command_len;
    char **chassis_files;
    char **board_files;
    char **spd_files;
    char **board_record_files;
    char **spd_record_files;
    uint32_t chassis_count;
    uint32_t board_count;
    uint32_t spd_count;
    uint32_t board_record_count;
    uint32_t spd_record_count;
    SGIL1EEPROM records[48];
    SGIL1SelectedEEPROM selected[6];
    uint32_t rack;
    uint32_t bay;
    uint32_t pending_rack;
    uint32_t pending_bay;
    /*
     * Whether rack and slot are set. The C-brick and I-brick profiles start
     * with neither; every other profile always has both. A change made by
     * the operator waits in the pending fields until the next restart.
     */
    bool named;
    bool rack_valid;
    bool bay_valid;
    bool pending_rack_valid;
    bool pending_bay_valid;
    uint32_t pending_partition;
    /* Virtual time before which a restarting controller answers no peer. */
    int64_t restart_until;
    /* C-brick: fitted PIMMs and DIMMs, and the cfg and port numbers. */
    uint32_t pimm_mask;
    uint32_t dimm_mask;
    uint32_t io_port;
    uint32_t c_port;
    /*
     * cbrick: the slot number of the graphics brick on its I/O brick's
     * other Crosstown2 port, 0 for none. Set when the machine is built.
     */
    uint32_t io_gfx_bay;
    uint32_t node_position;
    uint8_t port_field;
    /*
     * Cx-brick: the node boards fitted and those with processors, one bit
     * per board, and each board link's own port field, which port_field
     * holds while that link's request is answered. The console selection
     * is the brick's: a board and a subchannel, and whether console output
     * is filtered to that board.
     */
    uint32_t cx_boards;
    uint32_t cx_compute;
    uint8_t cx_port_field[SGI_L1_CX_BOARDS];
    uint8_t cx_console_board;
    uint8_t cx_console_subchannel;
    bool cx_filter;
    /*
     * Router role: bits 7:4 of byte +0x17 of the settings record (setting
     * 0x3c), the word the start-up initialiser copied into the controller's
     * own table entry, and the byte last written to the router control
     * expander. Only the Cx-brick and the R-brick use them.
     */
    uint8_t router_role;
    /* Cx-brick: bit n set disables node n (persistent setting 0x70). */
    uint8_t node_disable;
    /* C-brick: bit n set disables processor n, a to d (settings 0x58+). */
    uint8_t cpu_disable;
    uint8_t router_entry;
    uint8_t router_control;
    /* Setting 0x3d, bits 2:1 of byte +0x17: the series word, 0 to 3. */
    uint8_t router_series;
    /* The optional power-bay link: not migrated, it blocks migration. */
    SGIL1Pbay pbay;
    SGIL1EnvSettings env;
    /* The board link whose request is being answered; not migrated. */
    bool cx_serving;
    uint8_t cx_link;
    uint8_t event_subchannel;
    bool events_enabled;
    int64_t clock_offset;
    int64_t log_time[SGI_L1_LOG_ENTRIES];
    uint8_t log_text[SGI_L1_LOG_ENTRIES][SGI_L1_LOG_TEXT];
    uint32_t log_head;
    uint32_t log_len;
    SGIL1FrameState frame[SGI_L1_IROUTER_TRANSPORTS];
    uint8_t display[2][128];
    SGIL1USBTestState usb_test_state;
    char usb_test_result[16];
    char usb_test_descriptor_result[74];
};

/* Toward the node: room left in a window's queue, and a push into it. */
unsigned sgi_l1_uart_room(SGIL1UARTState *u);
bool sgi_l1_uart_queue(SGIL1UARTState *u, const uint8_t *bytes, unsigned n);

bool sgi_l1_board_mac(DeviceState *dev, uint8_t mac[6]);
/*
 * The machine drives a node from this controller's power output: a power
 * change then moves that node alone and the machine ends only with its last
 * compute node. Without it, the controller stands for the whole machine.
 */
void sgi_l1_set_node_driven(DeviceState *dev);
/*
 * A mains cycle of the machine: a compute controller whose node is off
 * applies its start-up power decision again, powering the node on when
 * "auto-power" is set.
 */
void sgi_l1_apply_start_power(DeviceState *dev);
void sgi_l1_eeprom_digest(DeviceState *dev, uint8_t digest[32]);

/* The node-side junk-bus UART window through which the Bedrock reaches it. */
struct SGIL1UARTState {
    SysBusDevice parent_obj;
    MemoryRegion mmio;
    qemu_irq irq;
    SGIL1Provider *controller;
    uint8_t transport_index;
    bool thre_pending;
    uint8_t lcr;
    uint8_t ier;
    uint8_t mcr;
    uint8_t scratch;
    uint8_t divisor[2];
    uint8_t queue[SGI_L1_QUEUE_SIZE];
    uint32_t queue_head;
    uint32_t queue_len;
};

#endif
